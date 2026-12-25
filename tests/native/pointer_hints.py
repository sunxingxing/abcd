# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check implicit operands, mode selection, link proofs and fault boundaries."""
import os

import arm64_guest
import elf_cli as cli
import pointer_execution
import pointer_guest


def forms():
    for base, suffix in ((0xd503211f, "1716"), (0xd503231f, "z")):
        for i, action in enumerate(("pacia", "pacib", "autia", "autib")):
            yield base | i << 6, action + suffix
    yield 0xd50320ff, "xpaclri"
    yield 0xd50324ff, "pacm"


def guest(rows, words):
    if not arm64_guest.available():
        return
    state = pointer_guest.register_state("""
    u64 x0, x16, x17, sp, x29, x30, saved[2];
    template<int W> void store_pair_le(u64,u64 a,u64 b,bool,bool){saved[0]=a;saved[1]=b;}
    template<int W> auto& load_pair_le(u64,bool,bool){return saved;}
    """)
    program, checks, probes = [], [], []
    for i, row in enumerate(rows):
        symbol = row["symbol"]
        ref = "ref_"+symbol
        state += (cli.root/"ph-on"/row["source"]).read_text()
        state += f'extern "C" void {ref}(RegisterState*,RegisterState*);\n'
        # Supply valid inputs to AUT and capture the actual BL return address.
        prepare = {2:"pacia x17,x16", 3:"pacib x17,x16"}.get(i, "")
        program.append(cli.function(ref, f"""
        stp x19,x20,[sp,#-32]!
        str x30,[sp,#16]
        mov x19,x0
        mov x20,x1
        ldp x0,x16,[x19]
        ldr x17,[x19,#16]
        {prepare}
        str x17,[x19,#16]
        mov x9,sp
        adr x10,1f
        stp x9,x29,[x19,#24]
        str x10,[x19,#40]
        bl {symbol}
        1: stp x0,x16,[x20]
        str x17,[x20,#16]
        mov x9,sp
        stp x9,x29,[x20,#24]
        str x30,[x20,#40]
        ldr x30,[sp,#16]
        ldp x19,x20,[sp],#32
        ret"""))
        checks.append(f"""
        {{
            RegisterState s{{7,0x100000000ULL+j,0x10000+16*j}}, expected{{}};
            {ref}(&s,&expected);
            {row['id']}(s);
            if(s.x0!=expected.x0 || s.x16!=expected.x16 || s.x17!=expected.x17 ||
               s.sp!=expected.sp || s.x29!=expected.x29 || s.x30!=expected.x30) return {i+1};
        }}""")
        for index in ([i,i+2] if i in (4,5) else [4,8] if i==6 else [i]):
            probes.append(dict(probe=symbol+"_"+words[index][1],word=words[index][0],executions=32))
    state += 'extern "C" int compare(){for(u64 j=0;j<32;++j){'+"".join(checks)+"}return 0;}"
    arm64_guest.run("hint_guest","ph.o",state,"\n".join(program))
    arm64_guest.record("hint_guest",probes)


def verify(compiler):
    words = list(forms())
    cli.check_assembler(words[:-1],"armv8.3-a")
    pointer_execution.check_link_extension(words[-1:])
    bodies = [asm for _,asm in words[:4]]
    bodies += ["paciaz\nmov x0,x30\nautiaz", "pacibz\nmov x0,x30\nautibz",
               "stp x29,x30,[sp,#-16]!\npaciaz\nxpaclri\nmov x0,x30\nldp x29,x30,[sp],#16"]
    for mode in (False, True):
        name = "ph-mode" if mode else "ph"
        prefix = ".inst 0xd50324ff\n" if mode else ""
        cli.assemble(name,"".join(cli.function("hint"+str(i),prefix+body+"\nret")
                                  for i,body in enumerate(bodies)),"armv8.3-a")
        disabled = words[-1:] if mode else words[:-1]
        cli.assemble(name+"-gate","".join(cli.function("gate"+str(i),f".inst {w:#x}\nret")
                                          for i,(w,_) in enumerate(disabled)))
        off = cli.export(name+"-gate.o",name+"-off",3,profile="arm64+pauth" if mode else "arm64")
        gate = "requires_pauth_lr" if mode else "requires_pauth"
        assert len(off)==len(disabled) and all(r.get("refused")==gate for r in off),off
        rows = cli.export(name+".o",name+"-on",profile="arm64+pauth-lr" if mode else "arm64+pauth")
        assert [r["symbol"] for r in rows]==["hint"+str(i) for i in range(len(bodies))]
        if not mode:
            guest(rows,words)
    bad = ["paciaz\nautibz","paciaz\nautiasp","paciasp\nautiaz","xpaclri",
           "paciaz\nxpaclri","cbz x0,1f\npaciaz\nb 2f\n1: paciasp\n2: autiaz"]
    cli.assemble("ph-bad","".join(cli.function("bad"+str(i),body+"\nret")
                                   for i,body in enumerate(bad)),"armv8.3-a")
    refused = cli.export("ph-bad.o","ph-bad-out",3,profile="arm64+pauth")
    assert len(refused)==len(bad)
    for r in refused:
        assert r.get("refused") in ("mismatched_link_authentication","unproven_link_origin",
                                    "link_register_modified","unrestored_register","signed_link_exit"),r
    host(compiler,rows)
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence("pointer_hints","le",[
            dict(word=w,probe=asm,byte_order="le",oracle="callback",
                 executions=count,disabled="requires_pauth_lr" if asm=="pacm" else "requires_pauth")
            for (w,asm),count in zip(words,[4,4,4,4,10,6,4,4,2,32],strict=True)])


def host(compiler, rows):
    source = r"""
#include <cassert>
#include <array>
using U=unsigned long long;
struct RegisterState {
    U x0=0,x15=15,x16=16,x17=17,x29=29,x30=30,sp=64;
    std::array<U,2> saved{};
    int test, fault, calls=0, modes=0;
    bool enabled,pacm;
    bool pacm_enabled(){++modes;return enabled;}
    template<int W> void store_pair_le(U,U a,U b,bool,bool){saved={a,b};}
    template<int W> auto load_pair_le(U,bool,bool){return saved;}
    U strip_code(U p){assert(test==6 && p==101);++calls;return 30;}
    U apply(int action,U p,U m,U second){
        if(test<4){
            assert(action==test && p==17 && m==16 && second==(enabled?15:0));
        }else{
            assert(action==(test==5)+2*calls && p==(calls?101:30) && !m && !second);
        }
        if(++calls==fault) throw fault;
        return calls==1?101:30;
    }
"""
    for i,method in enumerate(("sign_code_a","sign_code_b","authenticate_code_a","authenticate_code_b")):
        source += f"U {method}(U p,U m,U second=0){{return apply({i},p,m,second);}}\n"
    source += "};\n"
    for row in rows:
        source += (cli.root/"ph-mode-on"/row["source"]).read_text()
    source += "int main(){\n"
    for i,row in enumerate(rows):
        source += f"""
        for(bool enabled:{{false,true}}) for(int fault=0;fault<={2 if i in (4,5) else 1};++fault){{
            RegisterState s{{}};
            s.test={i}; s.fault=fault; s.enabled=enabled; s.pacm=!enabled;
            try{{{row['id']}(s);assert(!fault);}}catch(int n){{assert(n==fault);}}
            assert(s.modes==1 && s.pacm==enabled && s.calls==(fault?fault:({i}<4?1:2)));
            assert(s.x17==({i}<4&&!fault?101:17) && s.x30==(fault==2?101:30));
            if(!fault) assert(s.sp==64 && s.x0==({i}<4?0:{i}==6?30:101));
        }}
"""
    (cli.root/"ph.cc").write_text(source+"}\n")
    cli.call("ccache",compiler,"-std=c++20","-c","ph.cc","-o","ph_host.o")
    cli.call(compiler,"ph_host.o","-o","ph_host")
    cli.call("./ph_host")

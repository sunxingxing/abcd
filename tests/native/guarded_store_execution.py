# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Validate guarded-stack requests, including privilege intent and fault delivery."""
import os
import signal

import elf_cli as cli
import memory_controls as controls


def cases():
    for mode,op in enumerate(("gcsstr","gcssttr")):
        for fields,operands in ((0x20,"x0,[x1]"),(0x21,"x1,[x1]"),(0x3ff,"xzr,[sp]")):
            yield 0xd91f0c00 | mode << 12 | fields, op+" "+operands


def verify(compiler):
    items = list(cases())
    cli.check_assembler(items,"armv9.4-a+gcs")
    names = [f"guarded{i}" for i in range(len(items))]
    (cli.root/"guarded.S").write_text("".join(cli.function(n,f".inst {w:#x}\nret")
                                               for n,(w,_) in zip(names,items)))
    for order in ("le","be"):
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if order=="be" else "-mlittle-endian",
                 "-c","guarded.S","-o","guarded.o")
        directory = "guarded-"+order
        off = cli.export("guarded.o",directory+"-off",3)
        rows = cli.export("guarded.o",directory,profile="arm64+gcs")
        assert [r["symbol"] for r in rows]==names==[r["symbol"] for r in off]
        assert all(r.get("refused")=="requires_gcs" for r in off)
        sites = [(word,name) for (word,_),name in zip(items,names,strict=True)]
        controls.check_el0_faults(order,"guarded.o",sites,"guarded_fault",
                                  "requires_gcs",signal.SIGSEGV,10)
        code = controls.HEADER + r"""
using u64 = unsigned long long;
struct RegisterState {
    u64 x0=0x123456789ULL,x1=80,sp=64,source=0;
    int calls=0;
    bool fail=false,stack=false,request=false;
    unsigned word=0;
    Mode mode{};
    std::array<unsigned char,8> data{};
    void store_guarded_ORDER(u64 base,u64 value,GuardedStoreAccess op){
        if (++calls!=1 || base!=(stack?sp:x1) || source!=value ||
            (op.base==31)!=stack || request!=op.unprivileged ||
            op.Syndrome()!=(0x200000u | ((word&1023)<<5))) std::abort();
        if(fail) throw 1;
        auto access=mode.access();
        GuardedStoreControls c{mode.traps(),mode.bit(10),mode.bit(11),mode.bit(12)};
        auto target=op.TrapTarget(access,c);
        if(unsigned(op.EffectiveLevel(access))!=(routes[request][mode.index]>>4)) std::abort();
        if(target) throw int(*target);
        for(unsigned i=0;i<8;++i) data[BIG ? 7-i : i]=value>>(8*i);
    }
};
""".replace("_ORDER","_"+order).replace("BIG", str(int(order=="be")))
        for row in rows:
            code += (cli.root/directory/row["source"]).read_text()+"\n"
        code += "int main(){read_routes();\n"
        for row,(word,_) in zip(rows,items):
            source = {0:"s.x0",1:"s.x1",31:"0"}[word&31]
            code += f"""
    for(unsigned i=0;i<states+2;++i){{
        RegisterState s;
        s.data.fill(0xa5);
        s.word={word}u; s.source={source}; s.stack={int((word>>5)&31==31)};
        s.request={(word>>12)&1};
        s.fail=i==states+1;
        s.mode.index=i<states ? i : (1u<<10);
        const int trap=s.fail ? 1 : routes[s.request][s.mode.index]&15;
        try {{ {row['id']}(s); if(trap) std::abort(); }}
        catch(int el) {{ if(!trap || trap!=el) std::abort(); }}
        if(s.calls!=1 || s.x0!=0x123456789ULL || s.x1!=80 || s.sp!=64) std::abort();
        for(unsigned j=0;j<8;++j)
            if(s.data[j]!=(trap ? 0xa5u : ((s.source>>(8*({ "j" if order=="le" else "7-j" })))&255)))
                std::abort();
    }}
"""
        (cli.root/"guarded.cc").write_text(code+"}\n")
        controls.run(compiler, "guarded", controls.guarded_route)
        cli.record_differential("guarded.o", rows, off, controls.STATES,
                                oracle="integer_model", evidence_name="guarded_controls")
        if os.environ.get("ABCD_ARM64_EVIDENCE"):
            cli.write_evidence("guarded.o",order,[
                dict(word=w,probe=n,executions=2,byte_order=order,
                     oracle="callback",disabled="requires_gcs")
                for n,(w,_) in zip(names,items)])
    # A guarded request does not prove an ordinary ABI register save.
    cli.assemble("guarded_save","".join(cli.function(f"guard{i}",
        f"sub sp,sp,#16\n.inst {w:#x}\nmov x19,x0\nldr x19,[sp]\nadd sp,sp,#16\nret")
        for i,w in enumerate((0xd91f0ff3,0xd91f1ff3))))
    rows = cli.export("guarded_save.o","guarded-save",3,profile="arm64+gcs")
    assert len(rows)==2 and all(r.get("refused")=="preserved_register_modified" for r in rows)

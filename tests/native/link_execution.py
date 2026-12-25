# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check ABI proofs and generated link callbacks, without modeling keys."""
import os
import struct

import authenticated_control_guest
import dual_modifier
import exception_return
import environment_execution
import elf_cli as cli
import pointer_execution
import pointer_hints
import system_access
import system_controls


def sequences(pc):
    for b, key in enumerate(("a", "b")):
        if not pc:
            sign = (0xd503233f | b << 6, "paci"+key+"sp", "sign_link_"+key)
            auth = (0xd50323bf | b << 6, "auti"+key+"sp", "authenticate_link_"+key)
            ret = (0xd65f0bff | b << 10, "reta"+key, "return_authenticated_"+key)
            yield sign, auth
            yield sign, ret
            continue
        for nonlanding in (False, True):
            sign = ((0xdac183fe if nonlanding else 0xdac1a3fe) | b << 10,
                    ("pacnbi" if nonlanding else "paci")+key+"sppc",
                    "sign_link_"+key+("_nonlanding" if nonlanding else "_pc"))
            yield sign, (0xf380003f | b << 21, "auti"+key+"sppc #-4",
                         "authenticate_link_"+key+"_pc")
            yield sign, (0x5500003f | b << 21, "reta"+key+"sppc #-4",
                         "return_authenticated_"+key+"_pc")


def verify_host(compiler, rows, directory, methods, trials):
    code = r"""
#include <array>
#include <cstdlib>
using u64 = unsigned long long;
struct RegisterState {
    u64 sp=64,x0=0,x7=0,x16=0,x19=19,x29=29,x30=30,site=0;
    int calls=0,fail=0;
    std::array<int,2> expected;
    std::array<u64,2> saved;
    u64 function_address(unsigned id) {return 4096+64*id;}
    template<int W> void store_pair_le(u64 p,u64 a,u64 b,bool,bool){
        if(p!=48 || W!=64) std::abort();
        saved={a,b};
    }
    template<int W> auto load_pair_le(u64 p,bool,bool){
        if(p!=48 || W!=64) std::abort();
        return saved;
    }
    u64 observe(int kind,u64 lr,u64 stack,u64 address) {
        if(calls>=2 || expected[calls]!=kind || stack!=64 || site!=address ||
           lr!=(calls?101:30)) std::abort();
        if(++calls==fail) throw 1;
        return calls==1?101:30;
    }
"""
    for method, index in methods.items():
        pc = method.endswith(("_pc","_nonlanding","_register"))
        code += f"u64 {method}(u64 lr,u64 stack"+(",u64 addr" if pc else "")+"){"
        code += f"return observe({index},lr,stack,"+("addr" if pc else "0")+");}\n"
    code += "};\n"
    for row in rows:
        code += (cli.root/directory/row["source"]).read_text()+"\n"
    code += "int main(){\n"
    for row, first, second, site in trials:
        code += f"""
    for(int fault=0; fault<=2; ++fault) for(int path=0;path<2;++path){{
        RegisterState s{{}};
        s.fail=fault; s.x0=path; s.site={site};
        s.expected={{{methods[first]}, {methods[second]}}};
        try{{ {row['id']}(s); if(fault) std::abort(); }}
        catch(int){{ if(!fault) std::abort(); }}
        if(s.calls!=(fault?fault:2) || s.sp!=64 || s.x19!=19 || s.x29!=29 ||
           s.x30!=(fault==1?30:fault==2?101:{101 if second.startswith('return') else 30}))
            std::abort();
    }}
"""
    (cli.root/"link.cc").write_text(code+"}\n")
    cli.call("ccache", compiler, "-std=c++20", "-c", "link.cc", "-o", "link_host.o")
    cli.call(compiler, "link_host.o", "-o", "link_host")
    cli.call("./link_host")


def verify_sequences(compiler, pc, order="le"):
    name = "site_link" if pc else "stack_link"
    directory = name if order=="le" else name+"-be"
    profile = "arm64+pauth-lr" if pc else "arm64+pauth"
    gate = "requires_pauth_lr" if pc else "requires_pauth"
    pairs = list(sequences(pc))
    words = [item for pair in pairs for item in pair]
    if pc:
        # Use Clang for the link-register extension where available.
        pointer_execution.check_link_extension(words)
    else:
        cli.check_assembler(words, "armv8.3-a")
    cli.assemble("gate", "".join(cli.function(f"gate{i}", f".inst {word:#x}\nret")
                                 for i,(word,*_) in enumerate(words)), big=order=="be")
    disabled = cli.export("gate.o", directory+"-off", 3, profile="arm64+pauth" if pc else None)
    assert len(disabled)==len(words) and all(r.get("refused")==gate for r in disabled)
    program, raw = "", []
    for i, (sign, end) in enumerate(pairs):
        body = [0xd503201f, sign[0], end[0]]
        if end[2].startswith("authenticate"):
            body.append(0xd65f03c0)
        program += cli.function(f"link{i}", "\n".join(f".inst {w:#x}" for w in body))
        raw.extend(body)
    cli.assemble(name, program, big=order=="be")
    cli.call("aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", name+".o", "link.bin")
    assert (cli.root/"link.bin").read_bytes() == struct.pack(f"<{len(raw)}I", *raw)
    rows = cli.export(name+".o", directory, profile=profile)
    assert [r["symbol"] for r in rows] == [f"link{i}" for i in range(len(pairs))]
    methods = {m:i for i,(_,_,m) in enumerate(words)}
    trials = [(rows[i], a[2], b[2], 4100+64*i if pc else 0) for i,(a,b) in enumerate(pairs)]
    verify_host(compiler, rows, directory, methods, trials)
    if not pc:
        authenticated_control_guest.links(rows,pairs,directory,order)
    if pc:
        dual_modifier.verify(compiler,name,directory,rows,[(w,f"{name}{i}") for i,(w,*_) in enumerate(words)],order)
        cli.call("aarch64-linux-gnu-ld", "-EB" if order=="be" else "-EL", "-static", "-e", "link0", "-o", "fixed", name+".o")
        fixed_dir = "fixed-on-"+order
        fixed = cli.export("fixed", fixed_dir, profile=profile)
        symbols = {line.split()[2]:int(line.split()[0],16)
                   for line in cli.call("aarch64-linux-gnu-nm", "fixed").splitlines()
                   if len(line.split())==3 and line.split()[1]=="T"}
        assert [r["symbol"] for r in fixed] == [r["symbol"] for r in rows]
        verify_host(compiler, fixed, fixed_dir, methods, [
            (r, trial[1], trial[2], symbols[r["symbol"]]+4) for r,trial in zip(fixed,trials)])
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence(name+".o",order,[
            dict(word=word, probe=f"{name}{i}", executions=6, byte_order=order,
                 oracle="callback", disabled=disabled[i]["refused"])
            for i,(word,*_) in enumerate(words)])


def exception_returns(compiler):
    words = [(0xd69f0bff | i << 10, "ereta"+key, key) for i,key in enumerate("ab")]
    cli.check_assembler(words, "armv8.3-a")
    for order in ("le","be"):
        return_order(compiler,words,order)


def return_order(compiler,words,order):
    folder = "eret-on-"+order
    cli.assemble("eret", "".join(cli.function("transfer"+key, "cbz x0,1f\n"+insn+"\n1: ret")
                                 for _,insn,key in words), "armv8.3-a",big=order=="be")
    disabled = cli.export("eret.o", "eret-off-"+order, 3)
    assert len(disabled)==2 and all(r.get("refused")=="requires_pauth" for r in disabled)
    rows = cli.export("eret.o", folder, profile="arm64+pauth")
    assert [r["symbol"] for r in rows] == ["transfera", "transferb"]
    code = r"""
#include <cstdlib>
#include <initializer_list>
struct RegisterState {
    unsigned long long sp, x0;
    bool fault;
    [[noreturn]] void transfer(int key, unsigned long long modifier) {
        if (modifier != 0x100000010ULL) std::abort();
        throw fault ? -key : key;
    }
    void exception_return_authenticated_a(unsigned long long m) { transfer(1,m); }
    void exception_return_authenticated_b(unsigned long long m) { transfer(2,m); }
};
"""
    for row in rows:
        code += (cli.root/folder/row["source"]).read_text()+"\n"
    code += "int main(){\n"
    for i,row in enumerate(rows,1):
        code += f"""
    for(bool fail : {{false,true}}){{
        RegisterState s{{0x100000010ULL,0,fail}};
        {row['id']}(s);
        s.x0=1;
        try {{ {row['id']}(s); std::abort(); }}
        catch(int result) {{ if(result!=(fail ? -{i} : {i})) std::abort(); }}
    }}
"""
    (cli.root/"eret.cc").write_text(code+"}\n")
    cli.call("ccache", compiler, "-std=c++20", "-c", "eret.cc", "-o", "eret_host.o")
    cli.call(compiler, "eret_host.o", "-o", "eret_host")
    cli.call("./eret_host")
    exception_return.verify(compiler, rows, folder=folder)
    exception_return.check_user_faults("eret.o",order,[("transfer"+key,w) for w,_,key in words],
                                       "eret_fault","requires_pauth")
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence("eret_controls",order,[
            dict(word=word, probe="transfer"+key+"+4", executions=4096, byte_order=order,
                 oracle="integer_model", disabled=disabled[i]["refused"])
            for i,(word,_,key) in enumerate(words)])
        cli.write_evidence("eret.o",order,[
            dict(word=word, probe="transfer"+key+"+4", executions=2, byte_order=order,
                 oracle="callback", disabled=disabled[i]["refused"])
            for i,(word,_,key) in enumerate(words)])


def register_order(compiler,profile,program,words,cases,methods,order):
    big = order=="be"
    cli.assemble("modifier", program,big=big)
    cli.call("aarch64-linux-gnu-objcopy","-O","binary","-j",".text","modifier.o","modifier.bin")
    data = (cli.root/"modifier.bin").read_bytes()
    offset = 0
    for (word,_),(_,end) in zip(words,cases):
        assert struct.unpack_from("<I",data,offset+28)[0] == word
        offset += 32 if end.startswith("return") else 36
    assert offset == len(data)
    off = cli.export("modifier.o","modifier-off-"+order,3,profile="arm64+pauth")
    # Test each gate in isolation, since the signing instruction is also gated.
    cli.assemble("modifier_gate","".join(cli.function(f"gate{i}",f".inst {w:#x}\nret")
                                        for i,(w,_) in enumerate(words)),big=big)
    gates = cli.export("modifier_gate.o","modifier-gates-"+order,3,profile="arm64+pauth")
    assert len(gates)==len(off)==len(words)
    assert all(r["refused"]=="requires_pauth_lr" and r["byte_offset"]==0 for r in gates)
    cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-e","site0","-o","modifier-fixed","modifier.o")
    for obj in ("modifier.o","modifier-fixed"):
        folder = obj+"-on-"+order
        rows = cli.export(obj,folder,profile=profile)
        assert [r["symbol"] for r in rows]==[f"site{i}" for i in range(len(cases))]
        if obj == "modifier.o":
            dual_modifier.verify(compiler,"modifier",folder,rows,[(w,f"site{i}") for i,(w,_) in enumerate(words)],order)
        verify_host(compiler,rows,folder,methods,[
            (r,*cases[i],4+(4096+64*i if obj=="modifier.o" else r["va"]))
            for i,r in enumerate(rows)])
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence("modifier.o",order,[
            dict(word=w,probe=f"site{i}",executions=6,byte_order=order,
                 oracle="callback",disabled=gates[i]["refused"]) for i,(w,_) in enumerate(words)])


def register_sites(compiler):
    # The same signing site reaches the consumer on both arms. The second
    # arm uses a copy to exercise transfer of a relocation-relative value.
    profile = "arm64+pauth-lr"
    methods, cases, words = {}, [], []
    program = ""
    for key, bit in (("a",0),("b",1024)):
        for combined in (False,True):
            for reg in (7,16):
                word = (0xd65f0be0 | reg if combined else 0xdac1901e | reg << 5) | bit
                asm = ("reta" if combined else "auti")+key+"sppcr x"+str(reg)
                words.append((word,asm))
                sign = "sign_link_"+key+"_pc"
                end = ("return_authenticated_" if combined else "authenticate_link_")+key+"_register"
                for method in (sign,end):
                    methods.setdefault(method,len(methods)+1)
                other = 7 if reg==16 else 16
                body = (f"nop\n1: .inst {0xdac1a3fe|bit:#x}\ncbz x0,2f\nadr x{reg},1b\nb 3f\n"
                        f"2: adr x{other},1b\nmov x{reg},x{other}\n3: .inst {word:#x}")
                if not combined:
                    body += "\nret"
                program += cli.function(f"site{len(cases)}",body)
                cases.append((sign,end))
    pointer_execution.check_link_extension(words)
    for order in ("le","be"):
        register_order(compiler,profile,program,words,cases,methods,order)

    prefix = "1: .inst 0xdac1a3fe\n"
    ret = "\n.inst 0xd65f0be7"
    bad = ["mov x7,#0","adr x7,1b\nmov w7,w7","adr x7,1b\nadd x7,x7,#4",
           "cbz x0,2f\nadr x7,1b\nb 3f\n2: adr x7,2b\n3: nop",
           "adr x7,1b\n2: cbz x0,3f\nmov x7,xzr\nb 2b\n3: nop"]
    cli.assemble("bad_sites","".join(cli.function(f"bad{i}",prefix+body+ret)
                                     for i,body in enumerate(bad)))
    rows = cli.export("bad_sites.o","bad-sites",3,profile=profile)
    assert len(rows)==len(bad)
    for row in rows:
        assert row["refused"] in ("unproven_link_site","mismatched_link_authentication"), row

    frame = prefix+"stp x19,x30,[sp,#-16]!\n"
    restore = "\nldp x19,x30,[sp],#16"+ret
    bodies = ["adr x19,1b\nbl leaf\nmov x7,x19","adr x7,1b\nbl leaf","bl leaf\nadr x7,1b"]
    cli.assemble("across","".join(cli.function(f"across{i}",frame+body+restore)
                                  for i,body in enumerate(bodies))+cli.function("leaf","ret"))
    cli.call("aarch64-linux-gnu-ld","-static","-e","across0","-o","across","across.o")
    rows = cli.export("across","across-on",3,profile=profile)
    assert rows[1]["refused"]=="unproven_link_site" and len(rows)==4
    verify_host(compiler,[rows[0],rows[2],rows[3]],"across-on",methods,
                [(r,"sign_link_a_pc","return_authenticated_a_register",r["va"])
                 for r in (rows[0],rows[2])])


def verify(compiler):
    register_sites(compiler)
    exception_returns(compiler)
    pointer_hints.verify(compiler)
    system_controls.verify(compiler)
    system_access.verify(compiler)
    environment_execution.verify(compiler)
    for pc in (False, True):
        verify_sequences(compiler, pc)
        verify_sequences(compiler, pc, 'be')
    # Both paths must execute the authenticated return exactly once.
    prologue = "paciasp\nstp x29,x30,[sp,#-16]!\n"
    restore = "ldp x29,x30,[sp],#16\nretaa"
    bodies = ["paciasp\ncbz x0,1f\nadd x0,x0,1\n1: retaa",
              "paciasp\ncbz x0,1f\nadd x0,x0,1\nretaa\n1: retaa",
              prologue+"bl leaf\n"+restore,
              prologue+"cbz x0,1f\nmov x30,xzr\n1: "+restore,
              "cbz x0,1f\npaciasp\nb 2f\n1: paciasp\n2: retaa"]
    cli.assemble("nested", "".join(cli.function(f"nested{i}", b) for i,b in enumerate(bodies))+
                 cli.function("leaf","ret"), "armv8.3-a")
    cli.call("aarch64-linux-gnu-ld", "-static","-e","nested0","-o","nested","nested.o")
    rows = cli.export("nested","nested-on",profile="arm64+pauth")
    assert len(rows)==len(bodies)+1 and rows[-1]["symbol"]=="leaf"
    verify_host(compiler,rows,"nested-on",{"sign_link_a":1,"return_authenticated_a":2},
                [(r,"sign_link_a","return_authenticated_a",0) for r in rows[:-1]])
    for profile, tests in (
        ("arm64+pauth", [
            "retaa", "paciasp\nretab", "paciasp\nret", "paciasp\npaciasp\nretaa",
            "paciasp\nautibsp\nret", "paciasp\nsub sp,sp,#16\nautiasp\nadd sp,sp,#16\nret",
            "cbz x0,1f\npaciasp\nb 2f\n1: pacibsp\n2: retaa",
            "cbz x0,1f\npaciasp\nb 2f\n1: pacibsp\n2: stp x29,x30,[sp,#-16]!\n"+restore,
            "cbz x0,1f\npaciasp\nstr x30,[sp,#-16]!\nb 2f\n1: pacibsp\n"
            "str x30,[sp,#-16]!\n2: ldr x30,[sp],#16\nretaa",
            prologue+"str xzr,[sp,#8]\n"+restore]),
        ("arm64+pauth-lr", [
            "paciasp\nretaa", ".inst 0xdac1a3fe\n.inst 0x5500001f",
            ".inst 0xdac1a3fe\n.inst 0xf380005f\nret",
            ".inst 0xdac1a3fe\n.inst 0x5520003f"])):
        cli.assemble("bad", "".join(cli.function(f"bad{i}", body) for i,body in enumerate(tests)),
                     "armv8.3-a")
        refusals = cli.export("bad.o","bad-"+profile,3,profile=profile)
        assert len(refusals)==len(tests)
        for row, body in zip(refusals,tests):
            assert row.get("refused") in ("unproven_link_origin","mismatched_link_authentication",
                "invalid_link_site","link_already_signed","unproven_link_modifier","signed_link_exit",
                "unrestored_register","link_register_modified"), (row,body)

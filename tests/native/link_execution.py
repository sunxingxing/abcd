# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check ABI proofs and generated link callbacks, without modeling keys."""
import os
import struct

import elf_cli as cli
import pointer_execution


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
    u64 sp=64,x0=0,x29=29,x30=30,site=0;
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
        pc = method.endswith(("_pc","_nonlanding"))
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
        if(s.calls!=(fault?fault:2) || s.sp!=64 || s.x29!=29 ||
           s.x30!=(fault==1?30:fault==2?101:{101 if second.startswith('return') else 30}))
            std::abort();
    }}
"""
    (cli.root/"link.cc").write_text(code+"}\n")
    cli.call("ccache", compiler, "-std=c++20", "-c", "link.cc", "-o", "link_host.o")
    cli.call(compiler, "link_host.o", "-o", "link_host")
    cli.call("./link_host")


def verify_sequences(compiler, pc):
    name = "site_link" if pc else "stack_link"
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
                                 for i,(word,*_) in enumerate(words)))
    disabled = cli.export("gate.o", name+"-off", 3, profile="arm64+pauth" if pc else None)
    assert len(disabled)==len(words) and all(r.get("refused")==gate for r in disabled)
    program, raw = "", []
    for i, (sign, end) in enumerate(pairs):
        body = [0xd503201f, sign[0], end[0]]
        if end[2].startswith("authenticate"):
            body.append(0xd65f03c0)
        program += cli.function(f"link{i}", "\n".join(f".inst {w:#x}" for w in body))
        raw.extend(body)
    cli.assemble(name, program)
    cli.call("aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", name+".o", "link.bin")
    assert (cli.root/"link.bin").read_bytes() == struct.pack(f"<{len(raw)}I", *raw)
    rows = cli.export(name+".o", name, profile=profile)
    assert [r["symbol"] for r in rows] == [f"link{i}" for i in range(len(pairs))]
    methods = {m:i for i,(_,_,m) in enumerate(words)}
    trials = [(rows[i], a[2], b[2], 4100+64*i if pc else 0) for i,(a,b) in enumerate(pairs)]
    verify_host(compiler, rows, name, methods, trials)
    if pc:
        cli.call("aarch64-linux-gnu-ld", "-static", "-e", "link0", "-o", "fixed", name+".o")
        fixed = cli.export("fixed", "fixed-on", profile=profile)
        symbols = {line.split()[2]:int(line.split()[0],16)
                   for line in cli.call("aarch64-linux-gnu-nm", "fixed").splitlines()
                   if len(line.split())==3 and line.split()[1]=="T"}
        assert [r["symbol"] for r in fixed] == [r["symbol"] for r in rows]
        verify_host(compiler, fixed, "fixed-on", methods, [
            (r, trial[1], trial[2], symbols[r["symbol"]]+4) for r,trial in zip(fixed,trials)])
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence(name+".o","le",[
            dict(word=word, probe=f"{name}{i}", executions=6, byte_order="le",
                 oracle="callback", disabled=disabled[i]["refused"])
            for i,(word,*_) in enumerate(words)])


def verify(compiler):
    for pc in (False, True):
        verify_sequences(compiler, pc)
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

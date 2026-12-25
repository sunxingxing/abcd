# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Pointer operation contracts. The runtime owns keys and authentication state."""
import shutil
import struct
import subprocess

import elf_cli as cli
import dual_modifier
import pointer_guest


def forms():
    for code, (mnemonic, zero, method) in enumerate((
        ("pacia", "paciza", "sign_code_a"), ("pacib", "pacizb", "sign_code_b"),
        ("pacda", "pacdza", "sign_data_a"), ("pacdb", "pacdzb", "sign_data_b"),
        ("autia", "autiza", "authenticate_code_a"), ("autib", "autizb", "authenticate_code_b"),
        ("autda", "autdza", "authenticate_data_a"), ("autdb", "autdzb", "authenticate_data_b"),
    )):
        word = 0xdac10000 | code << 10
        yield word | 32, mnemonic+" x0,x1", method, (11,12), 0
        yield word, mnemonic+" x0,x0", method, (11,11), 0
        yield word | 0x3e0, mnemonic+" x0,sp", method, (11,64), 0
        yield word | 0x23e0, zero+" x0", method, (11,0), 0
        yield word | 0x23ff, zero+" xzr", method, (0,0), 31
    yield 0xdac143e0, "xpaci x0", "strip_code", (11,), 0
    yield 0xdac147e0, "xpacd x0", "strip_data", (11,), 0
    yield 0x9ac23020, "pacga x0,x1,x2", "generic_code", (12,13), 0
    yield 0x9adf33e0, "pacga x0,xzr,sp", "generic_code", (0,64), 0
    for word, mnemonic, method in (
        (0xdac18bfe, "pacia171615", "sign_code_a"),
        (0xdac18ffe, "pacib171615", "sign_code_b"),
        (0xdac1bbfe, "autia171615", "authenticate_code_a"),
        (0xdac1bffe, "autib171615", "authenticate_code_b"),
    ):
        yield word, mnemonic, method, (18,17,16), 17


def cross_check(cases):
    cli.check_assembler([case for case in cases if case[-1] != 17], "armv8.3-a")
    check_link_extension(cases)


def check_link_extension(cases):
    if not shutil.which("clang"):
        print("No Clang cross-check for dual modifiers")
        return
    # Older GNU versions do not recognize the two-modifier forms.
    (cli.root/"pointer.s").write_text(".text\n" + "".join(c[1]+"\n" for c in cases))
    target = ("-target", "aarch64-linux-gnu", "-march=armv9.5-a+pauth-lr")
    (cli.root/"pointer_empty.s").write_text(".text\n")
    if subprocess.run(["ccache", "clang", *target, "-c", "pointer_empty.s", "-o", "pointer_empty.o"],
                      cwd=cli.root, capture_output=True).returncode:
        print("No Clang support for dual modifiers")
        return
    cli.call("ccache", "clang", *target, "-c", "pointer.s", "-o", "pointer_ref.o")
    cli.call("aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", "pointer_ref.o", "pointer.bin")
    assert (cli.root/"pointer.bin").read_bytes() == b"".join(struct.pack("<I", c[0]) for c in cases)
    print("Clang verified pointer encodings:", len(cases))


def verify_invalidation():
    # A transformed pointer no longer proves a stack index or an indirect
    # target. The modifier and the destination of a discarded result survive.
    cases = []
    for word, _, _, _, dst in forms():
        index = 0 if dst == 31 else dst
        cases.append((f"sub sp,sp,#16\nmov x{index},#8\n.inst {word:#x}\n"
                      f"ldr x4,[sp,x{index}]\nadd sp,sp,#16\nret",
                      None if dst == 31 else "unproven_stack_index"))
    cases.extend([
        ("adr x0,1f\n.inst 0xdac10020\nbr x0\n1: ret", "unproven_register_target"),
        ("sub sp,sp,#16\nmov x1,#8\n.inst 0xdac10020\nldr x4,[sp,x1]\nadd sp,sp,#16\nret", None),
        (".inst 0xdac10032\nret", "platform_register_modified"),
        (".inst 0xdac10033\nret", "preserved_register_modified"),
    ])
    cli.assemble("pointer_flow", "".join(cli.function(f"flow{i}", body)
                                         for i,(body,_) in enumerate(cases)))
    rows = cli.export("pointer_flow.o", "pointer-flow", 3, profile="arm64+pauth-lr")
    assert len(rows) == len(cases)
    for row, (body, expected) in zip(rows, cases):
        assert row.get("refused") == expected, (body, row)
        if expected is None:
            assert "source" in row


def verify(compiler):
    verify_invalidation()
    cases = list(forms())
    cross_check(cases)
    verify_order(compiler, cases, "le")
    # Dual modifiers use a separate model, with no guest execution credit.
    verify_order(compiler, [case for case in cases if case[-1]!=17], "be")


def verify_order(compiler, cases, order):
    folder = "pointer-" + order
    cli.assemble("pointer", "".join(cli.function(f"pointer{i}", f".inst {word:#x}\nret")
                                    for i,(word,*_) in enumerate(cases)), big=order=="be")
    off = cli.export("pointer.o", folder+"-off", 3)
    profile = "arm64+pauth-lr" if order=="le" else "arm64+pauth"
    rows = cli.export("pointer.o", folder, profile=profile)
    assert [r["symbol"] for r in rows] == [f"pointer{i}" for i in range(len(cases))]
    code = r"""
#include <cstdlib>
#include <initializer_list>
using u64 = unsigned long long;
struct RegisterState {
    u64 x0=11,x1=12,x2=13,x15=16,x16=17,x17=18,sp=64;
    unsigned calls=0;
    bool fault=false;
"""
    methods = {}
    tests = []
    for i, (_, asm, method, args, dst) in enumerate(cases):
        assert off[i]["refused"] == ("requires_pauth_lr" if dst == 17 else "requires_pauth")
        key = method, len(args)
        if key not in methods:
            methods[key] = len(methods)+1
            params = ",".join(f"u64 a{j}" for j in range(len(args)))
            expr = "+".join(f"a{j}*{100**j}ull" for j in range(len(args)))
            code += f"""
    u64 {method}({params}) {{
        if(calls++) std::abort();
        if(fault) throw 1;
        return {methods[key]}000000ull+{expr};
    }}
"""
        result = methods[key]*1000000 + sum(v*100**j for j,v in enumerate(args))
        tests.append(f"""
    for(bool fail:{{false,true}}){{
        RegisterState s{{}};
        s.fault=fail;
        try{{ {rows[i]['id']}(s); if(fail) std::abort(); }}
        catch(int){{ if(!fail) std::abort(); }}
        if(s.calls!=1 || s.x0!=(fail?11:{result if dst==0 else 11}) ||
           s.x17!=(fail?18:{result if dst==17 else 18}) || s.sp!=64 ||
           s.x1!=12 || s.x2!=13 || s.x15!=16 || s.x16!=17) std::abort();
    }}
""")
    code += "};\n"
    for row in rows:
        code += (cli.root/folder/row["source"]).read_text()+"\n"
    (cli.root/"pointer.cc").write_text(code+"int main(){\n"+"".join(tests)+"}\n")
    cli.call("ccache",compiler,"-std=c++20","-c","pointer.cc","-o","pointer_host.o")
    cli.call(compiler,"pointer_host.o","-o","pointer_host")
    cli.call("./pointer_host")
    dual = [(row,case[0]) for row,case in zip(rows,cases) if case[-1]==17]
    if dual:
        dual_modifier.verify(compiler,"pointer",folder,[r for r,_ in dual],
                             [(word,r["symbol"]) for r,word in dual])
    pointer_guest.verify(cases,rows,folder,order)
    cli.record_differential("pointer.o", rows, off, 2, oracle="callback")

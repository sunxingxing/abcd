# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Authenticated loads use the returned address, not an offset from the raw base."""
import authenticated_load_guest
import elf_cli as cli


def forms():
    for key in ("a", "b"):
        for update in (False, True):
            operands = [(0, 1, delta) for delta in (-4096, -8, 0, 8, 4088)]
            operands.append((31, 1, 8))
            if not update:
                operands.extend(((1, 1, -8), (0, 31, 8)))
            for dest, base, delta in operands:
                encoded = (delta // 8) & 1023
                word = (0xf8200400 | (key == "b") << 23 | (encoded >> 9) << 22 |
                        (encoded & 511) << 12 | update << 11 | base << 5 | dest)
                target = "xzr" if dest == 31 else f"x{dest}"
                source = "sp" if base == 31 else f"x{base}"
                asm = f"ldra{key} {target},[{source},#{delta}]" + ("!" if update else "")
                yield word, asm, key, update, dest, base, delta


def check_proofs():
    probes = [
        (".inst 0xf8200fe0\nret", "unproven_authenticated_stack"),
        (".inst 0xf8200c21\nret", "overlapping_writeback"),
        (".inst 0xf8200e40\nret", "platform_register_modified"),
        # The address returned by authentication need not equal the initial index.
        ("sub sp,sp,#16\nmov x1,#8\n.inst 0xf8200c20\nldr x3,[sp,x1]\nadd sp,sp,#16\nret",
         "unproven_stack_index"),
        ("sub sp,sp,#16\nmov x1,#8\n.inst 0xf8200420\nldr x3,[sp,x1]\nadd sp,sp,#16\nret", None),
        # A raw stack alias cannot prove that authentication recovered the saved slot.
        ("str x19,[sp,#-16]!\nmov x19,#0\nmov x1,sp\n.inst 0xf8200433\nadd sp,sp,#16\nret",
         "unrestored_register"),
    ]
    cli.assemble("auth_flow", "".join(cli.function(f"flow{i}", body)
                                      for i,(body,_) in enumerate(probes)))
    rows = cli.export("auth_flow.o", "auth-flow", 3, profile="arm64+pauth")
    assert len(rows) == len(probes)
    for row, (body, expected) in zip(rows, probes):
        assert row.get("refused") == expected, (body,row)
        assert ("source" in row) == (expected is None)


def host(compiler, order, rows, cases):
    code = r"""
#include <cstdlib>
using u64 = unsigned long long;
struct RegisterState {
    u64 x0=10, x1=11, sp=64;
    bool key_b, stack, update, fault;
    int delta, calls=0;
    struct Loaded {u64 value, address;};
"""
    for key in ("a", "b"):
        code += f"""
    template<int width>
    Loaded load_authenticated_{key}_{order}(u64 base, int offset, bool use_sp, bool writeback) {{
        static_assert(width==64);
        if(calls++ || key_b!={int(key=="b")} || use_sp!=stack || writeback!=update ||
           base!=(stack?64:11) || offset!=delta) std::abort();
        if(fault) throw 1;
        return {{42,73}};
    }}
"""
    code += "};\n"
    for row in rows:
        code += (cli.root/("auth-on-"+order)/row["source"]).read_text()+"\n"
    code += "int main(){\n"
    for row, (_, _, key, update, dest, base, delta) in zip(rows, cases):
        code += f"""
    for(int fail=0;fail<2;++fail){{
        RegisterState s{{}};
        s.key_b={int(key=="b")}; s.stack={int(base==31)}; s.update={int(update)};
        s.delta={delta}; s.fault=fail;
        try{{ {row['id']}(s); if(fail) std::abort(); }}
        catch(int){{ if(!fail) std::abort(); }}
        if(s.calls!=1 || s.sp!=64 || s.x0!=(fail?10:{42 if dest==0 else 10}) ||
           s.x1!=(fail?11:{73 if update else 42 if dest==1 else 11})) std::abort();
    }}
"""
    (cli.root/"auth_load.cc").write_text(code+"}\n")
    cli.call("ccache", compiler, "-std=c++20", "-c", "auth_load.cc", "-o", "auth_host.o")
    cli.call(compiler, "auth_host.o", "-o", "auth_host")
    cli.call("./auth_host")


def verify(compiler):
    check_proofs()
    cases = list(forms())
    cli.check_assembler(cases, "armv8.3-a")
    (cli.root/"auth_load.S").write_text("".join(
        cli.function(f"auth{i}", f".inst {word:#x}\nret") for i,(word,*_) in enumerate(cases)))
    for order in ("le", "be"):
        cli.call("ccache", "aarch64-linux-gnu-gcc", "-mlittle-endian" if order=="le" else "-mbig-endian",
                 "-c", "auth_load.S", "-o", "auth_load.o")
        off = cli.export("auth_load.o", "auth-off-"+order, 3)
        assert len(off) == len(cases) and all(r.get("refused") == "requires_pauth" for r in off)
        rows = cli.export("auth_load.o", "auth-on-"+order, profile="arm64+pauth")
        assert [r["symbol"] for r in rows] == [f"auth{i}" for i in range(len(cases))]
        host(compiler, order, rows, cases)
        authenticated_load_guest.verify(order,rows,cases)
        cli.record_differential("auth_load.o", rows, off, 2, oracle="callback")

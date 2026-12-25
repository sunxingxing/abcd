# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check the generated read-check-write interface, not privileged target state."""
import elf_cli as cli


def forms():
    # Keep assembly operands independent of the decoder's field extraction.
    for base, mnemonic, action, operands in (
        (0x19200882, "cas", "CompareExchange", "x0,x2"),
        (0x19200c82, "casp", "CompareExchange", "x0,x1,x2,x3"),
        (0x38229080, "clr", "Clear", "x2,x0"),
        (0x19229080, "clrp", "Clear", "x0,x2"),
        (0x3822a080, "swp", "Exchange", "x2,x0"),
        (0x1922a080, "swpp", "Exchange", "x0,x2"),
        (0x3822b080, "set", "Set", "x2,x0"),
        (0x1922b080, "setp", "Set", "x0,x2"),
    ):
        pair = mnemonic in ("casp", "clrp", "swpp", "setp")
        for soft in (False, True):
            for mode, suffix in enumerate(("", "l", "a", "al")):
                word = base | soft << 30 | mode << 22
                asm = ("rcws" if soft else "rcw") + mnemonic + suffix + " " + operands + ",[x4]"
                yield word, asm, action, pair, soft, mode


def host(compiler, order, cases, rows):
    code = r"""
#include <algorithm>
#include <array>
#include <cstdlib>
using u64 = unsigned long long;
enum class AtomicAction { CompareExchange, Clear, Set, Exchange };
struct RegisterState {
    u64 x0=10, x1=11, x2=12, x3=13, x4=14, nzcv=1;
    int expected, count=0;
    bool fault;
    AtomicAction action;
"""
    methods = set()
    tests = []
    for (_, asm, action, pair, soft, mode), row in zip(cases, rows):
        method = "atomic_" + ("soft_" if soft else "") + "checked" + ("_pair" if pair else "")
        method += ("", "_release", "_acquire", "_acquire_release")[mode] + "_" + order
        key = int(pair)*8 + int(soft)*4 + mode
        if method not in methods:
            methods.add(method)
            result = "std::array<u64,2>{20,21}" if pair else "u64(20)"
            ordinary = "10,12" if pair else "12"
            compare = "12,13,10,11" if pair else "12,10"
            code += f"""
    template<int width, class... Args>
    auto {method}(u64 address, AtomicAction op, Args... args) {{
        static_assert(width==64);
        if(address!=14 || op!=action || expected!={key} || count++) std::abort();
        auto check = [&](std::initializer_list<u64> values){{
            std::array<u64,sizeof...(Args)> got{{u64(args)...}};
            if(!std::equal(got.begin(),got.end(),values.begin(),values.end())) std::abort();
        }};
        if(op==AtomicAction::CompareExchange) check({{{compare},0,1}});
        else check({{{ordinary},0,1}});
        if(fault) throw 1;
        nzcv=7;
        return {result};
    }}
"""
        source = (cli.root/("checked-on-"+order)/row["source"]).read_text()
        assert "s."+method+"<64>" in source, (asm,source)
        second = 1 if action == "CompareExchange" else 2
        tests.append(f"""
    for(bool fault:{{false,true}}){{
        RegisterState s{{}};
        s.expected={key}; s.fault=fault; s.action=AtomicAction::{action};
        try{{ {row['id']}(s); if(fault) std::abort(); }}
        catch(int){{ if(!fault) std::abort(); }}
        if(s.count!=1 || s.nzcv!=(fault?1:7) || s.x0!=(fault?10:20) ||
           s.x1!=(fault?11:{21 if pair and second == 1 else 11}) ||
           s.x2!=(fault?12:{21 if pair and second == 2 else 12}) ||
           s.x3!=13 || s.x4!=14) std::abort();
    }}
""")
    code += "};\n"
    for row in rows:
        code += (cli.root/("checked-on-"+order)/row["source"]).read_text()+"\n"
    (cli.root/"checked.cc").write_text(code+"int main(){\n"+"".join(tests)+"}\n")
    cli.call("ccache", compiler, "-std=c++20", "-c", "checked.cc", "-o", "checked_host.o")
    cli.call(compiler, "checked_host.o", "-o", "checked_host")
    cli.call("./checked_host")


def verify(compiler):
    cases = list(forms())
    assert len(cases) == 64
    cli.check_assembler(cases, "armv9.5-a+the+d128")
    (cli.root/"checked.S").write_text("".join(
        cli.function(f"checked{i}", f".inst {word:#x}\nret")
        for i,(word,*_) in enumerate(cases)))
    for order in ("le","be"):
        cli.call("ccache", "aarch64-linux-gnu-gcc", "-mlittle-endian" if order=="le" else "-mbig-endian",
                 "-c", "checked.S", "-o", "checked.o")
        off = cli.export("checked.o", "checked-off-"+order, 3, profile="arm64+d128")
        assert len(off) == 64 and all(r.get("refused") == "requires_the" for r in off)
        rows = cli.export("checked.o", "checked-on-"+order, profile="arm64+the+d128")
        assert [r["symbol"] for r in rows] == [f"checked{i}" for i in range(64)]
        host(compiler, order, cases, rows)
        cli.record_differential("checked.o", rows, off, 2, oracle="callback")

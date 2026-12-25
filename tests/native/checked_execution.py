# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check generated Read-Check-Write transactions against a per-bit model."""
from pathlib import Path
import struct
import subprocess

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


def flags(bits, old, new, soft, protection, mask, soft_mask):
    # Test permission for each changed bit directly, without constructing
    # effective masks or splitting descriptors into machine words.
    guard = 52 if bits == 64 else 114
    valid = old & 1
    guarded = protection and old >> guard & 1
    hard = software = False
    for bit in range(bits):
        if not ((old ^ new) >> bit & 1):
            continue
        if bit == guard and protection or bit == 0 and guarded:
            hard = True
        if bit == 0 and (valid or not guarded):
            software = True
        if not valid:
            continue
        if bits == 64:
            source = 17 if 18 <= bit <= 49 else bit
            reserved = bit == 0
        else:
            source = 16 if 17 <= bit <= 55 else bit
            reserved = bit in (0, 1, 119, 120, 125, 126) or 56 <= bit <= 90 or 101 <= bit <= 107
        if guarded and (reserved or not (mask >> source & 1)):
            hard = True
        if reserved or (bit == guard and (bits == 128 or protection)) or not (soft_mask >> source & 1):
            software = True
    return 4 * hard + 2 * (not (soft and software))


def vectors(cases, big):
    data = bytearray()
    for _, _, action, pair, soft, _ in cases:
        bits = 128 if pair else 64
        guard = 114 if pair else 52
        full = (1 << bits) - 1

        def words(value, reverse=False):
            parts = (value & (2**64 - 1), value >> 64)
            return parts[::-1] if pair and reverse else parts

        for index in range(768):
            bit = index % 128 % bits
            toggle = 1 << bit
            group = index // 128
            old = (1 << guard | 1, 1 << guard | 1, 1, 0, 1 << guard, full)[group]
            mask = (full, 0, full, 0, full, (1 << 17) | (1 << 16))[group]
            soft_mask = (full, full, 0, full, 0, full ^ mask)[group]
            protection = group != 2
            compare = old if group != 3 else (old ^ toggle)
            operand = old ^ toggle
            if action == "Clear":
                operand = toggle
                new = old & ~operand
            elif action == "Set":
                operand = toggle
                new = old | operand
            else:
                new = operand
            nzcv = (10 if action == "CompareExchange" and compare != old else
                    flags(bits, old, new, soft, protection, mask, soft_mask))
            data.extend(struct.pack("=15Q", *words(old, big), *words(operand, big),
                                    *words(compare, big), *words(mask), *words(soft_mask),
                                    protection, *words(new if nzcv == 2 else old, big), nzcv,
                                    int(action == "CompareExchange")))
    return data


def host(compiler, order, cases, rows):
    code = r"""
#include <algorithm>
#include <cstdio>
#include "abcd/arm64/descriptor_update.h"
using namespace abcd::arm64;
#include <array>
#include <cstdlib>
using u64 = unsigned long long;
enum class AtomicAction { CompareExchange, Clear, Set, Exchange };
struct RegisterState {
    u64 x0=10, x1=11, x2=12, x3=13, x4=14, nzcv=1;
    int expected, count=0;
    bool fault;
    u64 *sample=nullptr;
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
    auto {method}(u64 address, auto update, AtomicAction op, Args... args) {{
        static_assert(width==64);
        if(address!=14 || op!=action || expected!={key} || count++) std::abort();
        if(sample) {{
            const auto* v=sample;
            DescriptorWords old{{v[0],v[1]}};
            const std::array<u64,sizeof...(Args)> values{{u64(args)...}};
            const bool cas=op==AtomicAction::CompareExchange;
            if(cas!=bool(v[14])) std::abort();
            const unsigned offset={2 if pair else 1};
            DescriptorWords operand{{values[0],{ "values[1]" if pair else "0" }}};
            DescriptorWords comparison{{}};
            if(cas) std::copy_n(values.begin()+offset,offset,comparison.begin());
            auto r=update(old,op,operand,comparison,DescriptorControls{{{{v[6],v[7]}},{{v[8],v[9]}},bool(v[10])}});
            if(r.value[0]!=v[11] || r.value[1]!=v[12] || r.nzcv!=v[13] ||
               r.RequiresWrite()!=(v[13]==2)) std::abort();
            nzcv=r.nzcv;
            return { "std::array<u64,2>{v[0],v[1]}" if pair else "u64(v[0])" };
        }}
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
    for(unsigned i=0;i<768;++i){{
        u64 v[15];
        if(std::fread(v,8,15,stdin)!=15) std::abort();
        RegisterState s{{}};
        s.expected={key}; s.action=AtomicAction::{action}; s.sample=v;
        if(v[14]) {{ s.x0=v[4]; s.x1=v[5]; s.x2=v[2]; s.x3=v[3]; }}
        else if({int(pair)}) {{ s.x0=v[2]; s.x2=v[3]; }}
        else s.x2=v[2];
        const auto before=s;
        {row['id']}(s);
        if(s.count!=1 || s.nzcv!=v[13] || s.x0!=v[0] ||
           s.x1!=({int(pair and second==1)}?v[1]:before.x1) ||
           s.x2!=({int(pair and second==2)}?v[1]:before.x2) ||
           s.x3!=before.x3 || s.x4!=before.x4) std::abort();
    }}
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
    cli.call("ccache", compiler, "-std=c++20", "-I", str(Path(__file__).resolve().parents[2]/"include"),
             "-c", "checked.cc", "-o", "checked_host.o")
    cli.call(compiler, "checked_host.o", "-o", "checked_host")
    subprocess.run(["./checked_host"], cwd=cli.root, input=vectors(cases, order=="be"), check=True)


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
        cli.record_differential("checked.o", rows, off, 768, oracle="integer_model",
                                evidence_name="descriptors")

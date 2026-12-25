# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check generated Read-Check-Write transactions against a per-bit model."""
import os
from pathlib import Path
from random import Random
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


NEUTRAL = 16
SAMPLES = 1024 + NEUTRAL


def vectors(cases, big):
    # Ordering suffixes select different callbacks but share the pure data rule.
    cached = {}
    for _, _, action, pair, soft, _ in cases:
        key = action, pair, soft
        if key in cached:
            continue
        data = cached[key] = bytearray()
        random = Random(0x524357)
        outcomes = set()
        mismatches = set()
        saw_wide_write = False
        bits = 128 if pair else 64
        guard = 114 if pair else 52
        full = (1 << bits) - 1

        def words(value, reverse=False):
            parts = (value & (2**64 - 1), value >> 64)
            return parts[::-1] if pair and reverse else parts

        for index in range(SAMPLES):
            if index >= SAMPLES-NEUTRAL:
                # Invalid, unguarded descriptors whose valid and guard bits
                # stay clear. No outcome depends on either permission mask.
                allowed = full ^ (1 | (1 << guard))
                old = random.getrandbits(bits) & allowed
                toggle = random.getrandbits(bits) & allowed
                mask = soft_mask = 0
                protection = True
                compare = old
                if action=="CompareExchange" and index & 1:
                    compare ^= 1 << (65 if pair and index & 2 else 1)
                operand = old ^ toggle
            elif index < 768:
                bit = index % 128 % bits
                toggle = 1 << bit
                group = index // 128
                old = (1 << guard | 1, 1 << guard | 1, 1, 0, 1 << guard, full)[group]
                mask = (full, 0, full, 0, full, (1 << 17) | (1 << 16))[group]
                soft_mask = (full, full, 0, full, 0, full ^ mask)[group]
                protection = group != 2
                compare = old if group != 3 else (old ^ toggle)
                operand = old ^ toggle
            else:
                # Vary both limbs independently. Include valid and invalid
                # descriptors, protected and unprotected, and CAS mismatches
                # confined to either limb even when both updates would fail.
                old, toggle, mask, soft_mask = (random.getrandbits(bits) for _ in range(4))
                protection = bool(index & 1)
                compare = old
                if index % 4 == 2 and action == "CompareExchange":
                    bit = ((index - 768) // 4 * 17) % bits
                    mismatches.add(bit // 64)
                    compare ^= 1 << bit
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
            outcomes.add(nzcv)
            changed = old ^ new
            if nzcv == 2 and changed.bit_count() > 1:
                if not pair or (changed >> 64 and changed & ((1 << 64) - 1)):
                    saw_wide_write = True
            data.extend(struct.pack("=15Q", *words(old, big), *words(operand, big),
                                    *words(compare, big), *words(mask), *words(soft_mask),
                                    protection, *words(new if nzcv == 2 else old, big), nzcv,
                                    int(action == "CompareExchange")))
        assert {2, 6} <= outcomes and (not soft or {0, 4} <= outcomes), (key, outcomes)
        assert saw_wide_write, key
        if action == "CompareExchange":
            assert mismatches == set(range(bits // 64)) and 10 in outcomes, key
        else:
            assert 10 not in outcomes, key
    return b"".join(cached[action,pair,soft] for _,_,action,pair,soft,_ in cases)


def reference_leaf(action, pair):
    # Single-threaded data semantics only. The selected fixtures cannot
    # fail descriptor checks, so only a CAS mismatch inhibits the store.
    code = ["ldp x9,x10,[x4]" if pair else "ldr x9,[x4]", "mov x11,#2"]
    if action=="CompareExchange":
        code.append("cmp x9,x0")
        if pair:
            code.append("ccmp x10,x1,#0,eq")
        code.extend(["b.eq 1f","mov x11,#10","b 2f","1:",
                     "stp x2,x3,[x4]" if pair else "str x2,[x4]","2:"])
    else:
        for i in range(2 if pair else 1):
            src = "x0" if pair and not i else "x2"
            if action=="Exchange":
                code.append(f"mov x{12+i},{src}")
            else:
                op = {"Clear":"bic","Set":"orr"}[action]
                code.append(f"{op} x{12+i},x{9+i},{src}")
        code.append("stp x12,x13,[x4]" if pair else "str x12,[x4]")
    code.append("mov x0,x9")
    if pair:
        code.append("mov x1,x10" if action=="CompareExchange" else "mov x2,x10")
    code.extend(["lsl x11,x11,#28","msr nzcv,x11","ret"])
    return "\n".join(code)


def compare_guest(cases, big, data, pair):
    layout = struct.Struct((">" if big else "<")+"8Q")
    fixtures = bytearray()
    expected = bytearray()
    driver = [".text",".global _start","_start:","adr x19,fixtures"]
    leaves = []
    selected = [i for i,c in enumerate(cases) if c[3]==pair]
    for i in selected:
        action = cases[i][2]
        cas = action=="CompareExchange"
        leaves.append(cli.function(f"checked{i}",reference_leaf(action,pair)))
        for flag in range(NEUTRAL):
            offset = ((i+1)*SAMPLES-NEUTRAL+flag)*120
            v = struct.unpack_from("=15Q",data,offset)
            assert v[13] in (2,10)
            regs = [10,11,12,13]
            if cas:
                regs = [v[4],v[5],v[2],v[3]]
            elif pair:
                regs[0],regs[2] = v[2:4]
            else:
                regs[2] = v[2]
            fixtures.extend(layout.pack(*regs,flag,0,v[0],v[1]))
            regs[0] = v[0]
            if pair:
                regs[1 if cas else 2] = v[1]
            expected.extend(layout.pack(*regs,v[13],0,v[11],v[12]))
        driver.extend([f"mov x20,#{NEUTRAL}","1: ldp x0,x1,[x19]","ldp x2,x3,[x19,#16]",
                       "add x4,x19,#48","ldr x5,[x19,#32]","lsl x5,x5,#28","msr nzcv,x5",
                       f"bl checked{i}","mrs x5,nzcv","lsr x5,x5,#28","str x5,[x19,#32]",
                       "sub x6,x4,x19","cmp x6,#48","b.ne failed","stp x0,x1,[x19]",
                       "stp x2,x3,[x19,#16]","add x19,x19,#64","subs x20,x20,#1","b.ne 1b"])
    (cli.root/"checked_inputs.bin").write_bytes(fixtures)
    driver.extend(["adr x1,fixtures",f"mov x2,#{len(fixtures)}","mov x8,#64",
                   "1: mov x0,#1","svc #0","cmp x0,#0","b.le failed","add x1,x1,x0",
                   "subs x2,x2,x0","b.ne 1b","mov x0,#0","mov x8,#93","svc #0",
                   "failed: mov x0,#1","mov x8,#93","svc #0",".data",".balign 16",
                   'fixtures: .incbin "checked_inputs.bin"'])
    out,version = cli.transfer_guests("checked",big,cases[selected[0]][0],
                                      "\n".join(driver)+"\n","".join(leaves))
    assert len(out)==len(expected)
    for pos in range(0,len(out),layout.size):
        assert out[pos:pos+layout.size]==expected[pos:pos+layout.size], (
            cases[selected[pos//layout.size//NEUTRAL]],big,pos//layout.size%NEUTRAL)
    return version


def host(compiler, order, cases, rows, consumers, data):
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
    u64 x5=5, x6=6, x7=7, x8=8;
    bool n=false, z=false, c=false, v=true;
    bool fault=false;
    void publish(unsigned flags) {
        nzcv=flags;
        n=flags&8; z=flags&4; c=flags&2; v=flags&1;
    }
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
            publish(r.nzcv);
            return { "std::array<u64,2>{v[0],v[1]}" if pair else "u64(v[0])" };
        }}
        auto check = [&](std::initializer_list<u64> values){{
            std::array<u64,sizeof...(Args)> got{{u64(args)...}};
            if(!std::equal(got.begin(),got.end(),values.begin(),values.end())) std::abort();
        }};
        if(op==AtomicAction::CompareExchange) check({{{compare},0,1}});
        else check({{{ordinary},0,1}});
        if(fault) throw 1;
        publish(7);
        return {result};
    }}
"""
        source = (cli.root/("checked-on-"+order)/row["source"]).read_text()
        assert "s."+method+"<64>" in source, (asm,source)
        second = 1 if action == "CompareExchange" else 2
        tests.append(f"""
    for(unsigned i=0;i<{SAMPLES};++i){{
        u64 v[15];
        if(std::fread(v,8,15,stdin)!=15) std::abort();
        RegisterState s{{}};
        s.expected={key}; s.action=AtomicAction::{action}; s.sample=v;
        if(i>={SAMPLES-NEUTRAL}) s.publish(i-{SAMPLES-NEUTRAL});
        if(v[14]) {{ s.x0=v[4]; s.x1=v[5]; s.x2=v[2]; s.x3=v[3]; }}
        else if({int(pair)}) {{ s.x0=v[2]; s.x2=v[3]; }}
        else s.x2=v[2];
        const auto before=s;
        RegisterState observed=s;
        consumer::{row['id']}(observed);
        if(observed.count!=1 || observed.x5!=((v[13]>>3)&1) || observed.x6!=((v[13]>>2)&1) ||
           observed.x7!=((v[13]>>1)&1) || observed.x8!=(v[13]&1)) std::abort();
        {row['id']}(s);
        if(observed.x0!=s.x0 || observed.x1!=s.x1 || observed.x2!=s.x2 ||
           observed.x3!=s.x3 || observed.x4!=s.x4) std::abort();
        if(s.count!=1 || s.nzcv!=v[13] || s.x0!=v[0] ||
           s.x1!=({int(pair and second==1)}?v[1]:before.x1) ||
           s.x2!=({int(pair and second==2)}?v[1]:before.x2) ||
           s.x3!=before.x3 || s.x4!=before.x4) std::abort();
    }}
    for(bool fault:{{false,true}}){{
        RegisterState s{{}};
        s.expected={key}; s.fault=fault; s.action=AtomicAction::{action};
        if(fault) {{
            RegisterState observed=s;
            try{{ consumer::{row['id']}(observed); std::abort(); }}catch(int){{}}
            if(observed.count!=1 || observed.x5!=5 || observed.x6!=6 || observed.x7!=7 ||
               observed.x8!=8 || observed.nzcv!=1 || observed.x0!=10 || observed.x1!=11 ||
               observed.x2!=12 || observed.x3!=13 || observed.x4!=14) std::abort();
        }}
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
    code += "namespace consumer {\n"
    for row in consumers:
        code += (cli.root/("flags-"+order)/row["source"]).read_text()+"\n"
    code += "}\n"
    (cli.root/"checked.cc").write_text(code+"int main(){\n"+"".join(tests)+"}\n")
    cli.call("ccache", compiler, "-std=c++20", "-I", str(Path(__file__).resolve().parents[2]/"include"),
             "-c", "checked.cc", "-o", "checked_host.o")
    cli.call(compiler, "checked_host.o", "-o", "checked_host")
    subprocess.run(["./checked_host"], cwd=cli.root, input=data, check=True)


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
        narrow = cli.export("checked.o","checked-narrow-"+order,3,profile="arm64+the")
        assert len(narrow)==len(rows)
        for case,row,base in zip(cases,rows,narrow):
            assert base["symbol"]==row["symbol"]
            if case[3]:
                assert base.get("refused")=="requires_d128" and "source" not in base
            else:
                assert "source" in base and "refused" not in base
        # Read each architectural flag in generated code after the transaction.
        suffix = "\ncset x5,mi\ncset x6,eq\ncset x7,cs\ncset x8,vs\nret"
        cli.assemble("checked_flags","".join(
            cli.function(f"checked{i}",f".inst {word:#x}"+suffix)
            for i,(word,*_) in enumerate(cases)),big=order=="be")
        consumers = cli.export("checked_flags.o","flags-"+order,profile="arm64+the+d128")
        assert [(r["symbol"],r["id"]) for r in consumers]==[(r["symbol"],r["id"]) for r in rows]
        data = vectors(cases,order=="be")
        host(compiler, order, cases, rows, consumers, data)
        versions = {pair:compare_guest(cases,order=="be",data,pair) for pair in (False,True)}
        if os.environ.get("ABCD_ARM64_EVIDENCE"):
            _, probes = cli.record_differential("checked.o", rows, off, 2, oracle="callback")
            assert len(probes)==len(cases)
            sequence = []
            guests = []
            for p,case in zip(probes,cases):
                version = versions[case[3]]
                sequence.append(dict(p,oracle="qemu_sequence",executions=NEUTRAL,
                                     nzcv_inputs=NEUTRAL,native_available=bool(version)))
                if version:
                    guests.append(dict(p,oracle="qemu",executions=NEUTRAL,
                        runtime=dict(environment="linux-user",version=version,cpus=["max"],
                                     nzcv_inputs=NEUTRAL,observed=["x0","x1","x2","x3","x4","nzcv","memory16"])))
            cli.write_evidence("checked_sequence",order,sequence)
            if guests:
                cli.write_evidence("checked_guest",order,guests)
            cli.write_evidence("descriptors",order,[
                dict(p,oracle="integer_model",executions=SAMPLES,d128_disabled=r.get("refused"),
                     consumed_flags=["n","z","c","v"]) for p,r in zip(probes,narrow)])

# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""LSUI data effects on accessible memory, compared with ordinary EL0 operations."""
import struct
import subprocess
from pathlib import Path

import elf_cli as cli


def ordinary(asm):
    name, operands = asm.split(" ", 1)
    if name.startswith("cas"):
        name = name.removesuffix("t")
    elif name.startswith(("ldtnp", "sttnp")):
        name = name[:2] + "np"
    elif name.endswith("txr"):
        name = name[:-3] + "xr"
    else:
        name = name.replace("t", "", 1)
    return name + " " + operands


def access_table():
    # EL0..EL3 rows indexed by effective NV bits and EL0 host state.
    # Bit n selects privileged permissions for context n.
    table = (0x00, 0x88, 0x0f, 0xff)
    return bytes((table[level] if override != 3 else (0, 255, 255, 255)[level]) >> context & 1
                 for override in range(4) for level in range(4) for context in range(8))


def data_model(asm, values, reserved, big):
    # Work on bytes in increasing address order. Unlike the C++ runtime this
    # reference consumes the assembly operands, never its callback arguments.
    op, args = asm.split(" ", 1)
    result = list(values)
    order = "big" if big else "little"
    memory = bytearray().join(x.to_bytes(8, order) for x in values[8:])
    if op.startswith(("ldtp", "sttp", "ldtnp", "sttnp")):
        start = 0 if "[x3]," in args else 32
        reg = 4 if args.startswith("q") else 0
        count = 4 if reg else 2
        for i in range(count):
            pos = start + 8*i
            if op.startswith("ld"):
                result[reg+i] = int.from_bytes(memory[pos:pos+8], order)
            else:
                memory[pos:pos+8] = values[reg+i].to_bytes(8, order)
        if args.endswith("!") or "[x3]," in args:
            result[3] += 32
    elif op.startswith("cas"):
        count = 2 if op.startswith("casp") else 1
        result[:count] = values[8:8+count]
        if values[:count] == result[:count]:
            result[8:8+count] = values[2:2+count]
        return tuple(result)
    else:
        size = 4 if "w0," in args else 8
        old = int.from_bytes(memory[:size], order)
        if op.startswith("st"):
            assert op.endswith("txr")
            result[2] = int(not reserved)
            new = values[0] if reserved else old
        else:
            result[0] = old
            if op.endswith("txr"):
                new = old
            elif op.startswith("ldtadd"):
                new = old + values[1]
            elif op.startswith("ldtclr"):
                new = old & ~values[1]
            elif op.startswith("ldtset"):
                new = old | values[1]
            else:
                assert op.startswith("swpt")
                new = values[1]
        memory[:size] = (new % (1 << (8*size))).to_bytes(size, order)
    result[8:] = struct.unpack((">" if big else "<")+"8Q", memory)
    return tuple(result)


def guest(cases, big):
    # Each fixture occupies 16 words. The first half holds X0-X3 and Q0-Q1,
    # the second half is a private, aligned memory window. Keep an independent
    # base for reading back post-index writes. Seed or clear the reservation
    # immediately before STXR, without intervening memory operations.
    program = [".global _start", "_start:", "ldr x19,=fixtures"]
    fixtures = []
    leaves = []
    for index,(_, asm, *_) in enumerate(cases):
        operation = ordinary(asm)
        leaves.append(cli.function(f"transfer{index}",operation+"\nret"))
        for i in range(4):
            x = [0xffeeddccbbaa9988, 0x8877665544332211, 0x13579bdf12345678, 0xabcdef0187654321]
            mem = [x[0] ^ (i & 1), x[1] ^ (i >> 1), 2, 3,
                   0x1234123412341234, 0xfedcba9876543210, 6, 7]
            if i == 3:
                mem[0] = 2**64 - 1
            if "[x3" in asm:
                x[3] = 0
            fixtures.append(x + [11, 22, 33, 44] + mem)
            program.extend(["ldp x0,x1,[x19]", "ldp x2,x3,[x19,#16]",
                            "ldp q0,q1,[x19,#32]", "add x4,x19,#64"])
            base = "[x3" in asm
            if base:
                program.append("mov x3,x4")
            if operation.startswith("st") and "xr " in operation:
                wide = "x0," in operation
                program.append(("ldxr x5,[x3]" if wide else "ldxr w5,[x3]") if i & 1 else "clrex")
            program.extend([f"bl transfer{index}", "clrex", "add x5,x19,#64",
                            "cmp x4,x5", "b.ne failed"])
            if base:
                program.append("sub x3,x3,x4")
            program.extend(["stp x0,x1,[x19]", "stp x2,x3,[x19,#16]",
                            "stp q0,q1,[x19,#32]", "add x19,x19,#128"])
    program.extend(["ldr x1,=fixtures", f"mov x2,#{128*len(fixtures)}", "mov x8,#64",
                    "1: mov x0,#1", "svc #0", "cmp x0,#0", "b.le failed", "add x1,x1,x0",
                    "subs x2,x2,x0", "b.ne 1b", "mov x0,#0", "mov x8,#93", "svc #0",
                    "failed: mov x0,#1", "mov x8,#93", "svc #0",
                    ".data", ".balign 16", "fixtures:"])
    program.extend(".quad " + ",".join(map(str, values)) for values in fixtures)
    out,version = cli.transfer_guests("lsui",big,cases[0][0],"\n".join(program)+"\n",
                                      "".join(leaves),arch="armv8.1-a+lse",cpu="max")
    assert len(out) == 128*len(fixtures)
    return fixtures, list(struct.iter_unpack((">" if big else "<")+"16Q", out)), version


STATE = r"""
#ifdef NDEBUG
#error LSUI differential checks require assertions
#endif
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <array>
#include "abcd/native/vector.h"
#include "abcd/arm64/access_context.h"
using namespace abcd::arm64;
using u64 = unsigned long long;
using u32 = std::uint32_t;
using Pair = std::array<u64,2>;
enum class AtomicAction { Add, Clear, Set, Exchange, CompareExchange };
struct RegisterState {
    u64 x0, x1, x2, x3, x4=0;
    std::array<Pair,32> vectors{};
    u64 memory[8];
    bool reserved;
    AccessContext context{};
    bool privileged_only=false;
    unsigned requests=0;
    struct Denied {};
    void authorize() {
        ++requests;
        assert(requests==1);
        const auto selected=context.ResolveDataPrivilege(true);
        if ((selected==DataPrivilege::kPrivileged)!=privileged_only) throw Denied{};
    }
    Pair lanes(Pair p) const { return big ? Pair{p[1],p[0]} : p; }
    template<unsigned bits> auto read(u64 a) {
        assert(a%8==0 && a+bits/8<=64);
        const auto i=a/8;
        if constexpr(bits==128) return lanes({memory[i],memory[i+1]});
        else if constexpr(bits==32) return u64(u32(memory[i]>>(big?32:0)));
        else return memory[i];
    }
    template<unsigned bits, class T> void write(u64 a,T value) {
        assert(a%8==0 && a+bits/8<=64);
        const auto i=a/8;
        if constexpr(bits==128) {
            auto p=lanes(value);
            memory[i]=p[0]; memory[i+1]=p[1];
        } else if constexpr(bits==32) {
            const unsigned shift=big?32:0;
            memory[i]=(memory[i]&~(0xffffffffull<<shift))|(u64(u32(value))<<shift);
        } else memory[i]=value;
    }
    template<unsigned bits> auto modify(u64 a,AtomicAction op,u64 v,u64 expected=0) {
        const auto old=read<bits>(a);
        switch(op) {
            case AtomicAction::Add: write<bits>(a,old+v); break;
            case AtomicAction::Clear: write<bits>(a,old&~v); break;
            case AtomicAction::Set: write<bits>(a,old|v); break;
            case AtomicAction::Exchange: write<bits>(a,v); break;
            case AtomicAction::CompareExchange: if(old==expected) write<bits>(a,v); break;
        }
        return old;
    }
"""


def callback(name):
    if "atomic" in name:
        if "_pair" in name:
            return """assert(op==AtomicAction::CompareExchange);
            Pair old{read<bits>(a),read<bits>(a+8)};
            if(old==Pair{v,w}) {write<bits>(a,x); write<bits>(a+8,y);}
            return old;""", "AtomicAction op,u64 x,u64 y,u64 v,u64 w,"
        return "return modify<bits>(a,op,x);", "AtomicAction op,u64 x,"
    if "exclusive" in name:
        if name.startswith("load"):
            return "return read<bits>(a);", ""
        return "if(reserved) write<bits>(a,x); return unsigned(!reserved);", "u64 x,"
    if name.startswith("load"):
        return "return std::array{read<bits>(a),read<bits>(a+bits/8)};", ""
    return "write<bits>(a,x); write<bits>(a+bits/8,y);", "auto x,auto y,"


def verify(compiler, order, cases, rows, off, sources):
    big = order == "be"
    fixtures, expected, version = guest(cases, big)
    code = f"constexpr bool big={int(big)};\n" + STATE
    for name in sorted({case[2] for case in cases}):
        body, params = callback(name)
        if "atomic" in name and "_pair" not in name:
            # The final two arguments are access descriptors, already checked
            # by the independent callback and fault tests.
            code += (f"template<unsigned bits> auto {name}_{order}(u64 a,AtomicAction op,"
                     "u64 x,u64 v,bool,bool){ authorize(); return modify<bits>(a,op,x,v); }\n")
        code += f"template<unsigned bits> auto {name}_{order}(u64 a,{params}bool,bool){{authorize(); {body}}}\n"
    code += "};\n" + "\n".join(sources)
    code += "\nint main(){ using F=void(*)(RegisterState&); F runs[]={" + ",".join(
        row["id"] for row in rows) + r"""};
    unsigned char expected_privilege[128];
    assert(std::fread(expected_privilege,1,128,stdin)==128);
    for(auto run:runs) for(int i=0;i<4;++i) {
        u64 v[16];
        assert(std::fread(v,8,16,stdin)==16);
        RegisterState s{v[0],v[1],v[2],v[3]};
        s.vectors[0]=s.lanes({v[4],v[5]}); s.vectors[1]=s.lanes({v[6],v[7]});
        for(unsigned j=0;j<8;++j) s.memory[j]=v[8+j];
        s.reserved=i&1;
        u64 expected[16];
        assert(std::fread(expected,8,16,stdin)==16);
        for(unsigned j=0;j<128;++j) for(bool privileged:{false,true}) {
            auto trial=s;
            trial.context={ExceptionLevel((j>>3)&3),std::uint8_t(j&3),bool(j&4),
                           bool(j&32),bool(j&64)};
            trial.privileged_only=privileged;
            const bool allowed=expected_privilege[j]==privileged;
            try { run(trial); assert(allowed); }
            catch(RegisterState::Denied&) { assert(!allowed); }
            const auto* ref=allowed ? expected : v;
            assert(trial.requests==1 && trial.x0==ref[0] && trial.x1==ref[1] &&
                   trial.x2==ref[2] && trial.x3==ref[3] && trial.x4==0);
            for(unsigned k=0;k<4;++k) assert(trial.lanes(trial.vectors[k/2])[k%2]==ref[4+k]);
            for(unsigned k=0;k<8;++k) assert(trial.memory[k]==ref[k+8]);
        }
        run(s);
        assert(s.requests==1 && s.x4==0);
        v[0]=s.x0; v[1]=s.x1; v[2]=s.x2; v[3]=s.x3;
        for(unsigned j=0;j<4;++j) v[4+j]=s.lanes(s.vectors[j/2])[j%2];
        for(unsigned j=0;j<8;++j) v[8+j]=s.memory[j];
        assert(std::fwrite(v,8,16,stdout)==16);
    }
}
"""
    (cli.root/"accessible.cc").write_text(code)
    cli.call("ccache", compiler, "-std=c++20", "-I", str(Path(__file__).resolve().parents[2]/"include"),
             "-c", "accessible.cc", "-o", "accessible.o")
    cli.call(compiler, "accessible.o", "-o", "accessible")
    data = bytearray(access_table())
    for i, values in enumerate(fixtures):
        asm = cases[i//4][1]
        model = data_model(asm, values, i & 1, big)
        assert model == expected[i], (order, asm, i%4, model, expected[i])
        data.extend(struct.pack("=32Q", *values, *model))
    actual = subprocess.check_output([cli.root/"accessible"], cwd=cli.root, input=data)
    assert len(actual) == 128*len(fixtures)
    for i, got in enumerate(struct.iter_unpack("=16Q", actual)):
        assert got == expected[i], (order, cases[i//4][1], i%4, got, expected[i])
    cli.record_transfer_guests("lsui",rows,off,4,version,
                               ["x0","x1","x2","x3","x4","v0","v1","memory64"],"accessible")
    cli.record_differential("lsui.o", rows, off, 1024, oracle="integer_model",
                            evidence_name="privilege")

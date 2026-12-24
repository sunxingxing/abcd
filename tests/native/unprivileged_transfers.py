# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Exercise LSUI callback arguments and fault boundaries without guest support."""
from pathlib import Path
import struct
import subprocess

import elf_cli as cli


def transfers():
    for load in (0, 1):
        prefix = "ld" if load else "st"
        call = "load_unprivileged" if load else "store_unprivileged"
        for vector, reg in enumerate("xq"):
            for mode, address in enumerate(("[x3,#32]", "[x3],#32", "[x3,#32]", "[x3,#32]!")):
                name = prefix + ("tp" if mode else "tnp")
                word = (0xe8000460 | vector << 26 | mode << 23 | load << 22 |
                        (4 >> vector) << 15)
                callback = call + "_pair" + ("" if mode else "_non_temporal")
                yield (word, f"{name} {reg}0,{reg}1,{address}", callback,
                       64 << vector, 64 if mode == 1 else 96, 96 if mode & 1 else 64,
                       "" if load else "10,11,12,13" if vector else "1,2",
                       ("vector" if vector else "pair") if load else "")
        for wide, reg in enumerate("wx"):
            for ordered in (0, 1):
                name = prefix + (("a" if load else "l") if ordered else "") + "txr"
                word = (0x89007c60 | wide << 30 | load << 22 |
                        (31 if load else 2) << 16 | ordered << 15)
                callback = call + "_exclusive"
                if ordered:
                    callback += "_acquire" if load else "_release"
                args = "" if load else "w2,"
                yield (word, f"{name} {args}{reg}0,[x3]", callback, 32 << wide,
                       64, 64, "" if load else "1", "scalar" if load else "status")
    for mode, suffix in enumerate(("", "l", "a", "al")):
        order = ("", "_release", "_acquire", "_acquire_release")[mode]
        for pair in (0, 1):
            name = ("casp" if pair else "cas") + suffix + "t"
            word = 0x49807c82 | (1-pair) << 31 | (mode >> 1) << 22 | (mode & 1) << 15
            args = "x0,x1,x2,x3" if pair else "x0,x2"
            callback = "atomic_unprivileged" + ("_pair" if pair else "") + order
            yield (word, f"{name} {args},[x4]", callback, 64, 64, 64,
                   "5,3,64,1,2" if pair else "5,3,1", "pair" if pair else "scalar")
        for wide, reg in enumerate("wx"):
            for action, name, tag in ((0, "ldtadd", 1), (1, "ldtclr", 2),
                                      (3, "ldtset", 3), (8, "swpt", 4)):
                word = 0x19210460 | wide << 30 | mode << 22 | action << 12
                yield (word, f"{name}{suffix} {reg}1,{reg}0,[x3]",
                       "atomic_unprivileged" + order, 32 << wide, 64, 64,
                       f"{tag},2", "scalar")


HEADER = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <vector>
#include "abcd/native/vector.h"
using u32 = std::uint32_t;
using u64 = unsigned long long;
using Pair = std::array<u64,2>;
enum class AtomicAction { Add=1, Clear, Set, Exchange, CompareExchange };
struct RegisterState {
    u64 x0=1, x1=2, x2=3, x3=64, x4=64;
    std::array<Pair,32> vectors{{{10,11},{12,13}}};
    std::vector<u64> seen;
    bool deny=false;
    void record(Pair v) { record(v[0]); record(v[1]); }
    template<class T> void record(T v) { seen.push_back(u64(v)); }
"""
CHECK = r"""
};
void check(void (*run)(RegisterState&), std::vector<u64> args, u64 base,
           u64 first, u64 second, u64 status, bool vector) {
    for(bool deny : {true,false}) {
        RegisterState s, expected;
        s.deny=deny;
        try { run(s); assert(!deny); } catch(int e) { assert(deny && e==1); }
        assert(s.seen==args);
        if(!deny) {
            expected.x0=first; expected.x1=second; expected.x2=status; expected.x3=base;
            if(vector) { expected.vectors[0]={21,22}; expected.vectors[1]={23,24}; }
        }
        assert(s.x0==expected.x0 && s.x1==expected.x1 && s.x2==expected.x2 &&
               s.x3==expected.x3 && s.x4==expected.x4 && s.vectors==expected.vectors);
    }
}
"""


def check_assembler(cases):
    # Keep .inst coverage on older toolchains. If the assembler advertises
    # LSUI, every mnemonic must independently produce the exact probe word.
    assembler = "aarch64-linux-gnu-as"
    arch = "-march=armv9.6-a+lsui"
    (cli.root/"empty.s").write_text(".text\n")
    support = subprocess.run([assembler, arch, "empty.s", "-o", "empty.o"],
                             cwd=cli.root, capture_output=True)
    if support.returncode:
        print("LSUI assembler cross-check unavailable", support.stderr.decode())
        return
    (cli.root/"cross.s").write_text(".text\n" + "".join(asm+"\n" for _, asm, *_ in cases))
    cli.call(assembler, arch, "cross.s", "-o", "cross.o")
    cli.call("aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", "cross.o", "cross.bin")
    words = struct.unpack("<64I", (cli.root/"cross.bin").read_bytes())
    for (word, asm, *_), ref in zip(cases, words):
        assert word == ref, (asm, hex(word), hex(ref))


def verify(compiler):
    cases = list(transfers())
    assert len({word for word, *_ in cases}) == len(cases) == 64
    check_assembler(cases)
    (cli.root/"lsui.S").write_text("".join(
        cli.function(f"transfer{i}", f".inst {word:#x}\nret")
        for i, (word, *_) in enumerate(cases)))
    for order in ("le", "be"):
        cli.call("ccache", "aarch64-linux-gnu-gcc",
                 "-mbig-endian" if order == "be" else "-mlittle-endian",
                 "-c", "lsui.S", "-o", "lsui.o")
        off = cli.export("lsui.o", "disabled-"+order, 3, profile="arm64+lse128")
        assert len(off) == len(cases) and all(r.get("refused") == "requires_lsui" for r in off)
        rows = cli.export("lsui.o", "enabled-"+order, profile="arm64+lsui")
        assert [r["symbol"] for r in rows] == [f"transfer{i}" for i in range(len(cases))]
        methods, sources, checks = {}, [], []
        for row, (_, asm, call, bits, address, base, inputs, result) in zip(rows, cases):
            name = call + "_" + order
            text = (cli.root/("enabled-"+order)/row["source"]).read_text()
            assert text.count(f"s.{name}<{bits}>(") == 1, (asm, text)
            sources.append(text)
            returns = "return 21ull;"
            if "_pair" in call:
                returns = ("if constexpr(bits==128) return std::array<Pair,2>{{{21,22},{23,24}}};"
                           "else return Pair{21,22};")
            methods[name] = f"""
    template<unsigned bits, class... Args> auto {name}(Args... args) {{
        record(bits); (record(args), ...);
        if(deny) throw 1;
        {returns}
    }}
"""
            values = {"scalar": "21,2,3", "pair": "21,22,3", "status": "1,2,21"}
            args = f"{bits},{address}," + (inputs + "," if inputs else "") + "0,1"
            checks.append(f"check({row['id']},{{{args}}},{base},"
                          f"{values.get(result,'1,2,3')},{int(result=='vector')});")
        code = HEADER + "".join(methods.values()) + CHECK + "\n".join(sources)
        (cli.root/"lsui.cc").write_text(code + "\nint main(){\n" + "\n".join(checks) + "\n}\n")
        cli.call("ccache", compiler, "-std=c++20", "-I", str(Path(__file__).resolve().parents[2]/"include"),
                 "-c", "lsui.cc", "-o", "lsui-host.o")
        cli.call(compiler, "lsui-host.o", "-o", "lsui-host")
        cli.call(cli.root/"lsui-host")
        cli.record_differential("lsui.o", rows, off, 2, host_callback=True)

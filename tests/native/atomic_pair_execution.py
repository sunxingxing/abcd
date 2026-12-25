# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Single-threaded ARM64 LSE128 values, fault boundaries and callback order."""

from pathlib import Path
import shutil
import signal
import struct
import subprocess
import sys
import tempfile

import elf_cli as cli


def cases():
    for mnemonic, action in (("swpp", "Exchange"), ("ldclrp", "Clear"),
                             ("ldsetp", "Set")):
        for suffix, order in (("", ""), ("a", "_acquire"), ("l", "_release"),
                              ("al", "_acquire_release")):
            # Include an odd start, nonconsecutive sources and base aliases.
            for first, second in ((1, 0), (0, 4), (3, 1), (0, 3)):
                yield f"{mnemonic}{suffix} x{first},x{second},[x3]", action, order


def assemble(name, code, big):
    (cli.root / (name+".S")).write_text(code)
    cli.call("ccache", "aarch64-linux-gnu-gcc",
             "-mbig-endian" if big else "-mlittle-endian",
             "-Wa,-march=armv9.4-a+lse128", "-c", name+".S", "-o", name+".o")


def guest(big, count):
    # Save the original base in X19. Either transfer may also replace X3.
    setup = [".global _start", "_start:", "ldr x19,=cell", "ldr x20,=results"]
    for i in range(count):
        setup.extend(["ldr x0,=0x01457ef88aaac5fe", "ldr x1,=0xf1eb9a8093997609",
                      "ldr x4,=0xabcdeffedcba0102", "mov x3,x19",
                      "ldr x5,=0xdeadbeef11223344", "ldr x6,=0x76543210fedcba98",
                      "stp x5,x6,[x19]", f"bl pair{i}", "ldp x5,x6,[x19]",
                      "stp x0,x1,[x20],#16", "stp x3,x4,[x20],#16",
                      "stp x5,x6,[x20],#16"])
    setup.extend(["mov x0,#1", "ldr x1,=results", f"mov x2,#{48*count}",
                  "mov x8,#64", "svc #0", "mov x0,#0", "mov x8,#93", "svc #0",
                  ".data", ".balign 16", "cell: .skip 16", f"results: .skip {48*count}"])
    assemble("start", "\n".join(setup)+"\n", big)
    cli.call("aarch64-linux-gnu-ld", "-EB" if big else "-EL", "-static",
             "start.o", "pairs.o", "-o", "guest")
    out = subprocess.check_output(["qemu-aarch64_be" if big else "qemu-aarch64",
                                   "-cpu", "max", "guest"], cwd=cli.root)
    assert len(out) == 48*count
    return list(struct.iter_unpack((">" if big else "<")+"6Q", out))


HOST = r"""
#include <array>
#include <cassert>
using u64 = unsigned long long;
enum class AtomicAction { Exchange, Clear, Set };
struct RegisterState {
    u64 x0=0x01457ef88aaac5feull, x1=0xf1eb9a8093997609ull, x3, x4=0xabcdeffedcba0102ull;
    // Words in increasing address order, decoded in target byte order.
    std::array<u64,2> words{0xdeadbeef11223344ull,0x76543210fedcba98ull};
    bool fault=false;
    unsigned calls=0;
    auto snapshot() const { return std::array{x0,x1,x3,x4,words[0],words[1]}; }
    template<unsigned bits>
    auto update(u64 address, AtomicAction action, u64 a, u64 b, bool stack, bool tag) {
        static_assert(bits==64);
        assert(address==BASE && !stack && tag && calls==0);
        ++calls;
        if(fault) throw 1;
        auto old=words;
        auto replace=[&](u64 x,u64 y){
            return action==AtomicAction::Clear ? x & ~y :
                   action==AtomicAction::Set ? x | y : y;
        };
        words={replace(old[0],a),replace(old[1],b)};
        return old;
    }
"""
CHECK = r"""
};
void check(void (*run)(RegisterState&), std::array<u64,6> expected) {
    RegisterState s;
    s.x3=BASE;
    auto failed=s;
    failed.fault=true;
    try { run(failed); assert(false); } catch(int) {
        assert(failed.calls==1 && failed.snapshot()==s.snapshot());
    }
    run(s);
    assert(s.calls==1 && s.snapshot()==expected);
}
"""


def check_abi(big, endian):
    # Both destinations invalidate caller-visible state. The whole atomic
    # interval invalidates a save even if only its second half overlaps.
    probes = [
        ("swpp x1,x19,[x3]", "preserved_register_modified"),
        ("ldsetp x18,x1,[x3]", "platform_register_modified"),
        ("ldclrp x0,x30,[x3]", "link_register_modified"),
        ("sub sp,sp,#16\nstr x19,[sp,#8]\nswpp x0,x1,[sp]\n"
         "mov x19,x0\nldr x19,[sp,#8]\nadd sp,sp,#16", "preserved_register_modified"),
        ("str x19,[sp,#-16]!\nldclrp x1,x19,[x3]\nldr x19,[sp],#16",
         "preserved_register_modified"),  # X3 might alias the save.
        ("sub sp,sp,#32\nstr x19,[sp,#16]\nstp x1,x19,[sp]\nldclrp x1,x19,[sp]\n"
         "ldr x19,[sp,#16]\nadd sp,sp,#32", None),
        ("sub sp,sp,#16\nstp x0,x1,[sp]\nldsetpal x1,x0,[sp]\nadd sp,sp,#16", None),
    ]
    assemble("abi", "".join(cli.function(f"abi{i}", code+"\nret")
                            for i,(code,_) in enumerate(probes)), big)
    rows = cli.export("abi.o", "abi-"+endian, 3, profile="arm64+lse128")
    assert len(rows)==len(probes)
    for row, (code, reason) in zip(rows, probes):
        assert row.get("refused")==reason and ("source" in row)==(reason is None), (code,row)
    text = (cli.root/("abi-"+endian)/rows[-1]["source"]).read_text()
    assert "atomic_pair_acquire_release_"+endian in text and ", true, false)" in text, text


def compare(big):
    endian = "be" if big else "le"
    check_abi(big, endian)
    probes = list(cases())
    program = "".join(cli.function(f"pair{i}", text+"\nret")
                      for i, (text, _, _) in enumerate(probes))
    assemble("pairs", program, big)
    off = cli.export("pairs.o", "prior-"+endian, 3, profile="arm64+lse")
    assert len(off)==len(probes) and all(r.get("refused")=="requires_lse128" for r in off)
    rows = cli.export("pairs.o", "on-"+endian, profile="arm64+lse128")
    assert [row["symbol"] for row in rows] == [f"pair{i}" for i in range(len(probes))]
    expected = guest(big, len(probes))
    # Derive the base independently of any observed result or alias choice.
    symbols = cli.call("aarch64-linux-gnu-nm", "--defined-only", "guest").splitlines()
    [base] = [int(line.split()[0], 16) for line in symbols if line.endswith(" cell")]
    code = f"constexpr auto BASE = {base}ull;\n"+HOST
    for order in sorted({order for _, _, order in probes}):
        code += f"""
    template<unsigned bits, class... Args>
    auto atomic_pair{order}_{endian}(Args... args) {{
        return update<bits>(args...);
    }}
"""
    code += CHECK
    checks = []
    for row, (_, action, order), values in zip(rows, probes, expected):
        text = (cli.root / ("on-"+endian) / row["source"]).read_text()
        assert text.count(f"s.atomic_pair{order}_{endian}<64>(")==1, text
        assert "AtomicAction::"+action in text, text
        code += text+"\n"
        checks.append("check("+row["id"]+",{"+",".join(f"{v}ull" for v in values)+"});")
    (cli.root/"host.cc").write_text(code+"int main(){\n"+"\n".join(checks)+"\n}\n")
    cli.call("ccache", sys.argv[2], "-std=c++20", "-O2", "-c", "host.cc", "-o", "host.o")
    cli.call(sys.argv[2], "host.o", "-o", "host")
    cli.call("./host")
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    version = cli.call(emulator, "--version").splitlines()[0]
    fields = ["x0","x1","x3","x4","memory16"]
    cli.record_differential("pairs.o", rows, off, 1,
                            runtime=(version, {"max":len(rows)}, dict(observed=fields)))
    print("LSE128", endian, len(rows), "values and injected faults")


def require_support():
    # Probe the tools independently of the functions under test.
    result = subprocess.run(["aarch64-linux-gnu-as", "-march=armv9.4-a+lse128",
                             "-o", "probe.o", "-"], cwd=cli.root, input=b"""
.global _start
_start:
    sub sp,sp,#16
    stp xzr,xzr,[sp]
    swpp x0,x1,[sp]
    mov x8,#93
    svc #0
""")
    if result.returncode:
        print("assembler lacks LSE128 support")
        sys.exit(77)
    for arch in ("armv8-a", "armv9.4-a+nolse128"):
        (cli.root/"disabled.S").write_text("swpp x0,x1,[sp]\n")
        cli.call("ccache", "aarch64-linux-gnu-gcc", "-Wa,-march="+arch,
                 "-c", "disabled.S", "-o", "disabled.o", code=1)
    cli.call("aarch64-linux-gnu-ld", "-static", "probe.o", "-o", "probe")
    result = subprocess.run(["qemu-aarch64", "-cpu", "max", "probe"], cwd=cli.root)
    if result.returncode == -signal.SIGILL:
        print("emulator lacks LSE128 support")
        sys.exit(77)
    result.check_returncode()


if __name__ == "__main__":
    cli.cli = Path(sys.argv[1]).resolve()
    for tool in ("ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-as",
                 "aarch64-linux-gnu-ld", "qemu-aarch64", "qemu-aarch64_be"):
        if not shutil.which(tool):
            print("missing", tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as work:
        cli.root = Path(work)
        require_support()
        compare(False)
        compare(True)

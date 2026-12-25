# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare single memory instructions in Linux user mode, including writeback."""
import os
from pathlib import Path
import shutil
import struct
import subprocess

import elf_cli as cli


def gate(body):
    for prefix, feature in (("ldapr", "rcpc"), (("ldapur", "stlur"), "rcpc2"),
                            (("ldlar", "stllr"), "lor")):
        if body.startswith(prefix):
            return "requires_" + feature
    return None


def inputs(body, trial, big):
    regs = (0xabcd1234cafe8123, 0x0123456789abcdef, 1, 0, 0x01239876, 0xabcdef12)
    memory = bytearray((i * 37 + 71 + trial * 128) % 256 for i in range(48))
    op, operands = body.split()
    setup, reserve = "clrex", 0
    if op.startswith("cas"):
        first = int(operands[1])
        width = 1 if op.endswith("b") else 2 if op.endswith("h") else 4 if operands[0]=="w" else 8
        end = 16
        for index in range(first, first + (2 if op.startswith("casp") else 1)):
            memory[end:end+width] = regs[index].to_bytes(8, "little")[:width][::(-1 if big else 1)]
            end += width
        memory[end-1] ^= trial  # CASP mismatch only in the second element.
    if trial and op.startswith(("stxr", "stlxr", "stxp", "stlxp")):
        reg = operands.split(",")[1][0]
        if op.endswith("p"):
            setup = f"ldxp {reg}10,{reg}11,[x3]"
            reserve = 8 if reg=="w" else 16
        else:
            suffix = op[-1] if op[-1] in "bh" else ""
            setup = f"ldxr{suffix} {reg}10,[x3]"
            reserve = {"b":1, "h":2, "":4 if reg=="w" else 8}[suffix]
    return regs, memory, setup, reserve


def compile_host(compiler, folder, rows):
    code = Path(__file__).with_name("memory_state.inc").read_text()
    code += "\n".join((cli.root/folder/r["source"]).read_text() for r in rows)
    code += "\nint main() {\n  Procedure cases[] = {" + ",".join(
        f"function_{i}" for i in range(len(rows))) + "};\n"
    code += """
  u64 args[8];
  while (fread(args, sizeof(args), 1, stdin)) {
    RegisterState s;
    s.x0 = args[2]; s.x1 = args[3]; s.x2 = args[4];
    s.x8 = args[6]; s.x9 = args[7];
    if (fread(s.memory.data(), 48, 1, stdin) != 1) return 1;
    if (args[1]) s.reserve(s.x3, args[1]);
    cases[args[0]](s);
    if (s.sp != 128) return 2;
    u64 result[] = {s.x0, s.x1, s.x2, s.x3 - 16, s.x8, s.x9};
    fwrite(result, sizeof(result), 1, stdout);
    fwrite(s.memory.data(), 48, 1, stdout);
  }
}
"""
    (cli.root/"transfer.cc").write_text(code)
    cli.call("ccache", compiler, "-std=c++20", "-O2", "-c", "transfer.cc", "-o", "host-transfer.o")
    cli.call(compiler, "host-transfer.o", "-o", "host-transfer")


def compare(bodies, big, emulator, cpu):
    order = ">6Q" if big else "<6Q"
    guest, host = bytearray(), bytearray()
    program = [".text\n.global _start\n_start:\nmov x21,sp\nadr x20,results"]
    for i, body in enumerate(bodies):
        for trial in (0, 1):
            regs, memory, setup, reserve = inputs(body, trial, big)
            guest += struct.pack(order, *regs) + memory
            host += struct.pack("<8Q", i, reserve, *regs) + memory
            program.append(f"""ldp x0,x1,[x20]
ldr x2,[x20,#16]
ldp x8,x9,[x20,#32]
add x3,x20,#64
mov x4,x3
{setup}
bl transfer{i}
cmp sp,x21
b.ne fail
sub x3,x3,x4
stp x0,x1,[x20]
stp x2,x3,[x20,#16]
stp x8,x9,[x20,#32]
add x20,x20,#96""")
    program.append(f"""mov x0,#1
adr x1,results
ldr x2,={len(guest)}
mov x8,#64
svc 0
mov x0,#0
b done
fail: mov x0,#1
done: mov x8,#93
svc 0
.data
.balign 16
results: .incbin "transfer.bin"
""")
    (cli.root/"transfer.bin").write_bytes(guest)
    cli.assemble("transfer_start", "\n".join(program), big=big)
    cli.call("aarch64-linux-gnu-ld", "-EB" if big else "-EL", "-static", "-o", "guest-transfer",
             "transfer_start.o", "transfers.o")
    raw = subprocess.check_output([emulator, "-cpu", cpu, "guest-transfer"], cwd=cli.root)
    actual = subprocess.check_output(["./host-transfer"], input=host, cwd=cli.root)
    assert len(raw)==len(actual)==len(guest)
    for offset in range(0, len(raw), 96):
        body, trial = bodies[offset//192], offset//96 % 2
        regs = struct.unpack_from(order, raw, offset)
        memory = raw[offset+48:offset+96]
        if body.startswith("cas"):
            assert (memory != guest[offset+48:offset+96]) == (trial==0)
        if body.startswith(("stxr", "stlxr", "stxp", "stlxp")):
            assert regs[2]==1-trial
        expected = struct.pack("<6Q", *regs) + memory
        got = actual[offset:offset+96]
        assert expected==got, (body, emulator, cpu, trial, expected.hex(), got.hex())


def verify(compiler, scalar, atomic):
    cases = {body:gate(body) for body in scalar}
    cases.update(dict.fromkeys(atomic, "requires_lse"))
    bodies = sorted(cases, key=lambda b: cases[b] is not None)
    profiles = {"cortex-a53":list(cases.values()).count(None), "max":len(bodies)}
    program = "".join(cli.function(f"transfer{i}", b+"\nret") for i,b in enumerate(bodies))
    for big, emulator in ((False, "qemu-aarch64"), (True, "qemu-aarch64_be")):
        if not shutil.which(emulator) and not os.environ.get("ABCD_ARM64_EVIDENCE"):
            print("missing", emulator)
            continue
        folder = "transfer-be" if big else "transfer-le"
        cli.assemble("transfers", program, "armv8.5-a", big=big)
        rows = cli.export("transfers.o", folder, profile="arm64+lor+rcpc2+lse")
        off = cli.export("transfers.o", folder+"-base", 3)
        assert len(rows)==len(off)==len(bodies)
        for i, body in enumerate(bodies):
            assert rows[i]["symbol"]==off[i]["symbol"]==f"transfer{i}"
            assert off[i].get("refused")==cases[body] and "source" in rows[i], (body, off[i])
        compile_host(compiler, folder, rows)
        for cpu, count in profiles.items():
            compare(bodies[:count], big, emulator, cpu)
        version = cli.call(emulator, "--version").splitlines()[0]
        fields = ["x0","x1","x2","x3_delta","x8","x9","sp","memory48"]
        cli.record_differential("transfers.o", rows, off, 2,
                                runtime=(version, profiles, dict(observed=fields)))

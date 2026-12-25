# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Build freestanding comparisons alongside the exact self-built input object."""
import os
import shutil

import elf_cli as cli


def available():
    if shutil.which("clang++"):
        return True
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        raise RuntimeError("same-process execution evidence requires Clang with an Arm target")
    print("No cross Clang for same-process comparison")
    return False


def run(name, original, source, program, order="le", text_address=None):
    big = order == "be"
    (cli.root/(name+".cc")).write_text(source)
    (cli.root/(name+".S")).write_text(
        ".text\n.global _start\n_start:\nbl compare\nmov x8,93\nsvc 0\n"+program+"\n")
    cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
             "-march=armv8.3-a","-c",name+".S","-o",name+"_ref.o")
    target = "aarch64_be-linux-gnu" if big else "aarch64-linux-gnu"
    cli.call("ccache","clang++","--target="+target,"-march=armv8.3-a",
             "-ffreestanding","-fno-stack-protector","-fno-exceptions","-fno-rtti",
             "-O2","-std=c++20","-c",name+".cc","-o",name+".o")
    layout = [] if text_address is None else [f"-Ttext={text_address:#x}"]
    cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static",*layout,
             "-o",name,original,name+"_ref.o",name+".o")
    cli.call("qemu-aarch64_be" if big else "qemu-aarch64","-cpu","max",name)


def record(name, probes, order="le", *, observed=None):
    print(name,"QEMU instruction observations:",sum(p["executions"] for p in probes))
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        metadata = {}
        if observed:
            emulator = "qemu-aarch64_be" if order=="be" else "qemu-aarch64"
            metadata["runtime"] = dict(environment="linux-user", cpus=["max"], observed=observed,
                                       version=cli.call(emulator,"--version").splitlines()[0])
        cli.write_evidence(name,order,[dict(p,oracle="qemu",byte_order=order,disabled=None,**metadata)
                                       for p in probes])

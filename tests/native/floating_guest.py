# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Cross-check register-only FP programs using the exported ELF objects."""
import os
import shutil
import subprocess

import elf_cli as cli


def verify(stem, leaves, arch, profile, disabled_profile, folder, rows, baseline,
           count, actual, driver, fields, conversions=None):
    # Each host record is a raw 128-bit register followed by 64-bit fields.
    stride = 16 + 8*(len(fields)-1)
    size = len(rows)*count*stride
    assert len(actual)==size
    obj = stem+".o"
    for big in (False,True):
        emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
        if big:
            if not shutil.which(emulator) and not os.environ.get("ABCD_ARM64_EVIDENCE"):
                continue
            obj = stem+"_be.o"
            cli.assemble(stem+"_be",leaves,arch,big=True)
            other_off = cli.export(obj,stem+"-be-off",3,profile=disabled_profile)
            other = cli.export(obj,stem+"-be-on",profile=profile)
            for a,b,x,y in zip(rows,other,baseline,other_off,strict=True):
                assert a["symbol"]==b["symbol"]==x["symbol"]==y["symbol"]
                assert x.get("refused")==y.get("refused")
                assert ((cli.root/folder/a["source"]).read_bytes()==
                        (cli.root/(stem+"-be-on")/b["source"]).read_bytes()),a["symbol"]
            rows,baseline = other,other_off
        program = driver(big)
        program.extend(["adr x1,results",f"ldr x2,={size}","mov x8,#64",
                        "1: mov x0,#1","svc #0","cmp x0,#0","b.le failed",
                        "add x1,x1,x0","subs x2,x2,x0","b.ne 1b",
                        "mov x0,#0","b done","failed: mov x0,#1","done: mov x8,#93","svc #0",
                        ".ltorg",".balign 16",'inputs: .incbin "fp-inputs"',
                        ".bss",".balign 16",f"results: .skip {size}"])
        cli.assemble("fp_driver","\n".join(program)+"\n",big=big)
        cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-o","fp-run","fp_driver.o",obj)
        expected = subprocess.check_output([emulator,"-cpu","max","fp-run"],cwd=cli.root)
        assert len(expected)==size
        if actual!=expected:
            i = next(j for j in range(size) if expected[j]!=actual[j])//stride*stride
            case,index = divmod(i//stride,count)
            raise AssertionError((emulator,rows[case]["symbol"],index,
                                  actual[i:i+stride].hex(),expected[i:i+stride].hex()))
        version = cli.call(emulator,"--version").splitlines()[0]
        cli.record_differential(obj,rows,baseline,count,conversions=conversions,
                                evidence_name=stem+".o",
                                runtime=(version,{"max":len(rows)},dict(observed=fields)))
        print(stem,version,size//stride,"snapshots")
        del expected

# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent trap routing tables for generated memory operations."""
from pathlib import Path
import os
import re
import signal
import subprocess

import elf_cli as cli


# Four exception levels and eleven binary inputs. Each probe traverses
# the whole table, including combinations not present on a given device.
STATES = 1 << 13


def check_el0_faults(order, obj, sites, evidence, gate, expected, code):
    big = order == "be"
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    step = "-one-insn-per-tb" if "-one-insn-per-tb" in cli.call(emulator,"-help") else "-singlestep"
    version = cli.call(emulator,"--version").splitlines()[0]
    # Both X1 and SP point at the same writable slot. Verify it with a
    # conventional store/load before entering the actual exported leaf.
    cli.assemble("fault_entries", "".join(
        f".global start{i}\nstart{i}:\nsub sp,sp,#16\nmov x1,sp\nmov x0,#37\n"
        f"str x0,[x1]\nldr x2,[sp]\ncmp x0,x2\nb.ne 1f\nbl {name}\n1: brk #0\n"
        for i,(_,name) in enumerate(sites)), big=big)
    probes = []
    for i,(word,name) in enumerate(sites):
        cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-Ttext=0x400000",
                 "-e",f"start{i}","-o","fault_guest","fault_entries.o",obj)
        pc = cli.verify_instruction("fault_guest",name,0,word)
        if expected == signal.SIGSEGV:
            old = cli.trace_fault(emulator,"cortex-a53",step,"fault_guest",pc)
            assert old.returncode == -signal.SIGILL, (name,old)
        result = cli.trace_fault(emulator,"max",step,"fault_guest",pc,syscall_trace=True)
        if (expected == signal.SIGSEGV and result.returncode == -signal.SIGILL
                and not os.environ.get("ABCD_ARM64_EVIDENCE")):
            print(evidence,"unavailable:",version)
            return
        log = (cli.root/"fault.trace").read_bytes()+result.stderr
        fault = re.search(rf"{expected.name} .*si_code={code}, si_addr=(0x[0-9a-fA-F]+)".encode(),log)
        assert result.returncode == -expected and fault and int(fault[1],16)==pc, (name,result)
        probes.append(dict(word=word,probe=name,byte_order=order,executions=1,
                           disabled=gate,oracle="qemu",signal=expected.name,code=code,
                           runtime=dict(environment="linux-user",version=version,cpus=["max"],
                                        observed=["fault_pc","signal","si_code","si_addr"])))
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence(evidence,order,probes)


def guarded_route(index, request):
    level = index & 3
    el2, route, el3, host, nv, nv1, uao, override, enabled, fine, trap = (
        bool(index & (1 << bit)) for bit in range(2, 13))
    privileged = (False, nv and nv1, not host, True)[level]
    effective = level if not request or privileged or uao and override else 0
    destination = 0
    if effective == level:
        if enabled:
            if level == 1 and el2 and trap and (fine or not el3):
                destination = 2
        else:
            destination = (2 if el2 and route else 1, 1, 2, 3)[level]
    return destination | (effective << 4)


def block_route(index, access_data):
    level = index & 3
    el2, route, el3, host, user1, user2, extended, guest, allow, priority, undef = (
        bool(index & (1 << bit)) for bit in range(2, 13))
    # Apply lower-priority decisions first. Four denotes UNDEFINED.
    restricted = access_data and el3 and level < 3 and not allow
    result = (4 if undef else 3) if restricted else 0
    if level in (0, 1) and el2 and not (extended and guest) and not (level == 0 and host):
        result = 2
    if level == 0 and not (user2 if host else user1):
        result = 2 if host or (el2 and route) else 1
    return 4 if restricted and priority else result


def run(compiler, name, route):
    table = bytes(route(index, flag) for flag in (False, True) for index in range(STATES))
    cli.call("ccache", compiler, "-std=c++20", "-I", str(Path(__file__).resolve().parents[2]/"include"),
             "-c", name+".cc", "-o", name+"_host.o")
    cli.call(compiler, name+"_host.o", "-o", name+"_host")
    return subprocess.check_output(["./"+name+"_host"], cwd=cli.root, input=table)


HEADER = r"""
#include <cstdlib>
#include <array>
#include <cstdio>
#include "abcd/arm64/memory_controls.h"
using namespace abcd::arm64;
constexpr unsigned states = 8192;
unsigned char routes[2][states];
void read_routes() {
    if(std::fread(routes,1,sizeof(routes),stdin)!=sizeof(routes)) std::abort();
}
struct Mode {
    unsigned index;
    bool bit(unsigned n) const { return (index & (1u << n)) != 0; }
    AccessContext access() const {
        return {ExceptionLevel(index & 3),std::uint8_t((index>>6)&3),bit(5),bit(8),bit(9)};
    }
    MemoryTrapControls traps() const { return {bit(2),bit(3),bit(4)}; }
};
"""

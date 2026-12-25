# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Model ERETAA/B routing and nonlocal completion with an opaque auth provider."""
import os
from pathlib import Path
import re
import signal
import subprocess

import elf_cli as cli


def expected(x):
    # Low bits of the result encode the terminal event. Bit 4 records
    # whether the saved mode was consulted before authentication.
    el = x & 3
    el2, el3, fgt, enabled, trap, nv, nested, virtual, high, fail = (
        bool(x & (1 << i)) for i in range(2,12))
    if el == 0:
        return 1
    normal = 3 if fail else 4
    if el != 1 or not el2:
        return normal
    if fgt and trap and (enabled or not el3):
        return 2
    if nv:
        if not nested:
            return 2
        if not virtual:
            return 16 + (normal if high else 2)
    return normal


HOST = r"""
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/exception_return.h"
using namespace abcd::arm64;
using u64=std::uint64_t;
struct RegisterState {
    u64 sp=0x100000010ULL, x0=1;
    unsigned x=0, trace=0, calls=0;
    bool mode_read=false,plain=false;
    ReturnKey expected_key{};
    bool bit(unsigned i) const {return (x & (1u<<i))!=0;}
    void event(unsigned id) {trace=trace*10+id;}
    [[noreturn]] void UndefinedReturn() {event(1); throw 1;}
    [[noreturn]] void TrapReturnToEL2(unsigned syndrome) {
        if(syndrome!=(plain?0u:expected_key==ReturnKey::kA?2u:3u)) std::abort();
        event(2); throw 2;
    }
    unsigned SavedReturnMode() {
        if(mode_read || trace) std::abort();
        mode_read=true;
        return (bit(10)?8:0)|(x&7);
    }
    u64 ExceptionLink() {event(3); return 0xfedcba9876543210ULL;}
    u64 AuthenticateExceptionLink(ReturnKey key,u64 address,u64 modifier) {
        event(4);
        if(address!=0xfedcba9876543210ULL || modifier!=sp || key!=expected_key) std::abort();
        if(bit(11)) throw 3;
        return 0x13579bdf00ULL;
    }
    u64 SavedReturnState() {event(5); return 0x80000000ULL+x;}
    [[noreturn]] void RestoreException(u64 target,u64 state) {
        if(target!=(plain?0xfedcba9876543210ULL:0x13579bdf00ULL) || state!=0x80000000ULL+x) std::abort();
        event(6); throw 4;
    }
    template<ReturnKey key> void transfer(u64 modifier) {
        if(++calls!=1 || key!=expected_key || modifier!=sp) std::abort();
        AccessContext access{ExceptionLevel(x&3),std::uint8_t(bit(7)),false,false,false};
        ExceptionReturnControls controls{bit(2),bit(3),bit(4),bit(5),bit(6),bit(8),bit(9)};
        if(plain) PlainExceptionReturn(*this,access,controls);
        AuthenticatedExceptionReturn<key>(*this,modifier,access,controls);
    }
    void exception_return(){if(!plain) std::abort(); transfer<ReturnKey::kA>(sp);}
    void exception_return_authenticated_a(u64 m){transfer<ReturnKey::kA>(m);}
    void exception_return_authenticated_b(u64 m){transfer<ReturnKey::kB>(m);}
};

void verify(void (*run)(RegisterState&),ReturnKey key,bool plain=false) {
    constexpr unsigned traces[]={0,1,2,34,3456};
    for(unsigned x=0;x<(plain?2048u:4096u);++x) {
        int wanted=std::getchar();
        if(wanted<0) std::abort();
        RegisterState s;
        s.plain=plain; s.expected_key=key; s.x=x; s.x0=0;
        run(s);
        if(s.calls || s.trace || s.mode_read) std::abort();
        s.x0=1;
        try {run(s); std::abort();}
        catch(int result) {
            if(result!=(wanted&15) || s.calls!=1 || s.trace!=(plain && result==4?356:traces[result]) ||
               s.mode_read!=bool(wanted&16) || s.sp!=0x100000010ULL) std::abort();
        }
    }
}
"""


def check_user_faults(obj, order, sites, evidence, gate=None):
    # Each exported leaf branches over the terminal instruction for X0=0.
    # Exercise that path first so a broken launcher cannot count as a trap.
    big = order=="be"
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    step = "-one-insn-per-tb" if "-one-insn-per-tb" in cli.call(emulator,"-help") else "-singlestep"
    version = cli.call(emulator,"--version").splitlines()[0]
    cpus = ["cortex-a53","max"]
    entries = []
    for i,(symbol,_) in enumerate(sites):
        entries.append(cli.function(f"skip{i}",f"mov x0,#0\nbl {symbol}\nmov x0,#42\nmov x8,#93\nsvc #0"))
        entries.append(cli.function(f"take{i}",f"mov x0,#1\nbl {symbol}\nbrk #0"))
    cli.assemble("return_entry","".join(entries),big=big)
    probes = []
    for i,(symbol,word) in enumerate(sites):
        for path in ("skip","take"):
            cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-Ttext=0x400000",
                     "-e",f"{path}{i}","-o","return_entry","return_entry.o",obj)
            pc = cli.verify_instruction("return_entry",symbol,4,word)
            for cpu in cpus:
                if path=="skip":
                    cli.call(emulator,"-cpu",cpu,"return_entry",code=42)
                    continue
                result = cli.trace_fault(emulator,cpu,step,"return_entry",pc,syscall_trace=True)
                log = (cli.root/"fault.trace").read_bytes()+result.stderr
                fault = re.search(rb"SIGILL .*si_code=1, si_addr=(0x[0-9a-fA-F]+)",log)
                assert result.returncode==-signal.SIGILL and fault and int(fault[1],16)==pc, (
                    symbol,order,cpu,result)
        probes.append(dict(word=word,probe=symbol+"+4",byte_order=order,executions=1,oracle="qemu",
                           disabled=gate,signal="SIGILL",code=1,bypass_exit=42,
                           runtime=dict(environment="linux-user",version=version,cpus=cpus,
                                        observed=["bypass_exit","fault_pc","signal","si_code","si_addr"])))
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence(evidence,order,probes)


def verify(compiler, rows, *, folder, plain=False):
    code = HOST
    for row in rows:
        code += (cli.root/folder/row["source"]).read_text()+"\n"
    code += "int main(){\n"
    keys = "A" if plain else "AB"
    assert len(rows)==len(keys)
    for row,key in zip(rows,keys):
        code += f"verify({row['id']},ReturnKey::k{key},{str(plain).lower()});\n"
    (cli.root/"return_model.cc").write_text(code+"}\n")
    cli.call("ccache",compiler,"-std=c++20","-I",str(Path(__file__).resolve().parents[2]/"include"),
             "-c","return_model.cc","-o","return_model.o")
    cli.call(compiler,"return_model.o","-o","return_model")
    subprocess.run(["./return_model"],cwd=cli.root,
                   input=bytes(expected(x) for x in range(2048 if plain else 4096))*len(keys),check=True)

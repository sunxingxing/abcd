# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Differential checks of dual-modifier control and commit order, with opaque results."""
import os
from pathlib import Path
import subprocess

import elf_cli as cli


HOST = r"""
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/dual_modifier.h"
using namespace abcd::arm64;
using U = unsigned long long;
using Op = DualModifierOperation;

struct RegisterState {
    U x0=0,x7=0,x15=0x100000015ULL,x16=0x200000016ULL,x17=0x300000017ULL;
    U x30=0x400000030ULL,sp=0x500000010ULL,guard=0x600000018ULL;
    int control=0,fault=0,landing=2,next=3;
    U function_address(unsigned id) {return (x0?0x100000000ULL:0)+64*id;}
    DualModifierControls Controls() {
        return {bool(control&4),bool(control&8),std::uint8_t(control&3),bool(control&16)};
    }
    void event(int stage) {
        std::putchar('0'+stage);
        if(fault==stage) throw stage;
    }
    void SetLandingCompatible(bool value) { std::putchar('L'); landing=value; }
    U Sign(ReturnKey key,U p,U a,U b) {
        std::printf("S%d/%llu/%llu/%llu/",int(key),p,a,b);
        event(1);
        return 101;
    }
    U Authenticate(ReturnKey key,U p,U a,U b,bool combined) {
        std::printf("A%d%d/%llu/%llu/%llu/",int(key),int(combined),p,a,b);
        event(2);
        return 202;
    }
    U CheckGuardedRecord(ReturnKey key,U p) {
        std::printf("G%d/%llu/",int(key),p);
        event(3);
        return 303;
    }
    void AdvanceGuardedPointer(U n) { std::putchar('+'); guard+=n; }
    void SetNextBranchType(int value) { std::putchar('N'); next=value; }
    void BranchReturn(U p) { std::printf("B%llu/",p); event(4); }
"""

TRIAL = r"""
template<class Function>
void run(Function execute) {
    for(int mode=0;mode<32;++mode) for(int path=0;path<2;++path)
    for(int fail=0;fail<=4;++fail) {
        RegisterState s;
        s.control=mode; s.x0=path; s.fault=fail;
        try { execute(s); } catch(int stage) { std::printf("!%d",stage); }
        std::printf(" %llu %llu %llu %d %d\n",s.x17,s.x30,s.guard,s.landing,s.next);
    }
}
"""


def expected(group, index, mode, path, fail):
    # Fixture order comes from the assembly, independently of emitted callbacks.
    key = index % 2 if group == "pointer" else index // 4
    combined = group != "pointer" and bool(index & (2 if group == "modifier" else 1))
    landing, next_type, guard = 2, 3, 0x600000018
    code, link = 0x300000017, 0x400000030
    events = ""
    if group == "pointer":
        operands = f"{code}/{0x200000016}/{0x100000015}/"
        if index < 2:
            events = f"S{key}/{operands}1"
            if fail != 1:
                code = 101
        else:
            events = f"A{key}0/{operands}2"
            if fail != 2:
                code = 202
    else:
        if (group == "modifier" or not index & 2) and mode & 4:
            landing = int(mode & 11 != 11)
            events += "L"
        modifiers = f"{0x500000010}/{(path << 32)+64*index+4}/"
        events += f"S{key}/{link}/{modifiers}1"
        if fail != 1:
            link = 101
            events += f"A{key}{int(combined)}/{link}/{modifiers}2"
            if fail != 2:
                if not combined:
                    link = 202
                elif mode & 16:
                    events += f"G{key}/202/3"
                    if fail != 3:
                        guard += 8
                        next_type = 0
                        events += "+NB303/4"
                else:
                    next_type = 0
                    events += "NB202/4"
    if events.endswith(str(fail)):
        events += f"!{fail}"
    return f"{events} {code} {link} {guard} {landing} {next_type}"


def verify(compiler, group, folder, rows, probes):
    assert len(rows) == (4 if group == "pointer" else 8)
    code = HOST
    for key in "ab":
        methods = {"sign_code_": "Sign", "authenticate_code_": "Authenticate",
                   "sign_link_": "SignLanding", "authenticate_link_": "Authenticate",
                   "return_authenticated_": "Return"}
        for prefix, action in methods.items():
            for suffix in ([""] if "code" in prefix else
                           ["_pc","_nonlanding"] if action == "SignLanding" else ["_pc","_register"]):
                op = "Sign" if suffix == "_nonlanding" else action
                code += (f"auto {prefix}{key}{suffix}(U p,U a,U b) {{"
                         f"return ApplyDualModifier<Op::k{op}>(*this,ReturnKey::k{key.upper()},p,a,b);}}\n")
    code += "};\n" + TRIAL
    for row in rows:
        code += (cli.root/folder/row["source"]).read_text()+"\n"
    code += "int main(){\n"+"".join(f"run({r['id']});\n" for r in rows)+"}\n"
    (cli.root/"dual.cc").write_text(code)
    cli.call("ccache",compiler,"-std=c++20","-I",str(Path(__file__).resolve().parents[2]/"include"),
             "-c","dual.cc","-o","dual.o")
    cli.call(compiler,"dual.o","-o","dual")
    actual = iter(subprocess.check_output(["./dual"],cwd=cli.root,text=True).splitlines())
    for index in range(len(rows)):
        for mode in range(32):
            for path in range(2):
                for fail in range(5):
                    want = expected(group,index,mode,path,fail)
                    got = next(actual)
                    assert got == want, (group,index,mode,path,fail,want,got)
    assert next(actual,None) is None
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence(group+"_controls","le",[
            dict(word=word,probe=name,byte_order="le",
                 # A sign fault prevents the second operation in 64 trials.
                 executions=320 if group=="pointer" or (group=="site_link" and i%2==0) else 256,
                 oracle="integer_model",disabled="requires_pauth_lr") for i,(word,name) in enumerate(probes)])

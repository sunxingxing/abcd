# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Checked pointer operations versus an independent arbitrary-precision model."""
import itertools
import os
from pathlib import Path
import random
import struct
import subprocess

MASK = 2**64 - 1


def cases():
    for subtract, name in enumerate(("addpt", "subpt")):
        for shift in range(8):
            word = 0x9a022020 | subtract << 30 | shift << 10
            yield word, f"{name} x0,x1,x2,lsl #{shift}"
        yield 0x9a1f23e0 | subtract << 30, f"{name} x0,sp,xzr"
        yield 0x9a022000 | subtract << 30, f"{name} x0,x0,x2"
        yield 0x9a002020 | subtract << 30, f"{name} x0,x1,x0"
    for subtract, name in enumerate(("maddpt", "msubpt")):
        for word, operands in ((0x9b620c20, "x0,x1,x2,x3"), (0x9b620020, "x0,x1,x2,x0"),
                               (0x9b627c20, "x0,x1,x2,xzr"), (0x9b7f0c20, "x0,x1,xzr,x3"),
                               (0x9b600c20, "x0,x1,x0,x3"), (0x9b620c3f, "xzr,x1,x2,x3")):
            yield word | subtract << 15, name+" "+operands


def vectors():
    edge = (0, 1, 2, 2**31, 2**32-1, 2**32, 2**63-1, 2**63, MASK-1, MASK)
    for i,(x,y) in enumerate(itertools.product(edge, repeat=2)):
        yield MASK-i, x, y, (i%4)<<54, (i%8)<<53
    for base in (2**54, 2**55, 2**56-1, 2**56, MASK, 0xff80000000000000):
        for delta in (0, 1, MASK, 2**63):
            yield base, base, delta, base, base & ~15
    rng = random.Random(907)
    for _ in range(132):
        yield tuple(rng.getrandbits(64) for _ in range(4)) + (rng.getrandbits(60)<<4,)


def signed(x):
    return int.from_bytes(x.to_bytes(8,"little"),"little",signed=True)


def expected(word, state, controls):
    regs, sp = state[:4], state[4]
    xyz = {**dict(enumerate(regs)), 31:0}
    n, m, a = (word >> 5) & 31, (word >> 16) & 31, (word >> 10) & 31
    if word & (1<<24):
        base = xyz[a]
        offset = signed(xyz[n]) * signed(xyz[m])
        overflow = not -(2**63) <= offset < 2**63
        subtract = word & 0x8000
    else:
        base = sp if n == 31 else xyz[n]
        offset = xyz[m] * 2**(a & 7)
        overflow = False
        subtract = word & (1<<30)
    result = (base-offset if subtract else base+offset) % 2**64
    changed = (base // 2**56 != result // 2**56) or ((base >> 54) & 3 in (1,2))
    if (controls & 1 and changed) or (controls & 2 and overflow):
        prefix = base // 2**55
        result = (prefix*2 + (1-prefix%2))*2**54 + result%2**54
    return state[0] if word & 31 == 31 else result


def verify(cli, compiler):
    items = list(cases())
    cli.check_assembler(items, "armv9.5-a+cpa")
    names = [f"checked{i}" for i in range(len(items))]
    cli.assemble("cpa", "".join(cli.function(name,f".inst {word:#x}\nret")
                                for name,(word,_) in zip(names,items)))
    off = cli.export("cpa.o","cpa-off",3)
    rows = cli.export("cpa.o","cpa-on",profile="arm64+cpa")
    assert [r["symbol"] for r in rows] == names == [r["symbol"] for r in off]
    assert all(r.get("refused")=="requires_cpa" for r in off)
    cli.assemble("cpa_sp",cli.function("unsafe",".inst 0x9a02203f\nret"))
    assert cli.export("cpa_sp.o","cpa-sp",3,profile="arm64+cpa")[0]["refused"]=="unproven_stack_tag"
    # Zero offsets still apply the prior-detection check. No transfer may
    # use an unchecked pointer as proof of an indirect branch destination.
    cli.assemble("cpa_target", "".join(
        cli.function(f"target{i}",f"adr x{base},1f\n.inst {word:#x}\nbr x0\n1: ret")
        for i,(base,word) in enumerate(((1,0x9a1f2020),(3,0x9b7f0c20)))))
    targets = cli.export("cpa_target.o","cpa-target",3,profile="arm64+cpa")
    assert len(targets)==2 and all(r.get("refused")=="unproven_register_target" for r in targets)
    code = r"""
#include <cstdio>
#include "abcd/arm64/checked_pointer.h"
using u64 = unsigned long long;
struct RegisterState {
    u64 x0,x1,x2,x3,sp;
    abcd::arm64::PointerChecks pointer_checks;
};
"""
    code += "\n".join((cli.root/"cpa-on"/r["source"]).read_text() for r in rows)
    code += "\nvoid (*run[])(RegisterState&)={" + ",".join(r["id"] for r in rows) + "};\n"
    code += r"""
int main(){
    u64 v[5];
    while(std::fread(v,8,5,stdin)==5){
        for(unsigned c=0;c<4;++c) for(auto fn:run){
            RegisterState s{v[0],v[1],v[2],v[3],v[4],{bool(c&1),bool(c&2)}};
            fn(s);
            if(s.x1!=v[1] || s.x2!=v[2] || s.x3!=v[3] || s.sp!=v[4]) return 1;
            std::fwrite(&s.x0,8,1,stdout);
        }
    }
}
"""
    (cli.root/"cpa.cc").write_text(code)
    include = Path(__file__).resolve().parents[2]/"include"
    cli.call("ccache",compiler,"-std=c++20","-O2","-I",str(include),"-c","cpa.cc","-o","cpa_host.o")
    cli.call(compiler,"cpa_host.o","-o","cpa_host")
    inputs = list(vectors())
    raw = subprocess.check_output(["./cpa_host"],cwd=cli.root,
                                  input=b"".join(struct.pack("<5Q",*v) for v in inputs))
    assert len(raw)==8*len(inputs)*4*len(items)
    values = struct.iter_unpack("<Q",raw)
    for state,ctrl,(word,asm) in itertools.product(inputs,range(4),items):
        actual, = next(values)
        want = expected(word,state,ctrl)
        assert actual==want,(asm,state,ctrl,actual,want)
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence("cpa.o","le",[
            dict(word=word, probe=name, executions=4*len(inputs), byte_order="le",
                 controls=[0,1,2,3], oracle="integer_model", disabled="requires_cpa")
            for name,(word,_) in zip(names,items)])

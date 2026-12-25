# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Checked pointer operations versus an independent arbitrary-precision model."""
import itertools
import os
from pathlib import Path
import random
import shutil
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


def reference(asm):
    # Use source operands before encoding, independently of the word model.
    op, operands = asm.split(" ",1)
    dest, left, right, *tail = operands.split(",")
    last = tail[0] if tail else "lsl #0"
    code = ["mrs x8,nzcv"]
    if op.startswith("m"):
        code.extend([f"mov x9,{last}", f"mul x10,{left},{right}", f"smulh x11,{left},{right}",
                     "cmp x11,x10,asr #63","cset w12,ne","and w12,w19,w12,lsl #1"])
    else:
        code.extend([f"mov x9,{left}",f"lsl x10,{right},{last.split()[1]}","mov w12,wzr"])
    code.append(("sub" if "sub" in op else "add")+" x13,x9,x10")
    code.extend(["cbnz w12,1f","tbz w19,#0,2f","eor x14,x13,x9","lsr x14,x14,#56",
                 "cbnz x14,1f","eor x14,x9,x9,lsr #1","tbz x14,#54,2f",
                 "1: mvn x14,x9","lsr x14,x14,#55","bfi x13,x14,#54,#1","mov x14,x9","bfxil x14,x13,#0,#55","mov x13,x14",
                 f"2: mov {dest},x13","msr nzcv,x8","ret"])
    return "\n".join(code)


def compatible_controls(results, actual, enabled, stride):
    # The driver varies the reference controls, not the guest controls.
    # Only original leaves constrain the common effective control setting.
    size = len(enabled)*stride
    assert len(results)==4 and all(len(row)==size for row in results)
    assert any(enabled) and len(actual)==4*size
    compatible = set(range(4))
    for index,native in enumerate(enabled):
        start = index*stride
        observed = [actual[i*size+start:i*size+start+stride] for i in range(4)]
        expected = [row[start:start+stride] for row in results]
        if not native:
            assert observed==expected, ("CPA fallback mismatch",index)
            continue
        assert len(set(observed))==1, ("CPA guest depends on reference selector",index)
        compatible.intersection_update(i for i,value in enumerate(expected) if value==observed[0])
        assert compatible, ("inconsistent CPA controls",index)
    return sorted(compatible)


def guest(cli, items, inputs, big):
    # A single driver exercises either the model leaves or the original
    # object. X19 selects the reference mode only. Never assume the
    # effective CPA controls from the presence of the extension.
    endian = ">" if big else "<"
    driver = [".text",".global _start","_start:","mov x23,sp","adr x22,results","mov x19,#0","mode:"]
    leaves = {}
    for i,(word,asm) in enumerate(items):
        leaves[f"checked{i}"] = (word,reference(asm))
        driver.extend(["adr x20,inputs",f"mov x21,#{len(inputs)}",
                       "1: ldp x0,x1,[x20]","ldp x2,x3,[x20,#16]","ldr x4,[x20,#32]",
                       "mov sp,x4","lsl x5,x21,#28","msr nzcv,x5",f"bl checked{i}",
                       "mrs x6,nzcv","mov x7,sp","mov sp,x23","eor x6,x6,x5",
                       "tst x6,#0xf0000000","b.ne failed","cmp x7,x4","b.ne failed",
                       "ldp x5,x6,[x20,#8]","cmp x1,x5","b.ne failed","cmp x2,x6","b.ne failed",
                       "ldr x5,[x20,#24]","cmp x3,x5","b.ne failed","str x0,[x22],#8",
                       "add x20,x20,#40","subs x21,x21,#1","b.ne 1b"])
    size = len(items)*len(inputs)*8
    driver.extend(["add x19,x19,#1","cmp x19,#4","b.ne mode","adr x1,results",f"ldr x2,={4*size}",
                   "mov x8,#64","1: mov x0,#1","svc #0","cmp x0,#0","b.le failed",
                   "add x1,x1,x0","subs x2,x2,x0","b.ne 1b","mov x0,#0","mov x8,#93","svc #0",
                   "failed: mov x0,#1","mov x8,#93","svc #0",".ltorg",".balign 8","inputs:",
                   '.incbin "cpa_inputs.bin"',".bss",".balign 8",f"results: .skip {4*size}"])
    (cli.root/"cpa_inputs.bin").write_bytes(b"".join(struct.pack(endian+"5Q",*v) for v in inputs))
    raw,actual,versions = cli.run_leaf_guests("cpa",big,"\n".join(driver)+"\n",leaves)
    assert len(raw)==4*size
    results = [raw[i:i+size] for i in range(0,len(raw),size)]
    for ctrl,result in enumerate(results):
        values = struct.iter_unpack(endian+"Q",result)
        for (word,asm),state in itertools.product(items,inputs):
            sample, = next(values)
            assert sample==expected(word,state,ctrl),(asm,state,ctrl,sample)
    assert len(set(results))==4
    if actual is None:
        return {}
    enabled = [bool(versions[word]) for word,_ in items]
    modes = compatible_controls(results,actual,enabled,len(inputs)*8)
    assert len(modes)==1 or not all(enabled)
    controls = dict(matched_controls=modes[0]) if len(modes)==1 else dict(compatible_controls=modes)
    return {word:dict(environment="linux-user",version=version,cpus=["max"],
                      observed=["x0","x1","x2","x3","sp","nzcv"],nzcv_inputs=16,**controls)
            for word,version in versions.items() if version}


def verify(cli, compiler):
    items = list(cases())
    cli.check_assembler(items, "armv9.5-a+cpa")
    names = [f"checked{i}" for i in range(len(items))]
    program = "".join(cli.function(name,f".inst {word:#x}\nret")
                      for name,(word,_) in zip(names,items))
    for order in ("le","be"):
        if order=="be" and not shutil.which("qemu-aarch64_be") and not os.environ.get("ABCD_ARM64_EVIDENCE"):
            print("missing qemu-aarch64_be")
            continue
        cli.assemble("cpa",program,big=order=="be")
        off = cli.export("cpa.o","cpa-off-"+order,3)
        rows = cli.export("cpa.o","cpa-on-"+order,profile="arm64+cpa")
        assert [r["symbol"] for r in rows] == names == [r["symbol"] for r in off]
        assert all(r.get("refused")=="requires_cpa" for r in off)
        compare(cli,compiler,items,order,rows,off)
    cli.assemble("cpa_sp",cli.function("unsafe",".inst 0x9a02203f\nret"))
    assert cli.export("cpa_sp.o","cpa-sp",3,profile="arm64+cpa")[0]["refused"]=="unproven_stack_tag"
    # Zero offsets still apply the prior-detection check. No transfer may
    # use an unchecked pointer as proof of an indirect branch destination.
    cli.assemble("cpa_target", "".join(
        cli.function(f"target{i}",f"adr x{base},1f\n.inst {word:#x}\nbr x0\n1: ret")
        for i,(base,word) in enumerate(((1,0x9a1f2020),(3,0x9b7f0c20)))))
    targets = cli.export("cpa_target.o","cpa-target",3,profile="arm64+cpa")
    assert len(targets)==2 and all(r.get("refused")=="unproven_register_target" for r in targets)


def compare(cli,compiler,items,order,rows,off):
    code = r"""
#include <cstdio>
#include "abcd/arm64/checked_pointer.h"
using u64 = unsigned long long;
struct RegisterState {
    u64 x0,x1,x2,x3,sp;
    abcd::arm64::PointerChecks pointer_checks;
};
"""
    code += "\n".join((cli.root/("cpa-on-"+order)/r["source"]).read_text() for r in rows)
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
                                  input=b"".join(struct.pack("=5Q",*v) for v in inputs))
    assert len(raw)==8*len(inputs)*4*len(items)
    values = struct.iter_unpack("=Q",raw)
    for state,ctrl,(word,asm) in itertools.product(inputs,range(4),items):
        actual, = next(values)
        want = expected(word,state,ctrl)
        assert actual==want,(asm,state,ctrl,actual,want)
    runtime = guest(cli,items,inputs,order=="be")
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        _, probes = cli.record_differential("cpa.o",rows,off,4*len(inputs),oracle="integer_model",
                                             controls=[0,1,2,3])
        cli.write_evidence("cpa_sequence",order,
                           [dict(p,oracle="qemu_sequence",controls=[0,1,2,3],native_available=p["word"] in runtime)
                            for p in probes])
        if runtime:
            cli.write_evidence("cpa_guest",order,
                               [dict(p,oracle="qemu",runtime=runtime[p["word"]])
                                for p in probes if p["word"] in runtime])

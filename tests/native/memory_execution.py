# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Self-built scalar memory and stack frame execution comparisons."""
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import elf_cli as cli
import memory_profiles
import atomic_block_execution
import guarded_store_execution
import authenticated_loads
import tag_execution
import bulk_execution
import checked_execution
import floating_atomics
import unprivileged_transfers
import ordered_transfers
import prefetch_execution


def rcpc3():
    # Single-threaded checks cannot model concurrent visibility.
    cases = []
    for load in (False, True):
        for width in (4, 8):
            word = (0x99c00860 if load else 0x99800860) + ((width == 8) << 30)
            delta = width if load else -width
            for rt in (0,31):
                cases.append((word | rt, load, width, "scalar", 0 if load else delta, delta))
            for wb in (False,True):
                pair = (0x99410860 if load else 0x99010860) + ((width == 8) << 30)
                for first,second in ((0,1),(31,1),(0,31),(31,31)):
                    if load and first == second:
                        continue
                    word = pair | ((not wb) << 12) | first | (second << 16)
                    cases.append((word, load, width, "pair",
                                  0 if load or not wb else delta*2, delta*2 if wb else 0))
        for lane in (0,1):
            cases.append((0x0d018460 | (load << 22) | (lane << 30), load, 8, "lane", 0, 0))
        for width,word in zip((1,2,4,8,16),
                              (0x1d000860,0x5d000860,0x9d000860,0xdd000860,0x1d800860)):
            for offset in (-16,16):
                cases.append((word | (load << 22) | ((offset & 511) << 12),
                              load, width, "vector", offset, 0))
    ordered_checks("rcpc3", "arm64+rcpc2", cases)


def lscp():
    cases = []
    for base in (0xd9005800,0xd9405800,0xd9407800):
        load = bool(base & (1<<22))
        for first,second in ((0,1),(31,1),(0,31),(31,31)):
            if load and first == second:
                continue
            word = base | (second << 16) | (3 << 5) | first
            cases.append((word,load,8,"pair",0,0))
    ordered_checks("lscp", "arm64+rcpc3", cases)


def ordered_checks(feature, prior, cases):
    # Rn=31 denotes SP even when a data register encodes XZR.
    assert all((word >> 5) & 31 == 3 for word, *_ in cases)
    rejected = {}
    for word, *_, offset, delta in cases:
        if delta > 0:
            reason = "stack_above_entry"
        elif delta:
            reason = "unaligned_stack_adjustment" if delta % 16 else "unbalanced_stack"
        elif offset < 0:
            reason = "below_stack_pointer"
        else:
            continue
        rejected[word | (31 << 5)] = reason
    cases = cases + [(word | (31 << 5), *rest) for word, *rest in cases
                     if (word | (31 << 5)) not in rejected]
    program = "".join(cli.function(f"ordered{i}", f".inst {word:#x}\nret")
                      for i,(word,*_) in enumerate(cases))
    invalid = "".join(cli.function(f"invalid{i}", f".inst {word:#x}\nret")
                       for i,word in enumerate(rejected))
    (cli.root/(feature+".S")).write_text(program)
    if rejected:
        (cli.root/"invalid.S").write_text(invalid)
    for order in ("le","be"):
        cli.call("ccache","aarch64-linux-gnu-gcc",
                 "-mbig-endian" if order=="be" else "-mlittle-endian",
                 "-c",feature+".S","-o",feature+".o")
        off = cli.export(feature+".o",feature+"-prior-"+order,3,profile=prior)
        assert len(off)==len(cases) and all(r.get("refused")=="requires_"+feature for r in off)
        if rejected:
            cli.call("ccache","aarch64-linux-gnu-gcc",
                     "-mbig-endian" if order=="be" else "-mlittle-endian",
                     "-c","invalid.S","-o","invalid.o")
            bad = cli.export("invalid.o",feature+"-invalid-"+order,3,profile="arm64+"+feature)
            assert [(r["symbol"],r["refused"]) for r in bad] == [
                (f"invalid{i}",reason) for i,reason in enumerate(rejected.values())]
        rows = cli.export(feature+".o",feature+"-ordered-"+order,profile="arm64+"+feature)
        assert [r["symbol"] for r in rows]==[f"ordered{i}" for i in range(len(cases))]
        code = Path(__file__).with_name("memory_state.inc").read_text()
        checks = []
        code += '\n#include "abcd/native/vector.h"\n' + ordered_transfers.CHECK
        for row,(word,load,width,kind,offset,delta) in zip(rows,cases):
            text = (cli.root/(feature+"-ordered-"+order)/row["source"]).read_text()
            callback = "load" if load else "store"
            if kind=="pair":
                callback += "_pair"
            discard = 0
            if kind in ("scalar", "pair"):
                discard = int((word & 31)==31) + 2*int(kind=="pair" and ((word >> 16) & 31)==31)
            if not load:
                callback += "_release"
            elif feature == "lscp" and discard:
                callback += "_combined"
            elif feature == "lscp" and not word & (1<<13):
                callback += "_acquire"
            else:
                callback += "_acquire_rcpc"
            if kind=="pair" and delta<0:
                callback += "_high_first"
            assert text.count(f"s.{callback}_{order}<{8*width}>(")==1, text
            code += "\n"+text
            lane = word >> 30 if kind=="lane" else -1
            stack = int(((word >> 5) & 31) == 31)
            checks.append(f"compare_data({row['id']},{stack});")
            checks.append(f"check({row['id']},{int(load)},{width},{int(kind=='vector')},"
                          f"{offset},{delta},{int(kind=='pair')},{lane},{discard},{stack});")
        if feature == "rcpc3":
            # STILP X0,X1,[SP,#-16]! then LDIAPP X1,X0,[SP],#16.
            (cli.root/"balanced.S").write_text(cli.function(
                "balanced", ".inst 0xd9010be0\n.inst 0xd9400be1\nret"))
            cli.call("ccache","aarch64-linux-gnu-gcc",
                     "-mbig-endian" if order=="be" else "-mlittle-endian",
                     "-c","balanced.S","-o","balanced.o")
            output = "balanced-"+order
            frame, = cli.export("balanced.o",output,profile="arm64+rcpc3")
            code += "\nnamespace balanced {\n"+(cli.root/output/frame["source"]).read_text()+"\n}\n"
            code += ordered_transfers.FRAME
            checks.append(f"check_frame(balanced::{frame['id']},{int(order=='be')});")
        code += r"""
void check(void (*run)(RegisterState&), bool load, int width, bool vector, int offset, int delta, bool pair, int lane, int discard, bool stack) {
    RegisterState before;
    (stack ? before.sp : before.x3)=64;
    const bool tagged = !stack || delta != 0;
    before.x0=0x123456789abcdef0ull;
    before.x1=0x1122334455667788ull;
    before.vectors[0]={0x0123456789abcdefull,0xffaabbccddeeff33ull};
    for(unsigned i=0;i<128;++i) before.memory[i]=255-i;
    auto failed=before;
    failed.fault=0;
    try { run(failed); std::abort(); } catch(int) {
        if(failed.accesses!=1 || failed.last_stack!=stack || failed.last_tag_check!=tagged ||
           failed.sp!=before.sp || failed.x3!=before.x3 ||
           failed.x0!=before.x0 || failed.x1!=before.x1 || failed.vectors!=before.vectors ||
           failed.memory!=before.memory) std::abort();
    }
    auto actual=before;
    run(actual);
    auto expected=before;
    (stack ? expected.sp : expected.x3)+=delta;
    if(load) {
        if(vector) expected.vectors[0]={};
        else if(lane>=0) expected.vectors[0][lane]=0;
        else {
            if(!(discard&1)) expected.x0=0;
            if(pair && !(discard&2)) expected.x1=0;
        }
    }
    for(int n=0;n<=int(pair);++n) for(int i=0;i<width;++i) {
        const auto pos=64+offset+n*width+(BIG_ENDIAN_DATA ? width-1-i : i);
        auto& reg=vector ? expected.vectors[0][i/8] :
                  lane>=0 ? expected.vectors[0][lane] : n ? expected.x1 : expected.x0;
        const int shift=8*(i%8);
        if(discard & (1<<n)) {
            if(!load) expected.memory[pos]=0;
            continue;
        }
        if(load) reg|=u64(before.memory[pos])<<shift;
        else expected.memory[pos]=reg>>shift;
    }
    if(actual.accesses!=1 || actual.last_stack!=stack || actual.last_tag_check!=tagged ||
           actual.sp!=expected.sp || actual.x3!=expected.x3 ||
       actual.x0!=expected.x0 || actual.x1!=expected.x1 || actual.vectors!=expected.vectors ||
       actual.memory!=expected.memory) std::abort();
}
int main() {
""".replace("BIG_ENDIAN_DATA",str(int(order=="be")))
        (cli.root/(feature+".cc")).write_text(code+"\n".join(checks)+"\n}\n")
        cli.call("ccache",sys.argv[2],"-std=c++20","-I",str(Path(__file__).resolve().parents[2]/"include"),
                 "-c",feature+".cc","-o","ordered.o")
        cli.call(sys.argv[2],"ordered.o","-o","ordered")
        data = ordered_transfers.samples(cases, order)
        subprocess.run([cli.root/"ordered"], cwd=cli.root, input=data, check=True)
        versions = ordered_transfers.compare_guest(feature,cases,order,data)
        cli.record_transfer_guests(feature,rows,off,16,versions,["x0","x1","v0","base","memory128"],
                                   feature+"_sequence")
        cli.record_differential(feature+".o", rows, off, 2, oracle="callback")
        cli.record_differential(feature+".o", rows, off, 16, oracle="integer_model",
                                evidence_name=feature+"_data")
    print(feature, "host checks:",len(cases),"per byte order")


def prefetch():
    # An unchanged register file cannot prove a hint survived. Observe the
    # ordered requests, including the original PC and the full range payload.
    body = """prfm pldl1keep,[x1,#32760]
prfum pstl1strm,[x1,#-256]
prfm plil1keep,[x1,w2,sxtw #3]
prfm pldl2keep,[sp,x2,lsl #3]
prfm pldl3keep,.-16
prfm #24,[x1,#8]
.inst 0xf8a2f838
prfum #24,[x1,#1]
ret"""
    cli.assemble("prefetch", cli.function("hints", body))
    host = r"""
#include <cstdio>
#include "abcd/arm64/prefetch.h"
using u64 = unsigned long long;
struct RegisterState {
    u64 x1=4096, x2=0x12345678fffffffeull, sp=8192;
    u64 function_address(unsigned) const {return 65536;}
    void prefetch(u64 address,unsigned code) {
        std::printf("%llu %u\n",address,code);
    }
    void range_prefetch(u64 address,abcd::arm64::PrefetchRange range,unsigned code) {
        std::printf("%llu %d %d %u %u %u\n",address,range.length,range.stride,
                    range.count,range.reuse.value_or(0),code);
    }
};
"""
    metadata = 0x12345678fffffffe
    base = ["36856 0", "3840 17", "4080 8",
            f"{(8192 + 8*metadata) % (1<<64)} 2", "65536 4"]
    for intent in (False, True):
        for ranges in (False, True):
            profile = "arm64" + ("+pcdphint" if intent else "") + ("+rprfm" if ranges else "")
            directory = "prefetch-" + profile
            [row] = cli.export("prefetch.o", directory, profile=profile)
            assert "frame_slots" not in row and "scalar_projection" not in row
            text = (cli.root/directory/row["source"]).read_text()
            code = host + text + "\nint main(){RegisterState s;function_0(s);}\n"
            (cli.root/"hint.cc").write_text(code)
            cli.call("ccache",sys.argv[2],"-std=c++20","-O2","-I",
                     str(Path(__file__).resolve().parents[2]/"include"),"-c","hint.cc","-o","hint.o")
            cli.call(sys.argv[2],"hint.o","-o","hint")
            expected = base + (["4104 24"] if intent else [])
            if ranges:
                expected.append("4096 -2 577881 58368 536870912 56")
            assert cli.call("./hint").splitlines() == expected, (profile, text)


def concurrent():
    bodies = [
        "ldaddal x1,x0,[x3]",
        "1: ldaxr x0,[x3]\nadd x1,x0,#1\nstlxr w2,x1,[x3]\ncbnz w2,1b",
        "1: ldar x0,[x3]\nadd x1,x0,#1\nmov x2,x0\ncasal x0,x1,[x3]\neor x2,x0,x2\ncbnz x2,1b",
    ]
    program = "".join(cli.function(f"counter{i}","dmb ish\n"+body+"\ndmb ish\nret")
                      for i,body in enumerate(bodies))
    cli.assemble("counter",program,"armv8.1-a")
    rows=cli.export("counter.o","counter-out",profile="arm64+lse")
    assert [r["symbol"] for r in rows]==["counter0","counter1","counter2"]
    code=(Path(__file__).parent/"concurrent_state.inc").read_text()
    for i,row in enumerate(rows):
        source=(cli.root/"counter-out"/row["source"]).read_text()
        assert source.count("s.data_memory_barrier(")==2
        if i:
            assert source.index("do {") < source.index("} while (")
        code+="\n"+source
    code+="\nint main(){\n"
    for i,row in enumerate(rows):
        code+="exercise("+row["id"]+(",true" if i else ",false")+");\n"
    (cli.root/"counter.cc").write_text(code+"}\n")
    cli.call("ccache",sys.argv[2],"-std=c++20","-pthread","-O2","-c","counter.cc","-o","counter-host.o")
    cli.call(sys.argv[2],"-pthread","counter-host.o","-o","counter")
    cli.call(str(cli.root/"counter"))
    print("Recovered counters: 3 algorithms, 4 threads, 16384 unique old values each")


def execute():
    bodies = [
        "sub sp,sp,#32\nstp x0,x1,[sp,#16]\nstr w1,[sp,#4]\nldrsh x0,[sp,#4]\n"
        "ldp x1,x2,[sp,#16]\nadd sp,sp,#32",
        "stp x0,x1,[sp,#-16]!\nldp x1,x0,[sp],#16",
        "stp w0,w1,[sp,#-16]!\nldpsw x0,x1,[sp],#16",
        "str x0,[sp,#-16]!\nldr x1,[sp],#16",
        "str x0,[x3,#-16]!\nldrsw x0,[x3],#16",
        "stp w0,w1,[x3],#8\nldp w1,w0,[x3,#-8]!",
        "sturh w0,[x3,#-1]\nldursh w1,[x3,#-1]",
        "strb w1,[x3,#2]\nldrsb x0,[x3,#2]",
        "strh w1,[x3,#6]\nldrh w0,[x3,#6]",
        "str wzr,[x3]\nldr xzr,[x3]\nldrb w1,[x3]",
        "str x0,[x3,#8]\nldr x0,[x3,#8]",
        "str x0,[x3]\nldr x3,[x3]\nmov x2,x3\nmov x3,x4",
        "stp x29,x30,[sp,#-16]!\nmov x29,sp\nmov x30,x0\nadd x0,x30,x1\nldp x29,x30,[sp],#16",
        "stp x19,x20,[sp,#-16]!\nmov w19,w1\nmov x20,x0\nadd x0,x20,x19\nldp x19,x20,[sp],#16",
        "str x19,[sp,#-16]!\nmov x19,x1\nmov x2,x19\nldr x19,[sp],#16",
        "str x19,[sp,#-16]!\nsub sp,sp,#16\nmov x19,x0\nldr x19,[sp,#16]!\nadd sp,sp,#16",
        "sub sp,sp,#16\nstr x19,[sp],#-16\nmov x19,x0\nldr x19,[sp,#16]\nadd sp,sp,#32",
        # Rm is read before the destination changes. Never use x4 as a
        # scratch index: the harness keeps the initial buffer pointer there.
        "mov x2,#16\nstr x0,[x3,x2]\nldr x2,[x3,x2]",
        "mov x2,#24\nstr x2,[x3,x2]\nldr x0,[x3,#24]",
        "str x1,[x3,#8]\nmov x2,#8\nldr w2,[x3,x2]",
        "mov x2,#4\nstr w2,[x3,x2]\nldr w0,[x3,#4]",
        "mov x2,#-8\nstr x1,[x3,x2]\nldr x2,[x3,x2]",
        "str x0,[x3,#24]\nmov x2,#24\nldr w2,[x3,x2]\nstr w2,[x3,#-16]\nldr x2,[x3,#-16]",
        "str x0,[x3,xzr]\nldr x1,[x3,wzr,uxtw #3]\nldr xzr,[x3,xzr]",
        "str x0,[x3]\nstr wzr,[x3,wzr,sxtw #2]\nldr x2,[x3]",
        "sub sp,sp,#16\nstr x0,[sp,xzr]\nldr x2,[sp,wzr,uxtw]\nadd sp,sp,#16",
        "sub sp,sp,#16\nmov x2,#1\nstr x0,[sp,x2,lsl #3]\nldr x2,[sp,w2,sxtw #3]\nadd sp,sp,#16",
        "sub sp,sp,#16\nmov x2,#8\nmovk x2,#65535,lsl #48\nstr x0,[sp,w2,uxtw]\nldr x2,[sp,#8]\nadd sp,sp,#16",
        "sub sp,sp,#16\nmov x2,#1\nstr x19,[sp,x2,lsl #3]\nmov x19,x0\nldr x19,[sp,#8]\nadd sp,sp,#16",
    ]
    # Include nonzero upper bits for W indices and negative signed offsets.
    for extend, index, init in (("uxtw","w2","mov x2,#1\nmovk x2,#65535,lsl #48"),
                                ("sxtw","w2","mov w2,#-1"), ("lsl","x2","mov x2,#1"),
                                ("sxtx","x2","mov x2,#-1")):
        for scale, store, source, loads in (
            (0,"strb","w1",("ldrb w0","ldrsb w0","ldrsb x0")),
            (1,"strh","w1",("ldrh w0","ldrsh w0","ldrsh x0")),
            (2,"str","w1",("ldr w0","ldrsw x0")),
            (3,"str","x1",("ldr x0",))):
            for shift in sorted({0,scale}):
                address = f"[x3,{index},{extend} #{shift}]"
                for load in loads:
                    bodies.append(f"{init}\n{store} {source},{address}\n{load},{address}")
    non_temporal_start=len(bodies)
    for reg in ("w","x"):
        for offset in (-16,0):
            bodies.append(f"stnp {reg}0,{reg}1,[x3,#{offset}]\nldnp {reg}1,{reg}0,[x3,#{offset}]")
    bodies.append("sub sp,sp,#16\nstnp x19,x20,[sp]\nmov x19,x0\nmov x20,x1\nldnp x19,x20,[sp]\nadd sp,sp,#16")
    tag_probe = len(bodies)
    bodies.append("sub sp,sp,#16\nldr xzr,[sp,xzr]\nadd sp,sp,#16")
    ordered = []
    for suffix,reg in (("b","w"),("h","w"),("","w"),("","x")):
        for store,load,write,read in (
            ("stlr","ldar","release","acquire"),
            ("stllr","ldlar","limited_release","limited_acquire"),
            ("stlr","ldapr","release","acquire_rcpc"),
            ("stlur","ldapur","release","acquire_rcpc")):
            address = "[x3,#-8]" if store=="stlur" else "[x3]"
            ordered.append((f"{store}{suffix} {reg}1,{address}\n{load}{suffix} {reg}0,{address}",write,read))
    for suffix,reg in (("b","w"),("b","x"),("h","w"),("h","x"),("w","x")):
        store = "stlur" if suffix=="w" else "stlur"+suffix
        ordered.append((f"{store} w0,[x3,#8]\nldapurs{suffix} {reg}1,[x3,#8]","release","acquire_rcpc"))
    ordered.extend([
        ("sub sp,sp,#16\nstlr x19,[sp]\nmov x19,x0\nldar x19,[sp]\nadd sp,sp,#16","release","acquire"),
        ("stlr xzr,[x3]\nldar xzr,[x3]","release","acquire"),
        ("stlr x1,[x3]\nldar x3,[x3]\nmov x2,x3\nmov x3,x4","release","acquire"),
    ])
    first_ordered = len(bodies)
    bodies.extend(body for body,_,_ in ordered)
    first_atomic = len(bodies)
    actions = [("ldadd","Add"),("ldclr","Clear"),("ldeor","Xor"),("ldset","Set"),
               ("ldsmax","SignedMax"),("ldsmin","SignedMin"),("ldumax","UnsignedMax"),
               ("ldumin","UnsignedMin"),("swp","Exchange"),("cas","CompareExchange")]
    atomics = []
    for suffix,reg in (("b","w"),("h","w"),("","w"),("","x")):
        for mode,order in (("",""),("a","_acquire"),("l","_release"),("al","_acquire_release")):
            for name,action in actions:
                args = f"{reg}0,{reg}1" if name=="cas" else f"{reg}1,{reg}0"
                op = f"{name}{mode}{suffix} {args},[x3]"
                atomics.append(("str x0,[x3]\n"+op,action,order))
                if name=="cas":
                    atomics.append(("str xzr,[x3]\n"+op,action,order))
    atomics.extend([
        ("str x0,[x3]\nldaddal x1,xzr,[x3]","Add","_release"),
        ("str x0,[x3]\nswpa x1,xzr,[x3]","Exchange",""),
        ("casal xzr,x1,[x3]","CompareExchange","_release"),
        ("str x1,[x3]\nswp x0,x0,[x3]","Exchange",""),
        ("str x0,[x3]\nldadd x1,x3,[x3]\nmov x2,x3\nmov x3,x4","Add",""),
        ("sub sp,sp,#16\nstr x0,[sp]\nldadd x1,x0,[sp]\nldr x2,[sp]\nadd sp,sp,#16","Add",""),
    ])
    first_pair=first_atomic+len(atomics)
    for reg in ("w","x"):
        for mode,order in (("",""),("a","_acquire"),("l","_release"),("al","_acquire_release")):
            for left,right in (("0","1"),("zr","1"),("0","zr")):
                body=(f"stp {reg}{left},{reg}{right},[x4]\nmov x2,#77\nmov x3,#88\n"
                      f"casp{mode} {reg}0,{reg}1,{reg}2,{reg}3,[x4]\nmov x3,x4")
                atomics.append((body,"CompareExchange","_pair"+order))
    atomics.extend([
        ("stp x1,x0,[x3]\ncasp x0,x1,x0,x1,[x3]","CompareExchange","_pair"),
        ("stp x1,x0,[x3]\ncaspa x2,x3,x0,x1,[x3]\nmov x1,x3\nmov x3,x4","CompareExchange","_pair_acquire"),
        ("stp x0,x1,[sp,#-16]!\nmov x2,#99\nmov x3,#55\ncaspal x0,x1,x2,x3,[sp]\nldp x0,x1,[sp],#16\nmov x3,x4","CompareExchange","_pair_acquire_release"),
    ])
    bodies.extend(body for body,_,_ in atomics)
    first_exclusive=len(bodies)
    exclusive=[]
    for acquire,release in (("",""),("a",""),("","l"),("a","l")):
        for suffix,reg in (("b","w"),("h","w"),("","w"),("","x")):
            body=(f"str x1,[x3]\n1: ld{acquire}xr{suffix} {reg}0,[x3]\n"
                  f"add {reg}0,{reg}0,#1\nst{release}xr{suffix} w2,{reg}0,[x3]\ncbnz w2,1b")
            exclusive.append((body,acquire,release,False))
        for reg in ("w","x"):
            body=(f"stp {reg}0,{reg}1,[x3]\n1: ld{acquire}xp {reg}0,{reg}1,[x3]\n"
                  f"add {reg}1,{reg}1,#1\nst{release}xp w2,{reg}1,{reg}0,[x3]\ncbnz w2,1b")
            exclusive.append((body,acquire,release,True))
    bodies.extend(body for body,_,_,_ in exclusive)
    bodies.extend(["str x1,[x3]\nldxr x0,[x3]\nclrex #3\nstxr w2,x1,[x3]",
                   "ldaxr xzr,[x3]\nstlxr wzr,x1,[x3]",
                   "ldxp x0,x1,[x3]\nclrex\nstxp w2,x0,x1,[x3]",
                   "sub sp,sp,#16\nstr x0,[sp]\nldxr x0,[sp]\nstxr w2,x1,[sp]\nldr x0,[sp]\nadd sp,sp,#16"])
    # Exercise both encodings of every expanded immediate against the guest.
    # Round-trip through D and the high lane to expose stale scalar upper bits.
    for imm in range(256):
        bodies.append(f"fmov v31.d[1],x0\n.inst {0x1e20101f | (imm << 13):#x}\n"
                      f".inst {0x1e601000 | (imm << 13):#x}\n"
                      "fmov x0,d31\nfmov x1,d0\nfmov x2,v31.d[1]")
    bodies.extend([
        "fmov d31,x0\nfmov v31.d[1],x1\nfmov x1,d31\nfmov x0,v31.d[1]",
        "fmov d2,x0\nfmov s31,s2\nfmov w0,s31\nfmov x1,d31\nfmov x2,v31.d[1]",
        "fmov d2,x0\nfmov d31,d2\nfmov x0,d31\nfmov s31,w1\nfmov x2,d31",
        "fmov d18,xzr\nfmov s19,wzr\nfmov x0,d18\nfmov w1,s19",
        "fmov d3,x0\nfmov d31,x1\nstp d3,d31,[x3],#16\nldp d31,d3,[x3,#-16]!\nfmov x0,d3\nfmov x1,d31",
        "fmov s31,w0\nfmov s0,w1\nstp s31,s0,[x3]\nldp s0,s31,[x3]\nfmov x0,d31\nfmov x1,d0",
        "fmov d1,x1\nstr d1,[x3,x2,lsl #3]\nldr d31,[x3],#8\nfmov x0,d31",
        "fmov s0,w0\nstur s0,[x3,#-4]\nldur s31,[x3,#-4]\nfmov x1,d31",
        "stp d8,d15,[sp,#-16]!\nfmov d8,x0\nfmov d15,x1\nfmov x0,d15\nfmov x1,d8\nldp d8,d15,[sp],#16",
        "sub sp,sp,#16\nmov x2,#8\nfmov d2,x0\nstr d2,[sp,x2]\nldr d31,[sp,x2]\nfmov x1,d31\nadd sp,sp,#16",
        "mov x0,#0x7ff0000000000000\nadd x0,x0,#1\nfmov d1,x0\nfmov d0,d1\nfmov x2,d0",
    ])
    for imm in range(256):
        bodies.append(f"fmov v31.d[1],x0\n.inst {0x1ee0101f | (imm << 13):#x}\n"
                      "fmov x0,h31\nfmov x1,d31\nfmov x2,v31.d[1]")
    bodies.extend([
        "fmov h2,x0\nfmov h31,h2\nfmov w0,h31\nfmov x1,d31",
        "fmov h31,w1\nfmov x0,h31\nfmov x2,d31",
        "fmov d31,x0\nstr h31,[x3,#2]\nldr h19,[x3,#2]\nfmov x0,d19",
        "fmov d31,x0\nstr b31,[x3],#1\nldur b19,[x3,#-1]\nfmov x0,d19",
    ])
    # Standalone probes bind QEMU observations to one instruction word.
    # Separate surrounded probes below enforce callback identity and order.
    execution_hints = [("yield","yield_hint()"), ("sev","send_event()"),
                       ("sevl","send_local_event()")]
    bodies.extend(["nop", "clrex #3", "dmb ish", "dsb sy", "isb", "sb",
                   "csdb", "dgh", *(name for name,_ in execution_hints)])
    scalar_fault = len(bodies)
    bodies.append("add w0,w0,w1\neor x0,x0,x1\nstr x0,[x3]\n"
                  "sub x0,x0,#3\nadd x0,x0,x1")
    # Private definition groups may surround a memory effect, but never
    # hide a reaching write from a fault or forward through a load.
    mixed_start = len(bodies)
    for branch in ("cbz", "cbnz"):
        bodies.append(f"{branch} x2,1f\nadd w0,w0,#1\nb 2f\n1: sub x0,x0,#1\n"
                      "2: eor x0,x0,x1\nstr x0,[x3]\nadd x0,x0,#3\nsub x0,x0,x1")
    bodies.extend([
        "add x0,x0,#7\ncbnz x2,1f\nstr x1,[x3]\n1: sub x0,x0,#1\nadd x0,x0,x1",
        "str x1,[x3]\ncbnz x2,1f\nadd x0,x0,#1\nb 2f\n1: ldr x0,[x3]\n"
        "2: sub x0,x0,#1\nadd x0,x0,x1",
        "mov x2,#3\n1: sub x2,x2,#1\ncbnz x2,1b\nmov x2,#7\nstr x2,[x3]",
        "mov x2,#3\n1: sub x2,x2,#1\nstr x2,[x3]\ncbnz x2,1b\nmov x2,#7",
    ])
    first_barrier=len(bodies)
    barriers=[]
    for name,call in (("dsb","data_sync_barrier"),("dmb","data_memory_barrier")):
        for domain,prefix in (("OuterShareable","osh"),("NonShareable","nsh"),
                              ("InnerShareable","ish"),("FullSystem","")):
            for access,suffix in (("Reads","ld"),("Writes","st"),("All","")):
                option=(prefix+suffix) or "sy"
                barriers.append((f"{name} {option}",f"{call}(BarrierDomain::{domain}, BarrierAccess::{access})"))
    barriers.extend([("isb","instruction_sync_barrier()"),("sb","speculation_barrier()"),
                     ("csdb","consumption_of_speculative_data_barrier()"),
                     ("dgh","data_gathering_hint()"),
                     ("ssbb","speculative_store_bypass_barrier()"),
                     ("pssbb","physical_speculative_store_bypass_barrier()")])
    barriers.extend(execution_hints)
    bodies.extend(f"str x1,[x3]\n{instruction}\nldr x0,[x3]" for instruction,_ in barriers)
    # Address values are read before writes to the same register. Exercise
    # both arms, entry and backedge inputs, and same-register W truncation.
    for initial in (0, 1):
        bodies.append(f"sub sp,sp,#16\nmov x9,#{initial}\ncbz x9,1f\nmov x8,#8\nmov x2,x8\nb 2f\n"
                      "1: mov w2,#8\n2: str x0,[sp,x2]\nldr x2,[sp,x2]\nadd sp,sp,#16")
    bodies.extend([
        "sub sp,sp,#16\nmov x8,#8\nmovk x8,#1,lsl #48\nmov w8,w8\nmov x2,x8\n"
        "str x0,[sp,x2]\nldr x1,[sp,#8]\nadd sp,sp,#16",
        "sub sp,sp,#16\nmov x2,#8\nmov x9,#3\n1: mov x8,x2\nmov w2,w8\n"
        "sub x9,x9,#1\ncbnz x9,1b\nstr x0,[sp,x2]\nldr x1,[sp,#8]\nadd sp,sp,#16",
        "sub sp,sp,#16\nmov x2,#0\nstr x0,[sp,x2]\nmov x2,#8\nstr x1,[sp,x2]\n"
        "ldp x1,x0,[sp]\nadd sp,sp,#16",
    ])
    # All paths compute byte offset eight. Check the concrete read as well
    # as admission, including a destination alias and two uses of one value.
    for expression in (
        "mov x8,#4\nadd x2,x8,x8",
        "mov x8,#11\nmov x2,#3\nsub x2,x8,x2",
        "mov x8,#-1\nadd w2,w8,#9",
        "mov x8,#12\neor x2,x8,#4",
        "mov x8,#12\nand x2,x8,#8",
        "mov x8,#4\nmov x9,#3\n1: add x8,x8,#0\nsub x9,x9,#1\ncbnz x9,1b\nadd x2,x8,x8",
        "mov x8,#3\ncbz x0,1f\nmov x9,#5\nb 2f\n1: mov x9,#6\nsub x9,x9,#1\n2: add x2,x8,x9",
    ):
        bodies.append("sub sp,sp,#16\n"+expression+
                      "\nstr x0,[sp,x2]\nldr x1,[sp,#8]\nadd sp,sp,#16")
    # Accesses through general registers retain tag checks. Compare saved
    # registers and stack balance against the guest in both diamond arms.
    for condition in ("cbz", "cbnz"):
        bodies.append("stp x29,x19,[sp,#-32]!\nmov x29,sp\nmov x19,x0\n"
                      f"{condition} x0,1f\nadd x8,x29,#16\nb 2f\n"
                      "1: add x8,sp,#24\nsub x8,x8,#8\n"
                      "2: str x1,[x8]\nldr x2,[x29,#16]\n"
                      "ldp x29,x19,[x29]\nadd sp,sp,#32")
    bodies += [
        "sub sp,sp,#32\nmov x8,sp\nmov x9,#1\nstr x19,[x8,x9,lsl #3]\n"
        "mov x19,x0\nstr x1,[x8,#16]\nldr x19,[sp,#8]\nadd sp,sp,#32",
        "str x19,[sp,#-32]!\nmov x8,sp\nmov x9,#3\n"
        "1: add x8,x8,#0\nsub x9,x9,#1\ncbnz x9,1b\n"
        "str x0,[x8,#8]\nmov x19,x1\nldr x19,[x8]\nadd sp,sp,#32",
        "sub sp,sp,#32\nmov x8,sp\nstr x19,[x8]\nmov x19,x0\n"
        "mov x9,x8\nstr x1,[x9,#16]!\nldr x19,[x8]\nadd sp,sp,#32",
    ]
    slot_start = len(bodies)
    bodies.extend([
        # Adjacent storage, including a sign-extending narrow reload.
        "sub sp,sp,#16\nstr x0,[sp]\nstr w1,[sp,#8]\nldrsw x0,[sp,#8]\nldr x1,[sp]\nadd sp,sp,#16",
        # A partial alias disqualifies both interpretations of the first slot.
        "sub sp,sp,#16\nstr x0,[sp]\nstr w1,[sp,#4]\nldr x0,[sp]\nldr w1,[sp,#4]\nadd sp,sp,#16",
        # Two paths write the same slot, and a register-derived base reads it.
        "sub sp,sp,#16\nmov x8,sp\ncbz x0,1f\nstr x1,[sp]\nb 2f\n1: str x0,[sp]\n2: ldr x2,[x8]\nadd sp,sp,#16",
        # Closed loop, one static load and store even when executed repeatedly.
        "sub sp,sp,#16\nmov x9,#3\n1: str x0,[sp]\nldr x2,[sp]\nsub x9,x9,#1\ncbnz x9,1b\nadd sp,sp,#16",
    ])
    address_start = len(bodies)
    bodies.extend([
        "str x0,[x3,x2]\nldr x1,[x3]",
        # The two ABI slots contain the same address. Never infer no-alias.
        "str x1,[x3]\nldr x0,[x4]",
        "cbz x0,1f\nstr x0,[x3]\nb 2f\n1: str x1,[x3]\n2: ldr x2,[x3]",
        "mov x9,#2\n1: str x0,[x3]\nsub x9,x9,#1\ncbnz x9,1b",
        # A late predecessor and a backedge must revoke earlier observations.
        "cbz x0,1f\nadd x3,x3,#8\n1: str x1,[x3]",
        "mov x9,#2\n1: str x1,[x3],#8\nsub x9,x9,#1\ncbnz x9,1b",
        "str x0,[x3],#8\nldr x1,[x3]",
        "mov x3,x4\nldr x0,[x3]",
        "mov x8,x3\nadd x9,x8,#16\nsub x8,x9,#8\nstr x0,[x8]\nldr x1,[x8,x2]",
        "cbz x0,1f\nadd x8,x3,#8\nb 2f\n1: mov x8,x3\nadd x8,x8,#8\n2: str x1,[x8]",
        "cbz x0,1f\nmov x8,x3\nb 2f\n1: mov x8,x4\n2: ldr x1,[x8]",
        "cbz x0,1f\nadd x8,x3,#8\nb 2f\n1: mov x8,x3\n2: ldr x1,[x8]",
        "mov x8,x3\nmov x9,#2\n1: str x1,[x8]\nadd x8,x8,#8\nsub x9,x9,#1\ncbnz x9,1b",
        "mov x8,x3\nmov x9,#2\n1: str x1,[x8]\nadd x8,x8,#0\nsub x9,x9,#1\ncbnz x9,1b",
        "mov x8,x3\nstr x0,[x8],#8\nldr x1,[x8]",
        "mov x8,x3\nstr x0,[x8]\nmov x8,x4\nldr x1,[x8]",
        "mov x8,x3\nmov w8,w3\ncbz x2,1f\nldr x0,[x8]\n1: nop",
        "sub x8,x3,#8\nldr x0,[x8,#8]",
        "mov x8,x3\nmov x1,#2\n1: cbz x1,4f\nmov x0,#2\n2: cbz x0,3f\n"
        "cbnz x2,4f\nstr x0,[x8]\nsub x0,x0,#1\nb 2b\n3: sub x1,x1,#1\n"
        "add x0,x0,#5\nb 1b\n4: ldr x0,[x8]",
        "sub sp,sp,#16\nmov x3,sp\nstr x1,[x3]\nldr x0,[x3]\nadd sp,sp,#16\nmov x3,x4",
    ])
    # Reuse entry addresses only through complete, unchanged machine words.
    bodies.extend([
        "fmov d1,x3\nfmov x8,d1\nstr x0,[x8]",
        "fmov v1.d[1],x3\nfmov x8,v1.d[1]\nstr x0,[x8]",
        "dup v1.2d,x3\numov x8,v1.d[1]\nstr x0,[x8]",
        "ins v1.d[0],x3\nins v1.b[8],w1\numov x8,v1.d[0]\nstr x0,[x8]",
        "add x8,x3,#8\nfmov d1,x8\nfmov d2,d1\nfmov x9,d2\nstr x0,[x9]",
        "cbz x0,1f\nfmov d1,x3\nb 2f\n1: ins v1.d[0],x3\n2: fmov x8,d1\nstr x0,[x8]",
        "cbz x0,1f\nfmov d1,x3\nb 2f\n1: fmov d1,x4\n2: fmov x8,d1\nstr x0,[x8]",
        "fmov d1,x3\nins v1.b[0],w1\nfmov x8,d1\ncbz x2,1f\nstr x0,[x8]\n1: nop",
        "fmov v1.d[1],x3\nfmov d1,x0\nfmov x8,v1.d[1]\ncbz x2,1f\nstr x0,[x8]\n1: nop",
        "fmov s1,w3\nfmov x8,d1\ncbz x2,1f\nstr x0,[x8]\n1: nop",
    ])
    root = cli.root
    # X8 is outside the argument set. Only a direct access may retain
    # the X3 name, because the current X8 still provides the index.
    cli.assemble("outside", cli.function("direct", "ldr x0,[x3,x8]\nret") +
                 cli.function("split", "add x9,x3,x8\nldr x0,[x9]\nret") +
                 cli.function("combined", "add x9,x3,x8,lsl #3\nmov x10,#8\nldr x0,[x9,x10]\nret"))
    direct, split, combined = cli.export("outside.o", "outside-out")
    assert "address_inputs" not in combined and "indexed_accesses" not in combined, combined
    assert "load_le<64>(s.x9 + s.x10," in (root/"outside-out"/combined["source"]).read_text()
    assert direct["address_inputs"] == [
        dict(register=3, read=True, write=False, indexed=True)], direct
    assert "address3 + s.x8" in (root/"outside-out"/direct["source"]).read_text()
    assert "address_inputs" not in split and "indexed_accesses" not in split, split
    # The constant can be on either side of addition. A conditional
    # definition can name an address only for identical reachable results.
    cases = [
        ("mov x9,#1\nadd x8,x3,x9,lsl #3", 8),
        ("mov x9,#2\nsub x8,x3,x9,lsl #2", -8),
        ("mov w9,#-1\nadd x8,x3,w9,sxtw #3", -8),
        ("mov x9,#8\nadd x8,x9,x3", 8),
        ("mov x9,#8\nadd x8,x9,w3,uxtw", None),
        ("mov x9,#8\nsub x8,x9,x3", None),
        ("mov x9,#8\nadd x8,x9,x3,lsl #1", None),
        ("mov x9,#8\nadd w8,w3,w9", None),
        ("add x8,x3,#1\ncsinc x8,x8,x3,eq", 1),
        ("mov x8,x3\ncsel x8,x8,x3,eq", 0),
        ("cmp xzr,xzr\ncsel x8,x3,x4,eq", 0),
        ("cmp xzr,xzr\ncsinc x8,x4,x3,ne", 1),
        ("csel x8,x3,x4,eq", None),
        ("add x8,x3,#1\ncsel x8,x8,x3,eq", None),
        ("csel w8,w3,w3,eq", None),
        ("csneg x8,x3,x3,eq", None),
        ("csinv x8,x3,x3,eq", None),
        ("cbz x0,1f\nmov x9,#8\nb 2f\n1: mov x9,#4\n2: add x8,x3,x9", None),
    ]
    cli.assemble("derived", "".join(cli.function(f"derived{i}", body+"\nldr x0,[x8]\nret")
                                    for i, (body, _) in enumerate(cases)))
    derived = cli.export("derived.o", "derived-out")
    assert len(derived) == len(cases)
    for row, (body, delta) in zip(derived, cases):
        text = (root/"derived-out"/row["source"]).read_text()
        if delta is None:
            assert "address_inputs" not in row and "load_le<64>(s.x8," in text, (body, text)
        else:
            addr = "address3"
            if delta:
                addr += (" + " if delta > 0 else " - ") + f"{abs(delta)}ull"
            assert f"load_le<64>({addr}," in text, (body, text)
    # Seed the backing bytes outside each measured function. A load cannot
    # hide an incorrect store, and a missing write differs from initial data.
    isolated = len(bodies)
    # The guest index has high bits set to distinguish W from X. Compare
    # equivalent folded and split forms, including negative strides.
    indexed = [
        ("str x0,[x3,w2,sxtw #3]", 0xffffffff, (0, 0, 32, True, False, 8)),
        ("add x8,x3,w2,sxtw #3\nstr x0,[x8]", 0xffffffff, (4, 0, 32, True, False, 8)),
        ("str x0,[x3,w2,uxtw #3]", 0xf000000000000001, (0, 0, 32, False, False, 8)),
        ("sub x8,x3,w2,uxtw #3\nstr x0,[x8,#8]", 0xf000000000000001, (4, 8, 32, False, True, 8)),
        ("add x8,x3,x2,lsl #3\nadd x8,x8,#8\nstr x0,[x8]", 1, (8, 8, 64, False, False, 8)),
        ("mov x9,x2\nadd x8,x3,w9,sxtw #3\nmov x2,#0\nstr x0,[x8]", 0xffffffff, (12, 0, 32, True, False, 8)),
        ("cbz x0,1f\nadd x8,x3,x2,lsl #3\nb 2f\n1: add x8,x3,x2,lsl #3\n2: str x0,[x8]",
         1, (16, 0, 64, False, False, 8)),
        ("cbz x0,1f\nadd x8,x3,x2,lsl #3\nb 2f\n1: add x8,x3,x2,lsl #2\n2: str x0,[x8]", 1, None),
        ("cbz x0,1f\nadd x8,x3,w2,uxtw #3\nb 2f\n1: add x8,x3,w2,sxtw #3\n2: str x0,[x8]", 1, None),
        ("add x8,x3,x2,lsl #3\nadd x8,x8,x2,lsl #3\nstr x0,[x8]", 1, None),
    ]
    indexed.extend([
        ("add x8,x3,x2,lsl #3\nmov x9,#1\nstr x0,[x8,x9,lsl #3]",
         0, (8, 8, 64, False, False, 8)),
        ("add x8,x3,x2,lsl #3\nmov w9,#-1\nstr x0,[x8,w9,sxtw #3]",
         1, (8, -8, 64, False, False, 8)),
        ("mov x9,#1\nadd x8,x3,x2,lsl #3\nadd x8,x8,x9,lsl #3\nstr x0,[x8]",
         0, (12, 8, 64, False, False, 8)),
        ("mov x9,#8\nadd x8,x3,x2,lsl #3\nsub x8,x8,x9\nstr x0,[x8]",
         1, (12, -8, 64, False, False, 8)),
        ("add x8,x3,x2,lsl #3\nadd x9,x3,x2,lsl #3\ncsel x8,x8,x9,eq\nstr x0,[x8]",
         1, (12, 0, 64, False, False, 8)),
        ("add x8,x3,x2,lsl #3\nadd x9,x3,x2,lsl #2\ncsel x8,x8,x9,eq\nstr x0,[x8]",
         0, None),
    ])
    # Normalize the same stride across fused, split and reordered forms.
    # A physical index with a narrower view must still truncate *after*
    # arithmetic. A changing loop-carried index loses its original identity.
    indexed.extend([
        ("lsl x8,x2,#3\nstr x0,[x3,x8]", 1, (4, 0, 64, False, False, 8)),
        ("lsl x8,x2,#1\nadd x9,x3,x8,lsl #2\nstr x0,[x9]",
         1, (8, 0, 64, False, False, 8)),
        ("sxtw x8,w2\nlsl x8,x8,#3\nadd x9,x8,x3\nstr x0,[x9]",
         0xffffffff, (12, 0, 32, True, False, 8)),
        ("ubfx x8,x2,#0,#32\nsub x9,x3,x8,lsl #3\nstr x0,[x9]",
         0xf000000000000001, (8, 0, 32, False, True, 8)),
        ("sbfiz x8,x2,#3,#16\nstr x0,[x3,x8]",
         0xffff, (4, 0, 16, True, False, 8)),
        ("ubfiz x8,x2,#3,#8\nstr x0,[x3,x8]",
         0x101, (4, 0, 8, False, False, 8)),
        ("add x8,x2,#1\nstr x0,[x3,x8,lsl #3]",
         0xffffffffffffffff, (4, 8, 64, False, False, 8)),
        ("add x8,x2,#1\nsub x9,x3,x8,lsl #3\nstr x0,[x9]",
         0, (8, -8, 64, False, True, 8)),
        ("sxtw x8,w2\nadd x8,x8,#1\nlsl x8,x8,#3\nstr x0,[x3,x8]",
         0xffffffff, (12, 8, 32, True, False, 8)),
        ("cbz x0,1f\nadd x8,x3,w2,sxtw #3\nb 2f\n"
         "1: sxtw x8,w2\nadd x8,x3,x8,lsl #3\n2: str x0,[x8]",
         1, (20, 0, 32, True, False, 8)),
        ("lsl x8,x2,#3\nmov x9,#2\n1: str x0,[x3,x8]\nadd x8,x8,#0\n"
         "sub x9,x9,#1\ncbnz x9,1b", 1, (8, 0, 64, False, False, 8)),
        ("lsl x8,x2,#3\nmov x9,#2\n1: str x0,[x3,x8]\nadd x8,x8,#8\n"
         "sub x9,x9,#1\ncbnz x9,1b", 0, None),
        ("add x8,x2,#1\nstr x0,[x3,w8,uxtw #3]", 0xffffffff, None),
        ("add x8,x2,#1\nsxtw x8,w8\nstr x0,[x3,x8,lsl #3]", 0xffffffff, None),
        ("lsl w8,w2,#3\nstr x0,[x3,x8]", 0x20000001, None),
        ("lsl x8,x2,#63\nlsl x8,x8,#1\nstr x0,[x3,x8]", 1, None),
        ("cbz x0,1f\nsxtw x8,w2\nb 2f\n1: ubfx x8,x2,#0,#32\n"
         "2: str x0,[x3,x8,lsl #3]", 1, None),
    ])
    indexed.extend([
        ("mov x9,#67\nlsl x8,x2,x9\nstr x0,[x3,x8]",
         1, (8, 0, 64, False, False, 8)),
        ("mov x9,#8\nmadd x8,x2,x9,x3\nstr x0,[x8]",
         1, (8, 0, 64, False, False, 8)),
        ("mov x9,#8\nmsub x8,x9,x2,x3\nstr x0,[x8]",
         1, (8, 0, 64, False, True, 8)),
        ("mov w9,#-8\nsmaddl x8,w2,w9,x3\nstr x0,[x8]",
         0xffffffff, (8, 0, 32, True, True, 8)),
        ("mov w9,#8\numaddl x8,w9,w2,x3\nstr x0,[x8]",
         0xf000000000000001, (8, 0, 32, False, False, 8)),
        ("mov x9,#8\nmul x8,x2,x9\nstr x0,[x3,x8]",
         1, (8, 0, 64, False, False, 8)),
        ("mov x9,#8\nadd x8,x2,#1\nmadd x8,x8,x9,x3\nstr x0,[x8]",
         0, (12, 8, 64, False, False, 8)),
        ("mov x9,#3\nmadd x8,x2,x9,x3\nstr x0,[x8]", 1, (8, 0, 64, False, False, 3)),
        ("madd x8,x2,x1,x3\nstr x0,[x8]", 0, None),
        ("mov x9,#8\nadd x8,x3,x2,lsl #3\nmadd x8,x2,x9,x8\nstr x0,[x8]", 0, None),
    ])
    # A stride need not be a power of two. Keep the full coefficient
    # through widening, subtraction, modulo arithmetic and joins.
    indexed.extend([
        ("mov x9,#12\nmadd x8,x2,x9,x3\nstr x0,[x8]", 1, (8, 0, 64, False, False, 12)),
        ("mov x9,#0x100000000\nadd x9,x9,#12\nmadd x8,x2,x9,x3\nstr x0,[x8]",
         0, (12, 0, 64, False, False, 0x10000000c)),
        ("mov x9,#0x8000000000000000\nmadd x8,x2,x9,x3\nstr x0,[x8]",
         2, (8, 0, 64, False, False, 1 << 63)),
        ("mov x9,#0x8000000000000000\nadd x9,x9,#3\nmul x8,x2,x9\n"
         "add x8,x3,x8,lsl #2\nstr x0,[x8]", 1, (16, 0, 64, False, False, 12)),
        ("mov x9,#24\nmsub x8,x9,x2,x3\nstr x0,[x8]", 0, (8, 0, 64, False, True, 24)),
        ("mov w9,#-12\nsmaddl x8,w2,w9,x3\nstr x0,[x8]",
         0xffffffff, (8, 0, 32, True, True, 12)),
        ("mov w9,#12\numaddl x8,w2,w9,x3\nstr x0,[x8]",
         0x100000001, (8, 0, 32, False, False, 12)),
        ("add x8,x2,x2,lsl #1\nadd x8,x3,x8,lsl #2\nstr x0,[x8]",
         1, (8, 0, 64, False, False, 12)),
        ("add x8,x2,x2,lsl #1\nstr x0,[x3,x8,lsl #3]",
         1, (4, 0, 64, False, False, 24)),
        ("sub x8,x2,x2,lsl #2\nadd x8,x3,x8,lsl #2\nstr x0,[x8]",
         1, (8, 0, 64, False, True, 12)),
        ("mov x9,#3\nadd x8,x2,#1\nmul x8,x8,x9\nadd x8,x3,x8,lsl #2\nstr x0,[x8]",
         0xffffffffffffffff, (16, 12, 64, False, False, 12)),
        ("cbz x0,1f\nmov x9,#12\nmadd x8,x2,x9,x3\nb 2f\n"
         "1: add x8,x2,x2,lsl #1\nadd x8,x3,x8,lsl #2\n2: str x0,[x8]",
         1, (24, 0, 64, False, False, 12)),
        ("cbz x0,1f\nmov x9,#12\nb 2f\n1: mov x9,#20\n2: madd x8,x2,x9,x3\nstr x0,[x8]",
         1, None),
        ("mov x9,#0\nmadd x8,x2,x9,x3\nstr x0,[x8]", 1, None),
        ("add x8,x2,w2,sxtw #1\nstr x0,[x3,x8,lsl #3]", 1, None),
    ])
    bodies.extend(body for body, _, _ in indexed)
    scalar_start = len(bodies)
    for suffix, reg in (("b","w"), ("h","w"), ("","w"), ("","x")):
        for op in ("str", "ldr"):
            for address in ("[x3,#8]", "[x3,#1]!", "[x3],#-8", "[x3,x2]"):
                bodies.append(f"{op}{suffix} {reg}0,{address}")
        for op in ("stur", "ldur"):
            bodies.append(f"{op}{suffix} {reg}0,[x3,#1]")
        for op in ("ldar", "stlr", "ldlar", "stllr", "ldapr", "ldapur", "stlur"):
            bodies.append(f"{op}{suffix} {reg}0,[x3]")
    for suffix, reg in (("b","w"), ("b","x"), ("h","w"), ("h","x"), ("w","x")):
        for op in ("ldurs", "ldapurs"):
            bodies.append(f"{op}{suffix} {reg}0,[x3]")
        for address in ("[x3,#8]", "[x3,#1]!", "[x3],#-8", "[x3,x2]"):
            bodies.append(f"ldrs{suffix} {reg}0,{address}")
    for reg in ("w","x"):
        for op in ("ldp","stp"):
            for address in ("[x3]", "[x3,#8]!", "[x3],#-8"):
                bodies.append(f"{op} {reg}0,{reg}1,{address}")
    # Isolate one instruction per symbol. Initialization belongs to the
    # harness so the assembler word can be linked to its execution evidence.
    for reg in ("w", "x"):
        for op in ("ldnp", "stnp", "ldxp", "ldaxp"):
            bodies.append(f"{op} {reg}0,{reg}1,[x3]")
    for address in ("[x3]", "[x3,#8]!", "[x3],#8"):
        bodies.append(f"ldpsw x0,x1,{address}")
    for op in ("ldrb w0", "strb w0", "ldrsb w0", "ldrsb x0"):
        for index in ("x2", "w2,uxtw", "w2,sxtw", "x2,sxtx"):
            bodies.append(f"{op},[x3,{index}]")
    for suffix, reg in (("b","w"), ("h","w"), ("","w"), ("","x")):
        for op in ("ldxr","ldaxr"):
            bodies.append(f"{op}{suffix} {reg}0,[x3]")
    unprivileged = len(bodies)
    for suffix, reg in (("b","w"), ("h","w"), ("","w"), ("","x")):
        for op in ("ldtr","sttr"):
            bodies.append(f"{op}{suffix} {reg}0,[x3,#1]")
    for suffix, reg in (("b","w"), ("b","x"), ("h","w"), ("h","x"), ("w","x")):
        bodies.append(f"ldtrs{suffix} {reg}0,[x3,#7]")
    # Static offsets are relative to a proven entry, even if the machine
    # registers agree at runtime. All accesses execute in the original order.
    shared_index = len(bodies)
    bodies.append("sub sp,sp,#16\nmov x8,sp\nmov x9,#1\nstr x0,[x8,x9,lsl #3]\n"
                  "ldr x1,[x3,x9,lsl #3]\nldr x2,[x8,#8]\nadd sp,sp,#16")
    folded_start = len(bodies)
    bodies.extend([
        "mov x9,#2\nstr w1,[x3,x9,lsl #2]\nldr x1,[x3,xzr]\nldr w0,[x3,#8]",
        "mov w9,#-1\nadd x8,x3,#12\nstr w1,[x8,w9,sxtw #2]\nldr x1,[x3]\nldr w0,[x3,#8]",
        "mov x9,#8\nstr w1,[x3,x9]\nldr x1,[x3]\nldr w9,[x3,x9]",
        "cbz x0,1f\nmov x9,#2\nb 2f\n1: mov x9,#2\n2: str w1,[x3,w9,uxtw #2]\n"
        "ldr x1,[x3]\nldr w0,[x3,#8]",
    ])
    dynamic_start = len(bodies)
    bodies.extend([
        "cbz x0,1f\nmov x9,#2\nb 2f\n1: mov x9,#3\n2: str w1,[x3,x9,lsl #2]\n"
        "ldr x1,[x3]\nldr w0,[x3,#8]",
        "mov x9,#2\n1: str w1,[x3,x9,lsl #2]\nsub x9,x9,#1\ncbnz x9,1b\n"
        "ldr x1,[x3]\nldr w0,[x3,#8]",
        "add x8,x3,x2,lsl #3\nstr w1,[x8,x2,lsl #2]\nldr w0,[x8,#4]",
    ])
    field_start = len(bodies)
    bodies.extend([
        "str w1,[x3,#8]\nldr x1,[x3]\nldr w0,[x3,#8]",
        "add x8,x3,#8\nstr w1,[x8]\nldr x1,[x3]\nldr w0,[x3,#8]",
        "mov x8,x3\nldr x1,[x8],#8\nstr w1,[x8]\nldr w0,[x3,#8]",
        "mov x8,x3\nldr x1,[x3]\nstr w1,[x8,#8]!\nldr w0,[x8]",
        "mov x8,x3\nmov x2,#2\n1: ldr w0,[x8],#4\nsub x2,x2,#1\ncbnz x2,1b\nldr w1,[x3]",
        "ldr w0,[x3]\nldur w1,[x3,#3]\nldur w2,[x3,#6]\nldr w0,[x3,#12]",
        "ldr w0,[x3]\nldr w1,[x3,#8]\nldp x0,x1,[x3]",
        "ldr w0,[x3]\nldr w1,[x3,#8]\nldrb w0,[x3,x2]",
        "ldr w0,[x3]\nldr w1,[x4,#8]",
        "ldr w0,[x3]\nldar w1,[x3]\nldr w1,[x3,#8]",
        "ldr x0,[x3]\nldr w1,[x3]\nldrh w1,[x3,#8]\nldrb w0,[x3,#10]",
    ])
    record_start = len(bodies)
    for calculate in ("mov x9,#12\nmadd x8,x2,x9,x3",
                      "add x8,x2,x2,lsl #1\nadd x8,x3,x8,lsl #2"):
        bodies.append(calculate+"\nstr w1,[x8,#8]\nldr x0,[x8]\nldr w1,[x8,#8]")
    bodies.append("mov x9,#12\nmadd x8,x2,x9,x3\nldr x0,[x8]\nldr x1,[x8,#8]")
    element_start = len(bodies)
    # X2 is one on entry. Distinguish static origin proofs from accidental
    # runtime agreement of extension modes, base values and offsets.
    bodies.extend([
        "add x8,x3,x2,lsl #3\nstr w1,[x8,#4]\nldr w0,[x8]\nldr w1,[x8,#4]",
        "add x8,x3,w2,sxtw #3\nmov x2,#0\nstr w1,[x8,#4]\nldr w0,[x8]\nldr w1,[x8,#4]",
        "sub x8,x3,x2,lsl #3\nstr w1,[x8,#4]\nldr w0,[x8]\nldr w1,[x8,#4]",
        "add x8,x3,x2,lsl #3\nldr w0,[x8]\nldrh w1,[x8,#4]\nldrh w2,[x8,#6]",
        "add x8,x3,x2,lsl #3\nldr w0,[x8]\nldr w1,[x8,#4]\nldrb w2,[x8,#8]",
        "add x8,x3,x2,lsl #3\nldr w0,[x8]\nldr w1,[x8,#4]\nldurh w2,[x8,#7]",
        "add x8,x3,x2,lsl #3\nldr w0,[x8]\nldr w1,[x8,#4]\nldrb w2,[x3]",
        "add x8,x3,w2,sxtw #3\nadd x9,x3,w2,uxtw #3\nldr w0,[x8]\nldr w1,[x9,#4]",
        "add x8,x3,x2,lsl #3\nsub x9,x3,x2,lsl #3\nldr w0,[x8]\nldr w1,[x9,#4]",
        "add x8,x3,x2,lsl #3\nadd x9,x3,x2,lsl #2\nldr w0,[x8]\nldr w1,[x9,#4]",
        "add x8,x3,x2,lsl #3\nldr w0,[x8]\nldr w1,[x8,#4]\nldur w2,[x8,#1]",
    ])
    cleared = len(bodies)
    for reg in ("w", "x"):
        for op in ("stxp", "stlxp"):
            bodies.append(f"{op} w2,{reg}0,{reg}1,[x3]")
    for suffix, reg in (("b","w"), ("h","w"), ("","w"), ("","x")):
        for op in ("stxr", "stlxr"):
            bodies.append(f"{op}{suffix} w2,{reg}0,[x3]")
    lse_start = len(bodies)
    for suffix, reg in (("b","w"), ("h","w"), ("","w"), ("","x")):
        for mode in ("","a","l","al"):
            for name, _ in actions:
                # Memory starts with X1. CAS uses the same word for a match,
                # and X0 for a mismatch. Other operations must change memory
                # or the destination even when the old word equals X1.
                dest = 1 if name == "cas" else 2
                bodies.append(f"{name}{mode}{suffix} {reg}0,{reg}{dest},[x3]")
                if name == "cas":
                    bodies.append(f"{name}{mode}{suffix} {reg}1,{reg}0,[x3]")
    pair_start = len(bodies)
    match = {}
    for reg in ("w", "x"):
        for mode in ("","a","l","al"):
            bodies.append(f"casp{mode} {reg}0,{reg}1,{reg}8,{reg}9,[x3]")
            match[len(bodies)] = 4 if reg == "w" else 8
            bodies.append(bodies[-1])
    memory_profiles.verify(sys.argv[2], bodies[scalar_start:shared_index] + bodies[cleared:lse_start],
                           bodies[lse_start:])
    program = "".join(cli.function(f"memory{i}", body+"\nret") for i, body in enumerate(bodies))
    cli.assemble("memory", program,"armv8.5-a+fp16")
    rows = cli.export("memory.o", "memory-out",profile="arm64+lor+rcpc2+lse+sb+fp16")
    off = cli.export("memory.o", "memory-no-lse", 3, profile="arm64+lor+rcpc2+sb+fp16")
    for row in rows[unprivileged:shared_index]:
        text = (root/"memory-out"/row["source"]).read_text()
        assert "_unprivileged_le<" in text and ", false, true)" in text, text
    assert len(off) == len(bodies)
    for body, row in zip(bodies[lse_start:], off[lse_start:]):
        assert row.get("refused") == "requires_lse", (body, row)
    def slot(offset, bits, stores=1):
        return dict(entry_sp_offset=offset, bits=bits, stores=stores, loads=1)
    def check_slots(i, expected):
        row = rows[i]
        assert row.get("frame_slots", []) == expected, (bodies[i], row)
        text = (root/"memory-out"/row["source"]).read_text()
        for item in expected:
            address = f"stack_{-item['entry_sp_offset']}_address"
            assert text.count(address) == 1 + item["stores"] + item["loads"], text
        return text
    for body, view in (("ldrsb w0,[x3,w2,sxtw]", "u32(static_cast<signed char>("),
                       ("ldrsh x0,[x3,#8]", "u64(short("),
                       ("ldrsw x0,[x3,#8]", "u64(int(")):
        text = check_slots(bodies.index(body), [])
        assert text.count("s.load_le<") == 1 and view+"s.load_le<" in text, text
        if "sxtw" in body:
            assert "u64(int(index2))" in text, text
    def field(offset, bits, stores=0):
        return dict(base_register=3, displacement=offset, bits=bits,
                    loads=1, stores=stores)
    shared = check_slots(shared_index, [slot(-8,64)])
    assert "load_le<64>(address3 + 8ull," in shared, shared
    for i in range(folded_start, dynamic_start):
        row = rows[i]
        assert row.get("address_fields") == [field(0,64),field(8,32,1)], row
        assert "indexed_accesses" not in row and not row["address_inputs"][0]["indexed"], row
        text = check_slots(i, [])
        assert text.count("field3_at_8_address") == 3, text
    for i in range(dynamic_start, field_start):
        text = check_slots(i, [])
        assert "address_fields" not in rows[i], rows[i]
        assert "store_le<32>(" + ("s.x8 + " if i == field_start-1 else "address3 + ") in text, text
    for i in range(field_start, record_start):
        row = rows[i]
        text = (root/"memory-out"/row["source"]).read_text()
        if i < field_start + 4:
            assert row.get("address_fields") == [field(0,64),field(8,32,1)], row
            assert text.count("field3_at_8_address") == 3, text
            assert text.index("store_le<32>") < text.index("load_le<32>"), text
        elif i == field_start + 4:
            assert "address_fields" not in row and "load_le<32>(s.x8," in text, text
        elif i == record_start - 1:
            assert row.get("address_fields") == [field(8,16),field(10,8)], row
        else:
            assert "address_fields" not in row and "field3_at_" not in text, row
    term = dict(index_register=2, index_bits=64, sign_extend=False,
                subtract=False, stride_bytes=12)
    for row in rows[record_start:element_start-1]:
        fields = [field(0,64),field(8,32,1)]
        assert row.get("address_fields") == [dict(item, **term) for item in fields], row
        text = (root/"memory-out"/row["source"]).read_text()
        assert text.count("field3_at_8_address") == 3 and "index2 * 12ull" in text, text
    assert "address_fields" not in rows[element_start-1]  # Extends past byte 12.
    for case, row in enumerate(rows[element_start:cleared]):
        text = (root/"memory-out"/row["source"]).read_text()
        if case >= 4:
            assert "address_fields" not in row and "element3_address" not in text, row
            continue
        term = dict(index_register=2, index_bits=32 if case == 1 else 64,
                    sign_extend=case == 1, subtract=case == 2, stride_bytes=8)
        offsets = [field(0,32), field(4,32,1)] if case < 3 else [
            field(0,32), field(4,16), field(6,16)]
        assert row.get("address_fields") == [dict(x, **term) for x in offsets], row
        assert text.count("const u64 element3_address = ") == 1, text
        assert "load_le<32>(element3_address," in text, text
        if case < 3:
            assert text.count("field3_at_4_address") == 3, text
            assert "field3_at_4_address = element3_address + 4ull;" in text, text
    def address(reg, read=False, write=False, indexed=False):
        return dict(register=reg, read=read, write=write, indexed=indexed)
    expected_addresses = [
        [address(3, True, True, True)],
        [address(3, write=True), address(4, read=True)],
        [address(3, read=True, write=True)],
        [address(3, write=True)],
        [], [], [], [address(4, read=True)],
        [address(3, True, True, True)], [address(3, write=True)],
        [], [], [], [address(3, write=True)], [address(3, True, True)],
        [address(3, write=True), address(4, read=True)],
        [], [address(3, read=True)], [address(3, True, True)], [],
    ]
    expected_addresses.extend([[address(3, write=True)]]*6 + [[], [], [], []])
    assert address_start + len(expected_addresses) == isolated
    for i, facts in enumerate(expected_addresses, address_start):
        assert rows[i].get("address_inputs", []) == facts, (bodies[i], rows[i])
        text = (root/"memory-out"/rows[i]["source"]).read_text()
        assert text.count("const u64 address") == len(facts), text
        for item in facts:
            name = "address"+str(item["register"])
            assert text.count(name) >= 2, text
    for i in range(isolated-10, isolated-4):
        text = check_slots(i, [])
        address_expr = "address3 + 8ull" if i == isolated-6 else "address3"
        assert "store_le<64>(" + address_expr + "," in text, text
    chain = check_slots(address_start+8, [])
    assert "address3 + 8ull" in chain and "address3 + index2 + 8ull" in chain, chain
    for i, (body, _, desc) in enumerate(indexed, isolated):
        row = rows[i]
        text = check_slots(i, [])
        if desc is None:
            assert "indexed_accesses" not in row and "const u64 index2" not in text, (body,row)
            continue
        offset, displacement, width, sign, subtract, stride = desc
        assert row.get("indexed_accesses") == [dict(
            offset=offset, displacement=displacement, base_register=3,
            index_register=2, index_bits=width, sign_extend=sign,
            subtract=subtract, stride_bytes=stride, element_bits=64)], (body,row)
        assert "const u64 index2 = s.x2;" in text and f" * {stride}ull" in text, text
        assert text.count("s.store_le<64>(") == 1, text
    folded = check_slots(address_start+17, [])
    assert "load_le<64>(address3," in folded, folded
    nested = check_slots(address_start+18, [])
    assert "[&] {" in nested and "store_le<64>(address3," in nested, nested
    post_copy = check_slots(address_start+14, [])
    assert "s.x8 = address3 + 8ull;" in post_copy and "load_le<64>(address3 + 8ull," in post_copy, post_copy
    post = bodies.index("ldr x0,[x3],#-8")
    assert rows[post]["address_inputs"] == [address(3, read=True)]
    text = check_slots(post, [])
    assert text.index("load_le<64>(address3") < text.index("s.x3 = address3 -"), text
    check_slots(3, [slot(-16,64)])
    check_slots(14, [])  # Callee-saved register.
    check_slots(slot_start, [slot(-16,64),slot(-8,32)])
    check_slots(slot_start+1, [])
    text = check_slots(slot_start+2, [slot(-16,64,2)])
    assert "s.load_le<64>(stack_16_address, false, true)" in text, text
    check_slots(slot_start+3, [slot(-16,64)])
    check_slots(bodies.index("sub sp,sp,#16\nstr x0,[sp]\nldadd x1,x0,[sp]\nldr x2,[sp]\nadd sp,sp,#16"), [])
    for row in rows[non_temporal_start:tag_probe]:
        text=(root/"memory-out"/row["source"]).read_text()
        assert text.index("store_pair_non_temporal_le") < text.index("load_pair_non_temporal_le")
    text = (root/"memory-out"/rows[scalar_fault]["source"]).read_text()
    assert "scalar_projection" not in rows[scalar_fault]
    assert (text.index("const u32 value1") < text.index("s.x0 = u64(value1) ^ s.x1;")
            < text.index("s.store_le") < text.index("const u64 value4")
            < text.index("s.x0 = value4 + s.x1;")), text
    mixed = rows[mixed_start:first_barrier]
    assert all("scalar_projection" not in r for r in mixed)
    texts = [(root/"memory-out"/r["source"]).read_text() for r in mixed]
    for text in texts[:2]:
        assert text.count("value4 = ") == 2 and "u64 value4;" in text, text
        assert (text.index("s.x0 = value4 ^ s.x1;") < text.index("s.store_le")
                < text.index("value7 = s.x0 + 3ull;") < text.index("s.x0 = value7 - s.x1;")), text
    assert "s.x0 = s.x0 + 7ull;" in texts[2] and "value4 = s.x0 - 1ull;" in texts[2]
    assert "s.x0 = s.load_le" in texts[3] and "value6 = s.x0 - 1ull;" in texts[3]
    assert "value1 = value1 - 1ull;" in texts[4]
    assert "s.x2 = s.x2 - 1ull;" in texts[5] and "value1" not in texts[5]
    for index,(instruction,call) in enumerate(barriers,first_barrier):
        text=(root/"memory-out"/rows[index]["source"]).read_text()
        assert text.count("s."+call) == 1, (instruction,text)
        assert text.index("s.store_le")<text.index("s."+call)<text.index("s.load_le"),(instruction,text)
    for index,(body,acquire,release,pair) in enumerate(exclusive,first_exclusive):
        text = (root/"memory-out"/rows[index]["source"]).read_text()
        shape="_pair" if pair else ""
        load="s.load_exclusive"+shape+("_acquire" if acquire else "")+"_le"
        store="s.store_exclusive"+shape+("_release" if release else "")+"_le"
        assert text.index("do {") < text.index(load) < text.index(store) < text.index("} while ("), text
        assert "goto " not in text and "s.x2 = u32(" in text
    for index,(body,action,order) in enumerate(atomics,first_atomic):
        text = (root/"memory-out"/rows[index]["source"]).read_text()
        assert text.count("s.atomic")==1 and f"s.atomic{order}_le<" in text, (body,text)
        assert f"AtomicAction::{action}," in text,(body,text)
    for index,(body,write,read) in enumerate(ordered,first_ordered):
        text = (root/"memory-out"/rows[index]["source"]).read_text()
        assert text.index("s.store_"+write+"_le<") < text.index("s.load_"+read+"_le<"),body
    assert [r["symbol"] for r in rows] == [f"memory{i}" for i in range(len(bodies))]
    setup = [".text", ".global _start", "_start:", "adr x20,results", "mov x21,sp"]
    for i in range(len(bodies)):
        seed = ["mvn x2,x0", "stp x1,x2,[x3]", "mov x2,#1"] if i >= isolated else []
        if isolated <= i < isolated + len(indexed):
            seed.append(f"ldr x2,={indexed[i-isolated][1]}")
        if cleared <= i < lse_start:
            seed.extend(["clrex", "mov x2,#0"])
        if i >= pair_start:
            seed.extend(["mov x8,#0", "mov x9,#0"])
        if i in match:
            seed.append("stp w0,w1,[x3]" if match[i] == 4 else "stp x0,x1,[x3]")
        setup.extend(["ldr x0,=0xabcd1234cafe8123", "ldr x1,=0x0123456789abcdef",
                      "mov x19,#19", "mov x29,#29", "mov x2,#0", "add x3,x20,#48", "mov x4,x3", *seed, f"bl memory{i}",
                      "cmp sp,x21", "b.ne fail", "cmp x19,#19", "b.ne fail",
                      "cmp x29,#29", "b.ne fail", "sub x3,x3,x4",
                      "stp x0,x1,[x20]", "stp x2,x3,[x20,#16]", "add x20,x20,#80"])
    setup.extend(["mov x0,#1", "adr x1,results", f"ldr x2,={len(bodies)*80}", "mov x8,#64",
                  "svc #0", "mov x0,#0", "b exit", "fail:", "mov x0,#1",
                  "exit:", "mov x8,#93", "svc #0", ".ltorg", ".bss", ".balign 16",
                  "results:", f".skip {len(bodies)*80}"])
    cli.assemble("memory_start", "\n".join(setup)+"\n")
    cli.call("aarch64-linux-gnu-ld", "-static", "-o", "memory_app", "memory_start.o", "memory.o")
    expected = subprocess.check_output(["qemu-aarch64","-cpu","max","memory_app"], cwd=root)
    assert len(expected) == len(bodies)*80
    code = (Path(__file__).parent/"memory_state.inc").read_text()
    code += '\n#include "abcd/native/vector.h"\n'
    code += "\nu64 lsl(u64 x, unsigned n) { return x << n; }\n"
    code += "\n".join((root/"memory-out"/r["source"]).read_text() for r in rows)
    # Independently compiled C, with volatile accesses that must survive.
    (root/"frame.c").write_text("""
unsigned long mix(unsigned long x, unsigned long y) {
    volatile unsigned long slots[2];
    slots[0] = x;
    slots[1] = y;
    return slots[1] ^ slots[0];
}
""")
    cli.call("ccache", "aarch64-linux-gnu-gcc", "-O2", "-ffreestanding",
             "-fno-stack-protector", "-c", "frame.c", "-o", "frame.o")
    [frame] = cli.export("frame.o", "frame-source")
    assert frame["symbol"] == "mix"
    assert frame["frame_slots"] == [slot(-16,64), slot(-8,64)], frame
    code += "\nnamespace compiled {\n" + (root/"frame-source"/frame["source"]).read_text() + "}\n"
    code += """
int main(){
    RegisterState check;
    auto expected = check.x0 ^ check.x1;
    compiled::function_0(check);
    if(check.sp!=128 || check.x0!=expected || check.accesses!=4) return 1;
"""
    for i,row in enumerate(rows):
        args = f", true, {match.get(i,0)}, {int(cleared <= i < lse_start)}" if i >= isolated else ""
        if isolated <= i < isolated + len(indexed):
            args += f", {indexed[i-isolated][1]}ull"
        code += "  compare(" + row["id"] + args + ");\n"
    # Inject synchronous faults in the test memory interface. No guest code
    # is executed for these cases; check the recovered effect ordering.
    code += """
    auto trap=[](Procedure run, int ordinal) {
        RegisterState s;
        s.fault=ordinal;
        s.x2=~0ull;
        try {run(s);} catch(int){return s;}
        std::abort();
    };
    if(trap(function_3,0).sp!=128 || trap(function_3,1).sp!=112) return 8;
    for (Procedure run : {function_""" + str(unprivileged) + """, function_""" + str(unprivileged+1) + """}) {
        RegisterState denied;
        denied.deny_unprivileged=true;
        try {run(denied); return 13;} catch(int error) {
            if(error!=2 || denied.x0!=RegisterState{}.x0 || denied.memory[17]!=0 ||
               denied.accesses) return 14;
        }
    }
    auto before_store=trap(function_""" + str(scalar_fault) + """,0);
    if(before_store.x0!=(u32(RegisterState{}.x0 + RegisterState{}.x1) ^ RegisterState{}.x1)
       || before_store.memory[16]!=0) return 15;
    auto narrow_fault=trap(function_""" + str(mixed_start) + """,0);
    auto wide_fault=trap(function_""" + str(mixed_start+1) + """,0);
    if(narrow_fault.x0!=(u32(RegisterState{}.x0+1)^RegisterState{}.x1) ||
       wide_fault.x0!=((RegisterState{}.x0-1)^RegisterState{}.x1) ||
       narrow_fault.memory[16] || wide_fault.memory[16]) return 16;
    auto loop_fault=trap(function_""" + str(mixed_start+5) + """,1);
    if(loop_fault.x2!=1 || loop_fault.memory[16]!=2) return 17;
    auto partial=trap(function_1,1);
    if(partial.sp!=128 || partial.memory[112]!=0x23 || partial.memory[120]!=0) return 2;
    auto load=trap(function_1,3);
    if(load.sp!=112 || load.x0!=RegisterState{}.x0 || load.x1!=RegisterState{}.x1) return 3;
    if(trap(function_4,0).x3!=16 || trap(function_4,1).x3!=0) return 4;
    if(trap(function_9,1).accesses!=2) return 5;
    if(!trap(function_""" + str(tag_probe) + """,0).last_tag_check) return 6;
    if(trap(function_0,0).last_tag_check) return 7;
    RegisterState retry;
    retry.lose_once=true;
    function_""" + str(first_exclusive) + """(retry);
    if(retry.x0!=0xf0 || retry.x2 || retry.accesses!=4 || retry.memory[16]!=0xf0) return 11;
    auto interrupted=trap(function_""" + str(first_exclusive) + """,2);
    if(interrupted.memory[16]!=0xef || interrupted.x0!=0xf0 || interrupted.x2!=~0ull) return 12;
    auto failed = trap(function_""" + str(first_ordered) + """,1);
    auto pair_fault=trap(function_""" + str(first_pair) + """,2);
    if(pair_fault.x0!=RegisterState{}.x0 || pair_fault.x1!=RegisterState{}.x1 ||
       pair_fault.memory[16]!=0x23 || pair_fault.memory[20]!=0xef || pair_fault.accesses!=3) return 10;
    auto stopped = trap(function_""" + str(first_atomic) + """,1);
    if(stopped.x0!=RegisterState{}.x0 || stopped.memory[16]!=0x23 || stopped.accesses!=2) return 9;
    if(failed.x0!=RegisterState{}.x0 || failed.memory[16]!=0xef || !failed.last_tag_check) return 8;
    }
    """
    (root/"memory_host.cc").write_text(code)
    cli.call("ccache", sys.argv[2], "-std=c++20", "-O2",
             "-I",str(Path(__file__).resolve().parents[2]/"include"), "-c", "memory_host.cc", "-o", "host.o")
    cli.call(sys.argv[2], "host.o", "-o", "memory_host")
    actual = subprocess.check_output([root/"memory_host"], cwd=root)
    assert len(actual) == len(expected)
    for i, body in enumerate(bodies):
        region = slice(i*80, (i+1)*80)
        assert expected[region] == actual[region], body
    cli.record_differential("memory.o", rows, off, 1)
    print("Memory differential:", len(bodies), "functions")
    cases = {
        "overlap_second": ".inst 0xc8210400",
        "duplicate_pair": ".inst 0xc87f0060",
        "exclusive_status": "stxr w19,x1,[x0]",
        "flag_loss": "sub sp,sp,#16\nmov x8,#8\ncmp xzr,xzr\n1: csel x2,x8,xzr,eq\nldr x1,[sp,x2]\ncmp x8,#0\ncbnz x0,1b\nadd sp,sp,#16",
        "flag_input": "sub sp,sp,#16\nmov x8,#8\ncsel x2,x8,xzr,eq\nldr x1,[sp,x2]\nadd sp,sp,#16",
        "flag_call": "str x30,[sp,#-16]!\ncmp xzr,xzr\nbl write_private\nmov x8,#8\ncsel x2,x8,xzr,eq\nldr x1,[sp,x2]\nldr x30,[sp],#16",
        "flag_float": "sub sp,sp,#16\nmov x8,#8\ncmp xzr,xzr\nfcmp d0,d1\ncsel x2,x8,xzr,eq\nldr x1,[sp,x2]\nadd sp,sp,#16",
        "left_loss": "sub sp,sp,#16\nmov x8,#4\nmov x9,#4\n1: add x2,x8,x9\nldr x1,[sp,x2]\nmov x8,#0\ncbnz x0,1b\nadd sp,sp,#16",
        "right_loss": "sub sp,sp,#16\nmov x8,#4\nmov x9,#4\n1: sub x2,x8,x9\nldr x1,[sp,x2]\nmov x9,#0\ncbnz x0,1b\nadd sp,sp,#16",
        "unknown_operand": "sub sp,sp,#16\nmov x8,#4\nadd x2,x8,x0\nldr x1,[sp,x2]\nadd sp,sp,#16",
        "different_phi": "sub sp,sp,#16\nmov x2,#0\ncbz x0,1f\nmov x2,#8\n1: ldr x1,[sp,x2]\nadd sp,sp,#16",
        "incoming_unknown": "sub sp,sp,#16\ncbz x0,1f\nmov x2,#8\n1: ldr x1,[sp,x2]\nadd sp,sp,#16",
        "backedge_loss": "sub sp,sp,#16\nmov x2,#0\n1: ldr x1,[sp,x2]\nmov x2,#8\ncbnz x0,1b\nadd sp,sp,#16",
        "copy_loss": "sub sp,sp,#16\nmov x2,#8\nmov x2,x0\nldr x1,[sp,x2]\nadd sp,sp,#16",
        "call_loss": "str x30,[sp,#-16]!\nmov x2,#8\nbl write_private\nldr x1,[sp,x2]\nldr x30,[sp],#16",
        "exclusive_index": "sub sp,sp,#16\nmov x2,#0\nstxr w2,x1,[sp]\nldr x0,[sp,x2]\nadd sp,sp,#16",
        "exclusive_slot": "str x19,[sp,#-16]!\nmov x19,x0\nstxr w2,x1,[sp]\nldr x19,[sp],#16",
        "pair_slot": "sub sp,sp,#16\nstr x19,[sp,#8]\nmov x19,x0\ncasp x0,x1,x2,x3,[sp]\nldr x19,[sp,#8]\nadd sp,sp,#16",
        "pair_index": "sub sp,sp,#16\nmov x1,#0\ncasp x0,x1,x2,x3,[sp]\nldr x0,[sp,x1]\nadd sp,sp,#16",
        "pair_link": "casp x30,xzr,x2,x3,[x4]",
        "overwrite": "str x19,[sp,#-16]!\nmov x19,x0\nldaddb w0,wzr,[sp]\nldr x19,[sp],#16",
        "conditional": "str x19,[sp,#-16]!\nmov x19,x0\ncas x0,x1,[sp]\nldr x19,[sp],#16",
        "not_a_save": "sub sp,sp,#16\nldadd x19,x1,[sp]\nmov x19,x0\nldr x19,[sp],#16",
        "platform": "swp x1,x18,[x0]",
        "dirty": "cas x19,x1,[x0]",
        "index": "sub sp,sp,#16\nmov x2,#0\nswp x0,x2,[x3]\nldr x0,[sp,x2]\nadd sp,sp,#16",
        "external": "str x30,[sp,#-16]!\nbl write_shared\nldr x30,[sp],#16",
        "private": "str x30,[sp,#-16]!\nbl write_private\nldr x30,[sp],#16",
    }
    local = """.type write_shared,%function
write_shared:
stadd x1,[x0]
ret
.size write_shared,.-write_shared
.type write_private,%function
write_private:
sub sp,sp,#16
str x0,[sp]
swp x1,x0,[sp]
add sp,sp,#16
ret
.size write_private,.-write_private
"""
    cli.assemble("atomic_paths","".join(cli.function(k,v+"\nret") for k,v in cases.items())+local,"armv8.1-a")
    paths={r["symbol"]:r for r in cli.export("atomic_paths.o","atomic-out",3,profile="arm64+lse")}
    for name in ("overwrite","conditional","not_a_save","dirty"):
        assert paths[name]["refused"]=="preserved_register_modified",paths[name]
    assert paths["overlap_second"]["refused"]=="overlapping_exclusive_status"
    assert paths["duplicate_pair"]["refused"]=="duplicate_load_destination"
    assert paths["exclusive_status"]["refused"]=="preserved_register_modified"
    for name in ("flag_loss", "flag_input", "flag_call", "flag_float", "left_loss", "right_loss", "unknown_operand", "different_phi", "incoming_unknown", "backedge_loss", "copy_loss", "call_loss"):
        assert paths[name]["refused"] == "unproven_stack_index", paths[name]
    assert paths["exclusive_index"]["refused"]=="unproven_stack_index"
    assert paths["exclusive_slot"]["refused"]=="preserved_register_modified"
    assert paths["pair_slot"]["refused"]=="preserved_register_modified"
    assert paths["pair_index"]["refused"]=="unproven_stack_index"
    assert paths["pair_link"]["refused"]=="link_register_modified"
    assert paths["platform"]["refused"]=="platform_register_modified"
    assert paths["index"]["refused"]=="unproven_stack_index"
    assert paths["external"]["refused"]=="unproven_callee"
    for name in ("private","write_shared","write_private"):
        assert "source" in paths[name],paths[name]


def path_oracle(valid, invalid):
    # Enumerate both paths concretely using distinguishable sentinel bytes.
    # The independent oracle never merges facts and knows no ABI solver state.
    original = bytes(range(1, 9))
    writes = [
        ("nop", None, b""),
        ("str x19,[sp]", 0, original),
        ("str x19,[sp,#8]", 8, original),
        ("str xzr,[sp]", 0, bytes(8)),
        ("strb wzr,[sp,#7]", 7, bytes(1)),
        ("sturh wzr,[sp,#7]", 7, bytes(2)),
        ("str wzr,[sp,#12]", 12, bytes(4)),
    ]

    def restored(action, offset):
        _, start, data = action
        frame = bytearray(original * 2)
        if start is not None:
            frame[start:start+len(data)] = data
        return frame[offset:offset+8] == original

    for left in writes:
        for right in writes:
            for offset in (0, 8):
                safe = restored(left, offset) and restored(right, offset)
                body = ("stp x19,x19,[sp,#-16]!\ncbz x0,1f\n"
                        f"{left[0]}\nb 2f\n1: {right[0]}\n"
                        f"2: mov x19,x0\nldr x19,[sp,#{offset}]\nadd sp,sp,#16\nret")
                (valid if safe else invalid).append(body)


def flag_indices():
    # Derive the reference offset by executing the condition on ARM64.
    # Restoring from the wrong slot must fail even when both are in-frame.
    conditions = "eq ne cs cc mi pl vs vc hi ls ge lt gt le al nv".split()
    forms = [f"cmp xzr,xzr\nccmp xzr,xzr,#{bits},ne\ncsel x2,x8,x9,{cond}"
             for bits in range(16) for cond in conditions]
    for width in (32, 64):
        r = "w" if width == 32 else "x"
        for initial in (0, -1, (1 << (width - 1)) - 1, 1 << (width - 1)):
            for op in ("adds", "subs", "adcs", "sbcs", "ands", "bics"):
                for cond in ("eq", "cs", "mi", "vs"):
                    forms.append(f"mov {r}2,#{initial}\ncmp xzr,xzr\n"
                                 f"{op} {r}2,{r}2,{r}9\ncsel x2,x8,x9,{cond}")
    forms.extend([
        "cmp xzr,xzr\nadc x2,xzr,xzr\nadd x2,x2,#7",
        "cmp xzr,xzr\nsbc x2,x9,xzr",
        "cmp xzr,xzr\ncsinc x2,xzr,xzr,ne\nadd x2,x2,#7",
        "cmp xzr,xzr\ncsinv x2,xzr,xzr,ne\nadd x2,x2,#9",
        "cmp xzr,xzr\ncsneg x2,xzr,x9,ne\nadd x2,x2,#16",
        "cmp xzr,xzr\nccmn x9,#1,#4,eq\ncsel x2,x8,x9,ne",
        "cmp xzr,xzr\nccmp x9,#8,#0,eq\ncsel x2,x8,x9,eq",
        # Distinct NZCV tuples both satisfy GE. Preserve N/V correlation.
        "cmp xzr,xzr\ncbz x0,1f\nccmp xzr,xzr,#9,ne\n1: csel x2,x8,x9,ge",
        "cmp xzr,xzr\ncsel x2,x9,x1,eq",
        "csel w2,w9,w9,ne",
    ])
    updates = ["cfinv", "axflag", "xaflag", "mov w2,#0x180\nsetf8 w2",
               "mov w2,#0x8000\nsetf16 w2"]
    updates += [f"rmif x9,#3,#{mask}" for mask in range(16)]
    for i,update in enumerate(updates):
        for cond in ("mi","eq","cs","vs"):
            forms.append(f"cmp xzr,xzr\nccmp xzr,xzr,#{(i+5)%16},ne\n"
                         f"{update}\ncsel x2,x8,x9,{cond}")
    forms += ["cmp xzr,xzr\nsetf8 w1\ncsel x2,x8,x9,cs",
              "cmp xzr,xzr\nrmif x1,#0,#3\ncsel x2,x8,x9,eq"]
    for bits in range(16):
        setup = f"mov x3,#{bits<<28}\nmsr nzcv,x3\n"
        forms.append(setup+"mrs x2,nzcv\nlsr x2,x2,#28\nand x2,x2,#8")
        forms.append(setup+"csel x2,x8,x9,gt")
    forms += ["msr nzcv,xzr\nmrs x2,nzcv",
              "msr nzcv,x1\nmsr nzcv,xzr\ncsel x2,x8,x9,eq",
              "cmp xzr,xzr\nmrs x2,nzcv\nlsr x2,x2,#28\nand x2,x2,#8"]
    for r,width in (("w",32), ("x",64)):
        forms.extend([
            f"mov {r}2,#1\nbfi {r}8,{r}2,#3,#1\nmov x2,x8\nmov x8,#0",
            f"mov {r}2,#1\nbfi {r}2,{r}2,#3,#1\nand x2,x2,#8",
            f"mov {r}2,#1\nsbfiz {r}2,{r}2,#3,#1\nand x2,x2,#8",
            f"mov {r}2,#8\nsbfx {r}2,{r}2,#3,#1\nand x2,x2,#8",
            f"bfm {r}2,{r}9,#0,#{width-1}",
            f"mov {r}2,#8\nbfxil {r}2,{r}8,#2,#2",
            f"mov {r}2,#1\nlsl {r}2,{r}2,#{width-1}\nlsr {r}2,{r}2,#{width-4}",
        ])
    check_indices("flags", forms)
    # Distinct flag tuples and an unknown preserved field cannot certify
    # a unique address, even if one predecessor supplies a known value.
    lost = ["msr nzcv,xzr\ncbz x0,1f\ncmp xzr,xzr\n1: mrs x2,nzcv",
            "msr nzcv,x1\nmrs x2,nzcv", "bfi x2,xzr,#3,#1", "ubfx x2,x1,#2,#4"]
    cli.assemble("lost_fields", "".join(cli.function(f"lost{i}",
        "sub sp,sp,#16\n"+body+"\nstr x0,[sp,x2]\nadd sp,sp,#16\nret")
        for i,body in enumerate(lost)), "armv8-a")
    rows = cli.export("lost_fields.o","lost-field-out",3)
    assert len(rows)==len(lost) and all(r.get("refused")=="unproven_stack_index" for r in rows),rows


def permutation_indices():
    # Distinguish both halves and operands. Alternate the overlapping
    # destination and let the guest choose the expected stack offset.
    setup = ("movi v0.16b,#8\nfmov v0.d[1],x8\n"
             "movi v1.16b,#0\nins v1.b[7],w9\nins v1.b[8],w9\nins v1.b[15],w9\n")
    for width in (8,16):
        for size,element in ((1,"b"), (2,"h"), (4,"s"), (8,"d")):
            if size == width:
                continue
            shape = f"{width//size}{element}"
            for op in ("zip1","zip2","uzp1","uzp2","trn1","trn2"):
                for i in range(width):
                    dst = i%2
                    yield (setup+f"{op} v{dst}.{shape},v0.{shape},v1.{shape}\n"
                           f"umov w2,v{dst}.b[{i}]")
        for distance in range(width):
            dst = distance%2
            for i in range(width):
                yield (setup+f"ext v{dst}.{width}b,v0.{width}b,v1.{width}b,#{distance}\n"
                       f"umov w2,v{dst}.b[{i}]")
    yield "ins v0.b[8],w9\nzip2 v0.16b,v0.16b,v1.16b\numov w2,v0.b[0]"
    yield "ins v1.b[5],w9\ntrn2 v1.4s,v0.4s,v1.4s\numov w2,v1.b[5]"
    yield "ins v0.b[15],w9\next v0.16b,v0.16b,v0.16b,#1\numov w2,v0.b[14]"
    yield "movi v0.16b,#8\nuzp1 v0.8b,v0.8b,v0.8b\nfmov x2,v0.d[1]"
    yield ("movi v0.16b,#8\ncbz x0,1f\nins v0.b[3],w8\n"
           "1: uzp1 v0.16b,v0.16b,v1.16b\numov w2,v0.b[1]")


def vector_mask_indices():
    setup = "movi v0.16b,#0xa5\nins v0.b[11],w9\n"
    for opcode in ("orr", "bic"):
        for bits, suffix in ((16,"h"),(32,"s")):
            for width in (64,128):
                for shift in range(0,bits,8):
                    for output in ("d0","v0.d[1]"):
                        yield (setup + f"{opcode} v0.{width//bits}{suffix},#0x93,lsl #{shift}\n"
                               f"fmov x2,{output}")
    # A mask can fix just one byte, even with a completely unknown input.
    yield "orr v0.4s,#255,lsl #24\numov w2,v0.b[15]"
    yield "bic v0.8h,#255,lsl #8\numov w2,v0.b[9]"
    yield "orr v0.2s,#1\nfmov x2,v0.d[1]"
    for opcode, byte in (("and",0),("orr",255),("bic",255),("orn",0)):
        yield f"movi v1.16b,#{byte}\n{opcode} v0.16b,v0.16b,v1.16b\nfmov x2,d0"
    for byte,reg in ((0,2),(255,1)):
        yield (f"movi v0.16b,#{byte}\nmovi v{reg}.16b,#8\n"
               "bsl v0.16b,v1.16b,v2.16b\nfmov x2,v0.d[1]")
    yield "ins v1.b[3],w9\nins v2.b[3],w9\nbsl v0.16b,v1.16b,v2.16b\numov w2,v0.b[3]"
    yield "fmov d0,x9\nmovi v2.16b,#255\nbcax v0.16b,v0.16b,v1.16b,v2.16b\nfmov x2,d0"


def vector_logic_indices():
    # Recover the actual 64-bit result, not just an in-range stack slot.
    setup = ("movi v0.16b,#0x5a\nmovi v1.16b,#0x87\nmovi v2.16b,#0xb6\n"
             "ins v0.b[8],w9\nins v1.b[7],w8\nins v2.b[15],w9\n")
    for opcode in ("and", "bic", "orr", "orn", "eor", "bsl", "bit", "bif"):
        for width in (8,16):
            for output in ("d0", "v0.d[1]"):
                yield (setup + f"{opcode} v0.{width}b,v1.{width}b,v2.{width}b\n"
                       f"fmov x2,{output}")
    for dst in (0,1,2):
        for output in (f"d{dst}", f"v{dst}.d[1]"):
            for opcode in ("eor3", "bcax"):
                yield (setup + f"{opcode} v{dst}.16b,v0.16b,v1.16b,v2.16b\n"
                       f"fmov x2,{output}")
            yield setup + f"rax1 v{dst}.2d,v0.2d,v1.2d\nfmov x2,{output}"
            for distance in (0,1,8,31,63):
                yield (setup + f"xar v{dst}.2d,v0.2d,v1.2d,#{distance}\n"
                       f"fmov x2,{output}")
    yield ("mov w3,#2\nmovi v0.16b,#8\nmovi v1.16b,#0\n"
           "1: eor v0.16b,v0.16b,v1.16b\nsubs w3,w3,#1\nb.ne 1b\nfmov x2,d0")
    yield "eor v0.16b,v1.16b,v1.16b\nfmov x2,v0.d[1]"
    yield "ins v0.b[15],w9\neor3 v0.16b,v1.16b,v0.16b,v1.16b\numov w2,v0.b[15]"
    yield ("ins v1.b[8],w9\nins v1.b[9],w8\nmovi v2.16b,#0\n"
           "xar v1.2d,v1.2d,v2.2d,#1\numov w2,v1.b[8]")


def vector_indices():
    forms = [
        "fmov d0,x9\nfmov v0.d[1],x8\nfmov x2,d0",
        "fmov v0.d[1],x9\nfmov x2,v0.d[1]",
        "fmov v0.d[1],x9\nfmov s0,w9\nfmov x2,v0.d[1]",
        "fmov v0.d[1],x9\nins v0.b[0],w0\nfmov x2,v0.d[1]",
        "fmov s0,w9\nfmov s1,s0\nfmov x2,d1",
        "movi v31.16b,#8\numov w2,v31.b[15]",
        "mov w2,#255\nins v2.b[9],w2\nsmov x2,v2.b[9]\nadd x2,x2,#9",
        "ins v0.b[5],w9\nins v0.b[11],v0.b[5]\numov w2,v0.b[11]",
        "ins v0.b[5],w9\nld1 {v0.b}[6],[sp]\numov w2,v0.b[5]",
        "ins v0.b[5],w9\nins v0.b[4],w1\numov w2,v0.b[5]",
        "fmov d0,x9\ncbz x0,1f\nins v0.b[1],w9\n1: umov w2,v0.b[0]",
        "mov x3,#2\nfmov d0,x9\n1: ins v0.b[2],w1\nsub x3,x3,#1\ncbnz x3,1b\numov w2,v0.b[0]",
        "dup v0.16b,w9\ndup v1.4s,v0.s[3]\numov w2,v1.b[13]",
    ]
    for size, lanes in (("b",16), ("h",8), ("s",4), ("d",2)):
        reg = "x" if size == "d" else "w"
        for i in range(lanes):
            elem = f"v31.{size}[{i}]"
            forms.append(f"ins {elem},{reg}9\numov {reg}2,{elem}")
            forms.append(f"dup v31.{lanes}{size},{reg}8\numov {reg}2,{elem}")
    check_indices("vector", forms)
    check_indices("permutation", list(permutation_indices()))
    check_scalar_results("mask", list(vector_mask_indices()),
                         "armv8.5-a+sha3", "arm64+sha3")
    check_scalar_results("logic", list(vector_logic_indices()),
                         "armv8.5-a+sha3", "arm64+sha3")
    lost = [
        "bic v0.8h,#254\numov w2,v0.b[0]",
        "orr v0.4s,#255,lsl #24\numov w2,v0.b[14]",
        "movi v0.16b,#127\nmovi v1.16b,#8\nbsl v0.16b,v1.16b,v2.16b\nfmov x2,d0",
        "ins v1.b[3],w9\nins v2.b[3],w8\nbsl v0.16b,v1.16b,v2.16b\numov w2,v0.b[3]",
        "movi v0.16b,#0\n1: and v2.16b,v0.16b,v1.16b\nins v0.b[0],w9\ncbnz x1,1b\numov w2,v2.b[0]",
        "eor v0.16b,v1.16b,v2.16b\nfmov x2,d0",
        "movi v0.16b,#0\nmovi v1.16b,#8\n1: umov w2,v0.b[0]\neor v0.16b,v0.16b,v1.16b\ncbnz x1,1b",
        "movi v0.16b,#0\nmovi v1.16b,#0\neor3 v0.16b,v0.16b,v1.16b,v2.16b\nfmov x2,d0",
        "ins v1.b[8],w9\nmovi v2.16b,#0\nxar v1.2d,v1.2d,v2.2d,#1\numov w2,v1.b[8]",
        "movi v0.16b,#0\ncbz x0,1f\nins v0.b[0],w9\n1: orr v0.16b,v0.16b,v0.16b\nfmov x2,d0",
        "ins v0.b[8],w9\nzip2 v0.16b,v0.16b,v1.16b\numov w2,v0.h[0]",
        "ins v0.b[1],w9\ntrn2 v0.4s,v0.4s,v1.4s\numov w2,v0.b[1]",
        "ins v0.b[15],w9\next v0.16b,v0.16b,v0.16b,#1\numov w2,v0.b[15]",
        "movi v0.16b,#8\ncbz x0,1f\nins v0.b[3],w8\n1: uzp2 v0.16b,v0.16b,v1.16b\numov w2,v0.b[1]",
        "ins v0.b[1],w9\numov w2,v0.h[0]",
        "fmov d0,x9\nins v0.b[1],w0\nfmov x2,d0",
        "fmov d0,x9\nld1 {v0.b}[0],[sp]\numov w2,v0.b[0]",
        "fmov d0,x9\nldp d1,d0,[sp]\nfmov x2,d0",
        "fmov d0,x9\nld1 {v31.8b,v0.8b},[sp]\nfmov x2,d0",
        "fmov d0,x9\ncbz x0,1f\nins v0.b[0],w8\n1: umov w2,v0.b[0]",
        "fmov d0,x9\n1: umov w2,v0.b[0]\nins v0.b[0],w8\ncbnz x1,1b",
    ]
    program = "".join(cli.function(f"lost{i}", "sub sp,sp,#16\nmov x8,#0\nmov x9,#8\n"+
                                    form+"\nldr x0,[sp,x2]\nadd sp,sp,#16\nret")
                      for i, form in enumerate(lost))
    cli.assemble("lost_vectors", program, "armv8.5-a+sha3")
    rows = cli.export("lost_vectors.o", "lost-vector-out", 3, profile="arm64+sha3")
    assert len(rows) == len(lost)
    for form,row in zip(lost,rows):
        assert row.get("refused") == "unproven_stack_index", (form,row)


def constant(reg, value):
    return "\n".join(f"{'movk' if n else 'movz'} x{reg},#{(value >> n) & 65535},lsl #{n}"
                     for n in range(0, 64, 16))


def scalar_indices():
    forms = []
    for reg, bits in (("w",32), ("x",64)):
        for a,b in ((0,0), (1 << (bits-1),-1), (-7,3), (0x0123456789abcdef,bits),
                    (0x8877665544332211,bits+1), (-1,bits-1)):
            setup = constant(2,a)+"\n"+constant(3,b)+"\n"
            for op in "lslv lsrv asrv rorv sdiv udiv smax umax smin umin".split():
                forms.append(setup+f"{op} {reg}2,{reg}2,{reg}3")
            for op in "clz cls ctz cnt abs rev rev16 rbit".split()+(["rev32"] if bits == 64 else []):
                forms.append(setup+f"{op} {reg}2,{reg}2")
            for op in ("smax","smin","umax","umin"):
                forms.append(setup+f"{op} {reg}2,{reg}2,#{-128 if op[0]=='s' else 255}")
            for op in ("madd","msub"):
                for acc in (reg+"2",reg+"zr",reg+"5"):
                    forms.append(setup+constant(5,0xfedcba9876543210)+f"\n{op} {reg}2,{reg}2,{reg}3,{acc}")
            if bits == 64:
                for op in ("smaddl","umaddl","smsubl","umsubl"):
                    forms.append(setup+f"{op} x2,w2,w3,x2")
                for op in ("smulh","umulh"):
                    forms.append(setup+f"{op} x2,x2,x3")
                    forms.append(setup+f"{op} x2,x2,x2")
            for shift in (0,1,bits-1):
                forms.append(setup+f"extr {reg}2,{reg}2,{reg}3,#{shift}")
    check_scalar_results("scalar", forms, "armv8.5-a+cssc", "arm64+cssc")

    checksums = []
    for op in ("crc32","crc32c"):
        for size in ("b","h","w","x"):
            data = "x" if size == "x" else "w"
            for seed,value in ((0,0),(-1,-1),(0xfeedface12345678,0x8000000000000000),
                               (0x12345678,0x0123456789abcdef),(1,0x100)):
                setup = constant(2,seed)+"\n"+constant(3,value)+"\n"
                checksums.append(setup+f"{op}{size} w2,w2,{data}3")
            setup = constant(2,0xfedcba9876543210)+"\n"
            checksums.append(setup+f"{op}{size} w2,w2,{data}2")
            checksums.append(setup+f"{op}{size} w2,wzr,{data}2")
            checksums.append(setup+f"{op}{size} w2,w2,{data}zr")
    check_scalar_results("checksum", checksums, "armv8-a+crc", "arm64+crc")


def check_scalar_results(name, forms, arch, profile):
    # Compare all 64 result bits, including zero extension after W writes.
    results = index_results(forms, arch)
    offsets = [8*(i%2) for i in range(len(forms))]
    probes = [form+"\n"+constant(4,value ^ offset)+"\neor x2,x2,x4"
              for form,value,offset in zip(forms,results,offsets)]
    check_restores(name, probes, offsets, arch, profile)


def index_results(forms, arch):
    setup = "mov x8,#0\nmov x9,#8\n"
    oracle = ".text\n.global _start\n_start:\nmov x0,#1\nadr x10,results\n"+setup
    oracle += "".join(form+"\nstr x2,[x10],#8\n" for form in forms)
    oracle += (f"mov x0,#1\nadr x1,results\nmov x2,#{8*len(forms)}\nmov x8,#64\nsvc #0\n"
               f"mov x0,#0\nmov x8,#93\nsvc #0\n.bss\nresults: .skip {8*len(forms)}\n")
    cli.assemble("flags_oracle", oracle, arch)
    cli.call("aarch64-linux-gnu-ld", "-o", "flags_oracle", "flags_oracle.o")
    data = subprocess.check_output(["qemu-aarch64", "-cpu", "max", "flags_oracle"], cwd=cli.root)
    return struct.unpack(f"<{len(forms)}Q", data)


def check_indices(name, forms):
    arch = "armv8.5-a"
    check_restores(name, forms, index_results(forms, arch), arch, "arm64+flagm2")


def check_restores(name, forms, offsets, arch, profile):
    setup = "mov x8,#0\nmov x9,#8\n"
    assert len(offsets) == len(forms) and set(offsets) == {0, 8}
    program = []
    for i,(form, offset) in enumerate(zip(forms, offsets)):
        for wrong in (0, 8):
            body = ("sub sp,sp,#16\n"+setup+form+"\nstr x19,[sp,x2]\nmov x19,x0\n"
                    f"ldr x19,[sp,#{offset ^ wrong}]\nadd sp,sp,#16\nret")
            program.append(cli.function(f"index{i}_{wrong}", body))
    cli.assemble("flag_indices", "".join(program), arch)
    rows = cli.export("flag_indices.o", name+"-out", 3, profile=profile)
    assert len(rows) == len(program)
    for i,row in enumerate(rows):
        assert row["symbol"] == f"index{i//2}_{8*(i%2)}"
        assert ("source" in row if not i%2 else row.get("refused") == "unrestored_register"), (forms[i//2],row)
    print(name, "index differential:", len(forms), "QEMU offsets and mismatched restores")


def check_paths():
    valid = [
        "ldr h31,[x0]\nstr b31,[x1]\nret",
        "fmov v8.d[1],x0\nret",
        "str d8,[sp,#-16]!\nfmov s8,w1\nldr d8,[sp],#16\nret",
        "stp d8,d9,[sp,#-16]!\ncbz x0,1f\nfmov d9,x1\n1: ldp d8,d9,[sp],#16\nret",
        "sub sp,sp,#16\ncbz x0,1f\nstr x0,[sp]\n1: add sp,sp,#16\nret",
        "sub sp,sp,#16\n1: str x0,[sp]\nsub x0,x0,#1\ncbnz x0,1b\nadd sp,sp,#16\nret",
        "cbz x0,1f\nsub sp,sp,#16\nadd sp,sp,#16\nret\n1: ret",
        "b 1f\nsub sp,sp,#16\n1: ret",
        "str x30,[sp,#-16]!\nldr xzr,[sp],#16\nret",
    ]
    invalid = [
        "ldr h8,[x0]\nret",
        "str d8,[sp,#-16]!\nfmov d8,x1\nstr b31,[sp,#7]\nldr d8,[sp],#16\nret",
        "fmov d8,x0\nret",
        "fmov s15,w0\nret",
        "str x8,[sp,#-16]!\nfmov d8,x0\nldr d8,[sp],#16\nret",
        "str d8,[sp,#-16]!\nfmov d8,x0\nldr x8,[sp],#16\nret",
        "str d8,[sp,#-16]!\nfmov d8,x0\nldr s8,[sp],#16\nret",
        "str d8,[sp,#-16]!\nfmov d8,x0\nstr w0,[sp,#4]\nldr d8,[sp],#16\nret",
        "stp d8,d9,[sp,#-16]!\nfmov d8,x0\nldp d9,d8,[sp],#16\nret",
        "sub sp,sp,#16\nmov x2,#0\nfmov x2,d0\nldr x0,[sp,x2]\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\nret",
        "sub sp,sp,#8\nstr x0,[sp]\nadd sp,sp,#8\nret",
        "add sp,sp,#16\nsub sp,sp,#16\nret",
        "stur x1,[sp,#-8]\nret",
        "sub sp,sp,#16\ncbz x0,1f\nadd sp,sp,#16\n1: ret",
        "sub sp,sp,#16\ncbnz x0,.-4\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\ncbz x0,1f\nadd sp,sp,#16\nret\n1: ret",
        "str x0,[x19],#8\nret",
        "ldp x0,x30,[sp]\nret",
        "ldr w19,[x3]\nret",
        "ldr x18,[x3]\nret",
        "str x0,[x30,#-8]!\nret",
        "sub sp,sp,#16\nldp x0,x1,[sp],#32\nret",
    ]
    # Each half of a spanning pair needs its own private storage proof.
    valid.extend([
        "sub sp,sp,#16\nstp x19,x20,[sp,#8]\nmov x19,x0\nldr x19,[sp,#8]\nadd sp,sp,#16\nret",
        "str x19,[sp,#-16]!\nldr x19,[sp,#8]\nldr x19,[sp],#16\nret",
    ])
    invalid.extend([
        "sub sp,sp,#16\nstp x19,x20,[sp,#8]\nmov x20,x0\nldr x20,[sp,#16]\nadd sp,sp,#16\nret",
        "str x19,[sp],#-16\nmov x19,x0\nldr x19,[sp]\nadd sp,sp,#16\nret",
        "str x19,[sp,#-16]!\nmov x19,x0\nadd sp,sp,#16\nldr x19,[sp,#-16]!\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\nstur x19,[sp,#1]\nmov x19,x0\nldur x19,[sp,#1]\nadd sp,sp,#16\nret",
        "str x19,[sp,#-16]!\nstr x0,[x19,#8]!\nldr x19,[sp],#16\nret",
        "1:\nsub sp,sp,#16\ncbnz x0,1b\nadd sp,sp,#16\nret",
    ])
    # Equal incoming values survive joins. A conflicting late predecessor
    # or backedge retracts the slot proof.
    valid.extend([
        "sub sp,sp,#16\ncbz x0,1f\nmov x2,#8\nb 2f\n1: mov w2,#8\n2: str x19,[sp,x2]\nmov x19,x0\nldr x19,[sp,#8]\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\nmov x2,#8\n1: str x0,[sp,x2]\ncbnz x1,1b\nadd sp,sp,#16\nret",
    ])
    invalid.extend([
        "sub sp,sp,#16\nldr x0,[sp,x2]\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\nmov w2,#-1\nldr x0,[sp,w2,sxtw #3]\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\nmov x2,#8\ncbz x1,1f\nmov w2,#0\n1: ldr x0,[sp,x2]\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\nmov x2,#8\n1: ldr x0,[sp,x2]\nmov x2,#0\ncbnz x1,1b\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\nmov x2,#8\nldr x2,[sp,x2]\nldr x0,[sp,x2]\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\nmov x2,#8\nldp x0,x2,[sp]\nldr x0,[sp,x2]\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\nmov x2,#8\nldr x0,[x2],#8\nldr x0,[sp,x2]\nadd sp,sp,#16\nret",
        "str x19,[sp,#-16]!\nmov x2,#7\nstrb w0,[sp,x2]\nmov x19,x0\nldr x19,[sp],#16\nret",
    ])
    # Paired restores, register aliases, conditional and loop paths.
    valid.extend([
        "cbz x0, 1f\nmov x16, x0\n1:\nstp x29, x30, [sp, #-16]!\nmov x29, x0\nmov x30, x0\nldp x29, x30, [sp], #16\nret",
        "stp x29, x30, [sp, #-16]!\nmov w29, w0\nmov w30, w0\nldp x29, x30, [sp], #16\nret",
        "stp x29, x30, [sp, #-16]!\nmov x29, sp\nmov x30, x0\nldp x29, x30, [sp], #16\nstp x29, x30, [sp, #-16]!\nmov w30, w0\nldp x29, x30, [sp], #16\nret",
    ])
    invalid.extend([
        "stp x29, x30, [sp, #-16]!\nmov x29, x0\nldp x30, x29, [sp], #16\nret",
        "sub sp, sp, #16\nstr w29, [sp]\nstr w30, [sp, #8]\nmov x29, x0\nmov x30, x0\nldr w29, [sp]\nldr w30, [sp, #8]\nadd sp, sp, #16\nret",
        "stp x29, x30, [sp, #-16]!\nmov x29, x0\nldp x29, x30, [sp], #16\nstr x0, [sp, #-16]!\nldr x29, [sp]\nadd sp, sp, #16\nret",
        "cbz x0, 1f\nmov x29, x0\n1:\nmov x30, x0\nret",
    ])
    valid.extend([
        "sub sp, sp, #16\nstr x19, [sp]\ncbz x0, 1f\nmov x19, x1\nmov x2, x19\n1:\nldr x19, [sp]\nadd sp, sp, #16\nret",
        "sub sp, sp, #16\nstr x20, [sp]\ncbz x0, 2f\n1:\nmov x20, x1\nmov x2, x20\nsub x0, x0, #1\ncbnz x0, 1b\n2:\nldr x20, [sp]\nadd sp, sp, #16\nret",
        "sub sp, sp, #16\ncbnz x0, 1f\nstp x21, x22, [sp]\nmov x21, x1\nmov x22, x2\nmov x3, x22\nldp x21, x22, [sp]\n1:\nadd sp, sp, #16\nret",
    ])
    invalid.extend([
        "sub sp, sp, #16\ncbz x0, 1f\nstr x19, [sp]\n1:\nmov x19, x1\nldr x19, [sp]\nadd sp, sp, #16\nret",
        "sub sp, sp, #16\nstr x19, [sp]\nmov x19, x1\ncbz x0, 1f\nldr x19, [sp]\n1:\nadd sp, sp, #16\nret",
        "sub sp, sp, #16\nstr x19, [sp]\ncbz x0, 2f\n1:\nmov x19, x1\nstr x19, [sp]\nsub x0, x0, #1\ncbnz x0, 1b\n2:\nldr x19, [sp]\nadd sp, sp, #16\nret",
        "sub sp, sp, #16\nstr x20, [sp]\ncbz x0, 2f\n1:\nmov x20, x1\nstr x20, [x2]\nsub x0, x0, #1\ncbnz x0, 1b\n2:\nldr x20, [sp]\nadd sp, sp, #16\nret",
    ])
    # Opposite predecessor orders. Only the second slot is proven at the join.
    for branch in ("cbz x0,1f\nmov x19,x1\n1:",
                   "cbnz x0,1f\nb 2f\n1: mov x19,x1\n2:"):
        head = "sub sp,sp,#16\nstr x19,[sp,#8]\n"+branch+" str x19,[sp]\n"
        valid.append(head+"ldr x19,[sp,#8]\nadd sp,sp,#16\nret")
        invalid.append(head+"ldr x19,[sp]\nadd sp,sp,#16\nret")
    invalid.extend([
        "str x19,[sp,#-16]!\n1: cbnz x0,2f\nldr x19,[sp],#16\nret\n2: strb w1,[sp,#7]\nb 1b",
        "str x19,[sp,#-16]!\nmov x19,x0\nstr x0,[x1]\nldr x19,[sp],#16\nret",
        "str x19,[sp,#-16]!\nmov w19,w0\nadd sp,sp,#16\nsub sp,sp,#16\nldr x19,[sp],#16\nret",
        "str x19,[sp]\nmov x19,x0\nldr x19,[sp]\nret",
        "stp x29,x30,[sp,#-16]!\nmov x29,sp\nldp x30,x29,[sp],#16\nret",
    ])
    # The saved interval is [8,16). Sweep all starting bytes and transfer
    # widths, including writes straddling either end and adjacent stores.
    for store, width in (("sturb w1",1), ("sturh w1",2), ("stur w1",4), ("stur x1",8)):
        for start in range(25):
            body = ("sub sp,sp,#32\nstr x19,[sp,#8]\nmov x19,x0\n"
                    f"{store},[sp,#{start}]\nldr x19,[sp,#8]\nadd sp,sp,#32\nret")
            (invalid if start<16 and start+width>8 else valid).append(body)
    path_oracle(valid, invalid)
    cli.assemble("paths", "".join(cli.function(f"path{i}",body)
                                     for i, body in enumerate(valid+invalid)))
    rows = cli.export("paths.o", "paths-out", 3)
    assert len(rows) == len(valid)+len(invalid)
    print("Frame paths:", len(valid), "accepted,", len(invalid), "refused")
    for row, body in zip(rows[:len(valid)], valid):
        assert "source" in row, (row,body)
    for row, body in zip(rows[len(valid):], invalid):
        assert "refused" in row and "source" not in row, (row,body)


def mixed_transfer_support():
    # Put UDF first to exercise partial availability on every guest CPU.
    # A missing wrapper traps, while a missing call leaves the sum wrong.
    leaves = {"missing_leaf": (0, "mov x1,#7\nret"),
              "load_leaf": (0xf9400060, "ldr x0,[x3]\nret")}
    driver = cli.function("_start", """sub sp,sp,#16
mov x3,sp
mov x0,#23
str x0,[sp]
mov x0,#0
mov x1,#0
bl missing_leaf
bl load_leaf
add x0,x0,x1
sub x0,x0,#30
mov x8,#93
svc #0""")
    for big in (False,True):
        cli.assemble("mixed_access","".join(cli.function(name,f".inst {word:#x}\nret")
                     for name,(word,_) in leaves.items()),big=big)
        _,versions = cli.transfer_guests("mixed_access",big,driver,leaves)
        assert versions[0] is None and versions[0xf9400060]


if __name__ == "__main__":
    cli.cli = Path(sys.argv[1]).resolve()
    for tool in ("ccache","aarch64-linux-gnu-gcc","aarch64-linux-gnu-ld","qemu-aarch64"):
        if not shutil.which(tool):
            print("missing", tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as work:
        cli.root = Path(work)
        mixed_transfer_support()
        prefetch()
        prefetch_execution.verify(sys.argv[2])
        rcpc3()
        lscp()
        authenticated_loads.verify(sys.argv[2])
        atomic_block_execution.verify(sys.argv[2])
        guarded_store_execution.verify(sys.argv[2])
        tag_execution.verify(sys.argv[2])
        bulk_execution.verify(sys.argv[2])
        checked_execution.verify(sys.argv[2])
        unprivileged_transfers.verify(sys.argv[2])
        floating_atomics.verify(sys.argv[2])
        flag_indices()
        scalar_indices()
        vector_indices()
        check_paths()
        execute()
        concurrent()

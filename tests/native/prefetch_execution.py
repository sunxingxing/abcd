# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare lifted hint requests to an integer model, without simulating caches."""
import os
from pathlib import Path
import struct
import subprocess

import elf_cli as cli


def cases():
    for op in range(32):
        base = 31 if op % 2 else 1
        scale = (0, 4095, 1, 2048)[op % 4]
        offset = (-256, 255, -1, 0)[op % 4]
        literal = (-1048576, 1048572, -4, 0)[op % 4]
        yield 0xf9800000 | scale << 10 | base << 5 | op, "imm", op, base, 8*scale
        yield 0xf8800000 | (offset % 512) << 12 | base << 5 | op, "signed", op, base, offset
        yield 0xd8000000 | (literal % (1<<21)) << 3 | op, "pc", op, 0, literal
    for op in range(24):
        option = (2, 3, 6, 7)[op % 4]
        scaled = (op//4) % 2
        base = 31 if op >= 8 else 1
        index = 31 if op >= 16 else 2
        word = 0xf8a00800 | index << 16 | option << 13 | scaled << 12 | base << 5 | op
        yield word, "index", op, base, (option, scaled, index)
    for op in range(64):
        base = 31 if op & 1 else 1
        index = 2 if op != 63 else 31
        option = (2, 3, 6, 7)[op // 16]
        word = 0xf8a00818 | index << 16 | option << 13 | (op//8 % 2) << 12 | base << 5 | op%8
        yield word, "range", op, base, index


def inputs():
    for reuse in range(16):
        length = (0, -1, -(1<<21), (1<<21)-1)[reuse % 4]
        stride = (-1, (1<<21)-1, 0, -(1<<21))[reuse//4]
        count = (1, 65536, 32769, 2)[reuse % 4]
        metadata = (reuse << 60 | stride % (1<<22) << 38 |
                    (count-1) << 22 | length % (1<<22))
        yield metadata, (length, stride, count, 0 if not reuse else 2**(30-reuse))


def records(items):
    data = bytearray()
    for i, (_, kind, op, base, arg) in enumerate(items):
        for enabled in (False, True):
            for meta, fields in inputs():
                origin = 0xfffffffffffffff0 if base==1 else 16
                address = origin
                event = 1
                details = (0,0,0,0)
                if kind == "range":
                    event = 2 if enabled else 0
                    details = fields if arg==2 else (0,0,1,0)
                elif kind == "index":
                    option, scaled, reg = arg
                    value = meta if reg==2 else 0
                    if option == 2:
                        value %= 1 << 32
                    if option == 6:
                        value = (value + (1<<31)) % (1<<32) - (1<<31)
                    address += value * (8 if scaled else 1)
                else:
                    if op >= 24 and not (enabled and kind=="imm" and op==24):
                        event = 0
                    address = (0x400000+8*i if kind=="pc" else origin) + arg
                data.extend(struct.pack("=QQIIiiII",meta,address%(1<<64),event,op,*details))
    return data


HOST = r"""
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include "abcd/arm64/prefetch.h"
using u64=unsigned long long;
using u32=std::uint32_t;
struct RegisterState {
    u64 x1=0xfffffffffffffff0ull,x2=0,sp=16,address=0;
    unsigned event=0,code=0;
    bool n=false,z=false,c=false,v=false;
    abcd::arm64::PrefetchRange range{};
    u64 function_address(unsigned i) const { return 0x400000ull+8*i; }
    void prefetch(u64 a,unsigned c) {
        if(event) std::abort();
        event=1; address=a; code=c;
    }
    void range_prefetch(u64 a,abcd::arm64::PrefetchRange r,unsigned c) {
        prefetch(a,c); event=2; range=r;
    }
};
void check(void (*run)(RegisterState&),unsigned index) {
    for(int i=0;i<16;++i) {
        RegisterState s;
        u64 address;
        u32 event,code,count,reuse;
        std::int32_t length,stride;
        auto read=[](auto& v) {
            if(std::fread(&v,sizeof(v),1,stdin)!=1) std::abort();
        };
        read(s.x2); read(address); read(event); read(code);
        read(length); read(stride); read(count); read(reuse);
        s.n=i&8; s.z=i&4; s.c=i&2; s.v=i&1;
        const auto before=s;
        run(s);
        if(s.event!=event || (event && (s.address!=address || s.code!=code)) ||
           s.x1!=before.x1 || s.x2!=before.x2 || s.sp!=before.sp ||
           s.n!=before.n || s.z!=before.z || s.c!=before.c || s.v!=before.v ||
           (event==2 && (s.range.length!=length || s.range.stride!=stride ||
                         s.range.count!=count || bool(s.range.reuse)!=bool(reuse) ||
                         s.range.reuse.value_or(0)!=reuse))) {
            std::fprintf(stderr,"hint %u input %d: got %u %llu %u, expected %u %llu %u\n",
                         index,i,s.event,s.address,s.code,event,address,code);
            std::abort();
        }
    }
}
"""


def compare_guest(items, order):
    # Run the exact input object. No cache-state or extension-enable claim:
    # an implementation may ignore a hint and preserve the same registers.
    big = order=="be"
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    cpus = ["cortex-a53","max"]
    lines = [".text", ".global _start", "_start:", "mov x21,sp", "mov x9,16",
             "mov sp,x9", "adr x20,results"]
    for i in range(len(items)):
        lines.extend(["adr x19,inputs","mov x22,16","1: ldp x2,x3,[x19],#16",
                      "mov x1,#-16","msr nzcv,x3",f"bl hint{i}","mrs x3,nzcv",
                      "mov x4,sp","stp x1,x2,[x20],#16","stp x3,x4,[x20],#16",
                      "subs x22,x22,1","b.ne 1b"])
    values = [(meta,i<<28) for i,(meta,_) in enumerate(inputs())]
    size = len(items)*len(values)*32
    lines.extend(["mov sp,x21","adr x1,results",f"ldr x2,={size}","mov x8,64",
                  "1: mov x0,1","svc 0","cmp x0,0","b.le 2f","add x1,x1,x0",
                  "subs x2,x2,x0","b.ne 1b","mov x0,0","2: mov x8,93","svc 0",
                  ".ltorg",".balign 16","inputs:"])
    lines.extend(f".quad {meta},{flags}" for meta,flags in values)
    lines.extend([".bss",".balign 16",f"results: .skip {size}"])
    cli.assemble("hint_driver","\n".join(lines)+"\n",big=big)
    cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-Ttext=0x400000",
             "-o","hint_guest","requests.o","hint_driver.o")
    cli.call("aarch64-linux-gnu-objcopy","-O","binary","-j",".text","hint_guest","hints.bin")
    text = (cli.root/"hints.bin").read_bytes()
    for i,(word,*_) in enumerate(items):
        assert struct.unpack_from("<II",text,i*8)==(word,0xd65f03c0)
    expected = b"".join(struct.pack(">4Q" if big else "<4Q",2**64-16,meta,flags,16)
                        for meta,flags in values)
    for cpu in cpus:
        result = subprocess.check_output([emulator,"-cpu",cpu,"hint_guest"],cwd=cli.root)
        assert len(result)==size
        for i,item in enumerate(items):
            assert result[i*len(expected):(i+1)*len(expected)]==expected, (cpu,order,item)
    return dict(environment="linux-user",version=cli.call(emulator,"--version").splitlines()[0],
                cpus=cpus,observed=["x1","x2","sp","nzcv"],nzcv_inputs=16)


def verify(compiler):
    items = list(cases())
    names = [f"hint{i}" for i in range(len(items))]
    (cli.root/"requests.S").write_text("".join(
        cli.function(name, f".inst {item[0]:#x}\nret") for name,item in zip(names,items)))
    data = records(items)
    for order in ("le", "be"):
        cli.call("ccache","aarch64-linux-gnu-gcc","-mlittle-endian" if order=="le" else "-mbig-endian",
                 "-c","requests.S","-o","requests.o")
        code = HOST
        groups = []
        for suffix,profile in (("plain","arm64"), ("extended","arm64+pcdphint+rprfm")):
            directory = "requests-"+suffix+"-"+order
            rows = cli.export("requests.o",directory,profile=profile)
            assert [r["symbol"] for r in rows] == names
            code += "namespace "+suffix+" {\n"
            for row in rows:
                code += (cli.root/directory/row["source"]).read_text()+"\n"
            code += "}\n"
            groups.append(rows)
        code += "int main(){\n"
        for i,(off,on) in enumerate(zip(*groups)):
            code += f"check(plain::{off['id']},{i});check(extended::{on['id']},{i});\n"
        (cli.root/"requests.cc").write_text(code+"}\n")
        cli.call("ccache",compiler,"-std=c++20","-I",str(Path(__file__).resolve().parents[2]/"include"),
                 "-c","requests.cc","-o","requests-host.o")
        cli.call(compiler,"requests-host.o","-o","requests-host")
        subprocess.run(["./requests-host"],cwd=cli.root,input=data,check=True)
        runtime = compare_guest(items,order)
        if os.environ.get("ABCD_ARM64_EVIDENCE"):
            _, probes = cli.record_differential("requests.o",groups[1],groups[0],32,oracle="integer_model")
            assert len(probes)==len(items)
            cli.write_evidence("hint_state",order,[
                dict(p,oracle="qemu",executions=16,runtime=runtime) for p in probes])

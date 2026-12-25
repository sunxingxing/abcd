# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare lifted hint requests to an integer model, without simulating caches."""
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
                    address = (65536+8*i if kind=="pc" else origin) + arg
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
    abcd::arm64::PrefetchRange range{};
    u64 function_address(unsigned i) const { return 65536ull+8*i; }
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
        const auto before=s;
        run(s);
        if(s.event!=event || (event && (s.address!=address || s.code!=code)) ||
           s.x1!=before.x1 || s.x2!=before.x2 || s.sp!=before.sp ||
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
        cli.record_differential("requests.o",groups[1],groups[0],32,oracle="integer_model")

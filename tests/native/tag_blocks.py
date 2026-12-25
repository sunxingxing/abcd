# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent packed-tag and tag-and-zero traces with precise fault injection."""
from pathlib import Path
import subprocess

import elf_cli as cli


def vectors(kind, stack, zero_register):
    # A trace consists of granule numbers and event bytes. 16 means read,
    # 17 means zero the data, and 0..15 are the tags written.
    source = 0xfedcba987654321b
    data = bytearray()
    count = 0
    for size in (16, 32, 64, 128, 256):
        for slot in range(16):
            address = 256 + 16*slot + (0 if stack else 13)
            first = address // size * (size // 16)
            trace = bytearray()
            result = 0
            for granule in range(first, first + size//16):
                index = granule % 16
                if kind == 3:
                    trace.extend([granule, 16])
                    result += ((granule*7+3)%16) * 16**index
                else:
                    tag = 0 if zero_register else (source // 16**(0 if kind == 5 else index))%16
                    trace.extend([granule, tag])
                    if kind == 5:
                        trace.extend([granule, 17])
            # One EL0 rejection, one successful execution and one synchronous
            # fault per event, including after a tag but before zeroing data.
            for stop in range(-2, len(trace)//2):
                data.extend([size.bit_length()-1, slot, stop+2, len(trace)//2])
                data.extend(result.to_bytes(8, "little"))
                data.extend(trace)
                count += 1
    return data, count


HOST = r"""
#include <cstdlib>
#include <cstdio>
#include "abcd/arm64/tag_block.h"
using namespace abcd::arm64;
using u64=std::uint64_t;
constexpr u64 source=0xfedcba987654321bULL;
struct RegisterState {
    u64 x0=source, x1=0, sp=0;
    TagBlockControls controls{};
    unsigned char events[64]{};
    int cursor=0, stop=0, length=0, stack_checks=0;
    void CheckStackAlignment(u64 a) {
        if(a!=sp || a%16 || cursor) std::abort();
        ++stack_checks;
    }
    void event(u64 address,unsigned code) {
        if(cursor>=length || address!=16u*events[cursor*2] || code!=events[cursor*2+1])
            std::abort();
        if(cursor==stop) throw 1;
        ++cursor;
    }
    unsigned ReadTag(u64 a) {event(a,16); return (a/16*7+3)&15;}
    void WriteTag(u64 a,unsigned tag) {event(a,tag);}
    void ZeroGranule(u64 a) {event(a,17);}
    template<TagBlockAction action> u64 transfer(u64 address,bool stack,u64 data) {
        auto result=TransferTagBlock<action>(*this,controls,address,stack,data);
        if(!result) throw 2;
        return *result;
    }
    u64 load_tag_block(u64 b,bool s) {return transfer<TagBlockAction::kLoad>(b,s,0);}
    void store_tag_block(u64 b,bool s,u64 d) {transfer<TagBlockAction::kStore>(b,s,d);}
    void zero_tag_block(u64 b,bool s,u64 d) {transfer<TagBlockAction::kZero>(b,s,d);}
};
void check(void (*run)(RegisterState&),int count,bool stack,bool load,bool zero) {
    for(int i=0;i<count;++i) {
        RegisterState s;
        unsigned char input[12];
        if(std::fread(input,1,12,stdin)!=12) std::abort();
        s.stop=int(input[2])-2;
        s.length=input[3];
        if(s.length>32 || std::fread(s.events,2,s.length,stdin)!=unsigned(s.length)) std::abort();
        unsigned size=1u<<input[0], other=size==64 ? 32 : 64;
        s.controls={s.stop==-2 ? ExceptionLevel::kEL0 : ExceptionLevel::kEL1,
                    zero ? other : size, zero ? size : other};
        s.sp=256+16*input[1]; s.x1=s.sp+13;
        const auto before=s;
        try {run(s); if(s.stop!=-1) std::abort();}
        catch(int reason) {
            if(s.stop==-1 || reason!=(s.stop==-2 ? 2 : 1)) std::abort();
        }
        u64 expected=0;
        for(int j=11;j>=4;--j) expected=expected*256+input[j];
        if(s.cursor!=(s.stop==-2 ? 0 : s.stop==-1 ? s.length : s.stop) ||
           s.stack_checks!=int(stack && s.stop!=-2) || s.x1!=before.x1 || s.sp!=before.sp ||
           s.x0!=(load && s.stop==-1 ? expected : source)) std::abort();
    }
}
"""


def compare(compiler, order, items, rows, directory):
    code = HOST
    checks, probes = [], []
    data = bytearray()
    for row, (word, _, kind, *_) in zip(rows, items):
        if kind not in (3, 4, 5):
            continue
        stack, discard = (word >> 5 & 31) == 31, (word & 31) == 31
        records, n = vectors(kind, stack, discard)
        data.extend(records)
        code += (cli.root/directory/row["source"]).read_text()+"\n"
        checks.append(f"check({row['id']},{n},{int(stack)},{int(kind==3 and not discard)},{int(kind==5)});")
        probes.append(dict(word=word, probe=row["symbol"], executions=n, byte_order=order,
                           oracle="integer_model", disabled="requires_mte2"))
    (cli.root/"tag_blocks.cc").write_text(code+"int main(){\n"+"\n".join(checks)+"\n}\n")
    cli.call("ccache",compiler,"-std=c++20","-I",str(Path(__file__).resolve().parents[2]/"include"),
             "-c","tag_blocks.cc","-o","tag_blocks.o")
    cli.call(compiler,"tag_blocks.o","-o","tag_blocks")
    subprocess.run(["./tag_blocks"],cwd=cli.root,input=data,check=True)
    return probes

# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare generated user-mode tag operations with a real QEMU tag mapping."""
import os
import subprocess

import elf_cli as cli


# Normalized addresses are relative to the mapping start, keeping negative offsets in range.
# The four granules cover a leading guard, two possible writes and a tail.
MODEL = r"""
#include <cstdio>
#include <cstdlib>
#include <cstring>
using u64 = unsigned long long;
struct RegisterState {
    static constexpr u64 mask = 15ULL << 56;
    u64 x0 = 0xa700000000001234ULL, x1 = (11ULL << 56) + 8192;
    u64 x2 = 0x123456789abcdef0ULL, sp = (13ULL << 56) + 8192;
    unsigned char bytes[64], tags[4] = {1,3,5,7};
    int origin;
    unsigned allowed;
    RegisterState(int offset, unsigned tag):origin(offset), allowed(tag) {
        if (tag==9) {
            x0 &= ~mask;
            x1 = (15ULL << 56) + 8192;
            sp = (2ULL << 56) + 8192;
        }
        for(int i=0;i<4;++i) std::memset(bytes+i*16,0xcc+i,16);
    }
    int index(u64 address) {
        for(int i=0;i<4;++i)
            if ((address & ~mask) == u64(8192+origin+(i-1)*16)) return i;
        std::abort();
    }
    u64 random_tag(u64 base,u64 exclude) {
        return (base & ~mask) | ((exclude >> allowed & 1) ? 0 : u64(allowed)<<56);
    }
    u64 load_tag(u64 base,bool,int offset,u64 old) {
        return (old & ~mask) | u64(tags[index(base+offset)])<<56;
    }
    u64 write(u64 base,int offset,bool post,u64 source,int count,bool zero) {
        int first=index(post ? base : base+offset);
        if (first+count>4) std::abort();
        for(int i=first;i<first+count;++i) {
            tags[i]=(source>>56)&15;
            if(zero) std::memset(bytes+i*16,0,16);
        }
        return base+offset;
    }
    u64 store_tags(u64 base,bool,int offset,bool post,u64 x,int n) {
        return write(base,offset,post,x,n,false);
    }
    u64 zero_granules(u64 base,bool,int offset,bool post,u64 x,int n) {
        return write(base,offset,post,x,n,true);
    }
    static void emit(unsigned char* out,u64 x) {
        for(int i=0;i<8;++i) out[BIG ? 7-i : i]=x>>(8*i);
    }
    u64 store_tagged_pair_ORDER(u64 base,bool,int offset,bool post,u64 x,u64 y) {
        u64 address=post ? base : base+offset;
        auto data=bytes+index(address)*16;
        emit(data,x);
        emit(data+8,y);
        return write(base,offset,post,address,1,false);
    }
    void snapshot() {
        unsigned char regs[64];
        u64 values[]={x0,x1,x2,sp,tags[0],tags[1],tags[2],tags[3]};
        for(int i=0;i<8;++i) emit(regs+8*i,values[i]);
        std::fwrite(regs,1,64,stdout);
        std::fwrite(bytes,1,64,stdout);
    }
};
"""


def compare(compiler, order, items, rows, directory):
    big = order == "be"
    code = MODEL.replace("BIG",str(big).lower()).replace("pair_ORDER","pair_"+order)
    selected = [(row,item) for row,item in zip(rows,items) if item[2] not in (3,4,5)]
    for row,_ in selected:
        code += (cli.root/directory/row["source"]).read_text()+"\n"
    code += "int main(){\n"
    # Linux mmap with PROT_READ | PROT_WRITE | PROT_MTE. Set the allowed
    # tag via PR_SET_TAGGED_ADDR_CTRL, without enabling data access faults.
    lines = [".arch armv8.5-a+memtag",".global _start","_start:",
             "mov x0,0","mov x1,16384","mov x2,35","mov x3,34","mov x4,-1",
             "mov x5,0","mov x8,222","svc 0","cmp x0,0","b.lt failed",
             "mov x19,x0","add x20,x0,8192","mov x21,sp","adr x22,snapshots"]
    trials = []
    # Change the stored tags too. A different IRG inclusion mask alone
    # would repeat the exact same transfer for every non-IRG instruction.
    for tag, source, base, stack in ((5,7,11,13), (9,0,15,2)):
        lines += ["mov x0,55",f"mov x1,#{1+(8<<tag)}","mov x2,0","mov x3,0",
                  "mov x4,0","mov x8,167","svc 0","cbnz x0,failed"]
        for row,(_,asm,kind,offset,mode,_) in selected:
            origin = 0 if mode == 1 else offset
            trials.append((asm,tag))
            code += f"{{RegisterState s({origin},{tag});"
            lines += [f"mov x10,#{origin}","add x10,x20,x10"]
            for i,pos in enumerate((-16,0,16,32)):
                halfword = (0xcc+i)*257
                lines += [f"mov x11,#{(2*i+1)<<56}","add x11,x11,x20",
                          f"mov x12,#{halfword}",f"movk x12,#{halfword},lsl 16",
                          "orr x12,x12,x12,lsl 32",
                          f"stp x12,x12,[x10,#{pos}]",f"stg x11,[x10,#{pos}]"]
            lines += ["mov x0,0x1234",f"movk x0,#{0xa000 | source<<8},lsl 48",
                      f"mov x1,#{base<<56}","add x1,x1,x20",
                      f"mov x9,#{stack<<56}","add sp,x20,x9"]
            if kind == 1:
                # With all tags excluded IRG must fall back to tag zero.
                exclude = 65535 if tag == 9 else 0
                lines.append(f"mov x2,#{exclude}")
                code += f"s.x2={exclude};"
            else:
                lines += ["mov x2,0xdef0","movk x2,0x9abc,lsl 16",
                          "movk x2,0x5678,lsl 32","movk x2,0x1234,lsl 48"]
            code += f"{row['id']}(s);s.snapshot();}}\n"
            lines.append("bl "+row["symbol"])
            if kind == 1:
                lines.append("sub x0,x0,x19")
            lines += ["sub x1,x1,x19","mov x9,sp","sub x9,x9,x19","mov sp,x21",
                      "stp x0,x1,[x22]","stp x2,x9,[x22,#16]"]
            for i,pos in enumerate((-16,0,16,32)):
                lines += [f"ldg x11,[x10,#{pos}]","ubfx x11,x11,56,4",
                          f"str x11,[x22,#{32+i*8}]",f"ldp x11,x12,[x10,#{pos}]",
                          f"stp x11,x12,[x22,#{64+i*16}]"]
            lines.append("add x22,x22,128")
    size = 128*len(trials)
    lines += ["mov x0,1","adr x1,snapshots",f"mov x2,{size}","mov x8,64","svc 0",
              "mov x0,0","failed:","mov x8,93","svc 0",".data",".balign 16",
              f"snapshots: .zero {size}"]
    (cli.root/"tag_mapping.S").write_text("\n".join(lines)+"\n")
    cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
             "-c","tag_mapping.S","-o","tag_mapping.o")
    cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-o",
             "tag_guest","tag_mapping.o","tags.o")
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    expected = subprocess.check_output([emulator,
                                       "-cpu","max","tag_guest"],cwd=cli.root)
    (cli.root/"tag_model.cc").write_text(code+"}\n")
    cli.call("ccache",compiler,"-std=c++20","-c","tag_model.cc","-o","tag_model.o")
    cli.call(compiler,"tag_model.o","-o","tag_model")
    actual = subprocess.check_output([cli.root/"tag_model"],cwd=cli.root)
    assert len(actual) == len(expected) == size
    for i,trial in enumerate(trials):
        for pos in range(i*128,(i+1)*128,8):
            a,b = actual[pos:pos+8],expected[pos:pos+8]
            assert a == b,(order,trial,pos%128,a.hex(),b.hex())
    print("MTE register, allocation tag and data snapshots:",order,len(trials))
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        runtime = dict(environment="linux-user", version=cli.call(emulator,"--version").splitlines()[0],
                       cpus=["max"], observed=["x0","x1","x2","sp","allocation_tags4","memory64"])
        cli.write_evidence("tag_mapping",order,[
            dict(word=item[0],probe=row["symbol"],executions=2,byte_order=order,
                 oracle="qemu",disabled=None,runtime=runtime) for row,item in selected])

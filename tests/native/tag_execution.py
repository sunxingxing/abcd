# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independently assemble tag transfers and execute the generated callbacks."""
import os
import signal

import memory_controls as controls

import elf_cli as cli
import tag_mapping
import tag_blocks


def cases():
    # word, assembly, callback id, displacement, mode, granules
    yield 0x9ac21020, "irg x0,x1,x2", 1, 0, 0, 0
    yield 0x9adf13e0, "irg x0,sp,xzr", 1, 0, 0, 0
    yield 0xd9700020, "ldg x0,[x1,#-4096]", 2, -4096, 0, 1
    yield 0xd96ff03f, "ldg xzr,[x1,#4080]", 2, 4080, 0, 1
    yield 0xd9e00020, "ldgm x0,[x1]", 3, 0, 0, 0
    yield 0xd9a00020, "stgm x0,[x1]", 4, 0, 0, 0
    yield 0xd920003f, "stzgm xzr,[x1]", 5, 0, 0, 0
    yield 0xd9e003ff, "ldgm xzr,[sp]", 3, 0, 0, 0
    yield 0xd9a003ff, "stgm xzr,[sp]", 4, 0, 0, 0
    yield 0xd92003e0, "stzgm x0,[sp]", 5, 0, 0, 0
    for kind, mnemonic in enumerate(("stg","stzg","st2g","stz2g","stgp")):
        pair = kind == 4
        for mode in (1,2,3):
            units = (-64 if pair else -256) if mode == 1 else (63 if pair else 255) if mode == 2 else -1
            offset = units * 16
            address = f"[x1],#{offset}" if mode == 1 else f"[x1,#{offset}]" + ("!" if mode == 3 else "")
            if pair:
                word = 0x68000820 | mode << 23 | (units & 127) << 15
                yield word, "stgp x0,x2,"+address, 8, offset, mode, 1
            else:
                src = 31 if mode == 2 else 0
                word = 0xd9200020 | src | mode << 10 | (units & 511) << 12 | kind << 22
                yield word, mnemonic+(" sp," if src else " x0,")+address, 6+(kind&1), offset, mode, 1+(kind>>1)
    yield 0xd9201421, "stg x1,[x1],#16", 6, 16, 1, 1
    yield 0xd9200bff, "stg sp,[sp]", 6, 0, 2, 1


HOST = r"""
#include <cstdlib>
using u64 = unsigned long long;
struct RegisterState {
    u64 x0=11, x1=22, x2=33, sp=64;
    int calls=0, kind=0, offset=0, count=0;
    u64 base=0, source=0, other=0;
    bool post=false, stack=false, fault=false;
    u64 record(int k,u64 b,bool s,u64 x,int d=0,bool p=false,int n=0,u64 y=0){
        if (++calls!=1) std::abort();
        kind=k; base=b; stack=s; source=x; offset=d; post=p; count=n; other=y;
        if (fault) throw 1;
        return 0x123456789ULL;
    }
    u64 random_tag(u64 b,u64 x){return record(1,b,false,x);}
    u64 load_tag(u64 b,bool s,int d,u64 x){return record(2,b,s,x,d,false,1);}
    u64 load_tag_block(u64 b,bool s){return record(3,b,s,0);}
    void store_tag_block(u64 b,bool s,u64 x){record(4,b,s,x);}
    void zero_tag_block(u64 b,bool s,u64 x){record(5,b,s,x);}
    u64 store_tags(u64 b,bool s,int d,bool p,u64 x,int n){return record(6,b,s,x,d,p,n);}
    u64 zero_granules(u64 b,bool s,int d,bool p,u64 x,int n){return record(7,b,s,x,d,p,n);}
    u64 store_tagged_pair_ORDER(u64 b,bool s,int d,bool p,u64 x,u64 y){
        return record(8,b,s,x,d,p,1,y);
    }
};
"""


def run_host(compiler, order, items, rows, directory):
    code = HOST.replace("pair_ORDER", "pair_"+order)
    for row in rows:
        code += (cli.root/directory/row["source"]).read_text()+"\n"
    code += "int main(){\n"
    for row,(word,_,kind,offset,mode,count) in zip(rows,items):
        dst, base = word & 31, (word >> 5) & 31
        src = {0:11, 1:22, 31:64 if kind in (6,7) else 0}[dst]
        if kind == 1:
            src = 0 if base == 31 else 33
        if kind == 3:
            src = 0
        # Distinct callback result catches premature and missing writeback.
        trials = 1 if kind == 1 else 2
        code += f"""
    for (int fault=0;fault<{trials};++fault){{
        RegisterState s;
        s.fault=fault;
        try {{ {row['id']}(s); if(fault) std::abort(); }}
        catch(int) {{ if(!fault) std::abort(); }}
        if(s.calls!=1 || s.kind!={kind} || s.base!={64 if base==31 else 22} ||
           s.stack!={int(base==31 and kind!=1)} || s.source!={src} || s.offset!={offset} ||
           s.post!={int(mode==1)} || s.count!={count} || s.other!={33 if kind==8 else 0} ||
           s.x0!=(!fault && {int(kind<=3 and dst==0)} ? 0x123456789ULL : 11) ||
           s.x1!=(!fault && {int(mode in (1,3))} ? 0x123456789ULL : 22) ||
           s.x2!=33 || s.sp!=64) std::abort();
    }}
"""
    (cli.root/"tags.cc").write_text(code+"}\n")
    cli.call("ccache",compiler,"-std=c++20","-c","tags.cc","-o","tag_host.o")
    cli.call(compiler,"tag_host.o","-o","tag_host")
    cli.call("./tag_host")


def stack_proofs():
    # A tag alone neither stores a preserved register nor destroys its bytes.
    program = ""
    cases = [("stg sp,[sp]",True), ("st2g sp,[sp]",True), ("stgm x0,[sp]",True),
             ("stgp x19,x20,[sp]",True), ("stzg sp,[sp]",False),
             ("stz2g sp,[sp]",False), ("stzgm x0,[sp]",False)]
    for i,(operation,_) in enumerate(cases):
        body = f"""sub sp,sp,#32
stp x19,x20,[sp]
{operation}
mov x19,x0
ldp x19,x20,[sp]
add sp,sp,#32
ret"""
        program += cli.function(f"save{i}",body)
    program += cli.function("no_save","sub sp,sp,#16\nstg x19,[sp]\nmov x19,x0\nldr x19,[sp]\nadd sp,sp,#16\nret")
    program += cli.function("no_restore","sub sp,sp,#16\nstr x19,[sp]\nmov x19,x0\nldg x19,[sp]\nadd sp,sp,#16\nret")
    cli.assemble("tag_stack",program,"armv8.5-a+memtag")
    rows = cli.export("tag_stack.o","tag-stack",3,profile="arm64+mte2")
    assert [r["symbol"] for r in rows] == [f"save{i}" for i in range(len(cases))]+["no_save","no_restore"]
    for row,ok in zip(rows,[valid for _,valid in cases]+[False,False]):
        if ok:
            assert "source" in row, row
        else:
            reason = "unrestored_register" if row["symbol"]=="no_restore" else "preserved_register_modified"
            assert row.get("refused")==reason, row


def verify(compiler):
    stack_proofs()
    items = list(cases())
    cli.check_assembler(items,"armv8.5-a+memtag")
    names = [f"tag{i}" for i in range(len(items))]
    program = "".join(cli.function(name,f".inst {word:#x}\nret")
                      for name,(word,*_) in zip(names,items))
    (cli.root/"tags.S").write_text(program)
    for order in ("le","be"):
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if order=="be" else "-mlittle-endian",
                 "-c","tags.S","-o","tags.o")
        directory = "tags-"+order
        disabled = cli.export("tags.o",directory+"-off",3)
        partial = cli.export("tags.o",directory+"-base",3,profile="arm64+mte")
        rows = cli.export("tags.o",directory,profile="arm64+mte2")
        for result in (disabled,partial,rows):
            assert [r["symbol"] for r in result] == names
        probes = []
        for i,(word,_,kind,*_) in enumerate(items):
            block = kind in (3,4,5)
            gate = "requires_mte2" if block else "requires_mte"
            assert disabled[i].get("refused")==gate, disabled[i]
            if block:
                assert partial[i].get("refused")==gate
            else:
                assert "source" in partial[i]
            probes.append(dict(word=word, probe=names[i], executions=1 if kind==1 else 2,
                               byte_order=order, oracle="callback", disabled=gate))
        run_host(compiler,order,items,rows,directory)
        sites = [(p["word"],p["probe"]) for p in probes if p["disabled"]=="requires_mte2"]
        controls.check_el0_faults(order,"tags.o",sites,"tag_block_fault",
                                  "requires_mte2",signal.SIGILL,1)
        blocks = tag_blocks.compare(compiler,order,items,rows,directory)
        tag_mapping.compare(compiler,order,items,rows,directory)
        if os.environ.get("ABCD_ARM64_EVIDENCE"):
            cli.write_evidence("tags.o",order,probes)
            cli.write_evidence("tag_blocks",order,blocks)

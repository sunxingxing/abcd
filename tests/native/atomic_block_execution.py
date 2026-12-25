# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Execute lifted 64-byte requests against a recording, faultable runtime."""
import os
import struct
import subprocess

import elf_cli as cli
import memory_controls as controls


def cases():
    # Each tuple encodes the transfer start, address and status register.
    for kind, op, word in (("load","ld64b",0xf83fd000), ("store","st64b",0xf83f9000),
                           ("status","st64bv",0xf820b000), ("accdata","st64bv0",0xf820a000)):
        status = kind in ("status","accdata")
        for first,base,result in ((0,7,7),(2,31,31),(8,0,9),(10,1,1)):
            if first == 10 and not status:
                continue
            address = "sp" if base==31 else f"x{base}"
            prefix = ("xzr," if result==31 else f"x{result},") if status else ""
            encoded = word | base<<5 | first | (result<<16 if status else 0)
            yield encoded, f"{op} {prefix}x{first},[{address}]", kind, first, base, result


HOST = controls.HEADER + r"""
using u64 = std::uint64_t;
using Block = BlockRegisters;
constexpr bool big=BIG;
constexpr std::uint32_t access_data=0xa9b8c7d6;
constexpr u64 origin = 0x1234567800000000ull;
constexpr u64 response = 0xfedcba9876543210ull;
struct RegisterState {
    REGISTERS
    u64 sp=64;
    int calls=0, expected=0, mode=0;
    u64 base=0;
    bool stack_base=false;
    Mode control{};
    BlockBytes bytes{};
    void observe(int kind,u64 address,bool stack,Block data={}){
        if(++calls!=1 || expected!=kind || address!=base || stack!=stack_base)
            std::abort();
        const auto transfer=kind<2 ? BlockTransfer::kPlain :
                            kind==2 ? BlockTransfer::kStatus : BlockTransfer::kAccessData;
        auto c=control;
        BlockControls flags{c.traps(),c.bit(6),c.bit(7),c.bit(8),c.bit(9),c.bit(10),c.bit(11),c.bit(12)};
        if(auto trap=CheckBlockTransfer(transfer,c.access(),flags)) {
            if(!trap->target) throw 4;
            if(trap->syndrome!=(kind<2 ? 2u : unsigned(kind==3))) std::abort();
            throw int(*trap->target);
        }
        if(mode==1) throw 5;
        if(kind && mode!=2)
            bytes=EncodeBlock<big>(data,kind==3 ? std::optional{access_data} : std::nullopt);
    }
    Block load_atomic_block_ORDER(u64 b,bool s){
        observe(0,b,s);
        return DecodeBlock<big>(bytes);
    }
    void store_atomic_block_ORDER(u64 b,bool s,Block d){observe(1,b,s,d);}
    u64 store_atomic_block_status_ORDER(u64 b,bool s,Block d){
        observe(2,b,s,d); return mode==2 ? response : 0;
    }
    u64 store_atomic_block_accdata_ORDER(u64 b,bool s,Block d){
        observe(3,b,s,d); return mode==2 ? response : 0;
    }
};
"""


def reference(items, order):
    # Each fixture has 18 registers, SP, a simulated device response,
    # ACCDATA, padding and a 64-byte window. Translate the synthetic base
    # into this window before any overlapping register is overwritten.
    big = order=="be"
    layout = struct.Struct((">" if big else "<")+"21Q24x8Q")
    fixtures = bytearray()
    driver = [".text",".global _start","_start:","mov x23,sp","adr x19,fixtures"]
    for _,_,kind,first,base,result in items:
        responses = (0,0xfedcba9876543210) if kind in ("status","accdata") else (0,)
        for response in responses:
            regs = [128 if r==base else 0x1234567800000000+r for r in range(18)]
            fixtures.extend(layout.pack(*regs,64,response,0xa9b8c7d6,
                                        *(0xfedcba9876543210+i for i in range(8))))
            for r in range(0,18,2):
                driver.append(f"ldp x{r},x{r+1},[x19,#{8*r}]")
            driver.extend(["ldr x20,[x19,#144]","mov sp,x20",
                           "mov x20,sp" if base==31 else f"mov x20,x{base}",
                           f"add x21,x19,#{128 if base==31 else 64}","add x20,x21,x20",
                           "add x21,x19,#192","cmp x20,x21","b.ne failed"])
            if kind=="load":
                driver.extend(f"ldr x{first+i},[x20,#{8*i}]" for i in range(8))
            elif not response:
                for i in range(8):
                    source = f"x{first+i}"
                    if kind=="accdata" and i==0:
                        driver.extend(["ldr x21,[x19,#160]",f"mov x22,{source}","bfi x22,x21,#0,#32"])
                        source = "x22"
                    driver.append(f"str {source},[x20,#{8*i}]")
            if kind in ("status","accdata") and result!=31:
                driver.append(f"ldr x{result},[x19,#152]")
            driver.extend(["mov x20,sp","mov sp,x23","str x20,[x19,#144]"])
            for r in range(0,18,2):
                driver.append(f"stp x{r},x{r+1},[x19,#{8*r}]")
            driver.append(f"add x19,x19,#{layout.size}")
    (cli.root/"block_inputs.bin").write_bytes(fixtures)
    driver.extend(["adr x1,fixtures",f"mov x2,#{len(fixtures)}","mov x8,#64",
                   "1: mov x0,#1","svc #0","cmp x0,#0","b.le failed","add x1,x1,x0",
                   "subs x2,x2,x0","b.ne 1b","mov x0,#0","mov x8,#93","svc #0",
                   "failed: mov x0,#1","mov x8,#93","svc #0",".data",".balign 64",
                   'fixtures: .incbin "block_inputs.bin"'])
    cli.assemble("block_reference","\n".join(driver)+"\n",big=big)
    cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static",
             "block_reference.o","-o","block_reference")
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    raw = subprocess.check_output([emulator,"-cpu","cortex-a53","block_reference"],cwd=cli.root)
    assert len(raw)==len(fixtures)
    # Host registers are native integers. Block bytes retain target byte order.
    return [struct.pack("=19Q",*layout.unpack_from(raw,i)[:19])+raw[i+192:i+256]
            for i in range(0,len(raw),layout.size)]


def run_host(compiler, order, items, rows, directory):
    fields = " ".join(f"u64 x{i}=origin+{i};" for i in range(18))
    code = HOST.replace("REGISTERS",fields).replace("_ORDER","_"+order).replace("BIG",str(int(order=="be")))
    for row in rows:
        code += (cli.root/directory/row["source"]).read_text()+"\n"
    code += "int main(){read_routes();\n"
    registers = ",".join(f"s.x{i}" for i in range(18))
    for row,(_,_,kind,first,base,result) in zip(rows,items):
        request = ("load","store","status","accdata").index(kind)
        # Pack register words in increasing address order independently of
        # the runtime. Snapshot aliases before any load or status writeback.
        fmt = ("<" if order=="le" else ">")+"8Q"
        original = struct.pack(fmt, *(0xfedcba9876543210+i for i in range(8)))
        words = [128 if i==base else 0x1234567800000000+i for i in range(first,first+8)]
        if kind=="accdata":
            words[0] = (words[0] & 0xffffffff00000000) | 0xa9b8c7d6
        stored = struct.pack(fmt, *words)
        code += f"""
    for(unsigned n=0;n<states+{3 if request>=2 else 2};++n){{
        RegisterState s;
        s.expected={request};
        s.stack_base={int(base==31)};
        s.control.index=n<states ? n : 3; // EL3 for the original callback checks
        s.mode=n<states ? 0 : int(n-states);
        s.base={64 if base==31 else 128};
        s.{"sp" if base==31 else "x"+str(base)}=s.base;
        const u64 before[]{{{registers}}};
        const unsigned route=routes[{int(request==3)}][s.control.index];
        const int fault=s.mode==1 ? 5 : int(route);
        s.bytes={{{",".join(map(str,original))}}};
        const BlockBytes stored{{{",".join(map(str,stored))}}};
        const auto wanted_bytes=s.expected && !fault && s.mode!=2 ? stored : s.bytes;
        try {{ {row['id']}(s); if(fault) std::abort(); }}
        catch(int code) {{ if(!fault || code!=fault) std::abort(); }}
        if(s.calls!=1 || s.sp!=64 || s.bytes!=wanted_bytes) std::abort();
        const u64 regs[]{{{registers}}};
        for(int i=0;i<18;++i){{
            u64 wanted=before[i];
            if(!fault && s.expected==0 && i>={first} && i<{first+8})
                wanted=response+i-{first};
            if(!fault && s.expected>=2 && i=={result})
                wanted=s.mode==2 ? response : 0;
            if(regs[i]!=wanted) std::abort();
        }}
        if(n>=states && !fault) {{
            if(std::fwrite(regs,8,18,stdout)!=18 || std::fwrite(&s.sp,8,1,stdout)!=1 ||
               std::fwrite(s.bytes.data(),1,64,stdout)!=64) std::abort();
        }}
    }}
"""
    (cli.root/"block.cc").write_text(code+"}\n")
    actual = controls.run(compiler, "block", controls.block_route)
    expected = reference(items,order)
    size = 19*8+64
    assert len(actual)==len(expected)*size
    for index,record in enumerate(expected):
        assert actual[index*size:(index+1)*size]==record, (order,index)


def proof_cases():
    # Test both incremental jump discovery and the sealed-call SSA path.
    unproven = "unproven_register_target"
    preserved = "preserved_register_modified"
    tests = []
    for transfer in ("br","blr"):
        for word in (0xf83fd120,0xf827b120,0xf827a120):
            tests.append((f"adr x7,1f\n.inst {word:#x}\n{transfer} x7\n1: ret",unproven))
    tests += [("adr x7,1f\n.inst 0xf83f9120\nbr x7\n1: ret",None),
              (".inst 0xf83fd02c\nret","platform_register_modified"),
              (".inst 0xf833b020\nret",preserved)]
    # X27 is the eighth register. Only an unconditional save preserves it.
    for word,reason in ((0xf83f93f4,None),(0xf821b3f4,preserved),(0xf821a3f4,preserved)):
        tests.append((f"sub sp,sp,#64\n.inst {word:#x}\nmov x27,x0\n"
                      ".inst 0xf83fd3f4\nadd sp,sp,#64\nret",reason))
    cli.assemble("proof64","".join(cli.function(f"proof{i}",body)
                                   for i,(body,_) in enumerate(tests)))
    rows = cli.export("proof64.o","proof64",3,profile="arm64+ls64-accdata")
    assert len(rows)==len(tests)
    for i,(row,(_,reason)) in enumerate(zip(rows,tests)):
        assert row["symbol"]==f"proof{i}" and row.get("refused")==reason, row
        assert ("source" in row)==(reason is None)


def block_capabilities(items, names, order):
    # Probe the linked words, never the scalar reference sequence. The base
    # may overlap a transfer or status register and must be valid on entry.
    bases = sorted({base for _,_,_,_,base,_ in items} - {31})
    assert not set(bases).intersection((9,10))
    setup = ["sub x20,sp,#128", "and x20,x20,#-64", "mov sp,x20",
             *(f"stp xzr,xzr,[sp,#{offset}]" for offset in range(0,64,16)),
             *(f"mov x{base},sp" for base in bases)]
    leaves = {name:(item[0],None) for name,item in zip(names,items,strict=True)}
    big = order=="be"
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"
    return cli.transfer_capabilities("block",big,leaves,emulator,setup=setup)


def verify(compiler):
    items = list(cases())
    cli.check_assembler(items,"armv8.7-a+ls64")
    proof_cases()
    names = [f"block{i}" for i in range(len(items))]
    (cli.root/"block.S").write_text("".join(cli.function(name,f".inst {word:#x}\nret")
                                             for name,(word,*_) in zip(names,items)))
    for order in ("le","be"):
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if order=="be" else "-mlittle-endian",
                 "-c","block.S","-o","block.o")
        directory = "block-"+order
        off = cli.export("block.o",directory+"-off",3)
        base = cli.export("block.o",directory+"-base",3,profile="arm64+ls64")
        status = cli.export("block.o",directory+"-status",3,profile="arm64+ls64-v")
        rows = cli.export("block.o",directory,profile="arm64+ls64-accdata")
        for result in (off,base,status,rows):
            assert [r["symbol"] for r in result]==names
        probes = []
        for i,(word,_,kind,*_) in enumerate(items):
            gate = "requires_ls64"+{"status":"_v","accdata":"_accdata"}.get(kind,"")
            response = kind in ("status","accdata")
            assert off[i].get("refused")==gate
            assert base[i].get("refused")==(gate if response else None)
            assert status[i].get("refused")==(gate if kind=="accdata" else None)
            probes.append(dict(word=word, probe=names[i], executions=3 if response else 2,
                               byte_order=order, oracle="callback", disabled=gate))
        versions = block_capabilities(items,names,order)
        run_host(compiler,order,items,rows,directory)
        cli.record_differential("block.o", rows, off, controls.STATES,
                                oracle="integer_model", evidence_name="block_controls")
        if os.environ.get("ABCD_ARM64_EVIDENCE"):
            cli.write_evidence("block.o",order,probes)
            cli.write_evidence("block_sequence",order,[
                dict(p,oracle="qemu_sequence",executions=p["executions"]-1,
                     native_available=versions[p["word"]] is not None,
                     observed=["x0-x17","sp","memory64"]) for p in probes])

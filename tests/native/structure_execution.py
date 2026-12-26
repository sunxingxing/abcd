# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Cross-check vector register lists, memory bytes and base writeback."""
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile

import elf_cli as cli


def transfers():
    for count in range(1,5):
        def registers(shape):
            return "{" + ",".join(f"v{(31+i)%32}.{shape}" for i in range(count)) + "}"

        for unit, letter in ((1,"b"), (2,"h"), (4,"s"), (8,"d")):
            for operation in ("ld","st"):
                for lane in (0, 16//unit-1):
                    yield f"{operation}{count} {registers(letter)}[{lane}],[x3]", count*unit, unit
                for width in (8,16):
                    group = registers(str(width//unit)+letter)
                    yield f"{operation}1 {group},[x3]", count*width, unit
                    if count > 1 and unit < width:
                        yield f"{operation}{count} {group},[x3]", count*width, unit
                    if operation=="ld":
                        yield f"ld{count}r {group},[x3]", count*unit, unit


def register_moves():
    for width in (8,16):
        for count in range(1,5):
            table = ",".join(f"v{(31+i)%32}.16b" for i in range(count))
            for opcode in ("tbl", "tbx"):
                for index in (0,2):
                    yield f"{opcode} v0.{width}b,{{{table}}},v{index}.{width}b"
    for lane,letter in enumerate("bhsd"):
        lanes = 16 >> lane
        reg = "x0" if letter == "d" else "w0"
        for count in (lanes//2, lanes):
            if count > 1:
                yield f"dup v31.{count}{letter},{reg}"
        for index in range(lanes):
            yield f"ins v0.{letter}[{index}],{reg}"
            yield f"umov {reg},v31.{letter}[{index}]"
            if letter in "bhs":
                yield f"smov x0,v31.{letter}[{index}]"
            if letter in "bh":
                yield f"smov w0,v31.{letter}[{index}]"
    for letter in "sd":
        yield f"fmov {letter}0,{letter}31"
        yield f"fmov {letter}0,#-0.125"
    for reg,source in (("w0","s31"),("x0","d31"),("x0","v31.d[1]")):
        yield f"fmov {reg},{source}"
        yield f"fmov {source},{reg}"


def compare(big):
    def assemble(name, source):
        (cli.root/(name+".S")).write_text(source,encoding="ascii")
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if big else "-mlittle-endian",
                 "-march=armv8.2-a+fp16","-c",name+".S","-o",name+".o")
    structures = [(instruction+suffix, size // unit, unit)
                  for instruction, size, unit in transfers()
                  for suffix in ("",f",#{size}",",x4")]
    forms = [instruction for instruction, _, _ in structures]
    structure_count = len(forms)
    # Use independent assembler operands for the reference footprints.
    # Keep initialization outside each probe so that only the transfer
    # and standard return contribute instruction bytes to its symbol.
    shapes = [(count, unit, 64) for _,count,unit in structures]

    def transfer(text, width, offset, count=1):
        forms.append(text)
        shapes.append((count, width, 64+offset))

    for shift,reg in enumerate("bhsdq"):
        width = 1 << shift
        for prefix in ("ld","st"):
            for address,offset in (("[x3]",0), ("[x3,#48]",48), ("[x3,#16]!",16),
                                   ("[x3],#16",0), ("[x3,x4]",23), ("[x3,w4,sxtw]",23)):
                transfer(f"{prefix}r {reg}31,{address}", width, offset)
            transfer(f"{prefix}ur {reg}1,[x3,#3]", width, 3)
            for mode in ("x5,lsl", "x5,sxtx", "w5,uxtw", "w5,sxtw"):
                transfer(f"{prefix}r {reg}1,[x3,{mode} #{shift}]", width, 2*width)
            if width >= 4:
                for address,offset in (("[x3,#32]",32),("[x3,#16]!",16),("[x3],#32",0)):
                    transfer(f"{prefix}p {reg}0,{reg}2,{address}", width, offset, 2)
    moves = len(forms)
    forms.extend(register_moves())
    half = len(forms)
    forms.extend(["fmov h0,h31", "fmov h0,#31.0", "fmov w0,h31", "fmov x0,h31",
                  "fmov h31,w0", "fmov h31,x0"])
    non_temporal_start=len(forms)
    shapes.extend([(0,0,0)]*(non_temporal_start-moves))
    for reg,width in (("s",4), ("d",8), ("q",16)):
        for prefix in ("ld","st"):
            transfer(f"{prefix}np {reg}0,{reg}2,[x3]", width, 0, 2)
    literal = len(forms)
    pool = "1: .byte " + ",".join(map(str,range(16))) + "\n"
    # Every literal is eight bytes past its load. Only the first pool
    # belongs to a function. Remaining pools follow the return.
    forms.append("ldr q0,1f\nb 2f\n"+pool+"2: nop")
    forms.extend(f"ldr {reg}0,1f" for reg in "qsd")
    shapes.extend((1,width,16) for width in (16,16,4,8))
    # Keep existing symbol ordinals. A preceding pool tests signed PC offsets.
    backward = len(forms)
    forms.extend(f"ldr {reg}0,1b" for reg in "qsd")
    shapes.extend((1,width,16) for width in (16,4,8))
    # Center the base in the same 64-byte window. The high half of X4
    # must be ignored by SXTW, while the full value of X5 is negative.
    negative = len(forms)
    for shift,reg in enumerate("bhsdq"):
        width = 1 << shift
        for prefix in ("ld","st"):
            transfer(f"{prefix}ur {reg}1,[x3,#-23]",width,9)
            for address,offset in (("[x3,#-16]!",16),("[x3],#-16",32),
                                   (f"[x3,w4,sxtw #{shift}]",32-width),
                                   (f"[x3,x5,sxtx #{shift}]",32-width)):
                transfer(f"{prefix}r {reg}1,{address}",width,offset)
            if width>=4:
                for address,offset in (("[x3,#-32]",0),("[x3,#-32]!",0),("[x3],#-32",32)):
                    transfer(f"{prefix}p {reg}0,{reg}2,{address}",width,offset,2)
                transfer(f"{prefix}np {reg}0,{reg}2,[x3,#-32]",width,0,2)
    assert len(shapes)==len(forms)
    assemble("structures", "".join((pool if backward <= i < negative else "")
                                   + cli.function(f"transfer{i}", body+"\nret")
                                   + (pool if literal < i < backward else "")
                                   for i,body in enumerate(forms)))
    baseline = cli.export("structures.o","baseline",3)
    assert len(baseline)==len(forms)
    for i,row in enumerate(baseline):
        reason = "requires_fp16" if half <= i < non_temporal_start else None
        assert row.get("refused")==reason, (forms[i], row)
    rows = cli.export("structures.o","out",profile="arm64+fp16")
    assert [r["symbol"] for r in rows] == [f"transfer{i}" for i in range(len(forms))]
    source = (cli.root/"out"/rows[literal]["source"]).read_text()
    assert "goto " not in source and "block_" not in source
    for row in rows[non_temporal_start:literal]:
        text=(cli.root/"out"/row["source"]).read_text()
        assert "_pair_non_temporal_"+("be" if big else "le") in text
    rng = random.Random(0x57a64)
    # V2 exercises every table boundary and out-of-range preservation.
    indices = bytes((0,15,16,31,32,47,48,63,64,127,128,255,1,17,33,49))
    data = rng.randbytes(128)
    data = data[:48] + (indices[::-1] if big else indices) + data[64:]
    (cli.root/"inputs").write_bytes(data)
    guest = [".text", ".global _start", "_start:", "adr x20,results", "adr x21,inputs"]
    for i in range(len(forms)):
        guest.extend(["ldp q31,q0,[x21]", "ldp q1,q2,[x21,#32]",
                      "ldp q3,q4,[x21,#64]", "ldp q5,q6,[x21,#96]",
                      "add x3,x20,#64", "stp q3,q4,[x3]", "stp q5,q6,[x3,#32]"])
        if i >= negative:
            guest.extend(["add x3,x3,#32","ldr x4,=0x12345678ffffffff","mov x5,#-1"])
        else:
            guest.extend(["mov x4,#23","mov x5,#2"])
        guest.extend(["ldr x0,=0xabcd1234cafe8123", f"bl transfer{i}", "stp q31,q0,[x20]", "stp q1,q2,[x20,#32]",
                      "sub x3,x3,x20", "stp x3,x0,[x20,#128]", "add x20,x20,#144"])
    size = len(forms)*144
    guest.extend(["mov x0,#1", "adr x1,results", f"ldr x2,={size}", "mov x8,#64",
                  "svc #0", "mov x0,#0", "mov x8,#93", "svc #0", ".ltorg", ".balign 16",
                  "inputs:", '.incbin "inputs"', ".bss", ".balign 16", "results:", f".skip {size}"])
    assemble("guest","\n".join(guest)+"\n")
    cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-o","app","guest.o","structures.o")
    expected = subprocess.check_output([emulator,"-cpu","max","app"],cwd=cli.root)
    if big:
        # Q-register snapshots, X3 and X0 are serialized by STP in guest
        # byte order. Leave the actual structure bytes untouched.
        def reverse_words(chunk):
            return b"".join(chunk[i:i+16][::-1] for i in range(0,64,16))
        data=reverse_words(data[:64])+data[64:]
        expected=b"".join(reverse_words(expected[i:i+64])+expected[i+64:i+128]
                          +expected[i+128:i+136][::-1]+expected[i+136:i+144][::-1]
                          for i in range(0,size,144))
    cpp = Path(__file__).with_name("memory_state.inc").read_text()
    cpp += '\n#include "abcd/native/vector.h"\n'
    cpp += "\n".join((cli.root/"out"/row["source"]).read_text() for row in rows)
    cpp += "\nvoid (*run[])(RegisterState&)={" + ",".join(r["id"] for r in rows) + "};\n"
    # The reference comes from the assembler forms, independently of the
    # decoder and the common IR sequence. Check every possible cutoff.
    cpp += "struct Shape { unsigned count, bytes, start; }; constexpr Shape shapes[] = {"
    cpp += ",".join(f"{{{count},{unit},{start}}}" for count,unit,start in shapes)+"};\n"
    cpp += f"constexpr unsigned literal_case={literal}, backward={backward}, negative={negative};\n"
    cpp += """
int main() {
  RegisterState initial;
  initial.x3=64;
  initial.x4=23;
  initial.x5=2;
  for (auto i : {31,0,1,2})
    if (std::fread(initial.vectors[i].data(),8,2,stdin)!=2) return 1;
  if (std::fread(initial.memory.data()+64,1,64,stdin)!=64) return 2;
  static_assert(std::size(shapes)==std::size(run));
  for(unsigned i=0; i<std::size(run); ++i) {
    if(i==literal_case){
      initial.literal=16;
      for(unsigned j=0;j<16;++j) initial.memory[16+j]=j;
    }
    if(i==backward) initial.literal_pc=32;
    if(i==negative){
      initial.literal=~0ull;
      initial.x3=96;
      initial.x4=0x12345678ffffffffull;
      initial.x5=~0ull;
    }
    auto final=initial;
    run[i](final);
    for (auto reg : {31,0,1,2}) std::fwrite(final.vectors[reg].data(),8,2,stdout);
    std::fwrite(final.memory.data()+64,1,64,stdout);
    u64 base[]{final.x3,final.x0};
    std::fwrite(base,8,2,stdout);
    if(final.accesses!=shapes[i].count) return 3;
    for(unsigned ordinal=0; ordinal<shapes[i].count; ++ordinal) {
      auto s=initial;
      s.fault=ordinal;
      try {run[i](s); return 4;}
      catch(int) {
        if(s.x3!=initial.x3 || s.vectors!=initial.vectors || s.accesses!=ordinal+1) return 5;
        for(unsigned j=0; j<s.memory.size(); ++j) {
          const auto start=shapes[i].start;
          const bool completed=j>=start && j<start+ordinal*shapes[i].bytes;
          if(s.memory[j]!=(completed ? final.memory[j] : initial.memory[j])) return 6;
        }
      }
    }
  }
}
"""
    (cli.root/"host.cc").write_text(cpp)
    cli.call("ccache",sys.argv[2],"-std=c++20","-O2","-I",str(Path(__file__).resolve().parents[2]/"include"),
             "-c","host.cc","-o","host.o")
    cli.call(sys.argv[2],"host.o","-o","host")
    actual=subprocess.check_output([cli.root/"host"],input=data,cwd=cli.root)
    print("Injected structure faults:", sum(count for count,_,_ in shapes), "big" if big else "little")
    assert len(expected)==len(actual)==size
    if actual!=expected:
        pos=next(i for i in range(size) if expected[i]!=actual[i])
        raise AssertionError((forms[pos//144],pos%144,expected[pos],actual[pos]))
    low = 8 if big else 0
    def restore(offset):
        return f"str q8,[sp,#-16]!\nfmov d8,x0\nldr d8,[sp,#{offset}]\nadd sp,sp,#16"
    cases = {
        # RET bytes in a data interval must never be accepted as executable.
        "entry_data": (".byte 192,3,95,214", "mixed_mapping"),
        "fall_into_data": ("nop\n.byte 192,3,95,214", "control_enters_data"),
        "branch_data": ("b 1f\n1: .byte 192,3,95,214", "control_enters_data"),
        "conditional_data": ("cbz x0,1f\nret\n1: .byte 192,3,95,214", "control_enters_data"),
        "register_data": ("adr x5,1f\nbr x5\n1: .byte 192,3,95,214", "control_enters_data"),
        "register_skip": ("adr x5,2f\nbr x5\n"+pool+"2: nop", None),
        "two_pools": ("b 2f\n"+pool+"2: b 3f\n"+pool+"3: nop", None),
        "second_pool": ("b 2f\n"+pool+"2: b 1f\n"+pool+"nop", "control_enters_data"),
        "quad_low": (restore(low),None),
        "quad_wrong": (restore(8-low),"unrestored_register"),
        "quad_pair": ("stp q8,q9,[sp,#-32]!\nfmov d8,x0\nfmov d9,x1\nldp q8,q9,[sp],#32",None),
        "quad_index": ("sub sp,sp,#32\nmov x4,#1\nstr q8,[sp,x4,lsl #4]\nfmov d8,x0\n"
                       "ldr q8,[sp,#16]\nadd sp,sp,#32",None),
        "quad_clobber": ("str q8,[sp,#-16]!\nstr d0,[sp,#"+str(low)+"]\nfmov d8,x0\n"
                          "ldr q8,[sp],#16","preserved_register_modified"),
        "quad_high_write": ("str q8,[sp,#-16]!\nstr d0,[sp,#"+str(8-low)+"]\nfmov d8,x0\n"
                            "ldr q8,[sp],#16",None),
        "dirty_wrap": ("ld4 {v6.8h-v9.8h},[x3]", "preserved_register_modified"),
        "overwritten": ("sub sp,sp,#32\nstr d8,[sp,#24]\nst1 {v0.2d,v1.2d},[sp]\n"
                        "fmov d8,x0\nldr d8,[sp,#24]\nadd sp,sp,#32","preserved_register_modified"),
        "saved_interleaved": ("sub sp,sp,#32\nst2 {v8.2d,v9.2d},[sp]\nld2 {v8.4s,v9.4s},[x3]\n"
                              "ld2 {v8.2d,v9.2d},[sp],#32",None),
        "dirty_second": ("ld2 {v7.4s,v8.4s},[x3]","preserved_register_modified"),
        "high_only": ("ld2 {v7.d,v8.d}[1],[x3]",None),
        "saved": ("sub sp,sp,#32\nst1 {v8.2d,v9.2d},[sp]\nld2 {v8.4s,v9.4s},[x3]\n"
                  "ld1 {v8.2d,v9.2d},[sp],#32",None),
        "stack_index": ("sub sp,sp,#16\nmov x4,#16\nld1 {v0.16b},[sp],x4",None),
        "unknown_index": ("ld1 {v0.16b},[sp],x4","unproven_stack_index"),
        "reserved": (".inst 0x0c408c60","unknown_encoding"),
    }
    # Check the ABI decision on actual assembled paths. The low D8
    # doubleword and a sequence of narrow lanes agree only in little endian.
    for shape in ("8b", "4h", "2s", "16b", "8h", "4s"):
        store = f"st1 {{v8.{shape}}},[sp]"
        load = f"ld1 {{v8.{shape}}},[sp]"
        cases["save_" + shape] = (
            f"sub sp,sp,#16\n{store}\nfmov d8,x0\nldr d8,[sp]\nadd sp,sp,#16",
            "preserved_register_modified" if big else None)
        cases["restore_" + shape] = (
            f"stp d8,d9,[sp,#-16]!\nfmov d8,x0\n{load}\nadd sp,sp,#16",
            "unrestored_register" if big else None)
    source="".join(cli.function(name,body+"\nret") for name,(body,_) in cases.items())
    # No subsequent code marker. Clip the final data run to the symbol.
    cases["trailing_pool"]=("ldr q0,1f\nret\n"+pool,None)
    assemble("bounds",source+cli.function("trailing_pool",cases["trailing_pool"][0])+pool)
    cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static",
             "-e","register_skip","-o","linked","bounds.o")
    bad_offsets = {"fall_into_data":4, "branch_data":4, "conditional_data":8,
                   "register_data":8, "second_pool":24}
    for path,output in (("bounds.o","proof"), ("linked","proof-linked")):
        bounds=cli.export(path,output,3)
        assert len(bounds)==len(cases) and {row["symbol"] for row in bounds}==set(cases)
        for row in bounds:
            name=row["symbol"]
            assert row.get("refused")==cases[name][1],row
            if name in bad_offsets:
                assert row["byte_offset"]==bad_offsets[name],row
    version = cli.call(emulator,"--version").splitlines()[0]
    cli.record_differential("structures.o", rows, baseline, 1,
                            runtime=(version,{"max":len(rows)},dict(
                                observed=["v31","v0","v1","v2","memory64","x3_offset","x0"])))
    print("Structure differential:",emulator,structure_count,"structures,",len(forms)-structure_count,"register transfer functions,",len(cases),"ABI and encoding cases")


if __name__=="__main__":
    cli.cli=Path(sys.argv[1]).resolve()
    big="--big" in sys.argv[3:]
    emulator="qemu-aarch64_be" if big else "qemu-aarch64"
    for tool in ("ccache","aarch64-linux-gnu-gcc","aarch64-linux-gnu-ld",emulator):
        if not shutil.which(tool):
            print("missing",tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as work:
        cli.root=Path(work)
        compare(big)

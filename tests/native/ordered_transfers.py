# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent single-thread register and byte model for ordered transfers."""
import random
import struct
import subprocess

import elf_cli as cli


def samples(cases, order):
    # Read the instruction, not the callback plan or its expected displacement.
    # The generator selects X3 or SP, and uses only X0/X1, XZR and V0.
    endian = "little" if order == "le" else "big"
    rng = random.Random(0x3108)
    data = bytearray()
    for word, *_ in cases:
        assert (word >> 5) & 31 in (3, 31)
        load = bool(word & (1 << 22))
        family = (word >> 24) & 0x3f
        vector = family == 0x1d
        lane = family == 0x0d
        pair = not (vector or lane or word & (1 << 23))
        size = 8 if word >> 30 == 3 else 4
        delta = offset = 0
        if vector:
            size = 16 if word & (1 << 23) else 1 << (word >> 30)
            immediate = (word >> 12) & 511
            offset = immediate - 512 if immediate >= 256 else immediate
        elif lane:
            size = 8
        elif not pair or not (word & (1 << 12)):
            delta = size * (2 if pair else 1) * (1 if load else -1)
            offset = min(0, delta)

        for i in range(16):
            regs = [rng.getrandbits(64) for _ in range(4)] + [64]
            memory = bytearray(rng.randbytes(128))
            if i < 2:
                memory[:] = bytes([i * 255])*128
            data += struct.pack("=5Q", *regs) + memory
            for half in range(2 if pair else 1):
                pos = regs[4] + offset + size * half
                part = slice(pos, pos + size)
                if vector or lane:
                    index = 2 + (word >> 30 if lane else 0)
                    value = regs[index] if lane else regs[2] + (regs[3] << 64)
                else:
                    index = word >> (16 * half) & 31
                    assert index in (half, 31)
                    value = 0 if index == 31 else regs[index]
                if not load:
                    memory[part] = (value % (1 << (8*size))).to_bytes(size, endian)
                elif index != 31:
                    value = int.from_bytes(memory[part], endian)
                    regs[index] = value & (2**64 - 1)
                    if vector:
                        regs[3] = value >> 64
            regs[4] += delta
            data += struct.pack("=5Q", *regs) + memory
    return data


def ordinary_transfer(word, load, width, kind, offset, delta):
    # Use the independent fixture description, not the decoder's fields or
    # the model's displacement calculation. Only the data registers vary.
    base = "sp" if (word >> 5) & 31 == 31 else "x3"
    op = "ld" if load else "st"
    def reg(number):
        return ("x" if width==8 else "w")+("zr" if number==31 else str(number))
    if kind=="lane":
        return f"{op}1 {{v0.d}}[{word >> 30}],[{base}]"
    if kind=="vector":
        suffix = {1:"b",2:"h",4:"s",8:"d",16:"q"}[width]
        return f"{op}ur {suffix}0,[{base},#{offset}]"
    operands = reg(word & 31)
    if kind=="pair":
        operands += ","+reg((word >> 16) & 31)
    if delta>0:
        address = f"[{base}],#{delta}"
    else:
        address = f"[{base},#{offset}]" + ("!" if delta else "")
    return f"{op}{'p' if kind=='pair' else 'r'} {operands},{address}"


def compare_guest(feature, cases, order, data):
    # The input and expected host records contain five native u64s and 128
    # raw bytes. Pad the guest header so SP and the window remain aligned.
    big = order=="be"
    layout = struct.Struct((">" if big else "<")+"5Q8x128s")
    fixtures = bytearray()
    expected = bytearray()
    for before,after in struct.iter_unpack("=168s168s",data):
        for target,record in ((fixtures,before),(expected,after)):
            target.extend(layout.pack(*struct.unpack("=5Q128s",record)))
    assert len(fixtures)==len(cases)*16*layout.size
    (cli.root/"ordered_inputs.bin").write_bytes(fixtures)
    driver = [".text", ".global _start", "_start:", "mov x20,sp", "adr x19,fixtures"]
    leaves = []
    for i,case in enumerate(cases):
        leaves.append(cli.function(f"ordered{i}",ordinary_transfer(*case)+"\nret"))
        stack = (case[0] >> 5) & 31 == 31
        base = "sp" if stack else "x3"
        driver.extend(["mov x21,#16","1: ldp x0,x1,[x19]", "ldp x4,x5,[x19,#16]",
                       "fmov d0,x4","mov v0.d[1],x5","add x22,x19,#48",
                       "ldr x3,[x19,#32]","add x3,x22,x3","mov sp,x3",
                       f"bl ordered{i}",f"mov x6,{base}","mov sp,x20","sub x6,x6,x22",
                       "stp x0,x1,[x19]","fmov x4,d0","mov x5,v0.d[1]",
                       "stp x4,x5,[x19,#16]","str x6,[x19,#32]",
                       f"add x19,x19,#{layout.size}","subs x21,x21,#1","b.ne 1b"])
    driver.extend(["adr x1,fixtures",f"ldr x2,={len(fixtures)}","mov x8,#64","1: mov x0,#1",
                   "svc #0","cmp x0,#0","b.le 2f","add x1,x1,x0","subs x2,x2,x0","b.ne 1b",
                   "mov x0,#0","2: mov x8,#93","svc #0",".ltorg",".data",".balign 16",
                   'fixtures: .incbin "ordered_inputs.bin"'])
    cli.assemble("ordered_driver","\n".join(driver)+"\n",big=big)
    cli.assemble("ordered_reference","".join(leaves),big=big)
    emulator = "qemu-aarch64_be" if big else "qemu-aarch64"

    def compare(obj,cpu):
        cli.call("aarch64-linux-gnu-ld","-EB" if big else "-EL","-static","-o","ordered_guest",
                 "ordered_driver.o",obj)
        result = subprocess.check_output([emulator,"-cpu",cpu,"ordered_guest"],cwd=cli.root)
        assert len(result)==len(expected)
        for pos in range(0,len(result),layout.size):
            sample = pos//layout.size
            assert result[pos:pos+layout.size]==expected[pos:pos+layout.size], (
                feature,order,obj,cases[sample//16],sample%16)

    compare("ordered_reference.o","cortex-a53")
    # The first fixture stores through X3. Leave aligned space on either side.
    probe = f"sub sp,sp,#128\nadd x3,sp,#64\n.inst {cases[0][0]:#x}\nmov x0,#0\nmov x8,#93\nsvc #0"
    if not cli.supports_instruction(feature,big,probe,8):
        return None
    compare(feature+".o","max")
    return cli.call(emulator,"--version").splitlines()[0]


CHECK = r"""
void compare_data(void (*run)(RegisterState&), bool stack) {
    for (unsigned i=0;i<16;++i) {
        RegisterState state;
        auto read=[stack](RegisterState& s) {
            u64 words[5];
            if(std::fread(words,8,5,stdin)!=5 ||
               std::fread(s.memory.data(),1,s.memory.size(),stdin)!=s.memory.size()) std::abort();
            s.x0=words[0]; s.x1=words[1]; s.vectors[0]={words[2],words[3]}; (stack ? s.sp : s.x3)=words[4];
        };
        read(state);
        RegisterState expected;
        read(expected);
        run(state);
        if(state.accesses!=1 || state.last_stack!=stack || state.sp!=expected.sp ||
           state.last_tag_check!=(!stack || expected.sp!=64) || state.x0!=expected.x0 ||
           state.x1!=expected.x1 || state.x3!=expected.x3 ||
           state.vectors!=expected.vectors || state.memory!=expected.memory) std::abort();
    }
}
"""


FRAME = r"""
void check_frame(void (*run)(RegisterState&), bool big) {
    RegisterState before;
    auto stored=before.memory;
    for(unsigned i=0;i<8;++i) {
        const unsigned offset=big ? 7-i : i;
        stored[112+offset]=before.x0>>(8*i);
        stored[120+offset]=before.x1>>(8*i);
    }
    for(int fault : {-1,0,1}) {
        auto s=before;
        s.fault=fault;
        try {
            run(s);
            if(fault>=0) std::abort();
        } catch(int) {
            if(fault<0 || s.accesses!=unsigned(fault+1)) std::abort();
        }
        if(!s.last_stack || !s.last_tag_check || s.accesses!=(fault==0 ? 1u : 2u) ||
           s.sp!=(fault==1 ? 112u : 128u) || s.memory!=(fault==0 ? before.memory : stored) ||
           s.x0!=(fault<0 ? before.x1 : before.x0) ||
           s.x1!=(fault<0 ? before.x0 : before.x1)) std::abort();
    }
}
"""

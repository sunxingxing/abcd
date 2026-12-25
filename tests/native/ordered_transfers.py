# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Independent single-thread register and byte model for ordered transfers."""
import random
import struct


def samples(cases, order):
    # Read the instruction, not the callback plan or its expected displacement.
    # The generator fixes the base to X3, and uses only X0/X1, XZR and V0.
    endian = "little" if order == "le" else "big"
    rng = random.Random(0x3108)
    data = bytearray()
    for word, *_ in cases:
        assert (word >> 5) & 31 == 3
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


CHECK = r"""
void compare_data(void (*run)(RegisterState&)) {
    for (unsigned i=0;i<16;++i) {
        RegisterState state;
        auto read=[](RegisterState& s) {
            u64 words[5];
            if(std::fread(words,8,5,stdin)!=5 ||
               std::fread(s.memory.data(),1,s.memory.size(),stdin)!=s.memory.size()) std::abort();
            s.x0=words[0]; s.x1=words[1]; s.vectors[0]={words[2],words[3]}; s.x3=words[4];
        };
        read(state);
        RegisterState expected;
        read(expected);
        run(state);
        if(state.accesses!=1 || !state.last_tag_check || state.x0!=expected.x0 ||
           state.x1!=expected.x1 || state.x3!=expected.x3 ||
           state.vectors!=expected.vectors || state.memory!=expected.memory) std::abort();
    }
}
"""

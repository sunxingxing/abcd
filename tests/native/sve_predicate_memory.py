# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check non-streaming predicate memory with real ELF and injected byte faults."""
import hashlib
import os
from pathlib import Path
import signal
import struct
import subprocess
import sys
from typing import NamedTuple

import elf_cli as cli
from sve_length import ARCH, LENGTHS, PROFILE
from sve_predicate import CPU_LENGTHS
from sve_predicate_write_fixture import run_suite


WINDOW = 40
PAYLOAD = bytes((37*i+169) % 256 for i in range(WINDOW))
SOURCE = bytes((101*i+25) % 256 for i in range(WINDOW))


class Case(NamedTuple):
    name: str
    asm: str
    word: int
    store: bool
    rn: int
    pt: int
    imm: int


def fixtures():
    for opcode, mnemonic, store in ((0x85800000, 'ldr', False), (0xe5800000, 'str', True)):
        for rn in (0, 8, 17):
            for pt in range(16):
                offsets = range(-256,256) if rn == pt == 0 else (-256, -1, 0, 1, 255)
                for imm in offsets:
                    field = imm & 511
                    word = opcode | ((field >> 3) << 16) | ((field & 7) << 10) | (rn << 5) | pt
                    yield Case(f'{mnemonic}_{rn}_{pt}_{imm+256}', f'{mnemonic} p{pt},[x{rn},#{imm},mul vl]',
                               word, store, rn, pt, imm)


def proof_cases(big):
    code = (cli.function('sp_load', 'ldr p15,[sp]\nret')
            + cli.function('sp_store', 'str p0,[sp,#-1,mul vl]\nret')
            + cli.function('frame_alias', 'sub sp,sp,#16\nmov x8,sp\nldr p0,[x8]\nadd sp,sp,#16\nret')
            + cli.function('unproven_save', 'str x19,[sp,#-16]!\nmov x19,#1\nstr p0,[x0]\nldr x19,[sp],#16\nret')
            + cli.function('keeps_gpr', 'adr x8,1f\nldr p8,[x0]\nbr x8\n1: ret'))
    cli.assemble('proof_mem', code, ARCH, big=big)
    rows = cli.export('proof_mem.o', 'proof-'+('be' if big else 'le'), 3, profile=PROFILE)
    assert {row['symbol'] for row in rows if 'source' in row} == {'keeps_gpr'}, rows
    assert {r['symbol']: r['refused'] for r in rows if 'refused' in r} == {
        'sp_load': 'unproven_dynamic_stack_access', 'sp_store': 'unproven_dynamic_stack_access',
        'frame_alias': 'unproven_dynamic_stack_access', 'unproven_save': 'preserved_register_modified'}, rows


def host_program(rows, cases, directory):
    code = r'''
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/scalable_predicate_memory.h"
using abcd::arm64::ScalablePredicate;
using abcd::arm64::ScalablePredicateAddress;
enum class Fault { None, State, Address, Byte };
constexpr std::uint64_t origin = ~std::uint64_t{15};
constexpr unsigned window = 40;
constexpr unsigned max_predicate = abcd::arm64::kMaxScalablePredicateBytes;
struct RegisterState {
    std::uint64_t x0 = 1, x8 = 2, x17 = 3;
    const unsigned bits, pt;
    const int imm;
    const bool store;
    const std::int64_t delta;
    const std::uint64_t base;
    std::array<std::uint8_t, window> memory{};
    std::array<std::array<std::uint8_t, max_predicate>, 16> predicates{};
    Fault fault = Fault::None;
    unsigned stop = 0, queries = 0, begins = 0, steps = 0, preg_reads = 0, preg_writes = 0;
    RegisterState(unsigned bits, unsigned pt, unsigned rn, int imm, bool store)
        : bits(bits), pt(pt), imm(imm), store(store), delta(std::int64_t{imm}*(bits/64)),
          base(origin + (pt & 1) - delta) {
        if (rn == 0) x0 = base;
        else if (rn == 8) x8 = base;
        else if (rn == 17) x17 = base;
        else std::abort();
        for (unsigned i = 0; i < memory.size(); ++i)
            if (!store) memory[i] = static_cast<std::uint8_t>(37*i+169);
        for (auto& p : predicates) p.fill(0x96);
        for (unsigned i = 0; i < max_predicate; ++i) predicates[pt][i] = static_cast<std::uint8_t>(101*i+25);
    }
    unsigned sve_vector_bits() {
        if (++queries != 1 || begins || steps || preg_reads || preg_writes) std::abort();
        if (fault == Fault::State) throw 42;
        return bits;
    }
    std::uint64_t begin_sve_predicate_memory(ScalablePredicateAddress addr) {
        if (queries != 1 || begins++ || steps || preg_reads || preg_writes || addr.stack ||
            addr.store != store || addr.base != base || addr.byte_offset != delta ||
            !addr.TagChecked() || addr.BaseAligned() != !(pt & 1)) std::abort();
        if (fault == Fault::Address) throw 42;
        return addr.base + addr.byte_offset;
    }
    unsigned byte_index(std::uint64_t access, unsigned ordinal) {
        if (begins != 1 || ordinal != steps++ || ordinal >= bits/64 || preg_writes ||
            preg_reads != unsigned(store) || access != origin+(pt & 1)) std::abort();
        if (fault == Fault::Byte && ordinal == stop) throw 42;
        // Exercise modular address arithmetic even when the virtual end wraps.
        const auto addr = access + ordinal;
        return static_cast<unsigned>(addr - origin);
    }
    std::uint8_t load_sve_predicate_byte(std::uint64_t access, unsigned ordinal) {
        if (store) std::abort();
        return memory.at(byte_index(access, ordinal));
    }
    void store_sve_predicate_byte(std::uint64_t access, unsigned ordinal, std::uint8_t value) {
        if (!store) std::abort();
        memory.at(byte_index(access, ordinal)) = value;
    }
    std::span<const std::uint8_t> read_sve_predicate(unsigned reg, unsigned width) {
        if (!store || begins != 1 || steps || preg_reads++ || reg != pt || width != bits) std::abort();
        return {predicates[reg].data(), bits/64};
    }
    void write_sve_predicate(unsigned reg, const ScalablePredicate& value) {
        if (store || begins != 1 || steps != bits/64 || preg_writes++ || reg != pt ||
            value.Bytes().size() != bits/64) std::abort();
        const auto bytes = value.Bytes();
        std::copy(bytes.begin(), bytes.end(), predicates[reg].begin());
    }
};
'''
    code += '\n'.join((cli.root/directory/row['source']).read_text() for row in rows)
    code += '\nstruct Probe {void (*run)(RegisterState&); unsigned rn, pt; int imm; bool store;};\nconst Probe probes[] = {\n'
    code += ''.join(f'{{{row["id"]}, {c.rn}, {c.pt}, {c.imm}, {int(c.store)}}},\n'
                    for row, c in zip(rows, cases, strict=True))
    return code + r'''};
void check_fault(const Probe& p, unsigned bits, Fault kind, unsigned stop) {
    RegisterState state(bits,p.pt,p.rn,p.imm,p.store);
    const auto old = state;
    state.fault = kind;
    state.stop = stop;
    try { p.run(state); std::abort(); }
    catch (int error) {
        const auto expected_steps = kind == Fault::Byte ? stop+1 : 0;
        if (error != 42 || state.queries != 1 || state.begins != (kind != Fault::State) ||
            state.steps != expected_steps || state.preg_reads != (p.store && kind == Fault::Byte) ||
            state.preg_writes || state.predicates != old.predicates ||
            state.x0 != old.x0 || state.x8 != old.x8 || state.x17 != old.x17) std::abort();
        auto wanted = old.memory;
        if (p.store && kind == Fault::Byte)
            std::copy_n(old.predicates[p.pt].begin(), stop, wanted.begin()+(p.pt&1));
        if (state.memory != wanted) std::abort();
    }
}
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const unsigned bits = std::atoi(argv[1]);
    for (const auto& p : probes) {
        RegisterState state(bits,p.pt,p.rn,p.imm,p.store);
        const auto old = state;
        p.run(state);
        if (state.queries != 1 || state.begins != 1 || state.steps != bits/64 ||
            state.preg_reads != p.store || state.preg_writes == p.store ||
            state.x0 != old.x0 || state.x8 != old.x8 || state.x17 != old.x17) std::abort();
        auto wanted_memory = old.memory;
        auto wanted_regs = old.predicates;
        std::array<std::uint8_t, window> output{};
        if (p.store) {
            std::copy_n(old.predicates[p.pt].begin(), bits/64, wanted_memory.begin()+(p.pt&1));
            output = state.memory;
        } else {
            std::copy_n(old.memory.begin()+(p.pt&1), bits/64, wanted_regs[p.pt].begin());
            std::copy_n(state.predicates[p.pt].begin(), bits/64, output.begin());
        }
        if (state.memory != wanted_memory || state.predicates != wanted_regs ||
            std::fwrite(output.data(), output.size(), 1, stdout) != 1) std::abort();
        check_fault(p,bits,Fault::State,0);
        check_fault(p,bits,Fault::Address,0);
        for (unsigned stop = 0; stop < bits/64; ++stop) check_fault(p,bits,Fault::Byte,stop);
    }
}
'''


def guest_program(cases):
    code = ['.text', '.global _start', '_start:', 'adr x19,results', 'adr x20,payload',
            'adr x21,scratch', 'adr x23,source', 'rdvl x24,#1', 'str x24,[x19],#8', 'lsr x24,x24,#3']
    for c in cases:
        code.append(f'ldr p{c.pt},[x23]')
        if c.store:
            code.extend(('stp xzr,xzr,[x21]', 'stp xzr,xzr,[x21,#16]', 'str xzr,[x21,#32]',
                         f'add x25,x21,#{c.pt & 1}'))
        else:
            code.append(f'add x25,x20,#{c.pt & 1}')
        code.extend((f'mov x26,#{c.imm}', f'msub x{c.rn},x26,x24,x25', f'bl {c.name}'))
        if c.store:
            code.extend(('ldp x2,x3,[x21]', 'stp x2,x3,[x19]', 'ldp x2,x3,[x21,#16]',
                         'stp x2,x3,[x19,#16]', 'ldr x2,[x21,#32]', 'str x2,[x19,#32]'))
        else:
            code.append(f'str p{c.pt},[x19]')
        code.append(f'add x19,x19,#{WINDOW}')
    code.extend(('adr x1,results', 'sub x2,x19,x1', '1: mov x0,#1', 'mov x8,#64', 'svc #0',
                 'cmp x0,#0', 'b.le failed', 'add x1,x1,x0', 'subs x2,x2,x0', 'b.ne 1b',
                 'mov x0,#0', 'b exit', 'failed: mov x0,#1', 'exit: mov x8,#93', 'svc #0',
                 '.section .rodata', '.balign 8', 'payload:', '.byte '+','.join(map(str,PAYLOAD)),
                 'source:', '.byte '+','.join(map(str,SOURCE)), '.bss', '.balign 8',
                 f'scratch: .skip {WINDOW}', f'results: .skip {8 + WINDOW*len(cases)}'))
    return '\n'.join(code)+'\n'


def fault_page(big, emulator):
    # Only the first page is accessible. An independent sequence of STRB
    # must leave the writable prefix. Record, rather than infer, how much
    # the raw STR P implementation publishes before its page fault.
    import resource

    def no_core():
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))

    page, prefix = os.sysconf('SC_PAGESIZE'), 6
    path = cli.root/'guarded-bytes.bin'
    initial = bytes([0xa5])*(2*page)
    setup = f'''.text
.global _start
_start:
mov x0,#-100
adr x1,pathname
mov x2,#2
mov x3,#0
mov x8,#56
svc #0
tbnz x0,#63,failed
mov x4,x0
mov x0,#0
ldr x1,={2*page}
mov x2,#3
mov x3,#1
mov x5,#0
mov x8,#222
svc #0
tbnz x0,#63,failed
ldr x1,={page}
add x19,x0,x1
mov x0,x19
mov x2,#0
mov x8,#226
svc #0
cbnz x0,failed
sub x0,x19,#{prefix}
ptrue p0.b
'''
    end = 'failed:\nmov x0,#33\nmov x8,#93\nsvc #0\n.ltorg\npathname: .asciz "guarded-bytes.bin"\n'
    scalar = 'mov w27,#255\n' + 'strb w27,[x0],#1\n'*(prefix+1)
    counts = []
    for instruction, allowed in (('ldr p0,[x0]\n',(0,)), ('str p0,[x0]\n',range(prefix+1)), (scalar,(prefix,))):
        path.write_bytes(initial)
        cli.assemble('guarded_memory',setup+instruction+end,ARCH,big=big)
        cli.call('aarch64-linux-gnu-ld','-EB' if big else '-EL','-static','-o','guarded_guest','guarded_memory.o')
        result = subprocess.run([emulator,'-cpu','max,sve-default-vector-length=128','guarded_guest'],
                                cwd=cli.root,capture_output=True,preexec_fn=no_core)
        assert result.returncode == -signal.SIGSEGV, (instruction,result.returncode,result.stderr)
        actual = path.read_bytes()
        matched = [n for n in allowed if actual == initial[:page-prefix]+bytes([255])*n+initial[page-prefix+n:]]
        assert len(matched)==1, (instruction,actual[page-prefix:page+prefix].hex())
        counts.append(matched[0])
    print('be' if big else 'le', 'guard-page SIGSEGV; prefix bytes for LDR P, STR P, STRB:', counts)


def check(compiler, big):
    order = 'be' if big else 'le'
    cases = list(fixtures())
    cli.assemble('memory', ''.join(cli.function(c.name,c.asm+'\nret') for c in cases), ARCH, big=big)
    cli.call('aarch64-linux-gnu-objcopy', '-O', 'binary', '-j', '.text', 'memory.o', 'memory.bin')
    assert list(struct.iter_unpack('<II',(cli.root/'memory.bin').read_bytes())) == [(c.word,0xd65f03c0) for c in cases]
    disabled = cli.export('memory.o','off-'+order,3)
    assert [row['symbol'] for row in disabled] == [c.name for c in cases]
    unexpected = [row for row in disabled if row['refused'] != 'requires_sve']
    assert not unexpected, unexpected[:4]
    directory = 'on-'+order
    rows = cli.export('memory.o',directory,profile=PROFILE)
    assert [row['symbol'] for row in rows] == [c.name for c in cases]
    assert not any('scalar_projection' in row for row in rows)
    proof_cases(big)

    (cli.root/'host.cc').write_text(host_program(rows,cases,directory))
    include = Path(__file__).resolve().parents[2]/'include'
    cli.call('ccache',compiler,'-std=c++20','-I',include,'-c','host.cc','-o','host.o')
    cli.call(compiler,'host.o','-o','host')
    cli.assemble('driver',guest_program(cases),ARCH,big=big)
    cli.call('aarch64-linux-gnu-ld','-EB' if big else '-EL','-static','-o','guest','driver.o','memory.o')
    emulator = 'qemu-aarch64_be' if big else 'qemu-aarch64'
    hosts = {bits: subprocess.check_output(['./host',str(bits)],cwd=cli.root) for bits in LENGTHS}
    for model,lengths in CPU_LENGTHS.items():
        for bits in lengths:
            cpu = f'max,sve-default-vector-length={bits//8}' if model=='max' else model
            raw = subprocess.check_output([emulator,'-cpu',cpu,'guest'],cwd=cli.root)
            assert int.from_bytes(raw[:8],'big' if big else 'little')*8 == bits, (order,cpu)
            guest,host = raw[8:],hosts[bits]
            assert len(guest)==len(host)==WINDOW*len(cases)
            for i,c in enumerate(cases):
                start,end = i*WINDOW,(i+1)*WINDOW
                length,parity = bits//64,c.pt&1
                if c.store:
                    expected = bytes(parity)+SOURCE[:length]+bytes(WINDOW-parity-length)
                else:
                    expected = PAYLOAD[parity:parity+length]+bytes(WINDOW-length)
                actual,emitted = guest[start:end],host[start:end]
                assert actual==emitted==expected, (order,cpu,c,actual.hex(),emitted.hex(),expected.hex())
    fault_page(big,emulator)
    if 'ABCD_ARM64_EVIDENCE' in os.environ:
        version = cli.call(emulator,'--version').splitlines()[0]
        ids = {c.word:hashlib.sha256(c.asm.encode('ascii')+b'\nret\n'+PAYLOAD+SOURCE).hexdigest() for c in cases}
        cli.write_evidence('sve_predicate_memory',order,[dict(word=c.word,probe=f'{c.name}:{cpu}',case_id=ids[c.word],
            executions=len(lengths),byte_order=order,oracle='qemu',disabled='requires_sve',
            runtime=dict(environment='linux-user',version=version,cpus=[cpu],vector_bits=list(lengths)))
            for cpu,lengths in CPU_LENGTHS.items() for c in cases])
    print(order,len(cases),'predicate memory words per CPU/length in',CPU_LENGTHS)


if __name__=='__main__':
    run_suite(check,sys.argv[1],sys.argv[2])

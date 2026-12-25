# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Run original register operations and generated code in one guest key context."""
import arm64_guest

import elf_cli as cli


# The state adapter delegates primitives to Arm instructions with explicit
# register operands. In particular it does not know the original instruction's
# destination, aliasing, zero-modifier encoding or SP selection.
def register_state(fields):
    return r"""
using u64 = unsigned long long;
struct RegisterState {
""" + fields + r"""
#define TRANSFORM(name, mnemonic) \
    u64 name(u64 pointer, u64 modifier) { \
        asm volatile(mnemonic " %0,%1" : "+r"(pointer) : "r"(modifier)); \
        return pointer; \
    }
    TRANSFORM(sign_code_a,"pacia")
    TRANSFORM(sign_code_b,"pacib")
    TRANSFORM(sign_data_a,"pacda")
    TRANSFORM(sign_data_b,"pacdb")
    TRANSFORM(authenticate_code_a,"autia")
    TRANSFORM(authenticate_code_b,"autib")
    TRANSFORM(authenticate_data_a,"autda")
    TRANSFORM(authenticate_data_b,"autdb")
    u64 strip_code(u64 p) {
        asm volatile("xpaci %0" : "+r"(p));
        return p;
    }
    u64 strip_data(u64 p) {
        asm volatile("xpacd %0" : "+r"(p));
        return p;
    }
    u64 generic_code(u64 a, u64 b) {
        u64 result;
        asm volatile("pacga %0,%1,%2" : "=r"(result) : "r"(a),"r"(b));
        return result;
    }
};
"""


STATE = register_state("    u64 x0, x1, x2, sp;") + """
static_assert(sizeof(RegisterState)==32);
"""


def prepare(asm):
    mnemonic = asm.split()[0]
    if mnemonic.startswith("aut"):
        # Only authenticate valid inputs. Sign before capturing the state
        # so the two paths consume exactly the same opaque pointer.
        return "pac"+asm[3:]
    if mnemonic in ("xpaci","xpacd"):
        return ("pacia" if mnemonic=="xpaci" else "pacda")+" x0,x1"
    return ""


def verify(cases, rows, folder, order):
    if not arm64_guest.available():
        return
    source = [STATE]
    program = []
    checks = []
    probes = []
    assert len(cases) == len(rows)
    for (word,asm,_,_,dst),row in zip(cases,rows):
        # Dual modifiers require PAuth_LR. A discarded result cannot
        # demonstrate equality, and AUT x0,x0 has no independent modifier.
        if dst != 0 or (asm.startswith("aut") and asm.endswith("x0,x0")):
            continue
        name = row["symbol"]
        ref = "original_"+name
        source.append((cli.root/folder/row["source"]).read_text())
        source.append(f'extern "C" void {ref}(RegisterState*, RegisterState*);')
        # X19 and X20 survive the original two-word leaf. Capture SP at
        # that call boundary, not inside the generated C++ implementation.
        program.append(cli.function(ref,f"""
    stp x19,x20,[sp,#-32]!
    str x30,[sp,#16]
    mov x19,x0
    mov x20,x1
    ldp x0,x1,[x19]
    ldr x2,[x19,#16]
    {prepare(asm)}
    mov x9,sp
    stp x0,x1,[x19]
    stp x2,x9,[x19,#16]
    bl {name}
    mov x9,sp
    stp x0,x1,[x20]
    stp x2,x9,[x20,#16]
    ldr x30,[sp,#16]
    ldp x19,x20,[sp],#32
    ret"""))
        plain = asm.startswith(("aut","xpac"))
        checks.append(f"""
    {{
        RegisterState s{{0x10000+16*i,0x200000+37*i,0xfedcba9876543210ULL-i,0}}, expected;
        {ref}(&s,&expected);
        changed[{len(checks)}] |= s.x0!=expected.x0;
        if ({int(plain)} && expected.x0!=0x10000+16*i) return {len(checks)+65};
        {row['id']}(s);
        if (s.x0!=expected.x0 || s.x1!=expected.x1 ||
            s.x2!=expected.x2 || s.sp!=expected.sp) return {len(checks)+1};
    }}""")
        probes.append(dict(probe=name,word=word,executions=32))
    assert len(probes)==32
    source.append('extern "C" int compare(){bool changed[32]{};for(u64 i=0;i<32;++i){')
    source.extend(checks)
    source.append("}for(int j=0;j<32;++j)if(!changed[j])return 33+j;return 0;}")
    arm64_guest.run("pointer_guest","pointer.o","\n".join(source),"\n".join(program),order)
    arm64_guest.record("pointer_guest",probes,order,observed=["x0","x1","x2","sp"])

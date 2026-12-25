# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare authenticated loads against separately authenticated ordinary reads."""
import arm64_guest
import elf_cli as cli


STATE = r"""
using u64 = unsigned long long;
struct RegisterState {
    u64 x0,x1,sp;
    unsigned reads=0;
    struct Loaded { u64 value,address; };
    Loaded load(u64 address) {
        ++reads;
        u64 value;
        asm volatile("ldr %0,[%1]" : "=r"(value) : "r"(address) : "memory");
        return {value,address};
    }
    template<int Width>
    Loaded load_authenticated_a_ORDER(u64 base,int offset,bool,bool) {
        static_assert(Width==64);
        asm volatile("autdza %0" : "+r"(base));
        return load(base+offset);
    }
    template<int Width>
    Loaded load_authenticated_b_ORDER(u64 base,int offset,bool,bool) {
        static_assert(Width==64);
        asm volatile("autdzb %0" : "+r"(base));
        return load(base+offset);
    }
};
alignas(16) static u64 data[1024];
"""


def verify(order, rows, cases):
    if not arm64_guest.available():
        return
    source = [STATE.replace("ORDER",order)]
    program,checks,probes = [],[],[]
    assert len(rows)==len(cases)
    for i,(row,(word,_,key,_,_,base,_)) in enumerate(zip(rows,cases)):
        name = row["symbol"]
        ref = "load_"+name
        source.append((cli.root/("auth-on-"+order)/row["source"]).read_text())
        source.append(f'extern "C" void {ref}(RegisterState*,RegisterState*,u64*);')
        # A leaf using SP as the signed operand needs no stack access.
        # Save and restore the actual stack around that one call.
        program.append(cli.function(ref,f"""
    stp x19,x20,[sp,#-32]!
    stp x21,x30,[sp,#16]
    mov x19,x0
    mov x20,x1
    mov x21,sp
    pacdz{key} x2
    mov x0,17
    mov x1,23
    {"mov sp,x2" if base==31 else "mov x1,x2"}
    mov x9,sp
    stp x0,x1,[x19]
    str x9,[x19,#16]
    bl {name}
    mov x9,sp
    mov sp,x21
    stp x0,x1,[x20]
    str x9,[x20,#16]
    ldp x21,x30,[sp,#16]
    ldp x19,x20,[sp],#32
    ret"""))
        checks.append(f"""
    {{
        RegisterState s,expected;
        {ref}(&s,&expected,data+512);
        {row['id']}(s);
        if(s.reads!=1 || s.x0!=expected.x0 || s.x1!=expected.x1 ||
           s.sp!=expected.sp) return {i+1};
    }}""")
        probes.append(dict(word=word,probe=name,executions=4))
    source.append('extern "C" int compare(){for(u64 i=0;i<4;++i){')
    source.append("for(u64 j=0;j<1024;++j)data[j]=0x123456789abc0000ULL+i*1024+j;")
    source.extend(checks)
    source.append("}return 0;}")
    arm64_guest.run("load_guest","auth_load.o","\n".join(source),"\n".join(program),order)
    arm64_guest.record("load_guest",probes,order,observed=["x0","x1","sp"])

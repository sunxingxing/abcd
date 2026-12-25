# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Observe signed transfers at the actual linked target and return addresses."""
import arm64_guest
import elf_cli as cli


STATE = r"""
using u64 = unsigned long long;
struct RegisterState {
    u64 x0,x7,x9,x16,x17,x29,x30,sp;
    u64 destination=0,link=0,reg=0;
    unsigned transfers=0;
    struct Pair {
        u64 a,b;
        u64 operator[](int i) const {return i ? b : a;}
    } saved;
    u64 function_address(unsigned id);
    template<int W> void store_pair_le(u64 p,u64 a,u64 b,bool,bool){
        if(W!=64 || p!=sp-16) __builtin_trap();
        saved={a,b};
    }
    template<int W> Pair load_pair_le(u64 p,bool,bool){
        if(W!=64 || p!=sp) __builtin_trap();
        return saved;
    }
    void transfer(u64 actual,u64 expected,u64 r,u64 lr){
        if(actual!=expected) __builtin_trap();
        ++transfers;
        destination=actual;
        reg=r;
        link=lr;
    }
"""
KEY = r"""
    u64 sign_code_KEY(u64 p,u64 m){
        asm volatile("paciKEY %0,%1" : "+r"(p) : "r"(m));
        return p;
    }
    u64 authenticate_link_KEY(u64 p,u64 m){
        asm volatile("autiKEY %0,%1" : "+r"(p) : "r"(m));
        return p;
    }
    u64 sign_link_KEY(u64 p,u64 m){return sign_code_KEY(p,m);}
    void return_authenticated_KEY(u64 p,u64 m){
        destination=authenticate_link_KEY(p,m);
        ++transfers;
    }
    void authenticate_call_KEY(u64 p,u64 m,u64 r,u64 target,u64 lr){
        transfer(authenticate_link_KEY(p,m),target,r,lr);
    }
    void authenticate_jump_KEY(u64 p,u64 m,u64 r,u64 target){
        transfer(authenticate_link_KEY(p,m),target,r,0);
    }
"""


def reference(name):
    # The reference and its generated twin must see exactly the same LR and
    # stack modifier, even when a tail jump returns directly to this wrapper.
    return cli.function("ref_"+name,f"""
    stp x19,x20,[sp,#-32]!
    str x30,[sp,#16]
    mov x19,x0
    mov x20,x1
    mov x7,x2
    mov x0,42
    mov x9,9
    mov x16,16
    mov x17,17
    adr x30,1f
    mov x10,sp
    stp x0,x7,[x19]
    stp x9,x16,[x19,#16]
    stp x17,x29,[x19,#32]
    stp x30,x10,[x19,#48]
    bl {name}
1:  mov x10,sp
    stp x0,x7,[x20]
    stp x9,x16,[x20,#16]
    stp x17,x29,[x20,#32]
    stp x30,x10,[x20,#48]
    ldr x30,[sp,#16]
    ldp x19,x20,[sp],#32
    ret""")


OBSERVED = ["x0","x7","x9","x16","x17","x29","x30","sp","destination","link"]


def compare(rows, directory, transfers, original, order, base=None):
    source = [STATE.replace("pair_le","pair_"+order),KEY.replace("KEY","a"),KEY.replace("KEY","b"),"};"]
    program, checks = [], []
    assert len(rows) == len(transfers) + int(base is not None)
    for row in rows:
        source.append((cli.root/directory/row["source"]).read_text())
    if base is not None:
        # Resolve the actual linked addresses independently of abcd's
        # constants and its symbolic function offsets.
        for row in rows:
            source.append(f'extern "C" void {row["symbol"]}();')
        source.append("u64 RegisterState::function_address(unsigned id){switch(id){")
        for i,row in enumerate(rows):
            source.append(f'case {i}:return reinterpret_cast<u64>(&{row["symbol"]});')
        source.append("default:__builtin_trap();}}")
    for i,(reg,link,ret) in enumerate(transfers):
        name = rows[i]["symbol"]
        program.append(reference(name))
        source.append(f'extern "C" void ref_{name}(RegisterState*,RegisterState*,u64);')
        if base is not None:
            target = "reinterpret_cast<u64>(&worker)"
            lr = f"reinterpret_cast<u64>(&{name})+16" if link else "0"
        else:
            target = "incoming" if ret else "0"
            lr = "0"
        checks.append(f"""
    {{
        RegisterState s,actual;
        ref_{name}(&s,&actual,seed);
        u64 incoming=s.x30;
        {rows[i]['id']}(s);
        if(s.transfers!={int(bool(reg) or ret)} || s.destination!={target} ||
           s.reg!={reg} || s.link!={lr} || s.x0!=actual.x0 || s.x7!=actual.x7 ||
           s.x9!=actual.x9 || s.x16!=actual.x16 || s.x17!=actual.x17 ||
           s.x29!=actual.x29 || s.x30!=actual.x30 || s.sp!=actual.sp) return {i+1};
    }}""")
    source.append('extern "C" int compare(){for(u64 seed=1;seed<=8;++seed){')
    source.extend(checks)
    source.append("}return 0;}")
    arm64_guest.run("control_guest",original,"\n".join(source),"\n".join(program),
                    order, text_address=base)


def links(rows, pairs, directory, order):
    if not arm64_guest.available():
        return
    compare(rows,directory,[(0,False,end[2].startswith("return")) for _,end in pairs],
            "stack_link.o",order)
    arm64_guest.record("return_guest",[
        dict(word=item[0],probe=f"stack_link{i}",executions=8)
        for i,item in enumerate(item for pair in pairs for item in pair)], order, observed=OBSERVED)


def branches(rows, directory, items, symbols, movable, order):
    # Relink the same text at a different base for the symbolic path.
    base = 0x600000 if movable else symbols["test0"]
    compare(rows,directory,[(reg,link,False) for _,_,_,link,_,reg,_ in items],
            "branch_auth.o",order,base)
    return "rebased" if movable else "fixed"

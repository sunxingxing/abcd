# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""System access operand routing, register commit and invalidation tests."""
import elf_cli as cli


PROFILE = "arm64+sysinstr128+sysreg128+uao+pan+nmi+ebep+ssbs+dit+mte"


def forms():
    for base,kind,gate,registers in (
        (0xd5700000,1,"sysreg128",(0,2)),
        (0xd5500000,2,"sysreg128",(0,2,30)),
        (0xd5080000,3,None,(0,1,31)),
        (0xd5280000,4,None,(0,1,31)),
        (0xd5480000,5,"sysinstr128",(0,2,30,31)),
    ):
        for rt in registers:
            for fields in (0,0x1234,0x7fff if kind<=2 else 0x3fff):
                word = base | fields<<5 | rt
                yield word,kind,(0x8000 if kind<=2 else 0x4000)|fields,rt,gate
    for field,gate in ((3,"uao"),(4,"pan"),(8,"nmi"),(8,"ebep"),(25,"ssbs"),
                       (26,"dit"),(28,"mte"),(30,None),(31,None)):
        operands = (0,1) if gate=="nmi" else (2,3) if gate=="ebep" else (0,1,14,15)
        for operand in operands:
            yield 0xd500401f | field//8<<16 | operand<<8 | field%8<<5,6,field,operand,gate


HOST = r"""
#include <array>
#include <cstdlib>
using U = unsigned long long;
struct RegisterState {
    U x0=0x100000001ULL,x1=0x200000002ULL,x2=0x300000003ULL,x3=0x400000004ULL,x30=0x500000005ULL;
    unsigned calls=0,action=0,selector=0,reg=0;
    U a=0,b=0;
    bool fail=false;
    void observe(unsigned kind,unsigned id,unsigned r,U first=0,U second=0){
        ++calls;
        action=kind; selector=id; reg=r; a=first; b=second;
        if(fail) throw kind;
    }
    auto read_system_pair(unsigned id,unsigned rt){
        observe(1,id,rt);
        return std::array<U,2>{0x123456789ULL,0x876543210ULL};
    }
    void write_system_pair(unsigned id,unsigned rt,U lo,U hi){observe(2,id,rt,lo,hi);}
    void system_instruction(unsigned id,unsigned rt,U lo){observe(3,id,rt,lo);}
    U system_result(unsigned id,unsigned rt){observe(4,id,rt);return 0x123456789ULL;}
    void system_instruction_pair(unsigned id,unsigned rt,U lo,U hi){observe(5,id,rt,lo,hi);}
    void write_processor_state(unsigned field,unsigned immediate){observe(6,field,immediate);}
    auto registers() const {return std::array<U,5>{x0,x1,x2,x3,x30};}
};
void verify(void (*run)(RegisterState&),unsigned kind,unsigned id,unsigned rt){
    for(bool fail:{false,true}){
        RegisterState s;
        s.fail=fail;
        auto expected=s.registers();
        unsigned fault=0;
        try {run(s);} catch(unsigned code){fault=code;}
        if(fault!=(fail?kind:0) || s.calls!=1 || s.action!=kind || s.selector!=id || s.reg!=rt)
            std::abort();
        const bool pair=kind==2 || kind==5;
        const U lo=rt==31?0:rt==30?expected[4]:rt<4?expected[rt]:0;
        if(s.a!=((pair || kind==3)?lo:0) || s.b!=(pair && rt<30?expected[rt+1]:0))
            std::abort();
        if(!fail && (kind==1 || kind==4) && rt!=31) {
            expected[rt]=0x123456789ULL;
            if(kind==1) expected[rt+1]=0x876543210ULL;
        }
        if(s.registers()!=expected) std::abort();
    }
}
"""


def boundaries():
    bad = {
        "odd_read": (".inst 0xd5700001","reserved_system_pair"),
        "odd_write": (".inst 0xd550001f","reserved_system_pair"),
        "odd_op": (".inst 0xd548001d","reserved_system_pair"),
        "lr": (".inst 0xd570001e","link_register_modified"),
        "preserved": (".inst 0xd5700014","preserved_register_modified"),
        "sysl_lr": (".inst 0xd528001e","link_register_modified"),
        "stack_bank": ("msr spsel,#1","unproven_stack_selection"),
        "streaming": (".inst 0xd503437f","unsupported_streaming_state"),
        "high_target": ("adr x3,1f\n.inst 0xd5700002\nbr x3\n1: nop","unproven_register_target"),
        "save": ("str x19,[sp,#-16]!\nmov x19,#1\n.inst 0xd5080001\nldr x19,[sp],#16",
                 "preserved_register_modified"),
    }
    for reg in (2,3):
        bad[f"index{reg}"] = (f"sub sp,sp,#16\nmov x{reg},#8\n.inst 0xd5700002\n"
                              f"ldr x0,[sp,x{reg}]\nadd sp,sp,#16","unproven_stack_index")
    cli.assemble("pair_boundary","".join(cli.function(k,body+"\nret") for k,(body,_) in bad.items()))
    rows = cli.export("pair_boundary.o","pair-negative",3,profile=PROFILE)
    assert len(rows)==len(bad)
    for r in rows:
        assert r.get("refused")==bad[r["symbol"]][1],r


def verify(compiler):
    boundaries()
    cases = list(forms())
    cli.assemble("system_access","".join(cli.function(f"access{i}",f".inst {w:#x}\nret")
                                         for i,(w,*_) in enumerate(cases)))
    off = cli.export("system_access.o","access-off",3)
    rows = cli.export("system_access.o","access-on",profile=PROFILE)
    assert [r["symbol"] for r in rows]==[r["symbol"] for r in off]==[
        f"access{i}" for i in range(len(cases))]
    calls,source = [], HOST
    for r,before,(_,kind,selector,rt,gate) in zip(rows,off,cases):
        assert before.get("refused")==("requires_"+gate if gate else None),before
        source += (cli.root/"access-on"/r["source"]).read_text()+"\n"
        calls.append(f"verify({r['id']},{kind},{selector},{rt});")
    (cli.root/"access_host.cc").write_text(source+"int main(){\n"+"\n".join(calls)+"}\n")
    cli.call("ccache",compiler,"-std=c++20","-c","access_host.cc","-o","access_host.o")
    cli.call(compiler,"access_host.o","-o","access_host")
    cli.call("./access_host")
    cli.record_differential("system_access.o",rows,off,2,oracle="callback")

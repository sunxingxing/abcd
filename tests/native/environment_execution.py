# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Exercise resumable external effects and the non-halted ELF execution view."""
import os
import struct

import elf_cli as cli


def invalidation():
    bodies = {
        "index": "sub sp,sp,#16\nmov x2,#8\nsvc #0\nldr x1,[sp,x2]\nadd sp,sp,#16",
        "flags": "sub sp,sp,#16\ncmp xzr,xzr\nhvc #1\nmov x8,#8\n"
                 "csel x2,x8,xzr,eq\nldr x1,[sp,x2]\nadd sp,sp,#16",
        "saved": "str x19,[sp,#-16]!\nmov x19,#7\nsmc #2\nldr x19,[sp],#16",
        "target": "adr x15,1f\nhlt #3\nbr x15\n1: nop",
        "fresh": "sub sp,sp,#16\nsvc #4\nmov x2,#8\nldr x1,[sp,x2]\nadd sp,sp,#16",
        "slot": "str x1,[sp,#-16]!\nsvc #0\nldr x1,[sp],#16",
    }
    cli.assemble("environment_flow","".join(cli.function(k,v+"\nret") for k,v in bodies.items()))
    rows = {r["symbol"]:r for r in cli.export("environment_flow.o","environment-flow",3)}
    assert rows.keys()==bodies.keys()
    for name in ("index","flags"):
        assert rows[name].get("refused")=="unproven_stack_index", rows[name]
    assert rows["saved"].get("refused")=="preserved_register_modified",rows["saved"]
    assert rows["target"].get("refused")=="unproven_register_target",rows["target"]
    assert "source" in rows["fresh"]
    source = (cli.root/"environment-flow"/rows["slot"]["source"]).read_text()
    assert "stack_" not in source and "supervisor_call" in source,source


HOST = r"""
#include <cstdlib>
#include <initializer_list>
using U = unsigned long long;
struct RegisterState {
    U x0=1,x1=11,x16=0;
    unsigned seen=0,imm=0;
    bool fault=false,enabled=false;
    void record(unsigned kind,unsigned value) {
        if(seen || x1!=11) std::abort();
        seen=kind; imm=value;
        x1=41;
        if(fault || kind>4) throw kind;
    }
    void supervisor_call(unsigned v){record(1,v);}
    void hypervisor_call(unsigned v){record(2,v);}
    void monitor_call(unsigned v){record(3,v);}
    void debug_halt(unsigned v){record(4,v);}
    void debug_change_state_undefined(unsigned level,unsigned v){record(4+level,v);}
    bool guarded_control_stack_enabled(){++seen; return enabled;}
};

void service(void (*run)(RegisterState&),unsigned kind,unsigned imm) {
    for(unsigned path=0;path<3;++path){
        RegisterState s;
        s.x0=path;
        s.fault=path==2;
        unsigned result=0;
        try {run(s);} catch(unsigned value){result=value;}
        const bool abrupt=path && (kind>4 || s.fault);
        if(result!=(abrupt?kind:0) || s.seen!=(path?kind:0) || s.imm!=(path?imm:0)
           || s.x1!=(!path?11:abrupt?41:42)) std::abort();
    }
}

void hint(void (*run)(RegisterState&),bool check) {
    for(U mask:{0ULL,1ULL,2ULL,3ULL,~0ULL,~1ULL,1ULL<<63,(1ULL<<63)+1})
    for(bool enabled:{false,true}){
        RegisterState s;
        s.x16=mask;
        s.enabled=enabled;
        run(s);
        const U expected=check && enabled ? (mask/2)*2 : mask;
        if(s.x16!=expected || s.seen!=unsigned(check) || s.x1!=11) std::abort();
    }
}
"""


def verify(compiler):
    invalidation()
    program, cases = "", []
    for kind,action in enumerate(("svc","hvc","smc","hlt","dcps1","dcps2","dcps3"),1):
        for imm in (0,1,32768,65535):
            tail = ".inst 0xffffffff" if kind>4 else "add x1,x1,#1"
            program += cli.function(f"service{len(cases)}",f"cbz x0,1f\n{action} #{imm}\n{tail}\n1: ret")
            cases.append((kind,imm))
    cli.assemble("services",program)
    rows = cli.export("services.o","services-on")
    assert [r["symbol"] for r in rows]==[f"service{i}" for i in range(len(cases))]
    cli.call("aarch64-linux-gnu-objcopy","-O","binary","-j",".text","services.o","services.bin")
    words = [w for (w,) in struct.iter_unpack("<4xI8x",(cli.root/"services.bin").read_bytes())]
    assert len(words)==len(cases)
    definitions, calls = HOST, []
    for row,(kind,imm) in zip(rows,cases):
        definitions += (cli.root/"services-on"/row["source"]).read_text()+"\n"
        calls.append(f"service({row['id']},{kind},{imm});")
    hints = [40,9,11,13,15,21,23,33,35,37,*range(41,48),*range(53,128)]
    cli.assemble("fallback","".join(cli.function(f"fallback{i}",f"hint #{i}\nret") for i in hints))
    off = cli.export("fallback.o","fallback-off",3)
    assert off[0].get("refused")=="requires_chk" and all("source" in r for r in off[1:])
    for group,profile in (("basic","arm64+chk"),("guard","arm64+chk+gcs")):
        selected = cli.export("fallback.o",group,profile=profile)
        assert [r["symbol"] for r in selected]==[f"fallback{i}" for i in hints]
        definitions += "namespace "+group+" {\n"
        for i,row in zip(hints,selected):
            definitions += (cli.root/group/row["source"]).read_text()+"\n"
            calls.append(f"hint({group}::{row['id']},{int(group=='guard' and i==40)});")
        definitions += "}\n"
    (cli.root/"environment.cc").write_text(definitions+"int main(){\n"+"\n".join(calls)+"}\n")
    cli.call("ccache",compiler,"-std=c++20","-c","environment.cc","-o","environment.o")
    cli.call(compiler,"environment.o","-o","environment")
    cli.call("./environment")
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence("services","le",[
            dict(word=word,probe=r["symbol"],byte_order="le",oracle="callback",
                 executions=2,disabled=None) for r,word in zip(rows,words)])
        cli.record_differential("fallback.o",selected,off,32,oracle="integer_model")

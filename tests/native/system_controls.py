# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check system callbacks on normal, terminal and faulting control paths."""
import os
import struct

import elf_cli as cli
import exception_return


def forms():
    yield 0xd69f03e0, "exception_return", None, None
    yield 0xd6bf03e0, "debug_restore_undefined", None, None
    yield 0xd503205f, "wait_for_event", None, None
    yield 0xd503207f, "wait_for_interrupt", None, None
    for reg in (0,1,31):
        value = (7,0x100000004)[reg] if reg < 2 else 0
        yield 0xd5031000+reg, "wait_for_event_until", value, "wfxt"
        yield 0xd5031020+reg, "wait_for_interrupt_until", value, "wfxt"
    for option in range(4):
        yield 0xd503241f+(option<<6), "branch_target_identification", option, "bti"
        yield 0xd503323f+(option<<10), "data_sync_barrier_non_xs", option, "xs"
    for option in range(2):
        yield 0xd503265f+(option<<5), "shared_update_hint", option, "cmh"
        yield 0xd503261f+(option<<5), "store_shared_hint", option, "pcdphint"
    yield 0xd503269f, "store_priority_hint", None, "cmh"
    yield 0xd50322df, "clear_branch_history", None, "clrbhb"
    yield 0xd503221f, "error_sync_barrier", None, "ras"
    yield 0xd503223f, "profile_sync_barrier", None, "spe"
    yield 0xd503225f, "trace_sync_barrier", None, "trf"
    yield 0xd503227f, "guarded_stack_barrier", None, "gcs"


def verify(compiler):
    cases = list(forms())
    profile = "arm64+wfxt+xs+cmh+clrbhb+ras+trf+spe+gcs+pcdphint+bti"
    terminal = {"exception_return","debug_restore_undefined"}
    methods = {}
    program = ""
    for i,(word,name,arg,_) in enumerate(cases):
        methods.setdefault(name,(len(methods)+1,arg is not None))
        # A terminal transfer must not make the invalid next word reachable.
        tail = ".inst 0xffffffff" if name in terminal else "add x1,x1,#1"
        program += cli.function(f"control{i}",f"cbz x0,1f\n.inst {word:#x}\n{tail}\n1: ret")
    cli.assemble("system_controls",program)
    cli.call("aarch64-linux-gnu-objcopy","-O","binary","-j",".text","system_controls.o","controls.bin")
    raw = (cli.root/"controls.bin").read_bytes()
    assert len(raw)==16*len(cases)
    assert [w for w,*_ in cases]==[w for (w,) in struct.iter_unpack("<4xI8x",raw)]
    off = cli.export("system_controls.o","controls-off",3)
    rows = cli.export("system_controls.o","controls-on",profile=profile)
    assert [r["symbol"] for r in off]==[r["symbol"] for r in rows]==[
        f"control{i}" for i in range(len(cases))]
    source = r"""
#include <cstdlib>
using U = unsigned long long;
struct RegisterState {
    U x0=7,x1=0x100000004ULL,operand=0;
    int seen=0;
    bool fault=false;
    void record(int op,U value) {
        if(seen || x1!=0x100000004ULL) std::abort();
        seen=op;
        operand=value;
        if(fault) throw -op;
    }
"""
    for name,(index,takes_value) in methods.items():
        source += f"void {name}("+("U v" if takes_value else "")+"){"
        source += f"record({index},"+("v" if takes_value else "0")+");"
        if name in terminal:
            source += f"throw {index};"
        source += "}\n"
    source += "};\n"
    for row in rows:
        source += (cli.root/"controls-on"/row["source"]).read_text()+"\n"
    source += "int main(){\n"
    for i,(_,name,arg,feature) in enumerate(cases):
        assert off[i].get("refused")==("requires_"+feature if feature else None),off[i]
        index = methods[name][0]
        source += f"""
    for(int path=0;path<3;++path){{
        RegisterState s;
        if(!path) s.x0=0;
        s.fault=path==2;
        int result=0;
        try {{ {rows[i]['id']}(s); }} catch(int r) {{ result=r; }}
        if(result!=(path==2?-{index}:path==1?{index if name in terminal else 0}:0) ||
           s.seen!=(path?{index}:0) || s.operand!=(path?{arg or 0}ULL:0) ||
           s.x0!=(path?7:0) || s.x1!=0x100000004ULL+(path==1?{int(name not in terminal)}:0))
            std::abort();
    }}
"""
    (cli.root/"controls.cc").write_text(source+"}\n")
    cli.call("ccache",compiler,"-std=c++20","-c","controls.cc","-o","control_host.o")
    cli.call(compiler,"control_host.o","-o","control_host")
    cli.call("./control_host")
    exception_return.verify(compiler,rows[:1],plain=True,folder="controls-on")
    sites = [(rows[i]["symbol"],cases[i][0]) for i in range(2)]
    exception_return.check_user_faults("system_controls.o","le",sites,"system_return_fault")
    cli.assemble("controls_be",program,big=True)
    big = cli.export("controls_be.o","controls-be",profile=profile)
    assert [r["symbol"] for r in big]==[r["symbol"] for r in rows]
    exception_return.check_user_faults("controls_be.o","be",sites,"system_return_fault")
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence("plain_return","le",[
            dict(word=cases[0][0],probe=rows[0]["symbol"],byte_order="le",
                 oracle="integer_model",executions=2048,disabled=None)])
        cli.write_evidence("system_controls","le",[
            dict(word=word,probe=r["symbol"],byte_order="le",oracle="callback",
                 executions=2,disabled=r.get("refused")) for r,(word,*_) in zip(off,cases)])

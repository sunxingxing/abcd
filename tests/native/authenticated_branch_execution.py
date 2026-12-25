# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Prove signed targets and execute their host control boundaries, without keys."""
import os

import arm64_guest
import authenticated_control_guest
import elf_cli as cli


def cases():
    for link in (False,True):
        for key in ("a","b"):
            for reg,modifier in ((16,7),(17,31),(9,None)):
                zero = modifier is None
                args = f"x{reg}" + ("" if zero else ",sp" if modifier==31 else ",x7")
                sign = ("paciz" if zero else "paci")+key+" "+args
                transfer = ("blra" if link else "bra")+key+("z" if zero else "")+" "+args
                word = (0xd61f0800 | (not zero)<<24 | link<<21 | (key=="b")<<10 |
                        reg<<5 | (31 if zero else modifier))
                yield word,transfer,sign,link,key,reg,modifier


def negative():
    prefix = "adr x16,2f\n"
    sign = "pacia x16,x7\n"
    end = "braa x16,x7\n2: ret"
    invalid = ["","pacib x16,x7\n","pacda x16,x7\n","pacia x16,x6\n",
               sign+"mov x7,x0\n",sign+"mov x16,x0\n",
               sign+"cbz x0,1f\nmov x7,x0\n1: ",
               sign+"1: cbz x0,3f\nmov x7,x0\nb 1b\n3: ",
               "cbz x0,1f\n"+sign+"b 3f\n1: pacib x16,x7\n3: "]
    bodies = [prefix+op+end for op in invalid]
    bodies += [prefix+"pacia x16,sp\nsub sp,sp,#16\nbraa x16,sp\n2: ret",
               prefix+"paciza x16\nbraa x16,sp\n2: ret",
               prefix+"pacia x16,sp\nbraaz x16\n2: ret",
               prefix+sign+"br x16\n2: ret"]
    cli.assemble("bad_auth","".join(cli.function(f"bad{i}",body)
                                   for i,body in enumerate(bodies)),"armv8.3-a")
    rows = cli.export("bad_auth.o","bad-auth",3,profile="arm64+pauth")
    assert len(rows)==len(bodies)
    assert all(r.get("refused")=="unproven_authenticated_target" for r in rows[:-1]),rows
    assert rows[-1].get("refused")=="unproven_register_target"


HOST = r"""
#include <array>
#include <cstdlib>
using u64 = unsigned long long;
struct RegisterState {
    u64 x0=0,x1=0,x5=0,x6=0,x7=77,x9=0,x16=0,x17=0,x29=29,x30=30,sp=64;
    u64 target=0,modifier=0,link=0,reg=0;
    bool b=false;
    int calls=0,fail=0;
    std::array<u64,2> saved{};
    u64 function_address(unsigned id){ return 0x100000000ull+256*id; }
    template<int W> void store_pair_le(u64 p,u64 a,u64 b,bool,bool){
        if(W!=64 || p!=48) std::abort();
        saved={a,b};
    }
    template<int W> auto load_pair_le(u64 p,bool,bool){
        if(W!=64 || p!=48) std::abort();
        return saved;
    }
    u64 sign(bool key,u64 address,u64 mod){
        if(++calls!=1 || key!=b || target!=address || modifier!=mod) std::abort();
        if(fail==1) throw 1;
        return 123;
    }
    u64 sign_code_a(u64 v,u64 m){ return sign(false,v,m); }
    u64 sign_code_b(u64 v,u64 m){ return sign(true,v,m); }
    void check(bool key,u64 value,u64 mod,unsigned n,u64 expected,u64 pc){
        if(++calls!=2 || key!=b || value!=123 || modifier!=mod || reg!=n ||
           expected!=target || link!=pc || x30!=30) std::abort();
        if(fail==2) throw 2;
    }
    void authenticate_jump_a(u64 v,u64 m,unsigned n,u64 t){check(false,v,m,n,t,0);}
    void authenticate_jump_b(u64 v,u64 m,unsigned n,u64 t){check(true,v,m,n,t,0);}
    void authenticate_call_a(u64 v,u64 m,unsigned n,u64 t,u64 p){check(false,v,m,n,t,p);}
    void authenticate_call_b(u64 v,u64 m,unsigned n,u64 t,u64 p){check(true,v,m,n,t,p);}
};
"""


def run(compiler, rows, directory, trials, addresses=None, order="le"):
    host = HOST.replace("pair_le","pair_"+order)
    if addresses:
        entries = ",".join(str(addresses[r["symbol"]])+"ull" for r in rows)
        host = host.replace("return 0x100000000ull+256*id;",
                            "static constexpr u64 pc[]{"+entries+"}; return pc[id];")
    code = host+"\n".join((cli.root/directory/r["source"]).read_text() for r in rows)
    code += "\nint main(){\n"+trials+"}\n"
    (cli.root/"branch_auth.cc").write_text(code)
    cli.call("ccache",compiler,"-std=c++20","-c","branch_auth.cc","-o","branch_host.o")
    cli.call(compiler,"branch_host.o","-o","branch_host")
    cli.call("./branch_host")


def local_edges(compiler):
    bodies = ["adr x16,2f\npacia x16,x7\ncbz x0,1f\ncbz x1,2f\nmov x5,x0\n"
              "braa x16,x7\n1: mov x6,x0\n2: ret",
              "adr x16,1f\npacia x16,x7\nbraa x16,x7\n1: ret",
              "adr x16,2f\npacia x16,x7\ncbz x0,1f\nmov x5,x0\n1: braa x16,x7\n2: ret"]
    cli.assemble("local_auth","".join(cli.function(f"local{i}",b)
                                     for i,b in enumerate(bodies)),"armv8.3-a")
    rows = cli.export("local_auth.o","local-auth",profile="arm64+pauth")
    assert len(rows)==3
    trials = ""
    for i,row in enumerate(rows):
        trials += f"""
    for(int path=0;path<3;++path){{
        RegisterState s;
        s.x0=path; s.x1=path==2; s.reg=16; s.modifier=77;
        s.target=s.function_address({i})+{(28,12,20)[i]};
        {row['id']}(s);
        if(s.calls!=({i}==0 && path!=2 ? 1 : 2) || s.x30!=30) std::abort();
    }}
"""
    run(compiler,rows,"local-auth",trials)


def verify(compiler):
    items = list(cases())
    cli.check_assembler(items,"armv8.3-a")
    negative()
    local_edges(compiler)
    for order in ("le","be"):
        verify_order(compiler,items,order)


def verify_order(compiler,items,order):
    big = order=="be"
    cli.assemble("gate_auth","".join(cli.function(f"gate{i}",f".inst {word:#x}\nret")
                                    for i,(word,*_) in enumerate(items)), big=big)
    off = cli.export("gate_auth.o","auth-off-"+order,3)
    assert len(off)==len(items) and all(r.get("refused")=="requires_pauth" for r in off)
    program = ""
    for i,(_,transfer,sign,link,_,reg,_) in enumerate(items):
        body = f"adr x{reg},worker\n{sign}\n{transfer}"
        if link:
            body = "stp x29,x30,[sp,#-16]!\n"+body+"\nldp x29,x30,[sp],#16\nret"
        program += cli.function(f"test{i}",body)
    program += ".hidden worker\n"+cli.function("worker","mov x0,x30\nret")
    cli.assemble("branch_auth",program,"armv8.3-a",big=big)
    guest = arm64_guest.available()
    images = [linked(compiler,items,movable,guest,order) for movable in (False,True)]
    if guest:
        assert images == ["fixed","rebased"]
        arm64_guest.record("branch_guest",[
            dict(word=word,probe=f"test{i}",executions=8*len(images),images=images)
            for i,(word,*_) in enumerate(items)], order, observed=authenticated_control_guest.OBSERVED)
    if os.environ.get("ABCD_ARM64_EVIDENCE"):
        cli.write_evidence("branch_auth.o",order,[
            dict(word=word,probe=f"test{i}",executions=6,byte_order=order,
                 oracle="callback",disabled=off[i]["refused"],images=["fixed","rebased"])
            for i,(word,*_) in enumerate(items)])


def linked(compiler, items, movable, guest, order):
    options = ["-pie","--no-dynamic-linker"] if movable else ["-static"]
    directory = ("auth-pie-" if movable else "auth-fixed-")+order
    cli.call("aarch64-linux-gnu-ld","-EB" if order=="be" else "-EL",*options,"-e","test0","-o","auth_exe","branch_auth.o")
    rows = cli.export("auth_exe",directory,profile="arm64+pauth")
    delta = 0x100000000 if movable else 0
    symbols = {line.split()[2]:delta+int(line.split()[0],16)
               for line in cli.call("aarch64-linux-gnu-nm","auth_exe").splitlines()
               if len(line.split())==3 and line.split()[1] in ("T","t")}
    assert [r["symbol"] for r in rows]==[f"test{i}" for i in range(len(items))]+["worker"]
    trials = ""
    for row,(_,_,_,link,key,reg,mod) in zip(rows,items):
        pc = symbols[row["symbol"]]+16 if link else 0
        modifier = 0 if mod is None else 77 if mod==7 else 48 if link else 64
        trials += f"""
    for(int fail=0;fail<3;++fail){{
        RegisterState s;
        s.fail=fail; s.reg={reg}; s.modifier={modifier}; s.b={int(key=="b")};
        s.target={symbols['worker']}; s.link={pc};
        try {{ {row['id']}(s); if(fail) std::abort(); }}
        catch(int phase) {{ if(phase!=fail) std::abort(); }}
        if(s.calls!=(fail==1 ? 1 : 2) || s.x0!=(fail ? 0 : {pc or 30}) ||
           s.x30!=30 || s.sp!=(fail && s.link ? 48 : 64) ||
           s.x{reg}!=(fail==1 ? s.target : 123)) std::abort();
    }}
"""
    run(compiler,rows,directory,trials,symbols if movable else None,order)
    if guest:
        return authenticated_control_guest.branches(rows,directory,items,symbols,movable,order)

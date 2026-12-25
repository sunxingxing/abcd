# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Validate guarded-stack requests, including privilege intent and fault delivery."""
import os

import elf_cli as cli


def cases():
    for mode,op in enumerate(("gcsstr","gcssttr")):
        for fields,operands in ((0x20,"x0,[x1]"),(0x21,"x1,[x1]"),(0x3ff,"xzr,[sp]")):
            yield 0xd91f0c00 | mode << 12 | fields, op+" "+operands


def verify(compiler):
    items = list(cases())
    cli.check_assembler(items,"armv9.4-a+gcs")
    names = [f"guarded{i}" for i in range(len(items))]
    (cli.root/"guarded.S").write_text("".join(cli.function(n,f".inst {w:#x}\nret")
                                               for n,(w,_) in zip(names,items)))
    for order in ("le","be"):
        cli.call("ccache","aarch64-linux-gnu-gcc","-mbig-endian" if order=="be" else "-mlittle-endian",
                 "-c","guarded.S","-o","guarded.o")
        directory = "guarded-"+order
        off = cli.export("guarded.o",directory+"-off",3)
        rows = cli.export("guarded.o",directory,profile="arm64+gcs")
        assert [r["symbol"] for r in rows]==names==[r["symbol"] for r in off]
        assert all(r.get("refused")=="requires_gcs" for r in off)
        code = r"""
#include <cstdlib>
using u64 = unsigned long long;
struct RegisterState {
    u64 x0=0x123456789ULL,x1=80,sp=64,source=0;
    int calls=0;
    bool fail=false,stack=false,request=false;
    void store_guarded_ORDER(u64 base,u64 value,bool from_sp,bool unprivileged){
        if (++calls!=1 || base!=(stack?sp:x1) || source!=value ||
            from_sp!=stack || request!=unprivileged) std::abort();
        if(fail) throw 1;
    }
};
""".replace("_ORDER","_"+order)
        for row in rows:
            code += (cli.root/directory/row["source"]).read_text()+"\n"
        code += "int main(){\n"
        for row,(word,_) in zip(rows,items):
            source = {0:"s.x0",1:"s.x1",31:"0"}[word&31]
            code += f"""
    for(int fail=0;fail<2;++fail){{
        RegisterState s;
        s.fail=fail; s.source={source}; s.stack={int((word>>5)&31==31)};
        s.request={(word>>12)&1};
        try {{ {row['id']}(s); if(fail) std::abort(); }}
        catch(int) {{ if(!fail) std::abort(); }}
        if(s.calls!=1 || s.x0!=0x123456789ULL || s.x1!=80 || s.sp!=64) std::abort();
    }}
"""
        (cli.root/"guarded.cc").write_text(code+"}\n")
        cli.call("ccache",compiler,"-std=c++20","-c","guarded.cc","-o","guarded_host.o")
        cli.call(compiler,"guarded_host.o","-o","guarded_host")
        cli.call("./guarded_host")
        if os.environ.get("ABCD_ARM64_EVIDENCE"):
            cli.write_evidence("guarded.o",order,[
                dict(word=w,probe=n,executions=2,byte_order=order,
                     oracle="callback",disabled="requires_gcs")
                for n,(w,_) in zip(names,items)])
    # A guarded request does not prove an ordinary ABI register save.
    cli.assemble("guarded_save","".join(cli.function(f"guard{i}",
        f"sub sp,sp,#16\n.inst {w:#x}\nmov x19,x0\nldr x19,[sp]\nadd sp,sp,#16\nret")
        for i,w in enumerate((0xd91f0ff3,0xd91f1ff3))))
    rows = cli.export("guarded_save.o","guarded-save",3,profile="arm64+gcs")
    assert len(rows)==2 and all(r.get("refused")=="preserved_register_modified" for r in rows)

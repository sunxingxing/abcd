# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Compare original vector instructions with generated calls to ABI-shaped intrinsics."""
import arm64_guest
import elf_cli as cli


def forms():
    # Assembly operand types and whether the destination is also an input.
    for feature, names, types, reads_destination in (
        ("aes","aese aesd","bb",True),
        ("aes","aesmc aesimc","bb",False),
        ("sha1","sha1c sha1p sha1m","qsw",True),
        ("sha1","sha1h","ss",False),
        ("sha1","sha1su0","www",True),
        ("sha1","sha1su1","ww",True),
        ("sha256","sha256h sha256h2","qqw",True),
        ("sha256","sha256su0","ww",True),
        ("sha256","sha256su1","www",True),
        ("sha512","sha512h sha512h2","qqd",True),
        ("sha512","sha512su0","dd",True),
        ("sha512","sha512su1","ddd",True),
        ("sm3","sm3partw1 sm3partw2","www",True),
        ("sm3","sm3ss1","wwww",False),
        ("sm3","sm3tt1a sm3tt1b sm3tt2a sm3tt2b","wwi",True),
        ("sm4","sm4ekey","www",False),
        ("sm4","sm4e","ww",True),
    ):
        for name in names.split():
            yield feature,name,types,reads_destination


def instruction(name, types, registers, lane):
    operands = dict(b="v{}.16b", w="v{}.4s", d="v{}.2d", q="q{}", s="s{}", i="v{}.s["+str(lane)+"]")
    return name+" "+",".join(operands[t].format(r) for t,r in zip(types,registers,strict=True))


def verify():
    if not arm64_guest.available():
        return
    program, adapters, declarations, methods, gates = [], [], [], [], []
    for feature,name,types,reads in forms():
        arity = len(types) if reads else len(types)-1
        args = ",".join("V "+arg for arg in "abc"[:arity])
        values = ",".join("abc"[:arity])
        indexed = "i" in types
        if indexed:
            methods.append(f"template<unsigned lane> V {name}({args}) {{")
        for lane in range(4 if indexed else 1):
            # The reference uses four distinct registers, each individual
            # source overlapping the destination, then all operands tied.
            regs = list(range(len(types)))
            layouts = [regs]+[regs[:i]+[0]+regs[i+1:] for i in range(1,len(types))]
            if len(types)>2:
                layouts.append([0]*len(types))
            for layout in layouts:
                body = instruction(name,types,layout,lane)
                program.append(cli.function(f"original{len(program)}",body+"\nret"))
                gates.append("requires_"+feature)
            symbol = f"adapter_{name}_{lane}"
            abi = list(range(arity))
            asm = instruction(name,types,abi if reads else [0]+abi,lane)
            adapters.append(f".global {symbol}\n{symbol}:\n{asm}\nret")
            declarations.append(f'extern "C" V {symbol}({args});')
            prefix = f"if constexpr(lane=={lane})" if indexed else f"V {name}({args})"
            methods.append(f"{prefix} {{ return {symbol}({values}); }}")
        if indexed:
            methods.append("}")
    cli.assemble("transforms","".join(program),"armv8.5-a+crypto+sha3+sm4")
    off = cli.export("transforms.o","transforms-off",3)
    assert [r.get("refused") for r in off] == gates
    rows = cli.export("transforms.o","transforms-on",profile="arm64+aes+sha1+sha256+sha512+sm3+sm4")
    assert [r["symbol"] for r in rows] == [f"original{i}" for i in range(len(program))]
    source = "using V = unsigned long long __attribute__((vector_size(16)));\n"
    source += "\n".join(declarations)+"\nstruct RegisterState { V vectors[4];\n"
    source += "\n".join(methods)+"\n};\n"
    for row in rows:
        source += (cli.root/"transforms-on"/row["source"]).read_text()+"\n"
        source += f'extern "C" V {row["symbol"]}(V,V,V,V);\n'
    source += r"""
struct Trial {
    V (*original)(V,V,V,V);
    void (*recovered)(RegisterState&);
};
static const Trial trials[]{
"""
    for row in rows:
        source += f"{{{row['symbol']},{row['id']}}},\n"
    source += r"""
};
extern "C" int compare() {
    unsigned long long x = 0x9876543210abcdefULL;
    for (unsigned i=0;i<64;i++) {
        V input[4];
        for (auto& v:input) for (int j=0;j<2;j++) {
            x=x*6364136223846793005ULL+1;
            v[j]=i==0?0:i==1?~0ULL:x;
        }
        for (auto trial:trials) {
            V expected=trial.original(input[0],input[1],input[2],input[3]);
            RegisterState state{{input[0],input[1],input[2],input[3]}};
            trial.recovered(state);
            for (int r=0;r<4;r++) for (int j=0;j<2;j++)
                if (state.vectors[r][j]!=(r?input[r]:expected)[j]) return 1;
        }
    }
    return 0;
}
"""
    arm64_guest.run("vector_intrinsics","transforms.o",source,
                    ".arch armv8.5-a+crypto+sha3+sm4\n"+"\n".join(adapters))
    cli.record_differential("transforms.o",rows,off,64)
    print("Vector intrinsic differential:",len(rows),"functions,",len(rows)*64,"executions")

# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Self-built scalar memory and stack frame execution comparisons."""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import elf_cli as cli


def execute():
    bodies = [
        "sub sp,sp,#32\nstp x0,x1,[sp,#16]\nstr w1,[sp,#4]\nldrsh x0,[sp,#4]\n"
        "ldp x1,x2,[sp,#16]\nadd sp,sp,#32",
        "stp x0,x1,[sp,#-16]!\nldp x1,x0,[sp],#16",
        "stp w0,w1,[sp,#-16]!\nldpsw x0,x1,[sp],#16",
        "str x0,[sp,#-16]!\nldr x1,[sp],#16",
        "str x0,[x3,#-16]!\nldrsw x0,[x3],#16",
        "stp w0,w1,[x3],#8\nldp w1,w0,[x3,#-8]!",
        "sturh w0,[x3,#-1]\nldursh w1,[x3,#-1]",
        "strb w1,[x3,#2]\nldrsb x0,[x3,#2]",
        "strh w1,[x3,#6]\nldrh w0,[x3,#6]",
        "str wzr,[x3]\nldr xzr,[x3]\nldrb w1,[x3]",
        "str x0,[x3,#8]\nldr x0,[x3,#8]",
        "str x0,[x3]\nldr x3,[x3]\nmov x2,x3\nmov x3,x4",
    ]
    root = cli.root
    program = "".join(cli.function(f"memory{i}", body+"\nret") for i, body in enumerate(bodies))
    cli.assemble("memory", program)
    rows = cli.export("memory.o", "memory-out")
    assert [r["symbol"] for r in rows] == [f"memory{i}" for i in range(len(bodies))]
    setup = [".text", ".global _start", "_start:", "adr x20,results", "mov x21,sp"]
    for i in range(len(bodies)):
        setup.extend(["ldr x0,=0xabcd1234cafe8123", "ldr x1,=0x0123456789abcdef",
                      "mov x2,#0", "add x3,x20,#48", "mov x4,x3", f"bl memory{i}",
                      "cmp sp,x21", "b.ne fail", "sub x3,x3,x4",
                      "stp x0,x1,[x20]", "stp x2,x3,[x20,#16]", "add x20,x20,#80"])
    setup.extend(["mov x0,#1", "adr x1,results", f"mov x2,#{len(bodies)*80}", "mov x8,#64",
                  "svc #0", "mov x0,#0", "b exit", "fail:", "mov x0,#1",
                  "exit:", "mov x8,#93", "svc #0", ".ltorg", ".bss", ".balign 16",
                  "results:", f".skip {len(bodies)*80}"])
    cli.assemble("memory_start", "\n".join(setup)+"\n")
    cli.call("aarch64-linux-gnu-ld", "-static", "-o", "memory_app", "memory_start.o", "memory.o")
    expected = subprocess.check_output(["qemu-aarch64", "memory_app"], cwd=root)
    assert len(expected) == len(bodies)*80
    code = (Path(__file__).parent/"memory_state.inc").read_text()
    code += "\n".join((root/"memory-out"/r["source"]).read_text() for r in rows)
    # Independently compiled C, with volatile accesses that must survive.
    (root/"frame.c").write_text("""
unsigned long mix(unsigned long x, unsigned long y) {
    volatile unsigned long slots[2];
    slots[0] = x;
    slots[1] = y;
    return slots[1] ^ slots[0];
}
""")
    cli.call("ccache", "aarch64-linux-gnu-gcc", "-O2", "-ffreestanding",
             "-fno-stack-protector", "-c", "frame.c", "-o", "frame.o")
    [frame] = cli.export("frame.o", "frame-source")
    assert frame["symbol"] == "mix"
    code += "\nnamespace compiled {\n" + (root/"frame-source"/frame["source"]).read_text() + "}\n"
    code += """
int main(){
    RegisterState check;
    auto expected = check.x0 ^ check.x1;
    compiled::function_0(check);
    if(check.sp!=128 || check.x0!=expected || check.accesses!=4) return 1;
"""
    for row in rows:
        code += "  compare(" + row["id"] + ");\n"
    # Inject synchronous faults in the test memory interface. No guest code
    # is executed for these cases; check the recovered effect ordering.
    code += """
    auto trap=[](Procedure run, int ordinal) {
        RegisterState s;
        s.fault=ordinal;
        try {run(s);} catch(int){return s;}
        std::abort();
    };
    auto partial=trap(function_1,1);
    if(partial.sp!=128 || partial.memory[112]!=0x23 || partial.memory[120]!=0) return 2;
    auto load=trap(function_1,3);
    if(load.sp!=112 || load.x0!=RegisterState{}.x0 || load.x1!=RegisterState{}.x1) return 3;
    if(trap(function_4,0).x3!=16 || trap(function_4,1).x3!=0) return 4;
    if(trap(function_9,1).accesses!=2) return 5;
    }
    """
    (root/"memory_host.cc").write_text(code)
    cli.call("ccache", sys.argv[2], "-std=c++20", "-O2", "-c", "memory_host.cc", "-o", "host.o")
    cli.call(sys.argv[2], "host.o", "-o", "memory_host")
    actual = subprocess.check_output([root/"memory_host"], cwd=root)
    assert len(actual) == len(expected)
    for i, body in enumerate(bodies):
        region = slice(i*80, (i+1)*80)
        assert expected[region] == actual[region], body
    print("Memory differential:", len(bodies), "functions")


def check_paths():
    valid = [
        "sub sp,sp,#16\ncbz x0,1f\nstr x0,[sp]\n1: add sp,sp,#16\nret",
        "sub sp,sp,#16\n1: str x0,[sp]\nsub x0,x0,#1\ncbnz x0,1b\nadd sp,sp,#16\nret",
        "cbz x0,1f\nsub sp,sp,#16\nadd sp,sp,#16\nret\n1: ret",
        "b 1f\nsub sp,sp,#16\n1: ret",
        "str x30,[sp,#-16]!\nldr xzr,[sp],#16\nret",
    ]
    invalid = [
        "sub sp,sp,#16\nret",
        "sub sp,sp,#8\nstr x0,[sp]\nadd sp,sp,#8\nret",
        "add sp,sp,#16\nsub sp,sp,#16\nret",
        "stur x1,[sp,#-8]\nret",
        "sub sp,sp,#16\ncbz x0,1f\nadd sp,sp,#16\n1: ret",
        "sub sp,sp,#16\ncbnz x0,.-4\nadd sp,sp,#16\nret",
        "sub sp,sp,#16\ncbz x0,1f\nadd sp,sp,#16\nret\n1: ret",
        "str x0,[x19],#8\nret",
        "ldp x0,x30,[sp]\nret",
        "ldr w19,[x3]\nret",
        "ldr x18,[x3]\nret",
        "str x0,[x30,#-8]!\nret",
        "sub sp,sp,#16\nldp x0,x1,[sp],#32\nret",
    ]
    cli.assemble("paths", "".join(cli.function(f"path{i}",body)
                                     for i, body in enumerate(valid+invalid)))
    rows = cli.export("paths.o", "paths-out", 3)
    assert len(rows) == len(valid)+len(invalid)
    for row, body in zip(rows[:len(valid)], valid):
        assert "source" in row, (row,body)
    for row, body in zip(rows[len(valid):], invalid):
        assert "refused" in row and "source" not in row, (row,body)


if __name__ == "__main__":
    cli.cli = Path(sys.argv[1]).resolve()
    for tool in ("ccache","aarch64-linux-gnu-gcc","aarch64-linux-gnu-ld","qemu-aarch64"):
        if not shutil.which(tool):
            print("missing", tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as work:
        cli.root = Path(work)
        check_paths()
        execute()

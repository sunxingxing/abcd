# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Generate and link all ELF inputs locally. Never load system objects as fixtures."""
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile


def call(*args, code=0):
    result = subprocess.run(args, cwd=root, capture_output=True, text=True)
    if result.returncode != code:
        raise RuntimeError((args, result.returncode, result.stdout, result.stderr))
    return result.stdout


def assemble(name, program, arch="armv8-a"):
    (root / (name + ".S")).write_text(program, encoding="ascii")
    call("ccache", "aarch64-linux-gnu-gcc", "-Wa,-march=" + arch, "-c", name + ".S", "-o", name + ".o")


def function(name, body):
    return f".text\n.global {name}\n.type {name}, %function\n{name}:\n{body}\n.size {name}, .-{name}\n"


def export(path, output, rc=0):
    result = json.loads(call(cli, "d", "--json", path, "-o", output, "--require-complete", code=rc))
    manifest = json.loads((root / output / "manifest.json").read_text())
    assert result["written"] == sum("source" in row for row in manifest["entries"])
    return manifest["entries"]


def check():
    # Only use independently authored instructions and a freestanding exit harness.
    code = function("mix", """add w0,w0,w1
    cbz w0, 1f
    eor w0,w0,#0xff
1:  ret""")
    versions = ["armv8-a"] + [f"armv8.{i}-a" for i in range(1,10)]
    versions += ["armv9-a"] + [f"armv9.{i}-a" for i in range(1,8)]
    for index, arch in enumerate(versions):
        assemble("mix", code, arch)
        name = f"obj{index}"
        [entry] = export("mix.o", name)
        assert entry["offset"] == 0 and entry["symbol"] == "mix"
        current = (root / name / entry["source"]).read_text()
        if index == 0:
            reference = current
        assert current == reference
    print("Base instruction sanity profiles:", len(versions))
    assemble("start", """.text
.global _start
_start:
mov w0, #40
mov w1, #2
bl mix
mov x8, #93
svc #0
""")
    call("aarch64-linux-gnu-ld", "-static", "-o", "app", "start.o", "mix.o")
    assert json.loads(call(cli, "i", "--json", "app"))["machine"] == "arm64"
    [linked] = export("app", "linked")
    assert linked["va"] > 0
    source = (root / "linked" / linked["source"]).read_text()
    assert source == reference
    expected = 42 ^ 255
    call("qemu-aarch64", "app", code=expected)
    harness = """using u32 = unsigned;
struct RegisterState { unsigned long long x0,x1; };
""" + source + """
int main() {
  for (u32 x : {0u,1u,40u,0xffffffffu}) {
    for (u32 y : {0u,1u,2u,0xfffffffeu}) {
      RegisterState s{x,y};
      function_0(s);
      if (s.x0 != (x+y ? ((x+y)^255u) : 0u)) return 1;
    }
  }
  RegisterState s{40,2};
  function_0(s);
  return s.x0;
}
"""
    (root / "check.cc").write_text("#include <initializer_list>\n" + harness)
    call("ccache", sys.argv[2], "-std=c++20", "-c", "check.cc", "-o", "check.o")
    call(sys.argv[2],"check.o","-o","check")
    call(root / "check", code=expected)
    assemble("bad", function("indirect","br x0") + function("unresolved","bl other\nret") +
             function("outside","b .+8") + function("future",".inst 0xffffffff\nret"))
    rows = export("bad.o","negative",3)
    assert [r["refused"] for r in rows] == ["unknown_encoding","unresolved_relocation",
                                           "external_target","unknown_encoding"]
    assert not list((root / "negative").glob("*.pseudo.c"))
    assemble("separate",function("one","add x0,x0,#1\nret") +
             function("two","sub x0,x0,#1\nret").replace(".text\n",'.section .second,"ax"\n'))
    first,second = export("separate.o","sections")
    assert first["section"] != second["section"] and first["offset"] == second["offset"] == 0
    # Independent assembler and ABI checks exercise the actual composition root.
    assemble("returns", function("good","cbz x0,1f\nret\n1: ret") +
             function("bad_link","cbz x0,1f\nret\n1: ret x1") +
             function("bad_alias","cbz x0,1f\nret\n1: mov w19,w1\nret") +
             function("unreachable","b 1f\nmov x30,x1\n1: ret") +
             function("stack","add sp,sp,#16\nret"))
    rows = export("returns.o","returns_output",3)
    assert [r.get("refused") for r in rows] == [
        None, "nonstandard_return", "preserved_register_modified", None, "stack_pointer_operand"]
    assert [r["byte_offset"] for r in rows if "refused" in r] == [8, 8, 0]
    assert rows[0]["instructions"] == 3 and rows[3]["instructions"] == 2
    assemble("fixups", function("adjacent","bl external") + function("after","ret"))
    first, second = export("fixups.o", "adjacent", 3)
    assert first["refused"] == "unresolved_relocation" and "source" in second
    data = (root / "fixups.o").read_bytes()
    section_table = struct.unpack_from("<Q",data,40)[0]
    count = struct.unpack_from("<H",data,60)[0]
    relocation = next(p for p in range(section_table,section_table+64*count,64)
                      if struct.unpack_from("<I",data,p+4)[0]==4)
    where = struct.unpack_from("<Q",data,relocation+24)[0]
    for at, width, key in [(relocation+40,4,"relocation_link"),(where+12,4,"relocation_symbol"),
                           (where,8,"relocation_target")]:
        altered = bytearray(data)
        altered[at:at+width] = b"\xff"*width
        (root/"invalid.o").write_bytes(altered)
        assert json.loads(call(cli,"i","--json","invalid.o",code=1))["error"] == key
    original = (root / "app").read_bytes()
    for offset, replacement in [(4,b"\x01"),(5,b"\x03"),(6,b"\x02"),(7,b"\x09"),(8,b"\x01"),
                                (16,b"\x04"),(20,b"\x02"),(48,b"\x01"),(18,b"\x3e"),(40,b"\xff"*8),(54,b"\x08"),(58,b"\x10")]:
        mutated = bytearray(original)
        mutated[offset:offset+len(replacement)] = replacement
        (root / "broken").write_bytes(mutated)
        assert "error" in json.loads(call(cli,"i","broken","--json",code=1))


if __name__ == "__main__":
    cli = Path(sys.argv[1]).resolve()
    for tool in ("ccache","aarch64-linux-gnu-gcc","aarch64-linux-gnu-ld","qemu-aarch64"):
        if not shutil.which(tool):
            print("missing", tool)
            sys.exit(77)
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        check()

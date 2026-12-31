# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Check that damaged section metadata cannot supply code or linkage facts."""

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile


def check(cli, clang, linker, root):
    (root / "input.s").write_text("""
        .text
        .global framed, bare, marker
        .set marker,0
        .type framed,%function
    framed:
        .cfi_startproc
        add x0,x0,1
        ret
        .cfi_endproc
        .size framed,.-framed
        .type bare,%function
    bare:
        ret
        .size bare,.-bare
    """)
    subprocess.run([clang, "--target=aarch64-linux-gnu", "-c", "input.s", "-o", "input.o"],
                   cwd=root, check=True)
    subprocess.run([linker, "-shared", "--eh-frame-hdr", "input.o", "-o", "input.so"],
                   cwd=root, check=True)
    data = (root / "input.so").read_bytes()

    def get(fmt, pos):
        return struct.unpack_from("<" + fmt, data, pos)[0]

    sections = [get("Q", 40) + i * 64 for i in range(get("H", 60))]
    programs = [get("Q", 32) + i * 56 for i in range(get("H", 56))]
    sym = next(pos for pos in sections if get("I", pos + 4) == 2)
    dynsym = next(pos for pos in sections if get("I", pos + 4) == 11)
    begin = get("Q", dynsym + 24)
    marker = next(pos for pos in range(begin + 24, begin + get("Q", dynsym + 32), 24)
                  if get("H", pos + 6) == 0xfff1)
    frame = next(pos for pos in programs if get("I", pos) == 0x6474e550)
    dynamic = next(pos for pos in programs if get("I", pos) == 2)
    load = next(pos for pos in programs if get("I", pos) == 1)

    def run(name, edits, reason=None):
        image = bytearray(data)
        for fmt, pos, value in edits:
            struct.pack_into("<" + fmt, image, pos, value)
        (root / "edited.so").write_bytes(image)
        result = subprocess.run([cli, "d", "edited.so", "-o", name, "--json"],
                                cwd=root, capture_output=True, text=True)
        if reason:
            assert result.returncode == 1 and reason in result.stdout + result.stderr, result
            return
        assert result.returncode in (0, 3), result
        return json.loads((root / name / "manifest.json").read_text())["entries"]

    assert all("source" in row for row in run("baseline", []))
    for error, edit in [
        ("symbol_section", ("H", marker + 6, len(sections))),
        ("symbol_table", ("Q", sym + 56, 7)),
        ("section_name_table", ("H", 62, sections.index(sym))),
    ]:
        rows = run(error, [edit])
        assert len(rows) == 2 and all("source" not in row for row in rows), rows
        framed, bare = rows
        assert framed["refused"] == error, framed
        assert framed["conditional_reading"]["linkage"] == "unverified"
        assert bare["refused"] == "unverified_function_range" and "conditional_reading" not in bare
        for pos in (frame, dynamic):
            run(error + str(pos), [edit, ("I", pos, 0)], error)
        run(error + "load", [edit, ("Q", load + 48, 3)], "load_alignment")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        check(*sys.argv[1:], Path(directory))

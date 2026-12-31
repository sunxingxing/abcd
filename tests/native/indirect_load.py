# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Verify the origin of an opaque call operand, without binding its value."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile


def verify(cli, clang, linker, setup, expected):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "action.s").write_text(f"""
            .text
            .global action
            .type action,%function
        action:
            stp x29,x30,[sp,#-16]!
            {setup}
            blr x9
            ldp x29,x30,[sp],#16
            ret
            .size action,.-action
        """)
        subprocess.run([clang, "--target=aarch64-linux-gnu", "-c", "action.s"], cwd=root, check=True)
        subprocess.run([linker, "-shared", "action.o", "-o", "action.so"], cwd=root, check=True)
        result = subprocess.run([cli, "d", "action.so", "-o", "out", "--json"], cwd=root,
                                capture_output=True, text=True)
        assert result.returncode in (0, 3), (result.stdout, result.stderr)
        row, = json.loads((root / "out/manifest.json").read_text())["entries"]
        assert "source" not in row
        call = row["call_summary"]["calls"][-1]
        assert call["target_register"] == 9 and call["implementation"] == "unknown"
        text = (root / "out" / row["reading"]["path"]).read_text()
        if expected is None:
            assert "target_load" not in call and "target_from_load_" not in text, (call, text)
            return
        assert call["target_load"] == dict(byte_offset=expected, value_known=False), call
        alias = f"target_from_load_{expected}_at_{call['byte_offset']}"
        assert f"normal_return_of({alias}," in text and text.count(alias) == 2, text
        assert text.count(".load_le") == 1, text


if __name__ == "__main__":
    for instructions, offset in [
        ("ldr x9,[x0,#16]", 4),
        ("ldr x8,[x0,#16]; mov x9,x8", 4),
        ("ldr x9,[x0,x1,lsl #3]; str x2,[x0]", 4),
        ("ldr x9,[x9]; mov x0,x1", 4),
        ("ldr x8,[x0]; mov w9,w8", None),
        ("cbz x1,1f; ldr x9,[x0]; b 2f; 1: ldr x9,[x0]; 2: nop", None),
        ("ldr x9,[x0]; mov x9,x1", None),
        ("ldr x19,[x0]; blr x1; mov x9,x19", None),
    ]:
        verify(*sys.argv[1:], instructions, offset)

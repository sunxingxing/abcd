# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Build fresh AArch64 DSOs. No target emulator or system libraries needed."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile


def check(cli, clang, linker, root, symbol, *, provider="libc.so", version="LIBC",
          weak=False, branch=False, resume=False, bti=False, expect=False):
    def run(*args):
        subprocess.run(args, cwd=root, check=True)

    def assemble(name, body):
        (root / (name + ".s")).write_text(".text\n" + body + "\n")
        run(clang, "--target=aarch64-linux-gnu", "-c", name + ".s", "-o", name + ".o")

    # Even a provider that violates the ABI must not result in a strict claim.
    assemble("provider", f"""
        .global {symbol}
        .type {symbol},%function
    {symbol}:
        ret
        .size {symbol},.-{symbol}
    """)
    (root / "exports").write_text(f"{version} {{ global: {symbol}; }};\n")
    run(linker, "-shared", "provider.o", "-soname", provider,
        "--version-script=exports", "-o", "provider.so")
    assemble("caller", f"""
        .global action
        .type action,%function
        {'.weak ' + symbol if weak else ''}
    action:
        {'.inst 0xd503245f' if bti else ''}
        {'cbnz w0,1f; ret; 1:' if branch else ''}
        bl {symbol}
        {'brk #1' if resume else ''}
        .size action,.-action
    """)
    run(linker, "-shared", "caller.o", "provider.so", "-o", "caller.so")
    result = subprocess.run([cli, "d", "caller.so", "-o", "out", "--json"],
                            cwd=root, capture_output=True, text=True)
    assert result.returncode in (0, 3), (result.stdout, result.stderr)
    output = root / "out"
    row, = json.loads((output / "manifest.json").read_text())["entries"]
    assert "source" not in row
    conditional = row.get("conditional_reading", {})
    assert ("requires_no_normal_return" in conditional) == expect, row
    if bti:
        assert conditional.get("observed_extensions"), row
        assert row["refused"] == "requires_bti", row
        verification = row["semantic_verification"]
        assert verification["feature_disabled"]
        retry = verification["extension_retry"]
        assert not retry["feature_disabled"] and retry["refused"] == "fallthrough_outside"
        assert conditional["fragment"] != expect, row
    if not expect:
        return
    offset = (8 if branch else 0) + (4 if bti else 0)
    if not bti:
        assert row["refused"] == "fallthrough_outside"
        assert row["reading"]["incomplete_before"] == offset + 4
        original = (output / row["reading"]["path"]).read_text()
        assert "incomplete_before" in original
    assert not conditional["fragment"] and not conditional["executable"]
    assert conditional["requires_no_normal_return"] == dict(byte_offset=offset, binding_verified=False)
    text = (output / conditional["path"]).read_text()
    assert "incomplete_before" not in text and text.count("unexpected_normal_return") == 1
    assert text.index("normal_return_of") < text.index("unexpected_normal_return")
    assert ("return_to(" in text) == branch


if __name__ == "__main__":
    for name, options in [
        ("abort", dict(expect=True)),
        ("__stack_chk_fail", dict(branch=True, expect=True)),
        ("abort", dict(bti=True, expect=True)),
        ("__stack_chk_fail", dict(bti=True, branch=True, expect=True)),
        ("abort", dict(bti=True, weak=True)),
        ("exit", dict(branch=True, expect=True)),
        ("abort", dict(provider="other.so")),
        ("abort", dict(version="OTHER")),
        ("abort", dict(weak=True)),
        ("abort", dict(resume=True)),
        ("other", dict(branch=True)),
    ]:
        with tempfile.TemporaryDirectory() as directory:
            check(*sys.argv[1:], Path(directory), name, **options)

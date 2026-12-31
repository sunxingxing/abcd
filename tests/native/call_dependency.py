# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Refusal paths are diagnostic edges, independent of entry publication order."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile


def recover(cli, clang, linker, bodies):
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        assembly = "".join(f".type f{i},%function\nf{i}:\n{body}\n.size f{i},.-f{i}\n"
                           for i, body in enumerate(bodies))
        (root / "input.s").write_text(".text\n" + assembly)
        subprocess.run([clang, "--target=aarch64-linux-gnu", "-c", "input.s", "-o", "input.o"],
                       cwd=root, check=True)
        subprocess.run([linker, "-shared", "input.o", "-o", "input.so"], cwd=root, check=True)
        result = subprocess.run([cli, "d", "input.so", "-o", "out", "--json"],
                                cwd=root, capture_output=True)
        assert result.returncode in (0, 3), result
        return json.loads((root / "out/manifest.json").read_text())["entries"]


def check(*tools):
    rows = recover(*tools, [
        "b f1", "b f2", "bl missing; ret", "b f2", "b f5", "b f4",
        "b f7", "str x1,[x0]; str x2,[x0,#8]; ret",
        "b f9", "add x0,x0,#1; ret", "b f11", "blr x9; ret", "b f13", ".inst 0xd503245f; ret",
        "b f5", ".inst 0xd503233f; blr x9; ret",
    ])
    for entry in rows:
        assert ("callee_dependency" in entry) == (entry.get("refused") == "unproven_callee")
    for i, dest in [(0, 1), (1, 2), (3, 2)]:
        assert rows[i]["callee_dependency"] == dict(
            function=dest, endpoint=2, status="refused", reason="unresolved_call_target")
    for i, dest in [(4, 5), (5, 4), (14, 5)]:
        assert rows[i]["callee_dependency"] == dict(function=dest, status="dependency_cycle")
    assert "source" in rows[7] and rows[6]["callee_dependency"] == dict(
        function=7, endpoint=7, status="source_without_applicable_contract")
    assert all("source" in rows[i] for i in (8, 9))
    assert rows[10]["callee_dependency"]["reason"] == "unproven_register_target"
    assert rows[12]["callee_dependency"]["reason"] == "requires_bti"
    assert "extension_retry" not in rows[13]["semantic_verification"]
    assert rows[15]["refused"] == "requires_pauth", rows[15]
    retry = rows[15]["semantic_verification"]["extension_retry"]
    assert retry["refused"] == "unproven_register_target" and retry["byte_offset"] == 4, retry
    for size in (200, 201, 402, 804):
        for reverse in (True, False):
            calls = [f"b f{i if reverse else i+1}" for i in range(size)]
            stop = 0 if reverse else size
            calls.insert(stop, "bl missing; ret")
            chain = recover(*tools, calls)
            assert len(chain) == size + 1
            assert all(row["callee_dependency"]["endpoint"] == stop
                       for i, row in enumerate(chain) if i != stop)


if __name__ == "__main__":
    check(*sys.argv[1:])

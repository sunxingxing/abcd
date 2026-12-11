# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Check ordered export and artifact identity across independent record workers."""
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

tool, compiler = sys.argv[1:]
env = os.environ.copy()
env.pop("ABCD_DEBUG_ARTIFACTS", None)


def files(root):
    return {p.relative_to(root): p.read_bytes() for p in root.rglob("*") if p.is_file()}


with TemporaryDirectory() as scratch:
    root = Path(scratch)
    inputs = []
    for i in range(24):
        name = f"parallel_{i:02d}"
        source = root / f"{name}.js"
        source.write_text(f"export function value(input) {{ return input + {i}; }}\n")
        inputs.append(f"{source};{name};module;{source.name};workers")
    entries = root / "entries"
    entries.write_text("\n".join(inputs) + "\n")
    abc = root / "batch.abc"
    subprocess.run([compiler, "--module", "--merge-abc", "--extension=js",
                    f"--output={abc}", f"@{entries}"], check=True)
    for mode, options in (("source", []), ("debug", ["--debug-artifacts"])):
        trees = []
        calls = []
        for count in (1, 8):
            out = root / f"{mode}-{count}"
            result = subprocess.run([tool, abc, out, "--workers", str(count), "--performance-summary", *options],
                                    check=True, env=env, capture_output=True, text=True)
            report = json.loads(result.stdout)
            assert report["workers"] == count, report
            performance = report["performance"]
            assert performance["workers"] == count and performance["writer_work_ns"] > 0
            assert performance["source_bytes"] > 0 and performance["peak_output_bytes"] > 0
            calls.append({phase: values["calls"] for phase, values in performance["phases"].items()})
            trees.append(files(out))
        assert trees[0] == trees[1] and calls[0] == calls[1], mode
    release = files(root / "source-1")
    assert len(release) == len(inputs) and all(p.suffix == ".mjs" for p in release)
    manifest = json.loads((root / "debug-8/manifest.json").read_bytes())
    assert len([r for r in manifest["records"] if r.get("source_complete")]) == len(inputs)
    for bad in ("0", "9", "8x", "9999999999999999999999"):
        out = root / f"bad-{bad}"
        result = subprocess.run([tool, abc, out, "--workers", bad], env=env, capture_output=True)
        assert result.returncode and not out.exists(), bad

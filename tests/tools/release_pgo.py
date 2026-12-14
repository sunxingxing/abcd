# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Train the CLI on project-authored fixtures and check the optimized output."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile

FIXTURES = Path(__file__).resolve().parents[1] / "fixtures" / "isa"
CASES = (
    "argument_updates/updates-o0.abc",
    "assigned_optional_calls/calls-default.abc",
    "array_patterns/parameters-O2.abc",
    "async_arguments/arguments-O0.abc",
    "buffered_module_methods/default.abc",
    "captured_loop_bindings/bindings-O0.abc",
    "local_classes/classes-O0.abc",
    "loop_corridors/corridors-O0.abc",
    "guarded_module_writes/writes-default.abc",
    "completion_ports/ports-O0.abc",
)


def run(executable, scratch):
    outputs = {}
    for index, case in enumerate(CASES):
        output = scratch / str(index)
        subprocess.run([executable, "d", FIXTURES / case, "-o", output, "-j", "8", "--debug-artifacts"],
                       check=True, env={**os.environ, "ABCD_CACHE_DIR": "off"},
                       stdout=subprocess.DEVNULL)
        records = json.loads((output / "manifest.json").read_bytes())["records"]
        if not records:
            raise RuntimeError(f"No records for {case}")
        emitted = False
        for record in records:
            source = record.get("source") or record.get("approximate_source")
            if source and (output / source).stat().st_size:
                emitted = True
        if not emitted:
            raise RuntimeError(f"No emitted source for {case}: {records[:1]}")
        outputs[case] = {path.relative_to(output).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
                         for path in output.rglob("*") if path.is_file()}
    return outputs


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("phase", choices=("train", "verify"))
    parser.add_argument("executable", type=Path)
    parser.add_argument("receipt", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(dir=args.receipt.parent) as directory:
        outputs = run(args.executable.resolve(), Path(directory))
    if args.phase == "train":
        args.receipt.write_text(json.dumps(outputs, sort_keys=True), encoding="utf-8")
    elif outputs != json.loads(args.receipt.read_bytes()):
        raise RuntimeError("Optimized output differs from the instrumented build")
    print(f"PGO {args.phase} passed for {len(outputs)} fixtures")


if __name__ == "__main__":
    main()

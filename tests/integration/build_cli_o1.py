# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Run python3 tests/integration/build_cli_o1.py from the repository root."""

import hashlib
import json
from pathlib import Path
import subprocess


def main():
    root = Path("tests/integration/fixtures")
    manifest = json.loads((root / "for_of_cells/manifest.json").read_text())
    compiler = Path(manifest["compiler"])
    if hashlib.sha256(compiler.read_bytes()).hexdigest() != manifest["compiler_sha256"]:
        raise RuntimeError("Unexpected es2abc binary")
    for suite in ("decision_selection_prefix", "logical_coverage", "snapshot_candidates",
                  "indexed_define", "super_read", "language_source"):
        folder = root / suite
        output = folder / "O1"
        output.mkdir(exist_ok=True)
        for baseline in sorted(folder.glob("*.abc")):
            source = baseline.with_suffix(".js")
            subprocess.run([compiler, "--module", "--merge-abc", "--opt-level=1",
                            f"--record-name={source.stem}", f"--source-file={source.name}",
                            f"--output={output / baseline.name}", source], check=True)

    for suite, filename in (
        ("for_in", "loops.js"), ("for_in", "native.js"), ("for_in", "key_break.js"),
        ("guarded_stores", "stores.js"), ("constructor_forwarding", "fields.ts"),
        ("concurrent_async", "functions.js"), ("concurrent_async", "finally.js"),
    ):
        source = root / suite / filename
        output = source.parent / "O1" / source.with_suffix(".abc").name
        output.parent.mkdir(exist_ok=True)
        record = f"{suite}_{source.stem}" if suite == "concurrent_async" else source.stem
        subprocess.run([compiler, "--module", "--merge-abc", "--opt-level=1",
                        f"--record-name={record}", f"--source-file={filename}",
                        f"--output={output}", source], check=True)

    for suite, filename, record in (
        ("member_expression_defaults", "defaults.js", "member_expression_defaults"),
        ("sendable_metadata", "classes.ts", "sendable_classes"),
        ("sendable_metadata", "shared.ts", "shared_module"),
        ("sendable_source", "closed.ts", "sendable_closed"),
        ("sendable_type_reference", "chain.ts", "chain"),
        ("sendable_modules", "cache.ts", None),
        ("sendable_modules", "shared.ts", None),
    ):
        source = root / suite / filename
        output = source.parent / "O1" / source.with_suffix(".abc").name
        output.parent.mkdir(exist_ok=True)
        options = [compiler, "--module", "--merge-abc", "--opt-level=1",
                   f"--extension={source.suffix[1:]}"]
        if record:
            options.append(f"--record-name={record}")
        subprocess.run([*options, f"--output={output}", source], check=True)


if __name__ == "__main__":
    main()

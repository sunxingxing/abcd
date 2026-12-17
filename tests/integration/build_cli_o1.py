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


if __name__ == "__main__":
    main()

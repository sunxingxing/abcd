# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Exercise the public export modes on the same SDK-compiled module."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

tool, compiler = sys.argv[1:]
env = os.environ.copy()
env.pop("ABCD_DEBUG_ARTIFACTS", None)
env["ABCD_CACHE_DIR"] = "off"
request = "@normalized:N&&&@scope/sdk/Index&1.2"
with TemporaryDirectory() as temp:
    root = Path(temp)
    source = root / "sample.js"
    source.write_text(f'''
import {{ alpha }} from "{request}";
import "@normalized:Y&&&libreader.so&";
import "@normalized:N&&&@scope/dual/api&1";
import "@normalized:N&&&@scope/dual/api&2";
import "@normalized:N&feature&bundle&@scope/remote/api&1";
export {{ alpha }};
export * from "@normalized:N&&&@scope/other/api&3";
export const wire = "{request}";
export function load() {{ return import("{request}"); }}
export function choose(specifier) {{ return import(specifier); }}
''')
    abc = root / "sample.abc"
    subprocess.run([compiler, "--module", "--merge-abc", "--record-name=sample",
                    f"--output={abc}", source], check=True)
    release, debug = root / "release", root / "debug"
    for output, options in ((release, []), (debug, ["--debug-artifacts"])):
        report = subprocess.check_output(
            [tool, "decompile", abc, "-o", output, *options, "--workers", "8", "--performance-summary"], env=env)
        result = json.loads(report)
        performance = result["performance"]
        counts = result["counts"]
        selected_records = counts["records"] if options else sum(counts.values())
        assert performance["workers"] == min(8, selected_records)
        assert performance["phases"]["print"]["calls"] == 1
    files = [p for p in release.rglob("*") if p.is_file()]
    assert len(files) == 1 and files[0].suffix == ".mjs", files
    rendered = files[0].read_bytes()
    for fragment in ('from "@scope/sdk/Index"', 'import "libreader.so"',
                     'export * from "@scope/other/api"', 'import("@scope/sdk/Index")',
                     'import "@normalized:N&&&@scope/dual/api&1"',
                     'import "@normalized:N&&&@scope/dual/api&2"',
                     'import "@normalized:N&feature&bundle&@scope/remote/api&1"'):
        assert fragment.encode() in rendered, fragment
    assert rendered.count(request.encode()) == 1  # Ordinary string value.
    records = json.loads((debug / "manifest.json").read_bytes())["records"]
    record, = [r for r in records if r.get("source_complete")]
    assert rendered == (debug / record["source"]).read_bytes()
    metadata = json.loads((debug / record["metadata"]).read_bytes())
    assert request in metadata["module"]["requests"]
    assert 'from "@scope/sdk/Index"' in (debug / record["declarations"]).read_text()
    for key in ("entry_positions", "method_positions"):
        name = Path(record[key])
        assert name.parts[0] == "positions"
        positions = json.loads((debug / name).read_bytes())["positions"]
        assert positions
        assert all(0 <= span["begin"][0] <= span["end"][0] <= len(rendered) for span in positions)
    assert not list((debug / "sources").rglob("*.json"))


    # Record publication prints once even beyond the old buffer boundary.
    for size in (70 * 1024, 1024 * 1024 + 256):
        long_value = "x" * size
        source.write_text(f'export const longValue = "{long_value}";\n')
        subprocess.run([compiler, "--module", "--merge-abc", "--record-name=large",
                        f"--output={abc}", source], check=True)
        large = root / f"large-{size}"
        report = subprocess.check_output(
            [tool, "decompile", abc, "-o", large, "--workers", "8", "--performance-summary"], env=env)
        outcome = json.loads(report)
        assert outcome["counts"]["written"] == 1
        assert outcome["performance"]["phases"]["print"]["calls"] == 1
        assert long_value in (large / "large.mjs").read_text()

    # A field declared in a different method and a real dollar-prefixed
    # binding must both survive name allocation for an optimized closure.
    source.write_text('''
export const $price = "$arg0";
export class Counter {
  constructor() { this.arg0 = 1; this.binding0 = 2; this.local1 = 3; }
  read(input) { return input + this.arg0 + this.binding0; }
  add(input) { return input + 1; }
  capture(input) { return () => input + 1; }
}
''')
    subprocess.run([compiler, "--module", "--merge-abc", "--record-name=names",
                    "--opt-level=2", f"--output={abc}", source], check=True)
    names = root / "names"
    subprocess.run([tool, "d", abc, "-o", names, "-j", "8", "--require-complete"],
                   check=True, env=env)
    text = (names / "names.mjs").read_text()
    assert 'let $price = "$arg0";' in text, text
    assert "this.arg0" in text and "this.binding0" in text, text
    for method in ("read", "add", "capture"):
        parameter = re.search(rf"\b{method}\((\w+)\)", text)
        assert parameter and parameter[1] not in ("arg0", "binding0", "local1"), text
    captured = re.search(r"capture\((\w+)\) \{\s+let (\w+) = \1;", text)
    assert captured and captured[2] not in ("arg0", "binding0", "local1", captured[1]), text
    assert f"return {captured[2]} + 1;" in text, text
    assert not re.search(r"\$(?:local|value|phi|binding)\d+|\bphi\d+\b", text), text

#!/usr/bin/env python3
"""Verify only the published prefix of a module with unsupported private names."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

exporter, directory = sys.argv[1:]
compiler = ("/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/"
            "build-tools/ets-loader/bin/ark/build-mac/bin/es2abc")
directory = Path(directory).resolve()
directory.mkdir(parents=True, exist_ok=True)
prefix = """class Visible {
  value = 2;
  read(a) { return a + this.value; }
}
export const prior = new Visible().read(4);
"""
private_class = """class Hidden {
  #secret = 7;
  read() { return this.#secret; }
}
"""
sources = {
    "closed": prefix + private_class + "export { Hidden as default };\n",
    "crossing": prefix + "let hidden;\nif (globalThis.makeSecret) {\n" +
                private_class + "hidden = Hidden;\n}\nexport { hidden as default };\n",
}
observe = """import {pathToFileURL} from 'node:url';
const module = await import(pathToFileURL(process.argv[1]));
console.log(JSON.stringify({prior: module.prior, keys: Object.keys(module)}));
"""


def observe_module(path):
    result = subprocess.check_output(
        ["node", "--input-type=module", "-e", observe, str(path)],
        text=True, timeout=20,
    )
    return json.loads(result)


with tempfile.TemporaryDirectory(prefix="run-", dir=directory) as temporary:
    work = Path(temporary)
    for name, source in sources.items():
        original = work / f"{name}.mjs"
        original.write_text(source, encoding="utf-8")
        for level in (0, 2):
            abc = work / f"{name}-{level}.abc"
            subprocess.run([
                compiler, "--merge-abc", "--module", "--use-define-semantic",
                f"--opt-level={level}", f"--record-name={name}", f"--output={abc}",
                str(original),
            ], check=True, timeout=30)
            output = work / f"{name}-{level}"
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "1"],
                           check=True, capture_output=True, timeout=30)
            manifest = json.loads((output / "manifest.json").read_text(encoding="utf-8"))
            record, = [row for row in manifest["records"]
                       if row.get("planned_source", "").endswith(f"/{name}.mjs")]
            assert not record["source_complete"] and not record["executable"], record
            assert "source" not in record, record
            if name == "crossing":
                assert record["source_status"] == 3 and "incomplete_source" not in record, record
                continue
            partial = output / record["incomplete_source"]
            contents = partial.read_text(encoding="utf-8")
            assert "INCOMPLETE record" in contents and "unproved private name" in contents.lower(), contents
            assert "class Visible" in contents and "class Hidden" not in contents, contents
            # Compare the retained public behavior only. The private class and
            # its local export have no synthesized declaration or executable body.
            before = observe_module(original)
            after = observe_module(partial)
            assert before["prior"] == after["prior"] == 6, (before, after)
            assert before["keys"] == ["default", "prior"] and after["keys"] == ["prior"], (before, after)

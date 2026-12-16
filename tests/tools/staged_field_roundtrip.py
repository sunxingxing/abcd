#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Staged-field/captured-loop SDK evidence; retain unnormalized per-method differences.

This compares the independent fixture source with engine output, using the
same assembly reader as grouping_bytecode.py. Scope recovery can legitimately
change VM register/environment layout; such differences are recorded, never
counted as bytecode equality. Node/event proofs are separate acceptance layers.
"""
import argparse
import difflib
import importlib.util
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("grouping_bytecode", HERE / "grouping_bytecode.py")
grouping = importlib.util.module_from_spec(spec)
spec.loader.exec_module(grouping)


def methods(text):
    return re.findall(r"(?ms)^\.function .*?^}\n", text)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("engine")
    parser.add_argument("fixtures", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--temporary", action="store_true")
    args = parser.parse_args()
    if args.temporary:
        args.output.mkdir(parents=True, exist_ok=True)
        scratch = tempfile.TemporaryDirectory(dir=args.output)
        args.output = Path(scratch.name)
    else:
        args.output.mkdir(parents=True, exist_ok=False)
    report = {"compiler": {"path": grouping.ES2ABC, "sha256": grouping.sha(grouping.ES2ABC)},
              "disassembler": {"path": grouping.DISASM, "sha256": grouping.sha(grouping.DISASM)},
              "records": []}
    fields = args.fixtures / "literal_field_forests"
    captures = args.fixtures / "captured_this_loop"
    inputs = (("fields", fields, ".O1"), ("capture", captures, "-O1"), ("loop", fields, ".O1"))
    for name, fixture, suffix in ((n, path, s) for n, path, optimized in inputs for s in ("", optimized)):
        folder = args.output / (name + suffix)
        folder.mkdir()
        exported = folder / "export"
        subprocess.run([args.engine, str(fixture / (name + suffix + ".abc")), str(exported),
                        "--workers", "8", "--value-source", "--language-source"], check=True, capture_output=True)
        record, = [r for r in json.loads((exported / "manifest.json").read_text())["records"]
                   if r["source_status"] != 2]
        assert record["source_status"] == 0, record
        emitted = exported / record["source"]
        subprocess.run(["node", "--check", str(emitted)], check=True)
        row = {"fixture": name + suffix, "bytecode": {}}
        for mode in ("default", "O0", "O1"):
            texts = {}
            commands = {}
            for side, source in (("original", fixture / (name + ".js")), ("emitted", emitted)):
                dest = folder / (side + "-" + mode)
                dest.mkdir()
                path = dest / "input.js"
                path.write_text(source.read_text())
                # Same AST adaptation on both sides: the SDK predates JS
                # string-named exports. Only identifier-valued aliases change.
                adaptation = subprocess.run(["node", "--expose-internals", "--input-type=module", "-e", r"""
import {readFileSync,writeFileSync} from 'node:fs';
import {createRequire} from 'node:module';
const acorn=createRequire(import.meta.url)('internal/deps/acorn/acorn/dist/acorn');
const file=process.argv[1];let source=readFileSync(file,'utf8');
const ast=acorn.parse(source,{ecmaVersion:'latest',sourceType:'module'}),edits=[];
for(const n of ast.body)if(n.type==='ExportNamedDeclaration')for(const spec of n.specifiers){
 if(spec.exported.type!=='Literal'||typeof spec.exported.value!=='string')continue;
 const name=spec.exported.value;
 try{const a=acorn.parse(`const x=0;export {x as ${name}};`,{ecmaVersion:'latest',sourceType:'module'});
 if(a.body[1].specifiers[0].exported.type==='Identifier')edits.push([spec.exported.start,spec.exported.end,name]);}catch{}
}
for(const [a,b,text] of edits.sort((a,b)=>b[0]-a[0]))source=source.slice(0,a)+text+source.slice(b);
writeFileSync(file,source);console.log(edits.length);
""", str(path)], check=True, capture_output=True, text=True)
                row.setdefault("export_alias_adaptations", {})[side + "-" + mode] = int(adaptation.stdout)
                abc, pa = dest / "input.abc", dest / "input.pa"
                command = [grouping.ES2ABC, "--module", "--merge-abc",
                           "--record-name=staged_field_" + name, "--source-file=input.js",
                           "--extension=js", "--output=" + str(abc)]
                if mode != "default":
                    command.append("--opt-level=" + mode[1:])
                command.append(str(path))
                commands[side] = command
                assert grouping.run(command, dest / "compile.log") == 0
                assert grouping.run([grouping.DISASM, str(abc), str(pa)], dest / "disasm.log") == 0
                texts[side] = grouping.assembly(pa)
            left, right = methods(texts["original"]), methods(texts["emitted"])
            assert len(left) == len(right) == (3 if name == "fields" else 2 if name == "loop" else 4), (name, mode, len(left), len(right))
            # Function names may differ. Preserve file order and retain all
            # bodies/annotations/metadata, without register or edge normalization.
            rows = []
            for i, (a, b) in enumerate(zip(left, right)):
                # Keep differing compiler-generated method names in the report.
                diff = "".join(difflib.unified_diff(a.splitlines(True), b.splitlines(True),
                                                fromfile="original", tofile="emitted"))
                (folder / f"{mode}-method{i}.diff").write_text(diff)
                rows.append({"original": a.splitlines()[0], "emitted": b.splitlines()[0],
                             "equal": a == b})
            (folder / (mode + ".diff")).write_text("".join(difflib.unified_diff(
                texts["original"].splitlines(True), texts["emitted"].splitlines(True))))
            row["bytecode"][mode] = {"equal": texts["original"] == texts["emitted"],
                                     "methods": rows, "commands": commands}
        report["records"].append(row)
    (args.output / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps({"recompiled": sum(len(r["bytecode"]) for r in report["records"]),
                      "methods_compared": sum(len(v["methods"]) for r in report["records"] for v in r["bytecode"].values()),
                      "identical_records": sum(v["equal"] for r in report["records"] for v in r["bytecode"].values()),
                      "identical_methods": sum(m["equal"] for r in report["records"] for v in r["bytecode"].values() for m in v["methods"])}))


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Real exporter, native class-inner semantics and conservative family gates."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

engine, fixtures, output, compiler = sys.argv[1:]
fixtures, output = Path(fixtures).resolve(), Path(output).resolve()
output.mkdir(parents=True, exist_ok=True)
published = ("self", "outer", "branches", "constructor_throw", "reentry", "accessors",
             "copies", "throwing", "initializer_nested", "member_nested", "member_throwing")
refused = {"outer_tdz": 0}
runner = r'''
import {pathToFileURL} from 'node:url';
globalThis.select = process.argv[2] === 'true';
globalThis.log = [];
if (process.argv[3] === 'setter') Object.defineProperty(Function.prototype, 'x', {
  configurable:true, set(value) { globalThis.log.push('prototype-set:' + this.name); },
  get() { return 'inherited'; }
});
let value;
try {
  const {C} = await import(pathToFileURL(process.argv[1]));
  const descriptor = Object.getOwnPropertyDescriptor(C, 'x');
  value = {self:C.x === C, name:C.name, length:C.length, value:typeof C.x === 'number' ? C.x : C.x instanceof C,
           own:!!descriptor, writable:descriptor?.writable, configurable:descriptor?.configurable,
           enumerable:descriptor?.enumerable};
  if ('value' in C.prototype) {
    const instance = new C(); instance.value = 4;
    value.accessor = [instance.value === C, instance.stored, C.current === C];
  }
  if (typeof C.x === 'function' && C.x !== C) {
    value.callback = [C.x.name, C.x.length, C.x(), C.x()];
  }
} catch(e) { value = {error:e.constructor.name}; }
console.log(JSON.stringify({value,log:globalThis.log}));
'''
with tempfile.TemporaryDirectory(prefix="run-", dir=output) as scratch:
    for name in (*published, *refused):
        destination = Path(scratch) / name
        subprocess.run([engine, str(fixtures / f"{name}.abc"), str(destination),
                        "--value-source", "--language-source"], check=True,
                       capture_output=True, text=True)
        manifest = json.loads((destination / "manifest.json").read_text())
        records = [r for r in manifest["records"] if r.get("source_status") in (0, 3)]
        assert len(records) == 1, (name, records)
        record = records[0]
        if name in published:
            assert record["source_complete"] and record["source_status"] == 0, (name, record)
            printed = destination / record["source"]
            subprocess.run(["node", "--check", str(printed)], check=True)
            original = Path(scratch) / f"{name}.mjs"
            original.write_text((fixtures / f"{name}.js").read_text())
            for select, prototype in (("false","plain"),("true","plain"),("false","setter"),("true","setter")):
                outcomes = [subprocess.run(["node", "--input-type=module", "-e", runner,
                                           str(source), select, prototype], check=True,
                                          capture_output=True, text=True).stdout
                            for source in (original, printed)]
                assert outcomes[0] == outcomes[1], (name, outcomes)
                result = json.loads(outcomes[0])
                if name in ("constructor_throw", "member_throwing", "throwing"):
                    logs = {"constructor_throw": ["constructor"], "member_throwing": ["member-throw"], "throwing": []}
                    assert result == {"value":{"error":"RangeError"},"log":logs[name]}
                elif prototype == "plain":
                    assert result["value"]["name"] == "C"
                    assert result["value"]["value"] == (7 if name == "outer" else name not in ("reentry", "member_nested", "copies", "initializer_nested"))
                    if name in ("reentry", "member_nested", "copies"):
                        assert result["value"]["self"] is True
                    if name == "initializer_nested":
                        assert result["value"]["callback"] == ["", 0, True, True]
                elif name == "outer":
                    assert result["log"] == ["prototype-set:C"] and not result["value"]["own"]
                else:
                    assert not result["log"] and result["value"]["own"]
            print(name, "published, node --check, 4 engine-output differentials", flush=True)
            continue
        failure = record["source_failure"]
        evidence = failure["class_self_initialization"]
        assert failure["causes"] == [{"domain": "abcd::source::ClassSelfError", "value": 5}]
        assert evidence["recovery"]["kind"] == 13
        assert evidence["recovery"]["projection"] == refused[name]
        assert not record["source_complete"] and not record["executable"]
        print(name, "kRecoveryGate", refused[name], flush=True)

    member_source = Path(scratch) / "member_iterator.mjs"
    member_source.write_text((fixtures / "member_iterator.js").read_text())
    member_runner = r'''
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const {Tracker} = await import(pathToFileURL(process.argv[1]));
const log = [];
Tracker.visit(item => log.push(item));
Tracker.beforeLoop(item => log.push(item));
Tracker.inLoop(item => log.push(item));
const fail = new Error('callback');
Tracker.tracked = {
  [Symbol.iterator]() {
    log.push('acquire');
    return {
      next() { log.push('next'); return {value: 11, done: false}; },
      return() { log.push('close'); throw new Error('close'); }
    };
  }
};
assert.throws(() => Tracker.beforeLoop(item => { log.push(item); throw fail; }), error => error === fail);
assert.throws(() => Tracker.inLoop(item => { log.push(item); throw fail; }), error => error === fail);
assert.throws(() => Tracker.visit(item => { log.push(item); throw fail; }), error => error === fail);
assert.deepEqual(log, [7, 9, 'before', 7, 9, 'inside', 14, 'inside', 16,
  'before', 'acquire', 'next', 'inside', 'close', 'acquire', 'next', 11, 'close']);
'''
    for level in (0, 2):
        abc = Path(scratch) / f"member_iterator_O{level}.abc"
        subprocess.run([compiler, "--module", "--merge-abc", f"--opt-level={level}",
                        "--extension=js", "--record-name=member_iterator", f"--output={abc}",
                        str(fixtures / "member_iterator.js")], check=True)
        destination = abc.with_suffix("")
        subprocess.run([engine, str(abc), str(destination), "--value-source", "--language-source"],
                       check=True, capture_output=True, text=True)
        manifest = json.loads((destination / "manifest.json").read_text())
        record, = [r for r in manifest["records"] if r.get("source_status") in (0, 3)]
        assert record["source_complete"], (level, record.get("source_failure") or record.get("source_printing"))
        for source in (member_source, destination / record["source"]):
            subprocess.run(["node", "--input-type=module", "-e", member_runner, str(source)], check=True)
        print(f"member iterator O{level}, forwarded prelude/body and throwing close", flush=True)

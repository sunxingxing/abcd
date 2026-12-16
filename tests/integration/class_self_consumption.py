#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Real exporter, native class-inner semantics and conservative family gates."""
from itertools import product
import json
from pathlib import Path
import subprocess
import sys
import tempfile

engine, fixtures, output, compiler = sys.argv[1:]
fixtures, output = Path(fixtures).resolve(), Path(output).resolve()
output.mkdir(parents=True, exist_ok=True)
published = ("self", "outer", "branches", "constructor_throw", "reentry", "accessors",
             "copies", "throwing", "initializer_nested", "member_nested", "member_throwing",
             "initializer_defaults", "outer_tdz")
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
  const {C, D} = await import(pathToFileURL(process.argv[1]));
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
  if (D) {
    const fault = {};
    value.defaults = [];
    for (const [owner, key] of [[C, 'withBody'], [D, 'signatureOnly']]) {
      const wait = owner.wait;
      let fail = false;
      Object.defineProperty(owner, 'wait', {get() {
        log.push('get wait:' + owner.name);
        if (fail) throw fault;
        return wait;
      }});
      const fn = owner[key];
      value.defaults.push([fn.name, fn.length]);
      const callback = () => { log.push('call callback'); return owner.name; };
      const observe = ([invoke, ...result]) => [invoke(), ...result];
      for (const args of [[], [undefined], [null], [0]])
        value.defaults.push(observe(fn(callback, ...args)));
      fail = true;
      try { fn(callback); }
      catch (error) { value.defaults.push(error === fault); }
    }
  }
} catch(e) { value = {error:e.constructor.name}; }
console.log(JSON.stringify({value,log:globalThis.log}));
'''
with tempfile.TemporaryDirectory(prefix="run-", dir=output) as scratch:
    for name, suffix in product(published, ("", "-O1")):
        destination = Path(scratch) / (name + suffix)
        subprocess.run([engine, str(fixtures / f"{name}{suffix}.abc"), str(destination),
                        "--workers", "8", "--debug-artifacts"], check=True,
                       capture_output=True, text=True)
        manifest = json.loads((destination / "manifest.json").read_text())
        records = [r for r in manifest["records"] if r.get("source_status") in (0, 3)]
        assert len(records) == 1, (name, records)
        record = records[0]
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
            if name == "outer_tdz":
                assert result == {"value": {"error": "ReferenceError"}, "log": []}, result
            elif name in ("constructor_throw", "member_throwing", "throwing"):
                logs = {"constructor_throw": ["constructor"], "member_throwing": ["member-throw"], "throwing": []}
                assert result == {"value":{"error":"RangeError"},"log":logs[name]}
            elif name == "initializer_defaults":
                assert result["value"]["defaults"] == [
                    ["withBody", 1], ["C", 12, 12], ["C", 12, 12], ["C", None, 12], ["C", 0, 12], True,
                    ["signatureOnly", 1], ["D", 24], ["D", 24], ["D", None], ["D", 0], True,
                ], result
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
        print(name + suffix, "published, node --check, 4 engine-output differentials", flush=True)

    # Static initialization retains its effects even when the creator never
    # reads the class value. Capture receiver identity before the field commits.
    result_runner = r'''
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const [file, mode, outcome] = process.argv.slice(1);
const fail = outcome === 'throw';
const fault = {};
const trace = [];
let captured;
globalThis.capture = (read, receiver) => {
  assert.equal(read(), receiver);
  assert.equal(Object.hasOwn(receiver, 'count'), false);
  trace.push('capture');
  captured = read;
  if (fail) throw fault;
  return 7;
};
globalThis.after = () => trace.push('after');
const load = () => import(pathToFileURL(file));
if (mode === 'conditional') {
  const {run} = await load();
  run(false);
  assert.deepEqual(trace.splice(0), ['after']);
  if (fail) assert.throws(() => run(true), error => error === fault);
  else run(true);
} else if (fail) await assert.rejects(load(), error => error === fault);
else {
  const result = await load();
  if (mode === 'retain') assert.equal(result.saved, captured());
  else assert.deepEqual(Object.keys(result), []);
}
assert.equal(captured().name, 'C');
assert.deepEqual(trace, fail ? ['capture'] : ['capture', 'after']);
assert.equal(Object.hasOwn(captured(), 'count'), !fail);
if (!fail) assert.equal(captured().count, 7);
'''
    expression = "class C { static count = globalThis.capture(() => C, this); }"
    class_results = {
        "discard": f"({expression}); globalThis.after();",
        "conditional": f"export function run(enabled) {{ if (enabled) ({expression}); globalThis.after(); }}",
        "retain": f"export const saved = {expression}; globalThis.after();",
    }
    for mode, source in class_results.items():
        original = Path(scratch) / f"class_result_{mode}.mjs"
        original.write_text(source)
        js = original.with_suffix(".js")
        js.write_text(source)
        for api in (18, 24):
            for level in (0, 1, 2):
                name = f"{js.stem}_api{api}_o{level}"
                abc = Path(scratch) / f"{name}.abc"
                subprocess.run([compiler, "--module", "--merge-abc", "--extension=js",
                                f"--target-api-version={api}", f"--opt-level={level}",
                                f"--record-name={name}", f"--output={abc}", js], check=True)
                destination = abc.with_suffix("")
                subprocess.run([engine, abc, destination, "--workers", "8", "--debug-artifacts"],
                               check=True, capture_output=True)
                manifest = json.loads((destination / "manifest.json").read_text())
                record, = [entry for entry in manifest["records"] if entry["source_status"] in (0, 3)]
                assert record["source_complete"], (name, record.get("source_failure"))
                for result in (original, destination / record["source"]):
                    for outcome in ("normal", "throw"):
                        subprocess.run(["node", "--input-type=module", "-e", result_runner,
                                        result, mode, outcome], check=True)
                print(name, "verified class identity, static field order and thrown value", flush=True)

    # Both source forms create an accessor object inside a class-self family.
    # The seed carries no function, while the installed getter has a real edge.
    accessor_fields = {
        "class_self_arrow_descriptor":
            "static holder = (() => ({ get value() { return 3; } }))();",
        "class_self_getter_descriptor":
            "static holder = C.icon; static get icon() { return { get value() { return 3; } }; }",
    }
    accessor_runner = r'''
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const {C} = await import(pathToFileURL(process.argv[1]));
assert(C.x instanceof C);
const descriptor = Object.getOwnPropertyDescriptor(C.holder, 'value');
assert.equal(typeof descriptor.get, 'function');
assert.equal(descriptor.set, undefined);
assert.equal(descriptor.enumerable, true);
assert.equal(descriptor.configurable, true);
assert.equal(C.holder.value, 3);
'''
    for name, fields in accessor_fields.items():
        original = Path(scratch) / f"{name}.mjs"
        original.write_text(f"export class C {{ static x = new C(); {fields} }}\n")
        js = original.with_suffix(".js")
        js.write_text(original.read_text())
        subprocess.run(["node", "--input-type=module", "-e", accessor_runner, str(original)], check=True)
        for level in (0, 1, 2):
            abc = Path(scratch) / f"{name}_O{level}.abc"
            subprocess.run([compiler, "--module", "--merge-abc", f"--opt-level={level}",
                            "--extension=js", f"--record-name={name}", f"--output={abc}", str(js)], check=True)
            destination = abc.with_suffix("")
            subprocess.run([engine, str(abc), str(destination), "--workers", "8", "--debug-artifacts"],
                           check=True, capture_output=True)
            manifest = json.loads((destination / "manifest.json").read_text())
            record, = [entry for entry in manifest["records"] if entry["source_status"] in (0, 3)]
            assert record["source_complete"], (name, level, record.get("source_failure"))
            printed = destination / record["source"]
            subprocess.run(["node", "--input-type=module", "-e", accessor_runner, str(printed)], check=True)
            print(name, f"O{level}", "published with verified accessor descriptor", flush=True)

    # Overload signatures can introduce private own writes before the
    # implementation. Both homes must expose only the final descriptor.
    overload_runner = r'''
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const {C} = await import(pathToFileURL(process.argv[1]));
assert(C.instance instanceof C);
assert.equal(C.instance.owner, C);
const [home, other] = process.argv[2] === 'static' ? [C, C.prototype] : [C.prototype, C];
assert.deepEqual(Object.getOwnPropertyNames(home).filter(k => ['echo', 'after'].includes(k)),
                 ['echo', 'after']);
assert(!Object.hasOwn(other, 'echo'));
const descriptor = Object.getOwnPropertyDescriptor(home, 'echo');
assert.deepEqual([descriptor.writable, descriptor.enumerable, descriptor.configurable],
                 [true, false, true]);
assert.equal(descriptor.value.name, 'echo');
assert.equal(home.echo(7), 7);
assert.equal(home.echo('text'), 'text');
assert.equal(home.after(), C);
'''
    for placement in ("instance", "static"):
        prefix = "static " if placement == "static" else ""
        for count in (1, 2):
            name = f"overloads_{placement}_{count}"
            ts = Path(scratch) / f"{name}.ts"
            signatures = "\n".join(f"  {prefix}echo(value: {kind}): {kind};"
                                   for kind in ("number", "string")[:count])
            ts.write_text(f"""export class C {{
  get owner() {{ return C; }}
{signatures}
  {prefix}echo(value: any) {{ return value; }}
  {prefix}after() {{ return C; }}
  static instance = new C();
}}
""")
            for level in (0, 1, 2):
                abc = Path(scratch) / f"{name}_O{level}.abc"
                subprocess.run([compiler, "--module", "--merge-abc", f"--opt-level={level}",
                                "--extension=ts", "--target-api-version=18", f"--record-name={name}",
                                f"--output={abc}", str(ts)], check=True)
                destination = abc.with_suffix("")
                subprocess.run([engine, str(abc), str(destination), "--workers", "8", "--debug-artifacts"],
                               check=True, capture_output=True)
                manifest = json.loads((destination / "manifest.json").read_text())
                record, = [entry for entry in manifest["records"] if entry["source_status"] in (0, 3)]
                assert record["source_complete"], (name, level, record.get("source_failure"))
                subprocess.run(["node", "--input-type=module", "-e", overload_runner,
                                str(destination / record["source"]), placement], check=True)
                print(name, f"O{level}", "verified overwrite, descriptor and self binding", flush=True)

    numeric_default = Path(scratch) / "parameter_numeric.js"
    numeric_default.write_text("""\
export function scale(delay = 1.5 * 60 * 1000) { return delay; }
export class Timer {
  constructor(limit = 24 * 60 * 60 * 1000) { this.limit = limit; }
  scale(delay = 1.5 * 60 * 1000) { return delay; }
  coerce(value, delay = value * 2) { return delay; }
}
""")
    numeric_original = numeric_default.with_suffix(".mjs")
    numeric_original.write_text(numeric_default.read_text())
    numeric_runner = r'''
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const {scale, Timer} = await import(pathToFileURL(process.argv[1]));
const timer = new Timer();
assert.deepEqual([scale.length, Timer.length, timer.scale.length, timer.coerce.length], [0, 0, 0, 1]);
assert.deepEqual([timer.limit, new Timer(0).limit], [86400000, 0]);
assert.deepEqual([scale(), scale(null), timer.scale(undefined), timer.scale(0)], [90000, null, 90000, 0]);
const log = [];
const failure = new RangeError('conversion');
const operand = {valueOf() { log.push('convert'); throw failure; }};
assert.equal(timer.coerce(operand, 17), 17);
assert.deepEqual(log, []);
assert.equal(timer.coerce({valueOf() { log.push('convert'); return 3; }}), 6);
assert.throws(() => timer.coerce(operand), error => error === failure);
assert.deepEqual(log, ['convert', 'convert']);
assert.throws(() => timer.coerce(3n), TypeError);
assert.throws(() => timer.coerce(Symbol()), TypeError);
'''
    subprocess.run(["node", "--input-type=module", "-e", numeric_runner, str(numeric_original)], check=True)
    for level in (0, 1, 2):
        abc = Path(scratch) / f"parameter_numeric_O{level}.abc"
        subprocess.run([compiler, "--module", "--merge-abc", f"--opt-level={level}",
                        "--extension=js", "--record-name=parameter_numeric", f"--output={abc}",
                        str(numeric_default)], check=True)
        destination = abc.with_suffix("")
        subprocess.run([engine, str(abc), str(destination), "--workers", "8", "--debug-artifacts"],
                       check=True, capture_output=True, text=True)
        manifest = json.loads((destination / "manifest.json").read_text())
        record, = [entry for entry in manifest["records"] if entry["source_status"] in (0, 3)]
        assert record["source_complete"], (level, record.get("source_printing"))
        subprocess.run(["node", "--input-type=module", "-e", numeric_runner,
                        str(destination / record["source"])], check=True)
        print(f"numeric parameter defaults O{level}, value domains and coercion exits", flush=True)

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
    for level in (0, 1, 2):
        abc = Path(scratch) / f"member_iterator_O{level}.abc"
        subprocess.run([compiler, "--module", "--merge-abc", f"--opt-level={level}",
                        "--extension=js", "--record-name=member_iterator", f"--output={abc}",
                        str(fixtures / "member_iterator.js")], check=True)
        destination = abc.with_suffix("")
        subprocess.run([engine, str(abc), str(destination), "--workers", "8", "--debug-artifacts"],
                       check=True, capture_output=True, text=True)
        manifest = json.loads((destination / "manifest.json").read_text())
        record, = [r for r in manifest["records"] if r.get("source_status") in (0, 3)]
        assert record["source_complete"], (level, record.get("source_failure") or record.get("source_printing"))
        for source in (member_source, destination / record["source"]):
            subprocess.run(["node", "--input-type=module", "-e", member_runner, str(source)], check=True)
        print(f"member iterator O{level}, forwarded prelude/body and throwing close", flush=True)

    # The nested body crosses an actual class creation edge. Execute the
    # emitted owner tree alongside the source with the same parent module.
    nested_inputs = {
        "base": """export default class Outer {
          static Builder = class { build() { return new Outer(); } };
        }""",
        "derived": """import Parent from './parent.js';
        export default class Outer extends Parent {
          static Builder = class extends Parent.Builder { build() { return new Outer(); } };
        }""",
        "deep": """export default class Outer {
          static Builder = class {
            nested() { return class Leaf { build() { return new Outer(); } }; }
          };
        }""",
        "distinct": """const other = Symbol('outside');
        export default class Outer {
          static Builder = class {
            build() { return [Outer, other]; }
            read() { const Outer = 3; return Outer; }
          };
        }""",
        "computed": """export default class Outer {
          static Builder = class {
            [Symbol.iterator]() { return Outer; }
            get maker() { return () => new Outer(); }
          };
        }""",
        "siblings": """export default class Outer {
          static First = class { build() { return new Outer(); } };
          static Second = class { build() { return Outer; } };
        }""",
        "independent": """export default class Outer {
          static Builder = class {
            nested() { return class Leaf { value() { return 11; } }; }
          };
          static Second = class { build() { return Outer; } };
        }""",
        "closure": """export default class Outer {
          static make = () => class { build() { return new Outer(); } };
        }""",
        "outer_input": """const outside = Symbol('outside');
        export default class Outer {
          static first = outside;
          static Builder = class { build() { return [Outer, outside]; } };
        }""",
        "outer_before_init": """export default class Outer {
          static first = outside;
          static Builder = class { build() { return [Outer, outside]; } };
        }
        const outside = Symbol('outside');""",
        "nested_static": """export default class Outer {
          static Builder = class {
            static capture = Outer;
            build() { return new Outer(); }
          };
        }""",
        "static_siblings": """export default class Outer {
          static First = class { static x = 1; };
          static Second = class { static y = 2; build() { return Outer; } };
          static both = [Outer.First.x, Outer.Second.y];
        }""",
        "static_order": """export default class Outer {
          static Builder = class {
            static capture = globalThis.visit(Outer, this);
            static getOuter = () => Outer;
            build() { return Outer; }
          };
          static after = globalThis.done(Outer.Builder);
        }""",
        "static_tdz": """export default class Outer {
          static Builder = class {
            static capture = Outer;
            static read = later;
            build() { return Outer; }
          };
        }
        const later = 1;""",
        "static_write": """export default class Outer {
          static Builder = class {
            static capture = Outer;
            static change = () => { Outer = 0; };
            build() { return Outer; }
          };
        }""",
    }
    class_runner = r'''
import {pathToFileURL} from 'node:url';
const [module, mode] = process.argv.slice(1);
globalThis.events = [];
globalThis.throwHeritage = mode === 'throw';
let inner;
globalThis.visit = (outer, receiver) => {
  inner = receiver;
  events.push(['visit', Object.hasOwn(outer, 'Builder')]);
  if (mode === 'fail-inner') throw new RangeError();
  return outer;
};
globalThis.done = builder => {
  events.push(['done', builder === inner, builder.capture === builder.getOuter()]);
  if (mode === 'fail-outer') throw new SyntaxError();
};
try {
  const {default: Outer} = await import(pathToFileURL(module));
  const Builder = Outer.Builder ?? Outer.First ?? Outer.make();
  const object = new Builder();
  const classify = value => value === Outer ? 'outer' : value instanceof Outer ? 'instance' :
    typeof value === 'symbol' ? String(value) : value;
  const value = {outer: Outer.name, builder: Builder.name};
  if ('capture' in Builder) value.capture = Builder.capture === Outer;
  if (Builder.getOuter) value.closure = Builder.getOuter() === Outer;
  if (Builder.change) Builder.change();
  if (Outer.both) value.both = Outer.both;
  if (object.build) {
    const built = object.build();
    value.build = Array.isArray(built) ? built.map(classify) : classify(built);
  }
  if (object.read) value.read = object.read();
  if (object.nested) {
    const Leaf = object.nested();
    const leaf = new Leaf();
    value.nested = [Leaf.name, leaf.build ? classify(leaf.build()) : leaf.value()];
  }
  if (object[Symbol.iterator]) value.iterator = classify(object[Symbol.iterator]());
  if (object.maker) value.maker = classify(object.maker());
  if (Outer.Second) value.second = [Outer.Second.name, classify(new Outer.Second().build())];
  if ('first' in Outer) value.first = classify(Outer.first);
  console.log(JSON.stringify({value, events}));
} catch(error) {
  console.log(JSON.stringify({error: error.name, events}));
}
'''
    dependency = """export default class Parent {
      static get Builder() {
        globalThis.events.push('heritage');
        if (globalThis.throwHeritage) throw new RangeError();
        return class {};
      }
    }"""
    (Path(scratch) / "package.json").write_text('{"type":"module"}')
    (Path(scratch) / "parent.js").write_text(dependency)
    for name, source in nested_inputs.items():
        specimen = Path(scratch) / f"nested_{name}.js"
        specimen.write_text(source)
        original = specimen.with_suffix(".mjs")
        original.write_text(source)
        for level in (0, 1, 2):
            abc = Path(scratch) / f"nested_{name}_O{level}.abc"
            subprocess.run([compiler, "--module", "--merge-abc", f"--opt-level={level}",
                            "--extension=js", f"--record-name=nested_{name}", f"--output={abc}",
                            str(specimen)], check=True)
            destination = abc.with_suffix("")
            subprocess.run([engine, str(abc), str(destination), "--workers", "8", "--debug-artifacts"],
                           check=True, capture_output=True, text=True)
            manifest = json.loads((destination / "manifest.json").read_text())
            record, = [r for r in manifest["records"] if r.get("source_status") in (0, 3)]
            if name != "static_write":
                assert record["source_complete"], (name, level, record)
                printed = destination / record["source"]
                if name == "derived":
                    (printed.parent / "package.json").write_text('{"type":"module"}')
                    (printed.parent / "parent.js").write_text(dependency)
                subprocess.run(["node", "--check", str(printed)], check=True)
                modes = {"derived": ("normal", "throw"),
                         "static_order": ("normal", "fail-inner", "fail-outer")}
                for mode in modes.get(name, ("normal",)):
                    outcomes = [json.loads(subprocess.run(
                        ["node", "--input-type=module", "-e", class_runner, str(path), mode],
                        check=True, capture_output=True, text=True).stdout) for path in (original, printed)]
                    assert outcomes[0] == outcomes[1], (name, level, mode, outcomes)
                    if mode == "throw":
                        assert outcomes[0] == {"error": "RangeError", "events": ["heritage"]}, outcomes
                    elif mode == "fail-inner":
                        assert outcomes[0] == {"error": "RangeError", "events": [["visit", False]]}, outcomes
                    elif mode == "fail-outer":
                        assert outcomes[0] == {"error": "SyntaxError",
                                               "events": [["visit", False], ["done", True, True]]}, outcomes
                    elif name in ("outer_before_init", "static_tdz"):
                        assert outcomes[0] == {"error": "ReferenceError", "events": []}, outcomes
                    else:
                        assert "value" in outcomes[0], outcomes
                print(f"nested class {name} O{level}, published and checked against source", flush=True)
                continue
            evidence = record["source_failure"]["class_self_initialization"]
            assert not record["source_complete"] and not record["executable"], record
            assert evidence["recovery"]["kind"] == 13, evidence
            outcome = json.loads(subprocess.run(
                ["node", "--input-type=module", "-e", class_runner, str(original), "normal"],
                check=True, capture_output=True, text=True).stdout)
            assert outcome == {"error": "TypeError", "events": []}, outcome

    # An instance initializer is a separate body owned by the nested class,
    # even if creating the nested class happens inside static initialization.
    field_runner = r'''
import assert from 'node:assert/strict';
import {pathToFileURL} from 'node:url';
const [file, variant] = process.argv.slice(1);
const events = [], fault = {};
let fail = false, owner, receiver;
globalThis.Base = class { constructor() { events.push('base'); } };
globalThis.field = (outer, instance) => {
  events.push('field');
  assert.equal(outer, owner);
  receiver = instance;
  if (fail) throw fault;
  return outer;
};
const {Holder} = await import(pathToFileURL(file));
owner = Holder;
assert(Holder.current instanceof Holder);
assert.deepEqual(events, []);
const Entry = Holder.Entry;
assert.equal(Entry.name, 'Entry');
if (variant === 'static') assert.equal(Entry.count, 7);
const first = new Entry();
assert.equal(receiver, first);
assert.equal(first.read(), Holder);
assert.throws(() => first.read.call({}), TypeError);
fail = true;
assert.throws(() => new Entry(), error => error === fault);
assert.notEqual(receiver, first);
assert.equal(first.read(), Holder);
assert.deepEqual(events, variant === 'derived' ? ['base', 'field', 'base', 'field'] : ['field', 'field']);
'''
    for variant, heritage, static in (('instance', '', ''), ('static', '', 'static count = 7;'),
                                       ('derived', ' extends globalThis.Base', '')):
        source = f"""export class Holder {{
          static current = new Holder();
          static Entry = class Entry{heritage} {{
            {static}
            #value = globalThis.field(Holder, this);
            read() {{ return this.#value; }}
          }};
        }}"""
        original = Path(scratch) / f"nested_field_{variant}.mjs"
        original.write_text(source)
        specimen = original.with_suffix('.ts')
        specimen.write_text(source)
        for level in (0, 1, 2):
            abc = Path(scratch) / f"nested_field_{variant}_O{level}.abc"
            subprocess.run([compiler, '--module', '--merge-abc', '--extension=ts',
                            '--target-api-version=24', f'--opt-level={level}',
                            f'--output={abc}', str(specimen)], check=True)
            destination = abc.with_suffix('')
            subprocess.run([engine, abc, destination, '--workers', '8', '--debug-artifacts'],
                           check=True, capture_output=True)
            manifest = json.loads((destination / 'manifest.json').read_text())
            record, = [r for r in manifest['records'] if r.get('source_status') != 2]
            assert record['source_complete'] and record.get('source_language') == 'arkts', (variant, level, record)
            emitted = destination / record['source']
            subprocess.run([compiler, '--module', '--merge-abc', '--extension=ts',
                            '--target-api-version=24', f'--opt-level={level}',
                            f'--output={abc.with_suffix(".roundtrip.abc")}', str(emitted)], check=True)
            printed = Path(scratch) / f"nested_field_{variant}_O{level}.mjs"
            printed.write_text(emitted.read_text())
            for path in (original, printed):
                subprocess.run(['node', '--input-type=module', '-e', field_runner, str(path), variant], check=True)

    # Compile class occurrences around the scale boundary. An exhausted
    # thread stack must report a resource refusal and let later records finish.
    inputs = []
    for count in (200, 201):
        deep = "class Leaf { read() { return Outer; } }"
        for _ in range(count - 1):
            deep = "class { next() { return " + deep + "; } }"
        wide = "\n".join(f"static C{i} = class {{ read() {{ return Outer; }} }};" for i in range(count))
        for name, body in ((f"a_depth_{count}", "static Builder = " + deep + ";"),
                           (f"b_width_{count}", wide)):
            specimen = Path(scratch) / f"{name}.js"
            specimen.write_text("export default class Outer {\n" + body + "\n}\n")
            inputs.append(f"{specimen};{name};module;{name}.js;owners")
    file_list = Path(scratch) / "owner-files.txt"
    file_list.write_text("\n".join(inputs) + "\n")
    abc = Path(scratch) / "owner-scale.abc"
    subprocess.run([compiler, "--module", "--merge-abc", "--opt-level=2", "--extension=js",
                    f"--output={abc}", f"@{file_list}"], check=True)
    destination = abc.with_suffix("")
    subprocess.run([engine, str(abc), str(destination), "--workers", "8", "--debug-artifacts"],
                   check=True, capture_output=True, text=True)
    manifest = json.loads((destination / "manifest.json").read_text())
    specimens = {Path(r["planned_source"]).stem: r for r in manifest["records"] if r.get("planned_source")}
    for count in (200, 201):
        narrow = specimens[f"a_depth_{count}"]
        wide = specimens[f"b_width_{count}"]
        assert narrow["entity"] < wide["entity"] and wide["source_complete"], (narrow, wide)
        if not narrow["source_complete"]:
            assert (narrow.get("source_failure", {}).get("class") == "memory_limit"
                    or narrow.get("source_printing", {}).get("kind") == 3), narrow
    print("200/201 nested classes, typed stack refusal with batch continuation", flush=True)

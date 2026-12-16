#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Compare recovered private classes and verify the fallback for unsupported scopes."""
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zlib

exporter, capture_probe, directory = sys.argv[1:]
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
    "field_actions": prefix + private_class.replace("  read()", """  write(value) { this.#secret = value; }
  has(receiver) { return #secret in receiver; }
  suffix() { return this.#secret + "*/"; }
  read()""") + "export { Hidden as default };\n",
    "constructor": prefix + private_class.replace("  read()", """  constructor(input) { this.#secret = input; }
  read()""") + "export { Hidden as default };\n",
    "phase_member": prefix + private_class.replace("return this.#secret;", """try {
    return this.#secret;
  } catch (error) {
    return error.name;
  }""") + "export { Hidden as default };\n",
    "generator": prefix + private_class.replace("  read()", """  *items() { yield this.#secret; }
  read()""") + "export { Hidden as default };\n",
    "effectful_initializer": prefix + private_class.replace("#secret = 7", "#secret = globalThis.makeSecret()") +
                             "export { Hidden as default };\n",
    "initializer_family": prefix + private_class.replace(
        "#secret = 7", "#secret = (() => globalThis.makeSecret())()") + "export { Hidden as default };\n",
    "getter": prefix + private_class.replace("  read()", "  get secret() { return this.#secret; }\n  read()") +
              "export { Hidden as default };\n",
    "getter_only": prefix + private_class.replace("read()", "get secret()") +
                   "export { Hidden as default };\n",
    "accessors": prefix + private_class.replace("  read()", """  get secret() { return this.#secret; }
  set secret(value) { this.#secret = value; }
  read()""") + "export { Hidden as default };\n",
    "dynamic_key": prefix + private_class.replace("read()", "get [globalThis.memberKey]()") +
                   "export { Hidden as default };\n",
    "branched_key": prefix + private_class.replace("read()",
        "get [globalThis.takeLeft ? globalThis.memberKey : globalThis.fallbackKey]()") +
                    "export { Hidden as default };\n",
    "incoming_key": prefix + "const incoming = globalThis.memberKey;\n" +
                    private_class.replace("read()", "get [incoming]()") + "export { Hidden as default };\n",
    "captured_outer": prefix + "const outer = globalThis.memberKey;\n" +
                      private_class.replace("return this.#secret;", "return this.#secret + outer;") +
                      "export { Hidden as default };\n",
    "computed_outer": prefix + "const outer = globalThis.memberKey;\n" +
                       private_class.replace("read() { return this.#secret; }",
                           "get [globalThis.methodKey]() { return this.#secret + outer; }") +
                       "export { Hidden as default };\n",
    "late_capture": prefix + private_class.replace("return this.#secret;", "return this.#secret + outer;") +
                    "const outer = globalThis.memberKey;\nexport { Hidden as default };\n",
    "joined_capture": prefix + """let outer;
if (globalThis.takeLeft) {
  outer = globalThis.memberKey;
  globalThis.usedLeft = true;
} else {
  outer = globalThis.fallbackKey;
  globalThis.usedRight = true;
}
""" + private_class.replace("return this.#secret;", "return this.#secret + outer;") +
                      "export { Hidden as default };\n",
    "signatures": prefix + private_class.replace("  read()", """  static async fetch(value) { return value; }
  defaulted(value = 7) { return value; }
  variadic(...values) { return values.length; }
  "name*/safe"() { return 7; }
  read()""") + "export { Hidden as default };\n",
    "same_receiver": prefix + private_class.replace("read() { return this.#secret; }", """read(test) {
    let receiver;
    if (test) receiver = this; else receiver = this;
    return receiver.#secret;
  }""") + "export { Hidden as default };\n",
    "mixed_receiver": prefix + private_class.replace("read() { return this.#secret; }", """read(test, other) {
    let receiver;
    if (test) receiver = this; else receiver = other;
    return receiver.#secret;
  }""") + "export { Hidden as default };\n",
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


def check_ordinary_observer(abc, output, record, slot, entry):
    image = bytearray(abc.read_bytes())
    # Replace the sole depth-0 private read with an ordinary lexical load.
    # Keep the instruction range, branches, handlers and the input file intact.
    private_read = bytes.fromhex("d80000000000")
    assert image.count(private_read) == 1, abc
    at = image.index(private_read)
    assert 0 <= slot < 16
    image[at:at + len(private_read)] = bytes((0x3c, slot << 4)) + bytes((0xd5,)) * 4
    image[8:12] = zlib.adler32(image[12:]).to_bytes(4, "little")
    changed = abc.with_stem(abc.stem + "-lexical-observer")
    changed.write_bytes(image)
    subprocess.run([capture_probe, str(changed), str(entry), "private-entry-refusal"],
                   check=True, capture_output=True, timeout=30)
    target = output.with_name(output.name + "-lexical-observer")
    subprocess.run([exporter, str(changed), str(target), "--debug-artifacts", "--workers", "8"],
                   check=True, capture_output=True, timeout=30)
    manifest = json.loads((target / "manifest.json").read_text(encoding="utf-8"))
    recovered, = [row for row in manifest["records"] if row["entity"] == record["entity"]]
    contents = (target / recovered["incomplete_source"]).read_text(encoding="utf-8")
    assert "Recovered instance field declarations" not in contents, contents
    assert "Recovered class signatures" not in contents, contents
    assert "Recovered Ark class member bodies" not in contents, contents
    assert observe_module(target / recovered["incomplete_source"]) == {"prior": 6, "keys": ["prior"]}


def compare_recovered_class(original, recovered, variant):
    computed = variant in {"dynamic_key", "branched_key", "incoming_key", "computed_outer"}
    captured = variant in {"captured_outer", "computed_outer", "late_capture", "joined_capture"}
    runner = """import {pathToFileURL} from 'node:url';
const variant = process.argv[2];
const [form, choice] = process.argv.slice(3);
const computed = ['dynamic_key', 'branched_key', 'incoming_key', 'computed_outer'].includes(variant);
const captured = ['captured_outer', 'computed_outer', 'late_capture', 'joined_capture'].includes(variant);
const key = form === 'symbol' ? Symbol.for('chosen') : 'chosen';
const trace = [];
const operand = form === 'object' || form === 'throw' ? {
  [Symbol.toPrimitive](hint) {
    trace.push(hint);
    if (form === 'throw') throw new Error('key conversion failed');
    return key;
  }
} : key;
Object.defineProperties(globalThis, {
  memberKey: {get() { trace.push('left'); return captured ? 19 : operand; }},
  methodKey: {get() { trace.push('key'); return operand; }},
  fallbackKey: {get() { trace.push('right'); return operand; }},
  takeLeft: {get() { trace.push('select'); return choice === 'left'; }},
  makeSecret: {value: variant === 'crossing' && choice === 'right' ? undefined : () => {
    trace.push('initializer');
    return 13;
  }}
});
let Class;
try {
  const module = await import(pathToFileURL(process.argv[1]));
  if (module.prior !== 6) throw new Error('invalid preserved module prefix');
  Class = module.default;
} catch (error) {
  console.log(JSON.stringify([...trace, error.message]));
  process.exit(0);
}
if (variant === 'crossing' && choice === 'right') {
  console.log(JSON.stringify([...trace, Class === undefined]));
  process.exit(0);
}
const own = variant === 'constructor' ? new Class(21) : new Class();
const descriptor = Object.getOwnPropertyDescriptor(Class.prototype, computed ? key : 'secret');
const read = descriptor?.get ?? own.read;
trace.push(read.call(own, true, {}));
try { trace.push(read.call({}, true, own)); } catch (error) { trace.push(error.name); }
if (variant === 'same_receiver' || variant === 'mixed_receiver') {
  trace.push(read.call(own, false, own));
  try { trace.push(read.call(own, false, {})); } catch (error) { trace.push(error.name); }
}
if (variant === 'generator') {
  const iterator = own.items();
  trace.push(iterator.next(), iterator.return(21), iterator.next());
  const wrong = own.items.call({});
  try { wrong.next(); } catch (error) { trace.push(error.name); }
}
if (variant === 'accessors') {
  trace.push(descriptor.get.name, descriptor.set.name, descriptor.set.length);
  own.secret = 11;
  trace.push(own.secret);
  try { descriptor.set.call({}, 2); } catch (error) { trace.push(error.name); }
}
if (variant === 'field_actions') {
  trace.push(own.has(own), own.has({}));
  own.write('*/');
  trace.push(own.read(), own.suffix());
}
if (variant === 'signatures')
  trace.push(await Class.fetch(19), own.defaulted(), own.variadic(1, 2), own['name*/safe']());
if (variant === 'joined_capture') trace.push(globalThis.usedLeft, globalThis.usedRight);
console.log(JSON.stringify(trace));
"""
    forms = ("string", "symbol", "object", "throw") if computed else ("string",)
    choices = ("left", "right") if variant in {"branched_key", "joined_capture", "crossing"} else ("left",)
    for choice in choices:
        for form in forms:
            observations = [subprocess.check_output(["node", "--input-type=module", "-e", runner, str(path),
                                                    variant, form, choice], text=True, timeout=20)
                            for path in (original, recovered)]
            assert observations[0] == observations[1], (variant, form, choice, observations)
            if variant == "initializer_family":
                assert json.loads(observations[0]) == ["initializer", 13, "TypeError"], observations
            if computed:
                trace = ["select"] if variant == "branched_key" else []
                trace += ["left", "key"] if variant == "computed_outer" else [choice]
                if form in {"object", "throw"}:
                    trace.append("string")
                trace += ["key conversion failed"] if form == "throw" else [26 if captured else 7, "TypeError"]
                assert json.loads(observations[0]) == trace, observations


def check_private_initialization_observers(work):
    template = """globalThis.trace.push("module");
class Counter {
  #value = globalThis.initialize();
  STATIC_FIELDS
  static create() { return FACTORY; }
  read() { return this.#value; }
}
PUBLICATION
"""
    definitions = {
        "without_module_store": ("", "new Counter()", "globalThis.result = Counter.create(); export {};"),
        "construct_before_export": ("", "new Counter()", "export const result = new Counter();"),
        "call_before_export": ("", "new Counter()", "export const result = Counter.create();"),
        "public_static": ("static factory = new globalThis.Factory();", "this.factory.create(Counter)",
                          "export const result = Counter.create();"),
        "private_static": ("static #factory = new globalThis.Factory();", "this.#factory.create(Counter)",
                           "export const result = Counter.create();"),
        "private_static_export": ("static #factory = new globalThis.Factory();", "this.#factory.create(Counter)",
                                  "export { Counter };"),
        "private_static_getter": ("static #factory = new globalThis.Factory();", "this.#factory.create(Counter)",
                                  "export const result = Counter.create();"),
        "exposed_initializer": ("static #factory = globalThis.expose(this);", "this.#factory.create(Counter)",
                                "export const result = Counter.create();"),
    }
    runner = """import {pathToFileURL} from 'node:url';
const [target, variant, throws] = process.argv.slice(1);
const trace = (globalThis.trace = []);
const marker = {};
globalThis.initialize = () => {
  trace.push("instance");
  if (throws === "instance") throw marker;
  return 7;
};
globalThis.Factory = class {
  constructor() {
    trace.push("static");
    if (throws === "static") throw marker;
  }
  get create() {
    trace.push("lookup");
    if (throws === "lookup") throw marker;
    return function(type) {
      trace.push(this instanceof globalThis.Factory ? "receiver" : "lost receiver");
      if (throws === "invoke") throw marker;
      return new type();
    };
  }
};
try {
  const api = await import(pathToFileURL(target));
  const value = variant === "private_static_export" ? api.Counter.create() : api.result ?? globalThis.result;
  trace.push(value.read());
  if (variant === "private_static_getter") trace.push(value.doubled);
  const method = value.read;
  try { method.call({}); } catch (e) { trace.push(e.name); }
} catch (e) {
  trace.push(e === marker ? "expected" : e.name + " " + e.message);
}
console.log(JSON.stringify(trace));
"""
    for name, (static, factory, publication) in definitions.items():
        original = work / f"{name}.mjs"
        text = template.replace("STATIC_FIELDS", static).replace("FACTORY", factory)
        text = text.replace("PUBLICATION", publication)
        if name == "private_static_getter":
            text = text.replace("  read()", "  get doubled() { return this.#value * 2; }\n  read()")
        original.write_text(text, encoding="utf-8")
        # The SDK compiles JS source, while Node imports the unchanged source as ESM.
        source = original.with_suffix(".js")
        source.write_bytes(original.read_bytes())
        for level in (0, 1, 2):
            abc = work / f"{name}-observe-O{level}.abc"
            subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                            f"--opt-level={level}", f"--output={abc}", source],
                           check=True, capture_output=True, timeout=30)
            output = work / abc.stem
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                           check=True, capture_output=True, timeout=30)
            manifest = json.loads((output / "manifest.json").read_text(encoding="utf-8"))
            record, = (row for row in manifest["records"] if row["source_status"] != 2)
            if name == "exposed_initializer":
                assert record["source_status"] == 4, record
                continue
            assert record["source_complete"] and record["source_language"] == "arkts", record
            emitted = (output / record["source"]).read_bytes()
            recovered = original.with_name(f"{name}-observe-O{level}-recovered.mjs")
            recovered.write_bytes(emitted)
            for mode in ("none", "static", "lookup", "invoke", "instance") if static else ("none", "instance"):
                values = [json.loads(subprocess.check_output(
                    ["node", "--input-type=module", "-e", runner, str(path), name, mode],
                    text=True, timeout=20)) for path in (original, recovered)]
                expected = ["module"]
                for event in (["static", "lookup", "receiver"] if static else []) + ["instance"]:
                    if event == "receiver" and mode == "invoke":
                        expected.extend([event, "expected"])
                        break
                    expected.append(event)
                    if mode == event:
                        expected.append("expected")
                        break
                else:
                    expected.append(7)
                    if name == "private_static_getter":
                        expected.append(14)
                    expected.append("TypeError")
                assert values[0] == values[1] == expected, (name, level, mode, values, expected)


def require_partial_entry(original):
    # Exercise the fragment route even when the first class is recoverable.
    # A second installation with only a static method needs a distinct proof.
    with original.open("a", encoding="utf-8") as source:
        source.write("\nexport class OtherScope { static #f() { return 1; } static call() { return this.#f(); } }\n")


def check_method_signatures(work):
    variants = {
        "transform": ("#scale(n) { return n * 3; }", "this.#scale(x)", ["arg0"]),
        "forward": ("#bias = 4; #add(n) { return this.#bias + n; }",
                    "this.#add(x)", ["arg0"]),
        "global_read": ("#magnitude(n) { return Math.abs(n); }", "this.#magnitude(x)", ["arg0"]),
        "global_field": ("#limit = 3; #cap(n) { return Math.min(this.#limit, n); }",
                         "this.#cap(x)", ["arg0"]),
        "computed": ("#offset = Math.max(2, 7); #shift(n) { return n - this.#offset; }",
                     "this.#shift(x)", ["arg0"]),
        "combine": ("static #sum(a,b) { return a + b; } #next(n) { return n + 1; }",
                    "Unit.#sum(x, this.#next(x))", ["arg0", "arg0, arg1"]),
    }
    for name, (members, expression, arguments) in variants.items():
        original = work / f"{name}.js"
        original.write_text(f"export class Unit {{ {members} apply(x) {{ return {expression}; }} }}",
                            encoding="utf-8")
        require_partial_entry(original)
        for level in (0, 1, 2):
            abc = work / f"{name}-{level}.abc"
            output = abc.with_suffix("")
            subprocess.run([compiler, "--module", "--merge-abc", "--extension=js", "--target-api-version=18",
                            f"--opt-level={level}", f"--output={abc}", str(original)], check=True, timeout=30)
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                           capture_output=True, check=True, timeout=30)
            manifest = json.loads((output / "manifest.json").read_text(encoding="utf-8"))
            record = manifest["records"][-1]
            text = (output / record["incomplete_source"]).read_text(encoding="utf-8")
            if name != "combine":
                assert "Recovered class signatures for Unit" in text and "apply(arg0);" in text, text
            methods = re.findall(r"  (static )?#method([0-9]+)\(([^)]*)\);", text)
            assert [args for _, _, args in methods] == arguments, text
            assert len({slot for _, slot, _ in methods}) == len(arguments), text
            assert [bool(static) for static, _, _ in methods] == ([False, True] if name == "combine" else [False]), text
            header = "// Recovered Ark class member bodies\n"
            assert header in text, text
            body = "\n".join(line.removeprefix("// ") for line in text.split(header, 1)[1].splitlines())
            key = "#method" + methods[0][1]
            assert key + "(arg0)" in body, text
            declarations = "\n".join(re.findall(r"^  #field.*;$", text, re.MULTILINE))
            # Supply the call site only when the corresponding class
            # installation or field initializer remains unresolved.
            if name == "computed":
                assert not declarations and "this.#field0" in body, text
                # Supply the missing initializer only in the test shell.
                declarations = "#field0 = Math.max(2, 7);"
            call = f"this.{key}(x)"
            if name == "combine":
                other = "#method" + methods[1][1]
                assert f"static {other}(arg0, arg1)" in body, text
                call = f"Unit.{other}(x, {call})"
            if name in ("forward", "global_field"):
                assert "apply(arg0) {" in body, text
                restored = f"class Unit {{ {declarations}\n{body} }}"
            else:
                restored = f"class Unit {{ {declarations}\n{body}\napply(x) {{ return {call}; }} }}"

            def evaluate(source):
                script = source + "\nconsole.log(JSON.stringify([-5, 0, 6].map(x => new Unit().apply(x))))"
                return subprocess.check_output(["node", "--input-type=module", "-e", script],
                                               text=True, timeout=10)

            assert evaluate(original.read_text(encoding="utf-8")) == evaluate(restored), text
            if name == "global_read":
                # Keep the global load, but make its name collide with the
                # class binding. Printing it as an identifier would capture it.
                image = bytearray(abc.read_bytes())
                assert image.count(b"Math") == 1
                image = image.replace(b"Math", b"Unit")
                image[8:12] = zlib.adler32(image[12:]).to_bytes(4, "little")
                changed = abc.with_stem(abc.stem + "-shadowed")
                changed.write_bytes(image)
                target = changed.with_suffix("")
                subprocess.run([exporter, str(changed), str(target), "--debug-artifacts", "--workers", "8"],
                               capture_output=True, check=True, timeout=30)
                records = json.loads((target / "manifest.json").read_text(encoding="utf-8"))["records"]
                partial = (target / records[-1]["incomplete_source"]).read_text(encoding="utf-8")
                assert "Recovered private method signatures" in partial and header not in partial, partial
            if name == "forward":
                # A method load is expected. An ordinary read of the field
                # symbol in that same class must still invalidate the proof.
                image = bytearray(abc.read_bytes())
                field_read = bytes.fromhex("d80000000000")
                assert image.count(field_read) == 1
                at = image.index(field_read)
                image[at:at + len(field_read)] = bytes.fromhex("3c00d5d5d5d5")
                image[8:12] = zlib.adler32(image[12:]).to_bytes(4, "little")
                changed = abc.with_stem(abc.stem + "-observed")
                changed.write_bytes(image)
                target = changed.with_suffix("")
                subprocess.run([exporter, str(changed), str(target), "--debug-artifacts", "--workers", "8"],
                               capture_output=True, check=True, timeout=30)
                records = json.loads((target / "manifest.json").read_text(encoding="utf-8"))["records"]
                partial = (target / records[-1]["incomplete_source"]).read_text(encoding="utf-8")
                assert "Recovered Ark class member bodies" not in partial, partial
                assert "Recovered private method signatures" not in partial, partial
                assert "Recovered class signatures" not in partial, partial



def check_private_calls(work):
    probe = """
const owner = new Unit();
const peer = new Unit();
peer.seed(8);
for (const receiver of [peer, {}]) {
  for (const fail of [false, true]) {
    const trace = [];
    Object.defineProperty(receiver, "value", {configurable: true, get() {
      trace.push("arg");
      if (fail) throw RangeError();
      return 5;
    }});
    try {
      const result = owner.run(receiver);
      trace.push(result instanceof Promise);
      trace.push(await result);
    } catch (e) { trace.push(e.name); }
    console.log(JSON.stringify(trace));
  }
}
"""
    def observe(source):
        return subprocess.check_output(["node", "--input-type=module", "-e", source + probe],
                                       text=True, timeout=10)

    for index, expression in enumerate(("this.#calc(x.value)", "x.#calc(x.value)",
                                        "this.#calc(x.value, x.value, x.value, x.value)",
                                        "(0, this.#calc)(x.value)", "this.#calc.call(x, x.value)",
                                        "await this.#calc(x.value)", "x.#calc(await x.value)",
                                        "await this.#calc(await x.value)",
                                        "this.#calc((() => x.value)())",
                                        "await this.#calc((() => x.value)())")):
        prefix = "async " if "await" in expression else ""
        original = work / f"private_call{index}.js"
        source = f"""export class Unit {{
  #n = 1;
  seed(n) {{ this.#n = n; }}
  #calc(n) {{ return this.#n + n; }}
  {prefix}#read(x) {{ return {expression}; }}
  run(x) {{ return this.#read(x); }}
}}"""
        original.write_text(source, encoding="utf-8")
        expected = observe(source)
        require_partial_entry(original)
        for level in (0, 1, 2):
            abc = work / f"private_call{index}-{level}.abc"
            output = abc.with_suffix("")
            subprocess.run([compiler, "--module", "--merge-abc", "--extension=js", "--target-api-version=18",
                            f"--opt-level={level}", f"--output={abc}", str(original)], check=True, timeout=30)
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                           capture_output=True, check=True, timeout=30)
            record = json.loads((output / "manifest.json").read_text(encoding="utf-8"))["records"][-1]
            text = (output / record["incomplete_source"]).read_text(encoding="utf-8")
            helper = re.findall(r"^// (function invokeWithReceiver.*)$", text, re.MULTILINE)
            header = "// Recovered Ark class member bodies\n"
            assert header in text, text
            body = "\n".join(line[3:] for line in text.split(header, 1)[1].splitlines() if line.startswith("// "))
            keys = re.findall(r"^(?:async )?(#method[0-9]+)\(arg0\) \{", body, re.MULTILINE)
            assert len(keys) == 2 and "." + keys[0] in body, text
            declarations = "\n".join(re.findall(r"^  #field.*;$", text, re.MULTILINE))
            restored = "".join(helper) + f"""
class Unit {{
  {declarations}
  {body}
}}"""
            assert observe(restored) == expected, text
            assert not helper, text
            if index == 0:
                # A method slot alone cannot authorize an instance check.
                # Remove only the check on the callee and keep its load.
                image = bytearray(abc.read_bytes())
                checked = bytes.fromhex("d800000003003c10")
                assert image.count(checked) == 1
                at = image.index(checked)
                image[at:at + 6] = bytes([0xd5]) * 6
                image[8:12] = zlib.adler32(image[12:]).to_bytes(4, "little")
                changed = abc.with_stem(abc.stem + "-unchecked")
                changed.write_bytes(image)
                target = changed.with_suffix("")
                subprocess.run([exporter, str(changed), str(target), "--debug-artifacts", "--workers", "8"],
                               capture_output=True, check=True, timeout=30)
                row = json.loads((target / "manifest.json").read_text(encoding="utf-8"))["records"][-1]
                partial = (target / row["incomplete_source"]).read_text(encoding="utf-8")
                assert f"// {keys[0]}(arg0)" in partial and f"// {keys[1]}(arg0)" not in partial, partial



def check_template_modules(work):
    members = """export class Meter {
  #base = 1;
  #convert(n) { return this.#base + scale * n; }
  run(x) { return this.#convert(x); }
}
"""
    local = "export let scale = 3;\n"
    external = 'import { size as scale } from "./units";\n'
    for name, source in (("local_read", local + members), ("late_read", members + local),
                         ("import_read", external + members)):
        original = work / f"{name}.js"
        original.write_text(source, encoding="utf-8")
        require_partial_entry(original)
        for level in (0, 1, 2):
            abc = work / f"{name}-{level}.abc"
            output = abc.with_suffix("")
            subprocess.run([compiler, "--module", "--merge-abc", "--extension=js", "--target-api-version=18",
                            f"--opt-level={level}", f"--output={abc}", str(original)], check=True, timeout=30)

            def fragment(image, target):
                subprocess.run([exporter, str(image), str(target), "--debug-artifacts", "--workers", "8"],
                               capture_output=True, check=True, timeout=30)
                row = json.loads((target / "manifest.json").read_text(encoding="utf-8"))["records"][-1]
                return (target / row["incomplete_source"]).read_text(encoding="utf-8")

            text = fragment(abc, output)
            header = "// Recovered Ark class member bodies\n"
            assert header in text and "return this.#field0 + scale * arg0;" in text, text
            body = "\n".join(line[3:] for line in text.split(header, 1)[1].splitlines() if line.startswith("// "))
            key, = re.findall(r"^(#method[0-9]+)\(arg0\)", body, re.MULTILINE)
            if name == "import_read":
                assert external.strip() in text, text
                # The only import is slot zero. Retarget its narrow external
                # load to an absent import while preserving the method size.
                image = bytearray(abc.read_bytes())
                load = bytes.fromhex("7e00")
                assert image.count(load) == 1
                image[image.index(load) + 1] = 1
                image[8:12] = zlib.adler32(image[12:]).to_bytes(4, "little")
                changed = abc.with_stem(abc.stem + "-missing")
                changed.write_bytes(image)
                rejected = fragment(changed, changed.with_suffix(""))
                assert "Recovered private method signatures" in rejected, rejected
                assert f"// {key}(arg0) {{" not in rejected and "// run(arg0) {" in rejected, rejected
            else:
                # Exercise a live binding in a class shell. The late declaration
                # belongs to the omitted tail and is supplied by the harness.
                probe = "const m = new Meter(); console.log(m.run(2)); scale = 5; console.log(m.run(2));"
                shell = f"class Meter {{ #field0 = 1; {body} }}"
                restored = shell + local if name == "late_read" else local + shell
                for program in (source, restored):
                    result = subprocess.check_output(["node", "--input-type=module", "-e", program + probe],
                                                     text=True, timeout=10)
                    assert result.splitlines() == ["7", "11"], text


def check_member_bindings(work):
    local = "export let scale = 2;\n"
    external = 'import { scale } from "./other";\n'
    members = """export class Meter {
  #base = 1;
  constructor(x) { this.#base = x * scale; }
  #add(n) { return this.#base + n; }
  read(x) { return this.#add(scale * x); }
  make(x) { const n = this.#base; return () => n + x; }
}
"""
    probe = """
const m = new Meter(3);
const fn = m.make(1);
console.log(m.read(4));
scale = 3;
console.log(m.read(4), fn());
"""
    for name, prefix in (("local", local), ("external", external)):
        original = work / f"member_{name}.js"
        original.write_text(prefix + members, encoding="utf-8")
        require_partial_entry(original)
        for level in (0, 1, 2):
            abc = work / f"member_{name}-{level}.abc"
            output = abc.with_suffix("")
            subprocess.run([compiler, "--module", "--merge-abc", "--extension=js", "--target-api-version=18",
                            f"--opt-level={level}", f"--output={abc}", str(original)], check=True, timeout=30)
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                           capture_output=True, check=True, timeout=30)
            record = json.loads((output / "manifest.json").read_text(encoding="utf-8"))["records"][-1]
            text = (output / record["incomplete_source"]).read_text(encoding="utf-8")
            header = "// Recovered Ark class member bodies\n"
            assert header in text, text
            body = "\n".join(line[3:] for line in text.split(header, 1)[1].splitlines() if line.startswith("// "))
            assert "constructor(arg0) {" in body and "make(arg0) {" in body and "read(arg0) {" in body, text
            if name == "external":
                assert external.strip() in text, text
                # Redirect both method and constructor reads to a missing
                # import. The unrelated closure still has a valid owner.
                image = bytearray(abc.read_bytes())
                load = bytes.fromhex("7e00")
                assert image.count(load) == 2
                image = image.replace(load, bytes.fromhex("7e01"))
                image[8:12] = zlib.adler32(image[12:]).to_bytes(4, "little")
                changed = abc.with_stem(abc.stem + "-missing")
                changed.write_bytes(image)
                target = changed.with_suffix("")
                subprocess.run([exporter, str(changed), str(target), "--debug-artifacts", "--workers", "8"],
                               capture_output=True, check=True, timeout=30)
                altered = json.loads((target / "manifest.json").read_text(encoding="utf-8"))["records"][-1]
                partial = (target / altered["incomplete_source"]).read_text(encoding="utf-8")
                assert "// make(arg0) {" in partial and "// constructor(arg0) {" not in partial, partial
                assert "// read(arg0) {" not in partial, partial
            # Model the live imported binding with the same mutable local cell.
            shell = f"class Meter {{ #field0 = 1; {body} }}"
            for program in (members, shell):
                result = subprocess.check_output(["node", "--input-type=module", "-e", local + program + probe],
                                                 text=True, timeout=10)
                assert result.splitlines() == ["14", "18 7"], text


def check_template_receiver(work):
    probe = """
for (const failure of ["none", "lookup", "call"]) {
  const log = [];
  const unit = new Unit();
  const sink = { get take() {
    log.push(["read", unit.count()]);
    if (failure === "lookup") throw Error(failure);
    return function(...args) {
      log.push(["call", this === sink, unit.count(), ...args]);
      if (failure === "call") throw Error(failure);
      return 23;
    };
  }};
  try { log.push(unit.run(sink, 9)); } catch (e) { log.push(e.message); }
  console.log(JSON.stringify([log, unit.count()]));
}
"""

    def observe(source):
        return subprocess.check_output(["node", "--input-type=module", "-e", source + probe],
                                       text=True, timeout=10)

    for index, args in enumerate(("this.#index++", "x, this.#index++", "x")):
        original = work / f"receiver{index}.js"
        source = f"""export class Unit {{
  #sink = null;
  #index = 1;
  #put(x) {{ return this.#sink.take({args}); }}
  count() {{ return this.#index; }}
  run(sink, x) {{ this.#sink = sink; return this.#put(x); }}
}}"""
        original.write_text(source, encoding="utf-8")
        expected = observe(source)
        partial = work / f"partial_receiver{index}.js"
        partial.write_text(source, encoding="utf-8")
        require_partial_entry(partial)
        for level in (0, 1, 2):
            def export(path):
                abc = work / f"{path.stem}-{level}.abc"
                output = abc.with_suffix("")
                subprocess.run([compiler, "--module", "--merge-abc", "--extension=js", "--target-api-version=18",
                                f"--opt-level={level}", f"--output={abc}", str(path)], check=True, timeout=30)
                subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                               capture_output=True, check=True, timeout=30)
                record = json.loads((output / "manifest.json").read_text(encoding="utf-8"))["records"][-1]
                return output, record

            output, record = export(original)
            projected = args != "x"
            assert record["source_status"] == (5 if projected else 0), record
            native = (output / record["approximate_source" if projected else "source"]).read_text(encoding="utf-8")
            assert ("APPROXIMATE: saved receiver" in native) == projected, native
            assert observe(native) == expected, native
            output, record = export(partial)
            text = (output / record["incomplete_source"]).read_text(encoding="utf-8")
            helper = re.findall(r"^// (function invokeWithReceiver.*)$", text, re.MULTILINE)
            assert len(helper) == int(args != "x"), text
            assert bool(helper) == ("APPROXIMATE: saved receiver" in text), text
            header = "// Recovered Ark class member bodies\n"
            assert header in text, text
            body = "\n".join(line.removeprefix("// ") for line in text.split(header, 1)[1].splitlines())
            key, = re.findall(r"^(#method[0-9]+)\(arg0\)", body, re.MULTILINE)
            declarations = "\n".join(re.findall(r"^  #field.*;$", text, re.MULTILINE))
            restored = "".join(helper) + f"""
class Unit {{
  {declarations}
  {body}
}}"""
            assert observe(restored) == expected, text


def check_template_captures(work):
    variants = {
        "outer_value": "const scale = globalThis.scale;",
        "outer_namespace": 'import * as scale from "./ref";',
        "async_outer": "const scale = globalThis.scale;",
        "async_copy": "const scale = globalThis.scale;",
        "async_write": "let scale = globalThis.scale;",
        "outer_join": "let scale; if (globalThis.flag) scale = globalThis.a; else scale = globalThis.b;",
    }
    for name, prefix_source in variants.items():
        original = work / f"{name}.js"
        method = "  #shift(n) { return n + scale.value; }"
        if name == "async_outer":
            method = "  async #shift(n) { return await n + scale.value; }"
        if name == "async_copy":
            method = "  async #shift(n) { const r = await n; const s = scale; return r + s.value; }"
        if name == "async_write":
            method = "  async #shift(n) { scale = await n; return scale.value; }"
        original.write_text(prefix_source + """
export class Gauge {
""" + method + """
  run(x) { return this.#shift(x); }
}
""", encoding="utf-8")
        require_partial_entry(original)
        for level in (0, 1, 2):
            abc = work / f"{name}-{level}.abc"
            output = abc.with_suffix("")
            subprocess.run([compiler, "--module", "--merge-abc", "--extension=js", "--target-api-version=18",
                            f"--opt-level={level}", f"--output={abc}", str(original)], check=True, timeout=30)
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                           capture_output=True, check=True, timeout=30)
            record = json.loads((output / "manifest.json").read_text(encoding="utf-8"))["records"][-1]
            text = (output / record["incomplete_source"]).read_text(encoding="utf-8")
            assert "Recovered private method signatures" in text, text
            if name in ("outer_join", "async_write"):
                assert "Recovered Ark class member bodies" not in text, text
                continue
            binding, = re.findall(r"source binding (\w+)\)", text)
            source = "scale" if name == "outer_namespace" else "globalThis.scale"
            assert f"let {binding} = {source};" in text, text
            if name in ("async_outer", "async_copy"):
                section = text.split("// Recovered Ark class member bodies\n", 1)[-1]
                body = "\n".join(line[3:] for line in section.splitlines() if line.startswith("// "))
                key, = re.findall(r"^async (#method[0-9]+)\(", body, re.MULTILINE)
                assert "await arg0" in body and binding in body, text
                shell = f"let {binding} = globalThis.scale; class Gauge {{ {body} run(n) {{ return this.{key}(n); }} }}"
                probe = """
const g = new Gauge();
const pending = g.run(3);
globalThis.scale.value = 8;
console.log(await pending);
try { await g.run(Promise.reject(new RangeError())); } catch (error) { console.log(error.name); }
"""
                for program in (original.read_text(encoding="utf-8"), shell):
                    result = subprocess.check_output(["node", "--input-type=module", "-e",
                        "globalThis.scale = {value: 2};\n" + program + probe], text=True, timeout=10)
                    assert result.splitlines() == ["11", "RangeError"], text
                continue
            assert f"return arg0 + {binding}.value;" in text, text
            assert re.search(r"// #method[0-9]+\(arg0\) \{", text), text


def check_template_children(work):
    cases = {
        "copy": "const n = this.#n; return () => n + x;",
        "alias": "const n = this.#n; const f = () => x + n; return f;",
        "write": "let n; const put = () => { n = x; }; put(); this.#n = n; return n;",
        "nested": "return () => this.#n + x;",
        "deeper": "return () => { const n = x + 1; return () => this.#n + n; };",
    }
    for name, statements in cases.items():
        original = work / f"child_{name}.js"
        original.write_text(f"""export class Box {{
  #n = 4;
  #apply(x) {{ {statements} }}
  run(x) {{ return this.#apply(x); }}
  read() {{ return this.#n; }}
}}""", encoding="utf-8")
        require_partial_entry(original)
        for level in (0, 1, 2):
            abc = work / f"child_{name}-{level}.abc"
            output = abc.with_suffix("")
            subprocess.run([compiler, "--module", "--merge-abc", "--extension=js", "--target-api-version=18",
                            f"--opt-level={level}", f"--output={abc}", str(original)], check=True, timeout=30)
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                           capture_output=True, check=True, timeout=30)
            record = json.loads((output / "manifest.json").read_text(encoding="utf-8"))["records"][-1]
            text = (output / record["incomplete_source"]).read_text(encoding="utf-8")
            header = "// Recovered Ark class member bodies\n"
            assert header in text, text
            body = "\n".join(line[3:] for line in text.split(header, 1)[1].splitlines() if line.startswith("// "))
            key, = re.findall(r"^(#method[0-9]+)\(", body, re.MULTILINE)
            shell = f"""class Box {{
  #field0 = 4;
  {body}
}}"""
            probe = """
const box = new Box();
const first = box.run(5);
const second = box.run(8);
const read = v => typeof v === "function" ? read(v()) : v;
console.log(JSON.stringify([read(first), read(second), box.read()]));
"""
            def observe(program):
                return subprocess.check_output(["node", "--input-type=module", "-e", program + probe],
                                               text=True, timeout=10)
            assert observe(shell) == observe(original.read_text(encoding="utf-8")), text
            if name == "nested" and level == 0:
                # LDPRIVATEPROPERTY in the child originally crosses one
                # local frame. A different depth cannot borrow its owner.
                image = bytearray(abc.read_bytes())
                child_read = bytes.fromhex("d80001000000")
                assert image.count(child_read) == 1
                image[image.index(child_read) + 2] = 2
                image[8:12] = zlib.adler32(image[12:]).to_bytes(4, "little")
                changed = abc.with_stem(abc.stem + "-depth")
                changed.write_bytes(image)
                target = changed.with_suffix("")
                subprocess.run([exporter, str(changed), str(target), "--debug-artifacts", "--workers", "8"],
                               capture_output=True, check=True, timeout=30)
                altered = json.loads((target / "manifest.json").read_text(encoding="utf-8"))["records"][-1]
                partial = (target / altered["incomplete_source"]).read_text(encoding="utf-8")
                assert "Recovered private method signatures" in partial, partial
                assert f"// {key}(arg0) {{" not in partial and "// read() {" in partial, partial


def check_private_strings(work):
    values = ["", 'a"b\\c\n雪📐*/end*/']
    for index, value in enumerate(values):
        literal = json.dumps(value, ensure_ascii=False)
        original = work / f"field_text{index}.js"
        original.write_text(f"""export class Item {{
  #pending;
  #label = {literal};
  #other = {literal};
  #pair() {{ return [this.#pending, this.#label, this.#other]; }}
  read() {{ return this.#pair(); }}
}}""", encoding="utf-8")
        require_partial_entry(original)
        for level in (0, 1, 2):
            abc = work / f"field_text{index}-{level}.abc"
            output = abc.with_suffix("")
            subprocess.run([compiler, "--module", "--merge-abc", "--extension=js", "--target-api-version=18",
                            f"--opt-level={level}", f"--output={abc}", str(original)], check=True, timeout=30)
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                           capture_output=True, check=True, timeout=30)
            record = json.loads((output / "manifest.json").read_text(encoding="utf-8"))["records"][-1]
            text = (output / record["incomplete_source"]).read_text(encoding="utf-8")
            declarations = re.findall(r"^  #field.*;$", text, re.MULTILINE)
            assert len(declarations) == 3 and declarations[0] == "  #field0;", text
            assert all("*/" not in line for line in declarations), text
            subprocess.run(["node", "--check", "--input-type=module"], input=text,
                           text=True, check=True, timeout=10)
            shell = "class Item {\n" + "\n".join(declarations) + """
  read() { return [this.#field0, this.#field1, this.#field2]; }
}"""
            for program in (original.read_text(encoding="utf-8"), shell):
                result = subprocess.check_output(["node", "--input-type=module", "-e",
                    program + "\nconsole.log(JSON.stringify(new Item().read()));"], text=True, timeout=10)
                assert json.loads(result) == [None, value, value], text


def check_private_capture_slots(work):
    original = work / "capture.mjs"
    original.write_text("""export function writer() {
  let outer = 2;
  class Writer {
    #set() { outer = 3; return outer; }
    call() { return this.#set(); }
  }
  return new Writer();
}
""", encoding="utf-8")
    for level in (0, 1, 2):
        abc = work / f"capture-{level}.abc"
        output = work / f"capture-{level}"
        subprocess.run([compiler, "--merge-abc", "--module", f"--opt-level={level}",
                        "--record-name=capture", f"--output={abc}", str(original)],
                       check=True, timeout=30)
        subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                       check=True, capture_output=True, timeout=30)
        entity, = [method["entity"] for record in (output / "records").glob("*.record.json")
                   for method in json.loads(record.read_text(encoding="utf-8"))["methods"]
                   if method["encoded_name"].endswith("#writer")]

        def probe(path):
            row, = subprocess.check_output([capture_probe, str(path), str(entity), "private-captures"],
                                           text=True, timeout=30).splitlines()
            return row.split()[1:]

        assert probe(abc) == ["0", "1", "2"]
        image = bytearray(abc.read_bytes())
        # Both SDK layouts encode STLEXVAR depth 1, slot 0 followed by
        # LDLEXVAR from the same cell. Retarget only the store to the class.
        store_and_load = bytes.fromhex("3d013c01")
        assert image.count(store_and_load) == 1
        image[image.index(store_and_load) + 1] = 0
        image[8:12] = zlib.adler32(image[12:]).to_bytes(4, "little")
        changed = work / f"capture-private-write-{level}.abc"
        changed.write_bytes(image)
        assert probe(changed) == ["1", "2"]


def check_method_installations(work):
    variants = ["this.#add(x)", "this.#add(x) + this.#add(x)", "() => this.#add(x)",
                "() => () => this.#add(x)", "() => this.#add(this.#n)", "this.#add(x * 2)"]
    for index, call in enumerate(variants):
        # The inner template has no private accesses of its own.
        chained = index == 5
        members = ("#inc(x) { return x + 1; } #add(x) { return this.#n + this.#inc(x); }"
                   if chained else "#add(x) { return this.#n + x; }")
        original = work / f"method_install{index}.js"
        original.write_text(f"""export class Counter {{
  #n = 2;
  {members}
  run(x) {{ return {call}; }}
}}""", encoding="utf-8")
        for level in (0, 1, 2):
            abc = work / f"method_install{index}-{level}.abc"
            output = abc.with_suffix("")
            subprocess.run([compiler, "--module", "--merge-abc", "--extension=js", "--target-api-version=18",
                            f"--opt-level={level}", f"--output={abc}", str(original)], check=True, timeout=30)
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                           check=True, capture_output=True, timeout=30)
            entry, = [method["entity"] for record in (output / "records").glob("*.record.json")
                      for method in json.loads(record.read_text(encoding="utf-8"))["methods"]
                      if method["encoded_name"] == "func_main_0"]
            witness = subprocess.check_output([capture_probe, str(abc), str(entry), "private-installation-values"],
                                              text=True, timeout=30)
            assert witness.endswith("; 1 private installations in the full entry\n"), witness

            manifest = json.loads((output / "manifest.json").read_text(encoding="utf-8"))
            record = manifest["records"][-1]
            assert record["source_status"] == 0 and record["source_language"] == "arkts", record
            restored = (output / record["source"]).read_text(encoding="utf-8")
            assert "run(arg0) {" in restored and "this.#method" in restored, restored
            native = subprocess.check_output([capture_probe, str(abc), str(entry), "private-field-class"],
                                             text=True, timeout=30)

            def evaluate(source):
                script = source + """
const result = new Counter().run(5);
const read = value => typeof value === "function" ? [read(value()), read(value())] : value;
console.log(read(result));
"""
                return subprocess.check_output(["node", "--input-type=module", "-e", script],
                                               text=True, timeout=10)

            expected = evaluate(original.read_text(encoding="utf-8"))
            assert evaluate(restored) == expected, restored
            assert evaluate(f"const Counter = {native};") == expected, native

            if level == 0 and not chained:
                # Keep the lexical read. A missing check or a read of an
                # ordinary field cannot authorize a method load, even if
                # another occurrence of the same slot was checked.
                depth = int(index >= 2)
                checked = bytes((0xd8, 0, depth, 0, 2, 0, 0x3c, 0x10 + depth))
                for label, replacement in (("raw", bytes([0xd5]) * 6), ("field", checked[:4] + bytes(2))):
                    image = bytearray(abc.read_bytes())
                    assert image.count(checked) == 1
                    at = image.index(checked)
                    image[at:at + 6] = replacement
                    image[8:12] = zlib.adler32(image[12:]).to_bytes(4, "little")
                    changed = abc.with_stem(abc.stem + "-" + label)
                    changed.write_bytes(image)
                    subprocess.run([capture_probe, str(changed), str(entry), "private-entry-refusal"],
                                   check=True, timeout=30)


def check_entry_installations(work):
    original = work / "two_private_classes.mjs"
    original.write_text(prefix + private_class + """
class Other {
  #second = 11;
  read() { return this.#second; }
}
export { Hidden, Other };
""", encoding="utf-8")
    for level in (0, 1, 2):
        abc = work / f"two-private-classes-{level}.abc"
        output = work / f"two-private-classes-{level}"
        subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                        f"--opt-level={level}", "--record-name=two_private_classes",
                        f"--output={abc}", str(original)], check=True, timeout=30)
        subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                       check=True, capture_output=True, timeout=30)
        entry, = [method["entity"] for record in (output / "records").glob("*.record.json")
                  for method in json.loads(record.read_text(encoding="utf-8"))["methods"]
                  if method["encoded_name"] == "func_main_0"]
        witness = subprocess.check_output([capture_probe, str(abc), str(entry), "private-installation-values"],
                                          text=True, timeout=30)
        assert witness.endswith("; 2 private installations in the full entry\n"), witness


def check_native_private_fields(work):
    original = work / "native_private_fields.mjs"
    original.write_text('''export class Hidden {
  #secret = 7;
  #unset;
  #fromCall = globalThis.makePrivateValue();
  snapshot = [this.#secret, this.#unset, #unset in this, this.#fromCall.name];
  native = globalThis.makePublicValue();
}
''', encoding="utf-8")
    runner = '''import {pathToFileURL} from 'node:url';
const trace = [];
globalThis.makePrivateValue = () => {
  trace.push('private');
  if (process.argv[2] === 'throw') throw new Error('private initializer failed');
  return function expectedName() {};
};
globalThis.makePublicValue = () => { trace.push('public'); return 23; };
const {Hidden} = await import(pathToFileURL(process.argv[1]));
try {
  const value = new Hidden();
  trace.push(value.snapshot, value.native, Reflect.ownKeys(value));
} catch (error) {
  trace.push(error.message);
}
console.log(JSON.stringify(trace));
'''
    for level in (0, 1, 2):
        abc = work / f"native-private-fields-{level}.abc"
        output = work / f"native-private-fields-{level}"
        subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                        f"--opt-level={level}", "--record-name=native_private_fields",
                        f"--output={abc}", str(original)], check=True, timeout=30)
        subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                       check=True, capture_output=True, timeout=30)
        entry, = [method["entity"] for record in (output / "records").glob("*.record.json")
                  for method in json.loads(record.read_text(encoding="utf-8"))["methods"]
                  if method["encoded_name"] == "func_main_0"]
        result = subprocess.run([capture_probe, str(abc), str(entry), "private-field-class"],
                                capture_output=True, text=True, timeout=30)
        assert result.returncode == 0, result.stderr
        native = result.stdout.strip()
        assert re.search(r"#field\d+;", native), native
        assert re.search(r"this\.#field\d+", native), native
        restored = work / f"native-private-fields-out-{level}.mjs"
        restored.write_text(f"export const Hidden = {native};\n", encoding="utf-8")
        subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                        f"--opt-level={level}", "--record-name=native_private_fields",
                        f"--output={restored.with_suffix('.abc')}", str(restored)], check=True, timeout=30)
        for mode, expected in (
            ("normal", ["private", "public", [7, None, True, "expectedName"], 23, ["snapshot", "native"]]),
            ("throw", ["private", "private initializer failed"]),
        ):
            for module in (original, restored):
                trace = subprocess.check_output(
                    ["node", "--input-type=module", "-e", runner, str(module), mode],
                    text=True, timeout=20)
                assert json.loads(trace) == expected, (module, trace)


def check_private_member_family(work):
    original = work / "private_member_family.mjs"
    original.write_text('''export class Hidden {
  #value = 7;
  constructor(value) { this.#value = value; }
  read() { return this.#value; }
  has(receiver) { return #value in receiver; }
  guarded(receiver) {
    try { return receiver.#value; }
    catch (error) { return error.name; }
  }
}
''', encoding="utf-8")
    runner = """import {pathToFileURL} from 'node:url';
const {Hidden} = await import(pathToFileURL(process.argv[1]));
const left = new Hidden(17);
const right = new Hidden(29);
console.log(JSON.stringify([
  left.read(), left.has(left), left.has({}), left.guarded(right), left.guarded({})
]));
"""
    for level in (0, 1, 2):
        abc = work / f"private-member-family-{level}.abc"
        output = work / f"private-member-family-{level}"
        subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                        f"--opt-level={level}", "--record-name=private_member_family",
                        f"--output={abc}", str(original)], check=True, timeout=30)
        subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                       check=True, capture_output=True, timeout=30)
        entry, = [method["entity"] for record in (output / "records").glob("*.record.json")
                  for method in json.loads(record.read_text(encoding="utf-8"))["methods"]
                  if method["encoded_name"] == "func_main_0"]
        result = subprocess.run([capture_probe, str(abc), str(entry), "private-field-members"],
                                capture_output=True, text=True, timeout=30)
        assert result.returncode == 0, result.stderr
        assert set(result.stdout.splitlines()) == {
            "constructor normal 0 1 0", "read normal 1 0 0",
            "has normal 0 0 1", "guarded phased 1 0 0",
        }, result.stdout
        printed = subprocess.run([capture_probe, str(abc), str(entry), "private-field-class"],
                                 capture_output=True, text=True, timeout=30)
        assert printed.returncode == 0, printed.stderr
        restored = work / f"private-member-family-out-{level}.mjs"
        restored.write_text(f"export const Hidden = {printed.stdout.strip()};\n", encoding="utf-8")
        subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                        f"--opt-level={level}", "--record-name=private_member_family",
                        f"--output={restored.with_suffix('.abc')}", str(restored)], check=True, timeout=30)
        for path in (original, restored):
            observed = subprocess.check_output(
                ["node", "--input-type=module", "-e", runner, str(path)], text=True, timeout=20)
            assert json.loads(observed) == [17, True, False, 29, "TypeError"], (path, observed)


def check_private_iteration(work):
    original = work / "private_iteration.mjs"
    original.write_text("""export class Counter {
  #value = 7;
  current() { return this.#value; }
  before(iterable, receiver) {
    const value = receiver.#value;
    for (const item of iterable) { if (item) return value; }
    return 0;
  }
  read(iterable, receiver) {
    for (const item of iterable) { if (item) return receiver.#value; }
    return 0;
  }
  after(iterable, receiver) {
    for (const item of iterable) { if (item) break; }
    return receiver.#value;
  }
  write(iterable, receiver) {
    for (const item of iterable) { if (item) { receiver.#value = item; break; } }
    return receiver.#value;
  }
  has(iterable) {
    for (const item of iterable) { if (#value in item) return true; }
    return false;
  }
  async resume(iterable, receiver, gate) {
    for (const item of iterable) { if (await gate(item)) return receiver.#value; }
    return 0;
  }
}
""", encoding="utf-8")
    runner = """import {pathToFileURL} from 'node:url';
const {Counter} = await import(pathToFileURL(process.argv[1]));
const traces = [];
for (const method of ['before', 'read', 'after', 'write', 'has', 'resume']) {
  const modes = ['normal', 'exhausted', 'getter', 'call', 'primitive', 'unguarded', 'body-and-close'];
  if (method === 'resume') modes.push('rejected');
  for (const mode of modes) {
    const value = new Counter();
    const events = [];
    const closeError = {};
    const rejection = {};
    const unguarded = mode === 'unguarded' || mode === 'body-and-close';
    const first = method === 'has' ? {} : 0;
    const second = method === 'has' ? (unguarded ? 1 : value) : 29;
    let step = 0;
    const iterable = {
      [Symbol.iterator]() {
        events.push('acquire');
        return {
          next() {
            events.push('next');
            if (step === 0) { ++step; return {value:first, done:false}; }
            if (step++ === 1 && mode !== 'exhausted') return {value:second, done:false};
            return {done:true};
          },
          get return() {
            events.push('get return');
            if (mode === 'getter') throw closeError;
            return () => {
              events.push('call return');
              if (mode === 'call' || mode === 'body-and-close') throw closeError;
              return mode === 'primitive' ? 0 : {};
            };
          },
        };
      },
    };
    try {
      const result = await value[method](iterable, unguarded ? {} : value, async item => {
        events.push('await');
        if (mode === 'rejected') throw rejection;
        return item;
      });
      traces.push([method, mode, events, result, value.current()]);
    } catch (error) {
      const kind = error === closeError ? 'close error' : error === rejection ? 'await error' : error.name;
      traces.push([method, mode, events, kind, value.current()]);
    }
  }
}
console.log(JSON.stringify(traces));
"""
    def observe(path):
        return json.loads(subprocess.check_output(
            ["node", "--input-type=module", "-e", runner, str(path)], text=True, timeout=20))

    expected = observe(original)
    for level in (0, 1, 2):
        abc = work / f"private-iteration-{level}.abc"
        output = work / f"private-iteration-{level}"
        subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                        f"--opt-level={level}", "--record-name=private_iteration",
                        f"--output={abc}", str(original)], check=True, timeout=30)
        subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                       check=True, capture_output=True, timeout=30)
        manifest = json.loads((output / "manifest.json").read_text(encoding="utf-8"))
        record, = [row for row in manifest["records"] if row["source_status"] != 2]
        assert record["source_complete"], record.get("source_failure")
        # These fixtures use the JavaScript subset of ArkTS. Node needs the
        # module extension to load the emitted text with no other changes.
        restored = work / f"private-iteration-restored-{level}.mjs"
        restored.write_bytes((output / record["source"]).read_bytes())
        for reference, candidate in zip(expected, observe(restored), strict=True):
            assert candidate == reference, (level, reference, candidate)
    print(f"Private fields and iterator close: {2 * len(expected)} behavior comparisons passed")


def check_private_constructor_defaults(work):
    cases = {
        "earlier_default": ("probe.fallback", "-7", True),
        "computed_default": ("probe[probe.key]", "-7", True),
        "pure_default": ("11", "globalThis.fixtureField", True),
        "receiver_default": ("this.fallback", "-7", False),
        "mixed_receiver": ("(probe.choose ? this : probe).fallback", "-7", False),
        "effectful_field": ("probe.fallback", "globalThis.fixtureField", False),
    }
    runner = """import {pathToFileURL} from 'node:url';
const {default: Widget} = await import(pathToFileURL(process.argv[1]));
const events = [];
const defaultError = {};
const bodyError = {};
let fail = false;
const fallback = () => {
  events.push('default');
  if (fail) throw defaultError;
  return 11;
};
Object.defineProperty(globalThis, 'fixtureField', {get() { events.push('field'); return -7; }});
const probe = {get key() { events.push('key'); return 'fallback'; }, get fallback() { return fallback(); }};
function construct(args) {
  try {
    const value = Reflect.construct(Widget, [probe, ...args]);
    const result = value.read();
    return result === bodyError ? 'body' : result;
  } catch (error) { return error === defaultError ? 'default' : error.name; }
}
const cases = [[], [undefined], [19], [null],
  [{valueOf() { events.push('coerce'); throw bodyError; }}]];
const observed = cases.map(construct);
fail = true;
observed.push(construct([]), construct([undefined]), construct([19]));
console.log(JSON.stringify({observed, events, length: Widget.length}));
"""
    for name, (default, field, supported) in cases.items():
        original = work / f"default-order-{name}.mjs"
        original.write_text(prefix + f"""export default class Widget {{
  #secret = {field};
  constructor(probe, value = {default}) {{
    try {{ this.#secret += value; }}
    catch (error) {{ this.#secret = error; }}
  }}
  read() {{ return this.#secret; }}
}}
""", encoding="utf-8")
        for level in (0, 1, 2):
            output = work / f"default-order-{name}-{level}"
            abc = output.with_suffix(".abc")
            subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                            f"--opt-level={level}", f"--record-name={name}", f"--output={abc}",
                            str(original)], check=True, timeout=30)
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                           check=True, capture_output=True, timeout=30)
            records = json.loads((output / "manifest.json").read_text(encoding="utf-8"))["records"]
            record, = [row for row in records if row["source_status"] != 2]
            if not supported:
                assert record["source_status"] == 4 and "source" not in record, record
                assert observe_module(output / record["incomplete_source"]) == {"prior": 6, "keys": ["prior"]}
                continue
            assert record["source_status"] == 0 and record["source_language"] == "arkts", (name, record)
            restored = output.with_name(output.name + "-restored").with_suffix(".mjs")
            restored.write_bytes((output / record["source"]).read_bytes())
            observed = [json.loads(subprocess.check_output(
                ["node", "--input-type=module", "-e", runner, str(module)], text=True, timeout=20))
                for module in (original, restored)]
            assert observed[0] == observed[1], (name, level, observed)
            expected = [4, 4, 12, -7, "body", "default", "default", 12]
            if name == "pure_default":
                expected[5:7] = [4, 4]
            assert observed[0]["observed"] == expected and observed[0]["length"] == 1, observed


def check_private_reference_arguments(work):
    cases = {
        "single": "api.parse(this.#payload?.data)",
        "nested": "api.parse(api.parse(this.#payload?.data)?.hps?.msg?.body)",
        "computed": "api[key](api[key](this.#payload?.[key])?.hps?.msg?.body)",
        "global": "JSON.parse(JSON.parse(this.#payload?.data)?.hps?.msg?.body)",
        "brand": "api.parse((#payload in input) ? 11 : 19)",
        "linear-read": "api.parse(input.#payload)",
        "linear-brand": "api.parse(#payload in input)",
        "write": "api.parse((this.#payload = api.source)?.data)",
    }
    cases["write-partial"] = cases["write"]
    runner = """import {pathToFileURL} from 'node:url';
const {default: Widget} = await import(pathToFileURL(process.argv[1]));
const previousJSON = globalThis.JSON;
const mode = process.argv[2];
const rows = [];
const privateReceiver = ['brand', 'linear-read', 'linear-brand'].includes(mode);
const owned = privateReceiver ? new Widget({}, {parse: value => value}) : null;
for (const payload of [0, 1, 2, 3, 4, 5]) for (const tail of [0, 1, 2, 3, 4])
for (let fail = 0; fail <= 13; ++fail) for (const mutate of [false, true]) {
  const events = [];
  const fault = {};
  const data = {};
  const output = {};
  let observed = 0, read = 0;
  const encode = value => value === fault ? 'fault' : value === data ? 'data' :
    value === output ? 'output' : value instanceof TypeError ? 'TypeError' :
    value === undefined ? 'undefined' : value;
  const hit = (...event) => { events.push(event); if (++observed === fail) throw fault; };
  const inner = tail === 0 ? null : tail === 1 ? undefined : {
    get hps() {
      hit('hps');
      return tail === 2 ? null : {get msg() {
        hit('msg');
        return tail === 3 ? undefined : {get body() { hit('body'); return data; }};
      }};
    }
  };
  const api = {get parse() {
    const ordinal = ++read;
    hit('get', ordinal);
    return function(value) {
      hit('call', ordinal, this === api, encode(value));
      return ordinal === 2 ? inner : output;
    };
  }};
  const select = () => {
    hit('payload');
    if (mutate) Object.defineProperty(api, 'parse', {value() { hit('replacement'); }});
    return data;
  };
  const object = {get data() { return select(); }, get parse() { return select(); }};
  const input = privateReceiver ? [null, undefined, owned, Object.create(owned), {}, new Proxy(owned, {})][payload]
    : [null, undefined, object, object, false, 0][payload];
  if (mode === 'write') Object.defineProperty(api, 'source', {get() { hit('source'); return input; }});
  const key = {[Symbol.toPrimitive]() { hit('key'); return 'parse'; }};
  if (mode === 'global') globalThis.JSON = api;
  try { rows.push([events, encode(new Widget(input, api, key).message())]); }
  finally { globalThis.JSON = previousJSON; }
}
console.log(JSON.stringify(rows));
"""
    for name, expression in cases.items():
        original = work / f"private-reference-{name}.mjs"
        original.write_text(prefix + f"""export default class Widget {{
  #payload;
  #message;
  constructor(input, api, key) {{
    this.#payload = input;
    try {{ this.#message = {expression}; }}
    catch (error) {{ this.#message = error; }}
  }}
  message() {{ return this.#message; }}
}}
""", encoding="utf-8")
        if name == "write-partial":
            require_partial_entry(original)
        for level in (0, 1, 2):
            target = work / f"private-reference-{name}-{level}"
            abc = target.with_suffix(".abc")
            subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                            f"--opt-level={level}", f"--record-name={name}", f"--output={abc}",
                            str(original)], check=True, timeout=30)
            subprocess.run([exporter, str(abc), str(target), "--debug-artifacts", "--workers", "8"],
                           check=True, capture_output=True, timeout=30)
            records = json.loads((target / "manifest.json").read_text(encoding="utf-8"))["records"]
            record, = [row for row in records if row["source_status"] != 2]
            if name == "write-partial":
                assert record["source_status"] == 4 and "source" not in record, record
                assert observe_module(target / record["incomplete_source"]) == {"prior": 6, "keys": ["prior"]}
                continue
            projected = name == "write"
            assert record["source_status"] == (5 if projected else 0), (name, record)
            assert record["source_language"] == "arkts", record
            restored = target.with_name(target.name + "-restored").with_suffix(".mjs")
            restored.write_bytes((target / record["approximate_source" if projected else "source"]).read_bytes())
            observed = [subprocess.check_output(
                ["node", "--input-type=module", "-e", runner, str(module), name], text=True, timeout=20)
                for module in (original, restored)]
            assert observed[0] == observed[1], (name, level)
            assert len(json.loads(observed[0])) == 6 * 5 * 14 * 2


def check_captured_private_constructor(work):
    sources = {
        "read_write_has": """const owner = this;
    this.readLater = () => owner.#value;
    this.writeLater = value => { owner.#value = value; };
    this.hasLater = candidate => #value in candidate;""",
        "nested": """this.readLater = () => {
      const owner = this;
      return () => owner.#value;
    };""",
        "catch": """this.readLater = candidate => {
      try { return candidate.#value; }
      catch (error) { return error.name; }
    };
    this.identity = () => this;""",
        "observed_default": "this.identity = () => this;",
    }
    template = """class Scope {{
  #value = 7;
  constructor({parameter}) {{
    {body}
  }}
  read() {{ return this.#value; }}
}}
export default Scope;
"""
    runner = """import {pathToFileURL} from 'node:url';
const [name, ...files] = process.argv.slice(1);
const evaluate = async path => {
  const {default: Scope} = await import(pathToFileURL(path));
  const first = new Scope(true);
  const second = new Scope(false);
  if (name === 'nested') return [first.readLater()(), second.readLater()()];
  if (name === 'catch') return [first.identity() === first, first.readLater(second), first.readLater({})];
  const initial = first.readLater();
  const value = {};
  first.writeLater(value);
  let error;
  try { first.hasLater(1); } catch (failure) { error = failure.name; }
  return [initial, first.readLater() === value, second.read(), first.hasLater(second), first.hasLater({}), error];
};
console.log(JSON.stringify(await Promise.all(files.map(evaluate))));
"""
    expected = {"read_write_has": [7, True, 7, True, False, "TypeError"],
                "nested": [7, 7], "catch": [True, 7, "TypeError"]}
    for name, body in sources.items():
        parameter = "unused = globalThis.observe(this)" if name == "observed_default" else "unused"
        original = work / f"{name}-captured.mjs"
        original.write_text(template.format(parameter=parameter, body=body), encoding="utf-8")
        source = original.with_suffix(".js")
        source.write_bytes(original.read_bytes())
        for level in (0, 1, 2):
            out = work / f"{name}-captured-O{level}"
            abc = out.with_suffix(".abc")
            subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                            f"--opt-level={level}", f"--output={abc}", source],
                           check=True, capture_output=True, timeout=30)
            subprocess.run([exporter, abc, out, "--debug-artifacts", "--workers", "8"],
                           check=True, capture_output=True, timeout=30)
            manifest = json.loads((out / "manifest.json").read_text(encoding="utf-8"))
            record, = (row for row in manifest["records"] if row["source_status"] != 2)
            if name == "observed_default":
                assert record["source_status"] == 4, record
                continue
            assert record["source_complete"] and record["source_language"] == "arkts", record
            restored = work / f"{name}-captured-O{level}-restored.mjs"
            restored.write_bytes((out / record["source"]).read_bytes())
            traces = json.loads(subprocess.check_output(
                ["node", "--input-type=module", "-e", runner, name, original, restored],
                text=True, timeout=20))
            assert traces == [expected[name], expected[name]], (name, level, traces)


def check_derived_private_constructor(work):
    template = """class Query extends globalThis.QueryBase {
  static DefaultLimit = 500;
  #limit = globalThis.initializeLimit();
  #order;
  constructor(options) {
    super(options);
    ASSIGN
  }
  value() { return [this.host, this.#limit, this.#order]; }
}
export { Query as default };
"""
    assignments = """this.#limit = options.limit ?? Query.DefaultLimit;
    this.#order = options.order ?? 0;"""
    runner = """import {pathToFileURL} from 'node:url';
const trace = [];
const marker = {};
let failed, alternate, limit, order;
const record = (name, value) => {
  trace.push(name);
  if (failed === name) throw marker;
  return value;
};
globalThis.QueryBase = class {
  constructor(options) {
    this.host = record('super', options.host);
    if (alternate) return {host: 'substitute'};
  }
};
globalThis.initializeLimit = () => record('initializer', 17);
const {default: Query} = await import(pathToFileURL(process.argv[1]));
const results = [];
for (failed of ['', 'super', 'initializer', 'limit', 'order'])
  for (alternate of [false, true])
    for (limit of [undefined, null, 0, 3])
      for (order of [undefined, 0, 1]) {
        trace.length = 0;
        const options = {
          host: 'original',
          get limit() { return record('limit', limit); },
          get order() { return record('order', order); },
        };
        try {
          const value = new Query(options);
          trace.push(Query.prototype.value.call(value));
        } catch (error) {
          if (error !== marker) throw error;
          trace.push('expected');
        }
        results.push([...trace]);
      }
console.log(JSON.stringify(results));
"""
    for name, body in (("plain", assignments), ("catch", f"try {{ {assignments} }} catch (error) {{ throw error; }}")):
        original = work / f"derived-{name}.mjs"
        original.write_text(template.replace("ASSIGN", body), encoding="utf-8")
        expected = subprocess.check_output(["node", "--input-type=module", "-e", runner, original], timeout=20)
        for level in (0, 1, 2):
            output = work / f"derived-{name}-O{level}"
            abc = output.with_suffix(".abc")
            subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic", f"--opt-level={level}",
                            f"--output={abc}", original], check=True, capture_output=True, timeout=30)
            subprocess.run([exporter, abc, output, "--debug-artifacts", "--workers", "8"],
                           check=True, capture_output=True, timeout=30)
            records = json.loads((output / "manifest.json").read_text(encoding="utf-8"))["records"]
            record, = (row for row in records if row["source_status"] != 2)
            assert record["source_complete"] and record["source_language"] == "arkts", record
            restored = output.with_suffix(".mjs")
            restored.write_bytes((output / record["source"]).read_bytes())
            actual = subprocess.check_output(["node", "--input-type=module", "-e", runner, restored], timeout=20)
            assert actual == expected, (name, level)


def check_private_static_home(work):
    variants = {
        "named": "get value() { return this.#value; } static action(x) { return this === Counter ? x + 1 : 0; }",
        "computed": "get value() { return this.#value; } static [key](x) { return this === Counter ? x + 1 : 0; }",
        "accessor": "get value() { return this.#value; } static get [key]() { return this === Counter ? 21 : 0; }",
        "prototype": "static [key](x) { return this === Counter ? x + 1 : 0; } get value() { return this.#value; }",
    }
    runner = """import {pathToFileURL} from 'node:url';
const trace = [];
const stop = {};
let fail = false;
const key = process.argv[2] === 'named' ? 'action' : Symbol('action');
globalThis.memberKey = () => { trace.push('key'); return key; };
globalThis.initialize = () => {
  trace.push('initialize');
  if (fail) throw stop;
  return 7;
};
const {Counter} = await import(pathToFileURL(process.argv[1]));
const own = new Counter();
const getter = Object.getOwnPropertyDescriptor(Counter.prototype, 'value').get;
trace.push(own.value);
try { getter.call({}); } catch (error) { trace.push(error.name); }
const staticMember = Object.getOwnPropertyDescriptor(Counter, key);
if (staticMember.get) trace.push(staticMember.get.call(Counter), staticMember.get.call({}));
else trace.push(staticMember.value.call(Counter, 20), staticMember.value.call({}, 20));
fail = true;
try { new Counter(); } catch (error) { trace.push(error === stop); }
console.log(JSON.stringify(trace));
"""
    for name, members in variants.items():
        original = work / f"derived-static-home-{name}.mjs"
        original.write_text(f"""class Parent {{}}
const key = globalThis.memberKey();
export class Counter extends Parent {{
  #value = globalThis.initialize();
  {members}
}}
""", encoding="utf-8")
        for level in (0, 1, 2):
            out = original.with_name(f"{original.stem}-O{level}")
            abc = out.with_suffix(".abc")
            subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                            f"--opt-level={level}", f"--output={abc}", original],
                           check=True, capture_output=True, timeout=30)
            subprocess.run([exporter, abc, out, "--debug-artifacts", "--workers", "8"],
                           check=True, capture_output=True, timeout=30)
            records = json.loads((out / "manifest.json").read_text(encoding="utf-8"))["records"]
            record, = (row for row in records if row["source_status"] != 2)
            assert record["source_complete"] and record["source_language"] == "arkts", record
            recovered = out.with_suffix(".mjs")
            recovered.write_bytes((out / record["source"]).read_bytes())
            for source in (original, recovered):
                trace = json.loads(subprocess.check_output(
                    ["node", "--input-type=module", "-e", runner, source, name], timeout=20))
                assert trace == ["key", "initialize", 7, "TypeError", 21, 0, "initialize", True], (name, level, trace)


def check_nested_private_creator(work):
    template = """export function createCounter(Parent, seed) {
  CLASS
  return Counter;
}
"""
    definition = """class Counter extends Parent {
    #value = globalThis.initialize(seed);
    read(receiver) { return receiver.#value; }
    has(receiver) { return #value in receiver; }
    EXTRA
  }"""
    runner = """import {pathToFileURL} from 'node:url';
const {createCounter} = await import(pathToFileURL(process.argv[1]));
const trace = [];
const fault = {};
const key = Symbol('member');
globalThis.nameOfMember = key;
globalThis.initialize = value => {
  trace.push(value);
  if (value === 9) throw fault;
  return value + 1;
};
class Parent { constructor() { trace.push('super'); } }
const First = createCounter(Parent, 3);
const Second = createCounter(Parent, 7);
if (Object.hasOwn(First, key)) trace.push(First[key](), Second[key]());
const first = new First(), second = new Second();
trace.push(first.read(first), second.read(second), first.has(first), first.has(second));
try { first.read(second); } catch (error) { trace.push(error.name); }
try { new (createCounter(Parent, 9))(); } catch (error) { trace.push(error === fault); }
console.log(JSON.stringify(trace));
"""
    for name, extra in (("instance", ""), ("static", "static [globalThis.nameOfMember]() { return 1; }")):
        original = work / f"nested-private-{name}.mjs"
        source = template.replace("CLASS", definition.replace("EXTRA", extra))
        original.write_text(source, encoding="utf-8")
        for level in (0, 1, 2):
            out = original.with_name(f"{original.stem}-O{level}")
            abc = out.with_suffix(".abc")
            subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                            f"--opt-level={level}", f"--output={abc}", original],
                           check=True, capture_output=True, timeout=30)
            subprocess.run([exporter, abc, out, "--debug-artifacts", "--workers", "8"],
                           check=True, capture_output=True, timeout=30)
            records = json.loads((out / "manifest.json").read_text(encoding="utf-8"))["records"]
            record, = (row for row in records if row["source_status"] != 2)
            assert record["source_complete"], record
            recovered = out.with_suffix(".mjs")
            recovered.write_bytes((out / record["source"]).read_bytes())
            expected = ([1, 1] if extra else []) + [
                "super", 3, "super", 7, 4, 8, True, False, "TypeError", "super", 9, True]
            for module in (original, recovered):
                trace = json.loads(subprocess.check_output(
                    ["node", "--input-type=module", "-e", runner, module], timeout=20))
                assert trace == expected, (name, level, trace)

    # This handler consumes a subclass creation failure. Detaching it as
    # frame cleanup would change the caller's observable exception behavior.
    original = work / "nested-private-user-catch.mjs"
    original.write_text("""export function createCounter(Parent) {
  try {
    class Counter extends Parent {
      #value = 1;
      read() { return this.#value; }
    }
    return Counter;
  } catch (fault) {
    return fault;
  }
}
""", encoding="utf-8")
    for level in (0, 1, 2):
        out = original.with_name(f"{original.stem}-O{level}")
        abc = out.with_suffix(".abc")
        subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                        f"--opt-level={level}", f"--output={abc}", original],
                       check=True, capture_output=True, timeout=30)
        subprocess.run([exporter, abc, out, "--debug-artifacts", "--workers", "8"],
                       check=False, capture_output=True, timeout=30)
        records = json.loads((out / "manifest.json").read_text(encoding="utf-8"))["records"]
        record, = (row for row in records if row["source_status"] != 2)
        assert not record["source_complete"], record


def check_captured_initializer_slot(work):
    variants = {
        "capture": "globalThis.observe(left, right);",
        "reordered": "globalThis.observe(right, left);",
        "conditional": "if (first) globalThis.observe(left); else globalThis.observe(right);",
        "single": "globalThis.observe(left);",
    }
    template = """export function create(Parent, left, right) {
  class Gauge extends Parent {
    #value = globalThis.allocate();
    constructor(first) {
      super(first);
      OBSERVE
    }
    read() { return this.#value; }
  }
  return Gauge;
}
"""
    runner = """import {pathToFileURL} from 'node:url';
const {create} = await import(pathToFileURL(process.argv[1]));
const trace = [];
const fault = {};
let raises;
function record(step, value) {
  trace.push([step, value]);
  if (step === raises) throw fault;
}
globalThis.allocate = () => { record('field', 13); return 13; };
globalThis.observe = (...values) => record('observe', values);
class Parent {
  constructor(first) {
    record('super', first);
    return {alternate: true};
  }
}
const Gauge = create(Parent, 'left', 'right');
for (const first of [false, true]) {
  for (raises of ['', 'super', 'field', 'observe']) {
    try {
      const object = new Gauge(first);
      trace.push([object.alternate, Gauge.prototype.read.call(object)]);
    } catch (error) {
      if (error !== fault) throw error;
      trace.push(['caught', raises]);
    }
  }
}
console.log(JSON.stringify(trace));
"""
    for name, observe in variants.items():
        original = work / f"captured-initializer-slot-{name}.mjs"
        original.write_text(template.replace("OBSERVE", observe), encoding="utf-8")
        expected = subprocess.check_output(["node", "--input-type=module", "-e", runner, original], timeout=20)
        for level in (0, 1, 2):
            out = original.with_name(f"{original.stem}-O{level}")
            abc = out.with_suffix(".abc")
            subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                            f"--opt-level={level}", f"--output={abc}", original],
                           check=True, capture_output=True, timeout=30)
            subprocess.run([exporter, abc, out, "--debug-artifacts", "--workers", "8"],
                           check=True, capture_output=True, timeout=30)
            records = json.loads((out / "manifest.json").read_text(encoding="utf-8"))["records"]
            record, = (row for row in records if row["source_status"] != 2)
            assert record["source_complete"] and record["source_language"] == "arkts", record
            recovered = out.with_suffix(".mjs")
            recovered.write_bytes((out / record["source"]).read_bytes())
            actual = subprocess.check_output(["node", "--input-type=module", "-e", runner, recovered], timeout=20)
            assert actual == expected, (name, level)


def check_reused_private_templates(work):
    disassembler = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/toolchains/ark_disasm"
    access = "receiver === undefined ? this.#data : receiver.#data"
    before = "class First { #data = 7; constructor() { this.reader = receiver => ACCESS; } }"
    variants = {
        "shared_constructor": "constructor() { this.reader = receiver => ACCESS; }",
        "unrelated_ancestor": """constructor(flag) {
          this.wrapper = () => {
            let marker = flag;
            return receiver => marker ? (ACCESS) : 0;
          };
        }""",
    }
    runner = """import {pathToFileURL} from 'node:url';
const {First, Second} = await import(pathToFileURL(process.argv[1]));
const first = new First(), second = new Second();
const trace = (value, other) => {
  let error;
  try { value.reader(other); } catch (failure) { error = failure.name; }
  return [value.reader(), value.reader(value), error];
};
console.log(JSON.stringify([trace(first, second), trace(second, first)]));
"""

    def instructions(assembly, method, opcode):
        start = next(i for i, line in enumerate(assembly)
                     if line.startswith(".function") and method + "(any" in line)
        end = next(i for i in range(start, len(assembly)) if assembly[i].startswith("#   LINE_NUMBER_TABLE"))
        return [line for line in assembly[start:end] if line.lstrip().startswith(opcode + " ")]

    def encoded(line, opcode, size):
        offset = int(re.search(r"offset: 0x([0-9a-f]+)", line)[1], 16)
        raw = bytes(int(value, 16) for value in re.findall(r"0x([0-9a-f]{2})", line.split("[")[-1]))
        assert len(raw) == size and raw[0] == opcode, line
        return offset, raw

    for name, constructor in variants.items():
        original = work / f"{name}.js"
        original.write_text((before + "\nclass Second { #data = 19; " + constructor +
                             " }\nexport { First, Second };\n").replace("ACCESS", access), encoding="utf-8")
        for level in (0, 1, 2):
            target = work / f"{name}-O{level}"
            abc, pa = target.with_suffix(".abc"), target.with_suffix(".pa")
            subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic",
                            f"--opt-level={level}", f"--output={abc}", original], check=True, timeout=30)
            subprocess.run([disassembler, "--verbose", abc, pa], check=True, timeout=30)
            assembly = pa.read_text(encoding="utf-8").splitlines()
            if name == "shared_constructor":
                first, second = instructions(assembly, ".func_main_0", "defineclasswithbuffer")
                opcode, size = 0x35, 9
            else:
                first, = instructions(assembly, "=#First", "definefunc")
                wrapper, = instructions(assembly, "=#Second", "definefunc")
                wrapper_name = re.search(r"definefunc [^,]+, (\S+):\(", wrapper)[1]
                assert instructions(assembly, wrapper_name, "newlexenv")
                second, = instructions(assembly, wrapper_name, "definefunc")
                opcode, size = 0x33, 5
            _, first_wire = encoded(first, opcode, size)
            offset, second_wire = encoded(second, opcode, size)
            image = bytearray(abc.read_bytes())
            # Each compiled occurrence is kept. Only the regional method pool
            # operand changes. This makes method identity identical while the
            # two creation edges still bind their own lexical environments.
            assert first_wire[2:4] != second_wire[2:4] and image[offset:offset + size] == second_wire
            image[offset + 2:offset + 4] = first_wire[2:4]
            image[8:12] = zlib.adler32(image[12:]).to_bytes(4, "little")
            mutated = target.with_name(target.name + "-shared").with_suffix(".abc")
            mutated.write_bytes(image)
            for sample in (abc, mutated):
                out = sample.with_suffix("")
                subprocess.run([exporter, sample, out, "--debug-artifacts", "--workers", "8"],
                               check=True, capture_output=True, timeout=30)
                records = json.loads((out / "manifest.json").read_text(encoding="utf-8"))["records"]
                record, = (row for row in records if row["source_status"] != 2)
                if name == "unrelated_ancestor" and sample == mutated:
                    assert record["source_status"] == 4 and "source" not in record, record
                    continue
                assert record["source_complete"], record
                if name != "shared_constructor":
                    continue
                restored = sample.with_name(sample.stem + "-restored.mjs")
                restored.write_bytes((out / record["source"]).read_bytes())
                trace = json.loads(subprocess.check_output(
                    ["node", "--input-type=module", "-e", runner, restored], text=True, timeout=20))
                assert trace == [[7, 7, "TypeError"], [19, 19, "TypeError"]], trace


with tempfile.TemporaryDirectory(prefix="run-", dir=directory) as temporary:
    work = Path(temporary)
    check_method_signatures(work)
    check_private_calls(work)
    check_template_modules(work)
    check_member_bindings(work)
    check_template_receiver(work)
    check_template_captures(work)
    check_template_children(work)
    check_private_strings(work)
    check_private_capture_slots(work)
    check_private_initialization_observers(work)
    check_entry_installations(work)
    check_method_installations(work)
    check_native_private_fields(work)
    check_private_member_family(work)
    check_private_iteration(work)
    check_private_constructor_defaults(work)
    check_private_reference_arguments(work)
    check_captured_private_constructor(work)
    check_derived_private_constructor(work)
    check_private_static_home(work)
    check_nested_private_creator(work)
    check_captured_initializer_slot(work)
    check_reused_private_templates(work)
    for name, source in sources.items():
        original = work / f"{name}.mjs"
        original.write_text(source, encoding="utf-8")
        for level in (0, 1, 2):
            abc = work / f"{name}-{level}.abc"
            subprocess.run([
                compiler, "--merge-abc", "--module", "--use-define-semantic",
                f"--opt-level={level}", f"--record-name={name}", f"--output={abc}",
                str(original),
            ], check=True, timeout=30)
            output = work / f"{name}-{level}"
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
                           check=True, capture_output=True, timeout=30)
            manifest = json.loads((output / "manifest.json").read_text(encoding="utf-8"))
            record, = [row for row in manifest["records"]
                       if Path(row.get("planned_source", "")).stem == name]
            if name in {"closed", "getter_only"}:
                metadata = json.loads((output / record["metadata"]).read_text(encoding="utf-8"))
                entry, = [method["entity"] for method in metadata["methods"]
                          if method["encoded_name"] == "func_main_0"]
                if name == "closed":
                    witness = subprocess.check_output([capture_probe, str(abc), str(entry), "private-installation-values"],
                                                      text=True, timeout=30)
                    assert re.fullmatch(r"installation PC \d+ after class PC \d+ before 1 verified module stores; "
                                        r"1 private installations in the full entry\n", witness), witness
                    slot = 0
                else:
                    retained, = subprocess.check_output([capture_probe, str(abc), str(entry), "private-retained-member"],
                                                         text=True, timeout=30).splitlines()
                    slot = int(retained.split()[4])
                check_ordinary_observer(abc, output, record, slot, entry)

            assert record["source_status"] == 0 and record["source_complete"], record
            assert record["source_language"] == "arkts", record
            published = output / record["source"]
            assert published.suffix == ".ets"
            restored = work / f"{name}-restored-{level}.mjs"
            contents = published.read_text(encoding="utf-8")
            assert "INCOMPLETE record" not in contents
            restored.write_text(contents, encoding="utf-8")
            subprocess.run([compiler, "--merge-abc", "--module", "--use-define-semantic", f"--opt-level={level}",
                            f"--record-name={name}", f"--output={restored.with_suffix('.abc')}", str(restored)],
                           check=True, timeout=30)
            compare_recovered_class(original, restored, name)

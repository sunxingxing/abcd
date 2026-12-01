#!/usr/bin/env python3
"""Verify only the published prefix of a module with unsupported private names."""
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


def check_member_fragments(source, original, work, level, variant):
    marker = "// Recovered Ark class member bodies\n"
    _, found, tail = source.partition(marker)
    assert found, source
    members = []
    for line in tail.splitlines(keepends=True):
        if not line.startswith("// "):
            break
        members.append(line[3:])
    fragment = work / f"{original.stem}-fragment-{level}.mjs"
    capture_binding = ""
    has_capture = variant in {"captured_outer", "computed_outer"}
    if has_capture:
        binding = re.search(r"source binding ([\w$]+)\)", source).group(1)
        declaration = re.search(rf"^let {re.escape(binding)} = globalThis.memberKey;$", source, re.MULTILINE)
        assert declaration, source
        capture_binding = declaration[0] + "\n"
    key_binding = ""
    computed_key = variant in {"dynamic_key", "branched_key", "computed_outer"}
    if computed_key:
        key = re.search(r"get \[(\$key\d+)\]", "".join(members)).group(1)
        heading = re.search(rf"^// Recovered input for {re.escape(key)} before ToPropertyKey at PC \d+\n",
                            source, re.MULTILINE)
        assert heading, source
        recovered = source[heading.end():source.index(marker)]
        key_body = "".join(line[3:] for line in recovered.splitlines(keepends=True))
        key_binding = f"const {key} = ({key_body})();\n"
    fragment.write_text(capture_binding + key_binding + "export default class {\n  #field0 = 7;\n" + "".join(members) + "}\n", encoding="utf-8")
    subprocess.run([compiler, "--merge-abc", "--module", f"--opt-level={level}", "--record-name=fragment",
                    f"--output={fragment.with_suffix('.abc')}", str(fragment)], check=True, timeout=30)
    runner = """import {pathToFileURL} from 'node:url';
const variant = process.argv[2];
const [form, choice] = process.argv.slice(3);
const computed = ['dynamic_key', 'branched_key', 'computed_outer'].includes(variant);
const captured = variant === 'captured_outer' || variant === 'computed_outer';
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
  takeLeft: {get() { trace.push('select'); return choice === 'left'; }}
});
let Class;
try {
  Class = (await import(pathToFileURL(process.argv[1]))).default;
} catch (error) {
  console.log(JSON.stringify([...trace, error.message]));
  process.exit(0);
}
const own = variant === 'constructor' ? new Class(21) : new Class();
const descriptor = Object.getOwnPropertyDescriptor(Class.prototype, computed ? key : 'secret');
const read = descriptor?.get ?? own.read;
trace.push(read.call(own));
try { trace.push(read.call({})); } catch (error) { trace.push(error.name); }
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
console.log(JSON.stringify(trace));
"""
    forms = ("string", "symbol", "object", "throw") if computed_key else ("string",)
    for choice in ("left", "right") if variant == "branched_key" else ("left",):
        for form in forms:
            observations = [subprocess.check_output(["node", "--input-type=module", "-e", runner, str(path),
                                                    variant, form, choice], text=True, timeout=20)
                            for path in (original, fragment)]
            assert observations[0] == observations[1], observations
            if computed_key:
                trace = ["select"] if variant == "branched_key" else []
                trace += ["left", "key"] if has_capture else [choice]
                if form in {"object", "throw"}:
                    trace.append("string")
                trace += ["key conversion failed"] if form == "throw" else [26 if has_capture else 7, "TypeError"]
                assert json.loads(observations[0]) == trace, observations
            elif has_capture:
                assert json.loads(observations[0]) == ["left", 26, "TypeError"], observations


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
    for level in (0, 2):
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


def check_entry_installations(work):
    original = work / "two_private_classes.mjs"
    original.write_text(prefix + private_class + """
class Other {
  #second = 11;
  read() { return this.#second; }
}
export { Hidden, Other };
""", encoding="utf-8")
    for level in (0, 2):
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
    for level in (0, 2):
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
    for level in (0, 2):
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


with tempfile.TemporaryDirectory(prefix="run-", dir=directory) as temporary:
    work = Path(temporary)
    check_private_capture_slots(work)
    check_entry_installations(work)
    check_native_private_fields(work)
    check_private_member_family(work)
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
            subprocess.run([exporter, str(abc), str(output), "--debug-artifacts", "--workers", "8"],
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
            assert "Verified no captured writes to private name slots" in contents, contents
            if name == "effectful_initializer":
                assert "Verified constructor initializer call" in contents, contents
                assert "Recovered instance field declarations" not in contents, contents
                assert "// constructor(" not in contents, contents
                assert observe_module(partial) == {"prior": 6, "keys": ["prior"]}
                continue
            assert "Verified private slots are preserved by the entry" in contents, contents
            bound = {"accessors": 4, "getter": 3, "field_actions": 5, "constructor": 3, "generator": 3}.get(name, 2)
            on_receiver = {"mixed_receiver": 1, "field_actions": 4}.get(name, bound)
            assert f"Bound {bound} private field references, {on_receiver} on the entry receiver" in contents, contents
            assert "Recovered instance field declarations" in contents, contents
            signature = "  constructor($arg0);" if name == "constructor" else "  constructor();"
            assert "Recovered class signatures for Hidden" in contents and signature in contents, contents
            if name == "constructor":
                assert "// constructor(" in contents and "//   this.#field0 =" in contents, contents
            if name in {"closed", "getter", "accessors", "signatures"}:
                assert "  read();" in contents, contents
            if name in {"getter", "getter_only", "accessors"}:
                assert "  get secret();" in contents, contents
            if name == "accessors":
                assert "  set secret($arg0);" in contents, contents
            if name in {"dynamic_key", "branched_key", "incoming_key"}:
                assert re.search(r"// get \[\$key\d+\]\(\)", contents), contents
                assert "unresolved property key operand" in contents, contents
            if name in {"captured_outer", "computed_outer"}:
                capture = re.search(r"Outer capture at PC \d+, depth \d+, slot \d+ uses prefix store PC \d+"
                                    r" \(source binding ([\w$]+)\)", contents)
                assert capture and f"let {capture[1]} = globalThis.memberKey;" in contents, contents
                assert f"//   return this.#field0 + {capture[1]};" in contents, contents
                check_member_fragments(contents, original, work, level, name)
            if name in {"late_capture", "joined_capture"}:
                assert "uses prefix store" not in contents, contents
                assert not re.search(r"^// read\(\)", contents, re.MULTILINE), contents
            if name == "incoming_key":
                assert "// Recovered input for" not in contents, contents
            if name in {"same_receiver", "mixed_receiver"}:
                expected = "  read($arg0, $arg1);" if name == "mixed_receiver" else "  read($arg0);"
                assert expected in contents, contents
            if name == "signatures":
                assert "  static async fetch($arg0);" in contents, contents
                assert '  "name*\\u002fsafe"();' in contents, contents
                assert "  defaulted(" not in contents, contents
                assert "  variadic(" not in contents, contents
            assert "class Visible" in contents and "class Hidden" not in contents, contents
            # Compare the retained public behavior only. The private class and
            # its local export have no synthesized declaration or executable body.
            before = observe_module(original)
            after = observe_module(partial)
            assert before["prior"] == after["prior"] == 6, (before, after)
            assert before["keys"] == ["default", "prior"] and after["keys"] == ["prior"], (before, after)
            if name in {"getter", "getter_only", "accessors"}:
                assert "// get secret() {" in contents, contents
            if name == "accessors":
                assert "// set secret(" in contents, contents
            if name == "phase_member":
                assert "//   try {" in contents and "} catch " in contents, contents
            if name == "generator":
                assert "// *items() {" in contents and "yield this.#field0" in contents, contents
            if name in {"closed", "field_actions", "getter", "getter_only", "accessors", "constructor",
                        "phase_member", "generator", "dynamic_key", "branched_key"}:
                assert "return this.#field0;" in contents, contents
                check_member_fragments(contents, original, work, level, name)
            if name == "closed":
                metadata = json.loads((output / record["metadata"]).read_text(encoding="utf-8"))
                entry, = [method["entity"] for method in metadata["methods"]
                          if method["encoded_name"] == "func_main_0"]
                check_ordinary_observer(abc, output, record, 0, entry)
                witness = subprocess.check_output([capture_probe, str(abc), str(entry), "private-installation-values"],
                                                  text=True, timeout=30)
                assert re.fullmatch(r"installation PC \d+ after class PC \d+ before 1 verified module stores; "
                                    r"1 private installations in the full entry\n", witness), witness
            if name == "getter_only":
                metadata = json.loads((output / record["metadata"]).read_text(encoding="utf-8"))
                entry, = [method["entity"] for method in metadata["methods"]
                          if method["encoded_name"] == "func_main_0"]
                retained, = subprocess.check_output([capture_probe, str(abc), str(entry), "private-retained-member"],
                                                     text=True, timeout=30).splitlines()
                check_ordinary_observer(abc, output, record, int(retained.split()[4]), entry)

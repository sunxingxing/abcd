import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
function fixture(count, construct) {
  const checks = Array.from({ length: count }, (_, i) => `!!desc.flag${i}, `).join("");
  return `
export function make(service, types, receiver) {
  return function add(name) {
    const desc = service.rpc[name];
    return receiver.accept(${construct ? "new " : ""}types.Factory.build(
      this, receiver, name, desc.before, ${checks}desc.after));
  };
}`;
}

function run(make, count, input, fail, mode) {
  const events = [];
  const marker = new Error("original exception");
  const self = {};
  const receiver = {};
  function event(name, ...args) {
    events.push([name, ...args]);
    if (name === fail) throw marker;
  }
  Object.defineProperty(receiver, "accept", {
    configurable: true,
    get() {
      event("outer getter");
      if (mode === "noncallable") return 0;
      return function (value) {
        event("outer call", this === receiver);
        return value;
      };
    },
  });
  const replace = () => Object.defineProperty(receiver, "accept", {
    value() { event("replacement"); return "wrong"; },
  });
  const values = [undefined, null, false, 0, NaN, "", 1, "x", {
    [Symbol.toPrimitive]() { event("unexpected coercion"); return 0; },
  }];
  const desc = {
    get before() { event("before"); return "prefix"; },
    get after() { event("after"); return "suffix"; },
  };
  for (let i = 0; i < count; ++i) Object.defineProperty(desc, `flag${i}`, {
    get() {
      event(`flag${i}`);
      if (mode === "replace" && i === 0) replace();
      return values[(input + i) % values.length];
    },
  });
  function child(callSelf, object, name, ...args) {
    const payload = {
      constructor: new.target === child,
      member: this === factory,
      inputs: [callSelf === self, object === receiver, name, ...args],
    };
    event("child call", payload);
    return payload;
  }
  const factory = { get build() { event("child getter"); return child; } };
  const types = { get Factory() { event("factory getter"); return factory; } };
  const service = { get rpc() { event("rpc getter"); return { value: desc }; } };
  try {
    return { events, result: make(service, types, receiver).call(self, "value") };
  } catch (error) {
    return { events, error: error === marker ? "marker" : error.name };
  }
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-nested-reference-"));
try {
  for (const count of [1, 2, 3, 6]) for (const construct of [true, false]) {
    const source = fixture(count, construct);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).make;
    const name = `selections_${count}_${construct ? "construct" : "call"}`;
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 2]) {
      const output = join(scratch, `${name}_${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`,
        "--extension=js", `--record-name=${name}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--value-source"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const { make } = await import(pathToFileURL(join(output, record.source)));
      const failures = [undefined, "rpc getter", "outer getter", "factory getter", "child getter",
        "before", "after", "child call", "outer call",
        ...Array.from({ length: count }, (_, i) => `flag${i}`)];
      for (let value = 0; value < 9; ++value) for (const mode of ["normal", "replace", "noncallable"]) {
        for (const failure of failures)
          assert.deepEqual(run(make, count, value, failure, mode),
            run(original, count, value, failure, mode), `${name} O${opt} ${failure}`);
      }
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

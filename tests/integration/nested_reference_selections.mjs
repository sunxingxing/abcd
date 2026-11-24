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

function eagerFixture(argument, reuse) {
  return `export async function compute(receiver, source, earlier) {
    try {
      await source.wait();
      const state = source.first ? source.left() : source.right();
      const result = receiver.consume(earlier, ${argument});
      return ${reuse ? '[result, state]' : 'result'};
    } catch (error) {
      return error;
    }
  }`;
}

async function runEager(compute, first, arm, fail) {
  const events = [];
  const fault = {};
  const event = (site, value) => {
    events.push(site);
    if (site === fail) throw fault;
    return value;
  };
  const number = (site, value) => ({ [Symbol.toPrimitive]() { return event(site, value); } });
  const state = number("state conversion", 2);
  const receiver = {
    get consume() {
      return event("lookup", function (earlier, value) {
        assert.equal(this, receiver);
        assert.equal(earlier, "earlier");
        return event("invoke", value);
      });
    },
  };
  const source = {
    async wait() { event("await"); },
    get first() { return event("first", first); },
    left() { return event("left", state); },
    right() { return event("right", state); },
    get primary() { return event("primary", arm === 0); },
    get fast() { return event("fast", arm === 1); },
    foo() {
      Object.defineProperty(receiver, "consume", {
        value() { return event("replacement"); },
      });
      return event("foo", number("selected conversion", 3));
    },
    get table() {
      return event("table", new Proxy({}, {get(_, key) { return event("computed read", key); }}));
    },
  };
  const result = await compute(receiver, source, "earlier");
  return {events, result: result === fault ? "fault" : Array.isArray(result) ?
    [result[0], result[1] === state] : result};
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
  const selection = "(source.primary ? source.foo() : source.fast ? 100 : 200)";
  for (const [name, argument] of Object.entries({
    binary: `state + ${selection}`,
    unary: `state + -${selection}`,
    computed: `source.table[state + ${selection}]`,
    reuse: `state + ${selection}`,
  })) {
    const source = eagerFixture(argument, name === "reuse");
    const {compute: expected} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 2]) {
      const output = join(scratch, `${name}_${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js", "--target-api-version=18",
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--value-source"]);
      const {records} = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const {compute: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const first of [true, false]) for (const arm of [0, 1, 2]) {
        for (const fault of [null, "await", "first", "left", "right", "lookup", "primary", "fast", "foo",
          "state conversion", "selected conversion", "table", "computed read", "invoke"])
          assert.deepEqual(await runEager(actual, first, arm, fault), await runEager(expected, first, arm, fault),
            `${name}/O${opt}/${first}/${arm}/${fault}`);
      }
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

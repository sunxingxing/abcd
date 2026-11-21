import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
function fixture(consumer) {
  const expression = "[(entry = collection.map[keys[i]]).key, entry.value, entry.key]";
  const consumers = {
    statement: `const pair = ${expression}; output.push(pair);`,
    argument: `finish(${expression});`,
    member: `output.push(${expression});`,
    multiple: `output.push(${expression}); output.push(${expression});`,
    nested: `finish.accept(output.push(${expression}));`,
  };
  return `
export function make(collection, finish) {
  return function entries() {
    const output = [];
    const keys = Object.keys(collection.map);
    let entry;
    for (let i = 0; i < keys.length; ++i) {
      ${consumers[consumer]}
    }
    return finish(output);
  };
}`;
}

function run(make, count, fail, inheritedSetter, replacePush) {
  const marker = new Error("original exception");
  let trace = "";
  const event = name => {
    trace += name + ";";
    if (name === fail) throw marker;
  };
  const map = {};
  const push = Object.getOwnPropertyDescriptor(Array.prototype, "push");
  let changed = false;
  for (let i = 0; i < count; ++i) {
    Object.defineProperty(map, i, {
      enumerable: true,
      get() {
        event("entry");
        return {
          get key() { event("key"); return "key " + i; },
          get value() {
            event("value");
            if (replacePush && !changed) {
              changed = true;
              Object.defineProperty(Array.prototype, "push", {
                ...push, value(...args) { event("replacement"); return Reflect.apply(push.value, this, args); },
              });
            }
            return i;
          },
        };
      },
    });
  }
  const collection = {
    get map() { event("map"); return map; },
  };
  const finish = value => { event("finish"); trace += JSON.stringify(value) + ";"; return value; };
  Object.defineProperty(finish, "accept", {
    get() {
      event("get accept");
      return function (length) { event("accept"); assert.equal(this, finish); return length; };
    },
  });
  const entries = make(collection, finish);
  const descriptor = Object.getOwnPropertyDescriptor(Array.prototype, "2");
  let result, error;
  if (inheritedSetter) Object.defineProperty(Array.prototype, "2", {
    configurable: true,
    set() { event("inherited setter"); },
  });
  if (replacePush) Object.defineProperty(Array.prototype, "push", {
    configurable: true,
    get() {
      event("get push");
      return function (...args) { event("original push"); return Reflect.apply(push.value, this, args); };
    },
  });
  try {
    result = entries();
  } catch (caught) {
    error = caught === marker ? "marker" : caught.name;
  } finally {
    if (replacePush) Object.defineProperty(Array.prototype, "push", push);
    if (inheritedSetter) {
      if (descriptor) Object.defineProperty(Array.prototype, "2", descriptor);
      else delete Array.prototype[2];
    }
  }
  return { trace, result, error };
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-retained-array-"));
async function decompile(source, name, opt) {
  const input = join(scratch, `${name}.js`);
  const output = join(scratch, `${name}_${opt}`);
  const abc = `${output}.abc`;
  writeFileSync(input, source);
  execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`,
    "--extension=js", `--record-name=${name}`, `--output=${abc}`, input]);
  execFileSync(decompiler, [abc, output, "--value-source"]);
  const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
  const record = records.find(row => row.source_complete);
  assert.ok(record, JSON.stringify(records));
  return import(pathToFileURL(join(output, record.source)));
}

try {
  const statement = (await import(`data:text/javascript,${encodeURIComponent(fixture("statement"))}`)).make;
  for (const consumer of ["statement", "argument", "member", "multiple", "nested"]) {
    const source = fixture(consumer);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).make;
    for (const opt of [0, 2]) {
      const { make } = await decompile(source, consumer, opt);
      for (const [count, inheritedSetter] of [[0, false], [1, false], [3, false], [1, true]]) {
        const replacePush = consumer !== "statement" && consumer !== "argument";
        const failures = [undefined, "map", "entry", "key", "value", "finish"];
        if (replacePush) failures.push("get push", "original push", "replacement");
        if (consumer === "nested") failures.push("get accept", "accept");
        for (const fail of failures) {
          const expected = run(original, count, fail, inheritedSetter, replacePush);
          assert.ok(!expected.trace.includes("inherited setter"));
          if (!fail) assert.equal(expected.error, undefined);
          if (consumer === "member" && !fail && count > 0)
            assert.notDeepEqual(run(statement, count, fail, inheritedSetter, true), expected);
          assert.deepEqual(run(make, count, fail, inheritedSetter, replacePush), expected,
            `${consumer} O${opt} count=${count} failure=${fail}`);
        }
      }
    }
  }
  for (const count of [100, 200, 201, 400]) {
    const args = "out.push([(entry = input.map).key, entry.value, entry.key]);\n";
    const source = `export function make(out, input) { let entry;\n${args.repeat(count)}return out; }`;
    const { make } = await decompile(source, `scale_${count}`, 2);
    const out = [];
    assert.equal(make(out, { map: { key: "test", value: 42 } }), out);
    assert.deepEqual(out, Array.from({ length: count }, () => ["test", 42, "test"]));
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

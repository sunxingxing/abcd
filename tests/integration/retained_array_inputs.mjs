import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
function fixture(consumer) {
  const expression = "[(entry = collection.map[keys[i]]).key, entry.value, entry.key]";
  return `
export function make(collection, finish) {
  return function entries() {
    const output = [];
    const keys = Object.keys(collection.map);
    let entry;
    for (let i = 0; i < keys.length; ++i) {
      ${consumer === "statement" ? `const pair = ${expression}; output.push(pair);`
                                : `finish(${expression});`}
    }
    return finish(output);
  };
}`;
}

function run(make, count, fail, inheritedSetter) {
  const marker = new Error("original exception");
  let trace = "";
  const event = name => {
    trace += name + ";";
    if (name === fail) throw marker;
  };
  const map = {};
  for (let i = 0; i < count; ++i) {
    Object.defineProperty(map, i, {
      enumerable: true,
      get() {
        event("entry");
        return {
          get key() { event("key"); return "key " + i; },
          get value() { event("value"); return i; },
        };
      },
    });
  }
  const collection = {
    get map() { event("map"); return map; },
  };
  const finish = value => { event("finish"); trace += JSON.stringify(value) + ";"; return value; };
  const entries = make(collection, finish);
  const descriptor = Object.getOwnPropertyDescriptor(Array.prototype, "1");
  let result, error;
  if (inheritedSetter) Object.defineProperty(Array.prototype, "1", {
    configurable: true,
    set() { event("inherited setter"); },
  });
  try {
    result = entries();
  } catch (caught) {
    error = caught === marker ? "marker" : caught.name;
  } finally {
    if (inheritedSetter) {
      if (descriptor) Object.defineProperty(Array.prototype, "1", descriptor);
      else delete Array.prototype[1];
    }
  }
  return { trace, result, error };
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-retained-array-"));
try {
  for (const consumer of ["statement", "argument"]) {
    const source = fixture(consumer);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).make;
    const input = join(scratch, `${consumer}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 2]) {
      const output = join(scratch, `${consumer}_${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`,
        "--extension=js", `--record-name=${consumer}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--value-source"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const { make } = await import(pathToFileURL(join(output, record.source)));
      for (const [count, inheritedSetter] of [[0, false], [1, false], [3, false], [1, true]]) {
        for (const fail of [undefined, "map", "entry", "key", "value", "finish"]) {
          const expected = run(original, count, fail, inheritedSetter);
          assert.ok(!expected.trace.includes("inherited setter"));
          assert.deepEqual(run(make, count, fail, inheritedSetter), expected,
            `${consumer} O${opt} count=${count} failure=${fail}`);
        }
      }
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

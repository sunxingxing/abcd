import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
const source = `
export function visitKeys(input, visit, onError) {
  try {
    for (const key in input()) visit(key);
  } catch (error) {
    onError(error);
  }
}
export function build(input, visit, onError) {
  const object = input();
  return function run() {
    try {
      for (const key in object.items) {
        if (key === "skip") continue;
        if (key === "stop") break;
        visit(key);
      }
    } catch (error) {
      onError(error);
    }
  };
}
`;

function observe(api, form, names, failure) {
  const error = {};
  const trace = [];
  const event = name => {
    trace.push(name);
    if (name === failure) throw error;
  };
  const target = Object.assign(Object.create({ inherited: true }),
    Object.fromEntries(names.map(name => [name, true])));
  const object = new Proxy(target, {
    ownKeys(target) { event("acquire"); return Reflect.ownKeys(target); },
    getOwnPropertyDescriptor(target, key) {
      event(`advance:${key}`);
      return Reflect.getOwnPropertyDescriptor(target, key);
    },
  });
  const visit = key => event(`body:${key}`);
  const caught = thrown => { assert.equal(thrown, error); trace.push("catch"); };
  try {
    if (form === "visitKeys") {
      api.visitKeys(() => { event("rhs"); return object; }, visit, caught);
    } else {
      api.build(() => ({ get items() { event("rhs"); return object; } }), visit, caught)();
    }
  } catch (thrown) {
    assert.equal(thrown, error);
    trace.push("escaped");
  }
  return trace;
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-for-in-protected-"));
try {
  const original = await import(`data:text/javascript,${encodeURIComponent(source)}`);
  const input = join(scratch, "protected.js");
  writeFileSync(input, source);
  for (const opt of [0, 2]) {
    const out = join(scratch, `protected_${opt}`);
    execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`, "--extension=js",
      "--record-name=protected_loop", `--output=${out}.abc`, input]);
    execFileSync(decompiler, [`${out}.abc`, out, "--value-source"]);
    const { records } = JSON.parse(readFileSync(join(out, "manifest.json"), "utf8"));
    const record = records.find(row => row.planned_source === "sources/protected_loop.mjs");
    assert.ok(record?.source_complete, JSON.stringify(record?.source_failure));
    const recovered = await import(pathToFileURL(join(out, record.source)));
    for (const form of ["visitKeys", "build"]) {
      for (const names of [[], ["a"], ["a", "b"], ["skip", "a", "stop", "b"]]) {
        for (const failure of [undefined, "rhs", "acquire", "advance:a", "advance:b", "body:a", "advance:inherited"]) {
          const expected = observe(original, form, names, failure);
          assert.ok(!expected.includes("escaped"));
          assert.deepEqual(observe(recovered, form, names, failure), expected,
            `${form} O${opt} ${names} ${failure}`);
        }
      }
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

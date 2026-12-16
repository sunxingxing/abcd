// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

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
export function resumeKeys(input, visit, onError) {
  for (const outer in input) {
    const value = input[outer];
    for (const inner in value) {
      try {
        visit(outer, inner);
      } catch (error) {
        onError(error, outer, inner);
      }
    }
  }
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

function observeReentry(api, innerNames, failure, rethrow) {
  const log = [];
  const error = {}, replacement = {};
  const record = (name, ...args) => {
    log.push([name, ...args]);
    if (name === failure) throw error;
  };
  const wrap = (name, target) => new Proxy(target, {
    ownKeys(object) { record(`acquire:${name}`); return Reflect.ownKeys(object); },
    getOwnPropertyDescriptor(object, key) {
      record(`advance:${name}`, key);
      return Reflect.getOwnPropertyDescriptor(object, key);
    },
  });
  const group = Object.fromEntries(innerNames.map(name => [name, true]));
  const value = wrap("outer", {first: wrap("first", group), second: wrap("second", {next: true})});
  const visit = (outer, inner) => record(`visit:${outer}:${inner}`);
  const caught = (thrown, outer, inner) => {
    assert.equal(thrown, error);
    record("catch", outer, inner);
    if (rethrow) throw replacement;
  };
  try {
    api.resumeKeys(value, visit, caught);
    log.push(["return"]);
  } catch (thrown) {
    assert.ok(thrown === error || thrown === replacement);
    log.push(["escaped", thrown === error ? "incoming" : "replacement"]);
  }
  return log;
}

async function observeAsyncEnumeration(run, groups, stop, fault, close) {
  const log = [];
  const marker = {};
  const record = (name, value) => {
    log.push(name);
    if (name === fault) throw marker;
    return value;
  };
  let index = 0;
  const iterator = {
    get next() {
      return record("get next", async function () {
        assert.equal(this, iterator);
        const at = index++;
        record(`next ${at}`);
        return {
          get done() { return record(`done ${at}`, at >= groups.length); },
          get value() { return record(`value ${at}`, at); },
        };
      });
    },
    get return() {
      return record("get return", close === "missing" ? undefined : async function () {
        assert.equal(this, iterator);
        return record("return", close === "primitive" ? 0 : {});
      });
    },
  };
  const iterable = {
    [Symbol.asyncIterator]() {
      assert.equal(this, iterable);
      return record("acquire", iterator);
    },
  };
  const select = at => {
    record(`select ${at}`);
    const object = Object.assign(Object.create({inherited: true}),
      Object.fromEntries(groups[at].map(key => [key, true])));
    return new Proxy(object, {
      ownKeys(target) { return record(`keys ${at}`, Reflect.ownKeys(target)); },
      getOwnPropertyDescriptor(target, key) {
        return record(`descriptor ${at}:${key}`, Reflect.getOwnPropertyDescriptor(target, key));
      },
    });
  };
  try {
    await run(iterable, select, (item, key) => record(`report ${item}:${key}`, key === stop));
    return {log};
  } catch (error) {
    assert.ok(error === marker || error instanceof TypeError);
    return {log, error: error === marker ? "marker" : error.name};
  }
}

async function compareAsyncEnumeration(scratch) {
  const bodies = {
    nested: "for (const key in select(item)) report(item, key);",
    break: "for (const key in select(item)) if (report(item, key)) break;",
    tail: "for (const key in select(item)) report(item, key); report(item);",
    awaited: "for (const key in await select(item)) report(item, key);",
  };
  let comparisons = 0;
  for (const [name, body] of Object.entries(bodies)) {
    const code = `export async function run(items, select, report) { for await (const item of items) { ${body} } }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(code)}`)).run;
    const input = join(scratch, `async-${name}.js`);
    writeFileSync(input, code);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `async-${name}-API${api}-O${level}`;
      const output = join(scratch, label);
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js",
        `--target-api-version=${api}`, `--opt-level=${level}`, `--output=${output}.abc`, input]);
      execFileSync(decompiler, [`${output}.abc`, output, "--workers", "8", "--debug-artifacts"]);
      const {records} = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      assert.equal(record?.source_complete, true, `${label} ${JSON.stringify(record?.source_failure)}`);
      const {run} = await import(pathToFileURL(join(output, record.source)));
      for (const groups of [[], [[]], [["a", "b"], [], ["a"]]]) for (const stop of [null, "a"]) {
        for (const close of ["plain", "missing", "primitive"]) {
          for (const fault of [null, "acquire", "get next", "next 1", "done 0", "value 0",
            "select 0", "keys 0", "descriptor 0:a", "report 0:a", "get return", "return"]) {
            assert.deepEqual(await observeAsyncEnumeration(run, groups, stop, fault, close),
              await observeAsyncEnumeration(original, groups, stop, fault, close), `${label} ${stop} ${fault} ${close}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-for-in-protected-"));
try {
  const original = await import(`data:text/javascript,${encodeURIComponent(source)}`);
  const input = join(scratch, "protected.js");
  writeFileSync(input, source);
  for (const opt of [0, 1, 2]) {
    const out = join(scratch, `protected_${opt}`);
    execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`, "--extension=js",
      "--record-name=protected_loop", `--output=${out}.abc`, input]);
    execFileSync(decompiler, [`${out}.abc`, out, "--workers", "8", "--debug-artifacts"]);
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
    for (const names of [[], ["a"], ["a", "b", "c"]]) {
      for (const failure of [undefined, "acquire:first", "advance:first", "visit:first:a",
        "visit:first:b", "visit:second:next"]) {
        for (const rethrow of [false, true]) {
          assert.deepEqual(observeReentry(recovered, names, failure, rethrow),
            observeReentry(original, names, failure, rethrow), `O${opt} ${names} ${failure} ${rethrow}`);
        }
      }
    }
  }
  console.log(`${await compareAsyncEnumeration(scratch)} asynchronous iterator and enumeration comparisons`);
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

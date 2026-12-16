// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
const source = (before = "", last = `
      for (let i = 0; i < value.count; ++i) {
        if (warn("step", i)) break;
      }
      return value.kind;`, finalCase = "return fallback(value);") => `
export function convert(value, types, ready, transform, warn, fallback) {
  ${before}
  switch (value.kind) {
    case types.A:
    case types.B:
    case types.C:
      if (ready.first) {
        try { return transform(value, false); }
        catch (error) { warn(typeof value, error.message); }
      } else warn(typeof value, "first disabled");
    case types.D:
    case types.E:
      if (ready.second) {
        try { return transform(value, true); }
        catch (error) { warn(typeof value, error.message); }
      } else warn(typeof value, "second disabled");
    case types.F:
      ${finalCase}
    default:
      ${last}
  }
}
`;
const selection = source(`
  const n = value.number;
  const invalid = n === n ? n % 1 !== 0 : true;
  if (invalid) warn("invalid");`, "return value;");
const enumeration = source("", "return value;", `
  for (let key in value) { if (warn(key, value[key])) break; }
  return fallback(value);`);
const enumerationRhs = source("", "return value;", `
  for (const key in value.subject) { if (warn(key)) break; }
  return fallback(value);`);

function run(convert, kind, readiness, reject, fail, number) {
  const events = [];
  const token = Symbol("outer exception");
  function event(name, ...details) {
    events.push([name, ...details]);
    if (name === fail) throw token;
  }
  const types = {};
  for (const key of "ABCDEF") {
    Object.defineProperty(types, key, { get() { event("case " + key); return key; } });
  }
  const value = {
    get kind() { event("kind"); return kind; },
    get number() {
      event("number");
      return number === "object" ? {
        [Symbol.toPrimitive]() { event("coercion"); return 1.5; },
      } : number;
    },
    count: 3,
    get counted() { event("property"); return 1; },
  };
  Object.defineProperty(value, "subject", {
    get() {
      event("subject");
      return readiness & 2 ? null : new Proxy({ first: 0, second: 1 }, {
        ownKeys(target) { event("keys"); return Reflect.ownKeys(target); },
        getOwnPropertyDescriptor(target, key) {
          event("descriptor", key);
          return Reflect.getOwnPropertyDescriptor(target, key);
        },
      });
    },
  });
  const ready = {
    get first() { event("first"); return (readiness & 1) !== 0; },
    get second() { event("second"); return (readiness & 2) !== 0; },
  };
  const transform = (input, second) => {
    assert.equal(input, value);
    event(second ? "transform second" : "transform first");
    if (reject & (second ? 2 : 1)) {
      throw { get message() { event("error message"); return second ? "second" : "first"; } };
    }
    return second ? 20 : 10;
  };
  const warn = (...args) => {
    event("warn", ...args);
    return (args[1] === 1 || args[0] === "first") && Boolean(readiness & 1);
  };
  const fallback = input => { assert.equal(input, value); event("fallback"); return 30; };
  try {
    const result = convert(value, types, ready, transform, warn, fallback);
    return { events, value: result === value ? "original object" : result };
  } catch (error) {
    assert.equal(error, token);
    return { events, threw: true };
  }
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-exception-forward-"));
try {
  for (const [name, fixture, numbers] of [
    ["dispatch", source(), [undefined]],
    ["selection", selection, [NaN, 2, 2.5, Infinity, "object"]],
    ["enumeration", enumeration, [2]],
    ["enumerationRhs", enumerationRhs, [2]],
  ]) {
    const { convert: original } = await import(`data:text/javascript,${encodeURIComponent(fixture)}`);
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, fixture);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, `${name}-${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`,
        "--extension=js", `--record-name=${name}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--value-source"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const { convert } = await import(pathToFileURL(join(output, record.source)));
      const failures = [undefined, "case C", "case E", "first", "second", "warn", "fallback", "error message"];
      if (name === "selection") failures.push("number", "coercion");
      if (name === "enumeration") failures.push("number", "property");
      if (name === "enumerationRhs") failures.push("subject", "keys", "descriptor");
      for (const kind of "ABCDEFZ") for (const ready of [0, 1, 2, 3]) for (const reject of [0, 1, 2, 3]) {
        for (const number of numbers) for (const fail of failures) {
          assert.deepEqual(run(convert, kind, ready, reject, fail, number),
            run(original, kind, ready, reject, fail, number),
            `${name} O${opt} kind=${kind} ready=${ready} reject=${reject} number=${number} failure=${fail}`);
        }
      }
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

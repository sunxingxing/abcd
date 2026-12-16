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
export function nested(sink, host, key) {
  let saved;
  const result = sink.send((saved = host.items[key]).resolve().name);
  return [result, saved];
}
export function computed(sink, host, key) {
  let saved;
  const result = sink[host.method](host.first(), +(saved = host.items[key]).resolve().name);
  return [result, saved];
}
export function repeated(sink, host, count) {
  let saved, result;
  for (let i = 0; i < count; i++) {
    result = sink.send((saved = host.items[i]).resolve().name);
    saved.use();
  }
  return [result, saved];
}
export function caught(sink, host, key) {
  let saved, result;
  try {
    result = sink.send((saved = host.items[key]).resolve().name);
  } catch (error) {
    return [error, saved];
  }
  return [result, saved];
}
`;

function run(fn, keyIsCount, at, replace, nonCallable) {
  const trace = [];
  const thrown = {};
  function step(event) {
    trace.push(event);
    if (event === at) throw thrown;
  }
  function original(...args) {
    step("call");
    trace.push(this === sink, args);
    return args.at(-1);
  }
  const sink = {
    get send() {
      step("get callee");
      return nonCallable ? null : original;
    },
  };
  function patchCallee() {
    if (replace) Object.defineProperty(sink, "send", {
      value(value) { step("replacement"); return value + 1; },
      configurable: true,
    });
  }
  const entry = {
    get resolve() {
      step("get resolve");
      return function () {
        step("resolve");
        trace.push(this === entry);
        patchCallee();
        return { get name() { step("get name"); return 7; } };
      };
    },
    use() { step("use saved"); trace.push(this === entry); },
  };
  const items = new Proxy([entry, entry], {
    get(array, key) { step("get entry"); return array[key]; },
  });
  const host = {
    get method() { step("get key"); return "send"; },
    first() { step("first argument"); patchCallee(); return 17; },
    get items() { step("get items"); return items; },
  };
  const key = keyIsCount ? 2 : { toString() { step("coerce key"); return "0"; } };
  function result(value) {
    if (value === thrown) return "original exception";
    if (value instanceof TypeError) return "TypeError";
    return value;
  }
  try {
    const [value, saved] = fn(sink, host, key);
    return { trace, value: result(value), saved: saved === entry, completed: true };
  } catch (error) {
    if (error !== thrown && !(error instanceof TypeError)) throw error;
    return { trace, value: result(error), completed: false };
  }
}

const original = await import(`data:text/javascript,${encodeURIComponent(source)}`);
const throwAt = [undefined, "get key", "get callee", "first argument", "get items",
  "coerce key", "get entry", "get resolve", "resolve", "get name", "call", "use saved"];
const scratch = mkdtempSync(join(tmpdir(), "abcd-nested-snapshot-"));
try {
  const input = join(scratch, "nested.js");
  writeFileSync(input, source);
  for (const level of [0, 1, 2]) {
    const output = join(scratch, `result-${level}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${level}`,
      "--extension=js", "--record-name=nested", `--output=${abc}`, input]);
    execFileSync(decompiler, [abc, output, "--value-source"]);
    const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
    const record = records.find(row => row.source_complete);
    assert.ok(record, JSON.stringify(records));
    const recovered = await import(pathToFileURL(join(output, record.source)));
    for (const name of Object.keys(original)) {
      assert.equal(typeof recovered[name], "function");
      for (const event of throwAt) for (const replace of [false, true]) {
        for (const nonCallable of [false, true]) {
          const args = [name === "repeated", event, replace, nonCallable];
          assert.deepEqual(run(recovered[name], ...args), run(original[name], ...args),
            `O${level} ${name} at ${event}, replace ${replace}, non-callable ${nonCallable}`);
        }
      }
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
const source = `
export function lexical(target, start, state) {
  return end => {
    const value = target.read(start, start = end);
    if (value === '"' || value === "'") state.quote = value;
    return value;
  };
}
export function property(target, state) {
  return end => {
    const value = target.read(state.start, state.start = end);
    if (value === '"' || value === "'") state.quote = value;
    return value;
  };
}
export function joined(target, start, state) {
  return (matcher, char, size) => {
    let index = start;
    matcher.lastIndex = 0;
    if (!matcher.test(char(index++))) {
      while (index < size && !matcher.test(char(index))) ++index;
    }
    const value = target.read(start, start = index);
    if (value === '"' || value === "'") state.quote = value;
    return value;
  };
}
export function beforeNamed(value, key, prepare, visit, handle) {
  let saved = value;
  try {
    if (value.key === 0) visit(() => saved);
  } catch (error) {
    handle(error, () => saved);
  }
  return () => saved;
}
export function beforeComputed(value, key, prepare, visit, handle) {
  let saved = value;
  try {
    if (value[key] === 0) visit(() => saved);
  } catch (error) {
    handle(error, () => saved);
  }
  return () => saved;
}
export function inside(value, key, prepare, visit, handle) {
  let saved;
  try {
    saved = value;
    if (value.key === 0) visit(() => saved);
  } catch (error) {
    handle(error, () => saved);
  }
  return () => saved;
}
export function beforeThrowingRhs(value, key, prepare, visit, handle) {
  const input = prepare(value);
  let saved = input;
  try {
    if (input.key === 0) visit(() => saved);
  } catch (error) {
    handle(error, () => saved);
  }
  return () => saved;
}
`;

function run(fn, name, value, failure, replace) {
  const trace = [];
  const token = Symbol("original error");
  let saved = 1;
  function step(event, ...args) {
    trace.push([event, ...args]);
    if (event === failure) throw token;
  }
  const target = {
    get read() {
      step("get read");
      return function (begin, end) {
        step("read", this === target, begin, end);
        return value;
      };
    },
  };
  const state = {
    get start() { step("get start"); return saved; },
    set start(next) {
      step("set start", next);
      saved = next;
      if (replace) Object.defineProperty(target, "read", {
        configurable: true,
        value(...args) { step("replacement", this === target, ...args); return "new"; },
      });
    },
    set quote(quote) { step("quote", quote); },
  };
  const matcher = {
    set lastIndex(index) { step("reset", index); },
    get test() {
      step("get test");
      return function (char) {
        step("test", this === matcher, char);
        return char % 3 === 0;
      };
    },
  };
  const char = index => { step("char", index); return index; };
  try {
    const closure = name === "property" ? fn(target, state) : fn(target, 1, state);
    const call = end => name === "joined" ? closure(matcher, char, end) : closure(end);
    return { trace, results: [call(2), call(6)], saved };
  } catch (error) {
    assert.equal(error, token);
    return { trace, threw: true, saved };
  }
}

function runProtected(fn, condition, failure, rethrow) {
  const events = [];
  const token = Symbol("original error");
  const alternate = Symbol("handler error");
  const step = label => {
    events.push(label);
    if (failure === label) throw token;
  };
  const value = {
    get key() { step("property"); return condition; },
  };
  const key = {
    [Symbol.toPrimitive]() { step("key conversion"); return "key"; },
  };
  const prepare = input => { step("prepare"); assert.equal(input, value); return input; };
  const visit = read => { step("callback"); assert.equal(read(), value); };
  const handle = (error, read) => {
    assert.equal(error, token);
    assert.equal(read(), value);
    events.push("handler");
    if (rethrow) throw alternate;
  };
  try {
    const read = fn(value, key, prepare, visit, handle);
    assert.equal(read(), value);
    return { events };
  } catch (error) {
    assert.ok(error === token || error === alternate);
    return { events, exception: error === token ? "original" : "handler" };
  }
}

const original = await import(`data:text/javascript,${encodeURIComponent(source)}`);
const scratch = mkdtempSync(join(process.cwd(), "abcd-assignment-snapshot-"));
try {
  const input = join(scratch, "assignment.js");
  writeFileSync(input, source);
  let protectedComparisons = 0;
  for (const api of [18, 24]) for (const level of [0, 1, 2]) {
    const output = join(scratch, `result-${api}-${level}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${level}`,
      "--extension=js", "--record-name=assignment", `--target-api-version=${api}`, `--output=${abc}`, input]);
    execFileSync(decompiler, [abc, output, "--value-source", "--workers", "8"]);
    const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
    const record = records.find(row => row.source_complete);
    assert.ok(record, JSON.stringify(records));
    const recovered = await import(pathToFileURL(join(output, record.source)));
    for (const name of ["lexical", "property", "joined"]) {
      assert.equal(typeof recovered[name], "function");
      for (const value of ['"', "'", "name"]) for (const replace of [false, true]) {
        for (const fail of [undefined, "get read", "read", "get start", "set start",
          "quote", "reset", "get test", "char", "test"]) {
          assert.deepEqual(run(recovered[name], name, value, fail, replace),
            run(original[name], name, value, fail, replace),
            `O${level} ${name} with ${value}, throw at ${fail}, replace ${replace}`);
        }
      }
    }
    for (const name of ["beforeNamed", "beforeComputed", "inside", "beforeThrowingRhs"]) {
      assert.equal(typeof recovered[name], "function");
      for (const condition of [0, 1]) for (const rethrow of [false, true]) {
        for (const fail of [undefined, "prepare", "key conversion", "property", "callback"]) {
          assert.deepEqual(runProtected(recovered[name], condition, fail, rethrow),
            runProtected(original[name], condition, fail, rethrow),
            `API ${api} O${level} ${name}, throw at ${fail}`);
          ++protectedComparisons;
        }
      }
    }
  }
  console.log(`${protectedComparisons} protected assignment behavior comparisons`);
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

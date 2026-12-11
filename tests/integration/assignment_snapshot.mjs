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

const original = await import(`data:text/javascript,${encodeURIComponent(source)}`);
const scratch = mkdtempSync(join(tmpdir(), "abcd-assignment-snapshot-"));
try {
  const input = join(scratch, "assignment.js");
  writeFileSync(input, source);
  for (const level of [0, 2]) {
    const output = join(scratch, `result-${level}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${level}`,
      "--extension=js", "--record-name=assignment", `--output=${abc}`, input]);
    execFileSync(decompiler, [abc, output, "--value-source"]);
    const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
    const record = records.find(row => row.source_complete);
    assert.ok(record, JSON.stringify(records));
    const recovered = await import(pathToFileURL(join(output, record.source)));
    for (const name of Object.keys(original)) {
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
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

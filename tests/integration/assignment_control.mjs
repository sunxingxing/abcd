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
export function choose(target, state, item, key, index, mode) {
  const result = target.write(item ^ 1, index++);
  if (mode) {
    state.offset = index;
    return result;
  }
  return index - 5;
}
export function select(target, state, item, key, index, mode) {
  const result = target[key](item, index--);
  switch (mode) {
    case 1:
      state.offset = index;
      return result;
    case 2:
      return index * 3;
    default:
      return result;
  }
}
export function join(target, state, item, key, index, mode) {
  const result = target.write(item, index++);
  if (mode) state.offset = index;
  return index - 5 + result;
}
export function composed(target, state, item, key, index, mode) {
  const result = target.write(item, index++);
  return target.after(state.offset = result);
}
export function computed(target, state, item, key, index, mode) {
  return target.after(state[key] = new target.Message.OneOf(item, index, mode));
}
export function computedEffects(target, state, item, key, index, mode) {
  return target.after(state[target.key(key)] = target.write(item, index++));
}
export function lateKey(target, state, item, key, index, mode) {
  const result = new target.Message.OneOf(item, index, mode);
  state[key] = result;
  return target.after(result);
}
export function exceptional(target, state, item, key, index, mode) {
  const result = target.write(item, index++);
  try {
    state.offset = index;
  } catch (error) {
    return index - 5;
  }
  return result;
}
`;

function execute(fn, mode, fail) {
  const trace = [];
  const token = Symbol("original exception");
  function step(event, ...args) {
    trace.push([event, ...args]);
    if (event === fail) throw token;
  }
  let child;
  const state = {
    set offset(value) { step("write offset", value); },
    set write(value) { step("set computed", value === child ? "child" : value); },
  };
  const target = {
    get write() {
      step("read method");
      return function (value, index) {
        step("invoke method", this === target, value === item ? "item" : value, index);
        return 13;
      };
    },
    get Message() {
      step("read Message");
      return {
        get OneOf() {
          step("read constructor");
          return function (value, index, mode) {
            child = this;
            step("construct", value === item, index === indexObject, mode);
          };
        },
      };
    },
    key(value) { step("evaluate key"); return value; },
    get after() {
      step("read after");
      return function (value) {
        step("invoke after", this === target, value === child ? "child" : value);
        return value === child ? 1 : value + 1;
      };
    },
  };
  const item = { [Symbol.toPrimitive](hint) { step("convert item", hint); return 10; } };
  const key = { [Symbol.toPrimitive](hint) { step("convert key", hint); return "write"; } };
  const indexObject = {
    [Symbol.toPrimitive](hint) {
      step("convert index", hint);
      Object.defineProperty(target, "write", { value() { step("replacement"); return 20; } });
      return 7;
    },
  };
  try {
    return { trace, result: fn(target, state, item, key, indexObject, mode) };
  } catch (error) {
    assert.equal(error, token);
    return { trace, threw: true };
  }
}

const original = await import(`data:text/javascript,${encodeURIComponent(source)}`);
const scratch = mkdtempSync(join(tmpdir(), "abcd-assignment-control-"));
try {
  const input = join(scratch, "assignment.js");
  writeFileSync(input, source);
  for (const level of [0, 1, 2]) {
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
      for (const mode of [0, 1, 2, 3]) {
        for (const fail of [undefined, "read method", "convert item", "convert key",
          "convert index", "invoke method", "write offset", "read after", "invoke after",
          "read Message", "read constructor", "construct", "evaluate key", "set computed"]) {
          assert.deepEqual(execute(recovered[name], mode, fail), execute(original[name], mode, fail),
            `O${level} ${name} mode ${mode}, throw at ${fail}`);
        }
      }
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

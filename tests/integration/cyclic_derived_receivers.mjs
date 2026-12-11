// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { pathToFileURL } from "node:url";

const [, , source, emitted] = process.argv;
const code = await readFile(source);
const original = await import(`data:text/javascript;base64,${code.toString("base64")}`);
const decompiled = await import(pathToFileURL(emitted));

function run(module) {
  const outcomes = [];
  for (const name of ["NestedLoops", "LoopBeforeSuper", "Branches"]) {
    const Type = module[name];
    class Child extends Type {}
    for (const Target of [Type, Child]) {
      for (const count of [-3, 0, 1, 2, 5]) {
        module.events.length = 0;
        let result;
        try {
          const receiver = new Target(count);
          const read = receiver.read;
          result = {
            values: receiver.values,
            read: read(),
            base: receiver instanceof module.Base,
            derived: receiver instanceof Type,
            target: receiver.constructor === Target,
          };
        } catch (error) {
          result = { error: error.name };
        }
        outcomes.push({ result, events: [...module.events] });
      }
    }
  }
  return outcomes;
}

const expected = run(original);
assert.deepEqual(run(decompiled), expected);
console.log(JSON.stringify({ cases: expected.length }));

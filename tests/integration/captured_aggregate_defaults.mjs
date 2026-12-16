// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
const source = `
export function open(head, array = [], object = {}) {
  return {
    head,
    array: () => array,
    object: () => object,
    setArray(value) { array = value; },
    setObject(value) { object = value; },
  };
}
export function make(register) {
  let seed = { n: 1 };
  return function mixed(array = [], callback = () => 3, external = seed) {
    register(callback);
    return { array: () => array, external: () => external, callback: () => callback,
             replace(value) { array = value; } };
  };
}
export function buffered(head, first = ["same", "same", null, true, 2.75], second = ["same", "same", null, true, 2.75]) {
  const local = ["same", "same", null, true, 2.75];
  return { first: () => first, second: () => second, local,
           replace(value) { first = value; } };
}
export function plain(head, array = ["same"]) {
  return array;
}
export function nested(head, array = [{ id: 5, params: [], name: "child" }]) {
  return () => [head, array];
}
export function ordered(read, array = [1, 2, read("first"), { params: [read("inner")] }, read("last")]) {
  return () => array;
}
export function conditional(head, array = ["same"]) {
  if ([head()]) return array;
  return null;
}
export function scalar(callback = () => 2, flag = false, count = 2.75, label = "snow \\u2603", value = null) {
  return () => [callback, flag, count, label, value];
}
`;

function verify({ open, make, scalar, buffered, plain, conditional, nested, ordered }) {
  assert.equal(open.length, 1);
  const head = {};
  const first = open(head);
  const second = open(head, undefined, undefined);
  assert.equal(first.head, head);
  assert.deepEqual(first.array(), []);
  assert.deepEqual(first.object(), {});
  assert.notEqual(first.array(), second.array());
  assert.notEqual(first.object(), second.object());
  first.array().push(head);
  first.object().value = head;
  assert.deepEqual(second.array(), []);
  assert.deepEqual(second.object(), {});
  const given = { marker: true };
  const supplied = open(head, given, given);
  assert.equal(supplied.array(), given);
  assert.equal(supplied.object(), given);
  const explicit = open(head, null, 0);
  assert.equal(explicit.array(), null);
  assert.equal(explicit.object(), 0);
  first.setArray(given);
  first.setObject(second.object());
  assert.equal(first.array(), given);
  assert.equal(first.object(), second.object());

  const seen = [];
  const mixed = make(callback => { seen.push(callback); });
  assert.equal(mixed.length, 0);
  const created = mixed();
  const again = mixed();
  assert.equal(created.callback(), seen[0]);
  assert.equal(created.callback()(), 3);
  assert.notEqual(again.callback(), created.callback());
  assert.notEqual(again.array(), created.array());
  assert.equal(again.external(), created.external());
  created.replace(given);
  assert.equal(created.array(), given);
  assert.equal(again.callback()(), 3);

  assert.equal(buffered.length, 1);
  const expected = ["same", "same", null, true, 2.75];
  const fresh = buffered(head);
  const freshAgain = buffered(head, undefined, undefined);
  assert.deepEqual(fresh.first(), expected);
  assert.deepEqual(fresh.second(), expected);
  assert.deepEqual(fresh.local, expected);
  assert.notEqual(fresh.first(), fresh.second());
  assert.notEqual(fresh.first(), fresh.local);
  assert.notEqual(fresh.first(), freshAgain.first());
  fresh.first().push(head);
  assert.deepEqual(fresh.second(), expected);
  assert.deepEqual(freshAgain.first(), expected);
  fresh.replace(given);
  assert.equal(fresh.first(), given);
  const alias = buffered(head, given, given);
  assert.equal(alias.first(), given);
  assert.equal(alias.second(), given);
  assert.equal(buffered(head, null, false).first(), null);
  assert.equal(buffered(head, null, false).second(), false);
  assert.equal(plain.length, 1);
  assert.deepEqual(plain(head), ["same"]);
  assert.deepEqual(plain(head, undefined), ["same"]);
  assert.notEqual(plain(head), plain(head));
  assert.equal(plain(head, given), given);
  assert.equal(plain(head, null), null);
  assert.equal(nested.length, 1);
  const [_, outer] = nested(head)();
  const [label, againOuter] = nested(head, undefined)();
  assert.equal(label, head);
  assert.deepEqual(outer, [{ id: 5, params: [], name: "child" }]);
  assert.notEqual(outer, againOuter);
  assert.notEqual(outer[0], againOuter[0]);
  assert.notEqual(outer[0].params, againOuter[0].params);
  outer[0].params.push(head);
  assert.deepEqual(againOuter[0].params, []);
  assert.equal(nested(head, given)()[1], given);
  assert.equal(nested(head, null)()[1], null);
  assert.equal(ordered.length, 1);
  const order = [];
  const read = name => { order.push(name); return name; };
  assert.deepEqual(ordered(read)(), [1, 2, "first", { params: ["inner"] }, "last"]);
  assert.deepEqual(order, ["first", "inner", "last"]);
  order.length = 0;
  assert.equal(ordered(read, given)(), given);
  assert.deepEqual(order, []);
  const marker = new Error("initializer");
  assert.throws(() => ordered(name => {
    order.push(name);
    if (name === "inner") throw marker;
    return name;
  }), error => error === marker);
  assert.deepEqual(order, ["first", "inner"]);
  const trace = [];
  const effect = () => trace.push("body");
  assert.equal(conditional.length, 1);
  assert.deepEqual(conditional(effect), ["same"]);
  assert.equal(conditional(effect, given), given);
  assert.deepEqual(trace, ["body", "body"]);
  const failure = Error("condition");
  assert.throws(() => conditional(() => { throw failure; }), (error) => error === failure);

  assert.equal(scalar.length, 0);
  const [callback, ...defaults] = scalar()();
  assert.equal(callback(), 2);
  assert.deepEqual(defaults, [false, 2.75, "snow ☃", null]);
  const suppliedCallback = () => 9;
  assert.deepEqual(scalar(suppliedCallback, null, 0, "", false)(),
    [suppliedCallback, null, 0, "", false]);
  assert.deepEqual(scalar(undefined, true, undefined, "provided", undefined)().slice(1),
    [true, 2.75, "provided", null]);
}

const scratch = mkdtempSync(join(process.cwd(), "abcd-captured-aggregate-defaults-"));
try {
  verify(await import(`data:text/javascript,${encodeURIComponent(source)}`));
  const input = join(scratch, "defaults.js");
  writeFileSync(input, source);
  for (const level of [0, 1, 2]) {
    const output = join(scratch, `result-${level}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${level}`,
      "--extension=js", "--record-name=defaults", `--output=${abc}`, input]);
    execFileSync(decompiler, [abc, output, "--value-source", "--workers", "8"]);
    const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
    const record = records.find(row => row.source_complete);
    assert.ok(record, JSON.stringify(records));
    verify(await import(pathToFileURL(join(output, record.source))));
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

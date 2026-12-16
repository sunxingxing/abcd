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
export function makePromise(host) {
  return function load(value, option, callback) {
    if (!callback) return host.run(load, this, value, option);
    return callback(value);
  };
}
export function makeJoin(host) {
  return function recur(selected, alternate) {
    const value = selected ? recur : alternate;
    return host.select(value);
  };
}
export function makeCapture(host) {
  return function deferred(arg) {
    return () => host.receive(deferred, this, arg);
  };
}
export function makeCaught(host) {
  return function caught(arg) {
    try { return host.receive(caught, this, arg); }
    catch (error) { return [caught, error]; }
  };
}
export function makeAsync(host) {
  return async function asynchronous(value) {
    await host.before(value);
    return host.keep(asynchronous, value);
  };
}
export function makeConstructor() {
  return function Created(recurse) {
    if (recurse) return new Created(false);
    return this;
  };
}
export function makeMutable(host) {
  let current = function read() { return host.select(current); };
  const original = current;
  return [original, replacement => { current = replacement; }];
}
`;

async function verify({ makePromise, makeJoin, makeCapture, makeCaught,
  makeAsync, makeConstructor, makeMutable }) {
  const option = {};
  const receiver = {};
  const input = {};
  const token = new Error("host exception");
  const replacement = () => { throw token; };
  const promiseHost = { run(self, actualReceiver, value, opts) {
    assert.equal(this, promiseHost);
    assert.equal(self, original);
    assert.equal(actualReceiver, receiver);
    assert.equal(value, input);
    assert.equal(opts, option);
    return Reflect.apply(self, actualReceiver, [value, opts, result => result]);
  } };
  const original = makePromise(promiseHost);
  assert.equal(original.name, "load");
  assert.equal(original.length, 3);
  receiver.load = original;
  assert.equal(receiver.load(input, option), input);
  receiver.load = replacement;
  assert.equal(Reflect.apply(original, receiver, [input, option]), input);
  assert.throws(() => receiver.load(input), error => error === token);

  const joined = makeJoin({ select(value) { return value; } });
  assert.equal(joined.name, "recur");
  assert.equal(joined(true, replacement), joined);
  assert.equal(joined(false, replacement), replacement);

  const capturedHost = { receive(...args) { return args; } };
  const first = makeCapture(capturedHost);
  const second = makeCapture(capturedHost);
  assert.equal(first.name, "deferred");
  assert.notEqual(first, second);
  const invokeFirst = Reflect.apply(first, receiver, [input]);
  const invokeSecond = second(option);
  assert.deepEqual(invokeSecond(), [second, undefined, option]);
  assert.deepEqual(invokeFirst(), [first, receiver, input]);

  const caught = makeCaught({ receive(self, actualReceiver, value) {
    assert.equal(self, caught);
    assert.equal(actualReceiver, receiver);
    if (value === token) throw token;
    return value;
  } });
  assert.equal(caught.name, "caught");
  assert.equal(Reflect.apply(caught, receiver, [input]), input);
  assert.deepEqual(Reflect.apply(caught, receiver, [token]), [caught, token]);

  const events = [];
  const asynchronous = makeAsync({
    before(value) { events.push("before"); if (value === token) throw token; },
    keep(self, value) { events.push("keep"); assert.equal(self, asynchronous); return value; },
  });
  assert.equal(await asynchronous(input), input);
  await assert.rejects(asynchronous(token), error => error === token);
  assert.deepEqual(events, ["before", "keep", "before"]);

  const Created = makeConstructor();
  assert.equal(Created.name, "Created");
  assert.equal(Object.getPrototypeOf(new Created(true)), Created.prototype);

  // Reading the outer mutable binding still follows its current value.
  const [read, replace] = makeMutable({ select(value) { return value; } });
  assert.equal(read(), read);
  replace(replacement);
  assert.equal(read(), replacement);
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-function-self-"));
try {
  await verify(await import(`data:text/javascript,${encodeURIComponent(source)}`));
  const input = join(scratch, "self.js");
  writeFileSync(input, source);
  for (const level of [0, 1, 2]) {
    const output = join(scratch, `self-${level}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${level}`,
      "--extension=js", "--record-name=self", `--output=${abc}`, input]);
    execFileSync(decompiler, [abc, output, "--value-source"]);
    const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
    const record = records.find(row => row.source_complete);
    assert.ok(record, JSON.stringify(records));
    await verify(await import(pathToFileURL(join(output, record.source))));
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

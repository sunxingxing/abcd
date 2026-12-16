// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { createRequire } from "node:module";
import { dirname, join } from "node:path";

const [decompiler, compiler, buildDirectory] = process.argv.slice(2);
const require = createRequire(import.meta.url);
const savedCalls = {
  assigned: 'module.exports = function(o, t, key, x) { o.send(t[key] = {n: x ? x.n : 0}); };',
  repeated: 'module.exports = function(o, t, key, x) { let item; o.send(t[key] = item = {n: x ? x.n : 0}, item); };',
};

function callTrace(run, value, fail) {
  const events = [];
  const receiver = {};
  const target = {};
  let stored;
  Object.defineProperty(receiver, 'send', {
    configurable: true,
    get() {
      events.push('lookup');
      return function(item, copy) {
        events.push(['invoke', this === receiver, item === stored, item.n, copy === item]);
      };
    },
  });
  Object.defineProperty(target, 'out', {
    set(item) {
      events.push('write');
      stored = item;
      Object.defineProperty(receiver, 'send', {value() { events.push('replacement'); }});
      if (fail) throw target;
    },
  });
  try { run(receiver, target, 'out', value); }
  catch (error) { assert.equal(error, target); events.push('caught'); }
  return events;
}

const fixtures = {
  ...savedCalls,
  reexport: 'module.exports = require("./dependency");',
  bindings: `
    const original = exports;
    const receiver = this;
    exports.dependency = require("./dependency");
    module.exports = { original, receiver, filename: __filename,
      directory: __dirname, current: () => module.exports };
    original.oldObjectOnly = true;
  `,
  caught: `
    try { module.exports = require("./dependency"); }
    catch (error) { module.exports = error; }
  `,
  detached: 'module.exports = function () { return this; };',
  capture_chain: `
    let value = 1;
    function create(delta) {
      let local = delta;
      return () => { value = value + local; local = local + 1; return value; };
    }
    module.exports = [create(2), create(4), () => value];
  `,
  class_self: `
    class Counter {
      static self = Counter;
      static read() { return Counter; }
    }
    const retained = Counter;
    Counter = 37;
    module.exports = [retained, Counter];
  `,
  class_factory: `
    function make(seed) {
      return class Counter {
        static self = Counter;
        static value = seed;
        read() { return [Counter, seed]; }
      };
    }
    module.exports = [make(3), make(11)];
  `,
  class_initializer_call: `
    class Counter {
      static value = require("./dependency").initialize(Counter);
      static read() { return Counter; }
    }
    module.exports = Counter;
  `,
  ...Object.fromEntries(["before", "after"].map(position => [
    `class_fields_${position}_await`, `
      module.exports = async function make(seed, field) {
        ${position === "after" ? "await Promise.resolve();" : ""}
        class Counter {
          value = field(seed);
          static self = Counter;
          read() { return this.value; }
        }
        ${position === "before" ? "await Promise.resolve();" : ""}
        return Counter;
      };
    `,
  ])),
  class_derived_fields: `
    module.exports = async function make(Base, seed) {
      await Promise.resolve();
      class Counter extends Base {
        value = seed;
        static self = Counter;
        read() { return this.value; }
      }
      return Counter;
    };
  `,
  class_sibling_fields: `
    module.exports = function make(seed, field) {
      class First {
        value = field(seed);
        read() { return this.value; }
      }
      class Second { read() { return 23; } }
      return [First, Second];
    };
  `,
  ...Object.fromEntries([["object", "{}"], ["array", "[]"], ["branch", "flag ? {} : []"]]
    .map(([kind, value]) => [`constructor_default_${kind}`, `
      class Counter {
        value = require("./dependency").touch();
        constructor(flag, settings = ${value}) { this.settings = settings; }
      }
      module.exports = Counter;
    `])),
  ...Object.fromEntries([
    ["exhaust", "await actions.visit(item);"],
    ["return", "if (actions.stop(item)) return item; await actions.visit(item);"],
    ["break", "await actions.visit(item); if (actions.stop(item)) break;"],
    ["fields", "if (actions.stop(item)) return item; await actions.visit(item);"],
  ].map(([kind, loop]) => [`class_iterator_${kind}`, `
    class Walker {
      ${kind === "fields" ? "static self = Walker; final = 23;" : ""}
      async read(items, actions) {
        for (const item of items) { ${loop} }
        return ${kind === "fields" ? "this.final" : "99"};
      }
    }
    module.exports = Walker;
  `])),
};

async function checkClassIterator(original, recovered, kind) {
  async function observe(Walker, values, fault) {
    const events = [];
    const advanceFailure = new Error("advance");
    const closeFailure = new Error("close");
    const visitFailure = new Error("visit");
    let index = 0;
    const iterator = {
      next() {
        assert.equal(this, iterator);
        events.push("next");
        if (fault === "next") throw advanceFailure;
        if (index === 0) iterator.next = () => assert.fail("next was not retained");
        return { done: index === values.length, value: values[index++] };
      },
      get return() {
        events.push("close lookup");
        if (fault === "close lookup") throw closeFailure;
        if (fault === "absent close") return undefined;
        return function () {
          assert.equal(this, iterator);
          events.push("close");
          if (fault === "close" || fault === "visit and close") throw closeFailure;
          return fault === "primitive close" ? 0 : {};
        };
      },
    };
    const items = { [Symbol.iterator]() {
      assert.equal(this, items);
      events.push("acquire");
      return iterator;
    } };
    const actions = {
      stop(item) { events.push(["stop", item]); return item === 2; },
      async visit(item) {
        events.push(["visit", item]);
        await Promise.resolve();
        if (fault === "visit" || fault === "visit and close") throw visitFailure;
        events.push(["resume", item]);
      },
    };
    try {
      return { events, value: await new Walker().read(items, actions) };
    } catch (error) {
      if (error === advanceFailure) return { events, failure: "advance" };
      if (error === closeFailure) return { events, failure: "close" };
      if (error === visitFailure) return { events, failure: "visit" };
      if (fault === "primitive close" && error instanceof TypeError)
        return { events, failure: "type" };
      throw error;
    }
  }
  for (const values of [[], [1, 2, 3]]) {
    for (const fault of ["none", "next", "visit", "close lookup", "close",
      "visit and close", "primitive close", "absent close"]) {
      assert.deepEqual(await observe(recovered, values, fault),
        await observe(original, values, fault), `${kind}/${values}/${fault}`);
    }
  }
}

async function verify(file, kind) {
  const dependency = { dependency: true };
  const failure = new Error("dependency");
  const initializerFailure = new Error("initializer");
  const lookupFailure = new Error("Reflect.apply getter");
  const trace = [];
  const module = { exports: {} };
  const filename = file;
  const directory = dirname(file);
  let throws = false;
  let throwsInInitializer = false;
  let initializedClass;
  let args;
  if (kind === "class_initializer_call") {
    dependency.initialize = function (value) {
      assert.equal(this, dependency);
      assert.equal(value.read(), value);
      assert.equal(Object.hasOwn(value, "value"), false);
      trace.push("initialize");
      initializedClass = value;
      if (throwsInInitializer) throw initializerFailure;
      return 29;
    };
  }
  function load(request) {
    trace.push("require");
    assert.equal(request, "./dependency");
    if (throws) throw failure;
    return dependency;
  }
  // Execute the artifact in a host with exactly the pinned wrapper arguments.
  // A live getter tests the lookup's count and position before wrapper entry.
  const execute = new Function("exports", "require", "module", "__filename",
    "__dirname", readFileSync(file, "utf8"));
  const descriptor = Object.getOwnPropertyDescriptor(Reflect, "apply");
  const nativeApply = descriptor.value;
  const run = () => {
    trace.length = 0;
    module.exports = {};
    execute(module.exports, load, module, filename, directory);
    return module.exports;
  };
  try {
    Object.defineProperty(Reflect, "apply", { configurable: true, get() {
      trace.push("get apply");
      return function (wrapper, receiver, values) {
        assert.equal(this, Reflect);
        assert.equal(wrapper.length, 5);
        assert.equal(receiver, module.exports);
        assert.deepEqual(values, [receiver, load, module, filename, directory]);
        args = values;
        trace.push("apply");
        return nativeApply(wrapper, receiver, values);
      };
    } });
    const output = run();
    if (kind === "bindings") {
      assert.equal(output.original, args[0]);
      assert.equal(output.receiver, args[0]);
      assert.deepEqual(output.original, { dependency, oldObjectOnly: true });
      assert.equal(output.filename, filename);
      assert.equal(output.directory, directory);
      assert.equal(output.current(), output);
      module.exports = dependency;
      assert.equal(output.current(), dependency);
    } else if (kind === "detached") {
      assert.equal(output(), undefined);
      assert.equal(output.call(dependency), dependency);
    } else if (kind === "capture_chain") {
      const [left, right, read] = output;
      assert.deepEqual([read(), left(), right(), left(), read(), right()], [1, 3, 7, 10, 10, 15]);
    } else if (kind === "class_self") {
      const [counter, replacement] = output;
      assert.equal(counter.self, counter);
      assert.equal(counter.read(), counter);
      assert.equal(replacement, 37);
    } else if (kind === "class_factory") {
      const [first, second] = output;
      assert.notEqual(first, second);
      for (const [counter, seed] of [[first, 3], [second, 11]]) {
        assert.equal(counter.self, counter);
        assert.equal(counter.value, seed);
        assert.deepEqual(new counter().read(), [counter, seed]);
      }
    } else if (kind === "class_initializer_call") {
      assert.equal(output, initializedClass);
      assert.equal(output.read(), output);
      assert.equal(output.value, 29);
    } else if (kind === "class_fields_before_await" || kind === "class_fields_after_await") {
      const events = [];
      const seed = {};
      const field = value => {
        events.push(value);
        if (events.length === 2) throw initializerFailure;
        return value;
      };
      const counter = await output(seed, field);
      assert.equal(counter.self, counter);
      assert.deepEqual(events, []);
      const first = new counter();
      assert.equal(first.read(), seed);
      assert.throws(() => new counter(), error => error === initializerFailure);
      assert.deepEqual(events, [seed, seed]);
    } else if (kind === "class_derived_fields") {
      const seed = {};
      class Base {
        constructor(value) { this.base = value; }
      }
      const counter = await output(Base, seed);
      assert.equal(counter.self, counter);
      const instance = new counter(42);
      assert.ok(instance instanceof Base);
      assert.equal(instance.base, 42);
      assert.equal(instance.read(), seed);
    } else if (kind === "class_sibling_fields") {
      const events = [];
      const seed = {};
      const field = value => {
        events.push(value);
        if (events.length === 2) throw initializerFailure;
        return value;
      };
      const [first, second] = output(seed, field);
      assert.deepEqual(events, []);
      assert.equal(new second().read(), 23);
      assert.deepEqual(events, []);
      assert.equal(new first().read(), seed);
      assert.throws(() => new first(), error => error === initializerFailure);
      const otherSeed = {};
      const [other] = output(otherSeed, field);
      assert.notEqual(other, first);
      assert.equal(new other().read(), otherSeed);
      assert.deepEqual(events, [seed, seed, otherSeed]);
    } else if (kind.startsWith("constructor_default_")) {
      const fieldValue = {};
      const supplied = {};
      let failField = false;
      dependency.touch = function () {
        assert.equal(this, dependency);
        trace.push("field");
        if (failField) throw initializerFailure;
        return fieldValue;
      };
      assert.deepEqual(trace, ["get apply", "apply"]);
      for (const flag of [true, false]) {
        const first = new output(flag);
        const second = new output(flag);
        const array = kind === "constructor_default_array" ||
          (kind === "constructor_default_branch" && !flag);
        assert.equal(first.value, fieldValue);
        assert.equal(second.value, fieldValue);
        assert.equal(Array.isArray(first.settings), array);
        assert.notEqual(first.settings, second.settings);
        assert.equal(new output(flag, supplied).settings, supplied);
      }
      failField = true;
      assert.throws(() => new output(true), error => error === initializerFailure);
      assert.deepEqual(trace.slice(2), Array.from({length: 7}, () => ["require", "field"]).flat());
      trace.length = 2;
    } else if (kind.startsWith("class_iterator_")) {
      const original = new Function("module", `"use strict";\n${fixtures[kind]}\nreturn module.exports;`)({});
      if (kind === "class_iterator_fields") {
        assert.equal(output.self, output);
        assert.equal(new output().final, 23);
      }
      await checkClassIterator(original, output, kind);
    } else {
      assert.equal(output, dependency);
    }
    const expected = ["get apply", "apply"];
    if (["reexport", "bindings", "caught", "class_initializer_call"].includes(kind)) expected.push("require");
    if (kind === "class_initializer_call") {
      expected.push("initialize");
      assert.deepEqual(trace, expected);
      throwsInInitializer = true;
      assert.throws(run, error => error === initializerFailure);
      assert.deepEqual(module.exports, {});
    }
    assert.deepEqual(trace, expected);
    throws = true;
    if (kind === "caught") assert.equal(run(), failure);
    if (kind === "reexport" || kind === "bindings")
      assert.throws(run, error => error === failure);
    assert.deepEqual(trace, expected);
    Object.defineProperty(Reflect, "apply", { configurable: true, get() {
      trace.push("get apply");
      throw lookupFailure;
    } });
    assert.throws(run, error => error === lookupFailure);
    assert.deepEqual(trace, ["get apply"]);
    assert.deepEqual(module.exports, {});
  } finally {
    Object.defineProperty(Reflect, "apply", descriptor);
  }
}

const scratch = mkdtempSync(join(buildDirectory, "abcd-commonjs-"));
try {
  for (const [kind, body] of Object.entries(fixtures)) {
    const input = join(scratch, `${kind}.js`);
    writeFileSync(input, `"use strict";\n${body}\n`);
    for (const level of [0, 1, 2]) {
      const output = join(scratch, `${kind}-${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--commonjs", "--merge-abc", `--opt-level=${level}`,
        "--extension=js", `--record-name=${kind}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts", "--workers", "8"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_language === "javascript-commonjs");
      if (Object.hasOwn(savedCalls, kind)) {
        assert.equal(record.source_approximate, true, JSON.stringify(record.source_failure));
        const file = join(output, record.approximate_source);
        assert.match(readFileSync(file, 'utf8'), /APPROXIMATE.*Reflect\.apply/);
        const emitted = require(file);
        const original = new Function("module", body + "\nreturn module.exports;")({});
        for (const value of [null, {n: 9}]) for (const fail of [false, true])
          assert.deepEqual(callTrace(emitted, value, fail), callTrace(original, value, fail));
        continue;
      }
      assert.equal(record?.source_complete, true, JSON.stringify(records));
      assert.match(record.source, /\.cjs$/);
      const emitted = join(output, record.source);
      execFileSync(process.execPath, ["--check", emitted]);
      await verify(emitted, kind);
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

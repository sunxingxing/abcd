// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { pathToFileURL } from "node:url";
import { createContext, runInContext } from "node:vm";

const [decompiler, compiler, build] = process.argv.slice(2);
const moduleSource = `
let stored = 1;
export const box = {
  head: 11,
  get value() { return stored + this.head; },
  set value(next) {
    if (typeof next !== "number") throw next;
    stored = next - this.head;
  },
  get readonly() { return stored; }
};
export const initialized = box.value;
export const replacement = {
  head: 2,
  get value() { throw new Error("superseded getter"); },
  set value(next) { this.head = next; },
  get value() { return this.head; }
};
export function mixed(read, select) {
  const box = {
    get value() { return this.head; },
    set value(next) { this.head = next; },
    head: select ? read(1) : read(2)
  };
  read(box);
  return box;
}
export function inlineMixed(input, holder) {
  return [holder.read({
    get id() { return this.type; },
    type: -1,
    params: [input],
    tail: 7
  })];
}
export function conditionalMixed(holder, flag, select, left, right) {
  return holder.read(flag && select
    ? { get id() { return this.type; }, type: -1, params: [left()] }
    : { get id() { return this.type; }, type: -2, params: [right()] });
}
export function caughtMixed(holder, fallback, first, item, suffix) {
  try {
    return holder.read({message: {
      get id() { return this.type; },
      type: -1,
      params: [first, "start:" + item?.label + suffix],
      tail: 7
    }});
  } catch (error) {
    return fallback(error);
  }
}
export function caughtPair(holder, fallback, flag, left, right) {
  try {
    return holder.read({
      get id() { return this.marker; },
      set id(next) { this.marker = next; },
      marker: flag ? left() : right()
    });
  } catch (error) {
    return fallback(error);
  }
}
export function defaultedBox(start = 7) {
  return {
    get value() { return this.stored; },
    set value(next) { this.stored = next; },
    get doubled() { return this.value * 2; },
    stored: start
  };
}
export function interleavedFields(probe) {
  return {
    first: probe("first"),
    get value() { return this.first; },
    second: probe("second"),
    set value(next) { probe("set", next); },
    get last() { return this.second; }
  };
}
export function overwrittenAccessor(probe) {
  return {
    initial: probe("initial"),
    get value() { return this.initial; },
    value: probe("overwrite"),
    clear: function clear() { return probe("clear"); },
    get summary() { return this.value; }
  };
}
export function caughtData(probe, fallback) {
  try {
    return { data: probe(), get value() { return this.data; } };
  } catch (error) {
    return fallback(error);
  }
}
export function selectedFields(select, left, right, fallback) {
  try {
    return {
      data: select ? left.data : right.data,
      detail: select ? right.detail : left.detail,
      get value() { return this.data; }
    };
  } catch (error) {
    return fallback(error);
  }
}
`;
const scriptSource = `
"use strict";
var box = {
  head: 11,
  get value() { return this.head; },
  set value(next) { this.head = next; },
  get readonly() { return this.head * 2; }
};
var initialized = box.value;
`;

function descriptors(box, hasReadonly) {
  assert.deepEqual(Object.keys(box), hasReadonly ? ["head", "value", "readonly"] : ["head", "value"]);
  const value = Object.getOwnPropertyDescriptor(box, "value");
  assert.equal(value.enumerable, true);
  assert.equal(value.configurable, true);
  assert.equal(value.get.name, "get value");
  assert.equal(value.set.name, "set value");
  assert.equal(value.get.length, 0);
  assert.equal(value.set.length, 1);
  if (hasReadonly) assert.equal(Object.getOwnPropertyDescriptor(box, "readonly").set, undefined);
  return value;
}

function verifyCaught(caughtMixed, caughtPair) {
  for (const hasValue of [false, true])
  for (const fault of [undefined, "load", "label", "coerce", "invoke"]) {
    const trace = [];
    const marker = new Error("literal argument failure");
    const visit = event => { trace.push(event); if (event === fault) throw marker; };
    const holder = {get read() {
      visit("load");
      return function({message}) {
        visit("invoke");
        assert.equal(this, holder);
        assert.deepEqual(Object.keys(message), ["id", "type", "params", "tail"]);
        assert.equal(Object.getOwnPropertyDescriptor(message, "id").get.name, "get id");
        assert.equal(message.id, -1);
        return message.params;
      };
    }};
    const item = hasValue ? {get label() {
      visit("label");
      Object.defineProperty(holder, "read", {value() { assert.fail("member was loaded again"); }});
      return { [Symbol.toPrimitive]() { visit("coerce"); return "label"; } };
    }} : null;
    const path = hasValue ? ["load", "label", "coerce", "invoke"] : ["load", "invoke"];
    const result = caughtMixed(holder, error => {
      assert.equal(error, marker);
      trace.push("catch");
      return "caught";
    }, 42, item, "!");
    if (path.includes(fault)) {
      assert.equal(result, "caught");
      assert.deepEqual(trace, [...path.slice(0, path.indexOf(fault) + 1), "catch"]);
    } else {
      assert.deepEqual(result, [42, hasValue ? "start:label!" : "start:undefined!"]);
      assert.deepEqual(trace, path);
    }
  }
  for (const flag of [false, true]) {
    const marker = new Error("conditional field failure");
    let invoked = 0;
    const holder = {read(value) { ++invoked; return value; }};
    const impossible = () => assert.fail("unselected branch executed");
    for (const fails of [false, true]) {
      const selected = () => { if (fails) throw marker; return 26; };
      const result = caughtPair(holder, error => error,
        flag, flag ? selected : impossible, flag ? impossible : selected);
      if (fails) assert.equal(result, marker);
      else {
        assert.equal(result.id, 26);
        result.id = 43;
        assert.equal(result.marker, 43);
        const id = Object.getOwnPropertyDescriptor(result, "id");
        assert.equal(id.enumerable && id.configurable, true);
        assert.equal(id.set.name, "set id");
      }
    }
    assert.equal(invoked, 1);
  }
}

function verifyFields(interleavedFields, overwrittenAccessor, caughtData) {
  const probeFields = (make, order, verify) => {
    for (const fault of [undefined, ...order]) {
      const events = [];
      const marker = new Error("data initializer");
      const probe = (event, value) => {
        events.push(value === undefined ? event : [event, value]);
        if (event === fault) throw marker;
        return events.length;
      };
      if (fault) {
        assert.throws(() => make(probe), error => error === marker);
        assert.deepEqual(events, order.slice(0, order.indexOf(fault) + 1));
      } else {
        const value = make(probe);
        assert.deepEqual(events, order);
        verify(value, events);
      }
    }
  };
  probeFields(interleavedFields, ["first", "second"], (value, events) => {
    assert.deepEqual(Object.keys(value), ["first", "value", "second", "last"]);
    const property = Object.getOwnPropertyDescriptor(value, "value");
    assert.equal(property.get.name, "get value");
    assert.equal(property.set.name, "set value");
    assert.equal(property.enumerable && property.configurable, true);
    assert.equal(Reflect.apply(property.get, {first: 42}, []), 42);
    assert.equal(value.last, 2);
    value.value = 31;
    assert.deepEqual(events, ["first", "second", ["set", 31]]);
  });
  probeFields(overwrittenAccessor, ["initial", "overwrite"], (value, events) => {
    assert.deepEqual(Object.keys(value), ["initial", "value", "clear", "summary"]);
    assert.deepEqual(Object.getOwnPropertyDescriptor(value, "value"), {
      value: 2, writable: true, configurable: true, enumerable: true
    });
    assert.equal(value.summary, 2);
    assert.equal(value.clear.name, "clear");
    assert.equal(value.clear(), 3);
    assert.deepEqual(events, ["initial", "overwrite", "clear"]);
  });
  const sentinel = {};
  const success = caughtData(() => 43, () => assert.fail("unexpected handler"));
  assert.deepEqual(Object.keys(success), ["data", "value"]);
  assert.equal(success.value, 43);
  assert.equal(caughtData(() => { throw sentinel; }, error => error), sentinel);
}

function verifySelectedFields(selectFields) {
  for (const select of [false, true]) {
    const path = select ? ["left.data", "right.detail"] : ["right.data", "left.detail"];
    for (const fault of [undefined, ...path]) {
      const trace = [];
      const error = new Error("field operand");
      const values = { data: {}, detail: {} };
      const input = side => new Proxy(values, {
        get(target, key) {
          const step = `${side}.${key}`;
          trace.push(step);
          if (step === fault) throw error;
          return target[key];
        }
      });
      const result = selectFields(select, input("left"), input("right"), thrown => {
        assert.equal(thrown, error);
        trace.push("catch");
        return error;
      });
      if (fault) {
        assert.equal(result, error);
        assert.deepEqual(trace, [...path.slice(0, path.indexOf(fault) + 1), "catch"]);
      } else {
        assert.deepEqual(Object.keys(result), ["data", "detail", "value"]);
        assert.equal(result.data, values.data);
        assert.equal(result.detail, values.detail);
        const { get, set, enumerable, configurable } = Object.getOwnPropertyDescriptor(result, "value");
        assert.equal(get.name, "get value");
        assert.equal(set, undefined);
        assert.equal(enumerable, true);
        assert.equal(configurable, true);
        assert.equal(result.value, values.data);
        assert.equal(Reflect.apply(get, { data: values.detail }, []), values.detail);
        assert.deepEqual(trace, path);
      }
    }
  }
}

function verifyModule({ box, initialized, replacement, mixed, inlineMixed, conditionalMixed,
  caughtMixed, caughtPair, defaultedBox, interleavedFields, overwrittenAccessor, caughtData, selectedFields }) {
  verifyFields(interleavedFields, overwrittenAccessor, caughtData);
  verifySelectedFields(selectedFields);
  verifyCaught(caughtMixed, caughtPair);
  assert.equal(initialized, 12);
  const value = descriptors(box, true);
  const other = { head: 7 };
  assert.equal(Reflect.apply(value.get, other, []), 8);
  Reflect.apply(value.set, other, [19]);
  assert.equal(box.readonly, 12);
  assert.equal(box.value, 23);
  const token = {};
  assert.throws(() => Reflect.apply(value.set, other, [token]), error => error === token);
  assert.equal(box.value, 23);
  descriptors(replacement, false);
  assert.equal(replacement.value, 2);
  replacement.value = 9;
  assert.equal(replacement.value, 9);

  assert.equal(defaultedBox.length, 0);
  for (const input of [undefined, null, 11]) {
    const value = defaultedBox(input);
    assert.deepEqual(Object.keys(value), ["value", "doubled", "stored"]);
    const pair = Object.getOwnPropertyDescriptor(value, "value");
    assert.equal(pair.get.name, "get value");
    assert.equal(pair.set.name, "set value");
    assert.equal(pair.enumerable, true);
    assert.equal(pair.configurable, true);
    assert.equal(value.value, input === undefined ? 7 : input);
    Reflect.apply(pair.set, value, [21]);
    assert.equal(value.doubled, 42);
  }

  for (const select of [true, false]) {
    const log = [];
    const result = mixed(input => {
      if (typeof input === "number") {
        log.push(input);
        return input * 10;
      }
      log.push(input.value);
      return undefined;
    }, select);
    assert.deepEqual(log, select ? [1, 10] : [2, 20]);
    assert.deepEqual(Object.keys(result), ["value", "head"]);
    assert.deepEqual(Object.getOwnPropertyDescriptor(result, "head"), {
      configurable: true, enumerable: true, writable: true, value: select ? 10 : 20
    });
    assert.equal(Object.getOwnPropertyDescriptor(result, "value").set.name, "set value");
    result.value = 31;
    assert.equal(result.head, 31);
    assert.equal(result.value, 31);
    let calls = 0;
    const failure = new Error("head initializer");
    assert.throws(() => mixed(() => { ++calls; throw failure; }, select), error => error === failure);
    assert.equal(calls, 1);
  }

  const input = {};
  const events = [];
  const holder = { get read() {
    events.push("load");
    return function (value) {
      assert.equal(this, holder);
      events.push("invoke");
      return value;
    };
  }};
  const [inline] = inlineMixed(input, holder);
  assert.deepEqual(events, ["load", "invoke"]);
  assert.deepEqual(Object.keys(inline), ["id", "type", "params", "tail"]);
  assert.equal(Object.getOwnPropertyDescriptor(inline, "id").get.name, "get id");
  assert.equal(inline.id, -1);
  assert.equal(inline.params[0], input);
  assert.equal(inline.tail, 7);

  for (const [flag, select] of [[true, true], [true, false], [false, true]]) {
    const chooseLeft = flag && select;
    const chosen = chooseLeft ? "left" : "right";
    for (const fault of [undefined, "load", chosen, "invoke"]) {
      const log = [];
      const failure = new Error("conditional initializer");
      const step = event => { log.push(event); if (event === fault) throw failure; };
      const receiver = { get read() {
        step("load");
        return function (value) {
          assert.equal(this, receiver);
          step("invoke");
          return value;
        };
      }};
      const initializer = side => () => {
        step(side);
        Object.defineProperty(receiver, "read", { value() { assert.fail("receiver was read again"); } });
        return input;
      };
      const invoke = () => conditionalMixed(receiver, flag, select, initializer("left"), initializer("right"));
      const expected = ["load", chosen, "invoke"];
      if (fault) {
        assert.throws(invoke, error => error === failure);
        assert.deepEqual(log, expected.slice(0, expected.indexOf(fault) + 1));
      } else {
        const selected = invoke();
        assert.deepEqual(log, expected);
        assert.deepEqual(Object.keys(selected), ["id", "type", "params"]);
        assert.equal(selected.id, chooseLeft ? -1 : -2);
        assert.equal(selected.params[0], input);
      }
    }
  }
}

function verifyScript(source) {
  const context = createContext({});
  runInContext(source, context);
  assert.equal(context.initialized, 11);
  const { box } = context;
  const value = descriptors(box, true);
  assert.equal(Reflect.apply(value.get, { head: 24 }, []), 24);
  box.value = 7;
  assert.equal(box.value, 7);
  assert.equal(box.readonly, 14);
}

function observeNested(make, fault) {
  const events = [], failure = {};
  const step = name => {
    events.push(name);
    if (name === fault) throw failure;
    return events.length;
  };
  try {
    const result = make({
      get provider() {
        step("provider");
        const provider = {
          get item() { return {seed: step("child")}; },
          get read() {
            step("lookup");
            return function() {
              assert.equal(this, provider);
              return {seed: step("child")};
            };
          }
        };
        return provider;
      },
      step,
      wrap(child, other) {
        step("wrap");
        if (other) assert.equal(other.value, other.seed);
        return child;
      },
      observe(child) { step("observe"); assert.ok(Object.hasOwn(child, "value")); },
      caught(error) { assert.equal(error, failure); step("caught"); return null; },
    });
    if (!result) return { events, caught: true };
    const inspect = object => Reflect.ownKeys(object).map(key => {
      const { get, set, value, enumerable, configurable, writable } = Object.getOwnPropertyDescriptor(object, key);
      return [key, enumerable, configurable, writable, get?.name, set?.name,
        value && typeof value === "object" ? inspect(value) : value];
    });
    const descriptors = inspect(result);
    const initial = result.summary;
    result.child.seed = 37;
    return { events, descriptors, initial, updated: result.summary };
  } catch (error) {
    assert.equal(error, failure);
    return { events, threw: true };
  }
}

async function verifyNestedOperands(scratch) {
  const child = '{ seed: h.step("child"), get value() { return this.seed * 2; } }';
  const variants = {
    memberRead: `return {child: h.provider.item, get summary() { return this.child.seed; }};`,
    memberCall: `return {child: h.provider.read(), get summary() { return this.child.seed; }};`,
    shortCircuit: `return {child: {seed: 1}, flag: h.step("other") || h.step("outer"),
      get summary() { return this.child.seed; }};`,
    selected: `return {child: h.provider.read(), flag: h.step("other") || false,
      get summary() { return this.child.seed; }};`,
    separate: `return {child: h.provider.read(), other: h.provider.item,
      get summary() { return this.child.seed + this.other.seed; }};`,
    leading: `return {child: ${child}, get summary() { return this.child.value; }};`,
    between: `return {get first() { return this.child.seed; }, child: ${child}, get summary() { return this.child.value; }};`,
    siblings: `return {other: {get value() { return this.seed; }, seed: h.step("other")},
      child: ${child}, get summary() { return this.other.value + this.child.value; }};`,
    depth: `return {child: {inner: ${child}, seed: h.step("outer"), get value() { return this.inner.value + this.seed; }},
      get summary() { return this.child.value; }};`,
    wrapped: `return {child: h.wrap(${child}), get summary() { return this.child.value; }};`,
    arguments: `return {child: h.wrap(${child}, {seed: h.step("other"), get value() { return this.seed; }}),
      get summary() { return this.child.value; }};`,
    protected: `try { return {child: ${child}, get summary() { return this.child.value; }}; }
      catch (error) { return h.caught(error); }`,
    plain: `return {child: {seed: h.step("child")}, get summary() { return this.child.seed; }};`,
    observed: `const child = ${child}; h.observe(child);
      return {child, get summary() { return this.child.value; }};`,
  };
  let comparisons = 0;
  for (const [name, body] of Object.entries(variants)) {
    const text = `export function make(h) { ${body} }`;
    const source = join(scratch, `${name}.js`);
    writeFileSync(source, text);
    const { make: expected } = await import(`data:text/javascript,${encodeURIComponent(text)}`);
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const label = `${name}-${api}-${level}`;
      const output = join(scratch, label);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", `--target-api-version=${api}`,
        `--opt-level=${level}`, `--output=${abc}`, source]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts", "--workers", "8"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const row = records.find(record => record.source_status !== 2);
      assert.equal(row?.source_complete, true, `${label} ${JSON.stringify(row?.source_failure)}`);
      const { make: actual } = await import(pathToFileURL(join(output, row.source)));
      for (const fault of [null, "provider", "lookup", "child", "other", "outer", "wrap", "observe"]) {
        assert.deepEqual(observeNested(actual, fault), observeNested(expected, fault), `${label}/${fault}`);
        ++comparisons;
      }
    }
  }
  console.log(`${comparisons} nested object operand behavior comparisons`);
}

const scratch = mkdtempSync(join(build, "abcd-entry-object-accessors-"));
try {
  await verifyNestedOperands(scratch);
  verifyModule(await import(`data:text/javascript,${encodeURIComponent(moduleSource)}`));
  verifyScript(scriptSource);
  for (const [kind, source] of [["module", moduleSource], ["script", scriptSource]]) {
    const input = join(scratch, `${kind}.js`);
    writeFileSync(input, source);
    for (const level of [0, 1, 2]) {
      const output = join(scratch, `${kind}-${level}`);
      const abc = `${output}.abc`;
      const mode = kind === "module" ? ["--module"] : [];
      execFileSync(compiler, [...mode, "--merge-abc", `--opt-level=${level}`,
        "--extension=js", `--record-name=${kind}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--value-source", "--debug-artifacts", "--workers", "8"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const path = join(output, record.source);
      if (kind === "module") verifyModule(await import(pathToFileURL(path)));
      else verifyScript(readFileSync(path, "utf8"));
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
function fixture(consumer) {
  const expression = "[(entry = collection.map[keys[i]]).key, entry.value, entry.key]";
  const consumers = {
    statement: `const pair = ${expression}; output.push(pair);`,
    argument: `finish(${expression});`,
    member: `output.push(${expression});`,
    multiple: `output.push(${expression}); output.push(${expression});`,
    nested: `finish.accept(output.push(${expression}));`,
  };
  return `
export function make(collection, finish) {
  return function entries() {
    const output = [];
    const keys = Object.keys(collection.map);
    let entry;
    for (let i = 0; i < keys.length; ++i) {
      ${consumers[consumer]}
    }
    return finish(output);
  };
}`;
}

function run(make, count, fail, inheritedSetter, replacePush) {
  const marker = new Error("original exception");
  let trace = "";
  const event = name => {
    trace += name + ";";
    if (name === fail) throw marker;
  };
  const map = {};
  const push = Object.getOwnPropertyDescriptor(Array.prototype, "push");
  let changed = false;
  for (let i = 0; i < count; ++i) {
    Object.defineProperty(map, i, {
      enumerable: true,
      get() {
        event("entry");
        return {
          get key() { event("key"); return "key " + i; },
          get value() {
            event("value");
            if (replacePush && !changed) {
              changed = true;
              Object.defineProperty(Array.prototype, "push", {
                ...push, value(...args) { event("replacement"); return Reflect.apply(push.value, this, args); },
              });
            }
            return i;
          },
        };
      },
    });
  }
  const collection = {
    get map() { event("map"); return map; },
  };
  const finish = value => { event("finish"); trace += JSON.stringify(value) + ";"; return value; };
  Object.defineProperty(finish, "accept", {
    get() {
      event("get accept");
      return function (length) { event("accept"); assert.equal(this, finish); return length; };
    },
  });
  const entries = make(collection, finish);
  const descriptor = Object.getOwnPropertyDescriptor(Array.prototype, "2");
  let result, error;
  if (inheritedSetter) Object.defineProperty(Array.prototype, "2", {
    configurable: true,
    set() { event("inherited setter"); },
  });
  if (replacePush) Object.defineProperty(Array.prototype, "push", {
    configurable: true,
    get() {
      event("get push");
      return function (...args) { event("original push"); return Reflect.apply(push.value, this, args); };
    },
  });
  try {
    result = entries();
  } catch (caught) {
    error = caught === marker ? "marker" : caught.name;
  } finally {
    if (replacePush) Object.defineProperty(Array.prototype, "push", push);
    if (inheritedSetter) {
      if (descriptor) Object.defineProperty(Array.prototype, "2", descriptor);
      else delete Array.prototype[2];
    }
  }
  return { trace, result, error };
}

const sharedInputs = {
  shared: `export function read(source, selector) {
    let saved;
    const result = [saved = source.first, source.second][selector];
    return result === saved;
  }`,
  loop: `export function read(source, selector, count) {
    let saved, result;
    do {
      result = [saved = source.first, source.second][selector];
    } while (saved !== result && --count > 0);
    return result;
  }`,
  middle: `export function read(source, selector) {
    let saved;
    const result = [source.leading, saved = source.first, source.second][selector];
    return result === saved;
  }`,
  buffered: `export function read(source, selector) {
    let saved;
    const result = [9, saved = source.first, source.second][selector];
    return result === saved;
  }`,
  bufferedTail: `export function read(source, selector, count) {
    return [9, source.first, source.leading, count > 1 ? source.second : source.first][selector];
  }`,
};

function observeShared(read, index, count, failure, inheritedSetter) {
  const marker = new RangeError("shared element");
  const first = Symbol("first"), second = Symbol("second");
  let trace = "", iteration = 0;
  const event = name => {
    trace += `${name};`;
    if (name === failure) throw marker;
  };
  const source = {
    get leading() { event("leading"); return 9; },
    get first() { event(`first-${++iteration}`); return first; },
    get second() { event(`second-${iteration}`); return second; },
  };
  const selector = { [Symbol.toPrimitive]() { event(`key-${iteration}`); return index; } };
  const previous = Object.getOwnPropertyDescriptor(Array.prototype, "1");
  if (inheritedSetter) Object.defineProperty(Array.prototype, "1", {
    configurable: true,
    set() { event("inherited setter"); },
  });
  let value, error;
  try {
    const result = read(source, selector, count);
    value = result === first ? "first" : result === second ? "second" : result;
  } catch (caught) {
    error = caught === marker ? "marker" : caught.name;
  } finally {
    if (inheritedSetter) {
      if (previous) Object.defineProperty(Array.prototype, "1", previous);
      else delete Array.prototype[1];
    }
  }
  return { trace, value, error };
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-retained-array-"));
async function decompile(source, name, opt) {
  const input = join(scratch, `${name}.js`);
  const output = join(scratch, `${name}_${opt}`);
  const abc = `${output}.abc`;
  writeFileSync(input, source);
  execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`,
    "--extension=js", `--record-name=${name}`, `--output=${abc}`, input]);
  execFileSync(decompiler, [abc, output, "--workers", "8", "--debug-artifacts"]);
  const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
  const record = records.find(row => row.source_complete);
  assert.ok(record, JSON.stringify(records));
  return import(pathToFileURL(join(output, record.source)));
}

async function checkEarlySelectionInputs() {
  const entries = "table[item.side]?.left, table[item.side]?.left + table[item.side]?.width";
  const variants = {
    earlyLimit: `const bounds = [${entries}]; return points[bounds];`,
    indexedBounds: `const bounds = [${entries}]; return floor >= bounds[item.index] && floor <= bounds[item.otherIndex];`,
    repeatedKey: `const bounds = [${entries}]; return points[bounds] >= floor && points[bounds] <= ceiling;`,
    conditionalBounds: `if (item.enabled) { const bounds = [${entries}, table[item.side]?.right]; return points[bounds]; } return false;`,
    finalSelection: "const bounds = [item.fallback, table[item.side]?.width]; return points[bounds];",
    catchSelection: `try { const bounds = [${entries}]; return points[bounds]; } catch (error) { return error; }`,
  };
  function observe(run, enabled, rows, fault, point) {
    const trace = [];
    const marker = new Error("original early array error");
    const event = (name, value) => {
      trace.push(name);
      if (name === fault) throw marker;
      return value;
    };
    let reads = 0, keys = 0, previous;
    const row = {
      get left() { return event("left", reads); },
      get width() { return event("width", 4); },
      get right() { return event("right", 11); },
    };
    const table = {
      get current() { return event(`row ${++reads}`, rows[reads - 1] ? row : null); },
    };
    const item = {
      get enabled() { return event("enabled", enabled); },
      get side() { return event("side", "current"); },
      get fallback() { return event("fallback", 3); },
      get index() { return event("index", 0); },
      get otherIndex() { return event("other index", 1); },
    };
    const points = new Proxy({}, {get(_, key) { return event(String(key), point); }});
    const old = Object.getOwnPropertyDescriptor(Array.prototype, "toString");
    Object.defineProperty(Array.prototype, "toString", {...old, value() {
      assert.equal(Object.getPrototypeOf(this), Array.prototype);
      const properties = Object.keys(this).map(key => Object.getOwnPropertyDescriptor(this, key));
      trace.push([this.length, !previous || previous === this, properties]);
      previous = this;
      return event("key conversion", `point ${++keys}`);
    }});
    try {
      const result = run(table, item, points, 0, 4);
      return {trace, result: result === marker ? "caught" : result};
    } catch (error) {
      assert.equal(error, marker);
      return {trace, threw: true};
    } finally {
      Object.defineProperty(Array.prototype, "toString", old);
    }
  }
  let comparisons = 0;
  for (const [name, body] of Object.entries(variants)) {
    const source = `export function run(table, item, points, floor, ceiling) { ${body} }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    for (const opt of [0, 1, 2]) {
      const {run} = await decompile(source, name, opt);
      for (const enabled of [false, true]) for (const rows of [
        [true, true, true, true], [false, true, false, true], [true, false, true, false],
      ]) for (const fault of [null, "enabled", "side", "row 1", "row 2", "row 3", "left", "width",
                              "right", "fallback", "index", "other index", "key conversion", "point 1", "point 2"]) {
        for (const point of [-1, 2, 5]) {
          assert.deepEqual(observe(run, enabled, rows, fault, point), observe(original, enabled, rows, fault, point),
            `${name} O${opt} ${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkAssignmentInputs() {
  const observe = (open, initial, last, fault) => {
    const marker = new Error("argument observation");
    const events = [];
    const event = (name, value) => {
      events.push([name, value]);
      if (name === fault) throw marker;
    };
    const worker = {
      get postMessage() {
        event("property", api.read());
        return function (value, transfer) {
          assert.equal(this, worker);
          event("call", [value === last ? last : [value[0] === chunk, value[1]], transfer, api.read()]);
        };
      },
    };
    const chunk = {
      get buffer() {
        event("buffer", api.read());
        Object.defineProperty(worker, "postMessage", {value() { assert.fail("Reference read twice"); }});
        return "data";
      },
    };
    const api = open(worker, value => event("before", value), initial);
    let threw = false;
    try { api.push(chunk, last); }
    catch (error) { assert.equal(error, marker); threw = true; }
    return {events, saved: api.read(), threw};
  };
  let comparisons = 0;
  for (const [name, argumentsSource, before = ""] of [
    ["stored-array-argument", "[chunk, saved = last], [chunk.buffer]"],
    ["stored-direct-argument", "saved = last, [chunk.buffer]"],
    ["bypassed-store", "[chunk, last], [chunk.buffer]", "if (saved) saved = last;"],
  ]) {
    const source = `export function open(worker, notice, initial) {
      let saved = initial;
      return {read: () => saved, push: function(chunk, last) {
        if (saved) notice(!last);
        ${before}
        worker.postMessage(${argumentsSource});
      }};
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).open;
    for (const opt of [0, 1, 2]) {
      const {open} = await decompile(source, name, opt);
      for (const initial of [false, true]) for (const last of [false, true]) {
        for (const fault of [null, "before", "property", "buffer", "call"]) {
          assert.deepEqual(observe(open, initial, last, fault), observe(original, initial, last, fault),
            `${name} O${opt} initial=${initial} last=${last} fault=${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

async function checkMixedArrayBindings() {
  const observe = async (run, enters, count, fault, suspended, loop) => {
    const marker = new Error("iterator observation");
    const events = [];
    const event = (name, value) => {
      events.push([name, value]);
      if (name === fault) throw marker;
    };
    let index = 0, iteration = 0;
    const iterator = {
      get next() {
        event("next getter");
        return function () {
          assert.equal(this, iterator);
          const step = ++index;
          event("next", step);
          return {
            get done() { event("done", step); return step > count; },
            get value() { event("value", step); return step; },
          };
        };
      },
      get return() {
        event("return getter");
        return function () {
          assert.equal(this, iterator);
          event("return");
          return {};
        };
      },
    };
    const iterable = {
      get [Symbol.iterator]() {
        event("iterator getter");
        return function () {
          assert.equal(this, iterable);
          event("iterator");
          index = 0;
          return iterator;
        };
      },
    };
    const input = suspended ? { then(resolve, reject) {
      event("await");
      if (fault === "rejection") reject(marker);
      else resolve(iterable);
    } } : iterable;
    const advance = () => {
      event("flag");
      return enters && ++iteration <= 2;
    };
    const use = (first, second) => event("use", [first, second]);
    try {
      return { events, result: await run(input, loop ? advance : enters, use) };
    } catch (caught) {
      assert.equal(caught, marker);
      return { events, threw: true };
    }
  };
  const forms = {
    branch: "if (flag) { let a, b; [a, b, shared] = INPUT; use(a, b); }",
    loop: "while (flag()) { let a, b; [a, b, shared] = INPUT; if (use(a, b)) break; }",
  };
  let comparisons = 0;
  for (const [name, body] of Object.entries(forms)) for (const suspended of [false, true]) {
    const source = `export ${suspended ? "async " : ""}function run(input, flag, use) {
      let shared = 0;
      ${body.replace("INPUT", suspended ? "await input" : "input")}
      return shared;
    }`;
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).run;
    for (const opt of [0, 1, 2]) {
      const { run } = await decompile(source, `mixed_${name}_${suspended}`, opt);
      for (const enters of [false, true]) for (const count of [0, 1, 2, 3]) {
        for (const fault of [undefined, "iterator getter", "iterator", "next getter", "next", "done",
          "value", "return getter", "return", "use", ...(suspended ? ["rejection"] : [])]) {
          const args = [enters, count, fault, suspended, name === "loop"];
          assert.deepEqual(await observe(run, ...args), await observe(original, ...args),
            `${name} O${opt} suspended=${suspended} enters=${enters} count=${count} fault=${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

try {
  console.log(`${await checkEarlySelectionInputs()} early array selection comparisons`);
  console.log(`${await checkAssignmentInputs()} assignment input comparisons`);
  console.log(`${await checkMixedArrayBindings()} mixed array binding comparisons`);
  const statement = (await import(`data:text/javascript,${encodeURIComponent(fixture("statement"))}`)).make;
  for (const consumer of ["statement", "argument", "member", "multiple", "nested"]) {
    const source = fixture(consumer);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).make;
    for (const opt of [0, 1, 2]) {
      const { make } = await decompile(source, consumer, opt);
      for (const [count, inheritedSetter] of [[0, false], [1, false], [3, false], [1, true]]) {
        const replacePush = consumer !== "statement" && consumer !== "argument";
        const failures = [undefined, "map", "entry", "key", "value", "finish"];
        if (replacePush) failures.push("get push", "original push", "replacement");
        if (consumer === "nested") failures.push("get accept", "accept");
        for (const fail of failures) {
          const expected = run(original, count, fail, inheritedSetter, replacePush);
          assert.ok(!expected.trace.includes("inherited setter"));
          if (!fail) assert.equal(expected.error, undefined);
          if (consumer === "member" && !fail && count > 0)
            assert.notDeepEqual(run(statement, count, fail, inheritedSetter, true), expected);
          assert.deepEqual(run(make, count, fail, inheritedSetter, replacePush), expected,
            `${consumer} O${opt} count=${count} failure=${fail}`);
        }
      }
    }
  }
  for (const count of [100, 200, 201, 400]) {
    const args = "out.push([(entry = input.map).key, entry.value, entry.key]);\n";
    const source = `export function make(out, input) { let entry;\n${args.repeat(count)}return out; }`;
    const { make } = await decompile(source, `scale_${count}`, 2);
    const out = [];
    assert.equal(make(out, { map: { key: "test", value: 42 } }), out);
    assert.deepEqual(out, Array.from({ length: count }, () => ["test", 42, "test"]));
  }
  let sharedCases = 0;
  for (const [name, source] of Object.entries(sharedInputs)) {
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).read;
    for (const opt of [0, 1, 2]) {
      const { read } = await decompile(source, name, opt);
      for (const index of name === "bufferedTail" ? [0, 1, 2, 3] : [0, 1, 2]) for (const count of [1, 3]) {
        for (const failure of [undefined, "leading", "first-1", "second-1", "key-1", "first-2"]) {
          for (const inheritedSetter of [false, true]) {
            const expected = observeShared(original, index, count, failure, inheritedSetter);
            assert.ok(!expected.trace.includes("inherited setter"));
            assert.deepEqual(observeShared(read, index, count, failure, inheritedSetter), expected,
              `${name} O${opt} index=${index} count=${count} failure=${failure}`);
            ++sharedCases;
          }
        }
      }
    }
  }
  for (const count of [200, 201, 400]) {
    const statements = "result = [saved = source.first, source.second][selector]; total += +(result === saved);\n";
    const source = `export function read(source, selector) { let saved, result, total = 0;\n${statements.repeat(count)}return total; }`;
    const { read } = await decompile(source, `shared_scale_${count}`, 2);
    let first = 0, second = 0;
    assert.equal(read({ get first() { return ++first; }, get second() { return -(++second); } }, 0), count);
    assert.deepEqual([first, second], [count, count]);
  }
  console.log(`${sharedCases} shared array-input comparisons`);
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

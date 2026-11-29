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
};
const buffered = `export function read(source, selector) {
  let saved;
  const result = [9, saved = source.first, source.second][selector];
  return result === saved;
}`;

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
async function decompile(source, name, opt, throwingAllocation = false) {
  const input = join(scratch, `${name}.js`);
  const output = join(scratch, `${name}_${opt}`);
  const abc = `${output}.abc`;
  writeFileSync(input, source);
  execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`,
    "--extension=js", `--record-name=${name}`, `--output=${abc}`, input]);
  execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
  const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
  if (throwingAllocation) {
    // A buffered allocation may throw before either getter. Delaying it to
    // completion would move that exception across observable operations.
    const refused = records.find(row => row.source_status === 3);
    assert.equal(refused?.source_failure?.evaluation?.input_check, 8, JSON.stringify(records));
    return;
  }
  const record = records.find(row => row.source_complete);
  assert.ok(record, JSON.stringify(records));
  return import(pathToFileURL(join(output, record.source)));
}

try {
  const statement = (await import(`data:text/javascript,${encodeURIComponent(fixture("statement"))}`)).make;
  for (const consumer of ["statement", "argument", "member", "multiple", "nested"]) {
    const source = fixture(consumer);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).make;
    for (const opt of [0, 2]) {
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
    for (const opt of [0, 2]) {
      const { read } = await decompile(source, name, opt);
      for (const index of [0, 1, 2]) for (const count of [1, 3]) {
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
  for (const opt of [0, 2]) await decompile(buffered, "buffered", opt, true);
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

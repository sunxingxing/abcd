import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
const mutual = `
  function first(n) {
    try { return n ? second(n - 1) : call(seed); }
    catch (error) { return fallback("first", error); }
  }
  function second(n) {
    try { return n ? first(n - 1) : call(seed); }
    catch (error) { return fallback("second", error); }
  }`;
const invoke = `
  try { return first(depth); }
  catch (error) { return fallback("make", error); }`;
const cases = {
  mutual: mutual + invoke,
  argumentSnapshot: mutual + `
    try { return first(arguments.length === 4 ? depth : 0); }
    catch (error) { return fallback("make", error); }`,
  block: "{" + mutual + invoke + "}",
  escaping: mutual + `
    try { call(null); return first; }
    catch (error) { return fallback("make", error); }`,
  early: `
    function read() {
      try { return call(late); }
      catch (error) { return fallback("read", error); }
    }
    try {
      if (depth) return read();
    } catch (error) { return fallback("make", error); }
    let late = seed;
    return read();`,
};
cases.earlyArgumentSnapshot = cases.early.replace("if (depth)", "if (arguments.length && depth)");

function check(original, recovered, depth, throws, rethrows) {
  const seed = {}, thrown = {}, rethrown = {};
  const run = make => {
    const trace = [];
    const call = value => {
      trace.push(value);
      if (value !== null && throws) throw thrown;
      return value;
    };
    const fallback = (site, error) => {
      trace.push(site, error instanceof ReferenceError ? ReferenceError : error);
      if (rethrows) throw rethrown;
      return seed;
    };
    try {
      const result = make(seed, call, fallback, depth);
      return [typeof result === "function" ? result(depth) : result, trace];
    } catch (error) {
      return [error, trace];
    }
  };
  const expected = run(original);
  const actual = run(recovered);
  assert.equal(actual[0], expected[0]);
  assert.equal(actual[1].length, expected[1].length);
  for (let i = 0; i < actual[1].length; ++i) assert.equal(actual[1][i], expected[1][i]);
  return expected[1];
}

async function checkWorker(entry, fault) {
  const events = [];
  const marker = {};
  const event = (name, value) => {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const input = {
    ready() { return event("ready"); },
    get value() {
      return event("value", { [Symbol.toPrimitive]() { return event("convert", 5); } });
    },
    recover(error) { assert.equal(error, marker); return event("recover", "caught"); },
  };
  return [await entry(input), events];
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-phased-capture-"));
try {
  for (const [name, body] of Object.entries(cases)) {
    const source = `export function make(seed, call, fallback, depth) { ${body} }`;
    const { make: original } = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const file = join(scratch, `${name}.js`);
    writeFileSync(file, source);
    for (const opt of [0, 2]) {
      const out = join(scratch, `${name}_${opt}`);
      execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`, "--extension=js",
        `--record-name=${name}`, `--output=${out}.abc`, file]);
      execFileSync(decompiler, [`${out}.abc`, out, "--value-source", "--workers", "8"]);
      const { records } = JSON.parse(readFileSync(join(out, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const { make } = await import(pathToFileURL(join(out, record.source)));
      for (const depth of [0, 1, 2, 3])
        for (const throws of [false, true])
          for (const rethrows of [false, true]) {
            const trace = check(original, make, depth, throws, rethrows);
            if (name.startsWith("early") && depth) assert.ok(trace.includes(ReferenceError));
          }
      if (name === "escaping") {
        const first = {}, second = {};
        const identity = value => value;
        const unexpected = (site, error) => { throw error; };
        const readFirst = make(first, identity, unexpected, 0);
        const readSecond = make(second, identity, unexpected, 0);
        assert.notEqual(readFirst, readSecond);
        assert.equal(readFirst(3), first);
        assert.equal(readSecond(3), second);
      }
    }
  }
  const worker = `
    export async function entry(input) {
      try { await input.ready(); return later(input.value); }
      catch (error) { return input.recover(error); }
    }
    function other(input) { "use concurrent"; return input; }
    function later(input) { "use concurrent"; return input + 7; }
  `;
  const sendable = `
    class SendableCell { constructor() { "use sendable"; } }
    export function klass() { return SendableCell; }
  `;
  const hook = "__abcdCaptureWorker";
  for (const [name, source] of Object.entries({
    ordinary: worker,
    phased: worker + `try { globalThis.${hook}(entry); } catch (error) { globalThis.${hook}(error); }`,
    sendableBefore: sendable + worker,
    sendableAfter: worker + sendable,
  })) {
    const observed = [];
    globalThis[hook] = value => observed.push(value);
    try {
      const original = await import(`data:text/javascript,${encodeURIComponent(source)}`);
      assert.deepEqual(observed.splice(0), name === "phased" ? [original.entry] : []);
      const input = join(scratch, `${name}.ts`);
      writeFileSync(input, source);
      for (const opt of [0, 2]) {
        const out = join(scratch, `${name}_${opt}`);
        execFileSync(compiler, ["--module", "--merge-abc", "--extension=ts", "--target-api-version=18",
          `--opt-level=${opt}`, `--output=${out}.abc`, input]);
        execFileSync(decompiler, [`${out}.abc`, out, "--value-source", "--workers", "8"]);
        const {records} = JSON.parse(readFileSync(join(out, "manifest.json"), "utf8"));
        const record = records.find(row => row.source_status !== 2);
        assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
        const text = readFileSync(join(out, record.source), "utf8");
        const recovered = await import(`data:text/javascript,${encodeURIComponent(text)}#${name}-${opt}`);
        assert.deepEqual(observed.splice(0), name === "phased" ? [recovered.entry] : []);
        for (const fault of [null, "ready", "value", "convert"])
          assert.deepEqual(await checkWorker(recovered.entry, fault), await checkWorker(original.entry, fault),
              `${name}/O${opt}/${fault}`);
        if (original.klass) {
          assert.match(text, /"use sendable";/);
          const first = recovered.klass();
          assert.equal(first.name, original.klass().name);
          assert.equal(recovered.klass(), first);
          assert.ok(new first() instanceof first);
        }
      }
    } finally {
      delete globalThis[hook];
    }
  }
  // A real observer before the ordinary initializer still sees the TDZ when
  // the same module also installs a Sendable environment.
  const observedEarly = sendable + `
    export function entry() {
      try { return late; }
      catch (error) { return error.name; }
    }
    export const early = globalThis.${hook}(entry);
    const late = 19;
  `;
  globalThis[hook] = callback => callback();
  try {
    const input = join(scratch, "sendable-observed.ts");
    writeFileSync(input, observedEarly);
    for (const opt of [0, 2]) {
      const out = join(scratch, `sendable-observed-${opt}`);
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=ts", "--target-api-version=18",
        `--opt-level=${opt}`, `--output=${out}.abc`, input]);
      execFileSync(decompiler, [`${out}.abc`, out, "--value-source", "--workers", "8"]);
      const {records} = JSON.parse(readFileSync(join(out, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, JSON.stringify(record));
      const text = readFileSync(join(out, record.source), "utf8");
      const recovered = await import(`data:text/javascript,${encodeURIComponent(text)}#early-${opt}`);
      assert.equal(recovered.early, "ReferenceError");
      assert.equal(recovered.entry(), 19);
    }
  } finally {
    delete globalThis[hook];
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

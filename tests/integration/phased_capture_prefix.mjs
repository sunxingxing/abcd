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
      execFileSync(decompiler, [`${out}.abc`, out, "--value-source"]);
      const { records } = JSON.parse(readFileSync(join(out, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const { make } = await import(pathToFileURL(join(out, record.source)));
      for (const depth of [0, 1, 2, 3])
        for (const throws of [false, true])
          for (const rethrows of [false, true]) {
            const trace = check(original, make, depth, throws, rethrows);
            if (name === "early" && depth) assert.ok(trace.includes(ReferenceError));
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
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

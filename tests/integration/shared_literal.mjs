// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
const fixtures = {
  independent: `
    let shared;
    const first = { fixed: 1, item: (shared = { fields: { id: 1 } }) };
    observe(first);
    return { fixed: 2, item: shared };
  `,
  nested: `
    let shared;
    const first = { fixed: 1, outer: { fixed: 2,
      item: (shared = { fields: { id: 1 } }), tail: tick("tail") } };
    observe(first.outer);
    return { fixed: 3, item: shared };
  `,
  fields: `
    let shared;
    const first = { fixed: 1, item: (shared = tick("value")),
      tail: tick("tail"), other: shared, again: shared };
    observe(first);
    return { fixed: 2, item: first.other };
  `,
  caught: `
    let shared;
    try {
      const first = { fixed: 1, item: (shared = { id: 1 }), tail: tick("tail") };
      observe(first);
      return { fixed: 2, item: shared };
    } catch (error) {
      return { error, item: shared };
    }
  `,
};

function run(share, fixture, failure) {
  const trace = [];
  const token = {};
  let saved;
  let captured;
  function tick(key) {
    trace.push(key);
    if (failure === key) throw token;
    if (key === "tail") return 42;
    return saved = { id: 1 };
  }
  function observe(container) {
    trace.push("observe");
    const { value, writable, enumerable, configurable } =
      Object.getOwnPropertyDescriptor(container, "item");
    assert.ok(writable && enumerable && configurable);
    const keys = Object.keys(container);
    assert.deepEqual(keys, fixture === "independent" ? ["fixed", "item"]
      : fixture === "fields" ? ["fixed", "item", "tail", "other", "again"]
        : ["fixed", "item", "tail"]);
    if (fixture === "fields") {
      assert.equal(container.other, value);
      assert.equal(container.again, value);
      assert.equal(saved, value);
    }
    captured = value;
    value.mutated = true;
    if (failure === "observe") throw token;
  }

  // A staged write must update an own data property and avoid this inherited
  // setter. An effect that throws before publication must leave observers out.
  const previous = Object.getOwnPropertyDescriptor(Object.prototype, "item");
  Object.defineProperty(Object.prototype, "item", { configurable: true, set() {
    assert.fail("inherited setter");
  } });
  try {
    const value = share(observe, tick);
    if (captured) assert.equal(value.item, captured);
    if (value.error) assert.equal(value.error, token);
    return { trace, value };
  } catch (error) {
    assert.equal(error, token);
    return { trace, thrown: true };
  } finally {
    if (previous) Object.defineProperty(Object.prototype, "item", previous);
    else delete Object.prototype.item;
  }
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-shared-literal-"));
try {
  for (const [fixture, body] of Object.entries(fixtures)) {
    const original = `export function share(observe, tick) {\n${body}\n}\n`;
    const reference = (await import(`data:text/javascript,${encodeURIComponent(original)}`)).share;
    const input = join(scratch, `${fixture}.js`);
    writeFileSync(input, original);
    for (const level of [0, 1, 2]) {
      const output = join(scratch, `${fixture}-${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${level}`,
        "--extension=js", `--record-name=${fixture}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--value-source"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const recovered = (await import(pathToFileURL(join(output, record.source)))).share;
      for (const failure of [null, "tail", "observe", "value"])
        assert.deepEqual(run(recovered, fixture, failure), run(reference, fixture, failure));
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

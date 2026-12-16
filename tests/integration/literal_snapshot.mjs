// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
const bodies = {
  array: `
    if (mode === "named") return target.accept(next());
    return target.accept([(first = map(next())), more() ? map(next()) : first]);
  `,
  object: `
    return target.accept({first: (first = map(next())), second: more() ? map(next()) : first});
  `,
  direct: `
    const send = target.accept;
    return send((first = map(next())), more() ? map(next()) : first);
  `,
};

function observe(create, form, chooseSecond, fault, mode) {
  const events = [];
  const faultValue = { fault };
  const values = [];
  let reads = 0;
  function step(name) {
    events.push(name);
    if (name === fault) throw faultValue;
  }
  const next = () => {
    step(`next${++reads}`);
    return reads;
  };
  const map = ordinal => {
    step(`map${ordinal}`);
    const value = { ordinal };
    values.push(value);
    return value;
  };
  const more = () => {
    step("predicate");
    values[0].observed = true;
    return chooseSecond;
  };
  const target = { get accept() {
    step("get");
    return function (...received) {
      step("call");
      assert.equal(this, form === "direct" ? undefined : target);
      if (mode === "named") {
        assert.deepEqual(received, [1]);
        return received;
      }
      if (form === "object") assert.deepEqual(Object.keys(received[0]), ["first", "second"]);
      const [first, second] = form === "object"
        ? [received[0].first, received[0].second]
        : form === "array" ? received[0] : received;
      assert.equal(first, values[0]);
      assert.equal(first.observed, true);
      assert.equal(second, values[chooseSecond ? 1 : 0]);
      return [first, second];
    };
  } };
  try {
    return { result: create(map, next, more)(target, mode), events };
  } catch (error) {
    assert.equal(error, faultValue);
    return { thrown: true, events };
  }
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-literal-snapshot-"));
try {
  for (const [form, body] of Object.entries(bodies)) {
    const original = `export function create(map, next, more) {
      return function run(target, mode) { let first; ${body} }
    }`;
    const reference = (await import(`data:text/javascript,${encodeURIComponent(original)}`)).create;
    const input = join(scratch, `${form}.js`);
    writeFileSync(input, original);
    for (const level of [0, 1, 2]) {
      const output = join(scratch, `${form}-${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${level}`,
        "--extension=js", `--record-name=${form}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--value-source"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const recovered = (await import(pathToFileURL(join(output, record.source)))).create;
      const modes = form === "array" ? ["named", "range"] : ["range"];
      for (const mode of modes) for (const second of [false, true]) {
        for (const fault of [null, "get", "next1", "map1", "predicate", "next2", "map2", "call"])
          assert.deepEqual(observe(recovered, form, second, fault, mode),
            observe(reference, form, second, fault, mode));
      }
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

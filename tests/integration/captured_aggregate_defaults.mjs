import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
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
export function scalar(callback = () => 2, flag = false, count = 2.75, label = "snow \\u2603", value = null) {
  return () => [callback, flag, count, label, value];
}
`;

function verify({ open, make, scalar }) {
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

const scratch = mkdtempSync(join(tmpdir(), "abcd-captured-aggregate-defaults-"));
try {
  verify(await import(`data:text/javascript,${encodeURIComponent(source)}`));
  const input = join(scratch, "defaults.js");
  writeFileSync(input, source);
  for (const level of [0, 2]) {
    const output = join(scratch, `result-${level}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${level}`,
      "--extension=js", "--record-name=defaults", `--output=${abc}`, input]);
    execFileSync(decompiler, [abc, output, "--value-source"]);
    const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
    const record = records.find(row => row.source_complete);
    assert.ok(record, JSON.stringify(records));
    verify(await import(pathToFileURL(join(output, record.source))));
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

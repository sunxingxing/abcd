import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
const source = `
export function convert(value, types, ready, transform, warn, fallback) {
  switch (value.kind) {
    case types.A:
    case types.B:
    case types.C:
      if (ready.first) {
        try { return transform(value, false); }
        catch (error) { warn(typeof value, error.message); }
      } else warn(typeof value, "first disabled");
    case types.D:
    case types.E:
      if (ready.second) {
        try { return transform(value, true); }
        catch (error) { warn(typeof value, error.message); }
      } else warn(typeof value, "second disabled");
    case types.F:
      return fallback(value);
    default:
      for (let i = 0; i < value.count; ++i) {
        if (warn("step", i)) break;
      }
      return value.kind;
  }
}
`;

function run(convert, kind, readiness, reject, fail) {
  const events = [];
  const token = Symbol("outer exception");
  function event(name, ...details) {
    events.push([name, ...details]);
    if (name === fail) throw token;
  }
  const types = {};
  for (const key of "ABCDEF") {
    Object.defineProperty(types, key, { get() { event("case " + key); return key; } });
  }
  const value = { get kind() { event("kind"); return kind; }, count: 3 };
  const ready = {
    get first() { event("first"); return (readiness & 1) !== 0; },
    get second() { event("second"); return (readiness & 2) !== 0; },
  };
  const transform = (input, second) => {
    assert.equal(input, value);
    event(second ? "transform second" : "transform first");
    if (reject & (second ? 2 : 1)) {
      throw { get message() { event("error message"); return second ? "second" : "first"; } };
    }
    return second ? 20 : 10;
  };
  const warn = (...args) => { event("warn", ...args); return args[1] === 1 && Boolean(readiness & 1); };
  const fallback = input => { assert.equal(input, value); event("fallback"); return 30; };
  try {
    return { events, value: convert(value, types, ready, transform, warn, fallback) };
  } catch (error) {
    assert.equal(error, token);
    return { events, threw: true };
  }
}

const { convert: original } = await import(`data:text/javascript,${encodeURIComponent(source)}`);
const scratch = mkdtempSync(join(tmpdir(), "abcd-exception-forward-"));
try {
  const input = join(scratch, "dispatch.js");
  writeFileSync(input, source);
  for (const opt of [0, 2]) {
    const output = join(scratch, `output-${opt}`);
    const abc = `${output}.abc`;
    execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`,
      "--extension=js", "--record-name=dispatch", `--output=${abc}`, input]);
    execFileSync(decompiler, [abc, output, "--value-source"]);
    const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
    const record = records.find(row => row.source_complete);
    assert.ok(record, JSON.stringify(records));
    const { convert } = await import(pathToFileURL(join(output, record.source)));
    for (const kind of "ABCDEFZ") for (const ready of [0, 1, 2, 3]) for (const reject of [0, 1, 2, 3]) {
      for (const fail of [undefined, "case C", "case E", "first", "second", "warn", "fallback", "error message"]) {
        assert.deepEqual(run(convert, kind, ready, reject, fail), run(original, kind, ready, reject, fail),
          `O${opt} kind=${kind} ready=${ready} reject=${reject} failure=${fail}`);
      }
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

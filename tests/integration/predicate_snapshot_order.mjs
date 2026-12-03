import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler, build] = process.argv.slice(2);
const prefix = `
  const prior = prefs.get("setting", false);
  prefs.put("setting", !prior);
`;
const selected = `
  const after = prefs.get("setting", false);
  const changed = prior !== after;
  toast.show("" + (changed ? "switched" : "failed") + ", try again");
  return after;
`;
const variants = [
  ["plain", `export function run(toast, prefs) { ${prefix}${selected} }`],
  ["captured", `export function run(toast, prefs) { return () => { ${prefix}${selected} }; }`],
  ["caught", `export function run(toast, prefs) {
    try { ${prefix}${selected} } catch (error) { return error; }
  }`],
  ["argument", `export function run(toast, prefs) {
    ${prefix}
    let after;
    toast.show("" + (prior !== (after = prefs.get("setting", false)) ? "switched" : "failed") + ", try again");
    return after;
  }`],
];

function observe(run, variant, value, failure, replace) {
  const trace = [];
  const token = Symbol("exception identity");
  const object = { [Symbol.toPrimitive]() { trace.push("unexpected coercion"); throw token; } };
  const values = [[false, true], [true, true], [NaN, NaN], [-0, 0], [object, object], [object, false]];
  function step(event, ...args) {
    trace.push([event, ...args]);
    if (event === failure) throw token;
  }
  const toast = {
    get show() {
      step("show getter");
      return function (message) { step("show call", this === toast, message); };
    },
  };
  let reads = 0;
  const prefs = {
    get get() {
      const attempt = ++reads;
      step(`get ${attempt}`);
      return function (key, fallback) {
        step(`read ${attempt}`, this === prefs, key, fallback);
        if (attempt === 2 && replace) Object.defineProperty(toast, "show", {
          value(message) { step("replacement", this === toast, message); },
        });
        return values[value][attempt - 1];
      };
    },
    get put() {
      step("put getter");
      return function (key, next) { step("put call", this === prefs, key, next); };
    },
  };
  try {
    const result = run(toast, prefs);
    const returned = variant === "captured" ? result() : result;
    return { trace, returned: returned === object ? "input object" : returned === token ? "caught token" : returned };
  } catch (error) {
    assert.equal(error, token);
    return { trace, threw: true };
  }
}

const scratch = mkdtempSync(join(build, "abcd-predicate-snapshot-order-"));
try {
  for (const [name, source] of variants) {
    const input = join(scratch, `${name}.mjs`);
    writeFileSync(input, source);
    const original = await import(pathToFileURL(input));
    for (const level of [0, 2]) {
      const output = join(scratch, `${name}-${level}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${level}`,
        "--extension=js", `--record-name=${name}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts", "--value-source",
        "--language-source", "--workers", "8"]);
      const records = JSON.parse(readFileSync(join(output, "manifest.json"))).records
        .filter(row => row.source_status !== 2);
      assert.equal(records.length, 1, `${name} O${level}`);
      assert.equal(records[0].source_status, 0, JSON.stringify(records[0]));
      const file = join(output, records[0].source);
      const recovered = await import(pathToFileURL(file));
      if (name === "argument") {
        // With no intervening event, keep the second read's assignment within
        // the native argument. Moving it past the getter changes the callee.
        assert.match(readFileSync(file, "utf8"), /\.show\([^\n]*=\s*[^\n]*\.get\(/);
      }
      for (let value = 0; value < 6; ++value) for (const replace of [false, true]) {
        for (const failure of [null, "get 1", "read 1", "put getter", "put call",
          "get 2", "read 2", "show getter", "show call", "replacement"]) {
          assert.deepEqual(observe(recovered.run, name, value, failure, replace),
            observe(original.run, name, value, failure, replace),
            `${name} O${level} value=${value} replace=${replace} failure=${failure}`);
        }
      }
    }
  }
  console.log("predicate_snapshot_order_source_test passed 960 comparisons");
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

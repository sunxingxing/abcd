import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import vm from "node:vm";

const [decompiler, compiler] = process.argv.slice(2);
const attempt = "try { super(baseArg()); after(); } catch (e) { caught(e); }";
const fixtures = {
  swallowed: attempt,
  rethrown: "try { super(baseArg()); after(); } catch (e) { caught(e); throw e; }",
  read: attempt + " read(this);",
  protectedRead: `try { ${attempt} read(this); } catch (e) { outer(e); throw e; }`,
  alternatives: "try { if (alternate) super(baseArg()); else super(baseArg()); after(); } catch (e) { caught(e); }",
  finalizer: `try { ${attempt} } finally { finish(); }`,
  retry: "try { try { super(baseArg()); } catch (e) { caught(e); } read(this); } " +
    "catch (e) { if (alternate) throw e; super(baseArg()); }",
};

async function observe(source, fail, alternate, replace) {
  const trace = [];
  const sentinel = Object.freeze({});
  const actualArg = Object.freeze({});
  const replacement = Object.freeze({});
  let actual;
  const event = (name, detail) => {
    trace.push(detail === undefined ? name : [name, detail]);
    if (name === fail) throw sentinel;
  };
  const errorKind = error => error === sentinel ? "sentinel" : error?.name;
  function Target() {}
  const context = vm.createContext({
    Base: class {
      constructor(argument) {
        assert.equal(new.target, Target);
        assert.equal(argument, actualArg);
        event("base");
        actual = replace ? replacement : this;
        if (replace) return actual;
      }
    },
    baseArg() { event("argument"); return actualArg; },
    after() { event("after"); },
    caught(error) { event("catch", errorKind(error)); },
    read(receiver) { assert.equal(receiver, actual); event("read"); },
    outer(error) { event("outer", errorKind(error)); },
    finish() { event("finally"); },
  });
  const module = new vm.SourceTextModule(source, { context });
  await module.link(() => assert.fail("unexpected dependency"));
  await module.evaluate();
  let outcome = "receiver";
  try {
    assert.equal(Reflect.construct(module.namespace.Derived, [alternate], Target), actual);
  } catch (error) {
    outcome = errorKind(error);
    assert.ok(outcome === "sentinel" || outcome === "ReferenceError", error?.stack);
  }
  return { trace, outcome };
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-phased-receiver-joins-"));
let comparisons = 0;
try {
  for (const [name, body] of Object.entries(fixtures)) {
    const original = `export class Derived extends Base { constructor(alternate) { ${body} } }\n`;
    const input = join(scratch, name + ".js");
    writeFileSync(input, original);
    for (const opt of [0, 2]) {
      const output = join(scratch, `${name}-${opt}`);
      const abc = output + ".abc";
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js", "--target-api-version=18",
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      // A new successful super can make the earlier receiver snapshot stale.
      // Accept future recovery only if its traces pass the same oracle.
      if (name === "retry" && record?.source_status === 3) {
        assert.equal(record.source_failure.class, "unproved");
        continue;
      }
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const source = readFileSync(join(output, record.source), "utf8");
      for (const fail of ["", "argument", "base", "after", "catch", "read", "outer", "finally"])
        for (const alternate of [false, true]) for (const replace of [false, true]) {
          assert.deepEqual(await observe(source, fail, alternate, replace),
            await observe(original, fail, alternate, replace), `${name}/O${opt}/${fail}/${alternate}/${replace}`);
          ++comparisons;
        }
    }
  }
} finally {
  rmSync(scratch, { recursive: true, force: true });
}
console.log(`${comparisons} phased receiver behavior comparisons`);

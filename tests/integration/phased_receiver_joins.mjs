// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import vm from "node:vm";

const [decompiler, compiler] = process.argv.slice(2);
const attempt = "try { super(baseArg()); after(); } catch (e) { caught(e); }";
const receiverStores = "this.one = readField(); this.two = { left: readField(), right: assemble() };";
const fixtures = {
  swallowed: attempt,
  explicitReceiver: attempt + " return this;",
  guardedCopy: attempt + " const saved = this; if (alternate) read(saved); return saved;",
  rethrown: "try { super(baseArg()); after(); } catch (e) { caught(e); throw e; }",
  read: attempt + " read(this);",
  protectedRead: `try { ${attempt} read(this); } catch (e) { outer(e); throw e; }`,
  alternatives: "try { if (alternate) super(baseArg()); else super(baseArg()); after(); } catch (e) { caught(e); }",
  finalizer: `try { ${attempt} } finally { finish(); }`,
  retry: "try { try { super(baseArg()); } catch (e) { caught(e); } read(this); } " +
    "catch (e) { if (alternate) throw e; super(baseArg()); }",
  repeatedBinding: "while (again()) { super(baseArg()); try { observe(() => this); } catch (e) { caught(e); } }",
  repeatedAlternatives: "while (again()) { if (alternate) super(baseArg()); else super(baseArg()); " +
    "try { observe(() => this); } catch (e) { caught(e); } }",
  protectedBinding: "while (again()) { try { super(baseArg()); } catch (e) { caught(e); } } " +
    "const receiver = this; observe(() => this); return receiver;",
  repeatedSpread: "while (again()) { super(...spreadArgs()); }",
  repeatedSpreadAlternatives: "while (again()) { if (alternate) super(...spreadArgs()); else super(baseArg()); }",
  receiverStores: `try { super(baseArg()); ${receiverStores} } catch (e) { caught(e); }`,
  receiverStoresAfterCatch: `try { try { super(baseArg()); } catch (e) { caught(e); } ${receiverStores} } ` +
    "catch (e) { outer(e); throw e; }",
};

async function observe(source, fail, alternate, replace, steps, capture) {
  const trace = [];
  const sentinel = Object.freeze({});
  const actualArg = Object.freeze({});
  const replacement = {};
  let actual;
  let calls = 0;
  let branch = 0;
  const saved = [];
  const event = (name, detail) => {
    trace.push(detail === undefined ? name : [name, detail]);
    if (name === fail) throw sentinel;
  };
  const errorKind = error => error === sentinel ? "sentinel" : error?.name;
  const stores = {
    one: { set(value) { assert.equal(this, actual); assert.equal(value, actualArg); event("set one"); } },
    two: { set(value) {
      assert.equal(this, actual);
      assert.equal(value.left, actualArg);
      assert.equal(value.right, 42);
      event("set two");
    } },
  };
  function Target() {}
  const receiver = {get send() {
    event("get method");
    return function (value, tail) {
      assert.equal(this, receiver);
      assert.equal(value, actualArg);
      assert.equal(tail, null);
      event("call member");
    };
  }};
  const invoke = load => {
    const result = load();
    if (capture?.nested) result();
  };
  const context = vm.createContext({
    Base: class {
      constructor(argument) {
        assert.equal(new.target, Target);
        assert.equal(argument, actualArg);
        event(++calls === 1 ? "base" : "base again");
        actual = replace ? replacement : this;
        Object.defineProperties(actual, stores);
        if (capture) Object.defineProperty(actual, "payload", {configurable: true, get() {
          event("read payload");
          Object.defineProperty(receiver, "send", {configurable: true, value() {
            event("replacement method");
          }});
          return actualArg;
        }});
        if (replace) return actual;
      }
    },
    baseArg() { event("argument"); return actualArg; },
    spreadArgs() {
      event("spread operand");
      return {
        [Symbol.iterator]() {
          event("spread iterator");
          let yielded = false;
          return {
            next() {
              event(yielded ? "spread done" : "spread next");
              if (yielded) return { done: true };
              yielded = true;
              return { value: actualArg, done: false };
            },
          };
        },
      };
    },
    again() { event("test"); return steps-- > 0; },
    after() { event("after"); },
    caught(error) { event("catch", errorKind(error)); },
    read(receiver) { assert.equal(receiver, actual); event("read"); },
    readField() { event("field"); return actualArg; },
    assemble() { event("assemble"); return 42; },
    observe(load) { assert.equal(load(), actual); event("observe"); },
    keep(load) { event("keep"); saved.push(load); if (capture?.immediate) invoke(load); },
    initialize() { event("initialize"); return capture.branches[branch++]; },
    receiver,
    methodKey() { event("method key"); return "send"; },
    payloadKey() { event("payload key"); return "payload"; },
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
  const delayed = [];
  if (capture && !capture.immediate) for (const load of saved) {
    try { invoke(load); delayed.push("complete"); }
    catch (error) { delayed.push(errorKind(error)); }
  }
  return { trace, outcome, delayed };
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-phased-receiver-joins-"));
let comparisons = 0;
try {
  for (const [name, body] of Object.entries(fixtures)) {
    const spread = name === "repeatedSpread" || name === "repeatedSpreadAlternatives";
    const repetition = spread || name === "repeatedBinding" || name === "repeatedAlternatives" || name === "protectedBinding";
    const original = `export class Derived extends Base { constructor(alternate) { ${body} } }\n`;
    const input = join(scratch, name + ".js");
    writeFileSync(input, original);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, `${name}-${opt}`);
      const abc = output + ".abc";
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js", "--target-api-version=18",
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      // A new super can make an old snapshot stale. A caught binding failure
      // also requires the exact catch snapshot, independently of call order.
      if ((name === "retry" || name === "protectedBinding") && record?.source_status === 3) {
        assert.equal(record.source_failure.class, "unproved");
        continue;
      }
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const source = readFileSync(join(output, record.source), "utf8");
      const failures = repetition ? ["", "argument", "base", "base again", "test", "observe", "catch"] :
        ["", "argument", "base", "after", "catch", "read", "outer", "finally"];
      if (spread) failures.push("spread operand", "spread iterator", "spread next", "spread done");
      if (name === "receiverStores" || name === "receiverStoresAfterCatch")
        failures.push("field", "assemble", "set one", "set two");
      for (const steps of repetition ? [0, 1, 2, 3] : [0])
        for (const fail of failures)
          for (const alternate of [false, true]) for (const replace of [false, true]) {
            assert.deepEqual(await observe(source, fail, alternate, replace, steps),
              await observe(original, fail, alternate, replace, steps),
              `${name}/O${opt}/${steps}/${fail}/${alternate}/${replace}`);
            ++comparisons;
          }
    }
  }
  const captures = [
    ["named", "receiver.send(this.payload, null)", true],
    ["computed", "receiver[methodKey()](this[payloadKey()], null)", true],
    ["nested", "() => receiver.send(this.payload, null)", true],
    ["beforeCheck", "receiver.send(this.payload, null)", false],
  ];
  let captureComparisons = 0;
  for (const [name, expression, check] of captures) {
    const original = `export class Derived extends Base { constructor() {
      while (again()) {
        if (initialize()) super(baseArg());
        else {
          ${check ? "read(this);" : ""}
          const call = () => ${expression};
          keep(call);
        }
      }
    } }`;
    const input = join(scratch, `capture-${name}.js`);
    writeFileSync(input, original);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, `capture-${name}-${opt}`), abc = output + ".abc";
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js", "--target-api-version=18",
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
      const {records} = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      if (!check && record?.source_status === 3) {
        assert.ok(record.source_failure.causes.some(cause =>
          cause.domain.endsWith("::CallReferenceError") && cause.value === 1));
        continue;
      }
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const source = readFileSync(join(output, record.source), "utf8");
      for (const branches of [[false, true], [true, false], [true, false, false], [true, false, true]]) {
        for (const immediate of [false, true]) for (const replace of [false, true]) {
          const capture = {branches, immediate, nested: name === "nested"};
          for (const fail of ["", "base", "read", "keep", "get method", "method key", "payload key", "read payload", "call member"]) {
            assert.deepEqual(
              await observe(source, fail, false, replace, branches.length, capture),
              await observe(original, fail, false, replace, branches.length, capture),
              `${name}/O${opt}/${branches}/${immediate}/${replace}/${fail}`);
            ++captureComparisons;
          }
        }
      }
    }
  }
  console.log(`${captureComparisons} capture comparisons after a receiver guard`);
} finally {
  rmSync(scratch, { recursive: true, force: true });
}
console.log(`${comparisons} phased receiver behavior comparisons`);

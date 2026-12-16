// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { copyFileSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";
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
function recover(name, input, level, api) {
  const output = join(scratch, `${name}-${level}`);
  const abc = `${output}.abc`;
  execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${level}`,
    "--extension=js", ...(api ? [`--target-api-version=${api}`] : []),
    `--record-name=${name}`, `--output=${abc}`, input]);
  execFileSync(decompiler, [abc, output, "--debug-artifacts", "--value-source",
    "--language-source", "--workers", "8"]);
  const records = JSON.parse(readFileSync(join(output, "manifest.json"))).records
    .filter(row => row.source_status !== 2);
  assert.equal(records.length, 1, `${name} O${level}`);
  assert.equal(records[0].source_status, 0, JSON.stringify(records[0]));
  return join(output, records[0].source);
}

function observeDeferred(make, setLogger, flag, replacement, failure, early) {
  const trace = [];
  const token = Symbol("exception identity");
  const step = event => {
    trace.push(event);
    if (event === failure) throw token;
  };
  const log = {
    get info() {
      step("lookup");
      return function (tag, text) {
        assert.equal(this, log);
        step("call");
        return [tag, text];
      };
    },
  };
  const owner = {
    get flag() {
      step("flag");
      if (replacement) Object.defineProperty(log, "info", {
        value(tag, text) {
          assert.equal(this, log);
          step("replacement");
          return [tag, text];
        },
      });
      return flag;
    },
    caught(error) {
      assert.equal(this, owner);
      step("caught");
      if (error === token) return "caught token";
      assert.ok(error instanceof ReferenceError);
      return "caught TDZ";
    },
  };
  const report = () => { step("report"); return "reported"; };
  const reply = { get kind() { step("kind"); return "kind"; } };
  const invoke = run => run(owner, report, reply);
  setLogger(log);
  let result;
  try {
    const run = make(fn => { if (early) result = invoke(fn); });
    if (!early) result = invoke(run);
  } catch (error) {
    assert.equal(error, token);
    result = "threw token";
  }
  return { trace, result };
}

async function verifyDeferredSnapshots() {
  const dependency = join(scratch, "log.mjs");
  writeFileSync(dependency, "export let logger; export function setLogger(log) { logger = log; }");
  const { setLogger } = await import(pathToFileURL(dependency));
  let count = 0;
  for (const [name, yes] of [["deferred", '"yes"'], ["deferred-call", "report()"],
    ["deferred-optional", "reply?.kind"]]) {
    const input = join(scratch, `${name}.mjs`);
    writeFileSync(input, `import { logger } from "./log.mjs";
      export function make(expose) {
        const run = function(owner, report, reply) {
          try {
            const value = owner.flag;
            return logger.info(tag, "reported " + (value ? ${yes} : "no") + ".");
          } catch (error) { return owner.caught(error); }
        };
        expose(run);
        let tag = "map";
        return run;
      }`);
    const original = await import(pathToFileURL(input));
    for (const level of [0, 1, 2]) {
      const file = recover(name, input, level);
      const recoveredLog = join(dirname(file), "log.mjs");
      copyFileSync(dependency, recoveredLog);
      const recovered = await import(pathToFileURL(file));
      const recoveredDependency = await import(pathToFileURL(recoveredLog));
      // An early invocation reaches the getter before the checked TDZ read.
      // Re-evaluating the getter inside the ternary would miss that event.
      assert.deepEqual(observeDeferred(recovered.make, recoveredDependency.setLogger,
        true, false, null, true), { trace: ["flag", "lookup", "caught"], result: "caught TDZ" });
      for (const flag of [false, true]) for (const replacement of [false, true])
        for (const early of [false, true]) for (const failure of [null, "flag", "lookup", "caught",
          "report", "kind", "call", "replacement"]) {
          const args = [flag, replacement, failure, early];
          assert.deepEqual(observeDeferred(recovered.make, recoveredDependency.setLogger, ...args),
            observeDeferred(original.make, setLogger, ...args),
            `${name} O${level} flag=${flag} replacement=${replacement} early=${early} failure=${failure}`);
          ++count;
        }
    }
  }
  return count;
}

function observePostfix(make, representation, early, failure) {
  const trace = [];
  const token = {};
  const step = (event, ...args) => {
    trace.push([event, ...args]);
    if (event === failure) throw token;
  };
  const invoke = label => function (value, flag) {
    step(label, this === owner, value, flag);
    return flag ? value : 0;
  };
  const owner = {
    get accept() { step("lookup"); return invoke("call"); },
    argument(flag) { step("argument", flag); return flag; },
    other(value) { step("other", value); },
  };
  const initial = representation === "object" ? {
    valueOf() {
      step("conversion");
      Object.defineProperty(owner, "accept", { value: invoke("replacement") });
      return 3;
    },
  } : representation === "bigint" ? 3n : 3;
  const call = (run, flag) => {
    try { trace.push(["result", run(flag)]); }
    catch (error) { trace.push([error === token ? "token" : error.name]); }
  };
  const run = make(owner, fn => { if (early) call(fn, true); }, initial);
  for (const flag of [true, false, true]) call(run, flag);
  return trace;
}

async function verifyPostfixSnapshots() {
  let count = 0;
  for (const [name, update, flag] of [
    ["postfix-snapshot", "counter++", "flag"],
    ["postfix-next-argument", "counter--", "owner.argument(flag)"],
  ]) {
    const input = join(scratch, name + ".mjs");
    writeFileSync(input, `export function make(owner, expose, initial) {
      function run(flag) {
        const result = owner.accept(${update}, ${flag});
        if (result) owner.other(result);
        return result;
      }
      expose(run);
      let counter = initial;
      return run;
    }`);
    const original = await import(pathToFileURL(input));
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const recovered = await import(pathToFileURL(recover(`${name}-api${api}`, input, level, api)));
      assert.deepEqual(observePostfix(recovered.make, "number", true, null).slice(0, 2),
        [["lookup"], ["ReferenceError"]]);
      for (const representation of ["number", "bigint", "object"]) for (const early of [false, true])
        for (const failure of [null, "lookup", "conversion", "argument", "call", "replacement", "other"]) {
          const args = [representation, early, failure];
          assert.deepEqual(observePostfix(recovered.make, ...args), observePostfix(original.make, ...args),
            `${name} API${api} O${level} ${args.join(" ")}`);
          ++count;
        }
    }
  }
  return count;
}

async function verifyNestedSnapshots() {
  let count = 0;
  const cases = [
    ["plain-nested-test", "target", "later.value, text", "typeof saved", true],
    ["member-nested-test", "target.get", "later.value, later.inner.more, text", "typeof (typeof saved)", true],
    ["no-intervening-read", "target", "0, text", "typeof saved", true],
    ["non-test-result", "target", "later.value, text", "typeof saved", false],
  ];
  for (const [name, callee, args, spelling, test] of cases) {
    const input = join(scratch, name + ".mjs");
    writeFileSync(input, `export function run(read, target, later) {
      const saved = read();
      const text = ${spelling};
      const result = ${callee}(${args});
      ${test ? "return result === undefined ? saved : result;" : "return [saved, result];"}
    }`);
    const original = await import(pathToFileURL(input));
    for (const api of [18, 24]) for (const level of [0, 1, 2]) {
      const recovered = await import(pathToFileURL(recover(name + "-api" + api, input, level, api)));
      for (const empty of [false, true]) for (const replace of [false, true]) {
        for (const failure of [null, "read", "lookup", "later", "inner", "more", "call", "replacement"]) {
          const observe = run => {
            const events = [];
            const token = Symbol("exception");
            const saved = Object.freeze({ name: "saved" });
            const step = (event, ...values) => {
              events.push([event, ...values]);
              if (event === failure) throw token;
            };
            const call = function (...arguments_) {
              assert.equal(this, callee === "target" ? undefined : target);
              step("call", ...arguments_);
              return empty ? undefined : "returned";
            };
            const target = callee === "target" ? call : { get get() { step("lookup"); return call; } };
            const read = () => { step("read"); return saved; };
            const later = {
              get value() {
                step("later");
                if (replace && callee !== "target")
                  Object.defineProperty(target, "get", { value() { step("replacement"); } });
                return 1;
              },
              get inner() { step("inner"); return { get more() { step("more"); return 2; } }; },
            };
            const describe = value => value === saved ? "original result" : value;
            try {
              const result = run(read, target, later);
              return { events, result: Array.isArray(result) ? result.map(describe) : describe(result) };
            } catch (error) {
              assert.equal(error, token);
              return { events, threw: failure };
            }
          };
          assert.deepEqual(observe(recovered.run), observe(original.run),
            `${name} API${api} O${level} empty=${empty} replace=${replace} failure=${failure}`);
          ++count;
        }
      }
    }
  }
  return count;
}

try {
  for (const [name, source] of variants) {
    const input = join(scratch, `${name}.mjs`);
    writeFileSync(input, source);
    const original = await import(pathToFileURL(input));
    for (const level of [0, 1, 2]) {
      const file = recover(name, input, level);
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
  const deferred = await verifyDeferredSnapshots();
  const postfix = await verifyPostfixSnapshots();
  const nested = await verifyNestedSnapshots();
  console.log(`predicate_snapshot_order_source_test passed ${960 + deferred + postfix + nested} comparisons`);
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [decompiler, compiler] = process.argv.slice(2);
function fixture(count, construct) {
  const checks = Array.from({ length: count }, (_, i) => `!!desc.flag${i}, `).join("");
  return `
export function make(service, types, receiver) {
  return function add(name) {
    const desc = service.rpc[name];
    return receiver.accept(${construct ? "new " : ""}types.Factory.build(
      this, receiver, name, desc.before, ${checks}desc.after));
  };
}`;
}

function run(make, count, input, fail, mode) {
  const events = [];
  const marker = new Error("original exception");
  const self = {};
  const receiver = {};
  function event(name, ...args) {
    events.push([name, ...args]);
    if (name === fail) throw marker;
  }
  Object.defineProperty(receiver, "accept", {
    configurable: true,
    get() {
      event("outer getter");
      if (mode === "noncallable") return 0;
      return function (value) {
        event("outer call", this === receiver);
        return value;
      };
    },
  });
  const replace = () => Object.defineProperty(receiver, "accept", {
    value() { event("replacement"); return "wrong"; },
  });
  const values = [undefined, null, false, 0, NaN, "", 1, "x", {
    [Symbol.toPrimitive]() { event("unexpected coercion"); return 0; },
  }];
  const desc = {
    get before() { event("before"); return "prefix"; },
    get after() { event("after"); return "suffix"; },
  };
  for (let i = 0; i < count; ++i) Object.defineProperty(desc, `flag${i}`, {
    get() {
      event(`flag${i}`);
      if (mode === "replace" && i === 0) replace();
      return values[(input + i) % values.length];
    },
  });
  function child(callSelf, object, name, ...args) {
    const payload = {
      constructor: new.target === child,
      member: this === factory,
      inputs: [callSelf === self, object === receiver, name, ...args],
    };
    event("child call", payload);
    return payload;
  }
  const factory = { get build() { event("child getter"); return child; } };
  const types = { get Factory() { event("factory getter"); return factory; } };
  const service = { get rpc() { event("rpc getter"); return { value: desc }; } };
  try {
    return { events, result: make(service, types, receiver).call(self, "value") };
  } catch (error) {
    return { events, error: error === marker ? "marker" : error.name };
  }
}

async function checkOptionalResultArguments(directory) {
  const observe = (run, configure, state, fault) => {
    const trace = [];
    const marker = {};
    const mark = (name, value) => {
      trace.push(name);
      if (name === fault) throw marker;
      return value;
    };
    const picked = [null, null, undefined, false, 0, 23, "absent method"][state];
    const child = {
      get field() { return mark("field", picked); },
      get read() {
        return mark("read", state === 6 ? undefined : function () {
          assert.equal(this, child);
          return mark("child call", picked);
        });
      },
    };
    const sink = {get send() {
      return mark("lookup", function (...args) {
        assert.equal(this, sink);
        return mark("call", args);
      });
    }};
    const other = {send(...args) { assert.equal(this, other); return mark("replacement", args); }};
    function choose(a, b) {
      assert.equal(this, undefined);
      assert.deepEqual([a, b], state === 0 ? [undefined, undefined] : [3, 4]);
      return mark("choose", state === 1 ? null : child);
    }
    configure(sink, 5, 7, choose);
    const input = state === 0 ? null : {
      get a() { configure(other, 13, 17, choose); return mark("a", 3); },
      get b() { return mark("b", 4); },
    };
    try { return {trace, value: run(input, value => mark("observe", value))}; }
    catch (error) {
      if (error !== marker && !(error instanceof TypeError)) throw error;
      return {trace, error: error === marker ? "marker" : "TypeError"};
    }
  };
  const call = "choose(input?.a, input?.b)";
  const cases = [
    ["or", `return sink.send(prefix, second, ${call}?.read() || 0);`],
    ["and", `return sink.send(prefix, second, ${call}?.read() && 9);`],
    ["optional-method", `return sink.send(prefix, second, ${call}?.read?.() || 0);`],
    ["property", `return sink.send(prefix, second, ${call}?.field || 0);`],
    ["observed", `const saved = ${call}?.field; observe(saved); return sink.send(prefix, second, saved || 0);`],
  ];
  let comparisons = 0;
  for (const [name, body] of cases) for (const api of [18, 24]) for (const opt of [0, 1, 2]) {
    const label = `optional-result-${name}-${api}-O${opt}`;
    const work = join(directory, label);
    mkdirSync(work);
    const deps = join(work, "deps.mjs");
    writeFileSync(deps, `export let sink, prefix, second, choose;
      export function configure(a, b, c, d) { sink = a; prefix = b; second = c; choose = d; }`);
    const input = join(work, "input.mjs");
    writeFileSync(input, `import {sink, prefix, second, choose} from "./deps.mjs";
      export function run(input, observe) { ${body} }`);
    const abc = join(work, "input.abc");
    const output = join(work, "export");
    execFileSync(compiler, ["--module", "--merge-abc", "--extension=js", `--target-api-version=${api}`,
      `--opt-level=${opt}`, `--output=${abc}`, input]);
    execFileSync(decompiler, [abc, output, "--workers", "8", "--debug-artifacts"]);
    const record = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"))
      .records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${label}: ${JSON.stringify(record?.source_failure)}`);
    const recovered = join(work, "recovered.mjs");
    writeFileSync(recovered, readFileSync(join(output, record.source)));
    const {run: expected} = await import(pathToFileURL(input));
    const {run: actual} = await import(pathToFileURL(recovered));
    const {configure} = await import(pathToFileURL(deps));
    for (const state of [0, 1, 2, 3, 4, 5, 6]) for (const fault of [undefined, "lookup", "a", "b",
      "choose", "field", "read", "child call", "observe", "call", "replacement"]) {
      assert.deepEqual(observe(actual, configure, state, fault), observe(expected, configure, state, fault),
        `${label}/${state}/${fault}`);
      ++comparisons;
    }
  }
  return comparisons;
}

async function checkConditionDependencies(directory) {
  const full = '("ready=" + !!item + " title=" + !!item?.label + " ")'
    + ' + ("body=" + !!(item?.body || item?.summary) + " link=" + !!item?.href + "")';
  const load = source => new Function("logger", source.replace(/^import [^\n]+$/m, "")
    .replace("export async function run", "async function run")
    .replace(/^export \{ run as (?:"run"|run) \};$/m, "") + "\nreturn run;");
  const observe = async (make, itemKind, body, fault, replaced) => {
    const events = [];
    const marker = {};
    let href;
    const mark = (event, value) => {
      events.push(event);
      if (event === fault) throw marker;
      return value;
    };
    const original = {
      get label() {
        if (replaced) Object.defineProperty(logger, "info", {value() { mark("second logger"); }});
        return mark("label", "title");
      },
      get body() { return mark("body", body); },
      get summary() { return mark("summary", "fallback"); },
      get text() { return mark("text", "primary text"); },
      get href() { return mark("href", "destination"); },
    };
    const item = itemKind === "object" ? original : itemKind === "null" ? null : undefined;
    const logger = { get info() {
      return mark("logger getter", function (tag, message) {
        assert.equal(this, logger);
        assert.equal(tag, "topic");
        events.push(["message", message]);
        mark("logger call");
      });
    } };
    const owner = {
      async wait() { mark("wait"); },
      parse() { return mark("parse", item); },
      get tag() { return mark("tag", "topic"); },
      async send(result, packet) {
        assert.equal(result, item);
        assert.equal(packet, input);
        return mark("send", "sent");
      },
    };
    const input = {
      set href(value) { href = mark("store", value); },
      failed(error) { assert.equal(error, marker); return mark("caught", "caught"); },
    };
    let completion;
    try { completion = await make(logger)(owner, input); }
    catch (error) { assert.equal(error, marker); completion = "rejected"; }
    return {events, href, completion};
  };
  let comparisons = 0;
  for (const [kind, expression, levels] of [
    ["boolean", "!!(item?.body || item?.summary)", [1, 2]],
    ["infix", full, [1, 2]],
    ["negated", full.replaceAll("!!", "!"), [1, 2]],
    ["conditional", full.replace("item?.body || item?.summary", "item?.body ? item.text : item?.summary"), [0, 1, 2]],
    ["nullish", full.replace("item?.body || item?.summary", "item?.body ?? item?.summary"), [1, 2]],
    ["single", full.replace("(item?.body || item?.summary)", "item?.body"), [0, 1, 2]],
  ]) for (const explicitCatch of [false, true]) {
    const statements = `
      await owner.wait();
      const item = owner.parse(packet);
      logger.info(owner.tag, ${expression});
      if (item?.href) packet.href = item.href;
      return await owner.send(item, packet);`;
    const source = `import { logger } from "./report.mjs";
      export async function run(owner, packet) {
        ${explicitCatch ? "try {" + statements + "} catch (error) { return packet.failed(error); }" : statements}
      }`;
    const expected = load(source);
    const input = join(directory, `demand-${kind}-${explicitCatch}.ts`);
    writeFileSync(input, source);
    for (const api of [18, 24]) for (const opt of levels) {
      const output = join(directory, `demand-${kind}-${explicitCatch}-${api}-O${opt}`);
      const abc = output + ".abc";
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=ts", `--target-api-version=${api}`,
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
      const {records} = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const actual = load(readFileSync(join(output, record.source), "utf8"));
      for (const item of ["object", "null", "undefined"]) {
        const bodies = item === "object" ? [undefined, null, 0, false, "body"] : [undefined];
        for (const body of bodies) for (const replaced of [false, true]) {
          const result = await observe(expected, item, body, null, replaced);
          for (const fault of [null, ...new Set(result.events.filter(event => typeof event === "string"))]) {
            assert.deepEqual(await observe(actual, item, body, fault, replaced),
              await observe(expected, item, body, fault, replaced), `${output}/${item}/${body}/${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

async function observeTransport(run, option, home, fault) {
  const events = [];
  const marker = {};
  function observe(name, value) {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  }
  const owner = {
    get key() { return observe("key", "payload"); },
    get tail() { return observe("tail", 17); },
    name() { return observe("computed name", "pushPath"); },
    get pushPath() {
      return observe("lookup", function (...args) {
        assert.equal(this, owner);
        return observe("call", args);
      });
    },
    fail(error) {
      assert.equal(error, marker);
      return observe("catch", "caught");
    },
  };
  const config = {
    get() {
      Object.defineProperty(owner, "pushPath", {value() { return observe("replacement"); }});
      return observe("config", {split() { return observe("split", true); }});
    },
  };
  class Info {
    constructor(key, fields) {
      observe("construct");
      this.values = [key, fields.key];
    }
  }
  const result = await run(owner, Info, option, home, config);
  return {events, result: JSON.stringify(result)};
}

async function checkTransportPlacement(directory) {
  let comparisons = 0;
  for (const optimization of [1, 2]) for (const [name, declaration, callee, condition, suffix] of [
    ["and", "function", "owner.pushPath", "home && config.get().split()", ""],
    ["or", "async function", "owner.pushPath", "home || config.get().split()", ", owner.tail"],
    ["nullish", "async function", "owner[owner.name()]", "home ?? config.get().split()", ""],
  ]) {
    const source = `export ${declaration} run(owner, Info, option, home, config) {
      try {
        return ${callee}(new Info("page", {key: owner.key}), option ?? !(${condition})${suffix});
      } catch (error) { return owner.fail(error); }
    }`;
    const input = join(directory, `transport-${name}.js`);
    const {run: expected} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    writeFileSync(input, source);
    for (const api of [12, 18, 24]) {
      const output = join(directory, `transport-${name}-${api}-O${optimization}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js",
        `--target-api-version=${api}`, ...(api === 12 ? ["--target-api-sub-version=beta3"] : []),
        `--opt-level=${optimization}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts", "--workers", "8"]);
      const record = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"))
        .records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const option of [null, undefined, 0, false, "retained"]) {
        for (const home of [null, undefined, 0, true]) {
          const {events} = await observeTransport(expected, option, home, null);
          for (const fault of [null, ...new Set(events)]) {
            assert.deepEqual(await observeTransport(actual, option, home, fault),
              await observeTransport(expected, option, home, fault), `${output}/${option}/${home}/${fault}`);
            ++comparisons;
          }
        }
      }
    }
  }
  return comparisons;
}

function eagerFixture(argument, reuse) {
  return `export async function compute(receiver, source, earlier) {
    try {
      await source.wait();
      const state = source.first ? source.left() : source.right();
      const result = receiver.consume(earlier, ${argument});
      return ${reuse ? '[result, state]' : 'result'};
    } catch (error) {
      return error;
    }
  }`;
}

async function runEager(compute, first, arm, fail) {
  const events = [];
  const fault = {};
  const event = (site, value) => {
    events.push(site);
    if (site === fail) throw fault;
    return value;
  };
  const number = (site, value) => ({ [Symbol.toPrimitive]() { return event(site, value); } });
  const state = number("state conversion", 2);
  const receiver = {
    get consume() {
      return event("lookup", function (earlier, value) {
        assert.equal(this, receiver);
        assert.equal(earlier, "earlier");
        return event("invoke", value);
      });
    },
  };
  const source = {
    async wait() { event("await"); },
    get first() { return event("first", first); },
    left() { return event("left", state); },
    right() { return event("right", state); },
    get primary() { return event("primary", arm === 0); },
    get fast() { return event("fast", arm === 1); },
    foo() {
      Object.defineProperty(receiver, "consume", {
        value() { return event("replacement"); },
      });
      return event("foo", number("selected conversion", 3));
    },
    get table() {
      return event("table", new Proxy({}, {get(_, key) { return event("computed read", key); }}));
    },
  };
  const result = await compute(receiver, source, "earlier");
  return {events, result: result === fault ? "fault" : Array.isArray(result) ?
    [result[0], result[1] === state] : result};
}

function armFixture(fields, lazy) {
  const choices = fields.map(field => `
      ${field}: owner.remote(owner.item.${field})
        ? skin(owner.skinKey, owner)?.${field} ?? owner.item.${field}
        : owner.item.${field},`).join("");
  return `import ${lazy ? "lazy " : ""}{ skin } from "demo-skin";
export function render(owner, key) {
  return owner.accept(key, {
    item: {id: owner.item.id, title: owner.item.title,${choices}
    },
    active: owner.active, large: owner.large,
  });
}
`;
}

function runDiscardedArm(run, first, second, mode, fault) {
  const events = [];
  const marker = {};
  const result = {};
  const touch = (label, value) => {
    events.push(label);
    if (events.length === fault) throw marker;
    return value;
  };
  const receiver = {
    get invoke() {
      return touch("lookup", mode === "noncallable" ? 0 : function (selected, last) {
        assert.equal(this, receiver);
        assert.equal(last, result);
        return touch("invoke", selected === result ? "selected" : selected);
      });
    },
  };
  let reads = 0;
  const inner = {
    probe(seed, value) {
      assert.equal(this, inner);
      assert.equal(seed, "seed");
      return value === null ? touch("first", first) : touch("second", second);
    },
    get tail() {
      ++reads;
      if (mode === "replace") Object.defineProperty(receiver, "invoke", {
        value() { return touch("wrong callee"); }, configurable: true,
      });
      return touch(`tail ${reads}`, result);
    },
    get test() { return touch("test read", second); },
    get key() { return touch("key", "invoke"); },
    discard() {
      assert.equal(this, inner);
      return touch("discard", result);
    },
    next(seed) { return touch("next", seed); },
  };
  const dictionary = {get seed() { return touch("computed read", result); }};
  const caught = error => {
    if (error === marker) return "caught marker";
    if (mode === "noncallable" && error instanceof TypeError) return "caught TypeError";
    throw error;
  };
  try {
    return {events, value: run(receiver, inner, "seed", dictionary, second, caught)};
  } catch (error) {
    if (mode === "noncallable" && error instanceof TypeError) return {events, error: error.name};
    if (error !== marker) throw error;
    return {events, error: "marker"};
  }
}

function runAssignedSelection(factory, first, input, fault, nested) {
  const events = [];
  const marker = {};
  const token = {};
  const initial = {};
  const describe = value => value === initial ? "initial" : value === token ? "token" : value;
  const touch = (label, value) => {
    events.push([label, describe(read())]);
    if (events.length === fault) throw marker;
    return value;
  };
  const ops = {
    get outer() {
      if (nested?.replace) Object.defineProperty(ops, "second", {
        value() { return touch("replaced outer"); },
      });
      return touch("get outer", nested?.noncallable ? null : function (value, last) {
        assert.equal(this, ops);
        assert.equal(last, null);
        assert.equal(value, read());
        return touch("invoke", nested?.accept ?? describe(value));
      });
    },
    get second() {
      return touch("get second", function (...values) {
        assert.equal(this, ops);
        return touch("invoke second", values.map(describe));
      });
    },
    first() { return touch("earlier argument", "first"); },
    present(value, missing) {
      assert.equal(this, ops);
      assert.equal(value, read());
      assert.equal(missing, undefined);
      return touch("additional predicate", nested.present);
    },
    fallback() { return touch("fallback arm", token); },
    same(_value, nil) {
      assert.equal(this, ops);
      assert.equal(nil, null);
      return touch("test first", first);
    },
    get test() { return touch("test second"); },
    get arm() { return touch("read selected arm"); },
    key() { return touch("key", "selected"); },
    failed(error) {
      if (nested?.noncallable && error instanceof TypeError) {
        events.push(["type error", describe(read())]);
        return "noncallable";
      }
      assert.equal(error, marker);
      events.push(["catch", describe(read())]);
      return "caught";
    },
  };
  const [run, read] = factory(ops, initial);
  const value = input === "undefined" ? undefined : {
    get selected() { return touch("read value", token); },
  };
  return {value: run(value), events, saved: describe(read())};
}

function runSavedArgument(run, first, second, accept, mode, fault, computeShared) {
  const events = [];
  const marker = {};
  const touch = (label, value) => {
    events.push(label);
    if (events.length === fault) throw marker;
    return value;
  };
  const item = {
    wrap(result) {
      assert.equal(this, item);
      assert.equal(result, accept);
      return touch("wrap", "wrapped");
    },
  };
  const shared = {get picked() { return touch("computed arm", item); }};
  const argument = {
    get picked() { return shared.picked; },
    get shared() { return touch("computed shared value", shared); },
  };
  const ops = {
    outerName() { return touch("outer key", "outer"); },
    get outer() {
      return touch("lookup", mode === "noncallable" ? null : function (value, last) {
        assert.equal(this, ops);
        assert.equal(last, null);
        assert.ok(value === item || value === undefined);
        return touch("invoke", accept);
      });
    },
    same(value, tag) {
      assert.equal(this, ops);
      assert.equal(value, computeShared ? shared : argument);
      if (mode === "replace") Object.defineProperty(ops, "outer", {
        value() { return touch("wrong replacement"); }, configurable: true,
      });
      return touch(tag === null ? "test first" : "test second", tag === null ? first : second);
    },
    get test() { return touch("test getter"); },
    get arm() { return touch("discarded getter"); },
    get a() { return touch("arm a", item); },
    get b() { return touch("arm b"); },
    key() { return touch("shared key", "shared"); },
    getKey() { return touch("key", "picked"); },
    replace(value) { return touch("read selected", value === item ? "item" : value); },
    other(value) { return touch("compare", value === undefined); },
    mark(stage) { return touch(`stage ${stage}`, stage); },
    see(value) { assert.equal(value, shared); return touch("observe shared value"); },
    failed(error, stage) {
      const kind = touchAfterFailure(error);
      return stage === undefined ? kind : [kind, stage === item ? "item" : stage];
    },
  };
  function touchAfterFailure(error) {
    if (error === marker) return "marker";
    assert.ok(error instanceof TypeError);
    return "TypeError";
  }
  const result = run(ops, argument, first);
  return {events, result: result === item ? "item" : result};
}

function observeTestedKeep(run, flag, input, fault) {
  const events = [];
  const marker = new Error("original");
  const item = {get tail() { return touch("tail", "picked"); }};
  const values = {null: null, undefined, zero: 0, false: false, object: item};
  function touch(site, value) {
    events.push(site);
    if (site === fault) throw marker;
    return value;
  }
  const ops = {
    key() { return touch("key", "outer"); },
    get outer() {
      return touch("lookup", function (argument) {
        assert.equal(this, ops);
        return touch("invoke", argument);
      });
    },
    get flag() { return touch("flag", flag); },
    left() { return touch("left", values[input]); },
    right() { return touch("right", values[input]); },
    get note() {
      touch("note");
      Object.defineProperty(ops, "outer", {
        value() { return touch("replacement"); }, configurable: true,
      });
    },
    get arm() { return touch("arm"); },
    same(value, tag) { assert.equal(this, ops); return touch("same", value === tag); },
    tailKey() { return touch("tail key", "tail"); },
    fallback() { return touch("fallback", "fallback"); },
  };
  try {
    const result = run(ops);
    return {events, result: result === item ? "item" : result};
  } catch (error) {
    if (error !== marker) throw error;
    return {events, error: "original"};
  }
}

function observeRetainedArgument(run, picked, hasSection, fault) {
  const events = [];
  const marker = {};
  const touch = (event, value) => {
    events.push(event);
    if (event === fault) throw marker;
    return value;
  };
  const section = {
    get get() {
      return touch("optional getter", function (key) {
        assert.equal(this, section);
        return touch("optional call", key);
      });
    },
  };
  const ops = {
    config() { return touch("select", picked); },
    method() { return touch("method key", "outer"); },
    get outer() {
      picked = "changed by getter";
      return touch("lookup", function (saved, last) {
        assert.equal(this, ops);
        return touch("invoke", [saved, last]);
      });
    },
    section() { return touch("section", hasSection ? section : undefined); },
    finish(result, saved) { return touch("finish", [result, saved]); },
    failed(error, saved) {
      assert.equal(error, marker);
      return ["caught", saved];
    },
  };
  const result = run(ops, hasSection, "choice", "fallback");
  return {events, result};
}

function observeSavedPredicate(run, value, fault) {
  const events = [];
  const marker = {};
  const record = (event, result) => {
    events.push(event);
    if (event === fault) throw marker;
    return result;
  };
  const saved = {get label() { return record("label getter", "label"); }};
  const choices = {object: saved, undefined, null: null, false: false, zero: 0};
  const item = value === "missing" ? null : {get entry() { return record("entry getter", choices[value]); }};
  const receiver = {
    get send() {
      return record("lookup", function (input) {
        assert.equal(this, receiver);
        return record("invoke", input);
      });
    },
  };
  let iterations = 0;
  const helper = {
    method() { return record("method key", "send"); },
    get discard() { record("discard"); },
    key(input) { return record(input + " key", input); },
    same(a, b) { return record(b === null ? "null test" : "undefined test", a === b); },
    again() { return record("loop test", ++iterations <= 2); },
    ready() { return record("ready", iterations === 2); },
    skip() { record("skip"); },
  };
  const tag = {[Symbol.toPrimitive]() {
    Object.defineProperty(receiver, "send", {value() { return record("replacement", "incorrect"); }});
    return record("prefix conversion", "tag");
  }};
  try { return {events, result: run(receiver, helper, item, tag)}; }
  catch (error) { assert.equal(error, marker); return {events, error: "marker"}; }
}

function loadArmFixture(text) {
  // Bind the same test dependency at the module boundary of both programs.
  assert.match(text, /^import (?:lazy )?\{ skin \} from "demo-skin";/m);
  const script = text.replace(/^import .*;$/gm, "")
    .replace(/^export \{.*\};$/gm, "").replace("export function", "function");
  return new Function("skin", '"use strict";\n' + script + "\nreturn render;");
}

function runArm(make, fields, remote, selected, fault, replace) {
  const events = [];
  const marker = {};
  function touch(event, value) {
    events.push(event);
    if (events.length === fault) throw marker;
    return value;
  }
  const item = { get id() { return touch("id", 1); }, get title() { return touch("title", "Title"); } };
  for (const field of fields) {
    Object.defineProperty(item, field, {get() { return touch("item " + field, field); }});
  }
  const owner = {
    get item() { return touch("item", item); },
    get skinKey() { return touch("skin key", "key"); },
    get active() { return touch("active", true); },
    get large() { return touch("large", false); },
    get remote() {
      return touch("remote lookup", function (field) {
        assert.equal(this, owner);
        return touch("remote " + field, remote);
      });
    },
    get accept() {
      return touch("lookup", function (key, object) {
        assert.equal(this, owner);
        assert.equal(key, "first");
        return touch("invoke", object);
      });
    },
  };
  const render = make(function (key, receiver) {
    assert.equal(key, "key");
    assert.equal(receiver, owner);
    touch("skin");
    if (replace) Object.defineProperty(owner, "accept", {
      value() { return touch("wrong callee", null); }, configurable: true,
    });
    if (selected === null) return null;
    const result = {};
    for (const field of fields) {
      Object.defineProperty(result, field, {get() { return touch("skin " + field, selected); }});
    }
    return result;
  });
  try {
    return {events, value: render(owner, "first")};
  } catch (error) {
    if (error !== marker) throw error;
    return {events, error: "marker"};
  }
}

function runTolerance(tolerance, values, useFallback, fault) {
  const events = [];
  const marker = {};
  const event = (name, value) => {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const a = {
    get x() { return event("a.x", values[0]); },
    get y() { return event("a.y", values[1]); },
    get width() { return event("a.width", values[2]); },
  };
  const b = {
    get x() { return event("b.x", 0); },
    get y() { return event("b.y", null); },
    get width() { return event("b.width", 1); },
  };
  const receiver = {
    read() { return event("read", a); },
    accept(input) { assert.equal(this, receiver); assert.equal(input, b); return event("accept", false); },
  };
  const result = tolerance(receiver, useFallback ? null : a, b);
  return { events, result: result === marker ? "marker" : result };
}

function runSuspendedReference(run, completion, stop, fault, delegated, construct) {
  const events = [];
  const marker = {};
  const record = (name, value) => {
    events.push(name);
    if (name === fault) throw marker;
    return value;
  };
  const receiver = {
    get consume() {
      return record("get", function (...args) {
        assert.equal(new.target !== undefined, construct);
        assert.equal(this === receiver, !construct);
        return record("invoke", args);
      });
    },
  };
  const source = {
    key() { return record("key", "consume"); },
    first() { return record("earlier", "first"); },
    prepare(value) {
      record("prepare");
      if (!delegated) return value;
      return (function* () {
        try { return yield value; }
        finally { record("delegate cleanup"); }
      })();
    },
    caught(error) {
      assert.equal(error, marker);
      return record("caught", "caught");
    },
    cleanup() { record("cleanup"); },
  };
  const iterator = run(receiver, source, "outbound");
  const results = [];
  let step = 0;
  for (;;) {
    const action = step === stop ? completion : "next";
    const payload = action === "throw" ? marker : `resumed ${step}`;
    let result;
    try { result = iterator[action](payload); }
    catch (error) {
      assert.equal(error, marker);
      results.push("throw");
      break;
    }
    results.push({done: result.done, value: result.value === receiver ? "receiver" : result.value});
    if (result.done) break;
    assert.ok(++step <= 2, "unexpected additional suspension");
    Object.defineProperty(receiver, "consume", {
      value() { return record("replacement", "replacement"); }, configurable: true,
    });
  }
  assert.deepEqual(iterator.next(), {done: true, value: undefined});
  return {events, results};
}

async function checkImmediateArgumentPrefixes(directory) {
  const cases = {
    trailing: `if (!item) return -1;
      return receiver.draw(value, item.active ? 6 : 4, 5, (item.other, 0));`,
    middle: `if (!item) return -1;
      return receiver.draw(value, item.active ? 6 : 4, (item.other, 0), 5);`,
    optionalPredicate: `return receiver.draw(value, item?.active ? 6 : 4, 5, (item.other, 0));`,
    precedingStatement: `if (!item) return -1;
      const saved = (item.other, 0);
      return receiver.draw(value, item.active ? 6 : 4, 5, saved);`,
    followingCall: `const result = receiver.draw(value, item.active ? 6 : 4, 5, (item.other, 0));
      receiver.draw(item.active ? 1 : 2, item.wide ? 3 : 4);
      return result;`,
  };
  const observe = (run, mode, fault) => {
    const trace = [], marker = {};
    const event = (name, ...args) => {
      trace.push([name, ...args]);
      if (name === fault) throw marker;
    };
    const method = name => function (...args) {
      event(name, this === receiver, args);
      return args;
    };
    const receiver = {get draw() {
      event("lookup");
      return mode === "noncallable" ? 3 : method("call");
    }};
    const item = mode === "absent" ? null : {
      get active() { event("active"); return mode === "true"; },
      get wide() { event("wide"); return false; },
      get other() {
        event("effect");
        Object.defineProperty(receiver, "draw", {value: method("replacement")});
        return {};
      },
    };
    try { return {trace, value: run(receiver, item, "tag")}; }
    catch (error) {
      if (error !== marker && !(error instanceof TypeError)) throw error;
      return {trace, error: error === marker ? "marker" : error.name};
    }
  };
  let comparisons = 0;
  for (const [name, body] of Object.entries(cases)) {
    const text = `export function run(receiver, item, value) { ${body} }`;
    const {run: expected} = await import(`data:text/javascript,${encodeURIComponent(text)}`);
    const input = join(directory, `immediate-argument-${name}.js`);
    writeFileSync(input, text);
    for (const opt of [0, 1, 2]) {
      const output = join(directory, `immediate-argument-${name}-O${opt}`);
      const abc = output + ".abc";
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js", "--target-api-version=24",
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--workers", "8", "--debug-artifacts"]);
      const record = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"))
        .records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const mode of ["true", "false", "absent", "noncallable"]) {
        for (const fault of [null, "lookup", "active", "wide", "effect", "call", "replacement"]) {
          assert.deepEqual(observe(actual, mode, fault), observe(expected, mode, fault), `${name}/O${opt}/${mode}/${fault}`);
          ++comparisons;
        }
      }
    }
  }
  return comparisons;
}

const scratch = mkdtempSync(join(tmpdir(), "abcd-nested-reference-"));
try {
  console.log(`${await checkImmediateArgumentPrefixes(scratch)} immediate argument behavior comparisons`);
  let suspendedComparisons = 0;
  for (const [name, body, options] of [
    ["named", "receiver.consume(yield source.prepare(value)); return receiver;"],
    ["computed", "receiver[source.key()](yield source.prepare(value)); return receiver;"],
    ["protected", "try { receiver.consume(yield source.prepare(value)); return receiver; } catch (error) { return source.caught(error); }"],
    ["earlier_argument", "receiver.consume(source.first(), yield source.prepare(value)); return receiver;"],
    ["two_yields", "receiver.consume(yield source.prepare(value), yield source.prepare(value)); return receiver;"],
    ["delegate", "receiver.consume(yield* source.prepare(value)); return receiver;", [0, 1]],
    ["construct", "new receiver.consume(yield source.prepare(value)); return receiver;"],
    ["after_resume", "const resumed = yield source.prepare(value); receiver.consume(resumed); return receiver;"],
    ["cleanup", "try { const resumed = yield source.prepare(value); receiver.consume(resumed); } finally { source.cleanup(); } return receiver;"],
  ]) {
    const source = `export function* run(receiver, source, value) { ${body} }`;
    const {run: original} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const input = join(scratch, `suspend_${name}.js`);
    writeFileSync(input, source);
    for (const opt of options ?? [0, 1, 2]) {
      const output = join(scratch, `suspend_${name}_${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js", "--target-api-version=18",
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
      const {records} = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const stop of name === "two_yields" ? [0, 1, 2] : [0, 1]) {
        for (const completion of ["next", "throw", "return"]) {
          for (const fault of [null, "key", "get", "earlier", "prepare", "invoke", "cleanup", "delegate cleanup"]) {
            // es2abc may route an exception from injected RETURN cleanup
            // back through the ordinary cleanup. Compare source semantics
            // only where raw bytecode has the same dispatch.
            if (name === "cleanup" && completion === "return" && stop > 0 && fault === "cleanup") continue;
            const args = [completion, stop, fault, name === "delegate", name === "construct"];
            assert.deepEqual(runSuspendedReference(actual, ...args), runSuspendedReference(original, ...args),
              `${name}/O${opt}/${completion}/${stop}/${fault}`);
            ++suspendedComparisons;
          }
        }
      }
    }
  }
  console.log(`${suspendedComparisons} suspended reference behavior comparisons`);
  for (const count of [1, 2, 3, 6]) for (const construct of [true, false]) {
    const source = fixture(count, construct);
    const original = (await import(`data:text/javascript,${encodeURIComponent(source)}`)).make;
    const name = `selections_${count}_${construct ? "construct" : "call"}`;
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, `${name}_${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", `--opt-level=${opt}`,
        "--extension=js", `--record-name=${name}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--value-source", "--debug-artifacts"]);
      const { records } = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_complete);
      assert.ok(record, JSON.stringify(records));
      const { make } = await import(pathToFileURL(join(output, record.source)));
      const failures = [undefined, "rpc getter", "outer getter", "factory getter", "child getter",
        "before", "after", "child call", "outer call",
        ...Array.from({ length: count }, (_, i) => `flag${i}`)];
      for (let value = 0; value < 9; ++value) for (const mode of ["normal", "replace", "noncallable"]) {
        for (const failure of failures)
          assert.deepEqual(run(make, count, value, failure, mode),
            run(original, count, value, failure, mode), `${name} O${opt} ${failure}`);
      }
    }
  }
  const selection = "(source.primary ? source.foo() : source.fast ? 100 : 200)";
  for (const [name, argument] of Object.entries({
    binary: `state + ${selection}`,
    unary: `state + -${selection}`,
    computed: `source.table[state + ${selection}]`,
    reuse: `state + ${selection}`,
  })) {
    const source = eagerFixture(argument, name === "reuse");
    const {compute: expected} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, `${name}_${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js", "--target-api-version=18",
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--value-source", "--debug-artifacts"]);
      const {records} = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const {compute: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const first of [true, false]) for (const arm of [0, 1, 2]) {
        for (const fault of [null, "await", "first", "left", "right", "lookup", "primary", "fast", "foo",
          "state conversion", "selected conversion", "table", "computed read", "invoke"])
          assert.deepEqual(await runEager(actual, first, arm, fault), await runEager(expected, first, arm, fault),
            `${name}/O${opt}/${first}/${arm}/${fault}`);
      }
    }
  }
  let discardedComparisons = 0;
  for (const [name, rightTest, consequent, alternate, mayRefuse, enclosing, layers = 1, protectedArm] of [
    ["discard_one", "inner.probe(seed, undefined)", "(inner.tail, undefined)", "dictionary[inner.next(seed)]"],
    ["discard_both", "inner.probe(seed, (inner.tail, undefined))", "(inner.tail, inner.discard(), undefined)",
      "(inner.discard(), dictionary[inner.next(seed)])"],
    ["discard_predicate", "(inner.tail, selected === true)", "(inner.tail, undefined)", "dictionary[inner.next(seed)]"],
    ["discard_before_read", "(inner.tail, inner.discard(), inner.test === true)",
      "(inner.tail, undefined)", "dictionary[inner.next(seed)]"],
    ["retain_predicate_read", "inner.test === true", "(inner.tail, undefined)", "dictionary[inner.next(seed)]"],
    ["interleaved_predicate", "inner.test === (inner.discard(), true)",
      "(inner.tail, undefined)", "dictionary[inner.next(seed)]", true],
    ["discard_inner_arm", "inner.probe(seed, undefined)", "(inner.tail, undefined)",
      "dictionary[inner.next(seed)]", false, "inner.tail"],
    ["discard_inner_arm_and_test", "(inner.tail, selected === true)", "(inner.tail, undefined)",
      "dictionary[inner.next(seed)]", false, "inner.test ? (inner.tail, undefined) : dictionary[inner.next(seed)]"],
    ["discard_inner_arm_through_predicates", "inner.probe(seed, undefined)", "(inner.tail, undefined)",
      "dictionary[inner.next(seed)]", false, "inner.tail", 3],
    ["protected_argument_prefix", "inner.probe(seed, (inner.tail, undefined))", "undefined",
      "dictionary[inner.next(seed)]", false, null, 1, true],
    ["protected_arm_prefix", "inner.probe(seed, undefined)", "(inner.tail, undefined)",
      "dictionary[inner.next(seed)]", false, null, 1, true],
    ["protected_both_prefixes", "inner.probe(seed, (inner.tail, undefined))", "(inner.tail, undefined)",
      "dictionary[inner.next(seed)]", false, null, 1, true],
    ["protected_scalar_prefix", "(inner.tail, selected === true)", "(inner.tail, undefined)",
      "dictionary[inner.next(seed)]", false, null, 1, true],
    ["protected_interleaved_scalar", "inner.test === (inner.discard(), true)", "(inner.tail, undefined)",
      "dictionary[inner.next(seed)]", true, null, 1, true],
  ]) {
    let argument = `(inner.probe(seed, null) || ${rightTest}) ? ${consequent} : ${alternate}`;
    const member = enclosing ? "receiver[inner.key]" : "receiver.invoke";
    if (enclosing) for (let layer = 0; layer < layers; ++layer)
      argument = `(${argument}) ? (${enclosing}) : inner.discard()`;
    const body = `return ${member}(${argument}, inner.tail);`;
    const source = `export function run(receiver, inner, seed, dictionary, selected${protectedArm ? ", caught" : ""}) {
      ${protectedArm ? `try { ${body} } catch (error) { return caught(error); }` : body}
    }`;
    const {run: original} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, `${name}_${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js",
        "--target-api-version=18", `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
      const {records} = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      if (mayRefuse && record?.source_failure?.call_reference) {
        assert.equal(record.source_failure.class, "unproved");
        continue;
      }
      assert.ok(record?.source_complete, `${name}/O${opt} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const [first, second] of [[true, false], [false, true], [false, false]])
        for (const mode of ["normal", "replace", "noncallable"]) {
          const success = runDiscardedArm(original, first, second, mode, 0);
          for (let fault = 0; fault <= success.events.length; ++fault) {
            assert.deepEqual(runDiscardedArm(actual, first, second, mode, fault),
              runDiscardedArm(original, first, second, mode, fault), `${output}/${first}/${second}/${mode}/${fault}`);
            ++discardedComparisons;
          }
        }
    }
  }
  console.log(`${discardedComparisons} discarded-arm reference behavior comparisons`);
  const assigned = `ops.outer(saved = ((ops.same(x, null) || (ops.test, x === undefined))
    ? (ops.arm, undefined) : x[ops.key()]), null)`;
  let assignmentComparisons = 0;
  for (const optimization of [1, 2]) for (const [name, value] of [
    ["selected_assignment", assigned],
    ["assignment_predicate", `ops.second(${assigned} ? saved : ops.fallback(x))`],
    ["assignment_shared_predicate", `ops.second(${assigned} && ops.present(saved, (ops.test, undefined))
      ? saved : ops.fallback(x))`],
    ["assignment_earlier_argument", `ops.second(ops.first(x), ${assigned},
      x != null ? ops.fallback(x) : (ops.arm, null))`],
    ["assignment_multiple_earlier_arguments", `ops.second(${assigned}, ${assigned}, ${assigned},
      x != null ? ops.fallback(x) : (ops.arm, null))`],
  ]) {
    const source = `export function factory(ops, saved) {
      return [function run(x) {
        try { return ${value}; } catch (error) { return ops.failed(error); }
      }, () => saved];
    }`;
    const inputFile = join(scratch, `${name}.js`);
    const output = join(scratch, name + '-O' + optimization);
    const abc = `${output}.abc`;
    writeFileSync(inputFile, source);
    execFileSync(compiler, ["--module", "--merge-abc", "--extension=js",
      "--target-api-version=18", `--opt-level=${optimization}`, `--output=${abc}`, inputFile]);
    execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
    const record = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"))
      .records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const {factory: expected} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const {factory: actual} = await import(pathToFileURL(join(output, record.source)));
    const outcomes = name === "selected_assignment" ? [undefined] : [
      {accept: true, present: true, replace: true},
      {accept: true, present: false},
      {accept: false, present: true},
      {noncallable: true},
    ];
    for (const [first, input] of [[true, "object"], [false, "undefined"], [false, "object"]]) {
      for (const nested of outcomes) {
        const success = runAssignedSelection(expected, first, input, 0, nested);
        for (let fault = 0; fault <= success.events.length; ++fault) {
          assert.deepEqual(runAssignedSelection(actual, first, input, fault, nested),
            runAssignedSelection(expected, first, input, fault, nested), `${name}/${first}/${input}/${fault}`);
          ++assignmentComparisons;
        }
      }
    }
  }
  console.log(`${assignmentComparisons} selected-assignment behavior comparisons`);
  let savedArgumentComparisons = 0;
  const directSelection = "flag ? ops.a : ops.b";
  const sharedSelection = `(ops.same(object, null) || ops.same(object, (ops.test, undefined)))
    ? (ops.arm, undefined) : object[ops.getKey()]`;
  const computedSelection = `(ops.same((cached = object[ops.key()]), null) ||
    ops.same(cached, (ops.test, undefined))) ? (ops.arm, undefined) : cached[ops.getKey()]`;
  const observeAfter = `if (result ? selected === undefined : ops.other(selected)) return ops.replace(selected);
      return selected.wrap(result);`;
  for (const optimization of [1, 2]) for (const [name, selection, last, after, caught, canSave, computeShared = false] of [
    ["saved_argument_return", directSelection, "null", "return selected;", "ops.failed(error)", true],
    ["saved_argument_members", sharedSelection, "null", observeAfter, "ops.failed(error)", true],
    ["computed_shared_argument", computedSelection, "null", observeAfter, "ops.failed(error)", true, true],
    ["saved_argument_catch_observation", sharedSelection, "null",
      "return ops.replace(selected);", "ops.failed(error, selected)", false],
    ["saved_argument_later_operand", sharedSelection, "(ops.replace(selected), null)",
      "return selected;", "ops.failed(error)", false],
    ["computed_shared_argument_catch_observation", computedSelection, "null", observeAfter,
      "ops.failed(error, selected)", false, true],
  ]) {
    const source = `export function run(ops, object, flag) {
      let ${computeShared ? "cached = object, " : ""}selected;
      try {
        const result = ops.outer(selected = ${selection}, ${last});
        ${after}
      } catch (error) { return ${caught}; }
    };`;
    const input = join(scratch, `${name}.js`);
    const output = join(scratch, name + '-O' + optimization);
    const abc = `${output}.abc`;
    writeFileSync(input, source);
    execFileSync(compiler, ["--module", "--merge-abc", "--extension=js",
      "--target-api-version=18", `--opt-level=${optimization}`, `--output=${abc}`, input]);
    execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
    const record = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"))
      .records.find(row => row.source_status !== 2);
    assert.equal(record.source_status, canSave ? 0 : 5, name);
    const file = join(output, record.source ?? record.approximate_source);
    if (!canSave) assert.match(readFileSync(file, "utf8"), /APPROXIMATE.*Reflect\.apply/);
    const {run: expected} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const {run: actual} = await import(pathToFileURL(file));
    for (const [first, second] of [[true, false], [false, true], [false, false]]) {
      for (const accept of [false, true]) for (const mode of ["normal", "replace", "noncallable"]) {
        const success = runSavedArgument(expected, first, second, accept, mode, 0, computeShared);
        for (let fault = 0; fault <= success.events.length; ++fault) {
          assert.deepEqual(runSavedArgument(actual, first, second, accept, mode, fault, computeShared),
            runSavedArgument(expected, first, second, accept, mode, fault, computeShared),
            `${name}/${first}/${second}/${accept}/${mode}/${fault}`);
          ++savedArgumentComparisons;
        }
      }
    }
  }
  console.log(`${savedArgumentComparisons} saved-argument behavior comparisons`);
  let catchOwnerComparisons = 0;
  for (const optimization of [1, 2]) for (const computed of [false, true]) for (const laterWrite of [false, true]) {
    const callee = computed ? "ops[ops.outerName()]" : "ops.outer";
    const source = `export function run(ops, object) {
      let cached = object, selected, stage = 1;
      try {
        stage = ops.mark(2);
        const result = ${callee}(selected = ${computedSelection}, null);
        stage = ops.mark(3);
        ops.see(cached);
        ${laterWrite ? "stage = ops.mark(4);" : ""}
        ${observeAfter}
      } catch (error) { return ops.failed(error, stage); }
    }`;
    const name = `saved_argument_catch_owner_${computed}_${laterWrite}`;
    const input = join(scratch, `${name}.js`);
    const output = join(scratch, name + '-O' + optimization);
    const abc = `${output}.abc`;
    writeFileSync(input, source);
    execFileSync(compiler, ["--module", "--merge-abc", "--extension=js",
      "--target-api-version=18", `--opt-level=${optimization}`, `--output=${abc}`, input]);
    execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
    const record = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"))
      .records.find(row => row.source_status !== 2);
    assert.ok(record?.source_complete, `${name} ${JSON.stringify(record?.source_failure)}`);
    const {run: expected} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const {run: actual} = await import(pathToFileURL(join(output, record.source)));
    for (const [first, second] of [[true, false], [false, true], [false, false]])
      for (const accept of [false, true]) for (const mode of ["normal", "replace", "noncallable"]) {
        const success = runSavedArgument(expected, first, second, accept, mode, 0, true);
        for (let fault = 0; fault <= success.events.length; ++fault) {
          assert.deepEqual(runSavedArgument(actual, first, second, accept, mode, fault, true),
            runSavedArgument(expected, first, second, accept, mode, fault, true), `${name}/${fault}`);
          ++catchOwnerComparisons;
        }
      }
  }
  console.log(`${catchOwnerComparisons} catch-owner behavior comparisons`);
  let retainedComparisons = 0;
  for (const [name, select] of [
    ["nullish", "ops.config() ?? initial"],
    ["conditional", "flag ? ops.config() : initial"],
  ]) for (const computed of [false, true]) {
    const source = `export function run(ops, flag, item, initial) {
      let selected;
      try {
        selected = ${select};
        const result = ${computed ? "ops[ops.method()]" : "ops.outer"}(selected, ops.section()?.get(item));
        return ops.finish(result, selected);
      } catch (error) { return ops.failed(error, selected); }
    }`;
    const {run: expected} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const label = `retained-${name}-${computed}`;
    const input = join(scratch, label + ".js");
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, `${label}-O${opt}`), abc = output + ".abc";
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js",
        "--target-api-version=18", `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
      const {records} = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const picked of [undefined, null, false, 0, "selected"])
        for (const hasSection of [false, true])
          for (const fault of [null, "select", "method key", "lookup", "section", "optional getter", "optional call", "invoke", "finish"]) {
            assert.deepEqual(observeRetainedArgument(actual, picked, hasSection, fault),
              observeRetainedArgument(expected, picked, hasSection, fault),
              `${label}/O${opt}/${picked}/${hasSection}/${fault}`);
            ++retainedComparisons;
          }
    }
  }
  console.log(`${retainedComparisons} retained-argument behavior comparisons`);
  let savedPredicateComparisons = 0;
  for (const loop of [false, true]) for (const computed of [false, true]) {
    const selected = "helper.same(item, null) || helper.same(item, (helper.discard, void 0))"
      + " ? (helper.discard, void 0) : item[helper.key('entry')]";
    const second = `(cached = (${selected})) === null || helper.same(cached, (helper.discard, void 0))
      ? (helper.discard, void 0) : cached[helper.key('label')]`;
    const statement = `return ${computed ? "receiver[helper.method()]" : "receiver.send"}(
      'prefix:' + tag + ', list:' + (${second}));`;
    const source = `export function run(receiver, helper, item, tag) {
      let cached;
      ${loop ? `while (helper.again()) { if (helper.ready()) { ${statement} } helper.skip(); }` : statement}
    }`;
    const {run: expected} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const label = `saved_test_${loop}_${computed}`;
    const input = join(scratch, label + ".js");
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, `${label}_${opt}`), abc = output + ".abc";
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js",
        "--target-api-version=18", `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
      const record = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"))
        .records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {run: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const value of ["missing", "object", "null", "undefined", "false", "zero"]) {
        const events = observeSavedPredicate(expected, value, null).events;
        for (const fault of [null, ...new Set(events)]) {
          assert.deepEqual(observeSavedPredicate(actual, value, fault), observeSavedPredicate(expected, value, fault),
            `${label}/O${opt}/${value}/${fault}`);
          ++savedPredicateComparisons;
        }
      }
    }
  }
  console.log(`${savedPredicateComparisons} saved-predicate behavior comparisons`);
  let testedKeepComparisons = 0;
  for (const computed of [false, true])
    for (const mode of ["ordinary", "effect", "effect-arm", "nested", "next"]) {
      const callee = computed ? "ops[ops.key()]" : "ops.outer";
      const initial = "ops.flag ? ops.left() : ops.right()";
      const picked = mode === "nested"
        ? `(first = (${initial})) === null || ops.same(first, (ops.note, undefined))
            ? (ops.arm, undefined) : first[ops.tailKey()]`
        : initial;
      const secondTest = mode === "ordinary" ? "picked !== undefined" : "(ops.note, picked !== undefined)";
      const test = `(picked = (${picked})) !== null && ${secondTest}`;
      const arm = mode === "effect-arm" ? "(ops.arm, undefined)" : "ops.fallback()";
      const value = `(${test}) ? picked : ${arm}`;
      const argument = mode === "next"
        ? `(second = (${value})) !== null && (ops.note, second !== undefined) ? second : ops.fallback()`
        : value;
      const source = `export function run(ops) {
        let first, picked, second;
        return ${callee}(${argument});
      }`;
      const label = `tested_keep_${computed}_${mode}`;
      const input = join(scratch, label + ".js");
      writeFileSync(input, source);
      const {run: expected} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
      for (const opt of [0, 1, 2]) {
        const output = join(scratch, `${label}_${opt}`), abc = output + ".abc";
        execFileSync(compiler, ["--module", "--merge-abc", "--extension=js",
          "--target-api-version=18", `--opt-level=${opt}`, `--output=${abc}`, input]);
        execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
        const record = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"))
          .records.find(row => row.source_status !== 2);
        assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
        const {run: actual} = await import(pathToFileURL(join(output, record.source)));
        for (const flag of [false, true]) for (const value of ["null", "undefined", "false", "zero", "object"]) {
          const events = observeTestedKeep(expected, flag, value, null).events;
          for (const fault of [null, ...new Set(events)]) {
            assert.deepEqual(observeTestedKeep(actual, flag, value, fault),
              observeTestedKeep(expected, flag, value, fault), `${label}/O${opt}/${flag}/${value}/${fault}`);
            ++testedKeepComparisons;
          }
        }
      }
    }
  console.log(`${testedKeepComparisons} tested-keep behavior comparisons`);
  let armComparisons = 0;
  for (const [fields, lazy] of [
    [["selected", "unselected"], true],
    [["selected", "unselected", "transition"], false],
  ]) {
    const source = armFixture(fields, lazy);
    const original = loadArmFixture(source);
    const input = join(scratch, `arm-${lazy}.ts`);
    writeFileSync(input, source);
    for (const api of [12, 18]) for (const opt of [0, 1, 2]) {
      const output = join(scratch, `arm-${lazy}-${api}-${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=ts",
        `--target-api-version=${api}`, ...(api === 12 ? ["--target-api-sub-version=beta3"] : []),
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--value-source", "--debug-artifacts"]);
      const {records} = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const actual = loadArmFixture(readFileSync(join(output, record.source), "utf8"));
      for (const remote of [false, true]) for (const value of [null, undefined, false, 0, "image"])
        for (const replace of [false, true]) {
          const successful = runArm(original, fields, remote, value, 0, replace);
          for (let fault = 0; fault <= successful.events.length; ++fault) {
            assert.deepEqual(runArm(actual, fields, remote, value, fault, replace),
              runArm(original, fields, remote, value, fault, replace), `${output}/${fault}`);
            ++armComparisons;
          }
        }
    }
  }
  console.log(`${armComparisons} scoped reference behavior comparisons`);
  const close = "Math.abs((a.x ?? 0) - (b.x ?? 0)) < 0.5 && Math.abs((a.y ?? 0) - (b.y ?? 0)) < 0.5";
  let toleranceComparisons = 0;
  for (const [name, body] of [
    ["return_comparison", `return ${close};`],
    ["branch_comparison", `a ??= receiver.read();
      if (${close} && Math.abs(a.width - b.width) < 0.5) return;
      return receiver.accept(b);`],
  ]) {
    const source = `export function tolerance(receiver, a, b) {
      try { ${body} } catch (error) { return error; }
    }`;
    const {tolerance: original} = await import(`data:text/javascript,${encodeURIComponent(source)}`);
    const input = join(scratch, `${name}.js`);
    writeFileSync(input, source);
    for (const opt of [0, 1, 2]) {
      const output = join(scratch, `${name}_${opt}`);
      const abc = `${output}.abc`;
      execFileSync(compiler, ["--module", "--merge-abc", "--extension=js", "--target-api-version=18",
        `--opt-level=${opt}`, `--output=${abc}`, input]);
      execFileSync(decompiler, [abc, output, "--debug-artifacts"]);
      const {records} = JSON.parse(readFileSync(join(output, "manifest.json"), "utf8"));
      const record = records.find(row => row.source_status !== 2);
      assert.ok(record?.source_complete, `${output} ${JSON.stringify(record?.source_failure)}`);
      const {tolerance: actual} = await import(pathToFileURL(join(output, record.source)));
      for (const values of [[null, undefined, 1], [1, 0, 1], [0, 1, 1], [false, false, 2]]) {
        for (const fallback of name === "branch_comparison" ? [false, true] : [false]) {
          for (const fault of [null, "a.x", "b.x", "a.y", "b.y", "a.width", "b.width", "read", "accept"]) {
            assert.deepEqual(runTolerance(actual, values, fallback, fault),
              runTolerance(original, values, fallback, fault), `${output}/${values}/${fallback}/${fault}`);
            ++toleranceComparisons;
          }
        }
      }
    }
  }
  console.log(`${toleranceComparisons} shared-test behavior comparisons`);
  console.log(`${await checkConditionDependencies(scratch)} condition dependency behavior comparisons`);
  console.log(`${await checkTransportPlacement(scratch)} phase transport behavior comparisons`);
  console.log(`${await checkOptionalResultArguments(scratch)} optional result argument behavior comparisons`);
} finally {
  rmSync(scratch, { recursive: true, force: true });
}

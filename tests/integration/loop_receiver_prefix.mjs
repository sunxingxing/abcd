// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [engine, fixtures] = process.argv.slice(2);

function observeLoop(run, skip, times, stop, test, fail) {
  const events = [];
  const error = new Error(fail);
  const note = (event, value) => {
    events.push([event, value]);
    if (event === fail) throw error;
    return value;
  };
  const sink = {
    next() { assert.equal(this, sink); return note("next", times-- > 0); },
    skip(value) { return note("skip", stop && value === 9); },
    visit(value) { note("visit", value); },
    test() { return note("test", test); },
    shared() { return note("shared", 51); },
    caught(thrown) { return note("caught", thrown === error); },
  };
  return { result: run(skip, 9, sink), events };
}

function observeReceiver(Child, model, fail) {
  const events = [];
  const note = (event, value) => {
    events.push(event);
    if (event === fail) throw new Error(event);
    return value;
  };
  const sink = { get send() {
    note("lookup");
    return function (head, tag, request) {
      assert.equal(this, sink);
      return note("call", [head, tag, request]);
    };
  } };
  const child = new Child(sink, model);
  Object.defineProperties(child, {
    head: { get: () => note("head", "saved-head") },
    data: { get: () => note("data", model && {
      get tag() { return note("tag", model.tag); },
      get requestType() { return note("requestType", model.requestType); },
    }) },
  });
  const detached = child.trigger;
  return { result: detached(), events };
}

function observeRelay(Child, values, selected, fault) {
  const events = [];
  const failure = new Error(fault);
  const note = (event, value) => {
    events.push(event);
    if (event === fault) throw failure;
    return value;
  };
  const rows = values.map(key => ({ key, get q() { return note("row", key); } }));
  const items = { *[Symbol.iterator]() {
    note("iterator");
    try { yield* rows; }
    finally { note("close"); }
  } };
  const sink = {
    done(remaining) { return note("done", remaining.map(row => row.key)); },
    fail(error) { return note("catch", error === failure); },
  };
  const child = new Child(items, sink);
  const detached = child.update;
  detached({ q: "absent" });
  events.length = 0;
  const result = detached({ q: selected });
  return { events, result, deleted: child.deleted.map(row => row.q) };
}

const root = mkdtempSync(join(tmpdir(), "abcd-decision-prefix-"));
try {
  async function publish(fixture) {
    const out = join(root, fixture);
    execFileSync(engine, [join(fixtures, fixture + ".abc"), out, "--value-source"]);
    const manifest = JSON.parse(readFileSync(join(out, "manifest.json"), "utf8"));
    const record = manifest.records.find(r => r.source_status !== 2);
    assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
    return import(pathToFileURL(join(out, record.source)));
  }
  function original(name) {
    const text = readFileSync(join(fixtures, name + ".ts"));
    return import("data:text/javascript;base64," + text.toString("base64"));
  }
  const expectedLoop = (await original("loop")).run;
  let cases = 0;
  for (const fixture of ["loop-O0", "loop-O1", "loop-O2"]) {
    const actual = (await publish(fixture)).run;
    for (const skip of [false, true]) for (const times of [0, 1, 3]) {
      for (const stop of [false, true]) for (const test of [false, true]) {
        for (const fail of ["", "next", "skip", "visit", "test", "shared"]) {
          assert.deepEqual(observeLoop(actual, skip, times, stop, test, fail),
            observeLoop(expectedLoop, skip, times, stop, test, fail));
          ++cases;
        }
      }
    }
  }
  const expectedChild = (await original("receiver")).Child;
  for (const fixture of ["receiver-O1", "receiver-O2"]) {
    const actualChild = (await publish(fixture)).Child;
    for (const model of [null, {}, { tag: 0, requestType: 0 }, { tag: "tag", requestType: "type" }]) {
      for (const fail of ["", "lookup", "head", "data", "tag", "requestType", "call"]) {
        assert.deepEqual(observeReceiver(actualChild, model, fail), observeReceiver(expectedChild, model, fail));
        ++cases;
      }
    }
  }
  const expectedRelay = (await original("relay")).Child;
  for (const fixture of ["relay-O0", "relay-O1", "relay-O2"]) {
    const actual = (await publish(fixture)).Child;
    for (const values of [[], ["a"], ["a", "a", "b"]]) {
      for (const selected of ["a", "absent"]) {
        for (const fault of ["", "iterator", "row", "close", "done"]) {
          assert.deepEqual(observeRelay(actual, values, selected, fault),
            observeRelay(expectedRelay, values, selected, fault));
          ++cases;
        }
      }
    }
  }
  console.log(`${cases} condition prefix comparisons`);
} finally {
  rmSync(root, { recursive: true, force: true });
}

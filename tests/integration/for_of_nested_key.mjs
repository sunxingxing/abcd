// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { pathToFileURL } from "node:url";

const [engine, fixtures] = process.argv.slice(2);

function close(run, ids, fail) {
  const events = [];
  const error = new Error(fail);
  const note = (name, value) => {
    events.push([name, value]);
    if (name === fail) throw error;
    return value;
  };
  const keys = ids?.map((templateId, index) => ({
    get old() { return note("old", index ? index : null); },
    generateId() { return note("id", index); },
    get card() { return note("card", templateId == null ? undefined : { templateId }); },
    get info() { return note("info", templateId); },
  }));
  const sink = {
    release(value) { note("release", value); },
    template(id) {
      note("template", id);
      return { get templateId() { return note("templateId", id); } };
    },
    done(cards, templates) {
      return note("done", [cards.map(card => card?.templateId), templates.length]);
    },
  };
  try { note("result", run(keys && { items: keys }, sink)); }
  catch (caught) { events.push(["escaped", caught === error, caught.message]); }
  return { events, ids: keys?.map(key => key.id) };
}

function forward(run, items, closeMode, fail) {
  const events = [];
  const bodyError = new Error("body");
  const closeError = new Error("close");
  const keys = [0, 1].map(id => ({
    id,
    get items() {
      if (!id && fail === "rhs") throw bodyError;
      const inner = {
        [Symbol.iterator]() {
          events.push(["acquire", id]);
          let index = 0;
          const iterator = {
            next() {
              events.push(["next", id, this === iterator]);
              if (!id && fail === "next") throw bodyError;
              return index < items.length ? { done: false, value: items[index++] } : { done: true };
            },
          };
          if (closeMode !== "missing") Object.defineProperty(iterator, "return", { get() {
            events.push(["return-get", id]);
            if (closeMode === "getter") throw closeError;
            return function () {
              events.push(["return", id, this === iterator]);
              if (closeMode === "call") throw closeError;
              return closeMode === "primitive" ? 1 : {};
            };
          } });
          return iterator;
        },
      };
      return inner;
    },
  }));
  function* outer() {
    try { yield* keys; }
    finally { events.push(["out"]); }
  }
  const describe = error => [error === bodyError, error === closeError, error.name];
  const sink = {
    hit(value) { events.push(["hit", value]); if (fail === "body") throw bodyError; },
    handle(key, error) { events.push(["handle", key === keys[key.id], key.id, describe(error)]); },
    use(key) { events.push(["use", key === keys[key.id], key.id]); if (!key.id && fail === "use") throw bodyError; },
  };
  try { run(outer(), sink); }
  catch (error) { events.push(["escaped", describe(error)]); }
  return events;
}

const root = mkdtempSync(join(tmpdir(), "abcd-for-of-nested-key-"));
try {
  let cases = 0;
  for (const kind of ["close", "forward"]) {
    const text = readFileSync(join(fixtures, kind + ".ts"));
    const expected = (await import("data:text/javascript;base64," + text.toString("base64"))).run;
    for (const opt of [0, 1, 2]) {
      const name = `${kind}-O${opt}`;
      const out = join(root, name);
      execFileSync(engine, [join(fixtures, name + ".abc"), out, "--value-source"]);
      const manifest = JSON.parse(readFileSync(join(out, "manifest.json"), "utf8"));
      const record = manifest.records.find(row => row.source_status !== 2);
      assert.equal(record.source_status, 0, JSON.stringify(record.source_failure));
      const actual = (await import(pathToFileURL(join(out, record.source)))).run;
      if (kind === "close") {
        for (const ids of [undefined, [], ["a"], ["a", "a", "b", "a"], [1, "1", null]]) {
          for (const fail of ["", "old", "id", "card", "release", "info", "template", "templateId", "done"]) {
            assert.deepEqual(close(actual, ids, fail), close(expected, ids, fail), `${name}/${ids}/${fail}`);
            ++cases;
          }
        }
      } else {
        for (const items of [[], [{ value: 1 }], [{ value: 1 }, { stop: true }, { value: 2 }]]) {
          for (const closeMode of ["plain", "missing", "getter", "call", "primitive"]) {
            for (const fail of ["", "rhs", "next", "body", "use"]) {
              assert.deepEqual(forward(actual, items, closeMode, fail), forward(expected, items, closeMode, fail),
                `${name}/${JSON.stringify(items)}/${closeMode}/${fail}`);
              ++cases;
            }
          }
        }
      }
    }
  }
  console.log(`${cases} nested iterator comparisons`);
} finally {
  rmSync(root, { recursive: true, force: true });
}

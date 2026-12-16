// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import vm from "node:vm";

const [structure, fixtures] = process.argv.slice(2);

async function observe(text) {
  const context = vm.createContext({});
  // Node models live bindings and expression order. The Ark artifact must
  // still contain lazy imports, whose loading behavior is Ark-specific.
  const entry = new vm.SourceTextModule(text.replaceAll("import lazy ", "import "), { context });
  const dep = new vm.SourceTextModule(`
    export let token, extra;
    export function update(value) { token = value; extra = value + "-extra"; }
  `, { context });
  await entry.link(specifier => {
    assert.equal(specifier, "./dep.mjs");
    return dep;
  });
  await entry.evaluate();

  const rows = [];
  for (const item of [null, {}, { kind: 0 }, { kind: "tag" }]) {
    for (const tail of [null, { code: 0 }, { code: 7 }]) {
      for (const fail of ["", "lookup", "head", "before", "item", "tail", "call"]) {
        const events = [];
        const note = (event, value) => {
          events.push(event);
          dep.namespace.update(event);
          if (fail === event) throw new Error(event);
          return value;
        };
        const logger = {
          get report() {
            note("lookup");
            return function(...args) {
              assert.equal(this, logger);
              events.push(args);
              return note("call", args);
            };
          },
        };
        const model = {
          get head() { return note("head", "first"); },
          get before() { return note("before", "middle"); },
          get item() { return note("item", item); },
          get tail() { return note("tail", tail); },
        };
        dep.namespace.update("initial");
        rows.push({ result: entry.namespace.run(logger, model), events });
      }
    }
  }
  return JSON.stringify(rows);
}

const root = mkdtempSync(join(tmpdir(), "abcd-guarded-module-argument-"));
try {
  const expected = await observe(readFileSync(join(fixtures, "main.ts"), "utf8"));
  for (const level of [1,2]) for (const name of ["lazy", "eager"]) {
    const out = join(root, name+level);
    execFileSync(structure, [join(fixtures, name + "-O"+level+".abc"), out, "--workers", "8", "--value-source"]);
    const records = JSON.parse(readFileSync(join(out, "manifest.json"), "utf8")).records;
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record.source_status, 0, JSON.stringify(record));
    const text = readFileSync(join(out, record.source), "utf8");
    assert.equal([...text.matchAll(/^import lazy /gm)].length, name === "lazy" ? 2 : 0);
    assert.equal(await observe(text), expected, name);
  }
} finally {
  rmSync(root, { recursive: true, force: true });
}

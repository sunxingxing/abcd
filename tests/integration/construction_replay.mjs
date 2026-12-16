// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import vm from "node:vm";

const [structure, fixtures] = process.argv.slice(2);

// Node checks expression behavior with eager imports. The exported ArkTS
// artifact must retain its original lazy imports for the Ark frontend.
async function run(text) {
  let events, tag, extra, absent, fail;
  const note = (event, value) => {
    events.push(event);
    if (event === fail) throw new Error(fail);
    return value;
  };
  const logger = {
    get exposure() {
      note("lookup");
      return function(...args) {
        assert.equal(this, logger);
        events.push(["invoke", ...args]);
        return note("call", args);
      };
    },
  };
  const dependencies = {
    "./eager.mjs": {
      state: { get: () => note("get", {
        get label() { return note("label", "word"); },
        get requestType() { return note("requestType", tag); },
      }) },
      sessions: { session: () => note("session", "session-id") },
    },
    "./log.mjs": { logger },
    "./convert.mjs": { convert: value => note("convert", { wrapped: value }) },
  };
  const context = vm.createContext({});
  const module = new vm.SourceTextModule(text.replaceAll("import lazy ", "import "), { context });
  await module.link(specifier => {
    const names = dependencies[specifier];
    assert.ok(names, specifier);
    return new vm.SyntheticModule(Object.keys(names), function() {
      for (const [name, value] of Object.entries(names)) this.setExport(name, value);
    }, { context });
  });
  await module.evaluate();
  const rows = [];
  for (tag of [null, "", "type"]) for (extra of [null, "", { code: 42 }]) {
    for (absent of [false, true]) for (fail of ["", "lookup", "call", "convert", "read", "session"]) {
      events = [];
      const view = new module.namespace.View();
      Object.defineProperties(view, {
        search: { get: () => note("search", absent ? undefined : { id: "q" }) },
        item: { get: () => note("read", absent ? null : { showType: "s", extInfo: extra }) },
      });
      let result;
      try { result = view.run(); }
      catch (error) { result = [error.name, error.message]; }
      rows.push({ result, events });
    }
  }
  return JSON.stringify(rows);
}

const root = mkdtempSync(join(tmpdir(), "abcd-construction-replay-"));
try {
  const expected = await run(readFileSync(join(fixtures, "main.ts"), "utf8"));
  for (const name of ["main-O0", "main-O1", "main-O2"]) {
    const out = join(root, name);
    execFileSync(structure, [join(fixtures, name + ".abc"), out, "--value-source"]);
    const records = JSON.parse(readFileSync(join(out, "manifest.json"), "utf8")).records;
    const record = records.find(row => row.source_status !== 2);
    assert.equal(record.source_status, 0, JSON.stringify(record));
    assert.equal(record.source_language, "arkts");
    const text = readFileSync(join(out, record.source), "utf8");
    assert.equal([...text.matchAll(/^import lazy /gm)].length, 2);
    assert.equal(await run(text), expected);
  }
} finally {
  rmSync(root, { recursive: true, force: true });
}

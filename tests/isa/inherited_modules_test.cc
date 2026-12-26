// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/event_correspondence.h"
#include "node_evidence.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::Json;
using std::string;

constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
const a = process.argv[2], b = process.argv[3];
const rows = [];
function encode(key, value) {
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
let nonce = 0;
async function trace(path, failOn, ids) {
  // Distinct URLs keep each run's live module bindings independent.
  const data = Buffer.from(readFileSync(path) + '\n//' + nonce++).toString('base64');
  const m = await import('data:text/javascript;base64,' + data);
  const log = [], handlers = {};
  const sink = {
    push(v) {
      log.push(['push', v]);
      if (v === failOn) throw new Error('sink:' + v);
    },
    async wait() { log.push('wait'); }
  };
  const source = {on(name, f) {
    log.push(['on', name]);
    if (name === failOn) throw new RangeError(name);
    handlers[name] = f;
  }};
  async function step(name, f) {
    try { log.push([name, await f()]); }
    catch (e) { log.push([name, 'throw', e.constructor.name, e.message]); }
  }
  const c = new m.Controller(sink);
  await step('register', () => c.register(source));
  for (const id of ids) await step('subtype', () => handlers.subtype?.(id));
  await step('change', () => handlers.change?.());
  await step('counter', () => m.counter);
  await step('guarded', () => m.guarded(sink)());
  await step('later', async () => (await m.later(sink))());
  await step('steps', () => {
    const g = m.steps(), first = g.next(), done = g.next();
    return [first.value, done.done, done.value()];
  });
  await step('mode', () => JSON.stringify(m.Mode));
  return log;
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  const auto text = cli_fixture::Read(emitted);
  Require(text.find("Mode.english") != string::npos, "missing Mode.english in " + emitted.string());
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& fn, const string& args = "") {
    labels.push_back(fn + "(" + args + ")");
    runtime << "{ const args = [" << args << "]; rows.push([await " << fn << "(b, ...args), "
            << "await " << fn << "(a, ...args)]); }\n";
  };
  for (const auto* fail : {"undefined", "'change'", "'subtype'", "'start'", "'end'", "0", "1"}) {
    add("trace", string(fail) + ", ['en','zh','en']");
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 7,
          "incomplete observations: " + emitted.string());
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    const auto context = emitted.string() + " " + labels[i];
    Require(pair.is_array() && pair.size() == 2 && pair.at(0) == pair.at(1), context + ": " + pair.dump());
  }
  return rows.size();
}
}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/inherited_modules",
                                      {"inherited-O0.abc", "inherited-O1.abc"}, Compare);
}

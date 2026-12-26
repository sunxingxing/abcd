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
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const a = await load(process.argv[2]), b = await load(process.argv[3]);
const rows = [];
function encode(key, value) {
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
function settle(f) {
  try { return ['ok', f()]; }
  catch (e) { return ['throw', e.constructor.name, e.message]; }
}
function observe(m, throwRhs, stopAt, shuffle) {
  const log = [];
  const s = {
    shuffle() { log.push('shuffle'); return shuffle; },
    stop(k) { log.push(['stop', k]); return k === stopAt; },
    log(t) { log.push(['log', t]); },
    key() {
      log.push('key');
      if (throwRhs) throw new RangeError('key');
      return 'specs';
    }
  };
  const o = {get specs() {
    log.push('get');
    if (throwRhs) throw new TypeError('rhs');
    return {x: 1, y: 2, z: 3};
  }};
  log.push(settle(() => m.specs(o, s)));
  log.push(settle(() => m.computed(o, s)));
  log.push(settle(() => m.receivers({ab: 1, cd: 2}, s)));
  return log;
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  Require(cli_fixture::Read(emitted).find(" in ") != string::npos,
          "missing  in  in " + emitted.string());
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& args) {
    labels.push_back(args);
    runtime << "rows.push([observe(b," << args << "), observe(a," << args << ")]);\n";
  };
  for (const auto* throws : {"false", "true"}) {
    for (const auto* stop : {"null", "'x'", "'z'"}) {
      for (const auto* shuffle : {"false", "true"}) add(string(throws) + "," + stop + "," + shuffle);
    }
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 12,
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
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/for_in_rhs",
                                      {"rhs-O0.abc", "rhs-O1.abc"}, Compare);
}

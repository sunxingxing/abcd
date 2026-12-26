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
function observe(m, name, values, fail) {
  const log = [];
  const s = {
    log: t => log.push(t),
    run() {
      log.push('run');
      if (fail) throw new Error('boom');
      return 'ran';
    }
  };
  for (const [i, key] of ['a', 'b', 'c', 'd'].entries()) {
    Object.defineProperty(s, key, {get() { log.push(key); return values[i]; }});
  }
  try { log.push(['result', m[name](s)]); }
  catch (e) { log.push(['throw', e.message]); }
  return log;
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  Require(cli_fixture::Read(emitted).find("try") != string::npos,
          "missing try in " + emitted.string());
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& args) {
    labels.push_back(args);
    runtime << "rows.push([observe(b," << args << "), observe(a," << args << ")]);\n";
  };
  constexpr char kExports[] = R"js(
import {readFileSync} from 'node:fs';
const data = readFileSync(process.argv[1]).toString('base64');
console.log(JSON.stringify(Object.keys(await import('data:text/javascript;base64,' + data))));
)js";
  const auto names = Json::parse(RunChecked({node.string(), "--input-type=module", "-e",
                                             kExports, source.string()}));
  Require(names.is_array(), "missing source exports");
  for (const auto& name : names) {
    Require(name.is_string(), "invalid source export");
    for (unsigned bits = 0; bits < 32; ++bits) {
      auto values = Json::array();
      for (unsigned i = 0; i < 4; ++i) values.push_back((bits & (1u << i)) != 0);
      add(name.dump() + "," + values.dump() + ((bits & 16u) ? ",true" : ",false"));
    }
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 224,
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
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/control_shapes",
                                      {"shapes-O0.abc", "shapes-O1.abc"}, Compare);
}

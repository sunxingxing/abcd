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
function corridor(m, n, mask, values) {
  const log = [];
  let remaining = 3;
  const s = {
    get length() { log.push('len'); return mask & 1; },
    get a() { log.push('a'); return remaining-- > 0 && (mask & 2); },
    get b() { log.push('b'); return mask & 4; }
  };
  const xs = n ? Object.assign([...values], {valueOf() { return n; }}) : 0;
  m.f(xs, s, {push(v) { log.push(['push', v]); }});
  return log;
}
const isOp = c => '+-*/'.includes(c);
const isG = c => c === '(' || c === ')';
const isP = (x, y) => '*/'.includes(x) && '+-'.includes(y);
const suffix = (m, expr) => m.toSuffix([...expr], isOp, isG, isP);
const exits = (m, name, ...input) => trace(m[name], ...input);
function trace(run, limit, pattern, failStep, failNote) {
  const log = [];
  const stepError = {kind: 'step error'};
  const noteError = {kind: 'note error'};
  const encode = value => value === stepError ? 'step error' : value === noteError ? 'note error' : value;
  let steps = 0;
  let notes = 0;
  const step = i => {
    log.push(['step', i]);
    if (steps++ === failStep) throw stepError;
    return pattern[(i + steps - 1) % pattern.length];
  };
  const note = value => {
    log.push(['note', encode(value)]);
    if (notes++ === failNote) throw noteError;
    return typeof value === 'number' ? value * 7 + 1 : value;
  };
  try {
    log.push(['return', encode(run(limit, step, note))]);
  } catch (error) {
    log.push(['throw', encode(error)]);
  }
  return log;
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  const auto manifest = Json::parse(cli_fixture::Read(source.parent_path() / "manifest.json"));
  const auto relative = emitted.lexically_relative(fs::current_path());
  Require(!relative.empty(), "missing export path");
  const Json* entry = nullptr;
  for (const auto& fixture : manifest.at("fixtures")) {
    if (fs::path(fixture.at("path").get<string>()).stem() == *relative.begin()) entry = &fixture;
  }
  Require(entry != nullptr, "no matching loop fixture");
  const bool try_exits = entry->value("kind", "") == "try-exits";
  const size_t minimum = try_exits ? 576 : 329;
  if (!try_exits) {
    Require(cli_fixture::Read(emitted).find("toSuffix") != string::npos, "missing toSuffix");
  }
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& fn, const string& args) {
    labels.push_back(fn + "(" + args + ")");
    runtime << "{ const args = [" << args << "]; rows.push([" << fn << "(b, ...args), "
            << fn << "(a, ...args)]); }\n";
  };
  if (try_exits) {
    constexpr char kExports[] = R"js(
import {readFileSync} from 'node:fs';
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const a = await load(process.argv[1]), b = await load(process.argv[2]);
console.log(JSON.stringify([Object.keys(a), Object.keys(b)]));
)js";
    const auto exports = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", kExports,
                                                source.string(), emitted.string()}));
    const auto& names = exports.at(0);
    Require(names.is_array(), "expected original module exports");
    Require(names == exports.at(1), "try-loop exports differ: " + exports.dump());
    for (const auto& name : names) {
      for (const string limit : {"0", "1", "2", "5"}) {
        for (const auto* pattern : {"[0]", "[1]", "[2]", "[3]", "[4]", "[4,4,1]", "[4,3,2]", "[3,4,0]"}) {
          for (const auto* step : {"-1", "0", "2"}) {
            for (const auto* note : {"-1", "0", "1"}) {
              add("exits", name.dump() + "," + limit + "," + pattern + "," + step + "," + note);
            }
          }
        }
      }
    }
  } else {
    for (int n = 0; n < 5; ++n) {
      for (int mask = 0; mask < 64; ++mask) {
        auto values = Json::array();
        for (int i = 0; i < n; ++i) values.push_back((mask >> (i % 3 + 3)) & 1);
        add("corridor", std::to_string(n) + "," + std::to_string(mask) + "," + values.dump());
      }
    }
    for (const auto* expr : {"1+2", "(1+2)*3", "1*2+3", "((1))", "1+2*3-4/5", "(1+(2*3))",
                             ")(", "1+(2-3)*4", ""}) {
      add("suffix", Json(expr).dump());
    }
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= minimum,
          "incomplete observations: " + emitted.string());
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    if (!pair.is_array() || pair.size() != 2 || pair.at(0) != pair.at(1)) {
      Require(false, emitted.string() + " " + labels[i] + ": " + pair.dump());
    }
  }
  return rows.size();
}
}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/loop_corridors",
                                      {"corridors-O0.abc", "corridors-O1.abc", "try-corridors-O0.abc",
                                       "try-corridors-O1.abc", "try-corridors-O2.abc"}, Compare);
}

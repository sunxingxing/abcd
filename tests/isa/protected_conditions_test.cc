// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/event_correspondence.h"
#include "node_evidence.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::Json;
using std::string;

struct Scenario {
  string name;
  string build;
};

// The array indices, operands, failure points and aliasing choices are fixed
// here. The runtime only instantiates the requested objects and executes calls.
constexpr const char* kMaps[] = {"{}", "{a:['p','q']}", "{a:'p'}", "{a:'z',b:'p'}", "{a:7}"};

std::vector<Scenario> Scenarios() {
  const string values[] = {"0", "1", "2", "'boom'"};
  const string getters[] = {"0", "'boom'", "'self'"};
  std::vector<Scenario> cases;
  for (const auto& a : values)
    for (const auto& c : values)
      for (const string d : {"0", "1"})
        cases.push_back({"guarded", "return () => f(fn('a'," + a + "),fn('c'," + c + ")," + d +
                                     ",fn('g',0),fn('h',0));"});

  for (const auto& a : values) {
    for (const auto& t : values) {
      const string x = "object('x'," + a + "," + t + ",0,() => x);";
      for (const auto& d : getters) {
        cases.push_back({"throwingOperand",
                         "let x; const y = object('y',0,0," + d + ",() => x); x = " + x +
                         "return () => f(x,y,fn('g',0),fn('h',0));"});
        // The original runs both aliasing choices for each getter variant,
        // even though asyncCompound itself does not use that getter.
        for (bool alias : {false, true}) {
          const string y = alias ? "x" : "object('y',0,0,0,() => y)";
          const string reject = a == "'boom'" ? "throw failure;" : "";
          cases.push_back({"asyncCompound",
                           "const x = " + x + "const y = " + y +
                           "; return () => f(x,y,async () => { note('g'); " + reject + " });"});
        }
      }
    }
  }

  for (const auto& d : getters) {
    for (int count : {0, 1, 3}) {
      string build = "const xs = []; const y = object('y',0,0," + d + ",() => xs[0]);";
      for (int i = 0; i < count; ++i) {
        const auto index = std::to_string(i);
        build += "xs.push(object('x" + index + "'," + std::to_string(i % 2) + "," +
                 std::to_string((i + 1) % 3) + ",0,() => xs[" + index + "]));";
      }
      cases.push_back({"asyncThrowingOperand",
                       build + "return () => f(xs,y,async v => { note('g',xs.indexOf(v)); });"});
    }
  }

  for (size_t i = 0; i < std::size(kMaps); ++i) {
    for (const string description : {"'p'", "'z'"}) {
      for (const string mode : {"ok", "throw", "reject"}) {
        const string getter = mode == "throw" ? "throw failure;" : "return description;";
        const string reject = mode == "reject" ? "throw failure;" : "";
        cases.push_back({"nestedPattern",
                         "const description = " + description +
                         "; const specs = [{description},{get description(){note('getter');" + getter +
                         "}}]; const callback = async k => { note('fn',k);" + reject +
                         "}; return () => f(specs, maps[" + std::to_string(i) +
                         "], callback, m => note('log',m.split('\\n')[0]));"});
      }
    }
  }
  for (const string name : {"consume", "consumeWithTail"}) {
    for (bool reject : {true, false}) {
      const string fail = reject ? "if (item === 2) throw failure;" : "";
      cases.push_back({name, "const rows = [[],[2,3],null,[],[4]];"
                             "return () => f(rows,async item => { note('visit',item);" + fail + "},note);"});
    }
  }
  return cases;
}

constexpr char kRuntime[] = R"js(
import {readFile} from 'node:fs/promises';
import {pathToFileURL} from 'node:url';
const original = await import('data:text/javascript;base64,' + (await readFile(process.argv[2])).toString('base64'));
const emitted = await import(pathToFileURL(process.argv[3]));
const exports = [Object.keys(original).sort(), Object.keys(emitted).sort()];
const failure = new Error('boom');
const logs = [];
async function observe(f, build) {
  const log = [], ids = new Map();
  // Never inspect the contents of an operand object. A getter read would
  // change the very trace being compared. Each observation owns its ID map.
  function encode(value) {
    if (value === failure) return ['failure'];
    if (value instanceof Error) return ['error', value.constructor.name];
    if (typeof value === 'function') return ['fn'];
    if (value === null) return ['null'];
    if (typeof value === 'object') {
      if (!ids.has(value)) ids.set(value, ids.size);
      return ['object', ids.get(value)];
    }
    if (Object.is(value, -0)) return ['number', '-0'];
    return [typeof value, String(value)];
  }
  const note = (...events) => { log.push(events.map(encode)); };
  const fn = (tag, value) => (...args) => {
    note(tag, ...args);
    if (value === 'boom') throw failure;
    return value;
  };
  const object = (tag, a, t, d, self) => ({
    a:fn(tag + '.a', a), t:fn(tag + '.t', t), i:fn(tag + '.i', a),
    get d() {
      note(tag + '.d');
      if (d === 'boom') throw failure;
      return d === 'self' ? self() : d;
    }
  });
  const call = build(f, note, fn, object);
  try { note('result', await call()); } catch (e) { note('throw', e); }
  return log;
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  const auto cases = Scenarios();
  // Use the isolated fixture workspace rather than a command line large
  // enough to exceed Windows argument limits.
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime << "const maps = [";
  for (auto map : kMaps) runtime << map << ',';
  runtime << "];\n";
  for (const auto& item : cases) {
    runtime << "{ const build = (f,note,fn,object) => {" << item.build << "};\n"
            << "logs.push([await observe(original." << item.name << ",build),"
            << "await observe(emitted." << item.name << ",build)]); }\n";
  }
  runtime << "console.log(JSON.stringify({exports,logs}));\n";
  runtime.close();
  Require(runtime.good(), "cannot write protected condition observations");
  const auto report = Json::parse(RunChecked({node.string(), "observe.mjs", source.string(), emitted.string()}));
  const auto& names = report.at("exports");
  Require(names.size() == 2 && names.at(0) == names.at(1), "module exports differ: " + names.dump());
  const auto& rows = report.at("logs");
  Require(rows.is_array() && rows.size() == cases.size() && rows.size() >= 200 && rows.size() == 219,
          "incomplete protected condition matrix: " + std::to_string(rows.size()));
  for (size_t i = 0; i < cases.size(); ++i) {
    const auto& pair = rows.at(i);
    if (!pair.is_array() || pair.size() != 2 || pair.at(0) != pair.at(1))
      throw std::runtime_error(emitted.string() + " " + cases[i].name + " case " +
                               std::to_string(i) + ": " + cases[i].build + " " + pair.dump());
  }
  return rows.size();
}
}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/protected_conditions",
                                      {"conditions-O0.abc", "conditions-O1.abc"}, Compare);
}

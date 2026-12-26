// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/event_correspondence.h"
#include "node_evidence.h"

#include <filesystem>
#include <stdexcept>
#include <string>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::Json;
using std::string;

// Separate data URLs avoid sharing module state even for identical source.
// Never inspect a callable proxy while serializing its result or arguments:
// a property lookup would itself become an additional observable event.
constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
function load(path, id) {
  const text = readFileSync(path, 'utf8') + '\n// ' + id;
  return import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
}
function snapshot(value) {
  if (typeof value === 'function') return ['proxy'];
  if (value === null) return ['null'];
  if (Array.isArray(value)) return ['array', Array.from(value, snapshot)];
  if (typeof value === 'object')
    return ['object', Object.fromEntries(Object.keys(value).map(k => [k, snapshot(value[k])]))];
  if (Object.is(value, -0)) return ['number', '-0'];
  return [typeof value, String(value)];
}
function observe(module, args) {
  const log = [];
  const recorder = path => new Proxy(function () {}, {
    get(_, key) {
      log.push(['get', path, String(key)]);
      return recorder(path + '.' + String(key));
    },
    apply(_, self, values) {
      log.push(['call', path, values.map(snapshot)]);
      return values.length;
    }
  });
  let value;
  try { value = module.f(recorder('o'), ...args); }
  catch (error) { return {args, threw:String(error), log}; }
  return {args, value:snapshot(value), log};
}
)js";

void CompareObservation(const Json& expected, const Json& actual, const Json& input,
                        const fs::path& emitted) {
  const auto context = emitted.string() + " input " + input.dump();
  Require(expected.at("args") == input && actual.at("args") == input, context + ": wrong arguments");
  const auto& before = expected.at("log");
  const auto& after = actual.at("log");
  Require(before.is_array() && after.is_array(), context + ": missing proxy trace");
  Require(before.size() == after.size(), context + ": expected " + std::to_string(before.size()) +
          " events, observed " + std::to_string(after.size()));
  for (size_t i = 0; i < before.size(); ++i) {
    if (before.at(i) != after.at(i))
      throw std::runtime_error(context + " event " + std::to_string(i) + ": expected " +
                               before.at(i).dump() + ", observed " + after.at(i).dump());
  }
  Require(expected == actual, context + ": result or thrown value differs");
}

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  const auto inputs = Json::array({Json::array({3}), Json::array({-1}),
                                   Json::array({0, 2}), Json::array({"x", 1})});
  // Run the entire input sequence on one module before loading the next.
  string runtime = kRuntime;
  runtime += "const results = [];\n";
  for (int side : {1, 2}) {
    const auto id = std::to_string(side);
    runtime += "{ const module = await load(process.argv[" + id + "]," + id + ");\n";
    for (const auto& args : inputs) runtime += "results.push(observe(module," + args.dump() + "));\n";
    runtime += "}\n";
  }
  runtime += "console.log(JSON.stringify(results));\n";
  const auto rows = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", runtime,
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == inputs.size() * 2 && inputs.size() >= 4,
          "incomplete long-form differential: " + emitted.string());
  for (size_t i = 0; i < inputs.size(); ++i)
    CompareObservation(rows.at(i), rows.at(i + inputs.size()), inputs.at(i), emitted);
  return inputs.size();
}
}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/long_forms",
                                      {"debugger.abc", "wide_lexical.abc", "long_jumps.abc",
                                       "callable_names.abc", "long_jumps-O1.abc"}, Compare);
}

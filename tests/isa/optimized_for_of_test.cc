// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/event_correspondence.h"
#include "node_evidence.h"

#include <filesystem>
#include <iterator>
#include <string>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::Json;
using std::string;

// Distinct URLs force a fresh evaluation even for identical source text.
// Preserve JS values that JSON would otherwise omit or convert to null.
constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
async function load(path, id) {
  const bytes = Buffer.from(readFileSync(path, 'utf8') + '\n// ' + id);
  return import('data:text/javascript;base64,' + bytes.toString('base64'));
}
function encode(key, value) {
  if (typeof value === 'function' || typeof value === 'symbol') return {type:typeof value};
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
async function observe(path, id) {
  const m = await load(path, id);
  const seen = [], log = [];
  const iterable = items => ({[Symbol.iterator]() {
    let i = 0;
    return {
      next() {
        log.push('next');
        return i < items.length ? {value: items[i++], done:false} : {value:undefined, done:true};
      },
      return() { log.push('return'); return {done:true}; }
    };
  }});
  const attempt = f => {
    try { return ['ok', f()]; }
    catch (error) { return ['error', error.constructor.name]; }
  };
  const results = [
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  // Keep one trace across exhaustion and iterator close on throw, return and break.
  constexpr const char* inputs[] = {
      "attempt(() => m.each([1, 2], x => seen.push(x)))",
      "attempt(() => m.total([1, 2, 3]))",
      "attempt(() => m.first([1, 2, 3]))",
      "attempt(() => m.first([]))",
      "attempt(() => m.until([1, 2, 3, 4]))",
      "attempt(() => m.skip([1, 2, 3]))",
      "attempt(() => m.source(iterable([1, 2, 3]), x => x * 2))",
      "attempt(() => m.source(iterable([1, 2]), x => { if (x === 2) throw new Error('boom'); return x; }))",
      "attempt(() => m.each(null, x => x))",
      "attempt(() => m.first(iterable([1, 5, 9])))",
      "attempt(() => m.until(iterable([1, 3, 4])))",
  };
  static_assert(std::size(inputs) == 11);
  string runtime = kRuntime;
  for (const string input : inputs) runtime += "  " + input + ",\n";
  runtime += R"js(
  ];
  return {results, seen, log};
}
const original = await observe(process.argv[1], 1);
const emitted = await observe(process.argv[2], 2);
console.log(JSON.stringify([original, emitted], encode));
)js";
  const auto pair = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", runtime,
                                           source.string(), emitted.string()}));
  Require(pair.is_array() && pair.size() == 2, "missing differential observations");
  const auto& original = pair.at(0);
  const auto& actual = pair.at(1);
  const auto& results = original.at("results");
  Require(results.is_array() && results.size() == std::size(inputs) && results.size() >= 11,
          "incomplete input matrix: " + source.string());
  Require(actual == original, emitted.string() + ": expected " + original.dump() +
                              ", observed " + actual.dump());
  return results.size();
}

}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/optimized_for_of",
                                      {"loops-default.abc", "loops-O0.abc", "loops-O1.abc"}, Compare);
}

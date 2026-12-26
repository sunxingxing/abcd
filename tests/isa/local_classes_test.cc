// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/event_correspondence.h"
#include "node_evidence.h"

#include <filesystem>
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
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
async function trace(path, id) {
  const m = await load(path, id);
  const log = [];
  const p = m.param(x => { log.push(['cb', x]); return x * 2; });
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  Require(cli_fixture::Read(emitted).find("class H") != string::npos,
          "missing local class H: " + emitted.string());
  // Keep each multi-argument push intact: callbacks append to the same log
  // during argument evaluation, before the enclosing push runs.
  string runtime = kRuntime;
  for (const string statement : {
           "log.push(p.done(3),p.done(4),Object.getOwnPropertyNames(Object.getPrototypeOf(p)))",
           "const h = m.hoisted(5)", "log.push(h.m(),h.m())",
           "const u = m.mutable(1), v = m.mutable(10)", "log.push(u.m(),u.m(),v.m(),u.m())",
           "const r = m.moduleRead()", "log.push(r.m())",
           "const r2 = m.moduleRead()", "log.push(r.m(),r2.m())",
           "log.push(p.constructor.name,p.constructor.length,typeof p.constructor)"})
    runtime += statement + ";\n";
  runtime += R"js(
  return log;
}
const emitted = await trace(process.argv[2],0);
const original = await trace(process.argv[1],1);
console.log(JSON.stringify([[emitted,original]],encode));
)js";
  const auto rows = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", runtime,
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() >= 1, "missing local class trace");
  for (const auto& pair : rows)
    Require(pair.is_array() && pair.size() == 2 && pair.at(0) == pair.at(1),
            emitted.string() + ": " + pair.dump());
  return rows.size();
}

}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/local_classes",
                                      {"classes-O0.abc", "classes-O1.abc"}, Compare);
}

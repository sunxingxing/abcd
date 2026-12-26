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
function shape(f) {
  const construct = () => {
    try { new f(); return 'constructed'; } catch (e) { return e.constructor.name; }
  };
  return [f.name, f.length, typeof f, Object.hasOwn(f, 'prototype'), construct()];
}
function make(m) {
  const o = m.make(5);
  return [Object.keys(o), o.add(1), o.self(), shape(o.add), shape(o.self)];
}
function capture(m, ok) {
  const log = [];
  const h = m.capture(v => log.push(['resolve', v]), v => log.push(['reject', v]));
  h.onResult({ok, v: 7});
  return [log, shape(h.onResult)];
}
const guarded = (m, list) => m.guarded(list);
const plain = m => [m.plain.m(3, 4), m.plain.n, Object.keys(m.plain), shape(m.plain.m)];
const fetchMethod = async m => [await m.asyncs.fetch(1), m.asyncs.fetch.constructor.name,
                                shape(m.asyncs.fetch).slice(0, 4)];
const range = m => [[...m.gens.range(4)], m.gens.range.constructor.name,
                    m.gens.range.name, m.gens.range.length];
function nested(m) {
  const o = m.nested(9);
  return [o.outer().inner(), shape(o.outer), shape(o.outer().inner)];
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  const auto text = cli_fixture::Read(emitted);
  Require(text.find("onResult(") != string::npos, "missing onResult( in " + emitted.string());
  Require(text.find("async fetch(") != string::npos, "missing async fetch( in " + emitted.string());
  Require(text.find("*range(") != string::npos, "missing *range( in " + emitted.string());
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& fn, const string& args = "") {
    labels.push_back(fn + "(" + args + ")");
    runtime << "{ const args = [" << args << "]; rows.push([await " << fn << "(b, ...args), "
            << "await " << fn << "(a, ...args)]); }\n";
  };
  add("make");
  for (const auto* ok : {"true", "false"}) add("capture", ok);
  for (const auto* list : {"[11,12]", "null"}) add("guarded", list);
  add("plain");
  add("fetchMethod");
  add("range");
  add("nested");
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 9,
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
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/object_methods",
                                      {"methods-O0.abc", "methods-O1.abc"}, Compare);
}

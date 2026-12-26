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
function sink(log, failAt) {
  const kept = [];
  let n = 0;
  const step = what => { if (++n === failAt) throw new RangeError(what + n); };
  return {
    kept,
    push(v) { log.push(['push', v]); step('push'); },
    keep(f) { log.push(['keep']); kept.push(f); step('keep'); }
  };
}
function iterable(log, items, closing) {
  return {[Symbol.iterator]() {
    let i = 0;
    log.push('acquire');
    return {
      next() {
        log.push(['next', i]);
        return i < items.length ? {value: items[i++], done: false} : {done: true};
      },
      ...(closing && {return() { log.push('return'); return {}; }})
    };
  }};
}
function items(log, labels, throwAt) {
  return labels.map((label, i) => ({get label() {
    log.push(['label', i]);
    if (i === throwAt) throw new TypeError('label' + i);
    return label;
  }}));
}
function observe(m, name, build) {
  const log = [], args = build(log), s = args[args.length - 1], fn = m[name];
  try { log.push(['result', fn(...args)]); }
  catch (e) { log.push(['throw', e.constructor.name, e.message]); }
  log.push(['deferred', s.kept.map(f => f())]);
  return log;
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  const auto text = cli_fixture::Read(emitted);
  Require(text.find("try") == string::npos, "unexpected try in " + emitted.string());
  size_t loops = 0;
  for (auto pos = text.find(" of "); pos != string::npos; pos = text.find(" of ", pos + 4)) ++loops;
  Require(loops == 4, "expected four for-of loops in " + emitted.string());
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& fn, const string& args = "") {
    labels.push_back(fn + "(" + args + ")");
    runtime << "{ const args = [" << args << "]; rows.push([" << fn << "(b, ...args), "
            << "" << fn << "(a, ...args)]); }\n";
  };
  for (const string closing : {"true", "false"}) {
    for (const string labels_arg : {"[]", "['x']", "['x','y','z']"}) {
      for (const string fail : {"0", "1", "2", "3", "4"}) {
        for (const string throw_at : {"-1", "0", "1"}) {
          const auto tail = "iterable(log, items(log," + labels_arg + "," + throw_at + ")," +
                            closing + "), sink(log," + fail + ")]";
          add("observe", "'captured', log => [" + tail);
          add("observe", "'nested', log => [" + tail);
          add("observe", "'sequential', log => [iterable(log,[1,2]," + closing + ")," + tail);
        }
      }
    }
  }
  for (const string name : {"'captured'", "'nested'"}) {
    add("observe", name + ", log => [[{label:'p'},{label:'q'}], sink(log,0)]");
    add("observe", name + ", log => [new Set([{label:'s'}]), sink(log,0)]");
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() > 150,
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
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/for_of_scopes",
                                      {"scopes-O0.abc", "scopes-O1.abc"}, Compare);
}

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
function iterable(log, items) {
  return {[Symbol.iterator]() {
    let i = 0;
    return {
      next() {
        log.push(['next', i]);
        return i < items.length ? {value: items[i++], done: false} : {done: true};
      },
      return() { log.push('return'); return {}; }
    };
  }};
}
function sink(log, failAt) {
  let n = 0;
  return {
    push(x) {
      log.push(['push', x]);
      if (++n === failAt) throw new TypeError('push' + n);
    },
    after(x) { log.push(['after', x]); },
    log(t) { log.push(['log', t]); }
  };
}
async function settle(f) {
  try { return ['ok', await f()]; }
  catch (e) { return ['throw', e.constructor.name, e.message]; }
}
async function observe(m, name, items, failPush, failHook) {
  const log = [];
  const inputs = failHook === null ? items : items.map((x, i) => async () => {
    log.push(['hook', x]);
    if (i + 1 === failHook) throw new Error('h' + x);
  });
  log.push(await settle(() => m[name](iterable(log, inputs), sink(log, failPush))));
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
    runtime << "rows.push([await observe(b," << args << "), await observe(a," << args << ")]);\n";
  };
  for (const auto* items : {"[]", "[1]", "[1,2,3]"}) {
    for (const auto* fail : {"0", "1", "2", "3"}) {
      for (const auto* name : {"logged", "skipping", "replacing"}) {
        add(Json(name).dump() + "," + items + "," + fail + ",null");
      }
      for (const auto* name : {"rethrowing", "tolerant"}) {
        add(Json(name).dump() + "," + items + ",0," + fail);
      }
    }
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 60,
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
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/for_of_user_try",
                                      {"user_try-O0.abc", "user_try-O1.abc"}, Compare);
}

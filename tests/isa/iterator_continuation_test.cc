// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/event_correspondence.h"
#include "node_evidence.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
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
function observe(module, name, config) {
  const log = [];
  const user = label => Object.assign(new Error(label), {user: true});
  const value = {
    get value() { log.push('payload:get'); if (config.fail === 'payload') throw user('payload'); return 7; },
    [Symbol.toPrimitive](hint) { log.push(['coerce', hint]); if (config.fail === 'coerce') throw user('coerce'); return 7; },
  };
  const fallback = {fallback: true};
  const encode = x => x === value ? 'value-identity' : x === fallback ? 'fallback-identity' : x;
  const xs = {
    get [Symbol.iterator]() {
      log.push('iterator:get');
      return function() {
        log.push('iterator:call'); let i = 0;
        return {
          get next() { log.push('next:get'); return function() {
            log.push('next:call');
            if (config.fail === 'next') throw user('next');
            return {get done() { log.push('done'); return i >= config.items.length; },
              get value() { log.push('value'); return config.items[i++]; }};
          }; },
          get return() {
            log.push('return:get');
            if (config.close === 'get-throw') throw user('close-get');
            if (config.close === 'missing') return undefined;
            if (config.close === 'null') return null;
            return function() {
              log.push('return:call');
              if (config.close === 'call-throw') throw user('close-call');
              if (config.close === 'primitive') return 1;
              return {};
            };
          },
        };
      };
    },
  };
  const select = x => { log.push(['select', x]); if (config.fail === 'select') throw user('select'); return config.action; };
  const read = x => { log.push(['read', x]); if (config.fail === 'read') throw user('read'); return config.identity ? value : config.n; };
  const valid = n => { log.push(['valid', encode(n)]); if (config.fail === 'valid') throw user('valid'); return config.valid; };
  const finish = n => { log.push(['finish', encode(n)]); if (config.fail === 'finish') throw user('finish'); return n; };
  try {
    const fn = name === 'captured' ? module[name](fallback) : module[name];
    return {kind: 'return', value: encode(fn(xs, select, read, valid, finish)), log};
  } catch (error) {
    return {kind: 'throw', error: error.constructor.name, ...(error.user ? {message: error.message} : {}), log};
  }
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  // RunFrozenModules exports each ABC into its own workspace child.
  const auto relative = emitted.lexically_relative(fs::current_path());
  Require(!relative.empty(), "missing export path");
  const auto product = Json::parse(cli_fixture::Read(*relative.begin() / "manifest.json"));
  Require(product.at("source_contract") == "language_source_v10", "unexpected source contract");
  const auto text = cli_fixture::Read(emitted);
  Require(text.find(" of ") != string::npos, "missing for-of in " + emitted.string());
  Require(!std::regex_search(text, std::regex(R"(\.\s*return\s*\()")),
          "explicit iterator return in " + emitted.string());
  constexpr char kExports[] = R"js(
import {readFileSync} from 'node:fs';
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const a = await load(process.argv[1]), b = await load(process.argv[2]);
console.log(JSON.stringify([Object.keys(a), Object.keys(b), Object.keys(a).map(k => typeof b[k])]));
)js";
  const auto exports = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", kExports,
                                              source.string(), emitted.string()}));
  const auto& names = exports.at(0);
  Require(names.is_array(), "expected original module exports");
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& fn, const string& args) {
    labels.push_back(fn + "(" + args + ")");
    runtime << "{ const args = [" << args << "]; rows.push([" << fn << "(b, ...args), "
            << fn << "(a, ...args)]); }\n";
  };
  for (size_t index = 0; index < names.size(); ++index) {
    const string name = names.at(index).dump();
    Require(exports.at(2).at(index) == "function", "missing emitted function: " + name);
    for (const string items : {"[]", "[3]", "[3,4]"}) {
      for (const string action : {"0", "1", "2"}) {
        for (const string valid : {"false", "true"}) {
          for (const string n : {"0", "7", "null", "undefined", "false"}) {
            for (const auto* close : {"object", "missing", "null", "get-throw", "call-throw", "primitive"}) {
              add("observe", name + ",{items:" + items + ",action:" + action + ",valid:" + valid +
                             ",n:" + n + ",close:'" + close + "'}");
            }
          }
        }
      }
    }
    for (const string fail : {"select", "read", "valid", "finish", "next", "payload", "coerce"}) {
      const auto identity = fail == "payload" || fail == "coerce" ? "true" : "false";
      for (const auto* close : {"object", "get-throw", "call-throw", "primitive"}) {
        add("observe", name + ",{items:[3],action:1,valid:true,n:7,close:'" + close +
                       "',fail:'" + fail + "',identity:" + identity + "}");
      }
    }
    for (const auto* action : {"0", "1", "2"}) {
      add("observe", name + ",{items:[3],action:" + action + ",valid:true,n:7,close:'object',identity:true}");
    }
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 450,
          "incomplete observations: " + emitted.string());
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    if (!pair.is_array() || pair.size() != 2 || pair.at(0) != pair.at(1)) {
      Require(false, emitted.string() + " " + labels[i] + ": " + pair.dump());
    }
  }
  std::cout << source.filename().string() << ": " << rows.size() << " Node comparisons" << std::endl;
  return rows.size();
}
}  // namespace

int main(int argc, char** argv) {
  return isa_oracle::RunFrozenModules(argc, argv, __FILE__, "tests/fixtures/isa/iterator_continuation",
                                      {"choose-O0.abc", "choose-O1.abc", "variants-O0.abc", "variants-O1.abc"}, Compare);
}

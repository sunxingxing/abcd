// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "node_evidence.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using cli_fixture::Read;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using isa_oracle::NodeEvidence;
using std::string;

using Strings = std::vector<string>;

void Write(const fs::path& path, const string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';

let fresh = 0;
const load = path => import('data:text/javascript;base64,' +
    Buffer.from(`${readFileSync(path, 'utf8')}\n// ${++fresh}`).toString('base64'));
const symbol = Symbol('s');
const describe = o => Reflect.ownKeys(o).map(k => [typeof k === 'symbol' ? 'symbol' : k, o[k],
    Object.getOwnPropertyDescriptor(o, k).enumerable]);
async function observe(path, run) {
  const module = await load(path);
  const log = [], results = [];
  const failure = new Error('getter'), save = {};
  const direct = (name,key) => {
    try { results.push([name, describe(module[name](key, 'x'))]); }
    catch (error) { results.push([name,'threw',error.message]); }
  };
  const keyBox = (key, name = 'get') => ({get key() {
    log.push(name);
    if (key === failure) throw failure;
    return key;
  }});
  const call = (name, inputs) => {
    try {
      const result = module[name](...inputs);
      results.push([name, result === failure ? 'caught getter' :
          result instanceof Error ? result.message : describe(result).map(([key, value, enumerable]) =>
            [key, value === save ? 'original value' : value, enumerable])]);
    } catch (error) { results.push([name, 'threw', error === failure, error.message]); }
  };
  const send = (name,key) => {
    const target = {get send() {
      log.push('callee');
      return function (first, object, second) {
        log.push(['invoked', this === target, first, object === second]);
        return object;
      };
    }};
    const box = Object.defineProperties(keyBox(key), {
      first: {get() {
        log.push('first argument');
        Object.defineProperty(target, 'send', {value: () => { throw new Error('new callee'); }});
        return 'first';
      }},
      rest: {get() {
        log.push('spread argument');
        if (key === failure) throw failure;
        return {get source() { log.push('spread getter'); return save; }};
      }},
    });
    call(name, [target, box, save]);
  };
  run({direct,call,keyBox,send,save,log,failure});
  return {results,log};
}
)js";

size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  RunChecked({tools.node.string(), "--check", emitted.string()});
  std::ostringstream body;
  body << kRuntime << "function run({direct,call,keyBox,send,save,log,failure}) {\n";
  Strings keys{"'k'", "3", "0", "symbol", "{toString(){log.push('toString');return 'obj';}}",
               "{toString(){log.push('throw');throw new Error('key');}}"};
  for (const auto* name : {"only", "mixed", "indexed", "repeated"}) {
    for (const auto& key : keys) body << "direct('" << name << "'," << key << ");\n";
  }
  keys.insert(keys.end(), {"'__proto__'", "failure"});
  for (const auto& key : keys) {
    body << "{const key=" << key << ";\n" << R"js(
call('readKey',[keyBox(key),save]);
call('readKeys',[{a:keyBox(key,'first getter'),b:keyBox(symbol,'second getter')},save]);
call('selectedValue',[keyBox(key),true]);
call('selectedValue',[keyBox(key),false]);
call('caughtKey',[keyBox(key),save]);
call('constantValue',[keyBox(key)]);
const box = {get value(){log.push('late value');if(key===failure)throw failure;return save;}};
call('knownKey',[box,true]);
call('knownKey',[box,false]);
)js";
    for (const auto* name : {"sendKey", "sendSpread", "saveKey"}) body << "send('" << name << "',key);\n";
    body << "}\n";
  }
  body << R"js(
}
const results = [await observe(process.argv[2],run),await observe(process.argv[3],run)];
console.log(JSON.stringify(results,(_,v)=>v===undefined?{type:'undefined'}:v));
)js";
  Write("observe.mjs", body.str());
  const auto rows = Json::parse(RunChecked({tools.node.string(), "observe.mjs", source.string(), emitted.string()}));
  Require(rows.at(0) == rows.at(1), emitted.string() + rows.dump());
  const auto count = rows.at(0).at("results").size();
  Require(count == 112, "incomplete computed literal observations");
  return count;
}

void Order(const fs::path& compiler, const fs::path& emitted, const string& stem) {
  for (const string level : {"0", "1", "2"}) {
    auto assembly = RunChecked({compiler.string(), "--module", "--merge-abc", "--extension=ts",
        "--target-api-version=18", "--record-name=keys", "--opt-level=" + level,
        "--output=" + stem + "-" + level + ".abc", "--dump-assembly", fs::relative(emitted).generic_string()});
    std::erase(assembly, '\r');
    for (const string name : {"direct", "call", "caught"}) {
      const string header = "keys.#*#" + name + "(";
      const auto pos = assembly.find(header);
      Require(pos != string::npos, "missing function: " + name);
      const auto start = pos + header.size();
      std::istringstream lines(assembly.substr(start, assembly.find("\n}", start) - start));
      int phase = 0;
      for (string line; std::getline(lines, line);) {
        if (phase == 2 && line.find("callruntime.definefieldbyvalue") != string::npos) {
          phase = 3;
          break;
        }
        if (line.find("ldobjbyname") == string::npos) continue;
        if (phase == 0 && line.ends_with(", key")) phase = 1;
        else if (phase == 1 && line.ends_with(", value")) phase = 2;
      }
      Require(phase == 3, stem + "/" + level + "/" + name + " key/value order");
    }
  }
}

fs::path Pinned(const char* variable, const char* explicit_path, const fs::path& fallback) {
  const char* path = explicit_path ? explicit_path : std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned SDK tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  const bool extra = argc == 6 && string(argv[5]) == "--sdk-only";
  Require(argc == 5 || extra, "usage: engine probe source_root node [--sdk-only]");
  const auto root = fs::canonical(argv[3]);
  const fs::path sdk = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony";
  auto compiler = sdk / "ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc";
  auto disassembler = sdk / "toolchains/ark_disasm";
#ifdef __APPLE__
  if (const auto* path = std::getenv("ABCD_SDK_COMPILER"); path && *path) compiler = fs::absolute(path);
  if (const auto* path = std::getenv("ABCD_SDK_DISASM"); path && *path) disassembler = fs::absolute(path);
#endif
  fs::path evidence;
  if (const auto* path = std::getenv("ABCD_ISA_ORACLE_DIR"); path && *path) evidence = fs::absolute(path);
  const isa_oracle::NodeEvidence tools{
      evidence, fs::canonical(argv[0]), fs::canonical(__FILE__), fs::canonical(argv[1]), fs::canonical(argv[2]),
      fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", nullptr, compiler),
      Pinned("ABCD_PINNED_DISASM", nullptr, disassembler)};
  cli_fixture::Workspace workspace;
  const auto directory = root / "tests/fixtures/isa/computed_literals";
  const auto manifest = Json::parse(Read(directory / "manifest.json"));
  if (extra) {
    if (!fs::is_regular_file(tools.compiler)) {
      std::cerr << "Missing SDK tool: pinned es2abc\n";
      return 77;
    }
    Require(FileDigest(tools.compiler) == manifest.at("compiler_sha256").get<string>(), "compiler mismatch");
  }
  if (!tools.destination.empty() && fs::is_regular_file(tools.compiler) &&
      fs::is_regular_file(tools.disassembler)) {
    Require(FileDigest(tools.compiler) == manifest.at("compiler_sha256").get<string>(), "compiler mismatch");
    Require(FileDigest(tools.disassembler) == manifest.at("disassembler_sha256").get<string>(),
            "disassembler mismatch");
  }
  std::set<string> pending{"literals-default.abc","literals-O0.abc","literals-O1.abc",
                           "ark-order-O0.abc","ark-order-O1.abc","ark-order-O2.abc"};
  for (const auto& entry : manifest.at("fixtures")) {
    const auto abc = root / entry.at("path").get<string>();
    const auto source = root / entry.at("source").get<string>();
    Require(abc.parent_path() == directory && pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    const bool ark = entry.value("ark_key_order", false);
    Require(ark == (source.extension() == ".ts"), source.string());
    if (extra && !ark) continue;
    const auto out = fs::absolute(abc.stem());
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source", "--debug-artifacts"});
    const auto product = Json::parse(Read(out / "manifest.json"));
    const auto& records = product.at("records");
    Require(records.is_array() && !records.empty(), abc.string());
    const auto& record = records.back();
    Require(record.at("source_status") == 0, record.dump());
    const auto emitted = out / record.at("source").get<string>();
    if (ark) {
      Require(record.at("source_language") == "arkts" && emitted.extension() == ".ets" &&
              !record.contains("host_operations"), record.dump());
      if (extra) Order(tools.compiler, emitted, abc.stem().string());
    } else {
      tools.Record(abc, out, source, Compare(tools, source, emitted));
    }
  }
  Require(pending.empty(), "missing computed literal fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

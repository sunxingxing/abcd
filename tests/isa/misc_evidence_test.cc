// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "fixture_replay.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
#include <sstream>
#include <exception>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using cli_fixture::Read;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using std::string;

void CheckInstructions(const fs::path& probe, const fs::path& abc, const Json& opcodes) {
  std::istringstream rows(RunChecked({probe.string(), abc.string()}));
  std::set<unsigned> seen;
  for (string line; std::getline(rows, line);) {
    const auto row = Json::parse(line);
    if (row.at("type") == "instruction") seen.insert(row.at("encoding").at("opcode").get<unsigned>());
  }
  Require(seen == opcodes.get<std::set<unsigned>>(),
          abc.string() + ": expected " + opcodes.dump() + ", observed " + Json(seen).dump());
}

// These are standard JavaScript boundaries, not evidence of an Ark execution.
void CheckHost(const fs::path& node) {
  const auto observed = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", R"js(
    const trace=[], token={};
    const promise=import({toString(){trace.push('coerce');throw token}});
    trace.push('after');
    let same,changed,invalidType;
    await promise.catch(e=>{same=e===token;trace.push('reject')});
    const saved=Symbol;
    try{globalThis.Symbol=function Replacement(){};changed=Symbol!==saved}
    finally{globalThis.Symbol=saved}
    const key=7, nameType=typeof ({[key]:function(){}})[7].name;
    const reads=[];
    const invalid={[Symbol.iterator]:{get next(){reads.push('next');return ()=>({done:true})}}};
    try{const [x]=invalid}catch(e){invalidType=e instanceof TypeError}
    console.log(JSON.stringify({trace,same,changed,nameType,invalidType,reads}));
  )js"}));
  Require(observed.at("same") == true, observed.dump());
  Require(observed.at("trace") == Json::array({"coerce", "after", "reject"}), observed.dump());
  Require(observed.at("changed") == true && observed.at("nameType") == "string", observed.dump());
  Require(observed.at("invalidType") == true && observed.at("reads") == Json::array(), observed.dump());
}

void CheckKeys(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  string input = R"js(
    import {readFileSync} from 'node:fs';
    const {make}=await import('data:text/javascript;base64,'+readFileSync(process.argv[1]).toString('base64'));
    const rows=[],stop={};
  )js";
  const std::vector<string> values{"'method'", "'constructor'", "'__proto__'", "3", "Symbol('key')"};
  for (const auto& value : values) {
    input += "{const value=" + value + ";";
    input += R"js(
      const hints=[];
      const C=make({[Symbol.toPrimitive](hint){hints.push(hint);return value}});
      const key=typeof value==='symbol'?value:String(value);
      const d=Object.getOwnPropertyDescriptor(C.prototype,key);
      let same=false;
      try{make({[Symbol.toPrimitive](){throw stop}})}catch(e){same=e===stop}
      const keys=Reflect.ownKeys(C.prototype).map(k=>typeof k==='symbol'?['symbol',k===key]:k);
      rows.push({hints,same,details:[C.name,keys,d.value.name,d.value.call(new C()),
                                   d.writable,d.enumerable,d.configurable]});
    }
    )js";
  }
  input += "console.log(JSON.stringify(rows));";
  auto observe = [&](const fs::path& path) {
    const auto rows = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", input, path.string()}));
    Require(rows.is_array() && rows.size() == values.size(), path.string());
    for (const auto& row : rows) {
      Require(row.at("hints") == Json::array({"string"}) && row.at("same") == true, path.string() + row.dump());
    }
    return rows;
  };
  const auto expected = observe(source);
  const auto actual = observe(emitted);
  for (std::size_t i = 0; i < values.size(); ++i) {
    Require(actual[i] == expected[i], emitted.string() + "/" + values[i] + ": " + actual[i].dump() +
                                      " expected " + expected[i].dump());
  }
}
}  // namespace

int main(int argc, char** argv) try {
  const bool sdk_only = argc == 6 && string(argv[5]) == "--sdk-only";
  Require(argc == 5 || sdk_only, "usage: engine probe source_root node [--sdk-only]");
  const auto engine = fs::canonical(argv[1]);
  const auto probe = fs::canonical(argv[2]);
  const auto root = fs::canonical(argv[3]);
  const auto node = fs::canonical(argv[4]);
  const fs::path directory = "tests/fixtures/isa/misc_evidence";
  const fs::path sdk = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony";
  auto compiler = sdk / "ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc";
  auto disassembler = sdk / "toolchains/ark_disasm";
  if (const auto* path = std::getenv("ABCD_ES2ABC"); path && *path) compiler = fs::absolute(path);
  if (const auto* path = std::getenv("ABCD_SDK_DISASM"); path && *path) disassembler = fs::absolute(path);
  if (sdk_only && (!fs::is_regular_file(compiler) || !fs::is_regular_file(disassembler))) {
    std::cerr << "Missing SDK tools for replay: " << compiler << " / " << disassembler << '\n';
    return 77;
  }
  cli_fixture::Workspace workspace;
  if (!sdk_only) CheckHost(node);
  const auto registry = Json::parse(Read(root / directory / "manifest.json"));
  std::set<string> pending;
  for (const string kind : {"namespace", "dynamic", "array_pattern", "symbol", "nameset", "property_key"}) {
    for (const auto* level : {"default", "O0", "O1"}) pending.insert(kind + "-" + level + ".abc");
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto abc = root / entry.at("path").get<string>();
    const auto source = root / entry.at("source").get<string>();
    Require(abc.parent_path() == root / directory && pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    if (sdk_only) {
      const auto rebuilt = fs::absolute(abc.filename());
      isa_oracle::ReplayFixture(compiler, entry, source, directory, rebuilt);
      RunChecked({disassembler.string(), fs::relative(rebuilt).generic_string(), abc.stem().string() + ".pa"});
      continue;
    }
    CheckInstructions(probe, abc, entry.at("opcodes"));
    const auto out = fs::absolute(abc.stem());
    RunChecked({engine.string(), abc.string(), out.string(), "--value-source", "--language-source",
                "--debug-artifacts"});
    const auto records = Json::parse(Read(out / "manifest.json")).at("records");
    Require(!records.empty(), abc.string());
    const auto& record = records.back();
    Require(record.at("source_status") == entry.at("source_status"), record.dump());
    const auto causes = record.value("source_failure", Json::object()).value("causes", Json::array());
    Require(causes == entry.at("causes"), record.dump());
    if (abc.stem().string().starts_with("property_key-")) {
      Require(source == root / directory / "property_key.js" && record.at("source_complete") == true, record.dump());
      CheckKeys(node, source, out / record.at("source").get<string>());
    }
  }
  Require(pending.empty(), "missing miscellaneous evidence fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

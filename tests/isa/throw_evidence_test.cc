// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "fixture_replay.h"
#include "node_evidence.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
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
using isa_oracle::NodeEvidence;
using std::string;

void CheckAssembly(const fs::path& disassembler, const fs::path& abc, const string& kind) {
  const auto listing = abc.stem().string() + ".pa";
  RunChecked({disassembler.string(), fs::relative(abc).generic_string(), listing});
  const auto text = Read(listing);
  if (kind == "delegate") Require(text.find("throw.notexists") != string::npos, listing);
  if (kind == "const") Require(text.find("throw.constassignment") != string::npos, listing);
  if (kind == "delete_super") {
    Require(text.find("throw.deletesuperproperty") == string::npos, listing);
    Require(text.find("delobjprop") != string::npos, listing);
  }
}

Json Observe(const fs::path& node, const fs::path& path, const string& input) {
  // The original fixtures use .js but are modules even without a package.json.
  const string load = "import {readFileSync} from 'node:fs';"
                      "const m=await import('data:text/javascript;base64,'+"
                      "readFileSync(process.argv[1]).toString('base64'));const rows=[];";
  return Json::parse(RunChecked({node.string(), "--input-type=module", "-e",
                                load + input + "console.log(JSON.stringify(rows,(_,v)=>v===undefined?{undefined:true}:v));",
                                path.string()}));
}

std::size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted,
                    const string& kind) {
  RunChecked({node.string(), "--check", emitted.string()});
  if (kind == "delete_super") {
    // The SDK lowers delete-super to delete-this. Verify the divergence without a receipt.
    const auto original = Observe(node, source,
        "try{new m.C().method()}catch(e){rows.push(e instanceof ReferenceError)}");
    const auto recovered = Observe(node, emitted,
        "const x=new m.C();x.x=1;rows.push(x.method(),Object.hasOwn(x,'x'));");
    Require(original == Json::array({true}) && recovered == Json::array({true, false}),
            original.dump() + " / " + recovered.dump());
    return 0;
  }
  string input;
  std::size_t cases = 0;
  Json expected;
  if (kind == "tdz") {
    input = "rows.push(m.tdz(false));try{m.tdz(true)}catch(e){rows.push(e instanceof ReferenceError)}";
    expected = Json::array({3, true});
    cases = 2;
  } else if (kind == "super_errors") {
    expected = Json::array();
    for (const string name : {"Twice", "Missing"}) {
      input += "{const C=m." + name + ";rows.push(typeof C);"
               "try{new C()}catch(e){rows.push(e instanceof ReferenceError)}}";
      expected.push_back("function");
      expected.push_back(true);
      ++cases;
    }
  } else if (kind == "delegate") {
    const std::vector<std::vector<string>> plans = {
        {"next(undefined)", "throw(1)", "next(undefined)"},
        {"next(undefined)", "next(undefined)", "next(undefined)", "next(undefined)"},
        {"next(undefined)", "return(2)"}};
    for (const string mode : {"throw", "no-throw", "no-return"}) {
      for (const auto& plan : plans) {
        input += "{const log=[],out=[],it={[Symbol.iterator](){return this},n:0,"
                 "next(v){log.push('next:'+v);return {value:++this.n,done:this.n>3}}};";
        if (mode != "no-return") input += "it.return=v=>{log.push('return:'+v);return {done:true,value:'r'}};";
        if (mode == "throw") input += "it.throw=v=>{log.push('throw:'+v);return {done:true,value:'t'}};";
        input += "const g=m.delegate(it);";
        for (const auto& op : plan) {
          input += "try{const r=g." + op + ";out.push([r.value,r.done])}"
                   "catch(e){out.push(['throw',e.constructor.name])}";
        }
        input += "rows.push([out,log]);}\n";
        ++cases;
      }
    }
  } else if (kind == "const") {
    for (const string rhs : {"return 1;", "throw new RangeError('r');"}) {
      input += "{const log=[];try{m.assign(()=>{log.push('rhs');" + rhs + "});rows.push(['ok',log])}"
               "catch(e){rows.push([e.constructor.name,e instanceof TypeError,log])}}\n";
      ++cases;
    }
  } else {
    Require(kind == "super", kind);
    for (const string value : {"undefined", "null", "0", "1", "'x'", "{}"}) {
      input += "{const v=" + value + ",x=new m.C(v);rows.push([x.value,x.extra].map("
               "p=>[typeof p,p===v,p]));}\n";
      ++cases;
    }
  }
  const auto original = Observe(node, source, input);
  const auto actual = Observe(node, emitted, input);
  if (!expected.is_null()) Require(original == expected, kind + ": " + original.dump());
  Require(original == actual, emitted.string() + ": " + actual.dump() + " expected " + original.dump());
  return cases;
}

fs::path Pinned(const char* variable, const fs::path& fallback) {
  const char* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned SDK tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  const bool sdk_only = argc == 6 && string(argv[5]) == "--sdk-only";
  Require(argc == 5 || sdk_only, "usage: engine probe source_root node [--sdk-only]");
  const auto root = fs::canonical(argv[3]);
  const fs::path sdk = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony";
  auto compiler = sdk / "ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc";
  auto local = compiler;
  if (const auto* path = std::getenv("ABCD_ES2ABC"); path && *path) local = fs::absolute(path);
  auto disassembler = sdk / "toolchains/ark_disasm";
  auto local_disasm = disassembler;
  if (const auto* path = std::getenv("ABCD_SDK_DISASM"); path && *path) local_disasm = fs::absolute(path);
  if (sdk_only && (!fs::is_regular_file(local) || !fs::is_regular_file(local_disasm))) {
    std::cerr << "Missing SDK tools for throw replay: " << local << " / " << local_disasm << '\n';
    return 77;
  }
#ifdef __APPLE__
  if (const auto* path = std::getenv("ABCD_SDK_COMPILER"); path && *path) compiler = fs::absolute(path);
  if (const auto* path = std::getenv("ABCD_SDK_DISASM"); path && *path) disassembler = fs::absolute(path);
#endif
  fs::path evidence;
  if (const auto* path = std::getenv("ABCD_ISA_ORACLE_DIR"); path && *path) evidence = fs::absolute(path);
  const isa_oracle::NodeEvidence tools{
      evidence, fs::canonical(argv[0]), fs::canonical(__FILE__), fs::canonical(argv[1]), fs::canonical(argv[2]),
      fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", compiler),
      Pinned("ABCD_PINNED_DISASM", disassembler)};
  cli_fixture::Workspace workspace;
  const fs::path directory = "tests/fixtures/isa/throws";
  const auto fixtures = root / directory;
  const auto registry = Json::parse(Read(fixtures / "manifest.json"));
  const std::set<string> supported{"const", "delegate", "delete_super", "super", "super_errors", "tdz"};
  std::set<string> pending;
  for (const auto& kind : supported) {
    for (const auto* level : {"default", "o0", "o1"}) pending.insert(kind + "-" + level + ".abc");
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto abc = fixtures / entry.at("path").get<string>();
    const auto source = fixtures / entry.at("source").get<string>();
    const auto kind = source.stem().string();
    if (supported.contains(kind)) Require(pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    if (sdk_only) {
      const auto rebuilt = fs::absolute(abc.filename());
      isa_oracle::ReplayFixture(local, entry, source, directory, rebuilt);
      CheckAssembly(local_disasm, rebuilt, kind);
      continue;
    }
    const auto out = fs::absolute(abc.stem());
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source",
                "--language-source", "--debug-artifacts"});
    const auto records = Json::parse(Read(out / "manifest.json")).at("records");
    const auto record = std::find_if(records.begin(), records.end(), [](const Json& row) {
      return row.value("source_status", -1) != 2;
    });
    Require(record != records.end(), abc.string());
    if (!supported.contains(kind)) {
      Require(record->at("source_status") != 0 && !record->at("source_failure").empty(), record->dump());
      continue;
    }
    Require(record->at("source_status") == 0, record->dump());
    const auto cases = Compare(tools.node, source, out / record->at("source").get<string>(), kind);
    if (cases) tools.Record(abc, out, source, cases);
  }
  Require(pending.empty(), "missing throw fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

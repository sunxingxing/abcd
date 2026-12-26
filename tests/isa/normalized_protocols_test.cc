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

void Write(const fs::path& path, const string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

struct Scenario {
  const char* name;
  const char* values = "[3,7,9]";
  int fail = -1;
  bool close = false;
  int reject = -1;
};

constexpr Scenario kScenarios[] = {
    {"normal"}, {"empty", "[]"}, {"object", "[token,7,9]"},
    {"fail0", "[3,7,9]", 0}, {"fail1", "[3,7,9]", 1}, {"fail2", "[3,7,9]", 2},
    {"close", "[3,7,9]", -1, true}, {"reject1", "[3,7,9]", -1, false, 1},
    {"reject2", "[3,7,9]", -1, false, 2}, {"null", "null"},
    {"object-reject1", "[token,7,9]", -1, false, 1},
};

// A distinct iterable and rejection identity for every call. The JSON replacer
// captures identities that would otherwise be lost when crossing processes.
string Inputs(const Scenario& scenario) {
  string code = R"js({
    const token={}, failure=new Error('user failure'), terminal={}, log=[];
    const encode=(_,v)=>v===token?'input identity':v===failure?'error identity':
      v===terminal?'completion identity':v===undefined?'undefined':
      v instanceof Error?['error',v.constructor.name]:v;
    let waits=0;
    const wait=async value=>{log.push(['wait',++waits,value]);
)js";
  if (scenario.reject > 0) code += "if(waits===" + std::to_string(scenario.reject) + ")throw failure;";
  code += "return value;};\n";
  if (string(scenario.values) == "null") return code + "const iterable=()=>null;\n";
  code += R"js(
    const iterable=()=>({get [Symbol.iterator](){
      log.push('iterator getter');
      return function(){
        log.push('iterator call');
        let index=0;
        const values=)js";
  code += scenario.values;
  code += ";return {next(){const i=index++;log.push(['next',i]);";
  if (scenario.fail >= 0) code += "if(i===" + std::to_string(scenario.fail) + ")throw failure;";
  code += R"js(
          return {get done(){log.push(['done',i]);return i>=values.length},
                  get value(){log.push(['value',i]);return values[i]}};
        },return(){log.push('close');)js";
  code += scenario.close ? "throw failure;" : "return {};";
  return code + "}};};}});\n";
}

string Invocation(const string& kind, const string& name, const string& action, bool generator) {
  const string fn = "subject[" + Json(name).dump() + "]";
  string code = "try{";
  if (generator) {
    code += "const iterator=" + fn + "(iterable(),wait), result=[];let step;\n";
    for (int i = 0; i < 5; ++i) {
      string op = "next(token)";
      if (i == 1 && action == "return") op = "return(terminal)";
      if (i == 1 && action == "throw") op = "throw(failure)";
      code += "if(!step||!step.done){step=await iterator." + op + ";result.push(step);}\n";
    }
  } else {
    const string args = kind == "concurrent" ? "iterable()" :
                        name == "multiple" ? "iterable(),iterable(),wait" : "iterable(),wait";
    code += "const result=await " + fn + "(" + args + ");";
  }
  return code + R"js(
    observations.push(JSON.stringify([['ok',result],log],encode));
  }catch(e){
    observations.push(JSON.stringify([['throw',e===failure?['Error',e.message,'same identity']:
                                       [e.constructor.name]],log],encode));
  }}
)js";
}

std::size_t Compare(const fs::path& node, const fs::path& original, const fs::path& emitted,
                    const string& kind) {
  // The ArkTS fixture also contains plain module syntax. Use .mjs for --check.
  Write("emitted.mjs", Read(emitted));
  Write("original.mjs", Read(original));
  RunChecked({node.string(), "--check", "emitted.mjs"});
  const auto names = Json::parse(RunChecked({node.string(), "--input-type=module", "-e",
      "import * as m from './original.mjs';console.log(JSON.stringify(Object.keys(m)))"}));
  const bool generator = kind == "generators" || kind == "async_generators" ||
                         kind == "async_generator_after";
  std::vector<string> actions{"next"};
  if (generator) actions = {"next", "return", "throw"};
  std::vector<string> labels;
  string inputs = "const observations=[];\n";
  for (const auto& key : names) {
    const auto name = key.get<string>();
    for (const auto& scenario : kScenarios) {
      for (const auto& action : actions) {
        labels.push_back(kind + "." + name + "/" + scenario.name + "/" + action);
        inputs += Inputs(scenario) + Invocation(kind, name, action, generator);
      }
    }
  }
  Require(labels.size() >= 20, kind + ": insufficient cases");
  auto observe = [&](const string& subject) {
    Write("inputs.mjs", "import * as subject from './" + subject + ".mjs';\n" + inputs +
                        "console.log('['+observations.join(',')+']');\n");
    const auto observations = Json::parse(RunChecked({node.string(), "inputs.mjs"}));
    Require(observations.is_array() && observations.size() == labels.size(), kind);
    return observations;
  };
  const auto expected = observe("original");
  const auto actual = observe("emitted");
  for (std::size_t i = 0; i < labels.size(); ++i) {
    Require(actual[i] == expected[i], labels[i] + ": " + actual[i].dump() + " expected " + expected[i].dump());
  }
  return labels.size();
}

fs::path Pinned(const char* variable, const fs::path& fallback) {
  const char* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned SDK tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: engine probe source_root node");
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
      fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", compiler),
      Pinned("ABCD_PINNED_DISASM", disassembler)};
  cli_fixture::Workspace workspace;
  const auto directory = root / "tests/fixtures/isa/normalized_protocols";
  const auto registry = Json::parse(Read(directory / "manifest.json"));
  std::set<string> pending;
  for (const string kind : {"async", "generators", "async_generators", "concurrent", "async_generator_after"}) {
    for (const auto* opt : {"O0", "O1"}) pending.insert(kind + "-" + opt + ".abc");
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto abc = root / entry.at("path").get<string>();
    const auto source = root / entry.at("source").get<string>();
    Require(abc.parent_path() == directory && pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    const auto out = fs::absolute(abc.stem());
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source",
                "--language-source", "--debug-artifacts"});
    const auto records = Json::parse(Read(out / "manifest.json")).at("records");
    Require(!records.empty(), abc.string());
    const auto& record = records.back();
    if (entry.contains("refusal")) {
      Require(record.at("source_status") == 3 && !record.contains("source"), record.dump());
      const auto& causes = record.at("source_failure").at("causes");
      Require(std::find(causes.begin(), causes.end(), entry.at("refusal")) != causes.end(), record.dump());
      continue;
    }
    Require(record.at("source_status") == 0, record.dump());
    if (entry.contains("source_language")) {
      Require(record.at("source_language") == entry.at("source_language"), record.dump());
    }
    const auto emitted = out / record.at("source").get<string>();
    const auto text = Read(emitted);
    Require(text.find('[') != string::npos && text.find("Symbol.iterator") == string::npos, text);
    const auto cases = Compare(tools.node, source, emitted, entry.at("kind").get<string>());
    tools.Record(abc, out, source, cases);
  }
  Require(pending.empty(), "missing normalized protocol fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

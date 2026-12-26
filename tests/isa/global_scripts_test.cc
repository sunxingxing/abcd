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

struct Inputs {
  string code;
  std::vector<string> labels;
  std::size_t cases = 1;
};

string Argument(const string& method, const string& value, const string& failure) {
  string code = "{const input=" + value + ",fail=" + failure + ";";
  code += R"js(
    const trace=[],failure={},writes=[],receivers=[];
    const step=key=>{trace.push(key);if(key===fail)throw failure};
    const replacement={get item(){step('item');return 'replacement'}};
    Object.defineProperty(context,'checkpoint',{
      configurable:true,
      set(v){step('write');writes.push(v===input)},
      get(){step('read');return replacement}
    });
    const target={get take(){
      step('callee');
      return function(first,last){
        step('call');receivers.push(this===target);return [first,last];
      };
    }};
    const source={
      get first(){step('first');return 1},
      get next(){step('rhs');return input},
      get last(){step('last');return 2}
    };
    const row={trace,writes,receivers};
    try{
)js";
  code += "row.result=context." + method + "(target,source);";
  if (method == "direct") code += "row.same=row.result[0]===input;";
  return code + "}catch(e){row.failure=e===failure}rows.push(row);}\n";
}

Inputs MakeInputs(const string& kind) {
  Inputs inputs;
  if (kind == "bindings") {
    for (const string name : {"twice", "bump"}) {
      inputs.code += "rows.push([context." + name + ".name,context." + name + ".length]);";
      ++inputs.cases;
    }
    for (int n : {-2, 0, 7, 15}) {
      inputs.code += "rows.push(context.bump(" + std::to_string(n) + "));";
      ++inputs.cases;
    }
  } else if (kind == "errors" || kind == "lexical_errors") {
    for (const string expression : {"constWrite(7)", "missingWrite(8)", "missingRead()"}) {
      inputs.code += "try{vm.runInContext('" + expression +
                     "',context);rows.push(null)}catch(e){rows.push([e.name,e.message])}\n";
      ++inputs.cases;
    }
  } else if (kind == "arguments") {
    for (const string method : {"direct", "select"}) {
      for (const string value : {"null", "undefined", "{item:'original'}"}) {
        for (const string failure : {"null", "'callee'", "'rhs'", "'write'", "'item'", "'last'", "'call'"}) {
          inputs.labels.push_back(method + "/" + value + "/" + failure);
          inputs.code += Argument(method, value, failure);
          ++inputs.cases;
        }
      }
    }
  } else if (kind == "closures" || kind == "lexical_closures") {
    ++inputs.cases;
  } else if (kind == "deprecated_records") {
    for (const string expression : {"q = 5", "p = 9; p", "K = 1; K", "typeof q"}) {
      inputs.code += "try{rows.push(vm.runInContext('" + expression +
                     "',context))}catch(e){rows.push([e.name])}\n";
      ++inputs.cases;
    }
  }
  return inputs;
}

Json Observe(const fs::path& node, const fs::path& path, const Inputs& inputs, bool original) {
  // Only the reference receives the explicit undefined completion of the SDK entry.
  string observation = "import vm from 'node:vm';import {readFileSync} from 'node:fs';"
                       "const context=vm.createContext({}),rows=[];let error,completion;"
                       "const text=readFileSync(process.argv[2],'utf8')";
  if (original) observation += "+'\\nvoid 0;'";
  observation += R"js(;
    try{completion=new vm.Script(text,{filename:'input.js'}).runInContext(context)}
    catch(e){error={name:e.name,message:e.message}}
    const observation=context.scriptObservation===undefined?null:
      JSON.parse(JSON.stringify(context.scriptObservation));
    const missing=context.missingGlobalForScript;
)js";
  observation += inputs.code;
  observation += "console.log(JSON.stringify({observation,error,completion,missing,rows},"
                 "(_,v)=>v===undefined?{undefined:true}:v));";
  Write("observations.mjs", observation);
  return Json::parse(RunChecked({node.string(), "observations.mjs", path.string()}));
}

void CheckArgument(const Json& row, const string& label) {
  for (const auto& identity : row.at("writes")) Require(identity == true, label + ": setter argument");
  for (const auto& receiver : row.at("receivers")) Require(receiver == true, label + ": receiver");
  if (row.contains("failure")) {
    Require(row.at("failure") == true, label + ": unexpected error");
  } else if (label.starts_with("direct/")) {
    Require(row.at("same") == true, label + ": direct argument identity");
  }
}

std::size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted, const string& kind) {
  const auto inputs = MakeInputs(kind);
  const auto prior = Observe(node, source, inputs, true);
  const auto actual = Observe(node, emitted, inputs, false);
  if (kind == "sloppy") {
    Require(prior.at("missing") == 4 && actual.at("error").at("name") == "ReferenceError" &&
            actual.at("missing") == Json{{"undefined", true}}, actual.dump());
    return inputs.cases;
  }
  for (const auto* field : {"observation", "error", "completion"}) {
    Require(prior.at(field) == actual.at(field), kind + "/" + field + ": " + actual.at(field).dump() +
                                                " expected " + prior.at(field).dump());
  }
  const auto& observed = actual.at("observation");
  if (kind == "lexicals") Require(observed == Json::array({6, 3, 3, 7, 3}), observed.dump());
  if (kind == "bindings") Require(observed == Json::array({6, 2, 3, 3, 7, 3}), observed.dump());
  if (kind == "closures" || kind == "lexical_closures") {
    Require(observed == Json::array({9, 9, true}), observed.dump());
  }
  if (kind == "deprecated_records") Require(observed == Json::array({1, 2, "function"}), observed.dump());
  const auto& before = prior.at("rows");
  const auto& after = actual.at("rows");
  if (kind == "arguments") {
    Require(before.size() == inputs.labels.size() && after.size() == before.size(), "argument case count");
    for (std::size_t i = 0; i < inputs.labels.size(); ++i) {
      const auto& label = inputs.labels[i];
      CheckArgument(before[i], label);
      CheckArgument(after[i], label);
      Require(before[i] == after[i], label + ": " + after[i].dump() + " expected " + before[i].dump());
    }
  } else {
    Require(before == after, kind + ": " + after.dump() + " expected " + before.dump());
  }
  return inputs.cases;
}

void HostAccessors(const fs::path& node) {
  // Only the standard host boundary is observed here, not an Ark execution.
  int id = 0;
  auto observe = [&](const string& prefix, const string& suffix) {
    const string name = "hostAccessor" + std::to_string(++id);
    const string expression = "import vm from 'node:vm';const trace=[];"
        "Object.defineProperty(globalThis,'" + name + "',{configurable:true,set(v){trace.push(typeof v)}});"
        "new vm.Script(" + Json(prefix + name + suffix).dump() + ").runInThisContext();"
        "console.log(JSON.stringify(trace));";
    return Json::parse(RunChecked({node.string(), "--input-type=module", "-e", expression}));
  };
  Require(observe("var ", ";") == Json::array(), "var setter");
  Require(observe("function ", "() {}") == Json::array(), "function setter");
  Require(observe("\"use strict\"; ", " = undefined;") == Json::array({"undefined"}), "undefined setter");
  Require(observe("\"use strict\"; ", " = function named() {};") == Json::array({"function"}), "function write");
}

Json Export(const NodeEvidence& tools, const fs::path& abc, const fs::path& out) {
  RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source", "--language-source",
              "--debug-artifacts"});
  return Json::parse(Read(out / "manifest.json"));
}

void Scale(const NodeEvidence& tools, const fs::path& compiler) {
  for (int count : {200, 201, 400, 800}) {
    const auto stem = std::to_string(count);
    const auto source = fs::absolute(stem + ".js");
    const auto abc = fs::absolute(stem + ".abc");
    string text = "\"use strict\";\nlet mutable=0;\n";
    for (int i = 0; i < count; ++i) text += "mutable=mutable+1;\n";
    Write(source, text + "globalThis.scriptObservation=mutable;\n");
    RunChecked({compiler.string(), "--merge-abc", "--extension=js", "--record-name=scaleScripts",
                "--output=" + fs::relative(abc).generic_string(), fs::relative(source).generic_string()});
    const auto out = fs::absolute(stem + "-out");
    const auto manifest = Export(tools, abc, out);
    Require(!manifest.at("records").empty(), abc.string());
    const auto& record = manifest.at("records").back();
    Require(record.at("source_status") == 0, record.dump());
    const auto emitted = out / record.at("source").get<string>();
    Require(Compare(tools.node, source, emitted, "lexical_wide") > 0, abc.string());
  }
}

fs::path Pinned(const char* variable, const fs::path& fallback) {
  const char* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned SDK tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc == 5 && string(argv[1]) == "--deprecated-records") {
    const auto node = fs::canonical(argv[2]);
    const auto original = fs::canonical(argv[3]);
    const auto emitted = fs::canonical(argv[4]);
    cli_fixture::Workspace workspace;
    const auto cases = Compare(node, original, emitted, "deprecated_records");
    std::cout << Json{{"cases", cases}, {"exclusions", Json::array()}} << '\n';
    return 0;
  }
  const bool scale_only = argc == 6 && string(argv[5]) == "--scale-only";
  Require(argc == 5 || scale_only, "usage: engine probe source_root node [--scale-only]");
  const auto root = fs::canonical(argv[3]);
  const fs::path sdk = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony";
  auto compiler = sdk / "ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc";
  auto local = compiler;
  if (const auto* path = std::getenv("ABCD_ES2ABC"); path && *path) local = fs::absolute(path);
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
  if (scale_only) {
    if (!fs::is_regular_file(local)) {
      std::cerr << "Missing SDK tool: " << local << '\n';
      return 77;
    }
    Scale(tools, local);
    return 0;
  }
  HostAccessors(tools.node);
  const auto directory = root / "tests/fixtures/isa/global_scripts";
  const auto registry = Json::parse(Read(directory / "manifest.json"));
  std::set<string> pending;
  for (const string kind : {"bindings", "closures", "errors", "sloppy", "wide", "lexical_closures",
                            "lexical_errors", "lexical_wide", "lexicals", "arguments"}) {
    for (const auto* level : {"default", "O0", "O1"}) pending.insert(kind + "-" + level + ".abc");
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto abc = root / entry.at("path").get<string>();
    const auto original = root / entry.at("source").get<string>();
    const auto kind = original.stem().string();
    Require(abc.parent_path() == directory && pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(original) == entry.at("source_sha256").get<string>(), original.string());
    const auto& args = entry.at("command");
    Require(std::find(args.begin(), args.end(), "--module") == args.end(), args.dump());
    const auto out = fs::absolute(abc.stem());
    const auto manifest = Export(tools, abc, out);
    Require(manifest.at("source_contract") == "language_source_v10", abc.string());
    const Json* script = nullptr;
    for (const auto& record : manifest.at("records")) {
      if (record.value("source_language", "") != "javascript-script") continue;
      Require(!script, "multiple scripts: " + abc.string());
      script = &record;
    }
    Require(script && script->at("source_status") == 0, manifest.dump());
    const auto emitted = out / script->at("source").get<string>();
    Require(emitted.extension() == ".js", emitted.string());
    RunChecked({tools.node.string(), "--check", emitted.string()});
    const auto cases = Compare(tools.node, original, emitted, kind);
    if (kind != "sloppy") {
      tools.Record(abc, out, original, cases,
                   {"ark-late-global-lexical-activation", "ark-sloppy-unresolved-write",
                    "ark-entry-global-accessor-set"});
    }
  }
  Require(pending.empty(), "missing global script fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

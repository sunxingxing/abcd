// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "node_evidence.h"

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

fs::path Export(const NodeEvidence& tools, const fs::path& abc, const fs::path& out) {
  RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source",
              "--language-source", "--debug-artifacts"});
  const auto records = Json::parse(Read(out / "manifest.json")).at("records");
  Require(!records.empty(), abc.string());
  const auto& record = records.back();
  Require(record.at("source_status") == 0, record.dump());
  const auto emitted = out / record.at("source").get<string>();
  RunChecked({tools.node.string(), "--check", emitted.string()});
  return emitted;
}

string Evaluate(const NodeEvidence& tools, const fs::path& path, const string& observation) {
  const string load = "import {readFileSync} from 'node:fs';"
                      "const m=await import('data:text/javascript;base64,'+"
                      "readFileSync(process.argv[1]).toString('base64'));";
  return RunChecked({tools.node.string(), "--input-type=module", "-e", load + observation, path.string()});
}

const string kModule = "'data:text/javascript,export const value=17;export default 23;'";

string ImportObservation(const string& mode) {
  string specifier = kModule;
  if (mode == "missing") specifier = R"js('data:text/javascript,throw new Error("load")')js";
  if (mode == "symbol") specifier = "Symbol('specifier')";
  if (mode == "coercion" || mode == "coercion-throw") {
    specifier = "{toString(){trace.push('coerce');";
    specifier += mode == "coercion" ? "return " + kModule + ";}}" : "throw new RangeError('specifier');}}";
  }
  string input = "const trace=[];const specifier=" + specifier + ";"
                 "const input={get specifier(){trace.push('get');";
  input += mode == "getter-throw" ? "throw new TypeError('get');" : "return specifier;";
  input += "},after(){trace.push('after');";
  if (mode == "after-throw") input += "throw new SyntaxError('after');";
  return input + R"js(}};
    try {
      const p=m.observe?m.observe(input):m.run(specifier);
      trace.push('returned');
      const ns=await p;
      console.log(JSON.stringify({trace,result:[ns.value,ns.default]}));
    }catch(e){console.log(JSON.stringify({trace,error:[e.name,e.message]}))}
  )js";
}

// A fresh process supplies a fresh module cache and a unique exception object per observation.
string OperandObservation(const string& method, const string& failure) {
  auto inject = [&](const string& site) -> string {
    return failure == site ? "throw sentinel;" : "";
  };
  string dependency = "const {trace,sentinel}=globalThis.importOperandOracle;"
                      "trace.push('load');" + inject("load") +
                      "export const task={get run(){trace.push('get run');" + inject("run-getter") +
                      "return function(value){trace.push(this===task?'run receiver':'wrong run receiver');";
  dependency += failure == "run-reject" ? "return Promise.reject(sentinel);" : "return Promise.resolve(value+7);";
  dependency += "}}};export default 19;";

  string input = "const trace=[],sentinel=new Error('original exception');"
                 "globalThis.importOperandOracle={trace,sentinel};"
                 "const specifier='data:text/javascript,'+encodeURIComponent(" + Json(dependency).dump() + ");"
                 "const base={get finish(){trace.push('get finish');" + inject("finish-getter") +
                 "return function(first,second){"
                 "trace.push(this===base?'finish receiver':'wrong finish receiver');" + inject("invoke") +
                 "return [first,typeof second==='object'?second.default:second];}},"
                 "get Finish(){trace.push('get constructor');" + inject("finish-getter") +
                 "return function(first,second){trace.push(new.target?'construct':'wrong constructor');" +
                 inject("invoke") + "return [first,second];}}};"
                 "const options={get kind(){trace.push('get first argument');" + inject("first-argument") +
                 "return 5;}};const request=()=>{trace.push('request');" + inject("request") +
                 "return specifier;};"
                 "const onError=e=>{trace.push(e===sentinel?'catch original':'wrong caught value');return 41;};";
  const string call = method == "independent"
      ? "m.independent(base,request,()=>trace.push('independent effect'))"
      : "m." + method + "(base,options,request,11,onError)";
  return input + "try{const result=await " + call + ";console.log(JSON.stringify({trace,result}));}"
                 "catch(e){console.log(JSON.stringify({trace,error:e===sentinel?'original':String(e)}))}";
}

std::size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  std::size_t cases = 0;
  auto compare = [&](const string& label, const string& observation) {
    const auto expected = Json::parse(Evaluate(tools, source, observation));
    const auto actual = Json::parse(Evaluate(tools, emitted, observation));
    Require(actual == expected, emitted.string() + "/" + label + ": " + actual.dump() +
                                " expected " + expected.dump());
    ++cases;
    return actual;
  };
  if (source.filename() == "operands.js") {
    for (const string method : {"call", "checked", "construct"}) {
      for (const string failure : {"none", "finish-getter", "first-argument", "request", "load",
                                   "run-getter", "run-reject", "invoke"}) {
        compare(method + "/" + failure, OperandObservation(method, failure));
      }
    }
    for (const string failure : {"none", "request", "load", "invoke"}) {
      const auto actual = compare("independent/" + failure, OperandObservation("independent", failure));
      if (failure == "none") {
        Require(actual.at("trace") == Json::array({"request", "independent effect", "get finish",
                                                  "load", "finish receiver"}), actual.dump());
      }
    }
    return cases;
  }
  for (const string mode : {"success", "missing", "getter-throw", "after-throw", "symbol",
                            "coercion", "coercion-throw"}) {
    compare(mode, ImportObservation(mode));
  }
  for (const auto& path : {source, emitted}) {
    const auto identity = Json::parse(Evaluate(tools, path,
        "const url=" + kModule + ";const first=m.run(url),second=m.run(url);"
        "const [x,y]=await Promise.all([first,second]);"
        "console.log(JSON.stringify([first===second,x===y,x.value]));"));
    Require(identity == Json::array({false, true, 17}), path.string() + ": " + identity.dump());
  }
  return cases + 1;
}

string ScaleSource(int n) {
  string source = "export function run(x){return [";
  for (int i = 0; i < n; ++i) source += i ? ",import(x)" : "import(x)";
  return source + "];}";
}

void CheckScale(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted, int n) {
  for (const auto& path : {source, emitted}) {
    const auto observed = Json::parse(Evaluate(tools, path, R"js(
      const trace=[];
      const input={toString(){trace.push('coerce');return 'data:text/javascript,export default 17;'}};
      const promises=m.run(input);
      const counts=[promises.length,new Set(promises).size,trace.length];
      const values=await Promise.all(promises);
      console.log(JSON.stringify({counts,values:values.map(v=>v.default)}));
    )js"));
    Require(observed.at("counts") == Json::array({n, n, n}), path.string() + ": " + observed.dump());
    Require(observed.at("values") == Json(std::vector<int>(n, 17)), path.string() + ": " + observed.dump());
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
  const auto directory = root / "tests/fixtures/isa/dynamic_import";
  if (scale_only) {
    if (!fs::is_regular_file(local)) {
      std::cerr << "Missing SDK tool: es2abc\n";
      return 77;
    }
    for (int n : {200, 201, 400, 800}) {
      const auto stem = std::to_string(n);
      const auto source = fs::absolute(stem + ".js");
      const auto abc = fs::absolute(stem + ".abc");
      Write(source, ScaleSource(n));
      RunChecked({local.string(), "--module", "--merge-abc", "--extension=js",
                  "--record-name=scaleImport", "--output=" + fs::relative(abc).generic_string(),
                  fs::relative(source).generic_string()});
      const auto emitted = Export(tools, abc, fs::absolute(stem + "-out"));
      CheckScale(tools, source, emitted, n);
    }
    return 0;
  }
  const auto registry = Json::parse(Read(directory / "manifest.json"));
  std::set<string> pending;
  for (const string opt : {"default", "O0", "O1"}) pending.insert("basic-" + opt + ".abc");
  for (const string opt : {"O0", "O1", "O2"}) pending.insert("operands-" + opt + ".abc");
  for (const auto& entry : registry.at("fixtures")) {
    const auto abc = root / entry.at("path").get<string>();
    const auto source = root / entry.at("source").get<string>();
    Require(abc.parent_path() == directory && pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    const auto out = fs::absolute(abc.stem());
    const auto emitted = Export(tools, abc, out);
    const auto cases = Compare(tools, source, emitted);
    tools.Record(abc, out, source, cases,
                 {"ark-dynamic-import-coercion-timing", "ark-native-cjs-namespace"});
  }
  Require(pending.empty(), "missing dynamic_import fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

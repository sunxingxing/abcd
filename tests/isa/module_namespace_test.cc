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

std::size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted,
                    const string& kind) {
  const auto text = Read(emitted);
  Require(text.find("import * as ") != string::npos, "missing namespace import: " + emitted.string());
  Require(text.find("getmodulenamespace") == string::npos, "unlifted namespace: " + emitted.string());

  // Keep live bindings across operations, but never share the module cache between subjects.
  string observation = "const trace=[];";
  std::size_t cases = 0;
  auto step = [&](const string& label, const string& expression) {
    const auto prefix = "trace.push([" + Json(label).dump() + ",";
    observation += "try{" + prefix + expression + "]);}catch(e){" + prefix + "'throw',e.name]);}";
    ++cases;
  };
  if (kind == "basic") {
    step("read", "m.read()");
    step("live-before", "m.live()");
    step("call", "m.call(5)");
    step("live-after", "m.live()");
    step("call-again", "m.call(2)");
    step("keys", "m.keys()");
    step("identity", "m.whole()===m.whole()");
    step("tag", "Object.prototype.toString.call(m.whole())");
    step("default", "m.whole().default");
    step("frozen-write", "(()=>{try{m.whole().value=1;return 'wrote'}catch(e){return e.name}})()");
    step("extensible", "Object.isExtensible(m.whole())");
  } else {
    Require(kind == "wide", kind);
    step("sum", "m.sum()");
    step("last", "m.last().v");
    step("identity", "m.last()===m.last()");
  }
  observation += "console.log(JSON.stringify(trace));";
  const auto expected = Json::parse(Evaluate(tools, source, observation));
  const auto actual = Json::parse(Evaluate(tools, emitted, observation));
  Require(expected.size() == cases && expected == actual,
          emitted.string() + ": " + actual.dump() + " expected " + expected.dump());
  return cases;
}

string ScaleSource(int n) {
  string source, sum;
  for (int i = 0; i < n; ++i) {
    const auto index = std::to_string(i);
    source += "import * as n" + index + " from \"data:text/javascript,export const v = " + index + ";\";\n";
  }
  // Limit each lexical capture group to the original 100 bindings.
  for (int begin = 0; begin < n; begin += 100) {
    const auto part = "part" + std::to_string(begin / 100) + "()";
    if (begin) sum += " + ";
    sum += part;
    source += "function " + part + " { return ";
    for (int i = begin; i < std::min(begin + 100, n); ++i) {
      if (i != begin) source += " + ";
      source += "n" + std::to_string(i) + ".v";
    }
    source += "; }\n";
  }
  return source + "export function sum() { return " + sum + "; }\n";
}

void CheckScale(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted, int n) {
  const auto expected = Evaluate(tools, source, "console.log(m.sum());");
  Require(Evaluate(tools, emitted, "console.log(m.sum());") == expected, emitted.string());
  Require(Json::parse(expected) == n * (n - 1) / 2, expected);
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
  const auto directory = root / "tests/fixtures/isa/module_namespace";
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
                  "--record-name=scaleNamespace", "--output=" + fs::relative(abc).generic_string(),
                  fs::relative(source).generic_string()});
      const auto emitted = Export(tools, abc, fs::absolute(stem + "-out"));
      CheckScale(tools, source, emitted, n);
    }
    return 0;
  }
  const auto registry = Json::parse(Read(directory / "manifest.json"));
  std::set<string> pending;
  for (const string stem : {"basic", "wide"}) {
    for (const auto* opt : {"default", "O0", "O1"}) pending.insert(stem + "-" + opt + ".abc");
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto abc = root / entry.at("path").get<string>();
    const auto source = root / entry.at("source").get<string>();
    Require(abc.parent_path() == directory && pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    const auto out = fs::absolute(abc.stem());
    const auto emitted = Export(tools, abc, out);
    const auto cases = Compare(tools, source, emitted, entry.at("kind").get<string>());
    tools.Record(abc, out, source, cases, {"ark-native-cjs-namespace"});
  }
  Require(pending.empty(), "missing module_namespace fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

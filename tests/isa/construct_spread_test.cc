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
#include <regex>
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

constexpr char kModules[] = R"js(
import {readFileSync} from 'node:fs';
const load = p => import('data:text/javascript;base64,' + readFileSync(p).toString('base64'));
const [old, now] = await Promise.all(process.argv.slice(2,4).map(load));
const rows = [];
function encode(key, value) {
  if (value instanceof Error) return {error:value.name,message:value.message};
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'bigint') return {bigint:String(value)};
  if (Object.is(value, -0)) return {number:'-0'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {number:String(value)};
  return value;
}
)js";

Json Observe(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted,
             const string& body) {
  Write("observe.mjs", kModules + body + "\nconsole.log(JSON.stringify(rows,encode));\n");
  return Json::parse(RunChecked({tools.node.string(), "observe.mjs", source.string(), emitted.string()}));
}

size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  const auto names = Observe(tools, source, emitted, "rows.push(...Object.keys(old));").get<Strings>();
  std::ostringstream body;
  body << R"js(
function observe(fn,wide,input,stage) {
  const trace = [];
  const source = {[Symbol.iterator]() {
    trace.push('iterator');
    if (stage === 'acquire') throw 11;
    if (stage) return {next() {
      trace.push('next');
      if (stage === 'next') throw 12;
      return {done:false,get value(){trace.push('value');throw 13;}};
    }};
    const i = input[Symbol.iterator]();
    return {
      next(){trace.push('next');return i.next();},
      return(){trace.push('return');return {done:true};}
    };
  }};
  try {
    const out = wide ? fn({get p(){trace.push('p');}},source) : fn(source);
    return {args:out.args,name:out.constructor.name,length:out.constructor.length,trace};
  } catch(e) { return {error:e,trace}; }
}
)js";
  Strings labels;
  std::vector<int> failures;
  for (const auto& name : names) {
    const auto add = [&](const string& input, const string& stage, int error) {
      labels.push_back(name + "/" + input + "/" + stage);
      failures.push_back(error);
      body << "{const name=" << Json(name).dump() << ",args=[" << (name == "wide" ? "true" : "false")
           << "," << input << "," << Json(stage).dump() << "];"
           << "rows.push([observe(now[name],...args),observe(old[name],...args)]);}\n";
    };
    for (const auto* input : {"[]","[1,2]","['x',null,undefined]","Array(2)","'abc'"}) add(input, "", 0);
    add("null", "acquire", 11);
    add("null", "next", 12);
    add("null", "value", 13);
  }
  const auto rows = Observe(tools, source, emitted, body.str());
  Require(!rows.empty() && rows.size() == labels.size(), "incomplete spread cases");
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    Require(pair.at(0) == pair.at(1), labels[i] + pair.dump());
    if (failures[i]) Require(pair.at(0).at("error") == failures[i], labels[i]);
  }
  return rows.size();
}

Json Export(const NodeEvidence& tools, const fs::path& abc, const fs::path& out, bool scale) {
  Strings command{tools.engine.string(), abc.string(), out.string(), "--value-source", "--debug-artifacts"};
  if (scale) command.push_back("--language-source");
  RunChecked(command);
  const auto product = Json::parse(Read(out / "manifest.json"));
  const auto& records = product.at("records");
  Require(!records.empty(), abc.string());
  Require(records.back().at("source_status") == 0, records.back().dump());
  return records.back();
}

void Scale(const NodeEvidence& tools, const fs::path& compiler) {
  for (int count : {200,201,400,800}) {
    const auto stem = std::to_string(count);
    const auto source = stem + ".js", abc = stem + ".abc";
    string text = "export function run(xs){ return new (function C(...args){this.args=args;})(";
    for (int i = 0; i < count; ++i) text += i ? ",...xs" : "...xs";
    Write(source, text + "); }");
    RunChecked({compiler.string(), "--module", "--merge-abc", "--extension=js", "--record-name=scaleConstruct",
                "--output=" + abc, source});
    const auto out = fs::absolute(stem + "-out");
    const auto record = Export(tools, fs::absolute(abc), out, true);
    Require(Compare(tools, source, out / record.at("source").get<string>()) > 0, stem);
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
  const string mode = argc == 6 ? argv[5] : "";
  Require(argc == 5 || mode == "--compiler-only" || mode == "--scale-only",
          "usage: engine probe source_root node [--compiler-only | --scale-only]");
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
      fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", nullptr, compiler),
      Pinned("ABCD_PINNED_DISASM", nullptr, disassembler)};
  cli_fixture::Workspace workspace;
  if (!mode.empty() && !fs::is_regular_file(local)) {
    std::cerr << "Missing SDK tool: es2abc\n";
    return 77;
  }
  if (mode == "--scale-only") {
    Scale(tools, local);
    return 0;
  }
  const auto directory = root / "tests/fixtures/isa/construct_spread";
  const auto registry = Json::parse(Read(directory / "manifest.json"));
  std::set<string> pending;
  for (const string stem : {"basic","wide","refusal"}) {
    for (const auto* opt : {"default","O0","O1"}) pending.insert(stem + "-" + opt + ".abc");
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto abc = root / entry.at("path").get<string>();
    const auto source = root / entry.at("source").get<string>();
    Require(abc.parent_path() == directory && pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    const bool ark = entry.value("ark_frontend", false);
    if (!mode.empty() && !ark) continue;
    const auto out = fs::absolute(abc.stem());
    const auto record = Export(tools, abc, out, false);
    const auto emitted = out / record.at("source").get<string>();
    if (ark) {
      Require(record.at("source_language") == "arkts" && emitted.extension() == ".ets" &&
              !record.contains("host_operations"), record.dump());
      if (mode.empty()) continue;
      for (const string level : {"0","1","2"}) {
        const auto assembly = RunChecked({local.string(), "--module", "--merge-abc", "--extension=ts",
            "--record-name=constructSpreadRoundtrip", "--target-api-version=12", "--opt-level=" + level,
            "--output=rebuilt-" + abc.stem().string() + "-" + level + ".abc", "--dump-assembly",
            fs::relative(emitted).generic_string()});
        Require(std::regex_search(assembly, std::regex(R"((^|\n)\s+newobjapply\s)")),
                "missing newobjapply: " + abc.string() + "/" + level);
      }
      continue;
    }
    RunChecked({tools.node.string(), "--check", emitted.string()});
    tools.Record(abc, out, source, Compare(tools, source, emitted), {"array-spread-v1"});
  }
  Require(pending.empty(), "missing construct spread fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

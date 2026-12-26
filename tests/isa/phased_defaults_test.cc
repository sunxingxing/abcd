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

constexpr char kModules[] = R"js(
import {readFileSync} from 'node:fs';
import {pathToFileURL} from 'node:url';
const a = await import('data:text/javascript;base64,' + readFileSync(process.argv[2]).toString('base64'));
const b = await import(pathToFileURL(process.argv[3]));
function functions(m) {
  const list = Object.entries(m).filter(([name]) => name !== 'Methods');
  if (m.Methods) list.push(['method', new m.Methods().run], ['static', m.Methods.run]);
  return list;
}
const old = functions(a), fresh = functions(b);
const shape = list => list.map(([name,f]) => [name,f.length]);
)js";

constexpr char kObserve[] = R"js(
const rows = [];
async function observe(f, tail, reject, kind, steps) {
  const failure = new Error('user rejection'), token = {token:1}, log = [];
  function encode(x) {
    if (tail[0] && typeof tail[0] === 'object' && x === tail[0]) return ['argument','identity'];
    if (x === failure) return ['user error','identity'];
    if (x === token) return ['token','identity'];
    if (x === undefined) return ['undefined'];
    return Array.isArray(x) ? x.map(encode) : x;
  }
  const wait = {then(resolve,no) { log.push('await'); if (reject) no(failure); else resolve(token); }};
  const fallback = () => { log.push('default'); if (reject) throw failure; return token; };
  const args = kind === 'effectful' ? [fallback, wait, ...tail] :
               [kind === 'generators' ? token : wait, token, ...tail];
  try {
    let value;
    if (kind === 'generators') {
      const iterator = f(...args);
      value = [];
      log.push('created');
      for (let i = 0; i < steps; ++i) {
        const step = iterator.next(token);
        value.push([encode(step.value), step.done]);
        if (step.done) break;
      }
    } else value = encode(await f(...args));
    return [['return', value], log];
  } catch (e) {
    return [['throw', e === failure ? ['Error',e.message,'identity'] : [e.constructor.name]], log];
  }
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted, const string& kind) {
  const auto text = Read(emitted);
  if (kind != "effectful") {
    const auto marker = kind == "rest" ? "..." : kind == "scale" ? "= 0" : "= 8";
    Require(text.find(marker) != string::npos && text.find("=== void 0") == string::npos,
            "missing native defaults: " + emitted.string());
  }
  Require(text.find("({});") == string::npos, "empty expression: " + emitted.string());
  RunChecked({node.string(), "--check", emitted.string()});
  const auto run = [&] {
    return Json::parse(RunChecked({node.string(), "observe.mjs", source.string(), emitted.string()}));
  };
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kModules << "console.log(JSON.stringify([shape(old),shape(fresh)]));\n";
  runtime.close();
  Require(runtime.good(), "cannot write export observation");
  const auto signatures = run();
  const auto& functions = signatures.at(0);
  Require(functions.is_array() && functions == signatures.at(1), signatures.dump());
  runtime.open("observe.mjs", std::ios::binary);
  runtime << kModules << kObserve;
  std::vector<string> labels;
  for (size_t i = 0; i < functions.size(); ++i) {
    const auto& signature = functions.at(i);
    Require(signature.at(1) == 2, signature.dump() + " expected length 2");
    for (const string tail : {"[]", "[undefined]", "[null]", "[false]", "[0]", "[19]", "['text']",
                              "[{token:1}]", "[undefined,true,23,5]", "[0,null,false,0]"}) {
      for (const auto* reject : {"false", "true"}) {
        labels.push_back(signature.at(0).dump() + " " + tail + " reject=" + reject);
        runtime << "{const args = [" << tail << "," << reject << "," << Json(kind).dump() << ",6];"
                << "rows.push([await observe(fresh[" << i << "][1],...args),"
                << "await observe(old[" << i << "][1],...args)]);}\n";
      }
    }
  }
  runtime << "console.log(JSON.stringify(rows, (_,v) => Object.is(v,-0) ? {negativeZero:true} : v));\n";
  runtime.close();
  Require(runtime.good(), "cannot write default argument observations");
  const auto rows = run();
  Require(rows.is_array() && rows.size() == labels.size(), "missing observations");
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    Require(pair.at(0) == pair.at(1), labels[i] + ": " + pair.dump());
  }
  const auto cases = rows.size() + functions.size();
  Require(cases >= 20, "missing default argument cases");
  return cases;
}

fs::path Pinned(const char* variable, const fs::path& fallback) {
  const auto* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned tool: ") + path);
  return fs::canonical(path);
}

void CheckFixtures(const NodeEvidence& tools, const fs::path& root, const fs::path& directory,
                   std::initializer_list<const char*> files) {
  const auto manifest = Json::parse(Read(root / directory / "manifest.json"));
  if (!tools.destination.empty() && fs::is_regular_file(tools.compiler) &&
      fs::is_regular_file(tools.disassembler)) {
    Require(FileDigest(tools.compiler) == manifest.at("compiler_sha256").get<string>(),
            "pinned compiler mismatch");
    Require(FileDigest(tools.disassembler) == manifest.at("disassembler_sha256").get<string>(),
            "pinned disassembler mismatch");
  }

  std::set<fs::path> pending;
  for (auto file : files) pending.insert(directory / file);
  for (const auto& fixture : manifest.at("fixtures")) {
    const fs::path path = fixture.at("path").get<string>();
    Require(pending.erase(path) == 1, "unexpected or duplicate fixture: " + path.string());
    const auto abc = root / path;
    const auto source = root / fixture.at("source").get<string>();
    Require(FileDigest(abc) == fixture.at("sha256").get<string>(), "ABC digest mismatch: " + abc.string());
    Require(FileDigest(source) == fixture.at("source_sha256").get<string>(),
            "source digest mismatch: " + source.string());
    const auto out = fs::absolute(path.stem());
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--workers", "8",
                "--value-source", "--language-source", "--debug-artifacts"});
    const auto report = Json::parse(Read(out / "manifest.json"));
    const auto& records = report.at("records");
    Require(records.is_array() && !records.empty(), "no exported record: " + abc.string());
    const auto& record = records.back();
    if (fixture.contains("refusal")) {
      Require(record.at("source_status") == 3 && !record.contains("source"), record.dump());
      const auto& failure = record.at("source_failure");
      const auto& causes = failure.at("causes");
      Require(std::find(causes.begin(), causes.end(), fixture.at("refusal")) != causes.end(), record.dump());
      continue;
    }
    Require(record.at("source_status") == 0, abc.string() + ": " + record.dump());
    const auto emitted = out / record.at("source").get<string>();
    const auto cases = Compare(tools.node, source, emitted, fixture.at("kind").get<string>());
    tools.Record(abc, out, source, cases);
  }
  Require(pending.empty(), "missing frozen module in manifest");
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: frozen module test: engine probe source_root node");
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
      evidence, fs::canonical(argv[0]), fs::canonical(__FILE__), fs::canonical(argv[1]),
      fs::canonical(argv[2]), fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", compiler),
      Pinned("ABCD_PINNED_DISASM", disassembler)};
  cli_fixture::Workspace workspace;
  CheckFixtures(tools, root, "tests/fixtures/isa/phased_defaults",
                {"defaults-O0.abc", "defaults-O1.abc", "generators-O0.abc", "generators-O1.abc",
                 "effectful-O0.abc", "effectful-O1.abc", "rest-O0.abc", "rest-O1.abc",
                 "scale200-O0.abc", "scale200-O1.abc", "scale201-O0.abc", "scale201-O1.abc",
                 "scale400-O0.abc", "scale400-O1.abc", "scale800-O0.abc", "scale800-O1.abc"});
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

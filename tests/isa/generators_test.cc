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
#include <zlib.h>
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

constexpr char kIterator[] = R"js(
function inner(trace,mode) {
  return {
    [Symbol.iterator]() { trace.push('iter'); return this; },
    n:0,
    next(v) { trace.push('next:'+v); ++this.n; return {value:this.n*10,done:this.n>2}; },
    ...(mode !== 'no-return' && {return(v) { trace.push('return:'+v); return {value:'r',done:true}; }}),
    ...(mode !== 'no-throw' && {throw(v) { trace.push('throw:'+v); return {value:'t',done:true}; }})
  };
}
function step(it,k,v) {
  try { const r=it[k](v); return [r.value,r.done]; }
  catch(e) { return ['throw',e instanceof Error ? e.message : e]; }
}
)js";

size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  const std::vector<Strings> plans{
      {"'next'","'next'","'next'","'next'"},
      {"'next'","'throw',7","'next'"},
      {"'next'","'return',9","'next'"},
      {"'throw',1","'next'"},
      {"'return',2","'next'"},
      {"'next',1","'next',2","'next',3","'next',4","'next',5"}};
  std::ostringstream body;
  body << kIterator;
  Strings labels;
  const auto exercise = [&](const string& call, bool original_first = false) {
    for (const auto& plan : plans) {
      labels.push_back(call + Json(plan).dump());
      body << "{const run=m=>{const trace=[],it=m." << call << ";return [[";
      for (const auto& step : plan) body << "step(it," << step << "),";
      body << "],trace];};rows.push(" << (original_first ? "[run(old),run(now)]" : "[run(now),run(old)]")
           << ");}\n";
    }
  };
  for (const auto* call : {"simple()", "echo(0)", "echo(3)"}) exercise(call);
  for (const string mode : {"full", "no-return", "no-throw"}) exercise("delegate(inner(trace,'" + mode + "'))", true);
  exercise("delegate([4,5,6])");
  const auto rows = Observe(tools, source, emitted, body.str());
  Require(rows.size() == labels.size() && rows.size() > 30, "incomplete generator observations");
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    Require(pair.at(0) == pair.at(1), labels[i] + ": " + pair.dump());
  }
  return rows.size();
}

void DoneOperands(const NodeEvidence& tools, const fs::path& source, const fs::path& abc) {
  constexpr size_t offset = 0x545;
  const string expected("\x03\x61\x03\x62\x02\x00\x00\x00\x61\x04\xb2\x04\x03", 13);
  auto bytes = Read(abc);
  Require(bytes.compare(offset, expected.size(), expected) == 0, "second yield encoding changed");
  // Slot 0 is dead here. Slot 5 remains live for the throw-mode comparison.
  for (auto [slot, opcode] : std::vector<std::pair<int,int>>{{0,3},{0,2},{5,3}}) {
    bytes[offset] = static_cast<char>(opcode);
    bytes[offset + 2] = bytes[offset + 12] = static_cast<char>(slot);
    const auto sum = adler32_z(1, reinterpret_cast<const Bytef*>(bytes.data() + 12), bytes.size() - 12);
    for (unsigned i = 0; i < 4; ++i) bytes[8 + i] = static_cast<char>((sum >> (8 * i)) & 255);
    const auto dir = fs::absolute("slot-" + std::to_string(slot) + "-" + std::to_string(opcode));
    fs::create_directory(dir);
    const auto changed = dir / "changed.abc", out = dir / "out";
    Write(changed, bytes);
    // Refusals are diagnosed by the record even when the CLI exits nonzero.
    cli_fixture::Run({tools.engine.string(), changed.string(), out.string(), "--workers", "8", "--debug-artifacts"});
    const auto manifest = Json::parse(Read(out / "manifest.json"));
    const auto& records = manifest.at("records");
    Require(!records.empty(), changed.string());
    const auto& record = records.back();
    if (slot == 5 || opcode == 2) {
      Require(record.at("source_status") != 0, record.dump());
      if (opcode == 2) {
        const Json expected_cause{{"domain","abcd::source::GeneratorCompletionCheck"},{"value",10}};
        const auto& causes = record.at("source_failure").at("causes");
        Require(std::find(causes.begin(), causes.end(), expected_cause) != causes.end(), record.dump());
      }
    } else {
      Require(record.at("source_status") == 0, record.dump());
      Compare(tools, source, out / record.at("source").get<string>());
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
      fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", nullptr, compiler),
      Pinned("ABCD_PINNED_DISASM", nullptr, disassembler)};
  cli_fixture::Workspace workspace;
  const auto directory = root / "tests/fixtures/isa/generators";
  const auto manifest = Json::parse(Read(directory / "manifest.json"));
  if (!tools.destination.empty() && fs::is_regular_file(tools.compiler) &&
      fs::is_regular_file(tools.disassembler)) {
    Require(FileDigest(tools.compiler) == manifest.at("compiler_sha256").get<string>(), "compiler mismatch");
    Require(FileDigest(tools.disassembler) == manifest.at("disassembler_sha256").get<string>(),
            "disassembler mismatch");
  }
  std::set<string> pending{"basic-O0.abc", "basic-O1.abc"};
  for (const auto& entry : manifest.at("fixtures")) {
    const auto abc = root / entry.at("path").get<string>();
    const auto source = root / entry.at("source").get<string>();
    Require(abc.parent_path() == directory && pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    if (abc.filename() == "basic-O1.abc") DoneOperands(tools, source, abc);
    const auto out = fs::absolute(abc.stem());
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--workers", "8",
                "--value-source", "--language-source", "--debug-artifacts"});
    const auto product = Json::parse(Read(out / "manifest.json"));
    const auto& records = product.at("records");
    Require(!records.empty(), abc.string());
    const auto& record = records.back();
    Require(record.at("source_status") == 0, record.dump());
    const auto emitted = out / record.at("source").get<string>();
    RunChecked({tools.node.string(), "--check", emitted.string()});
    tools.Record(abc, out, source, Compare(tools, source, emitted));
  }
  Require(pending.empty(), "missing generator fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

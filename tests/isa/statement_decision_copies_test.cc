// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "coverage_matrix.h"
#include "isa/evidence_artifact.h"
#include "module_entry_input_abc.h"
#include "node_evidence.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using native_frame::Encoder;
using std::string;

constexpr char kSource[] = R"js(export function f(x) {
  for (let i = x.items.length; --i >= 0;) {
    const a = x.items[i];
    let b = null;
    if (i < x.limit) {
      b = x.get(i);
    }
    if ((b == null && a != null) || (b != null && a != null && !a.eq(b))) {
      return false;
    }
  }
  if (x.done()) {
    return false;
  }
  return true;
}
)js";

const std::map<string, string> kProfiles{
    {"DYNAMIC1206", "loop-dynamic1206.abc"}, {"DYNAMIC2400", "loop-dynamic2400.abc"}};

string Build(const Encoder& encoder, const string& profile) {
  module_entry::Module module(encoder);
  module.modern = profile == "DYNAMIC2400";
  module.pool = {"items", "limit", "get", "eq", "length", "done"};
  module.exports = {"f"};
  module.entry.Op("DEFINEFUNC_IMM8_ID16_IMM8", {0, 1, 1});
  module.entry.Op("STMODULEVAR_IMM8", {0});
  module.entry.Op("RETURNUNDEFINED");
  auto& body = module.Function("f", 5);
  body.arguments = 4;

  // Branch displacements are signed and relative to the opcode, including
  // the loop back edge. The shared Body::Branch handles only forward IMM8.
  enum Label { Loop, Exit, Early, Next, First, Second, FalseArm, Tail, Third };
  std::map<Label, int> targets;
  std::vector<std::pair<int, Label>> branches;
  const auto mark = [&](Label label) {
    Require(targets.emplace(label, static_cast<int>(body.bytes.size())).second, "duplicate label");
  };
  const auto jump = [&](const string& opcode, Label label) {
    const auto offset = body.bytes.size();
    body.Op(opcode, {0});
    Require(body.bytes.size() == offset + 3, "expected 16-bit displacement: " + opcode);
    branches.emplace_back(static_cast<int>(offset), label);
  };

  // v0 = zero, v1 = loop index, v2 = item, v3 = comparison object,
  // v4 = materialized condition. The first user argument is v8.
  enum Pool : unsigned { Items = 2, Limit, Get, Eq, Length, Done };
  body.Op("LDAI_IMM32", {0});
  body.Op("STA_V8", {0});
  body.Op("LDA_V8", {8});
  body.Op("LDOBJBYNAME_IMM8_ID16", {30, Items});
  body.Op("LDOBJBYNAME_IMM8_ID16", {32, Length});
  body.Op("STA_V8", {1});
  mark(Loop);
  body.Op("LDA_V8", {1});
  body.Op("DEC_IMM8", {0});
  body.Op("STA_V8", {1});
  body.Op("LDA_V8", {0});
  body.Op("GREATEREQ_IMM8_V8", {1, 1});
  jump("JEQZ_IMM16", Exit);
  body.Op("LDA_V8", {8});
  body.Op("LDOBJBYNAME_IMM8_ID16", {2, Items});
  body.Op("STA_V8", {2});
  body.Op("LDA_V8", {1});
  body.Op("LDOBJBYVALUE_IMM8_V8", {4, 2});
  body.Op("STA_V8", {2});
  body.Op("LDNULL");
  body.Op("STA_V8", {3});
  body.Op("LDA_V8", {8});
  body.Op("LDOBJBYNAME_IMM8_ID16", {6, Limit});
  body.Op("LESS_IMM8_V8", {8, 1});
  jump("JEQZ_IMM16", First);
  body.Op("LDA_V8", {8});
  body.Op("LDOBJBYNAME_IMM8_ID16", {9, Get});
  body.Op("CALLTHIS1_IMM8_V8_V8", {11, 8, 1});
  body.Op("STA_V8", {3});
  mark(First);
  body.Op("LDNULL");
  body.Op("EQ_IMM8_V8", {13, 3});
  body.Op("STA_V8", {4});
  body.Op("CALLRUNTIME_ISFALSE_PREF_IMM8", {14});
  jump("JNEZ_IMM16", Second);
  body.Op("LDNULL");
  body.Op("NOTEQ_IMM8_V8", {15, 2});
  body.Op("STA_V8", {4});
  mark(Second);
  body.Op("LDA_V8", {4});
  body.Op("CALLRUNTIME_ISTRUE_PREF_IMM8", {16});
  jump("JNEZ_IMM16", Early);
  body.Op("LDNULL");
  body.Op("NOTEQ_IMM8_V8", {17, 3});
  body.Op("STA_V8", {4});
  body.Op("CALLRUNTIME_ISFALSE_PREF_IMM8", {18});
  jump("JNEZ_IMM16", Third);
  body.Op("LDNULL");
  body.Op("NOTEQ_IMM8_V8", {19, 2});
  body.Op("STA_V8", {4});
  mark(Third);
  body.Op("LDA_V8", {4});
  body.Op("CALLRUNTIME_ISFALSE_PREF_IMM8", {20});
  jump("JNEZ_IMM16", Next);
  body.Op("LDA_V8", {2});
  body.Op("LDOBJBYNAME_IMM8_ID16", {21, Eq});
  body.Op("CALLTHIS1_IMM8_V8_V8", {23, 2, 3});
  body.Op("CALLRUNTIME_ISTRUE_PREF_IMM8", {25});
  jump("JNEZ_IMM16", FalseArm);
  body.Op("LDTRUE");
  body.Op("STA_V8", {4});
  jump("JMP_IMM16", Next);
  mark(FalseArm);
  body.Op("LDFALSE");
  body.Op("STA_V8", {4});
  mark(Next);
  body.Op("LDA_V8", {4});
  body.Op("CALLRUNTIME_ISFALSE_PREF_IMM8", {26});
  jump("JNEZ_IMM16", Loop);
  mark(Early);
  body.Op("LDFALSE");
  body.Op("RETURN");
  mark(Exit);
  body.Op("LDA_V8", {8});
  body.Op("LDOBJBYNAME_IMM8_ID16", {34, Done});
  body.Op("CALLTHIS0_IMM8_V8", {36, 8});
  body.Op("CALLRUNTIME_ISFALSE_PREF_IMM8", {38});
  jump("JNEZ_IMM16", Tail);
  body.Op("LDFALSE");
  body.Op("RETURN");
  mark(Tail);
  body.Op("LDTRUE");
  body.Op("RETURN");

  for (const auto& [offset, label] : branches) {
    const int delta = targets.at(label) - offset;
    Require(delta >= -32768 && delta <= 32767, "branch displacement overflow");
    const auto bits = static_cast<unsigned>(delta);
    body.bytes.at(offset + 1) = static_cast<char>(bits & 255);
    body.bytes.at(offset + 2) = static_cast<char>((bits >> 8) & 255);
  }
  return module_entry::Layout::Build(module);
}

size_t Compare(const fs::path& node, const fs::path& original, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  const auto lists = Json::parse("[[],[null],[1],[1,2],[null,1],[1,null],[2,2,3],[null,null],[3,1,null,2]]");
  string runtime = R"js(
import {readFileSync} from 'node:fs';
const lists = )js" + lists.dump() + R"js(;
async function observe(path, id) {
  const bytes = Buffer.from(readFileSync(path, 'utf8') + '\n// ' + id);
  const {f} = await import('data:text/javascript;base64,' + bytes.toString('base64'));
  const out = [];
  function run(items, others, limit) {
    const log = [];
    const value = v => v === null ? null : {
      v, eq(other) { log.push(['eq', v, other?.v]); return other?.v === v; }
    };
    const x = {
      items:items.map(value), limit,
      done() { log.push(['done']); return 7; },
      get(i) { log.push(['get', i]); return i < others.length ? value(others[i]) : null; }
    };
    out.push([items, others, limit, f(x), log]);
  }
)js";
  size_t cases = 0;
  for (size_t i = 0; i < lists.size(); ++i)
    for (size_t j = 0; j < lists.size(); ++j)
      for (int limit : {0, 1, 2, 9}) {
        runtime += "run(lists[" + std::to_string(i) + "],lists[" + std::to_string(j) + "]," +
                   std::to_string(limit) + ");\n";
        ++cases;
      }
  // Compare the serialized observations exactly, including every getter,
  // equality call and loop index, in the order in which they occurred.
  runtime += R"js(
  return JSON.stringify(out);
}
const original = await observe(process.argv[1], 1);
const emitted = await observe(process.argv[2], 2);
console.log(JSON.stringify([original, emitted]));
)js";
  const auto pair = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", runtime,
                                           original.string(), emitted.string()}, 60s));
  Require(pair.is_array() && pair.size() == 2 && pair.at(0) == pair.at(1),
          "loop differential mismatch: " + emitted.string());
  const auto observations = Json::parse(pair.at(0).get<string>());
  Require(observations.is_array() && observations.size() == cases && cases == 324, "incomplete loop matrix");
  return cases;
}

void Write(const fs::path& path, const string& bytes) {
  std::ofstream stream(path, std::ios::binary);
  stream << bytes;
  stream.close();
  Require(stream.good(), "cannot write " + path.string());
}

void Generate(const Encoder& encoder, const fs::path& directory) {
  Require(fs::create_directories(directory), "expected a new fixture directory: " + directory.string());
  using Ordered = nlohmann::ordered_json;
  auto entries = Ordered::array();
  const auto source = directory / "loop.js";
  Write(source, kSource);
  for (const auto& [profile, filename] : kProfiles) {
    const auto abc = directory / filename;
    Write(abc, Build(encoder, profile));
    entries.push_back(Ordered{{"path", filename}, {"sha256", FileDigest(abc)}, {"source", "loop.js"},
                              {"source_sha256", FileDigest(source)}, {"origin", "constructed"},
                              {"profile", profile}});
  }
  Write(directory / "manifest.json", Ordered{{"fixtures", entries}}.dump(1) + "\n");
}

void Check(const isa_oracle::NodeEvidence& tools, const Encoder& encoder, const fs::path& fixtures) {
  const auto manifest = Json::parse(Read(fixtures / "manifest.json"));
  const auto& entries = manifest.at("fixtures");
  Require(entries.is_array() && entries.size() == 2, "expected both loop profiles");
  std::set<string> seen;
  for (const auto& entry : entries) {
    const auto profile = entry.at("profile").get<string>();
    Require(kProfiles.contains(profile) && seen.insert(profile).second &&
            entry.at("path") == kProfiles.at(profile) && entry.at("source") == "loop.js" &&
            entry.at("origin") == "constructed", entry.dump());
    const auto abc = fixtures / kProfiles.at(profile);
    const auto source = fixtures / "loop.js";
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), "ABC digest mismatch: " + profile);
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), "source digest mismatch");
    Require(Read(source) == kSource, "loop source changed");
    Require(Read(abc) == Build(encoder, profile), "constructed ABC mismatch: " + profile);
    const auto out = fs::absolute(abc.stem());
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source", "--debug-artifacts"});
    const auto report = Json::parse(Read(out / "manifest.json"));
    Json active;
    for (const auto& record : report.at("records")) {
      if (record.at("source_status") == 2) continue;
      Require(active.is_null(), "multiple active records: " + profile);
      active = record;
    }
    Require(!active.is_null() && active.at("source_status") == 0, profile + ": " + active.dump());
    const auto cases = Compare(tools.node, source, out / active.at("source").get<string>());
    tools.Record(abc, out, source, cases);
  }
}

fs::path Pinned(const char* variable, const fs::path& fallback) {
  const auto* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc >= 5, "usage: statement_decision_copies_test engine probe source_root node "
                     "[--build build_directory] [--generate new_directory]");
  auto build = fs::current_path();
  fs::path generate;
  for (int i = 5; i < argc; i += 2) {
    const string option = argv[i];
    Require(i + 1 < argc, "missing directory for " + option);
    if (option == "--build") build = fs::absolute(argv[i + 1]);
    else if (option == "--generate") generate = fs::absolute(argv[i + 1]);
    else throw std::invalid_argument("unknown option " + option);
  }
  const auto fixtures = fs::canonical(argv[3]) / "tests/fixtures/isa/statement_decision_copies";
  const auto probe = fs::canonical(argv[2]);
  const auto engine = fs::canonical(argv[1]);
  const auto node = fs::canonical(argv[4]);
  const auto writer = fs::canonical(argv[0]);
  const auto producer = fs::canonical(__FILE__);
  fs::path evidence;
  if (const auto* path = std::getenv("ABCD_ISA_ORACLE_DIR"); path && *path) evidence = fs::absolute(path);
  const fs::path sdk = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony";
  auto compiler = sdk / "ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc";
  auto disassembler = sdk / "toolchains/ark_disasm";
#ifdef __APPLE__
  if (const auto* path = std::getenv("ABCD_SDK_COMPILER"); path && *path) compiler = fs::absolute(path);
  if (const auto* path = std::getenv("ABCD_SDK_DISASM"); path && *path) disassembler = fs::absolute(path);
#endif
  const isa_oracle::NodeEvidence tools{evidence, writer, producer, engine, probe, node,
      Pinned("ABCD_PINNED_ES2ABC", compiler), Pinned("ABCD_PINNED_DISASM", disassembler)};
  cli_fixture::Workspace workspace;
  const auto catalog = isa_oracle::ReadCatalog(probe.string(), build / "generated/abcd/abc/generated_isa.h");
  const Encoder encoder(catalog);
  if (!generate.empty()) {
    Generate(encoder, generate);
    return 0;
  }

  Check(tools, encoder, fixtures);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

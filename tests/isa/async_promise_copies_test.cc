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
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using module_entry::Body;
using native_frame::Encoder;
using std::string;
using Strings = std::vector<string>;

struct Variant {
  string source;
  unsigned locals, arity;
  Strings inputs;
};

const std::map<string, Variant> kVariants{
    {"awaited", {R"js(export async function f(a, b) {
  const v = await a();
  if (v === undefined) return b;
  return v;
}
)js", 6, 2, {
      "[async () => 1, 'b']", "[async () => undefined, 'b']", "[() => null, 'c']", "[() => 0, 'd']",
      "[async () => { throw new Error('a'); }, 'b']", "[() => { throw new Error('s'); }, 'b']",
      "[() => Promise.reject(new Error('r')), 'b']", "[() => ({then: r => r(undefined)}), 'thenable']"}}},
    {"reused", {R"js(export async function f(a, b) {
  const t = 1 + a;
  const v = await b(t);
  return t + v;
}
)js", 6, 2, {
      "[1, async v => v * 2]", "[2, v => v + 1]", "['s', async v => v]",
      "[{valueOf() { throw new Error('valueOf'); }}, async v => v]",
      "[1, async () => { throw new Error('a'); }]", "[1, () => { throw new Error('s'); }]",
      "[1, () => Promise.reject(new Error('r'))]", "[1, () => ({then: r => r(9)})]",
      "[1, async () => ({valueOf() { throw new Error('sum'); }})]",
      "[null, async v => v]", "[undefined, async v => v]", "[1, async () => 'x']", "['p', async () => 'q']"}}},
    {"thrown", {R"js(export async function f(a) {
  if (a === undefined) return 1;
  throw a;
}
)js", 3, 1, {"[undefined]", "[null]", "[0]", "['x']", "[new Error('e')]"}}}
};
const std::map<string, string> kProfiles{{"DYNAMIC1206", "dynamic1206"}, {"DYNAMIC2400", "dynamic2400"}};

void Write(const fs::path& file, const string& bytes) {
  std::ofstream output(file, std::ios::binary);
  output << bytes;
  output.close();
  Require(output.good(), "cannot write " + file.string());
}

void Copy(Body& code) { code.Op("MOV_V4_V4", {1, 0}); }

void Await(Body& code, unsigned value, unsigned mode, unsigned slot, bool repeat) {
  code.Op("ASYNCFUNCTIONAWAITUNCAUGHT_V8", {0});
  if (repeat) Copy(code);
  code.Op("SUSPENDGENERATOR_V8", {0});
  if (repeat) Copy(code);
  code.Op("LDA_V8", {0});
  code.Op("RESUMEGENERATOR");
  code.Op("STA_V8", {value});
  if (repeat) Copy(code);
  code.Op("LDA_V8", {0});
  code.Op("GETRESUMEMODE");
  code.Op("STA_V8", {mode});
  if (repeat) Copy(code);
  code.Op("LDA_V8", {5});
  code.Op("EQ_IMM8_V8", {slot, mode});
  if (repeat) Copy(code);
  const auto ok = code.Branch("JEQZ_IMM8");
  code.Op("LDA_V8", {value});
  code.Op("THROW_PREF_NONE");
  code.Resume(ok);
}

void Resolve(Body& code, bool repeat) {
  code.Op("ASYNCFUNCTIONRESOLVE_V8", {0});
  if (repeat) Copy(code);
  code.Op("RETURN");
}

void Awaited(Body& code) {
  code.Op("LDAI_IMM32", {1});
  code.Op("STA_V8", {5});
  Copy(code);
  code.Op("LDA_V8", {9});
  Copy(code);
  code.Op("CALLARG0_IMM8", {0});
  Copy(code);
  Await(code, 2, 3, 1, true);
  Copy(code);
  code.Op("LDUNDEFINED");
  code.Op("STRICTEQ_IMM8_V8", {2, 2});
  Copy(code);
  const auto otherwise = code.Branch("JEQZ_IMM8");
  code.Op("LDA_V8", {10});
  Resolve(code, true);
  code.Resume(otherwise);
  Copy(code);
  code.Op("LDA_V8", {2});
  Resolve(code, true);
}

void Reused(Body& code) {
  // Save the promise in v1 while v0 holds the arithmetic temporary.
  Copy(code);
  code.Op("LDAI_IMM32", {1});
  code.Op("STA_V8", {5});
  code.Op("LDAI_IMM32", {1});
  code.Op("STA_V8", {0});
  code.Op("LDA_V8", {9});
  code.Op("ADD2_IMM8_V8", {0, 0});
  code.Op("STA_V8", {2});
  code.Op("MOV_V4_V4", {0, 1});
  code.Op("LDA_V8", {10});
  code.Op("CALLARG1_IMM8_V8", {1, 2});
  Await(code, 3, 4, 2, false);
  code.Op("LDA_V8", {3});
  code.Op("ADD2_IMM8_V8", {3, 2});
  Resolve(code, false);
}

void Thrown(Body& code) {
  Copy(code);
  code.Op("LDUNDEFINED");
  Copy(code);
  code.Op("STRICTEQ_IMM8_V8", {0, 6});
  Copy(code);
  const auto ok = code.Branch("JEQZ_IMM8");
  code.Op("LDAI_IMM32", {1});
  Resolve(code, true);
  code.Resume(ok);
  Copy(code);
  code.Op("LDA_V8", {6});
  Copy(code);
  code.Op("THROW_PREF_NONE");
}

void DeadReads(Body& code, unsigned count) {
  Copy(code);
  const auto branch = code.bytes.size();
  code.Op("JMP_IMM16", {0});
  for (unsigned i = 0; i < count; ++i) {
    code.Op("LDUNDEFINED");
    code.Op("STA_V8", {0});
    code.Op("LDUNDEFINED");
    code.Op("STRICTEQ_IMM8_V8", {0, 0});
  }
  const auto delta = code.bytes.size() - branch;
  Require(delta <= 32767, "dead read block too large");
  code.bytes.at(branch + 1) = static_cast<char>(delta & 255);
  code.bytes.at(branch + 2) = static_cast<char>(delta >> 8);
}

// The shared native-frame layout emits a base constructor. Both kinds use
// the same two-byte ULEB128 access flags. Locate the child via regional pool
// slot 1 and change only its kind before sealing the file again.
string AsyncModule(const native_frame::Module& module) {
  auto bytes = native_frame::Layout::Build(module);
  const auto word = [&](size_t offset) {
    size_t value = 0;
    for (unsigned i = 0; i < 4; ++i)
      value |= static_cast<size_t>(static_cast<unsigned char>(bytes.at(offset + i))) << (8 * i);
    return value;
  };
  const auto region = word(56);
  const auto pool = word(region + 20);
  const auto flags = word(pool + 4) + 8;
  Require(static_cast<unsigned char>(bytes.at(flags)) == 0x89 && bytes.at(flags + 1) == 2,
          "unexpected child method access flags");
  bytes.at(flags + 1) = 4 << 1;  // ASYNC = 4, kind starts at bit 8.
  const auto checksum = adler32_z(1, reinterpret_cast<const Bytef*>(bytes.data() + 12), bytes.size() - 12);
  for (unsigned i = 0; i < 4; ++i) bytes[8 + i] = static_cast<char>((checksum >> (8 * i)) & 255);
  return bytes;
}

enum class Prefix { None, Direct, Copied };

string Build(const Encoder& encoder, const string& name, const string& profile, unsigned aliases = 0,
             unsigned dead = 0, Prefix prefix = Prefix::None) {
  const auto& variant = kVariants.at(name);
  auto module = encoder.Start(profile, variant.arity);
  module.property = true;
  Body code(encoder, aliases ? 11 + aliases : variant.locals);
  code.arguments = 3 + variant.arity;
  if (prefix != Prefix::None) {
    code.Op("LDA_V8", {9});
    if (prefix == Prefix::Copied) {
      code.Op("STA_V8", {2});
      code.Op("LDA_V8", {2});
    }
    code.Op("LDOBJBYNAME_IMM8_ID16", {0, 2});
  }
  code.Op("ASYNCFUNCTIONENTER");
  code.Op("STA_V8", {0});
  const auto start = code.bytes.size();
  if (aliases) {
    for (unsigned i = 0; i < aliases; ++i) code.Op("MOV_V16_V16", {11 + i, i ? 10 + i : 0U});
    code.Op("MOV_V16_V16", {1, code.registers - 1});
    code.Op("MOV_V16_V16", {0, 1});
    for (unsigned i = 0; i < variant.arity; ++i)
      code.Op("MOV_V16_V16", {variant.locals + 3 + i, code.registers + 3 + i});
  }
  if (dead) DeadReads(code, dead);
  if (name == "awaited") Awaited(code);
  else if (name == "reused") Reused(code);
  else Thrown(code);
  const auto end = code.bytes.size();
  const unsigned caught = name == "awaited" ? 4 : name == "reused" ? 3 : 2;
  code.Op("STA_V8", {caught});
  code.Op("LDA_V8", {caught});
  code.Op("ASYNCFUNCTIONREJECT_V8", {1});
  code.Op("RETURN");
  code.caught = native_frame::Handler{start, end, end, code.bytes.size()};
  module.function = std::move(code);
  return AsyncModule(module);
}

size_t Compare(const fs::path& node, const string& name, const fs::path& source, const fs::path& emitted) {
  const auto& inputs = kVariants.at(name).inputs;
  string runtime = R"js(
import {readFileSync} from 'node:fs';
const load = (path,id) => import('data:text/javascript;base64,' +
    Buffer.from(readFileSync(path,'utf8') + '\n// ' + id).toString('base64'));
const settle = async run => {
  try { return ['ok', await run()]; }
  catch (e) { return ['throw', e?.message ?? e]; }
};
function encode(key, value) {
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
const inputs = [
)js";
  for (const auto& args : inputs) runtime += args + ",\n";
  // The same callbacks, objects and errors are passed to both modules.
  runtime += "];\nasync function observe(path,id) { const m = await load(path,id), out = [];\n";
  for (size_t i = 0; i < inputs.size(); ++i)
    runtime += "out.push(await settle(() => m.f(...inputs[" + std::to_string(i) + "])));\n";
  runtime += R"js(
  return out;
}
const original = await observe(process.argv[1],1);
const emitted = await observe(process.argv[2],2);
console.log(JSON.stringify([original,emitted], encode));
)js";
  const auto pair = Json::parse(RunChecked({node.string(), "--input-type=module", "-e", runtime,
                                           source.string(), emitted.string()}, 60s));
  Require(pair.is_array() && pair.size() == 2 && pair.at(0).is_array() &&
          pair.at(0).size() == inputs.size() && !inputs.empty(), "missing observations: " + name);
  Require(pair.at(0) == pair.at(1), emitted.string() + ": " + pair.dump());
  return pair.at(0).size();
}

Json Active(const fs::path& directory, bool unique) {
  const auto report = Json::parse(Read(directory / "manifest.json"));
  Json result;
  for (const auto& row : report.at("records")) {
    if (row.at("source_status") == 2) continue;
    Require(result.is_null(), "multiple active records: " + directory.string());
    result = row;
    if (!unique) break;
  }
  Require(!result.is_null(), "no active record: " + directory.string());
  return result;
}

void CheckPrefix(const isa_oracle::NodeEvidence& tools, const Encoder& encoder, Prefix prefix) {
  const string label = prefix == Prefix::Direct ? "prefix-direct" : "prefix-copied";
  const auto abc = fs::absolute(label + ".abc");
  const auto out = fs::absolute(label);
  Write(abc, Build(encoder, "awaited", "DYNAMIC1206", 0, 0, prefix));
  const auto result = cli_fixture::RunCombined({tools.engine.string(), "d", abc.string(), "-o", out.string(),
                                                "-j", "8", "--debug-artifacts", "--require-complete"});
  Require(result.status == 3, label + ": " + result.output);
  const auto row = Active(out, true);
  Require(row.at("source_status") == 5, row.dump());
  const auto emitted = out / row.at("approximate_source").get<string>();
  Require(Read(emitted).find("before async entry") != string::npos, emitted.string());
  const string runtime = R"js(
import {pathToFileURL} from 'node:url';
const {f} = await import(pathToFileURL(process.argv[1]));
const log = [], marker = new Error();
let fault = true;
function fn() { log.push('body'); return 7; }
Object.defineProperty(fn, 'p', {get() {
  log.push('prefix');
  if (fault) throw marker;
}});
const result = f(fn);
const promise = result instanceof Promise;
let rejected = false;
try { await result; } catch (error) { rejected = error === marker; }
fault = false;
const value = await f(fn);
console.log(JSON.stringify({promise,rejected,value,log}));
)js";
  const auto seen = Json::parse(RunChecked({tools.node.string(), "--input-type=module", "-e",
                                           runtime, emitted.string()}, 30s));
  Require(seen.at("promise") == true && seen.at("rejected") == true && seen.at("value") == 7 &&
          seen.at("log") == Json::array({"prefix", "prefix", "body"}), label + ": " + seen.dump());
}

void CheckChain(const isa_oracle::NodeEvidence& tools, const Encoder& encoder, const fs::path& fixtures,
                const string& name, const string& profile, unsigned aliases, unsigned dead) {
  const auto label = name + "-" + profile + (dead ? "-dead-" : "-aliases-") + std::to_string(dead + aliases);
  const auto abc = fs::absolute(label + ".abc");
  const auto out = fs::absolute(label);
  Write(abc, Build(encoder, name, profile, aliases, dead));
  if (dead)
    RunChecked({tools.engine.string(), "d", abc.string(), "-o", out.string(), "--workers", "8",
                "--debug-artifacts"});
  else
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source", "--debug-artifacts"});
  const auto row = Active(out, false);
  Require(row.at("source_complete") == true, label + ": " + row.dump());
  const auto cases = Compare(tools.node, name, fixtures / (name + ".js"), out / row.at("source").get<string>());
  Require(cases > 0, label);
}

void Frozen(const isa_oracle::NodeEvidence& tools, const Encoder& encoder, const fs::path& fixtures) {
  const auto manifest = Json::parse(Read(fixtures / "manifest.json"));
  std::set<std::pair<string, string>> pending;
  for (const auto& variant : kVariants)
    for (const auto& profile : kProfiles) pending.emplace(variant.first, profile.first);
  for (const auto& entry : manifest.at("fixtures")) {
    const auto name = entry.at("variant").get<string>();
    const auto profile = entry.at("profile").get<string>();
    Require(pending.erase({name, profile}) == 1, "unexpected or duplicate promise fixture: " + entry.dump());
    const auto label = name + "-" + kProfiles.at(profile);
    Require(entry.at("path") == label + ".abc" && entry.at("source") == name + ".js" &&
            entry.at("origin") == "constructed", entry.dump());
    const auto abc = fixtures / (label + ".abc");
    const auto source = fixtures / (name + ".js");
    Require(FileDigest(abc) == entry.at("sha256").get<string>() && Read(abc) == Build(encoder, name, profile),
            "ABC digest or layout mismatch: " + label);
    Require(FileDigest(source) == entry.at("source_sha256").get<string>() &&
            Read(source) == kVariants.at(name).source, "source mismatch: " + label);
    const auto out = fs::absolute(label);
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source", "--debug-artifacts"});
    const auto row = Active(out, true);
    Require(row.at("source_status") == 0, label + ": " + row.dump());
    const auto emitted = out / row.at("source").get<string>();
    RunChecked({tools.node.string(), "--check", emitted.string()});
    const auto cases = Compare(tools.node, name, source, emitted);
    tools.Record(abc, out, source, cases);
  }
  Require(pending.empty(), "incomplete constructed promise fixture set");
}

void Generate(const Encoder& encoder, const fs::path& directory) {
  Require(fs::create_directories(directory), "expected a new fixture directory: " + directory.string());
  using Ordered = nlohmann::ordered_json;
  auto entries = Ordered::array();
  for (const auto& [name, variant] : kVariants) {
    const auto source = directory / (name + ".js");
    Write(source, variant.source);
    for (const auto& [profile, suffix] : kProfiles) {
      const auto abc = directory / (name + "-" + suffix + ".abc");
      Write(abc, Build(encoder, name, profile));
      entries.push_back(Ordered{{"path", abc.filename().string()}, {"sha256", FileDigest(abc)},
                                {"source", source.filename().string()}, {"source_sha256", FileDigest(source)},
                                {"origin", "constructed"}, {"variant", name}, {"profile", profile}});
    }
  }
  Write(directory / "manifest.json", Ordered{{"fixtures", entries}}.dump(1) + "\n");
}

fs::path Pinned(const char* variable, const fs::path& fallback) {
  const auto* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc >= 5, "usage: async_promise_copies_test engine probe source_root node "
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
  const auto fixtures = fs::canonical(argv[3]) / "tests/fixtures/isa/async_promise_copies";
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

  Frozen(tools, encoder, fixtures);
  for (const auto& profile : kProfiles) {
    for (unsigned dead : {1U, 200U, 201U, 400U})
      CheckChain(tools, encoder, fixtures, "awaited", profile.first, 0, dead);
    for (const string name : {"awaited", "reused"})
      for (unsigned aliases : {60U, 62U, 200U, 201U, 400U, 800U})
        CheckChain(tools, encoder, fixtures, name, profile.first, aliases, 0);
  }
  // Only the two approximate-prefix cases disable caching.
#ifdef _WIN32
  Require(_putenv_s("ABCD_CACHE_DIR", "off") == 0, "disable cache");
#else
  Require(setenv("ABCD_CACHE_DIR", "off", 1) == 0, "disable cache");
#endif
  CheckPrefix(tools, encoder, Prefix::Direct);
  CheckPrefix(tools, encoder, Prefix::Copied);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

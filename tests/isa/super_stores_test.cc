// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "node_evidence.h"
#include "native_frame_abc.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <set>
#include <sstream>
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
using native_frame::Encoder;

void Write(const fs::path& path, const string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

Json Recover(const NodeEvidence& tools, const fs::path& abc, const fs::path& out) {
  RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source",
              "--language-source", "--debug-artifacts"});
  const auto manifest = Json::parse(Read(out / "manifest.json"));
  for (const auto& record : manifest.at("records")) {
    if (record.value("source_status", -1) != 2) return record;
  }
  throw std::runtime_error("no recovered record: " + abc.string());
}

void Replay(const NodeEvidence& tools, const Json& entry, const fs::path& source,
            const fs::path& output) {
  auto command = entry.at("command").get<Strings>();
  Require(command.size() >= 3 && fs::path(command.back()).filename() == source.filename(),
          "invalid recorded compiler input");
  command.front() = tools.compiler.string();
  // Rebase recorded checkout paths while keeping the original --source-file.
  const auto local = fs::path("tests/fixtures/isa") / source.parent_path().filename() / source.filename();
  fs::create_directories(local.parent_path());
  fs::copy_file(source, local, fs::copy_options::overwrite_existing);
  command.back() = fs::relative(local).generic_string();
  size_t outputs = 0;
  for (auto& arg : command) {
    if (!arg.starts_with("--output=")) continue;
    arg = "--output=" + fs::relative(output).generic_string();
    ++outputs;
  }
  Require(outputs == 1, "expected one compiler output");
  RunChecked(command);
  Require(FileDigest(output) == entry.at("sha256").get<string>(), "SDK replay mismatch: " + output.string());
}

std::set<unsigned> Probe(const NodeEvidence& tools, const fs::path& abc, const Json& selected) {
  std::istringstream lines(RunChecked({tools.probe.string(), abc.string()}));
  std::set<unsigned> hits;
  for (string line; std::getline(lines, line);) {
    const auto row = Json::parse(line);
    if (row.at("type") != "instruction") continue;
    const auto opcode = row.at("encoding").at("opcode").get<unsigned>();
    if (!selected.is_null() && std::find(selected.begin(), selected.end(), opcode) == selected.end()) continue;
    Require(row.at("lift").at("status") == "ok", row.dump());
    hits.insert(opcode);
  }
  Require(!hits.empty(), "no matching instructions: " + abc.string());
  return hits;
}

constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
const sources = process.argv.slice(2,4).map(path => readFileSync(path,'utf8'));
const load = text => import('data:text/javascript;base64,' + Buffer.from(text).toString('base64'));
const [a,b] = await Promise.all(sources.map(load));
const rows = [];
function home(f, fail) {
  const obj = f(), receiver = {}, value = {}, marker = new Error('setter'), calls = [];
  Object.setPrototypeOf(obj, {set value(v) {
    calls.push([this === receiver, v === value]);
    if (fail) throw marker;
  }});
  try { return ['return', obj.setValue.call(receiver, value) === undefined, calls]; }
  catch (e) { return ['throw', e === marker, calls]; }
}
async function store(text, id, fail, value) {
  const {A} = await load(text + '\n//' + id);
  const trace = [], receiver = new A(), proto = {};
  Object.defineProperty(proto,'value',{set(v) {
    trace.push(['set',this === receiver ? 'instance' : this === A ? 'static' : 'wrong',v]);
    if (fail) throw Error('setter');
  }, configurable:true});
  Object.setPrototypeOf(A.prototype,proto);
  Object.setPrototypeOf(A,proto);
  const results = [];
  const invoke = (who, name) => {
    if (typeof who[name] !== 'function') return;
    try { results.push(who[name](value)); }
    catch (e) { results.push([e.name,e.message]); }
  };
)js";

constexpr char kStoreResult[] = R"js(
  return {trace,results};
}
function effect(A, failure) {
  const events = [], receiver = new A(), marker = new Error('original failure');
  const previous = {set value(_) { events.push('previous setter'); }};
  const following = {set value(value) {
    events.push(['following setter', this === receiver, value]);
    if (failure === 'setter') throw marker;
  }};
  Object.setPrototypeOf(A.prototype, previous);
  let caught;
  try {
    receiver.f(() => {
      events.push('rhs');
      Object.setPrototypeOf(A.prototype, following);
      if (failure === 'rhs') throw marker;
      return 31;
    });
  } catch (e) { caught = e; }
  return [caught === undefined, caught === marker, events];
}
function encode(key,v) {
  if (v === undefined) return {type:'undefined'};
  if (typeof v === 'bigint') return {bigint:String(v)};
  if (typeof v === 'number' && !Number.isFinite(v)) return {number:String(v)};
  if (Object.is(v,-0)) return {number:'-0'};
  return v;
}
)js";

size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  RunChecked({tools.node.string(), "--check", emitted.string()});
  string runtime = kRuntime;
  for (const string receiver : {"receiver", "A"}) {
    for (const auto* method : {"named", "computed"}) {
      runtime += "  invoke(" + receiver + ", '" + method + "');\n";
    }
  }
  runtime += kStoreResult;
  const auto run = [&](const string& body) {
    Write("observe.mjs", runtime + body);
    return Json::parse(RunChecked({tools.node.string(), "observe.mjs", source.string(), emitted.string()}));
  };
  const auto shape = run("console.log(JSON.stringify([Boolean(a.f),typeof b.A?.prototype.f]));");
  std::ostringstream body;
  const bool object = shape.at(0).get<bool>();
  if (object) {
    for (const auto* module : {"a", "b"}) {
      for (const auto* fail : {"false","true"}) body << "rows.push(home(" << module << ".f," << fail << "));\n";
    }
  } else {
    size_t id = 0;
    for (const auto* fail : {"false","true"}) {
      for (const auto* value : {"undefined","null","0","-0","NaN","1n","'x'","{}"}) {
        body << "{const args=[" << id++ << "," << fail << "," << value << "];"
             << "rows.push([await store(sources[0],...args),await store(sources[1],...args)]);}\n";
      }
    }
    if (shape.at(1) == "function") {
      for (const auto* failure : {"undefined","'rhs'","'setter'"}) {
        body << "rows.push(effect(b.A," << failure << "));\n";
      }
    }
  }
  const auto rows = run(body.str() + "console.log(JSON.stringify(rows,encode));");
  if (object) {
    Require(rows.size() == 4, "missing object super stores");
    for (size_t i = 0; i < rows.size(); ++i) {
      const auto expected = Json::array({i % 2 ? "throw" : "return", true, Json::array({Json::array({true,true})})});
      Require(rows.at(i) == expected, rows.at(i).dump());
    }
    return 2;
  }
  Require(rows.size() == (shape.at(1) == "function" ? 19u : 16u), "missing class stores");
  for (size_t i = 0; i < 16; ++i) {
    const auto& pair = rows.at(i);
    Require(pair.at(0) == pair.at(1), source.string() + " case " + std::to_string(i) + pair.dump());
  }
  // Ark resolves the super base at store time, after the RHS changes it.
  for (size_t i = 16; i < rows.size(); ++i) {
    auto events = Json::array({"rhs"});
    if (i != 17) events.push_back(Json::array({"following setter", true, 31}));
    Require(rows.at(i) == Json::array({i == 16, i != 16, events}), rows.at(i).dump());
  }
  return rows.size();
}

void CheckKey(const NodeEvidence& tools, const fs::path& emitted) {
  for (int level : {0, 1, 2}) {
    const auto assembly = RunChecked({tools.compiler.string(), "--module", "--merge-abc", "--extension=ts",
        "--opt-level=" + std::to_string(level), "--dump-assembly", "--record-name=isaSuperKey",
        "--output=key-roundtrip.abc", fs::relative(emitted).generic_string()});
    Require(std::regex_search(assembly, std::regex(R"(\bstsuperbyvalue\b)")), "lost computed super store");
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
  fs::path generate;
  if (argc >= 10 && string(argv[argc - 2]) == "--generate") {
    generate = fs::absolute(argv[argc - 1]);
    argc -= 2;
  }
  const bool sdk_only = !generate.empty() || (argc > 1 && string(argv[argc - 1]) == "--sdk-only");
  if (sdk_only && generate.empty()) --argc;
  Require(argc == 8 || argc == 10,
          "usage: super_stores_test engine probe scan decode generated_isa.h fixtures node [pinned_compiler pinned_disasm] [--sdk-only | --generate new_directory]");
  const auto header = fs::canonical(argv[5]);
  const auto fixtures = fs::canonical(argv[6]);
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
      fs::canonical(argv[7]), Pinned("ABCD_PINNED_ES2ABC", argc == 10 ? argv[8] : nullptr, compiler),
      Pinned("ABCD_PINNED_DISASM", argc == 10 ? argv[9] : nullptr, disassembler)};
  cli_fixture::Workspace workspace;
  const auto catalog = isa_oracle::ReadCatalog(tools.probe.string(), header);
  const Encoder encoder(catalog);
  const auto registry = Json::parse(Read(fixtures / "manifest.json"));
  const bool available = fs::is_regular_file(tools.compiler) && fs::is_regular_file(tools.disassembler);
  if (sdk_only && !available) {
    std::cerr << "Missing SDK tool: pinned es2abc or ark_disasm\n";
    return 77;
  }
  if (sdk_only || (!tools.destination.empty() && available)) {
    Require(FileDigest(tools.compiler) == registry.at("compiler_sha256").get<string>(), "compiler mismatch");
    Require(FileDigest(tools.disassembler) == registry.at("disassembler_sha256").get<string>(),
            "disassembler mismatch");
  }
  if (!generate.empty()) Require(fs::create_directories(generate), "expected new output directory");
  std::set<string> pending;
  for (const string stem : {"effectful","key","object","stores","wide"}) {
    for (const auto* mode : {"default","o0","o1"}) pending.insert(stem + "-" + mode + ".abc");
  }
  std::set<unsigned> seen;
  for (const auto& entry : registry.at("fixtures")) {
    const auto file = entry.at("path").get<string>();
    Require(pending.erase(file) == 1 && entry.at("complete") == true, entry.dump());
    const auto abc = fixtures / file;
    const auto source = fixtures / entry.at("source").get<string>();
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), file);
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    if (sdk_only) {
      Replay(tools, entry, source, (generate.empty() ? fs::current_path() : generate) / file);
      if (!generate.empty()) {
        fs::copy_file(source, generate / source.filename(), fs::copy_options::skip_existing);
        Require(Probe(tools, generate / file, nullptr) == entry.at("opcodes").get<std::set<unsigned>>(), file);
        continue;
      }
      RunChecked({tools.disassembler.string(), fs::relative(abc).generic_string(), abc.stem().string() + ".pa"});
      if (source.stem() != "key") continue;
    }
    const auto opcodes = Probe(tools, abc, nullptr);
    const auto out = fs::absolute("export-" + abc.stem().string());
    const auto record = Recover(tools, abc, out);
    Require(record.at("source_status") == 0, file + record.dump());
    const auto emitted = out / record.at("source").get<string>();
    if (source.stem() == "key") {
      Require(emitted.extension() == ".ets", emitted.string());
      if (sdk_only) CheckKey(tools, emitted);
      continue;
    }
    seen.insert(opcodes.begin(), opcodes.end());
    tools.Record(abc, out, source, Compare(tools, source, emitted));
  }
  Require(pending.empty(), "missing super store fixtures");
  if (!generate.empty()) fs::copy_file(fixtures / "manifest.json", generate / "manifest.json");
  if (!sdk_only) {
    for (const auto* kind : {"STSUPERBYNAME_IMM8_ID16_V8", "STSUPERBYNAME_IMM16_ID16_V8",
                             "STSUPERBYVALUE_IMM8_V8_V8", "STSUPERBYVALUE_IMM16_V8_V8"}) {
      Require(seen.contains(encoder.Opcode(kind)), kind);
    }
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

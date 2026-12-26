// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "node_evidence.h"
#include "module_entry_input_abc.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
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

constexpr char kModules[] = R"js(
import {readFileSync} from 'node:fs';
const load = p => import('data:text/javascript;base64,' + readFileSync(p).toString('base64'));
const [old, now] = await Promise.all(process.argv.slice(2,4).map(load));
const rows = [];
function encode(key, value) {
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

constexpr char kSmall[] = "CREATEREGEXPWITHLITERAL_IMM8_ID16_IMM8";
constexpr char kWide[] = "CREATEREGEXPWITHLITERAL_IMM16_ID16_IMM8";

struct Pattern {
  string name, text;
  unsigned flags;
};

const std::vector<Pattern> kPatterns{
    {"basic","a+b",0}, {"empty","",0}, {"slash","a/b",0}, {"escaped",R"(a\/b)",0},
    {"inClass","[/]",0}, {"unicode",R"(\u0061\u{62})",16},
    {"escapedLines",R"(\n\r\u2028\u2029)",0}, {"groups","^(?:a|b)+(?=c)c$",0},
    {"globalFlag","a",1}, {"ignoreFlag","a",2}, {"multiFlag","^a",4}, {"dotFlag","a.b",8},
    {"unicodeFlag","a",16}, {"stickyFlag","a",32}, {"indicesFlag","a",64}, {"allFlags","a.b",127}};

module_entry::Body& Export(module_entry::Module& module, const string& name, unsigned locals = 1) {
  const auto index = static_cast<unsigned>(module.exports.size());
  module.exports.push_back(name);
  module.entry.Op("DEFINEFUNC_IMM8_ID16_IMM8", {index, index + 1, 0});
  module.entry.Op("STMODULEVAR_IMM8", {index});
  return module.Function(name, locals);
}

string Specimen(const Encoder& encoder, const string& kind, const string& profile,
                const std::vector<Pattern>& patterns = kPatterns) {
  Require(profile == "DYNAMIC2400" || profile == "DYNAMIC1206", profile);
  module_entry::Module module(encoder);
  module.modern = profile == "DYNAMIC2400";
  if (kind == "loop") {
    module.pool = {"a", "lastIndex"};
    auto& f = Export(module, "loop", 3);
    f.Op("LDAI_IMM32", {0});
    f.Op("STA_V8", {0});
    f.Op("STA_V8", {1});
    const auto start = f.bytes.size();
    f.Op("LDAI_IMM32", {3});
    f.Op("LESS_IMM8_V8", {0,0});
    const auto done = f.Branch("JEQZ_IMM8");
    f.Op(kWide, {300,2,1});
    f.Op("STA_V8", {2});
    f.Op("LDOBJBYNAME_IMM8_ID16", {1,3});
    f.Op("ADD2_IMM8_V8", {0,1});
    f.Op("STA_V8", {1});
    f.Op("LDAI_IMM32", {7});
    f.Op("STOBJBYNAME_IMM8_ID16_V8", {2,3,2});
    f.Op("LDA_V8", {0});
    f.Op("INC_IMM8", {0});
    f.Op("STA_V8", {0});
    const auto back = f.Branch("JMP_IMM8");
    Require(back - start <= 128, "loop branch overflow");
    f.bytes.at(back + 1) = static_cast<char>(256 - (back - start));
    f.Resume(done);
    f.Op("LDA_V8", {1});
    f.Op("RETURN");
  } else {
    Require(kind == kSmall || kind == kWide, kind);
    unsigned pool = 1 + static_cast<unsigned>(patterns.size());
    for (const auto& pattern : patterns) {
      module.pool.push_back(pattern.text);
      auto& f = Export(module, pattern.name);
      f.Op(kind, {kind == kWide ? 300u : 0u, pool++, pattern.flags});
      f.Op("RETURN");
    }
  }
  module.entry.Op("RETURNUNDEFINED");
  return module_entry::Layout::Build(module);
}

void ExtraCases(const NodeEvidence& tools, const Encoder& encoder) {
  for (int count : {200,201,400,800}) {
    module_entry::Module module(encoder);
    module.modern = true;
    module.pool = {"a"};
    auto& f = Export(module, "f");
    for (int i = 0; i < count; ++i) f.Op(kWide, {300,2,1});
    f.Op("RETURN");
    module.entry.Op("RETURNUNDEFINED");
    const auto out = fs::absolute(std::to_string(count));
    const auto abc = out.string() + ".abc";
    Write(abc, module_entry::Layout::Build(module));
    const auto record = Recover(tools, abc, out);
    Require(record.at("source_status") == 0, record.dump());
    const auto emitted = out / record.at("source").get<string>();
    RunChecked({tools.node.string(), "--check", emitted.string()});
    const auto row = Json::parse(RunChecked({tools.node.string(), "--input-type=module", "-e", R"js(
import {pathToFileURL} from 'node:url';
const {f} = await import(pathToFileURL(process.argv[1]));
const a = f(), b = f();
a.lastIndex = 7;
console.log(JSON.stringify([a !== b,b.lastIndex,a.source]));
)js", emitted.string()}));
    Require(row == Json::array({true,0,"a"}), row.dump());
  }
  for (const auto& p : std::vector<Pattern>{{"invalid","(",0},{"range","[z-a]",0},
           {"unproven",R"(\p{L})",16},{"source","\n",0},{"flags","a",128}}) {
    const auto abc = fs::absolute(p.name + ".abc");
    Write(abc, Specimen(encoder, kSmall, "DYNAMIC2400", {p}));
    Require(Recover(tools, abc, fs::absolute(p.name)).at("source_status") != 0, p.name);
  }
}

size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted, bool constructed) {
  RunChecked({tools.node.string(), "--check", emitted.string()});
  const auto exports = Observe(tools, source, emitted, "rows.push(Object.keys(old),Object.keys(now));");
  const auto names = exports.at(0).get<Strings>();
  const auto recovered = exports.at(1).get<std::set<string>>();
  std::ostringstream body;
  body << R"js(
function factory(m,name) {
  const r = m[name]();
  return [r.source,r.flags,r.lastIndex,Object.getPrototypeOf(r) === RegExp.prototype];
}
function match(m,name,input,times) {
  const r = m[name](), result = [];
  for (let i=0;i<times;++i) {
    const hit = r.exec(input);
    result.push([hit && [...hit],hit?.index,hit?.indices,r.lastIndex]);
  }
  return result;
}
function wide(m) {
  const trace = [];
  const value = m.wide(new Proxy({},{get(o,k){trace.push(k);return 1;}}));
  return [value.source,value.flags,trace];
}
)js";
  std::vector<Json> expected;
  const auto pair = [&](const string& expr) {
    body << "{const run=m=>" << expr << ";rows.push([run(now),run(old)]);}\n";
    expected.push_back(nullptr);
  };
  for (const auto& name : names) {
    if (name == "loop" || name == "wide") continue;
    const auto key = Json(name).dump();
    pair("factory(m," + key + ")");
    for (const auto* input : {"","aaab","a/b","/","a\nb","abc","bc","AB","a\nb\nc","\n\r\xe2\x80\xa8\xe2\x80\xa9"}) {
      pair("match(m," + key + "," + Json(input).dump(-1, ' ', true) + ",3)");
    }
    body << "{const a=now[" << key << "](),b=now[" << key
         << "]();a.lastIndex=9;rows.push([a!==b,b.lastIndex]);}\n";
    expected.push_back(Json::array({true,0}));
  }
  if (std::find(names.begin(), names.end(), "loop") != names.end()) pair("m.loop()");
  if (std::find(names.begin(), names.end(), "wide") != names.end()) pair("wide(m)");
  if (recovered.contains("globalFlag")) {
    for (int i = 0; i < 30; ++i) {
      body << "{const a=now.globalFlag();a.exec('a');rows.push([a.lastIndex,now.globalFlag().lastIndex]);}\n";
      expected.push_back(Json::array({1,0}));
    }
  }
  if (constructed && recovered.contains("basic")) {
    body << R"js(
const saved = globalThis.RegExp;
try {
  globalThis.RegExp = function(){throw Error('global constructor read');};
  rows.push([now.basic().source,old.basic().source]);
} finally { globalThis.RegExp = saved; }
)js";
    expected.push_back(nullptr);
  }
  const auto rows = Observe(tools, source, emitted, body.str());
  Require(rows.size() == expected.size(), "incomplete RegExp observations");
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    Require(expected[i].is_null() ? row.at(0) == row.at(1) : row == expected[i],
            source.string() + "/" + std::to_string(i) + row.dump());
  }
  return rows.size();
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
          "usage: regexp_test engine probe scan decode generated_isa.h fixtures node [pinned_compiler pinned_disasm] [--sdk-only | --generate new_directory]");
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
  if (!sdk_only) ExtraCases(tools, encoder);
  std::set<string> pending{"sdk-default.abc", "sdk-o0.abc", "sdk-o1.abc"};
  for (const string kind : {"createregexpwithliteral_imm8_id16_imm8",
                            "createregexpwithliteral_imm16_id16_imm8", "loop"}) {
    for (const auto* profile : {"dynamic1206", "dynamic2400"}) pending.insert(kind + "-" + profile + ".abc");
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto file = entry.at("path").get<string>();
    Require(pending.erase(file) == 1, entry.dump());
    const auto abc = fixtures / file;
    const auto source = fixtures / entry.at("source").get<string>();
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), file);
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    const bool constructed = entry.at("origin") == "constructed";
    if (constructed) {
      const auto bytes = Specimen(encoder, entry.at("kind").get<string>(), entry.at("profile").get<string>());
      Require(Read(abc) == bytes, "constructed RegExp mismatch: " + file);
      if (!generate.empty()) Write(generate / file, bytes);
    } else if (sdk_only) {
      Replay(tools, entry, source, (generate.empty() ? fs::current_path() : generate) / file);
    }
    if (sdk_only) {
      if (!generate.empty()) {
        fs::copy_file(source, generate / source.filename(), fs::copy_options::skip_existing);
        if (!constructed) Require(Probe(tools, generate / file, nullptr) == entry.at("opcodes").get<std::set<unsigned>>(), file);
        continue;
      }
      RunChecked({tools.disassembler.string(), fs::relative(abc).generic_string(), abc.stem().string() + ".pa"});
      continue;
    }
    const auto ops = Probe(tools, abc, nullptr);
    if (!constructed) {
      Require(!ops.contains(encoder.Opcode(kSmall)) && !ops.contains(encoder.Opcode(kWide)),
              "unexpected literal opcode from SDK: " + file);
    }
    const auto out = fs::absolute("export-" + abc.stem().string());
    const auto record = Recover(tools, abc, out);
    Require(record.at("source_status") == 0, file + record.dump());
    const auto emitted = out / record.at("source").get<string>();
    tools.Record(abc, out, source, Compare(tools, source, emitted, constructed));
  }
  Require(pending.empty(), "missing RegExp fixtures");
  if (!generate.empty()) fs::copy_file(fixtures / "manifest.json", generate / "manifest.json");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

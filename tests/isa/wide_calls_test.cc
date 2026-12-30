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

// The wide form now recovers a direct super call. Observe construction
// through a replaceable base so argument order and new.target are visible.
void CheckWideSuper(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  Json arguments = Json::array();
  for (unsigned i = 0; i < 300; ++i) arguments.push_back(i);
  for (bool fail : {false, true}) {
    const auto rows = Observe(tools, source, emitted, string("const fail = ") +
        (fail ? "true;" : "false;") + R"js(
for (const {Arrow} of [old, now]) {
  const calls = [], token = {};
  Object.setPrototypeOf(Arrow, function(...args) {
    calls.push([new.target === Arrow, args]);
    if (fail) throw token;
    return token;
  });
  try { rows.push([calls, 'return', new Arrow() === token]); }
  catch (error) { rows.push([calls, 'throw', error === token]); }
}
)js");
    const auto expected = Json::array({Json::array({Json::array({true, arguments})}),
                                       fail ? "throw" : "return", true});
    Require(rows == Json::array({expected, expected}), rows.dump());
  }
}

// The host changes the base constructor to observe identity, multiplicity,
// abrupt completion and the receiver returned by the derived constructor.
void CheckCapturedSuper(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted,
                        unsigned copies) {
  const auto rows = Observe(tools, source, emitted, R"js(
for (const fail of [false, true]) {
  for (const {Arrow} of [old, now]) {
    const calls = [], token = {}, input = {};
    Object.setPrototypeOf(Arrow, function(...args) {
      calls.push([new.target === Arrow, args.length, args.every(x => x === input)]);
      if (fail) throw token;
      return token;
    });
    try { rows.push([Arrow.length, calls, 'return', new Arrow(input) === token]); }
    catch (error) { rows.push([Arrow.length, calls, 'throw', error === token]); }
  }
}
)js");
  Require(rows.size() == 4, "missing captured super observations");
  for (unsigned i = 0; i < rows.size(); ++i) {
    const auto calls = Json::array({Json::array({true, copies, true})});
    Require(rows.at(i) == Json::array({1, calls, i < 2 ? "return" : "throw", true}), rows.dump());
  }
}

void CaptureVariants(const NodeEvidence& tools, const Encoder& encoder, const fs::path& abc) {
  auto invoke = [&](unsigned slot, unsigned count) {
    native_frame::Code code;
    encoder.Add(code, "LDLEXVAR_IMM4_IMM4", {0, slot});
    encoder.Add(code, "STA_V8", {0});
    encoder.Add(code, "LDLEXVAR_IMM4_IMM4", {0, 2});
    encoder.Add(code, "MOV_V4_V4", {1, 0});
    encoder.Add(code, "SUPERCALLARROWRANGE_IMM8_IMM8_V8", {0, count, 2 - count});
    return code.bytes;
  };
  const auto original = Read(abc);
  const auto pattern = invoke(0, 1);
  const auto start = original.find(pattern);
  Require(start != string::npos && original.rfind(pattern) == start, "ambiguous local super invocation");
  for (unsigned slot : {0u, 1u, 2u}) {
    auto bytes = original;
    bytes.replace(start, pattern.size(), invoke(slot, 2));
    const auto checksum = adler32_z(1, reinterpret_cast<const Bytef*>(bytes.data() + 12), bytes.size() - 12);
    for (unsigned i = 0; i < 4; ++i) bytes[8 + i] = static_cast<char>(checksum >> (8 * i));
    const auto name = "capture-" + std::to_string(slot);
    const auto out = fs::absolute(name);
    const auto input = fs::absolute(name + ".abc");
    Write(input, bytes);
    const auto record = Recover(tools, input, out);
    if (slot == 0) {
      Require(record.at("source_status") == 0, record.dump());
      Write("twice.mjs", "export class Arrow extends Object { constructor(x){ super(x,x); } }");
      CheckCapturedSuper(tools, "twice.mjs", out / record.at("source").get<string>(), 2);
    } else {
      // Neither an uninitialized receiver nor the hidden function slot is an argument.
      Require(record.at("source_status") != 0, record.dump());
      const auto& causes = record.at("source_failure").at("causes");
      Require(std::any_of(causes.begin(), causes.end(), [](const Json& cause) {
        return cause.at("domain") == "abcd::source::DerivedProjectionError" && cause.at("value") == 1;
      }), record.dump());
    }
  }
}

constexpr char kCalls[] = R"js(
function calls(m, fail, names) {
  const trace = [], result = [];
  const f = function(...v) {
    trace.push(['call', this === undefined, v]);
    if (fail) throw Error('call');
    return v.length;
  };
  const o = {};
  Object.defineProperty(o,'f',{get() {
    trace.push('get');
    return function(...v) {
      trace.push(['member',this === o,v]);
      if (fail) throw Error('member');
      return v.length;
    };
  }});
  const C = function(...v) {
    trace.push(['new',v]);
    if (fail) throw Error('new');
    this.n = v.length;
  };
  const tag = (s,...v) => {
    trace.push(['tag',[...s],[...s.raw],v]);
    if (fail) throw Error('tag');
    return v.length;
  };
  const args = {direct:[f],member:[o],construct:[C],template:[tag,9]};
  for (const name of names) {
    if (!(name in m)) continue;
    try {
      const r = m[name](...args[name]);
      result.push(name === 'construct' ? r.n : r);
    } catch (e) { result.push([e.name,e.message]); }
  }
  return {trace,result};
}
function effects(m, failure) {
  const trace = [], o = {};
  const saved = function(...v) {
    trace.push(['invoke',this === o,v.length]);
    return v.reduce((a,b) => a+b,0);
  };
  Object.defineProperty(o,'f',{configurable:true,get(){trace.push('lookup');return saved;}});
  const step = i => {
    trace.push(i);
    Object.defineProperty(o,'f',{value(){throw Error('re-read');},configurable:true});
    if (i === failure) throw Error('arg'+i);
    return i;
  };
  let value;
  try { value = m.effects(o,step); } catch (e) { value = [e.name,e.message]; }
  return {trace,value};
}
)js";

size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  RunChecked({tools.node.string(), "--check", emitted.string()});
  const auto shape = Observe(tools, source, emitted, "rows.push(!!old.effects,!!old.Derived);");
  std::ostringstream body;
  body << kCalls << "const names = ['direct','member','construct','template'];\n";
  for (const auto* fail : {"false", "true"}) {
    body << "rows.push([calls(now," << fail << ",names),calls(old," << fail << ",names)]);\n";
  }
  if (shape.at(0).get<bool>()) {
    for (int failure : {-1, 0, 100, 799}) {
      body << "rows.push([effects(now," << failure << "),effects(old," << failure << ")]);\n";
    }
  }
  if (shape.at(1).get<bool>()) {
    body << "const a = new old.Derived(), b = new now.Derived();\n"
         << "rows.push([[...b],[...a],b instanceof now.Derived]);\n";
  }
  const auto rows = Observe(tools, source, emitted, body.str());
  Require(rows.size() == 2u + (shape.at(0) == true ? 4u : 0u) + (shape.at(1) == true ? 1u : 0u),
          "incomplete wide call observations");
  for (const auto& row : rows) Require(row.at(0) == row.at(1), source.string() + row.dump());
  if (shape.at(1) == true) Require(rows.back().at(2) == true, "wrong derived constructor");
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
          "usage: wide_calls_test engine probe scan decode generated_isa.h fixtures node [pinned_compiler pinned_disasm] [--sdk-only | --generate new_directory]");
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
  for (const string mode : {"default", "o0", "o1"}) {
    pending.insert("arrow-refusal-" + mode + ".abc");
    pending.insert("arrow-wide-refusal-" + mode + ".abc");
    for (int count : {200, 201, 256, 300, 400, 800}) {
      for (const auto* name : {"direct", "member", "construct", "template", "effects", "named", "derived"}) {
        pending.insert("calls" + std::to_string(count) + "-" + name + "-" + mode + ".abc");
      }
    }
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto file = entry.at("path").get<string>();
    Require(pending.erase(file) == 1, entry.dump());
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
      continue;
    }
    const auto ops = Probe(tools, abc, nullptr);
    const auto out = fs::absolute("export-" + abc.stem().string());
    const auto record = Recover(tools, abc, out);
    const auto stem = source.stem().string();
    Require(entry.value("complete", true), file);
    if (stem == "arrow-wide-refusal") {
      Require(record.at("source_status") == 0, record.dump());
      const auto emitted = out / record.at("source").get<string>();
      CheckWideSuper(tools, source, emitted);
      tools.Record(abc, out, source, 2, {});
      continue;
    }
    if (stem == "arrow-refusal") {
      Require(record.at("source_status") == 0, record.dump());
      CheckCapturedSuper(tools, source, out / record.at("source").get<string>(), 1);
      if (file == "arrow-refusal-default.abc") CaptureVariants(tools, encoder, abc);
      tools.Record(abc, out, source, 2, {});
      continue;
    }
    const auto count = std::stoi(stem.substr(5, stem.find('-') - 5));
    if (count >= 256 && (stem.ends_with("-direct") || stem.ends_with("-template"))) {
      Require(ops.contains(encoder.Opcode("WIDE_CALLRANGE_PREF_IMM16_V8")), "missing wide call: " + file);
    }
    Require(record.at("source_status") == 0, file + record.dump());
    const auto emitted = out / record.at("source").get<string>();
    tools.Record(abc, out, source, Compare(tools, source, emitted),
                 {"V7: raw/cooked index descriptors and per-site identity"});
  }
  Require(pending.empty(), "missing wide call fixtures");
  if (!generate.empty()) fs::copy_file(fixtures / "manifest.json", generate / "manifest.json");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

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

constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const [old,now] = await Promise.all(process.argv.slice(2).map(load));
const rows = [], ids = new Map();
function id(x) {
  if (!ids.has(x)) ids.set(x, ids.size);
  return ids.get(x);
}
const proto = o => id(Object.getPrototypeOf(o));
const descriptors = o => Reflect.ownKeys(o).map(k => [k,Object.getOwnPropertyDescriptor(o,k)]);
const shape = o => [proto(o),descriptors(o)];
function own(p) {
  const a = old.own(p), b = now.own(p);
  return [shape(a),shape(b),Object.getOwnPropertyDescriptor(b,'__proto__').value];
}
function make(p) {
  const a = old.make(p), b = now.make(p);
  return [shape(a),shape(b),id(p),id(Object.prototype)];
}
function nested(p) {
  const a = old.nested(p), b = now.nested(p);
  return [proto(a),proto(b),id(null),proto(a.inner),proto(b.inner)];
}
function wide(p) {
  const a = old.wide({},p), b = now.wide({},p);
  return [shape(a),shape(b)];
}
function ordered(m,fail) {
  const trace = [], p = {inherited:7};
  const f = n => () => {
    trace.push(n);
    if (n === fail) throw new RangeError(n);
    return n === 'proto' ? p : n;
  };
  try {
    const x = m.ordered(f('first'),f('proto'),f('last'));
    return [trace,Object.getPrototypeOf(x) === p,descriptors(x)];
  } catch (e) { return [trace,e.name,e.message]; }
}
function fresh() {
  const a = now.fresh(), b = now.fresh();
  return [id(a),id(b),proto(a),proto(b),a.inherited];
}
)js";

size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  Require(Read(emitted).find("__proto__:") != string::npos, emitted.string());
  RunChecked({tools.node.string(), "--check", emitted.string()});
  const auto run = [&](const string& body) {
    Write("observe.mjs", kRuntime + body);
    return Json::parse(RunChecked({tools.node.string(), "observe.mjs", source.string(), emitted.string()}));
  };
  const auto exports = run("console.log(JSON.stringify([!!old.own,!!old.make,!!old.ordered]));");
  enum class Check { Pair, Own, Input, Default, Nested, Fresh };
  std::vector<Check> checks;
  std::ostringstream body;
  const auto add = [&](Check check, const string& expr) {
    checks.push_back(check);
    body << "rows.push(" << expr << ");\n";
  };
  if (exports.at(0).get<bool>()) {
    for (const string p : {"null", "{inherited:1}", "Object.create(null)", "false"}) {
      add(Check::Own, "own(" + p + ")");
    }
  } else {
    for (const string p : {"null","undefined","false","3","1n","Symbol.for('proto')","'abc'",
                           "{}","Object.create(null)","()=>4"}) {
      body << "{const p = " << p << ";\n";
      if (exports.at(1).get<bool>()) {
        const bool input = p == "null" || p == "{}" || p == "Object.create(null)" || p == "()=>4";
        add(input ? Check::Input : Check::Default, "make(p)");
        add(Check::Nested, "nested(p)");
      } else {
        add(Check::Pair, "wide(p)");
      }
      body << "}\n";
    }
    if (exports.at(2).get<bool>()) {
      for (const string fail : {"undefined","'first'","'proto'","'last'"}) {
        add(Check::Pair, "[ordered(now," + fail + "),ordered(old," + fail + ")]");
      }
      add(Check::Fresh, "fresh()");
    }
  }
  const auto rows = run(body.str() + "console.log(JSON.stringify(rows,(_,v)=>v===undefined?{missing:true}:v));");
  Require(rows.size() == checks.size(), "incomplete prototype observations");
  for (size_t i = 0; i < checks.size(); ++i) {
    const auto& row = rows.at(i);
    const auto context = source.string() + " case " + std::to_string(i) + ": " + row.dump();
    if (checks[i] == Check::Fresh) {
      Require(row.at(0) != row.at(1) && row.at(2) != row.at(3) && row.at(4) == 9, context);
      continue;
    }
    Require(row.at(0) == row.at(1), context);
    if (checks[i] == Check::Own) Require(row.at(2) == 4, context);
    if (checks[i] == Check::Nested) Require(row.at(0) == row.at(2) && row.at(3) == row.at(4), context);
    if (checks[i] == Check::Input || checks[i] == Check::Default) {
      Require(row.at(1).at(0) == row.at(checks[i] == Check::Input ? 2 : 3), context);
    }
  }
  return rows.size();
}

void Scale(const NodeEvidence& tools, const fs::path& compiler) {
  for (int count : {200, 201, 400, 800}) {
    const auto stem = std::to_string(count);
    const auto source = "scale" + stem + ".js";
    string text = "export function f(p){return [";
    for (int i = 0; i < count; ++i) text += i ? ",{__proto__:p}" : "{__proto__:p}";
    Write(source, text + "];}\n");
    const auto abc = stem + ".abc";
    RunChecked({compiler.string(), "--module", "--merge-abc", "--extension=js",
                "--record-name=isaProtoScale", "--output=" + abc, source});
    const auto out = fs::absolute(stem);
    const auto record = Recover(tools, fs::absolute(abc), out);
    Require(record.at("source_status") == 0, record.dump());
    const auto emitted = out / record.at("source").get<string>();
    RunChecked({tools.node.string(), "--check", emitted.string()});
    Write("scale.mjs", string(kRuntime) + R"js(
const p = {x:1}, x = old.f(p), y = now.f(p);
console.log(JSON.stringify([x.length,y.length,new Set(y).size,id(p),y.map(proto)]));
)js");
    const auto row = Json::parse(RunChecked({tools.node.string(), "scale.mjs", source, emitted.string()}));
    Require(row.at(0) == row.at(1) && row.at(1) == row.at(2) && row.at(1) == count, row.dump());
    for (const auto& prototype : row.at(4)) Require(prototype == row.at(3), "wrong scale prototype: " + stem);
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
  const bool scale = argc > 1 && string(argv[argc - 1]) == "--scale-only";
  const bool sdk_only = argc > 1 && string(argv[argc - 1]) == "--sdk-only";
  if (scale || sdk_only) --argc;
  Require(argc == 8 || argc == 10,
          "usage: object_proto_test engine probe scan decode generated_isa.h fixtures node [pinned_compiler pinned_disasm] [--sdk-only | --scale-only]");
  const auto header = fs::canonical(argv[5]);
  const auto fixtures = fs::canonical(argv[6]);
  const fs::path sdk = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony";
  auto compiler = sdk / "ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc";
  auto scale_compiler = compiler;
  if (const auto* path = std::getenv("ABCD_ES2ABC"); path && *path) scale_compiler = fs::absolute(path);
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
  if (scale) {
    if (!fs::is_regular_file(scale_compiler)) {
      std::cerr << "Missing SDK tool: es2abc for prototype scale records\n";
      return 77;
    }
    Scale(tools, scale_compiler);
    return 0;
  }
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
  std::set<string> pending{"nonprivate-setobjectwithproto_imm8_v8.abc",
                           "nonprivate-setobjectwithproto_imm16_v8.abc"};
  for (const string stem : {"computed_data","proto","wide"}) {
    for (const auto* mode : {"default","o0","o1"}) pending.insert(stem + "-" + mode + ".abc");
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto file = entry.at("path").get<string>();
    Require(pending.erase(file) == 1, file);
    const auto abc = fixtures / file;
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), file);
    const bool constructed = entry.at("origin") == "constructed";
    fs::path source;
    if (constructed) {
      auto module = encoder.Start("DYNAMIC2400", 2);
      auto& child = module.function;
      child.arguments = 5;
      encoder.Add(child, "LDA_V8", {4});
      encoder.Add(child, entry.at("kind").get<string>(), {0, 5});
      encoder.Add(child, "RETURN");
      Require(Read(abc) == native_frame::Layout::Build(module), "constructed ABC mismatch: " + file);
    } else {
      source = fixtures / entry.at("source").get<string>();
      Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
      if (sdk_only) Replay(tools, entry, source, fs::absolute(file));
    }
    if (sdk_only) {
      RunChecked({tools.disassembler.string(), fs::relative(abc).generic_string(), abc.stem().string() + ".pa"});
      continue;
    }
    Probe(tools, abc, entry.at("opcodes"));
    const auto out = fs::absolute("export-" + abc.stem().string());
    const auto record = Recover(tools, abc, out);
    if (entry.value("refused", false)) {
      Require(constructed && record.at("source_status") != 0, record.dump());
      const auto& causes = record.at("source_failure").at("causes");
      const Json literal = {{"domain","abcd::source::LiteralError"},{"value",3}};
      Require(std::find(causes.begin(), causes.end(), literal) != causes.end(), record.dump());
      continue;
    }
    Require(record.at("source_status") == 0, record.dump());
    const auto emitted = out / record.at("source").get<string>();
    tools.Record(abc, out, source, Compare(tools, source, emitted));
  }
  Require(pending.empty(), "missing prototype fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

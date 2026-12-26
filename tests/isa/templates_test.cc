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
import {pathToFileURL} from 'node:url';
const file = p => import(pathToFileURL(p));
const old = await (process.argv[4] === 'files' ? file : load)(process.argv[2]);
const now = await (process.argv[4] === 'data' ? load : file)(process.argv[3]);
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
             const string& body, const string& mode = "data") {
  Write("observe.mjs", kModules + body + "\nconsole.log(JSON.stringify(rows,encode));\n");
  return Json::parse(RunChecked({tools.node.string(), "observe.mjs", source.string(), emitted.string(), mode}));
}

string Specimen(const Encoder& encoder, const string& kind, const string& profile,
                const string& raw = "a", const string& cooked = "a") {
  Require(profile == "DYNAMIC1206" || profile == "DYNAMIC2400", profile);
  module_entry::Module module(encoder);
  module.modern = profile == "DYNAMIC2400";
  module.pool = {raw, cooked, "b", "b"};
  module.exports = {"f"};
  module.entry.Op("DEFINEFUNC_IMM8_ID16_IMM8", {0, 1, 2});
  module.entry.Op("STMODULEVAR_IMM8", {0});
  module.entry.Op("RETURNUNDEFINED");
  auto& f = module.Function("f", 5);
  f.arguments = 5;
  for (unsigned array : {0u, 1u}) {
    f.Op("CREATEEMPTYARRAY_IMM8", {array});
    f.Op("STA_V8", {array});
  }
  for (unsigned i : {0u, 1u}) {
    for (unsigned array : {0u, 1u}) {
      f.Op("LDA_STR_ID16", {2 + 2 * i + array});
      f.Op("STOWNBYINDEX_IMM8_V8_IMM16", {2, array, i});
    }
  }
  f.Op("CREATEEMPTYARRAY_IMM8", {3});
  f.Op("STA_V8", {2});
  for (unsigned array : {0u, 1u}) {
    f.Op("LDA_V8", {array});
    f.Op("STOWNBYINDEX_IMM8_V8_IMM16", {4 + array, 2, array});
  }
  f.Op("LDA_V8", {2});
  f.Op(kind, {kind.ends_with("IMM16") ? 300u : 6u});
  f.Op("STA_V8", {3});
  f.Op("LDA_V8", {8});
  f.Op("CALLARGS2_IMM8_V8_V8", {7, 3, 9});
  f.Op("RETURN");
  return module_entry::Layout::Build(module);
}

void Refusals(const NodeEvidence& tools, const Encoder& encoder) {
  int index = 0;
  for (const auto& [raw, cooked] : std::vector<std::pair<string, string>>{
           {"a","z"}, {"`","`"}, {"${x}","${x}"}, {"\\xG","x"}}) {
    const auto out = fs::absolute("refusal-" + std::to_string(index++));
    const auto abc = out.string() + ".abc";
    Write(abc, Specimen(encoder, "GETTEMPLATEOBJECT_IMM8", "DYNAMIC2400", raw, cooked));
    const auto record = Recover(tools, abc, out);
    Require(record.at("source_status") != 0, abc + record.dump());
  }
}

constexpr char kTags[] = R"js(
function snapshot(s,values) {
  return {cooked:[...s],raw:[...s.raw],values,frozen:Object.isFrozen(s),rawFrozen:Object.isFrozen(s.raw)};
}
function tagged(m, invoke, value) {
  const trace = [];
  const tag = function(s,...v) {
    trace.push(['tag',snapshot(s,v),this === undefined]);
    return trace.length;
  };
  return {trace,result:invoke(m,tag,value)};
}
function member(m, name, failure) {
  const trace = [], object = {id:1};
  const saved = function(s,...v) {
    trace.push(['tag',this === object,snapshot(s,v)]);
    if (failure === 'tag') throw Error('tag');
    return 'ok';
  };
  Object.defineProperty(object,'tag',{configurable:true,get() {
    trace.push('lookup');
    if (failure === 'lookup') throw Error('lookup');
    return saved;
  }});
  const step = n => {
    trace.push(['step',n]);
    Object.defineProperty(object,'tag',{value(){throw Error('callee re-read');},configurable:true});
    if (failure === (n === 1 ? 'first' : 'second')) throw Error('step'+n);
    return n;
  };
  let result;
  try { result = m[name](object,name === 'effects' ? step : 3); }
  catch (e) { result = [e.name,e.message]; }
  return {trace,result};
}
function throwing(m, fail) {
  const trace = [];
  const step = () => {
    trace.push('step');
    if (fail === 'substitution') throw Error('step');
    return 4;
  };
  const tag = (s,...v) => {
    trace.push(snapshot(s,v));
    if (fail === 'tag') throw Error('tag');
    return 8;
  };
  let result;
  try { result = m.thrown(tag,step); } catch (e) { result = [e.name,e.message]; }
  return {trace,result};
}
function wide(m) {
  const trace = [];
  const object = new Proxy({},{get(t,k){trace.push(k);return 1;}});
  return {trace,result:m.wide(object,(s,...v)=>snapshot(s,v),8)};
}
)js";

size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  RunChecked({tools.node.string(), "--check", emitted.string()});
  const auto names = Observe(tools, source, emitted, "rows.push(...Object.keys(old));").get<std::set<string>>();
  std::ostringstream body;
  body << kTags;
  Strings labels;
  const auto add = [&](const string& fn, const string& args) {
    labels.push_back(fn + "(" + args + ")");
    body << "{const args=[" << args << "]; rows.push([" << fn << "(now,...args),"
         << fn << "(old,...args)]);}\n";
  };
  for (const string value : {"undefined","null","0","-0","NaN","1n","'x'",R"js('`${\\\n')js","{p:1}"}) {
    for (const string name : {"plain","escapes","invalid","line","raw","nested","f"}) {
      if (!names.contains(name)) continue;
      const string args = name == "plain" ? "tag,x,7" : name == "raw" ? "x" :
                          name == "nested" ? "tag,tag,x" : "tag,x";
      add("tagged", "(m,tag,x)=>m." + name + "(" + args + ")," + value);
    }
  }
  for (const string name : {"member","effects"}) {
    if (!names.contains(name)) continue;
    for (const auto* fail : {"none","lookup","first","second","tag"}) {
      add("member", "'" + name + "','" + fail + "'");
    }
  }
  if (names.contains("thrown")) {
    for (const auto* fail : {"'none'","'substitution'","'tag'"}) add("throwing", fail);
  }
  if (names.contains("wide")) add("wide", "");
  const auto rows = Observe(tools, source, emitted, body.str());
  Require(!rows.empty() && rows.size() == labels.size(), "missing tag observations");
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    Require(pair.at(0) == pair.at(1), labels[i] + pair.dump());
  }
  return rows.size();
}

fs::path Compile(const NodeEvidence& tools, const fs::path& compiler, const string& source,
                 const string& stem, const Strings& options, bool transport = false) {
  const auto abc = stem + ".abc";
  Strings command{compiler.string(), "--module", "--merge-abc", "--extension=js"};
  if (!transport) {
    command.push_back("--record-name=isaTemplates");
    command.push_back("--source-file=" + source);
  }
  command.insert(command.end(), options.begin(), options.end());
  command.push_back("--output=" + abc);
  command.push_back(source);
  RunChecked(command);
  const auto out = fs::absolute(stem);
  const auto record = Recover(tools, fs::absolute(abc), out);
  Require(record.at("source_status") == 0, stem + record.dump());
  return out / record.at("source").get<string>();
}

void Legacy(const NodeEvidence& tools, const fs::path& compiler) {
  Write("legacy.js", R"js(export function run(tag, n) { return tag`start\t${n}end`; })js");
  for (int api : {9,10,11}) {
    for (int level : {0,1,2}) {
      const auto stem = "tag" + std::to_string(api) + "-" + std::to_string(level);
      const auto emitted = Compile(tools, compiler, "legacy.js", stem,
          {"--target-api-version=" + std::to_string(api), "--opt-level=" + std::to_string(level)});
      const auto rows = Observe(tools, "legacy.js", emitted, R"js(
const tag = (parts,n) => [[...parts],[...parts.raw],n,Object.isFrozen(parts)];
rows.push(old.run(tag,7),now.run(tag,7));
)js");
      Require(rows.at(0) == rows.at(1), stem + rows.dump());
    }
  }
}

void Scale(const NodeEvidence& tools, const fs::path& compiler) {
  for (int count : {200,201,400,800}) {
    const auto stem = "s" + std::to_string(count);
    const auto source = stem + ".js";
    string text = "export function f(tag,x){";
    for (int i = 0; i < count; ++i) text += "tag`a${x}b`;";
    Write(source, text + "return tag`" + string(count, 'a') + "${x}q`;}\n");
    const auto emitted = Compile(tools, compiler, source, stem, {});
    RunChecked({tools.node.string(), "--check", emitted.string()});
    const auto rows = Observe(tools, source, emitted, R"js(
function run(m) {
  const trace = [];
  const tag = (s,...v) => {
    const q = [[...s],[...s.raw],v];
    trace.push(q);
    return q;
  };
  return [m.f(tag,9),trace];
}
rows.push(run(old),run(now));
)js", "mixed");
    Require(rows.at(0) == rows.at(1), "template scale mismatch: " + stem);
  }
}

void Transports(const NodeEvidence& tools, const fs::path& compiler) {
  Write("tags.mjs", R"js(
     export async function direct(o, tag, x) { return tag`a\n${x}b`; }
     export async function nested(o, tag, x) { return o.accept('v' + tag`a${x}`); }
     export function inArray(o, tag, x) { return [x, tag`leaf`]; }
     export function memberArray(o, tag, x) { return [x, o.accept`left${x}right`]; }
     export function sync(o, tag, x) { return o.accept(tag`a${x}b`); }
   )js");
  std::ostringstream body;
  body << R"js(
async function trace(run,fault) {
  const events = [];
  const step = name => { events.push(name); if (fault === name) throw name; };
  const receiver = {get accept() {
    step('get');
    return function(value) {
      step('call');
      return [this === receiver,value];
    };
  }};
  function tag(parts,value) {
    step('tag');
    events.push([...parts],[...parts.raw],value);
    Object.defineProperty(receiver,'accept',{value(){throw 'second lookup';}});
    return value;
  }
  try { return [events,await run(receiver,tag,7)]; }
  catch (error) { return [events,error]; }
}
)js";
  Strings labels;
  for (const string name : {"direct","nested","sync","inArray","memberArray"}) {
    for (const auto* fault : {"none","get","tag","call"}) {
      labels.push_back(name + "/" + fault);
      body << "rows.push([await trace(now." << name << ",'" << fault << "'),"
           << "await trace(old." << name << ",'" << fault << "')]);\n";
    }
  }
  for (int level : {0,1,2}) {
    const auto stem = "tags-" + std::to_string(level);
    const auto emitted = Compile(tools, compiler, "tags.mjs", stem,
        {"--target-api-version=18", "--opt-level=" + std::to_string(level)}, true);
    const auto rows = Observe(tools, "tags.mjs", emitted, body.str(), "files");
    Require(rows.size() == labels.size(), "missing transport observations");
    for (size_t i = 0; i < rows.size(); ++i) {
      const auto& pair = rows.at(i);
      Require(pair.at(0) == pair.at(1), stem + "/" + labels[i] + pair.dump());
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
  const bool compiler_only = argc > 1 && string(argv[argc - 1]) == "--compiler-only";
  if (compiler_only) --argc;
  fs::path generate;
  if (argc >= 10 && string(argv[argc - 2]) == "--generate") {
    generate = fs::absolute(argv[argc - 1]);
    argc -= 2;
  }
  const bool sdk_only = !generate.empty() || (argc > 1 && string(argv[argc - 1]) == "--sdk-only");
  if (sdk_only && generate.empty()) --argc;
  Require(argc == 8 || argc == 10,
          "usage: templates_test engine probe scan decode generated_isa.h fixtures node [pinned_compiler pinned_disasm] [--compiler-only | --sdk-only | --generate new_directory]");
  const auto header = fs::canonical(argv[5]);
  const auto fixtures = fs::canonical(argv[6]);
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
      fs::canonical(argv[7]), Pinned("ABCD_PINNED_ES2ABC", argc == 10 ? argv[8] : nullptr, compiler),
      Pinned("ABCD_PINNED_DISASM", argc == 10 ? argv[9] : nullptr, disassembler)};
  cli_fixture::Workspace workspace;
  if (compiler_only) {
    if (!fs::is_regular_file(local)) {
      std::cerr << "Missing SDK tool: es2abc for template input compilation\n";
      return 77;
    }
    Legacy(tools, local);
    Scale(tools, local);
    Transports(tools, local);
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
  if (!generate.empty()) Require(fs::create_directories(generate), "expected new output directory");
  if (!sdk_only) Refusals(tools, encoder);
  std::set<string> pending;
  for (const string stem : {"templates", "wide"}) {
    for (const auto* mode : {"default", "o0", "o1"}) pending.insert(stem + "-" + mode + ".abc");
  }
  for (const string kind : {"gettemplateobject_imm8", "gettemplateobject_imm16"}) {
    for (const auto* profile : {"dynamic1206", "dynamic2400"}) pending.insert(kind + "-" + profile + ".abc");
  }
  const auto small = encoder.Opcode("GETTEMPLATEOBJECT_IMM8");
  const auto wide = encoder.Opcode("GETTEMPLATEOBJECT_IMM16");
  for (const auto& entry : registry.at("fixtures")) {
    const auto file = entry.at("path").get<string>();
    Require(pending.erase(file) == 1, entry.dump());
    const auto abc = fixtures / file;
    const auto source = fixtures / entry.at("source").get<string>();
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), file);
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    if (entry.at("origin") == "constructed") {
      const auto bytes = Specimen(encoder, entry.at("kind").get<string>(), entry.at("profile").get<string>());
      Require(Read(abc) == bytes, "constructed template mismatch: " + file);
      if (!generate.empty()) Write(generate / file, bytes);
    } else if (sdk_only) {
      Replay(tools, entry, source, (generate.empty() ? fs::current_path() : generate) / file);
    }
    if (sdk_only) {
      if (!generate.empty()) {
        fs::copy_file(source, generate / source.filename(), fs::copy_options::skip_existing);
        Require(Probe(tools, generate / file, nullptr) == entry.at("opcodes").get<std::set<unsigned>>(), file);
        continue;
      }
      RunChecked({tools.disassembler.string(), fs::relative(abc).generic_string(), abc.stem().string() + ".pa"});
      continue;
    }
    const auto ops = Probe(tools, abc, nullptr);
    Require(ops.contains(small) || ops.contains(wide), "missing template instruction: " + file);
    if (file.starts_with("wide-")) Require(ops.contains(wide), "missing wide template: " + file);
    const auto out = fs::absolute("export-" + abc.stem().string());
    const auto record = Recover(tools, abc, out);
    Require(record.at("source_status") == 0, file + record.dump());
    const auto emitted = out / record.at("source").get<string>();
    tools.Record(abc, out, source, Compare(tools, source, emitted),
                 {"V7: raw/cooked indexed descriptor enumerability",
                  "V7: template identity caching across repeated evaluations"});
  }
  Require(pending.empty(), "missing template fixtures");
  if (!generate.empty()) fs::copy_file(fixtures / "manifest.json", generate / "manifest.json");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

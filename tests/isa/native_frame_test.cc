// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "native_frame_abc.h"
#include "node_evidence.h"

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>
#include <set>
#include <sstream>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using native_frame::Encoder;
using native_frame::Layout;
using std::string;
using Strings = std::vector<string>;

void Write(const fs::path& path, const string& contents) {
  std::ofstream out(path, std::ios::binary);
  out << contents;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

const string kCatchObserver = R"js(
import {pathToFileURL} from 'node:url';
const {f} = await import(pathToFileURL(process.argv[1]));
const token = {};
let reads = 0;
const success = {get p() { ++reads; return token; }};
const failure = {get p() { ++reads; throw token; }};
const describe = x => x === token ? 'token' : x === failure ? 'failure' :
  x === undefined ? 'undefined' : x === null ? 'null' : 'other';
console.log(JSON.stringify([describe(f(success)), describe(f(failure)), describe(f(null)), reads]));
)js";

// Keep object identity and exceptions in the JS realm. C++ checks every
// observation and constructs the negative program independently.
const string kObserver = R"js(
import {readFileSync} from 'node:fs';
const [original, emitted, kind, mutant] = process.argv.slice(1);
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const a = await load(original), b = await load(emitted);
let result;
if (kind === 'LDNEWTARGET' || kind === 'sdk') {
  const name = kind === 'sdk' ? 'target' : 'f';
  function Other() {}
  const observations = [a,b].map(ns => {
    const f = ns[name];
    return [f() === undefined, new f() === f, Reflect.construct(f, [], Other) === Other];
  });
  if (kind === 'sdk') observations.push([new a.A().target === a.A, new b.A().target === b.A]);
  const m = await load(mutant);
  result = {observations, mutant: new m[name]() === m[name]};
} else if (kind === 'LDTHIS') {
  result = [undefined, null, 0, 1, 'x', false, {}, () => 1].map(receiver =>
    [a,b].map(ns => Object.is(Reflect.apply(ns.f, receiver, []), receiver)));
} else if (kind === 'LDFUNCTION') {
  result = [a.f() === a.f, b.f() === b.f, Reflect.apply(b.f, {}, []) === b.f];
} else if (kind.includes('THISBY')) {
  const write = kind.startsWith('ST'), keyed = kind.includes('BYVALUE');
  const observe = f => {
    const trace = [];
    const key = {toString() { trace.push('key'); return 'p'; }};
    const args = keyed ? [key] : [];
    const receiver = {
      get p() { trace.push(['get', this === receiver]); return 7; },
      set p(v) { trace.push(['set', this === receiver, v]); }
    };
    const value = Reflect.apply(f, receiver, args);
    const err = new RangeError('property'), keyError = new SyntaxError('key');
    const call = (target, actual = args) => {
      try { Reflect.apply(f, target, actual); return 'returned'; }
      catch (e) {
        return e === err ? 'property' : e === keyError ? 'key' : e instanceof TypeError ? 'TypeError' : 'other';
      }
    };
    const errors = [call(null), call(undefined), call({get p() { throw err; }, set p(v) { throw err; }})];
    if (write) errors.push(call(Object.freeze({p:2})), call(1));
    if (keyed) errors.push(call({}, [{[Symbol.toPrimitive]() { throw keyError; }}]));
    return {trace, errors, sameReceiver:value === receiver, value:write ? null : value};
  };
  const first = observe(a.f), second = observe(b.f), m = await load(mutant);
  let changed;
  try { changed = observe(m.f); } catch (e) { changed = {threw:true}; }
  result = {first, second, changed};
} else if (kind.includes('STOWNBY') || kind === 'CREATEITERRESULTOBJ_V8_V8') {
  const array = kind.startsWith('WIDE_STOWNBY');
  const observe = f => {
    const x = f(), y = f();
    const descriptors = Object.keys(x).map(k => [k, Object.getOwnPropertyDescriptor(x,k)]);
    return {value:x, distinct:x !== y, descriptors,
      plain:Object.getPrototypeOf(x) === (array ? Array.prototype : Object.prototype),
      symbols:Object.getOwnPropertySymbols(x).filter(k => Object.prototype.propertyIsEnumerable.call(x,k)).length};
  };
  const first = observe(a.f), second = observe(b.f);
  let writes = 0;
  if (kind !== 'CREATEITERRESULTOBJ_V8_V8') {
    const proto = array ? Array.prototype : Object.prototype, key = array ? '0' : 'p';
    const saved = Object.getOwnPropertyDescriptor(proto,key);
    Object.defineProperty(proto,key,{set(v){ ++writes; }, configurable:true});
    try { a.f(); b.f(); } finally {
      if (saved) Object.defineProperty(proto,key,saved); else delete proto[key];
    }
  }
  result = {first, second, writes};
} else if (kind === 'WIDE_COPYRESTARGS_PREF_IMM16') {
  const values = [[],[1],[1,2],[null,3,4]].map(xs => [a,b].map(ns => {
    const rest = ns.f(...xs);
    return {rest, plain:Array.isArray(rest) && Object.getPrototypeOf(rest) === Array.prototype,
      keys:Reflect.ownKeys(rest).filter(k => Object.prototype.propertyIsEnumerable.call(rest,k)).map(String)};
  }));
  result = {values, distinct:b.f(1) !== b.f(1)};
} else if (kind === 'THROW_UNDEFINEDIFHOLE_PREF_V8_V8') {
  result = [a.f(), b.f()];
}
console.log(JSON.stringify(result));
)js";

bool PropertyResult(const Json& result, bool write, bool keyed) {
  Strings errors{"TypeError", "TypeError", "property"};
  if (write) errors.insert(errors.end(), {"TypeError", "TypeError"});
  if (keyed) errors.push_back("key");
  return (write ? result.value("sameReceiver", false) : result.contains("value") && result.at("value") == 7) &&
         result.at("errors") == Json(errors);
}

void CheckObject(const Json& observation, const Json& expected) {
  Require(observation.at("distinct") == true && observation.at("plain") == true &&
          observation.at("symbols") == 0 && observation.at("value") == expected, observation.dump());
  Json descriptors = Json::object();
  for (const auto& pair : observation.at("descriptors")) descriptors[pair.at(0).get<string>()] = pair.at(1);
  Require(descriptors.size() == expected.size(), observation.dump());
  for (const auto& [key, value] : expected.items()) {
    const Json descriptor{{"value", value}, {"writable", true}, {"enumerable", true}, {"configurable", true}};
    Require(descriptors.at(key) == descriptor, observation.dump());
  }
}

size_t Compare(const string& node, const fs::path& original, const fs::path& emitted, const string& kind) {
  const bool target = kind == "sdk" || kind == "LDNEWTARGET";
  const bool property = kind.find("THISBY") != string::npos;
  const bool keyed = kind.find("BYVALUE") != string::npos;
  Strings command{node, "--input-type=module", "-e", kObserver, original.string(), emitted.string(), kind};
  if (target || property) {
    const auto text = Read(emitted);
    const auto changed = target ? std::regex_replace(text, std::regex(R"(new\.target)"), "undefined") :
        std::regex_replace(text, std::regex(keyed ? R"(this\[[^\]]+\])" : R"(this\.p)"),
                           "this.q", std::regex_constants::format_first_only);
    Require(changed != text, "missing mutation site in " + emitted.string());
    Write("mutant.mjs", changed);
    command.push_back("mutant.mjs");
  }
  const auto result = Json::parse(RunChecked(command));
  const auto context = kind + ": " + result.dump();
  const auto pair = Json::array({true, true});
  const auto triple = Json::array({true, true, true});
  if (target) {
    auto expected = Json::array({triple, triple});
    if (kind == "sdk") expected.push_back(pair);
    Require(result.at("observations") == expected && result.at("mutant") == false, context);
    return kind == "sdk" ? 8 : 6;
  }
  if (kind == "LDTHIS") {
    Require(result.size() == 8, context);
    for (const auto& row : result) Require(row == pair, context);
    return 8;
  }
  if (kind == "LDFUNCTION") {
    Require(result == triple, context);
    return 3;
  }
  if (property) {
    const bool write = kind.starts_with("ST");
    Require(PropertyResult(result.at("first"), write, keyed) &&
            PropertyResult(result.at("second"), write, keyed) &&
            result.at("first").at("trace") == result.at("second").at("trace") &&
            !PropertyResult(result.at("changed"), write, keyed), context);
    return write ? 10 : 8;
  }
  const bool array = kind.starts_with("WIDE_STOWNBY");
  const bool iterator = kind == "CREATEITERRESULTOBJ_V8_V8";
  if (array || iterator || kind.starts_with("STOWNBY")) {
    const Json expected = array ? Json::array({1}) : iterator ? Json{{"value", 7}, {"done", true}} : Json{{"p", 1}};
    for (const auto* side : {"first", "second"}) CheckObject(result.at(side), expected);
    Require(result.at("writes") == 0, context);
    return iterator ? 6 : 7;
  }
  if (kind == "WIDE_COPYRESTARGS_PREF_IMM16") {
    const auto expected = Json::array({Json::array(), Json::array(), Json::array({2}), Json::array({3, 4})});
    const auto& values = result.at("values");
    Require(values.size() == expected.size() && result.at("distinct") == true, context);
    for (size_t i = 0; i < expected.size(); ++i) {
      Strings keys;
      for (size_t j = 0; j < expected.at(i).size(); ++j) keys.push_back(std::to_string(j));
      Require(values.at(i).size() == 2, context);
      for (const auto& value : values.at(i))
        Require(value.at("plain") == true && value.at("rest") == expected.at(i) &&
                value.at("keys") == Json(keys), context);
    }
    return 5;
  }
  Require(kind == "THROW_UNDEFINEDIFHOLE_PREF_V8_V8" && result == Json::array({1, 1}), context);
  return 2;
}

Json Record(const fs::path& directory, bool unique = false) {
  const auto manifest = Json::parse(Read(directory / "manifest.json"));
  Json selected;
  for (const auto& row : manifest.at("records")) {
    if (row.at("source_status") == 2) continue;
    Require(selected.is_null(), "multiple active records: " + directory.string());
    selected = row;
    if (!unique) break;
  }
  Require(!selected.is_null(), "no active record: " + directory.string());
  return selected;
}

struct Suite {
  const Encoder& encoder;
  const isa_oracle::NodeEvidence& tools;
  fs::path fixtures, scan, decode;

  void CheckHandlers() const {
    for (const string profile : {"DYNAMIC1202", "DYNAMIC1301", "DYNAMIC2400"}) {
      for (bool copied : {false, true}) {
        for (bool initialized : {false, true}) {
          const auto name = profile + (copied ? "-True" : "-False") + (initialized ? "-True" : "-False");
          const auto abc = fs::absolute(name + ".abc");
          const auto out = fs::absolute(name);
          Write(abc, Layout::Build(encoder.CatchLocal(profile, copied, initialized)));
          RunChecked({tools.engine.string(), "d", abc.string(), "-o", out.string(),
                      "--workers", "8", "--debug-artifacts"});
          const auto row = Record(out, true);
          Require(row.at("source_status") == 0, name + ": " + row.dump());
          const auto emitted = out / row.at("source").get<string>();
          const auto result = Json::parse(RunChecked({tools.node.string(), "--input-type=module", "-e",
                                                      kCatchObserver, emitted.string()}));
          const auto expected = Json::array({"token", initialized ? "failure" : "undefined",
                                              initialized ? "null" : "undefined", 2});
          Require(result == expected, name + ": " + result.dump());
        }
      }
    }
  }

  Json Recover(const fs::path& abc, const fs::path& out) const {
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source",
                "--language-source", "--debug-artifacts"});
    return Record(out);
  }

  void CheckRefusals() const {
    for (const string kind : {"LDNEWTARGET", "LDTHISBYNAME_IMM8_ID16", "STTHISBYNAME_IMM8_ID16"}) {
      auto module = encoder.Specimen(kind, "DYNAMIC1206");
      module.arrow = true;
      const auto abc = fs::absolute(kind + ".abc");
      Write(abc, Layout::Build(module));
      const auto row = Recover(abc, fs::absolute(kind));
      Require(row.at("source_status") != 0 &&
              (!row.value("source_failure", Json(nullptr)).empty() ||
               !row.value("source_omitted_members", Json(nullptr)).empty()), row.dump());
    }
  }

  void CheckScaleAndDecode() const {
    const auto opcode = encoder.Opcode("LDNEWTARGET");
    for (size_t count : {200, 201, 400, 800}) {
      const auto module = encoder.Specimen("LDNEWTARGET", "DYNAMIC1206", count);
      const auto expected = Layout::Build(module);
      size_t low = 0, high = 1024 * 1024;
      while (low < high) {
        const auto mid = (low + high) / 2;
        try {
          Layout::Build(module, mid);
          high = mid;
        } catch (const std::length_error&) {
          low = mid + 1;
        }
      }
      Require(low > 0 && Layout::Build(module, low) == expected, "wrong builder boundary");
      try {
        Layout::Build(module, low - 1);
        throw std::runtime_error("builder accepted one byte below minimum");
      } catch (const std::length_error&) {
      }
      Write("scale.abc", expected);
      std::istringstream lines(RunChecked({tools.probe.string(), fs::absolute("scale.abc").string()}));
      size_t hits = 0;
      for (string line; std::getline(lines, line);) {
        const auto row = Json::parse(line);
        if (row.at("type") != "instruction" || row.at("encoding").at("opcode") != opcode) continue;
        ++hits;
        Require(row.at("lift").at("status") == "ok", row.dump());
      }
      Require(hits == count, "wrong new.target instruction count: " + std::to_string(hits));
    }
    const auto index = fs::absolute("index.json").string();
    RunChecked({scan.string(), index, "frame", fixtures.string()});
    const auto result = Json::parse(RunChecked({decode.string(), index, "frame", fixtures.string()}));
    Require(result.at("failed") == 0 && result.at("failed_methods") == 0, result.dump());
  }

  void Replay(const Json& entry, const fs::path& source, const fs::path& output) const {
    // Reproduce the recorded relative input name without writing to the checkout.
    auto command = entry.at("command").get<Strings>();
    Require(command.size() >= 3, "missing SDK command");
    command.front() = tools.compiler.string();
    const auto input = fs::path("tests/fixtures/isa/native_frame") / source.filename();
    Require(command.back() == input.generic_string(), "unexpected SDK source: " + command.back());
    fs::create_directories(input.parent_path());
    fs::copy_file(source, input, fs::copy_options::overwrite_existing);
    command.back() = fs::relative(input).generic_string();
    size_t outputs = 0;
    for (auto& arg : command) {
      if (!arg.starts_with("--output=")) continue;
      ++outputs;
      arg = "--output=" + fs::relative(output).generic_string();
    }
    Require(outputs == 1, "expected one output in recorded SDK command");
    RunChecked(command);
    Require(FileDigest(output) == entry.at("sha256").get<string>(), "SDK replay mismatch: " + output.string());
  }

  bool CheckOracles(bool sdk_only, const fs::path& generate) const {
    const auto data = Json::parse(Read(fixtures / "manifest.json"));
    const bool available = fs::is_regular_file(tools.compiler) && fs::is_regular_file(tools.disassembler);
    if (sdk_only && !available) return false;
    if (sdk_only || (!tools.destination.empty() && available)) {
      Require(FileDigest(tools.compiler) == data.at("compiler_sha256").get<string>(), "pinned compiler mismatch");
      Require(FileDigest(tools.disassembler) == data.at("disassembler_sha256").get<string>(),
              "pinned disassembler mismatch");
    }
    if (!generate.empty())
      Require(fs::create_directories(generate), "expected a new output directory");
    size_t index = 0;
    size_t cases = 0;
    std::set<std::pair<string, string>> constructed;
    for (const auto& entry : data.at("fixtures")) {
      const auto abc = fixtures / entry.at("path").get<string>();
      const auto source = fixtures / entry.at("source").get<string>();
      const auto kind = entry.at("kind").get<string>();
      const auto output = generate.empty() ? abc : generate / abc.filename();
      Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
      if (entry.at("origin") == "constructed") {
        const auto profile = entry.at("profile").get<string>();
        Require(constructed.emplace(kind, profile).second, "duplicate constructed fixture");
        const auto bytes = Layout::Build(encoder.Specimen(kind, profile));
        if (!generate.empty()) Write(output, bytes);
        else Require(Read(abc) == bytes, "constructed ABC mismatch: " + abc.string());
      } else {
        Require(entry.at("origin") == "es2abc" && kind == "sdk", entry.dump());
        if (sdk_only) Replay(entry, source, generate.empty() ? fs::absolute(abc.filename()) : output);
      }
      Require(FileDigest(output) == entry.at("sha256").get<string>(), output.string());
      if (!generate.empty()) {
        fs::copy_file(source, generate / source.filename(), fs::copy_options::skip_existing);
        continue;
      }
      if (sdk_only) {
        const auto listing = fs::absolute(abc.stem().string() + ".pa");
        RunChecked({tools.disassembler.string(), fs::relative(abc).generic_string(),
                    fs::relative(listing).generic_string()});
        continue;
      }
      const auto out = fs::absolute("export-" + std::to_string(index++));
      const auto row = Recover(abc, out);
      Require(row.at("source_status") == 0, abc.string() + ": " + row.dump());
      const auto emitted = out / row.at("source").get<string>();
      RunChecked({tools.node.string(), "--check", emitted.string()});
      const auto executed = Compare(tools.node.string(), source, emitted, kind);
      Strings exclusions;
      if (kind == "LDNEWTARGET")
        exclusions.push_back("LDNEWTARGET: interpreter fatal/no-op behavior excluded by V7; source follows AOT");
      tools.Record(abc, out, source, executed, exclusions);
      cases += executed;
    }
    Require(constructed.size() == 30 && data.at("fixtures").size() == 33, "incomplete frame fixture set");
    if (!generate.empty()) fs::copy_file(fixtures / "manifest.json", generate / "manifest.json");
    if (!sdk_only) std::cout << index << " native frame fixtures, " << cases << " observations\n";
    return true;
  }
};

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
          "usage: native_frame_test engine probe scan decode generated_isa.h fixtures node [pinned_compiler pinned_disasm] [--sdk-only | --generate new_directory]");
  const auto header = fs::canonical(argv[5]);
  const auto fixtures = fs::canonical(argv[6]);
  const auto scan = fs::canonical(argv[3]);
  const auto decode = fs::canonical(argv[4]);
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
  const Suite suite{encoder, tools, fixtures, scan, decode};
  if (!sdk_only) {
    suite.CheckHandlers();
    suite.CheckRefusals();
    suite.CheckScaleAndDecode();
  }
  if (!suite.CheckOracles(sdk_only, generate)) {
    std::cerr << "Missing SDK tool: pinned es2abc or ark_disasm\n";
    return 77;
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

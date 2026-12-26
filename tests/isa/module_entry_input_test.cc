// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "module_entry_input_abc.h"
#include "module_entry_input_runtime.h"

#include "cli_fixture.h"
#include "coverage_matrix.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace module_entry {
namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using isa_oracle::Json;
using Strings = std::vector<string>;

void Write(const fs::path& path, const string& text) {
  std::ofstream stream(path, std::ios::binary);
  stream << text;
  stream.close();
  Require(stream.good(), "cannot write " + path.string());
}

bool Contains(const string& source, const string& text) {
  return source.find(text) != string::npos;
}

bool Once(const string& source, const string& text) {
  const auto pos = source.find(text);
  return pos != string::npos && source.find(text, pos + text.size()) == string::npos;
}

void Replace(string& source, const string& text, const string& replacement) {
  size_t pos = 0;
  while ((pos = source.find(text, pos)) != string::npos) {
    source.replace(pos, text.size(), replacement);
    pos += replacement.size();
  }
}

void SaveModel(string source) {
  // A local binding models the Ark write-only sink, not the storage policy.
  Replace(source, "declare var ", "var ");
  Replace(source, ": unknown;", ";");
  Write("model.mjs", source);
}

void CheckAliasError(const Json& record) {
  const auto& causes = record.at("source_failure").at("causes");
  const Json error{{"domain", "abcd::source::ModuleAliasError"}, {"value", 5}};
  Require(std::find(causes.begin(), causes.end(), error) != causes.end(), record.dump());
}

struct Exported {
  fs::path directory;
  Json record;

  fs::path Path(const string& key = "source") const { return directory / record.at(key).get<string>(); }
  void NoBinding() const {
    Require(!record.contains("host_module_entry_binding"), directory.string() + ": " + record.dump());
  }
};

void Observe(Body& code, unsigned slot, unsigned argument = 0) {
  code.Op("TRYLDGLOBALBYNAME_IMM8_ID16", {0, slot});
  code.Op("CALLARG1_IMM8_V8", {1, argument});
}

void Self(Body& code, bool copied) {
  if (copied) {
    code.Op("MOV_V8_V8", {0, 1});
  } else {
    code.Op("LDFUNCTION");
    code.Op("STA_V8", {0});
  }
}

Module Entry(const Encoder& encoder, bool copied, bool modern, const string& callee, bool script = false) {
  Module module(encoder, 3);
  module.modern = modern;
  module.script = script;
  module.pool = {callee};
  auto& code = module.entry;
  if (copied) {
    code.Op("MOV_V8_V8", {2, code.registers});
    code.Resume(code.Branch("JMP_IMM8"));
    code.Op("LDA_V8", {2});
    code.Op("STA_V8", {1});
  } else {
    Self(code, false);
  }
  Observe(code, 1, copied ? 1 : 0);
  if (!script) {
    module.exports = {"first", "second"};
    code.Op("STMODULEVAR_IMM8", {0});
    Observe(code, 1, copied ? 1 : 0);
    code.Op("STMODULEVAR_IMM8", {1});
  }
  code.Op("RETURNUNDEFINED");
  return module;
}

struct Suite {
  const Encoder& encoder;
  string engine, node;

  Exported Export(const Module& module, const string& label, std::optional<int> exit_code,
                  std::optional<int> status) const {
    const auto abc = fs::absolute(label + ".abc");
    const auto out = fs::absolute(label);
    Write(abc, Layout::Build(module));
    const auto run = cli_fixture::RunCombined({engine, "d", abc.string(), "-o", out.string(),
                                              "--workers", "8", "--debug-artifacts", "--require-complete"});
    if (exit_code) Require(run.status == *exit_code, label + " exit " + std::to_string(run.status) + run.output);
    const auto manifest = Json::parse(Read(out / "manifest.json"));
    const auto& rows = manifest.at("records");
    Require(rows.is_array() && rows.size() == 1, label + ": expected exactly one record");
    const auto& record = rows.front();
    if (status) Require(record.at("source_status") == *status, label + ": " + record.dump() + run.output);
    return {out, record};
  }

  Json ObserveRuntime(const fs::path& path, const string& program, const Strings& args = {}) const {
    Strings command{node};
    if (!args.empty()) command.push_back("--experimental-vm-modules");
    command.insert(command.end(), {"--input-type=module", "-e", kPrelude + program, fs::absolute(path).string()});
    command.insert(command.end(), args.begin(), args.end());
    return Json::parse(cli_fixture::RunChecked(command));
  }

  void LoaderIdentity() const {
    struct Case { bool copied, modern, collision; };
    for (const auto [copied, modern, collision] : {Case{false,false,false}, Case{true,true,false},
                                                   Case{true,false,true}}) {
      const string callee = collision ? "moduleEntry0" : "observe";
      const auto label = collision ? "entry-collision" : modern ? "entry-2400" : "entry-1206";
      const auto out = Export(Entry(encoder, copied, modern, callee), label, 3, 4);
      const auto binding = out.record.at("host_module_entry_binding").get<string>();
      Require(binding != callee, out.record.dump());
      const auto path = out.Path("incomplete_source");
      Require(Contains(Read(path), "INCOMPLETE"), path.string());
      for (const string mode : {"success", "fail", "missing"}) {
        const auto result = ObserveRuntime(path, kLoader, {binding, callee, mode});
        const bool missing = mode == "missing";
        const string outcome = missing ? "threw:ReferenceError" : mode == "fail" ? "observer" : "returned";
        const auto values = missing ? Json::array() : mode == "fail" ? Json::array({1}) : Json::array({1, 2});
        const auto reached = missing ? Json::array() : Json::array({true, true});
        Require(result.at("imports") == Json::array() && result.at("outcome") == outcome &&
                result.at("values") == values && result.at("reached") == reached, path.string() + result.dump());
      }
    }
  }

  void Scope() const {
    Module nested(encoder);
    nested.exports = {"recur"};
    auto& recur = nested.Function("recur", 0);
    recur.Op("LDFUNCTION");
    recur.Op("RETURN");
    nested.entry.Op("DEFINEFUNC_IMM8_ID16_IMM8", {0, 1, 0});
    nested.entry.Op("STMODULEVAR_IMM8", {0});
    nested.entry.Op("RETURNUNDEFINED");
    const auto out = Export(nested, "nested", 0, 0);
    out.NoBinding();
    Require(ObserveRuntime(out.Path(), "const {recur} = await load(); report(recur() === recur);") == true,
            "lost self identity");
    Export(Entry(encoder, false, false, "observe", true), "script", 3, 3).NoBinding();
    Module unused(encoder);
    unused.entry.Op("LDFUNCTION");
    unused.entry.Op("RETURNUNDEFINED");
    Export(unused, "unused", 0, 0).NoBinding();
  }

  void Reentry(bool copied) const {
    Module module(encoder);
    module.modern = copied;
    module.pool = {"observe", "effect"};
    auto& code = module.entry;
    Self(code, copied);
    Observe(code, 1);
    const auto later = code.Branch("JEQZ_IMM8");
    code.Op("LDA_V8", {0});
    code.Op("RETURN");
    code.Resume(later);
    code.Op("TRYLDGLOBALBYNAME_IMM8_ID16", {3, 2});
    code.Op("CALLARG0_IMM8", {4});
    code.Op("RETURNUNDEFINED");
    const auto out = Export(module, copied ? "reentry-copy" : "reentry-direct", 0, 0);
    out.NoBinding();
    const auto result = ObserveRuntime(out.Path(), kReentry);
    for (const auto& same : result.at("identities")) Require(same == true, result.dump());
    Require(result.at("trace") == Json::array({0, 1, 1, 1}) && result.at("undefinedResult") == true &&
            result.at("same") == true && result.at("propagated") == true, result.dump());
  }

  void SavedReceiver(bool copied, bool guarded) const {
    Module module(encoder, 4);
    module.pool = {"method", "argument"};
    module.imports = {{"./dep.mjs", "obj"}};
    module.exports = {"result"};
    auto& code = module.entry;
    code.Op("LDEXTERNALMODULEVAR_IMM8", {0});
    if (guarded) {
      module.pool.push_back("obj");
      code.Op("THROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16", {3});
    }
    code.Op("STA_V8", {0});
    code.Op("LDOBJBYNAME_IMM8_ID16", {0, 1});
    code.Op("STA_V8", {1});
    if (copied) code.Op("MOV_V8_V8", {3, 1});
    code.Op("TRYLDGLOBALBYNAME_IMM8_ID16", {2, 2});
    code.Op("CALLARG1_IMM8_V8", {3, 1});
    code.Op("STA_V8", {2});
    code.Op("LDA_V8", {copied ? 3U : 1U});
    code.Op("CALLTHIS1_IMM8_V8_V8", {4, 0, 2});
    code.Op("STMODULEVAR_IMM8", {0});
    code.Op("RETURNUNDEFINED");
    const string label = guarded ? "guarded" : "saved";
    const auto out = Export(module, label + (copied ? "-copy" : "-direct"), 3, 5);
    const auto source = Read(out.Path("approximate_source"));
    Require(Contains(source, "Reflect.apply"), source);
    Write("dep.mjs", "export const obj = globalThis.receiver;");
    Write("saved.mjs", source);
    const auto result = ObserveRuntime("saved.mjs", kSaved);
    const auto log = Json::array({"get", Json::array({"arg", true}), Json::array({"call", true})});
    Require(result.at("result") == 4 && result.at("log") == log, result.dump() + source);
  }

  void SharedImport(const string& mode, bool phased) const {
    Module module(encoder);
    module.shared = true;
    module.imports = {{"./dep.mjs", "items"}};
    module.pool = {"items"};
    const bool exact = mode == "guarded";
    auto& code = module.entry;
    if (mode == "copy") {
      code.Op("WIDE_LDEXTERNALMODULEVAR_PREF_IMM16", {0});
      code.Op("STA_V8", {0});
      code.Op("LDA_V8", {0});
    } else {
      code.Op("LDEXTERNALMODULEVAR_IMM8", {0});
      if (exact) code.Op("THROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16", {1});
    }
    code.Op("LDOBJBYINDEX_IMM8_IMM16", {0, 0});
    code.Op("RETURNUNDEFINED");
    if (phased) code.FinishCatch(0, false);
    const auto out = Export(module, "shared-" + mode + (phased ? "-catch" : "-plain"),
                            exact ? 0 : 3, exact ? 0 : 5);
    const auto source = Read(out.Path(exact ? "source" : "approximate_source"));
    Require(Contains(source, "\"use shared\";") && Contains(source, "items[0]") &&
            Contains(source, "APPROXIMATE") == !exact && Contains(source, "catch") == phased, source);
    // Node exercises ordinary ESM reads and catch placement, not Ark storage.
    Write("read.mjs", source);
    Write("dep.mjs", "export const items = {get 0() { ++globalThis.hits; throw globalThis.marker; }};");
    const auto result = ObserveRuntime("read.mjs", kShared);
    Require(result.at("hits") == 1 && result.at("outcome") == (phased ? "returned" : "marker"),
            result.dump() + source);
  }

  void OtherDomains() const {
    for (const string opcode : {"CALLRUNTIME_LDSENDABLEEXTERNALMODULEVAR_PREF_IMM8",
                                "CALLRUNTIME_LDLAZYMODULEVAR_PREF_IMM8"}) {
      Module module(encoder);
      module.shared = true;
      module.imports = {{"./dep.mjs", "items"}};
      module.entry.Op(opcode, {0});
      module.entry.Op("LDOBJBYINDEX_IMM8_IMM16", {0, 0});
      module.entry.Op("RETURNUNDEFINED");
      Export(module, opcode, std::nullopt, 3);
    }
  }

  Module Callback() const {
    Module module(encoder);
    module.pool = {"observe"};
    module.exports = {"value"};
    auto& writer = module.Function("writeValue");
    writer.Op("LDAI_IMM32", {1});
    writer.Op("STMODULEVAR_IMM8", {0});
    writer.Op("RETURNUNDEFINED");
    return module;
  }

  static void Expose(Body& code, unsigned method, unsigned observer) {
    code.Op("DEFINEFUNC_IMM8_ID16_IMM8", {0, method, 0});
    code.Op("STA_V8", {0});
    Observe(code, observer);
  }

  static void Initialize(Body& code) {
    code.Op("LDAI_IMM32", {2});
    code.Op("STMODULEVAR_IMM8", {0});
    code.Op("RETURNUNDEFINED");
  }

  void PhasedStore(bool shared, const string& mode, bool eager = false) const {
    auto module = Callback();
    module.shared = shared;
    auto& code = module.entry;
    if (eager) {
      module.imports = {{"./dep.mjs", "items"}};
      code.Op("LDEXTERNALMODULEVAR_IMM8", {0});
      code.Op("LDOBJBYINDEX_IMM8_IMM16", {0, 0});
    }
    if (mode != "absent") {
      Self(code, mode == "copy");
      Observe(code, 2);
    }
    const auto start = code.bytes.size();
    Expose(code, 1, 2);
    code.FinishCatch(start, true);
    const string label = "phased-" + mode + (shared ? "-shared" : "-local");
    if (mode == "absent") {
      CheckAliasError(Export(module, label, 3, std::nullopt).record);
      return;
    }
    if (eager) {
      const auto out = Export(module, "combined-" + mode, std::nullopt, 5);
      const auto text = Read(out.Path("approximate_source"));
      Require(Contains(text, "declare var value: unknown;") && Contains(text, "APPROXIMATE"), text);
      return;
    }
    const auto out = Export(module, label, 0, std::nullopt);
    const auto source = Read(out.Path());
    Require(Once(source, "declare var value: unknown;") && Once(source, "value = 1;") &&
            Contains(source, "catch") && Contains(source, "\"use shared\";") == shared, source);
    if (shared) PhasedStore(true, mode, true);
    SaveModel(source);
    const auto result = ObserveRuntime("model.mjs", kPhased);
    Require(result.at("count") == 2 && result.at("distinct") == true && result.at("value") == 1,
            result.dump() + source);
  }

  void ChildStore(bool copied) const {
    auto module = Callback();
    auto& code = module.entry;
    Self(code, copied);
    if (copied) code.Resume(code.Branch("JMP_IMM8"));
    Observe(code, 2);
    Expose(code, 1, 2);
    code.Op("RETURNUNDEFINED");
    const auto out = Export(module, copied ? "child-copy" : "child-direct", 0, 0);
    const auto source = Read(out.Path());
    Require(Contains(source, "declare var value: unknown;") && Once(source, "value = ") &&
            Contains(source, "value = 1;"), source);
    out.NoBinding();
  }

  void CallbackOrder() const {
    auto module = Callback();
    module.pool.push_back("value");
    auto& reader = module.Function("readValue");
    reader.Op("LDLOCALMODULEVAR_IMM8", {0});
    reader.Op("THROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16", {4});
    reader.Op("RETURN");
    Self(module.entry, false);
    Observe(module.entry, 3);
    Expose(module.entry, 2, 3);
    Expose(module.entry, 1, 3);
    Initialize(module.entry);

    module.shared = true;
    const auto rejected = Export(module, "shared-read-write", std::nullopt, 3);
    Require(rejected.record.at("source_failure_domain") == "record_program", rejected.record.dump());
    module.shared = false;
    const auto out = Export(module, "read-write", 0, std::nullopt);
    const auto source = Read(out.Path());
    Require(Once(source, "declare var "), source);
    SaveModel(source);
    const auto trace = ObserveRuntime("model.mjs", kReadWrite);
    Require(trace == Json::array({true, 1, 2, 2, 1, 1}), trace.dump() + source);

    auto early = Callback();
    Expose(early.entry, 1, 2);
    Initialize(early.entry);
    CheckAliasError(Export(early, "early-callback", 3, 3).record);
  }

  void Run() const {
    LoaderIdentity();
    Scope();
    for (bool copied : {false, true}) {
      Reentry(copied);
      for (bool guarded : {false, true}) SavedReceiver(copied, guarded);
      ChildStore(copied);
    }
    for (bool phased : {false, true})
      for (const string mode : {"direct", "copy", "guarded"}) SharedImport(mode, phased);
    OtherDomains();
    for (bool shared : {false, true})
      for (const string mode : {"direct", "copy", "absent"}) PhasedStore(shared, mode);
    CallbackOrder();
  }
};
}  // namespace
}  // namespace module_entry

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 5, "usage: module_entry_input_test engine probe generated_isa.h node");
  const auto engine = std::filesystem::canonical(argv[1]).string();
  const auto probe = std::filesystem::canonical(argv[2]).string();
  const auto header = std::filesystem::canonical(argv[3]);
  const auto node = std::filesystem::canonical(argv[4]).string();
#ifdef _WIN32
  cli_fixture::Require(_putenv_s("ABCD_CACHE_DIR", "off") == 0, "disable cache");
#else
  cli_fixture::Require(setenv("ABCD_CACHE_DIR", "off", 1) == 0, "disable cache");
#endif
  cli_fixture::Workspace workspace;
  const auto catalog = isa_oracle::ReadCatalog(probe, header);
  const native_frame::Encoder encoder(catalog);
  module_entry::Suite{encoder, engine, node}.Run();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

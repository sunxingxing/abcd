// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "sdk_roundtrip.h"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using sdk_roundtrip::Adapt;
using sdk_roundtrip::Assembly;
using sdk_roundtrip::Logged;
using sdk_roundtrip::NormalizeNewlines;
using sdk_roundtrip::SdkPath;
using sdk_roundtrip::UnifiedDiff;
using sdk_roundtrip::Unique;
using sdk_roundtrip::Write;
using std::string;
using Strings = std::vector<string>;

struct Scenario {
  string name;
  string setup;
  Strings expressions;
  string change;
  Strings after;
};

const Scenario kScenarios[] = {
    {"functions", "const f=m.f;",
     {"f.length", "f('a')", "f('b',undefined)", "f('c',null,false,0,0)", "f('d',7,8,9,10)"},
     "const binding=await import('./m.mjs');"
     "binding.update({get x(){log.push('Mnew.x');return 53;}});",
     {"f('live')"}},
    {"earlier", "const f=m.f;const a={get x(){log.push('earlier.x');return 31;}};",
     {"f.length", "f(a)", "f(0,{x:4})", "f(0,null,5)"}, {}, {}},
    {"throwing", "const f=m.f;let error;"
     "Object.defineProperty(input,'x',{get(){log.push('throw');throw new TypeError('x');}});"
     "try{f(1);}catch(e){error=e.constructor.name;}",
     {"f.length", "error", "f(1,0)", "f(1,null)", "f(1,false)"}, {}, {}},
    {"method", "const c=new m.C();const f=c.f;const a=c.f(1);const b=c.f(2,0,1,2);",
     {"f.length", "a[0]===c", "a.slice(1)", "b[0]===c", "b.slice(1)"}, {}, {}},
    {"captures", "const a=m.make(input),b=m.make({x:41});",
     {"a.length", "a(1)", "a(2,undefined)", "a(3,null)", "b(4)", "a(5,0)"}, {}, {}},
    {"updates", "const a=m.make(input),b=m.make({x:91});",
     {"a.length", "a(1)", "b(1)"},
     "globalThis.replacement={get x(){log.push('updated.x');return 43;}};",
     {"a(99)", "a(2)", "a(3,0)", "b(2)"}},
};

string Join(const Strings& expressions) {
  string text;
  for (const auto& expression : expressions) {
    if (!text.empty()) text += ',';
    text += expression;
  }
  return text;
}

string ModuleText(string text) {
  for (char quote : {'\'', '"'}) {
    const string specifier = quote + string("./m.js") + quote;
    const string replacement = quote + string("./m.mjs") + quote;
    for (auto pos = text.find(specifier); pos != string::npos; pos = text.find(specifier, pos)) {
      text.replace(pos, specifier.size(), replacement);
      pos += replacement.size();
    }
  }
  return text;
}

Json Observe(const fs::path& node, const fs::path& directory, const Scenario& scenario, const string& text) {
  Require(fs::create_directory(directory), directory.string());
  const auto input = directory / "input.mjs";
  Write(input, ModuleText(text));
  Write(directory / "m.mjs", "export let M=globalThis.input;export function update(v){M=v;}\n");
  RunChecked({node.string(), "--check", input.string()});

  // The module must see the initial global binding during its first evaluation.
  string program = "const log=[];globalThis.log=log;\n"
                   "const input={get x(){log.push('x');return 17;}};globalThis.input=input;\n"
                   "Object.defineProperty(globalThis,'y',{configurable:true,get(){log.push('y');return 23;}});\n"
                   "const m=await import('./input.mjs');\n";
  program += scenario.setup + "\nconst v=[" + Join(scenario.expressions) + "];\n";
  if (!scenario.after.empty()) program += scenario.change + "\nv.push(" + Join(scenario.after) + ");\n";
  const auto run = directory / "run.mjs";
  Write(run, program + "console.log(JSON.stringify({v,log}));\n");
  return Json::parse(RunChecked({node.string(), run.string()}));
}

void CheckLater(const fs::path& node, const fs::path& directory, const string& emitted) {
  // The bytecode reads the later parameter directly. A native default would
  // instead throw before that parameter is initialized.
  Require(emitted.find("arg1 = void 0") != string::npos, emitted);
  Write(directory / "later.mjs", emitted);
  const Strings expressions{"f.length", "f()", "f(1)", "f(1,2)", "f(1,undefined,3)", "f(1,null,3)"};
  const auto run = directory / "run.mjs";
  Write(run, "import {f} from './later.mjs';console.log(JSON.stringify([" + Join(expressions) + "]));\n");
  const auto observed = Json::parse(RunChecked({node.string(), run.string()}));
  const auto expected = Json::array({1, Json::array({nullptr, nullptr, 1}), Json::array({1, nullptr, 1}),
                                     Json::array({1, 2, 1}), Json::array({1, 3, 3}), Json::array({1, nullptr, 3})});
  Require(observed == expected, directory.string() + ": " + observed.dump());
}

struct Suite {
  fs::path engine, fixtures, root, node, compiler, disassembler;

  fs::path Recover(const fs::path& abc, const fs::path& directory) const {
    Require(fs::create_directory(directory), directory.string());
    const auto out = directory / "export";
    RunChecked({engine.string(), abc.string(), out.string(), "--workers", "8",
                "--value-source", "--language-source", "--debug-artifacts"});
    const auto manifest = Json::parse(Read(out / "manifest.json"));
    Json rows = Json::array();
    for (const auto& row : manifest.at("records")) {
      if (row.contains("source_status") && (row.at("source_status") == 0 || row.at("source_status") == 3))
        rows.push_back(row);
    }
    Require(rows.size() == 1, abc.string() + ": " + rows.dump());
    const auto& row = rows.front();
    Require(row.at("source_complete") == true, abc.string() + ": " + row.dump());
    return out / row.at("source").get<string>();
  }

  Json RoundTrip(const fs::path& directory, const string& name, const string& mode) const {
    Json commands = Json::array();
    auto compile = [&](const string& side) {
      const auto dest = directory / side;
      const auto abc = dest / (mode + ".abc");
      const auto listing = dest / (mode + ".pa");
      commands.push_back(sdk_roundtrip::CompileModule(compiler, dest / "compile.js", abc, name, mode));
      Logged({disassembler.string(), SdkPath(abc), SdkPath(listing)}, dest / (mode + ".disasm.log"));
      return Assembly(listing);
    };
    const auto original = compile("original");
    const auto emitted = compile("emitted");
    Write(directory / (mode + ".diff"), UnifiedDiff(original.lines, emitted.lines));

    // Retain differences as evidence, including added and missing methods.
    Json methods = Json::array();
    for (const auto& method : original.order) {
      const auto found = emitted.methods.find(method);
      const bool same = found != emitted.methods.end() && found->second == original.methods.at(method);
      methods.push_back({{"method", method}, {"identical", same}});
    }
    Strings added;
    for (const auto& method : emitted.order) {
      if (!original.methods.contains(method)) added.push_back(method);
    }
    std::sort(added.begin(), added.end());
    return {{"mode", mode}, {"identical", original.lines == emitted.lines}, {"commands", commands},
            {"methods", methods}, {"added_methods", added}};
  }

  Json Compare(const string& level, const Scenario& scenario) const {
    const auto& name = scenario.name;
    const auto label = level + name;
    const auto directory = root / label;
    const auto recovered = Recover(fixtures / level / (name + ".abc"), directory);
    const auto emitted = NormalizeNewlines(Read(recovered));
    if (name == "earlier") {
      Require(emitted.find("(arg0, arg1 = arg0, arg2 = arg1.x)") != string::npos, emitted);
    }
    const auto source = fixtures / (name + ".js");
    const auto original = Observe(node, directory / "original", scenario, NormalizeNewlines(Read(source)));
    const auto actual = Observe(node, directory / "emitted", scenario, emitted);
    Require(original == actual, label + ": original " + original.dump() + " emitted " + actual.dump());

    // Node's .mjs import substitution must not enter either SDK compilation.
    Write(directory / "original/compile.js", Adapt(source));
    Write(directory / "emitted/compile.js", Adapt(recovered));
    Json comparisons = Json::array();
    for (const string mode : {"default", "O0", "O1"}) comparisons.push_back(RoundTrip(directory, name, mode));
    return {{"fixture", label}, {"published", true}, {"node", "pass"},
            {"trace", actual}, {"comparisons", comparisons}};
  }

  void Run() const {
    Json report{{"compiler", compiler.string()}, {"compiler_sha256", FileDigest(compiler)},
                {"disassembler_sha256", FileDigest(disassembler)}, {"fixtures", Json::array()}};
    auto& rows = report.at("fixtures");
    for (const string level : {"", "O1"}) {
      for (const auto& scenario : kScenarios) rows.push_back(Compare(level, scenario));
      const auto directory = root / (level + "later");
      const auto recovered = Recover(fixtures / level / "later.abc", directory);
      CheckLater(node, directory, NormalizeNewlines(Read(recovered)));
      rows.push_back({{"fixture", level + "later"}, {"retained_in_body", true}});
    }
    const auto summary = root / "summary.json";
    Write(summary, report.dump(2) + "\n");
    size_t retained = 0, differentials = 0, roundtrips = 0;
    for (const auto& row : rows) {
      if (row.value("retained_in_body", false)) ++retained;
      if (row.value("node", "") == "pass") ++differentials;
      if (row.contains("comparisons")) roundtrips += row.at("comparisons").size();
    }
    std::cout << Json{{"published", rows.size()}, {"retained_in_body", retained},
                      {"node_differentials", differentials}, {"roundtrips", roundtrips},
                      {"report", summary.string()}} << '\n';
  }
};
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 7, "usage: parameter_expressions_test engine fixtures output node compiler disassembler");
  for (const auto* tool : {argv[4], argv[5], argv[6]}) {
    if (!fs::is_regular_file(tool)) {
      std::cerr << "Missing required tool: " << tool << '\n';
      return 77;
    }
  }
  const Suite suite{fs::absolute(argv[1]), fs::canonical(argv[2]), Unique(fs::absolute(argv[3]), "run-"),
                    fs::absolute(argv[4]), fs::absolute(argv[5]), fs::absolute(argv[6])};
  fs::current_path(suite.root);
  cli_fixture::Workspace workspace;
  suite.Run();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

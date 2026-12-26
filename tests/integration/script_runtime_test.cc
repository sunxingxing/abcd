// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using Json = nlohmann::json;
using std::string;
using Command = std::vector<string>;
using namespace std::chrono_literals;

string Run(const Command& args) { return cli_fixture::RunChecked(args, 30s); }

void Write(const fs::path& path, std::string_view text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

struct Tools {
  string engine, node, compiler, oracle;

  string Compile(const fs::path& source, const fs::path& abc, int level,
                 bool assembly, bool merged = false) const {
    Command args{compiler, source.extension() == ".js" ? "--extension=js" : "--extension=ts",
                 "--target-api-version=24", "--opt-level=" + std::to_string(level)};
    if (merged) args.insert(args.end(), {"--merge-abc", "--record-name=scriptReceiver"});
    if (assembly) args.push_back("--dump-assembly");
    args.insert(args.end(), {"--output=" + fs::relative(abc).generic_string(), fs::relative(source).generic_string()});
    return Run(args);
  }

  fs::path Export(const fs::path& abc, const string& language) const {
    const auto output = abc.parent_path() / "export";
    Run({engine, abc.string(), output.string(), "--debug-artifacts", "--workers", "8"});
    const auto manifest = Json::parse(cli_fixture::Read(output / "manifest.json"));
    const Json* selected = nullptr;
    for (const auto& row : manifest.at("records")) {
      if (row.at("source_status") == 2) continue;
      Require(!selected, "multiple script records: " + abc.string());
      selected = &row;
    }
    Require(selected != nullptr, "missing script record: " + abc.string());
    Require(selected->at("source_complete") == true && selected->at("source_language") == language,
            abc.string() + ": " + selected->dump());
    const auto emitted = output / selected->at("source").get<string>();
    Require(emitted.extension() == (language == "arkts" ? ".ets" : ".js"),
            "unexpected script extension: " + emitted.string());
    return emitted;
  }
};

struct Traces {
  Json node;
  Json ark;
};

Traces Observe(const Tools& tools, const fs::path& source, int level,
               const string& setup, const string& tail) {
  const auto combined = source.parent_path() /
      (source.stem().string() + "-observe" + source.extension().string());
  const string script = "\"use strict\";\n" + setup + cli_fixture::Read(source) + tail;
  Write(combined, script);
  Traces traces{Json::parse(Run({tools.node, "-e", script + "\nconsole.log(abcdOracleTrace);\n"})),
                nullptr};
  if (tools.oracle.empty()) return traces;
  auto abc = combined;
  abc.replace_extension(".abc");
  tools.Compile(combined, abc, level, true);
  std::istringstream lines(Run({tools.oracle, abc.string()}));
  constexpr std::string_view prefix = "ABCD-ARK-TRACE ";
  unsigned count = 0;
  for (string line; std::getline(lines, line);) {
    if (!line.starts_with(prefix)) continue;
    ++count;
    traces.ark = Json::parse(line.substr(prefix.size()));
  }
  Require(count == 1, "expected one Ark trace: " + source.string());
  return traces;
}

constexpr auto kSpread = R"js("use strict";
function constructParam(ctor, values) { return new ctor(...values); }
function constructMember(provider, values) { return new provider.ctor(...values); }
function constructCaught(ctor, values) {
  try { return new ctor('prefix', ...values); }
  catch (error) { return error; }
}
function constructCaptured(ctor) {
  return function (values) { return new ctor(...values); };
}
function constructSelected(choose, first, second, values) {
  return new (choose ? first : second)(...values);
}
class Factory {
  construct(ctor, values) { return new ctor(...values); }
}
)js";

constexpr auto kOrdinary = R"js("use strict";
function constructOrdinary(ctor, value) { return new ctor(value); }
)js";

constexpr auto kTdz = R"js(
function checkTdz(visit) {
  try { return waiting; let waiting; }
  catch (error) { return visit(error); }
}
)js";

constexpr auto kEntry = R"js("use strict";
new globalThis.constructEntry(...globalThis.constructArguments);
)js";

constexpr auto kEntrySetup = R"js(
globalThis.constructEntry = function (value) {
  globalThis.abcdOracleTrace = JSON.stringify([value, new.target === globalThis.constructEntry]);
};
globalThis.constructArguments = [17];
)js";

constexpr auto kObserve = R"js(
const events = [];
const failure = {};
function Known(...values) {
  events.push(['construct', new.target === Known, values]);
  this.values = values;
}
function iterable(fail) {
  return {
    [Symbol.iterator]() {
      events.push('iterator');
      let done = false;
      return {next() {
        events.push('next');
        if (fail) throw failure;
        const result = {done, value: 7};
        done = true;
        return result;
      }};
    },
  };
}
const provider = {get ctor() { events.push('read'); return Known; }};
const badProvider = {get ctor() { events.push('throw-read'); throw failure; }};
const arrow = () => {};
const proxy = new Proxy(arrow, {
  get construct() {
    events.push('trap');
    return (target, args, newTarget) => ({target: target === arrow, args, self: newTarget === proxy});
  },
});
const constructed = [constructParam(Known, iterable(false)).values,
  constructMember(provider, iterable(false)).values,
  constructCaught(Known, iterable(false)).values,
  constructCaught(Known, iterable(true)) === failure,
  constructCaptured(Known)(iterable(false)).values,
  constructSelected(false, arrow, Known, iterable(false)).values,
  new Factory().construct(Known, iterable(false)).values];
try { constructMember(badProvider, iterable(false)); }
catch (error) { constructed.push(error === failure); }
try { constructed.push(constructParam(proxy, iterable(false))); }
catch (error) { constructed.push(error.name); }
globalThis.abcdOracleTrace = JSON.stringify({constructed, events});
)js";

constexpr auto kObserveTdz = R"js(
const originalReferenceError = globalThis.ReferenceError;
globalThis.ReferenceError = () => { throw new Error('unexpected constructor lookup'); };
try {
  const result = JSON.parse(globalThis.abcdOracleTrace);
  result.tdz = checkTdz(error => [error instanceof originalReferenceError,
    error.message]);
  globalThis.abcdOracleTrace = JSON.stringify(result);
} finally { globalThis.ReferenceError = originalReferenceError; }
)js";

constexpr auto kDirect = R"js("use strict";
this.abcdOracleTrace = JSON.stringify([this === globalThis, typeof this]);
)js";

constexpr auto kShadowed = R"js("use strict";
const outer = this;
{
  const globalThis = {};
  this.abcdOracleTrace = JSON.stringify([this === outer, this === globalThis]);
}
)js";

constexpr auto kBranch = R"js("use strict";
let greeting = 0;
if (this.scriptSeed) {
  greeting = 7;
} else {
  greeting = 9;
}
const observed = this;
observed.abcdOracleTrace = JSON.stringify([greeting, observed === this]);
)js";

void CheckAssembly(const string& assembly, int sites, bool named_tdz, const fs::path& source) {
  static const std::regex spread(R"(^\s*newobjapply\b)");
  static const std::regex hole(R"(throw\.undefinedifholewithname.*waiting)");
  std::istringstream lines(assembly);
  int count = 0;
  bool found = false;
  for (string line; std::getline(lines, line);) {
    if (std::regex_search(line, spread)) ++count;
    if (named_tdz && std::regex_search(line, hole)) found = true;
  }
  Require(count == sites, source.string() + ": newobjapply count " + std::to_string(count));
  Require(!named_tdz || found, source.string() + ": missing named TDZ check for waiting");
}

void CheckTdz(Json& trace) {
  auto& result = trace.at("tdz");
  auto& message = result.at(1);
  message = message.get<string>().find("waiting") != string::npos;
  Require(result == Json::array({true, true}), trace.dump());
}

void CheckSpread(const Tools& tools, const fs::path& original, const fs::path& emitted,
                 int level, int sites, bool tdz) {
  const string tail = string(kObserve) + (tdz ? kObserveTdz : "");
  auto before = Observe(tools, original, level, "", tail);
  auto after = Observe(tools, emitted, level, "", tail);
  if (tdz) {
    CheckTdz(before.node);
    CheckTdz(after.node);
  }
  const auto seven = Json::array({7});
  const Json common = Json::array({seven, seven, Json::array({"prefix", 7}), true,
                                   seven, seven, seven, true});
  Json node = common;
  node.push_back("TypeError");
  Require(before.node == after.node && before.node.at("constructed") == node,
          original.string() + ": " + before.node.dump() + " vs " + after.node.dump());
  if (!tools.oracle.empty()) {
    if (tdz) {
      CheckTdz(before.ark);
      CheckTdz(after.ark);
    }
    Json ark = common;
    ark.push_back(Json{{"target", true}, {"args", seven}, {"self", true}});
    Require(before.ark == after.ark && before.ark.at("constructed") == ark,
            original.string() + ": " + before.ark.dump() + " vs " + after.ark.dump());
    const auto has_trap = [](const Json& trace) {
      const auto& events = trace.at("events");
      return std::find(events.begin(), events.end(), Json("trap")) != events.end();
    };
    Require(has_trap(before.ark) && !has_trap(before.node), "unexpected proxy trap events");
  }
  std::cout << Json{{"optimization", level}, {"native_spread_sites", sites},
                    {"node", before.node}, {"ark_previewer", before.ark}} << '\n';
}

void SpreadCases(const Tools& tools) {
  struct Case {
    string label, source, extension, language;
    int sites;
  };
  const Case cases[] = {
      {"spread", kSpread, ".ts", "arkts", 6},
      {"spread-tdz", string(kSpread) + kTdz, ".ts", "arkts", 6},
      {"entry", kEntry, ".ts", "arkts", 1},
      {"ordinary", kOrdinary, ".js", "javascript-script", 0},
  };
  for (int level : {0, 1, 2}) {
    for (const auto& test : cases) {
      const auto directory = fs::absolute(test.label + "-O" + std::to_string(level));
      fs::create_directory(directory);
      const auto original = directory / ("input" + test.extension);
      Write(original, test.source);
      const auto abc = directory / "input.abc";
      CheckAssembly(tools.Compile(original, abc, level, true), test.sites, false, original);
      const auto emitted = tools.Export(abc, test.language);
      const bool tdz = test.label == "spread-tdz";
      CheckAssembly(tools.Compile(emitted, directory / "out.abc", level, true),
                    test.sites, tdz, emitted);
      if (!test.sites) continue;
      if (test.label == "entry") {
        for (const auto& source : {original, emitted}) {
          const auto trace = Observe(tools, source, level, kEntrySetup, "");
          Require(trace.node == Json::array({17, true}), trace.node.dump());
          if (!tools.oracle.empty()) Require(trace.ark == trace.node, trace.ark.dump());
        }
        continue;
      }
      CheckSpread(tools, original, emitted, level, test.sites, tdz);
    }
  }
}

constexpr auto kReceiverObserver = R"js(
import fs from 'node:fs';
import vm from 'node:vm';
const [source, seed] = process.argv.slice(1);
const scope = vm.createContext({scriptSeed: seed === 'true'});
const completion = new vm.Script(fs.readFileSync(source, 'utf8')).runInContext(scope);
console.log(JSON.stringify({completion: typeof completion, trace: scope.abcdOracleTrace}));
)js";

void CheckReceiver(const Tools& tools, const fs::path& source, bool recovered,
                   int level, bool merged, const Json& expected) {
  for (bool enabled : {false, true}) {
    const string seed = enabled ? "true" : "false";
    const auto& observation = expected.at(enabled ? 1 : 0);
    const auto result = Json::parse(Run({tools.node, "--input-type=module", "-e",
                                         kReceiverObserver, source.string(), seed}));
    const string context = source.string() + " seed=" + seed + ": ";
    if (recovered) Require(result.at("completion") == "undefined", context + result.dump());
    const auto actual = Json::parse(result.at("trace").get<string>());
    Require(actual == observation, context + actual.dump() + " vs " + observation.dump());
    if (!tools.oracle.empty() && !merged) {
      const auto trace = Observe(tools, source, level, "this.scriptSeed = " + seed + ";\n", "");
      Require(trace.ark == observation, context + trace.ark.dump() + " vs " + observation.dump());
    }
  }
}

void ReceiverCases(const Tools& tools) {
  struct Case {
    string label, source;
    Json expected;
  };
  const auto branch = Json::array({Json::array({9, true}), Json::array({7, true})});
  const Case cases[] = {
      {"direct", kDirect, Json::array({Json::array({true, "object"}), Json::array({true, "object"})})},
      {"shadowed", kShadowed, Json::array({Json::array({true, false}), Json::array({true, false})})},
      {"branch", kBranch, branch},
      {"branch-global", std::regex_replace(string(kBranch), std::regex("this"), "globalThis"), branch},
  };
  for (const auto& test : cases) {
    for (int level : {0, 1, 2}) {
      for (bool merged : {false, true}) {
        const auto directory = fs::absolute(test.label + "-O" + std::to_string(level) +
                                            (merged ? "-True" : "-False"));
        fs::create_directory(directory);
        const auto original = directory / "input.js";
        Write(original, test.source);
        const auto abc = directory / "input.abc";
        tools.Compile(original, abc, level, false, merged);
        const auto emitted = tools.Export(abc, "javascript-script");
        CheckReceiver(tools, original, false, level, merged, test.expected);
        CheckReceiver(tools, emitted, true, level, merged, test.expected);
        std::cout << test.label << " O" << level << (merged ? " merged " : " bundle ")
                  << test.expected << '\n';
      }
    }
  }
}

string Executable(const fs::path& path) {
  Require(!path.empty(), "missing executable path");
  return (path.has_parent_path() ? fs::absolute(path) : path).string();
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Require(argc >= 6 && argc <= 8,
            "usage: script_runtime_test spread|receiver engine node output compiler [--ark-oracle path]");
    const string mode = argv[1];
    Require(mode == "spread" || mode == "receiver", "unknown script mode: " + mode);
    Tools tools{Executable(argv[2]), Executable(argv[3]), Executable(argv[5]), {}};
    if (argc == 8) {
      Require(string(argv[6]) == "--ark-oracle", "expected --ark-oracle path");
      tools.oracle = Executable(argv[7]);
    } else if (argc == 7) {
      const string option = argv[6];
      constexpr std::string_view prefix = "--ark-oracle=";
      Require(option.starts_with(prefix), "expected --ark-oracle=path");
      tools.oracle = Executable(option.substr(prefix.size()));
    }
    fs::create_directories(argv[4]);
    fs::current_path(argv[4]);
    cli_fixture::Workspace workspace;
    if (mode == "spread") {
      SpreadCases(tools);
    } else {
      ReceiverCases(tools);
    }
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "isa/occurrence_writer.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using std::string;
using Strings = std::vector<string>;
using Names = std::set<string>;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::CopyArtifact;
using isa_oracle::DescribeArtifact;
using isa_oracle::FileDigest;
using isa_oracle::Json;

const Names kHandlers{"private_handler", "private_receiver_handler", "private_brand_handler"};
const Names kClassKeys{"class_key_value", "class_key_method"};
const Names kPrivateStatic{"private_static_check", "private_static_access"};
const Names kPublished{"private_receiver", "installed_accessors", "inner_outer", "reentry",
                       "outer_reassigned", "instance_base", "instance_defaults", "instance_derived",
                       "mixed_owners", "public_tdz", "static_block", "relocated_static"};
const Names kApproximate{"computed", "computed_pair", "computed_derived"};
const std::map<string, Json> kRefusals{
    {"class_key_effect", Json::array({Json::array({"abcd::source::EvaluationError", 2}),
                                      Json::array({"abcd::source::EvaluationObligation", 0}),
                                      Json::array({"abcd::source::LiteralError", 10}),
                                      Json::array({"abcd::source::EvaluationInputCheck", 5})})},
    {"private_static_handler", Json::array({Json::array({"abcd::source::PhasedMethodError", 0}),
                                            Json::array({"abcd::analysis::SemanticError", 9})})},
    {"computed_shadow", Json::array()},
    {"instance_effectful_default", Json::array({Json::array({"abcd::source::InstanceInitializationError", 0})})}};

const string kObserve = R"js(
import {pathToFileURL} from 'node:url';
const mode=process.argv[2], log=[];
Object.defineProperty(globalThis,'event',{configurable:true,get(){
  log.push('event-get');if(mode==='event-get-throw')throw new SyntaxError('event-get');
  return value => {log.push(value);if(mode==='event-throw')throw new RangeError('event');return value;};
}});
Object.defineProperty(globalThis,'seed',{configurable:true,get(){
  log.push('seed-get');if(mode==='seed-get-throw')throw new SyntaxError('seed-get');
  return () => {log.push('seed');if(mode==='seed-throw')throw new TypeError('seed');
    if(mode==='replace-map')globalThis.Map=class {constructor(){log.push('wrong-map');}};
    return [['a',7]];};
}});
globalThis.peek = read => {log.push('peek');return read();};
globalThis.values = {
  [Symbol.iterator]() {
    log.push('iterator');
    let index = 0;
    return {
      next() {
        log.push('next-' + index);
        if (mode === 'iterator-next-throw' && index === 1) throw new TypeError('next');
        return {value: ++index * 7, done: mode === 'iterator-short' && index === 2};
      },
      return() {
        log.push('close');
        if (mode === 'iterator-close-throw') throw new RangeError('close');
        return {};
      }
    };
  }
};
if(mode==='map-throw')globalThis.Map=class {constructor(){log.push('map');throw new SyntaxError('map');}};
if(mode==='setter')Object.defineProperty(Function.prototype,'more',{configurable:true,set(){log.push('inherited-set');}});
const fieldKey = mode==='symbol' ? Symbol('key') : mode==='proto' ? '__proto__' : mode==='index' ? 9 : 'label';
globalThis.key = (part='instance') => {
  log.push('key-' + part);
  return {[Symbol.toPrimitive](hint) {
    log.push(part + '-' + hint);
    if(mode==='key-throw' || (mode==='second-throw' && part==='static')) throw new RangeError();
    return fieldKey;
  }};
};
let result;
try {
  const module=await import(pathToFileURL(process.argv[1]));
  const C=module.originalClass || module.C || module.create(globalThis.key);
  const c=new C();
  result={name:C.name,length:C.length,value:c.value,x:C.x===C?'self':C.x,
    y:C.y,read:C.read?C.read()===C:undefined,
    more:C.more,context:C.context?[...C.context]:undefined,
    publicValue:module.originalClass?module.C:undefined,keys:Object.keys(C),descriptor:Object.getOwnPropertyDescriptor(C,'x')};
  if(log.includes('key-instance')) {
    const second=new C();
    result.fields=[c,second,C].map(target=>Object.getOwnPropertyDescriptor(target,fieldKey));
    result.prototype=Object.getPrototypeOf(c)===C.prototype;
  }
  if(result.descriptor && result.descriptor.value===C)result.descriptor.value='self';
  if (C.contains) {
    const other = Object.create(C.prototype);
    result.brand = [C.contains(c), C.contains(other), C.contains(C)];
    try { C.contains(null); } catch (error) { result.invalid = error.name; }
    if (C.inspect) {
      result.amount = C.inspect(c);
      try { C.inspect(other); } catch (error) { result.foreign = error.name; }
    }
  }
  if(module.Before) {result.before=module.Before.x;result.previous=module.previous;}
  if('read' in c){c.value=8;result.after=c.read();}
  if(module.Early && module.Access){
    const early=new module.Early(), later=new module.Access();
    result.otherOwners={before:early.owner===module.Early,after:later.owner===module.Access,
      initialized:later.initialized,getter:typeof Object.getOwnPropertyDescriptor(module.Access.prototype,'owner').get};
  }
} catch(e){result={error:e.constructor.name};}
console.log(JSON.stringify({result,log}));
)js";
const string kObserveKey = R"js(
import {pathToFileURL} from 'node:url';
const mode=process.argv[2], log=[];
const fieldKey = mode==='symbol' ? Symbol('key') : mode==='proto' ? '__proto__' : mode==='index' ? 9 : 'label';
let result;
try {
    const module=await import(pathToFileURL(process.argv[1]));
    const key = mode==='primitive' ? fieldKey : {[Symbol.toPrimitive](hint) {
      log.push(hint);
      if (mode==='key-throw') throw new RangeError();
      return fieldKey;
    }};
    const object = module.create(key);
    const C = object[fieldKey];
    result = [Reflect.ownKeys(object).length, C.name, new C().read?.(),
              Object.getPrototypeOf(object)===Object.prototype, C!==module.create(key)[fieldKey]];
} catch(e){result={error:e.constructor.name};}
console.log(JSON.stringify({result,log}));
)js";

Strings Scenarios(const string& name) {
  if (kClassKeys.contains(name)) return {"plain", "primitive", "symbol", "proto", "index", "key-throw"};
  Strings modes{"plain", "setter", "seed-throw", "event-throw", "map-throw", "seed-get-throw",
                "event-get-throw", "replace-map"};
  if (kApproximate.contains(name))
    modes.insert(modes.end(), {"symbol", "proto", "index", "key-throw", "second-throw"});
  if (name == "relocated_static")
    modes.insert(modes.end(), {"iterator-next-throw", "iterator-short", "iterator-close-throw"});
  return modes;
}

void Write(const fs::path& path, const string& data) {
  std::ofstream output(path, std::ios::binary);
  output << data;
  output.close();
  Require(output.good(), "cannot write " + path.string());
}

fs::path Unique(const fs::path& parent, const string& prefix) {
  fs::create_directories(parent);
  std::random_device random;
  for (;;) {
    const auto dir = parent / (prefix + std::to_string(random()));
    if (fs::create_directory(dir)) return dir;
  }
}

string Text(const fs::path& path) {
  auto data = Read(path);
  size_t write = 0;
  for (size_t i = 0; i < data.size(); ++i) {
    if (data[i] == '\r' && i + 1 < data.size() && data[i + 1] == '\n') continue;
    data[write++] = data[i] == '\r' ? '\n' : data[i];
  }
  data.resize(write);
  return data;
}

struct Assembly {
  Strings lines;
  std::map<string, string> methods;

  explicit Assembly(const fs::path& path) {
    const auto text = Text(path);
    string header, body;
    for (size_t start = 0; start < text.size();) {
      const auto next = text.find('\n', start);
      auto line = text.substr(start, next == string::npos ? string::npos : next + 1 - start);
      start += line.size();
      if (line.starts_with("# source binary: ")) continue;
      if (!header.empty()) {
        if (line.starts_with('}')) {
          methods[header] = body + "}";
          header.clear();
          body.clear();
        } else {
          body += line;
        }
      } else if (line.starts_with(".function ") && line.ends_with('\n')) {
        header = line.substr(0, line.size() - 1);
      }
      lines.push_back(std::move(line));
    }
  }
};

Json CompareMethods(const Assembly& first, const Assembly& second) {
  Names names;
  for (const auto* side : {&first, &second})
    for (const auto& entry : side->methods) names.insert(entry.first);
  auto methods = Json::array();
  for (const auto& name : names) {
    const bool same = first.methods.contains(name) && second.methods.contains(name) &&
                      first.methods.at(name) == second.methods.at(name);
    methods.push_back({{"method", name}, {"identical", same}});
  }
  return methods;
}

// Match the longest contiguous equal runs, ignoring popular anchors on long
// listings. Context lines and changes retain the original instruction text.
struct Range { size_t a, end_a, b, end_b; };
struct Match { size_t a, b, count; };

string UnifiedDiff(const Strings& a, const Strings& b) {
  if (a == b) return {};
  std::map<string, std::vector<size_t>> positions;
  for (size_t j = 0; j < b.size(); ++j) positions[b[j]].push_back(j);
  std::vector<Range> pending{{0, a.size(), 0, b.size()}};
  std::vector<Match> matches;
  while (!pending.empty()) {
    const auto r = pending.back();
    pending.pop_back();
    Match best{r.a, r.b, 0};
    std::map<size_t, size_t> previous;
    for (size_t i = r.a; i < r.end_a; ++i) {
      std::map<size_t, size_t> current;
      const auto& indices = positions[a[i]];
      if (b.size() < 200 || indices.size() <= b.size() / 100 + 1) {
        for (auto j : indices) {
          if (j < r.b) continue;
          if (j >= r.end_b) break;
          const auto length = current[j + 1] = previous[j] + 1;
          if (length > best.count) best = {i + 1 - length, j + 1 - length, length};
        }
      }
      previous.swap(current);
    }
    while (best.a > r.a && best.b > r.b && a[best.a - 1] == b[best.b - 1]) {
      --best.a;
      --best.b;
      ++best.count;
    }
    while (best.a + best.count < r.end_a && best.b + best.count < r.end_b &&
           a[best.a + best.count] == b[best.b + best.count]) ++best.count;
    if (!best.count) continue;
    matches.push_back(best);
    if (best.a > r.a && best.b > r.b) pending.push_back({r.a, best.a, r.b, best.b});
    if (best.a + best.count < r.end_a && best.b + best.count < r.end_b)
      pending.push_back({best.a + best.count, r.end_a, best.b + best.count, r.end_b});
  }
  std::ranges::sort(matches, {}, &Match::a);
  matches.push_back({a.size(), b.size(), 0});
  std::vector<Range> edits;
  size_t x = 0, y = 0;
  for (const auto& match : matches) {
    if (match.a != x || match.b != y) edits.push_back({x, match.a, y, match.b});
    x = match.a + match.count;
    y = match.b + match.count;
  }
  auto label = [](size_t start, size_t end) {
    const auto length = end - start;
    return std::to_string(start + (length != 0)) + (length == 1 ? "" : "," + std::to_string(length));
  };
  string diff = "--- original\n+++ emitted\n";
  for (size_t i = 0; i < edits.size();) {
    const auto first = edits[i];
    const auto context = std::min<size_t>(3, first.a);
    x = first.a - context;
    y = first.b - context;
    auto last = i;
    while (last + 1 < edits.size() && edits[last + 1].a <= edits[last].end_a + 6) ++last;
    const auto end_a = std::min(a.size(), edits[last].end_a + 3);
    const auto end_b = std::min(b.size(), edits[last].end_b + 3);
    diff += "@@ -" + label(x, end_a) + " +" + label(y, end_b) + " @@\n";
    for (; i <= last; ++i) {
      const auto edit = edits[i];
      while (x < edit.a) diff += " " + a[x++];
      while (x < edit.end_a) diff += "-" + a[x++];
      for (auto j = edit.b; j < edit.end_b; ++j) diff += "+" + b[j];
    }
    while (x < end_a) diff += " " + a[x++];
  }
  return diff;
}

// Keep the SDK timeout while capturing diagnostics. The outer fixture captures
// stderr and the timed fixture owns command.stdout in a separate directory.
int TimedCommand(const fs::path& directory, const Strings& args) {
  fs::current_path(directory);
  try {
    std::cout << RunChecked(args, 120s);
    fs::remove("command.stdout");
    return 0;
  } catch (const std::runtime_error& error) {
    if (fs::exists("command.stdout")) std::cout << Read("command.stdout");
    if (string(error.what()).starts_with("timeout: ")) std::cerr << "\nTIMEOUT";
    std::cerr << '\n' << error.what() << '\n';
    return 1;
  }
}

struct Suite {
  fs::path self, root, evidence, producer;
  string engine, compiler, disassembler, node, probe;
  Json report;

  bool Logged(const Strings& command, const fs::path& log) const {
    Strings args{self.string(), "--timed-command", root.string()};
    args.insert(args.end(), command.begin(), command.end());
    const auto result = cli_fixture::RunCombined(args);
    Write(log, result.output);
    return result.status == 0;
  }

  string SdkPath(const fs::path& path) const {
    return fs::relative(path, root).generic_string();
  }

  // Preserve the legacy evidence limits separately from the SDK comparison.
  // ReadEvents leaves the probe stream in the caller's isolated workspace.
  static size_t ProbeCharge(const Json& rows) {
    std::ifstream stream("probe.jsonl");
    Require(stream.good(), "missing probe stream");
    size_t charge = 0;
    for (string line; std::getline(stream, line);) {
      const auto length = line.size() + !stream.eof();
      Require(length <= 1024 * 1024, "probe row resource limit");
      if (Json::parse(line).at("type") == "instruction") charge += 4096 + 8 * length;
    }
    Require(stream.eof() && !stream.bad(), "incomplete probe stream");
    std::map<unsigned long long, size_t> counts;
    for (const auto& row : rows)
      Require(++counts[row.at("method").get<unsigned long long>()] <= 65536,
              "round-trip method event resource limit");
    return charge;
  }

  Json RoundTrip(const fs::path& directory, const fs::path& emitted,
                 const isa_oracle::ProbeEvents& original, bool script) const {
    auto failed = [](Json reason) {
      return Json{{"events", Json::array()}, {"mismatches", Json::array({reason})}};
    };
    // Recompile independently at O0, even when the source ABC was optimized.
    const auto scratch = Unique(fs::current_path(), "oracle-");
    const auto input = scratch / "input.js";
    const auto abc = scratch / "recompiled.abc";
    const auto pa = scratch / "recompiled.pa";
    const auto target = directory / "structure";
    const string source = Text(emitted);
    // Only named export aliases in these JS fixtures need syntax adaptation.
    const string adapted = Adapt(source);
    // Never certify a substitution inside arbitrary source text as an export
    // rename. The normal SDK comparison retains the legacy textual adaptation.
    if (source != adapted) {
      static const std::regex export_line(R"re(^\s*export\s*\{\s*[A-Za-z_$][\w$]*(?:\s+as\s+(?:"[A-Za-z_$][\w$]*"|[A-Za-z_$][\w$]*))?(?:\s*,\s*[A-Za-z_$][\w$]*(?:\s+as\s+(?:"[A-Za-z_$][\w$]*"|[A-Za-z_$][\w$]*))?)*\s*,?\s*\}\s*;?\s*$)re");
      std::istringstream lines(source);
      for (string line; std::getline(lines, line);)
        if (Adapt(line) != line && !std::regex_match(line, export_line))
          return failed({{"kind", "source-adaptation"}});
    }
    Write(input, adapted);
    Strings command{compiler};
    if (!script) command.push_back("--module");
    command.insert(command.end(), {"--merge-abc", "--opt-level=0", "--extension=js",
                                   "--record-name=isaOracle", "--source-file=input.js",
                                   "--output=" + SdkPath(abc), SdkPath(input)});
    if (!Logged(command, directory / "compile.log"))
      return failed({{"kind", "compiler"}, {"command", command}});
    if (!Logged({disassembler, SdkPath(abc), SdkPath(pa)}, directory / "disasm.log"))
      return failed({{"kind", "disassembler"}});
    if (!Logged({engine, abc.string(), target.string(), "--debug-artifacts"}, directory / "structure.log"))
      return failed({{"kind", "recompiled-metadata"}});
    const auto original_charge = ProbeCharge(original.rows);
    const auto recompiled = isa_oracle::ReadEvents(target, probe, abc.string());
    if (original_charge + ProbeCharge(recompiled.rows) > 64 * 1024 * 1024)
      return failed({{"kind", "resource"}, {"reason", "round-trip event byte resource limit"}});
    auto events = isa_oracle::CompareEvents(original.keys, recompiled.keys, original.rows, recompiled.rows);
    events["compiler"] = report.at("compiler");
    events["disassembler"] = report.at("disassembler");
    events["command"] = command;
    events["abc"] = CopyArtifact(directory, "round-trip.abc", abc);
    Write(directory / "round-trip.json", events.dump(2) + "\n");
    return events;
  }

  void Record(const fs::path& abc, const fs::path& exported, const fs::path& original,
              const Json& manifest, const Json& record, size_t cases) const {
    if (evidence.empty()) return;
    const auto digest = FileDigest(abc);
    Require(cases > 0 && record.at("source_status") == 0 && manifest.at("sha256") == digest,
            "invalid oracle input: " + abc.string());
    const auto directory = Unique(evidence, "class_initializer_composition-");
    const auto id = record.at("entity").get<unsigned long long>();
    const auto key = std::to_string(id);
    const bool script = record.value("source_language", "") == "javascript-script";
    const auto emitted = exported / record.at("source").get<string>();
    auto version = RunChecked({node, "--version"});
    version.erase(version.find_last_not_of(" \t\n\r") + 1);
    Json provenance{{"schema", 1}, {"writer", DescribeArtifact(self)}, {"producer", DescribeArtifact(producer)},
                    {"engine", DescribeArtifact(engine)}, {"probe", DescribeArtifact(probe)},
                    {"abc", CopyArtifact(directory, "input.abc", abc)},
                    {"manifest", CopyArtifact(directory, "manifest.json", exported / "manifest.json")},
                    {"original", CopyArtifact(directory, "original.js", original)}, {"node_version", version},
                    {"contract", manifest.at("source_contract")}, {"cases", cases},
                    {"exclusions", Json::array()}, {"dependencies", Json::array()}};
    const auto copied = CopyArtifact(directory, key + (script ? ".js" : ".mjs"), emitted);
    const auto subdir = directory / key;
    fs::create_directory(subdir);
    const auto input = isa_oracle::ReadEvents(exported, probe, abc.string());
    const auto trip = RoundTrip(subdir, emitted, input, script);
    Json receipt = nullptr;
    if (fs::exists(subdir / "round-trip.json"))
      receipt = CopyArtifact(directory, key + "-round-trip.json", subdir / "round-trip.json");
    provenance["records"] = Json::array({Json{{"record", id}, {"emitted", copied},
        {"source_mode", script ? "script" : "module"}, {"round_trip_mismatches", trip.at("mismatches")},
        {"round_trip", receipt}}});
    const auto occurrences = directory / "occurrences.jsonl.gz";
    isa_oracle::WriteOccurrences(occurrences, digest, input.rows, Json{{key, trip}});
    provenance["occurrences"] = DescribeArtifact(occurrences);
    Write(directory / "evidence.tmp", provenance.dump(2) + "\n");
    fs::rename(directory / "evidence.tmp", directory / "evidence.json");
  }

  static string Adapt(const string& text) {
    static const std::regex alias(R"re( as "([A-Za-z_$][\w$]*)")re");
    return std::regex_replace(text, alias, " as $1");
  }

  static Json Refusal(const string& name, const Json& row, const Json& expected) {
    Require(row.at("source_status") == 3, name + ": " + row.dump());
    if (name == "computed_shadow")
      Require(row.at("source_failure_domain") == "record_program" && row.at("source_error") == 6, row.dump());
    const auto failure = row.value("source_failure", Json::object());
    const auto causes = failure.value("causes", row.value("source_causes", Json::array()));
    auto chain = Json::array();
    for (const auto& cause : causes) chain.push_back(Json::array({cause.at("domain"), cause.at("value")}));
    Require(chain == expected, name + ": " + row.dump());
    return causes;
  }

  Json Compile(const fs::path& out, const string& name, const string& mode,
               size_t& differentials) const {
    const auto abc = out / (mode + ".abc");
    const auto original = out / "original.mjs";
    const auto exported = out / (mode + "-export");
    auto compile = [&](const fs::path& source, const fs::path& output, const string& suffix) {
      Strings command{compiler, "--module", "--merge-abc", "--record-name=" + name,
                      "--source-file=input.js", "--extension=js", "--output=" + SdkPath(output)};
      if (mode != "default") command.push_back("--opt-level=" + mode.substr(1));
      command.push_back(SdkPath(source));
      const auto log = out / (mode + suffix + ".compile.log");
      Require(Logged(command, log), "compiler failed: " + log.string());
      return command;
    };
    const auto command = compile(out / (name + ".js"), abc, "");
    RunChecked({engine, abc.string(), exported.string(), "--debug-artifacts", "--value-source",
                "--language-source", "--workers", "8"});
    const auto manifest = Json::parse(Read(exported / "manifest.json"));
    Json record;
    for (const auto& candidate : manifest.at("records")) {
      const auto status = candidate.value("source_status", Json(nullptr));
      if (status != 0 && status != 3 && status != 5) continue;
      Require(record.is_null(), "multiple records: " + abc.string());
      record = candidate;
    }
    Require(!record.is_null(), "missing record: " + abc.string());
    const bool published = record.at("source_status") == 0;
    Json result{{"mode", mode}, {"command", command}, {"abc_sha256", FileDigest(abc)}, {"published", published}};
    if (const auto expected = kRefusals.find(name); expected != kRefusals.end()) {
      result["refusal"] = Refusal(name, record, expected->second);
      return result;
    }
    const bool approximate = kApproximate.contains(name);
    Require(record.at("source_status") == (approximate ? 5 : 0), abc.string() + ": " + record.dump());
    auto emitted = exported / record.at(approximate ? "approximate_source" : "source").get<string>();
    if (approximate) {
      Require(Read(emitted).find("APPROXIMATE") != string::npos, emitted.string());
      result["approximate"] = true;
    }
    if (emitted.extension() == ".ets" && (kHandlers.contains(name) || kPrivateStatic.contains(name))) {
      const auto module = out / (mode + "-node.mjs");
      fs::copy_file(emitted, module);
      emitted = module;
    }
    RunChecked({node, "--check", emitted.string()});
    const auto scenarios = Scenarios(name);
    for (const auto& scenario : scenarios) {
      auto observe = [&](const fs::path& path) {
        return RunChecked({node, "--input-type=module", "-e", kClassKeys.contains(name) ? kObserveKey : kObserve,
                           path.string(), scenario});
      };
      const auto before = observe(original);
      const auto after = observe(emitted);
      Require(before == after, abc.string() + " " + scenario + ": " + before + " vs " + after);
      ++differentials;
    }
    if (published) Record(abc, exported, original, manifest, record, scenarios.size());
    const auto adapted = out / (mode + "-emitted.js");
    Write(adapted, Adapt(Text(emitted)));
    const auto recompiled = out / (mode + "-emitted.abc");
    result["recompile"] = compile(adapted, recompiled, "-emitted");
    auto listing = [&](const fs::path& file, const string& side) {
      const auto pa = out / (mode + "-" + side + ".pa");
      const auto log = out / (mode + "-" + side + ".disasm.log");
      Require(Logged({disassembler, SdkPath(file), SdkPath(pa)}, log), "disassembly failed: " + log.string());
      return Assembly(pa);
    };
    const auto before = listing(abc, "original");
    const auto after = listing(recompiled, "emitted");
    result["identical"] = before.lines == after.lines;
    result["methods"] = CompareMethods(before, after);
    Write(out / (mode + ".diff"), UnifiedDiff(before.lines, after.lines));
    return result;
  }

  void Run(const fs::path& fixtures) {
    report = {{"compiler", DescribeArtifact(compiler)}, {"disassembler", DescribeArtifact(disassembler)},
              {"fixtures", Json::array()}};
    std::vector<fs::path> sources;
    if (fs::is_regular_file(fixtures)) sources.push_back(fixtures);
    else {
      for (const auto& entry : fs::directory_iterator(fixtures))
        if (entry.path().extension() == ".js") sources.push_back(entry.path());
      std::ranges::sort(sources);
    }
    size_t published = 0, approximate = 0, refused = 0, differentials = 0, exact = 0;
    for (const auto& source : sources) {
      const auto name = source.stem().string();
      const auto out = root / name;
      Require(fs::create_directory(out), out.string());
      fs::copy_file(source, out / (name + ".js"));
      Write(out / "original.mjs", Text(source));
      Json row{{"fixture", name}, {"compilations", Json::array()}};
      const bool extended = kHandlers.contains(name) || kClassKeys.contains(name) || kPrivateStatic.contains(name);
      published += extended || kPublished.contains(name);
      approximate += kApproximate.contains(name);
      refused += kRefusals.contains(name);
      Strings modes{"default", "O0", "O1"};
      if (extended || kApproximate.contains(name) || name == "class_key_effect" || name == "private_static_handler")
        modes.push_back("O2");
      for (const auto& mode : modes) {
        const auto result = Compile(out, name, mode, differentials);
        exact += result.value("identical", false);
        row["compilations"].push_back(result);
      }
      report["fixtures"].push_back(std::move(row));
    }
    report["node_differentials"] = differentials;
    const auto summary = root / "summary.json";
    Write(summary, report.dump(2) + "\n");
    std::cout << Json{{"fixtures", sources.size()}, {"published", published}, {"approximate", approximate},
                      {"refused", refused}, {"node_differentials", differentials}, {"sdk_exact_records", exact},
                      {"report", summary.string()}} << '\n';
  }
};
}  // namespace

int main(int argc, char** argv) try {
  if (argc >= 4 && string(argv[1]) == "--timed-command")
    return TimedCommand(argv[2], Strings(argv + 3, argv + argc));
  Require(argc == 7, "usage: class_initializer_composition_test engine fixtures output compiler disassembler node");
  const auto engine = fs::absolute(argv[1]);
  const auto fixtures = fs::absolute(argv[2]);
  const auto root = Unique(fs::absolute(argv[3]), "run-");
  fs::path evidence;
  if (const auto* destination = std::getenv("ABCD_ISA_ORACLE_DIR"); destination && *destination)
    evidence = fs::absolute(destination);
  const auto probe = engine.parent_path() / ("isa_coverage_probe" + engine.extension().string());
  Suite suite{fs::absolute(argv[0]), root, evidence, fs::absolute(__FILE__), engine.string(),
              fs::absolute(argv[4]).string(), fs::absolute(argv[5]).string(),
              fs::absolute(argv[6]).string(), probe.string(), {}};
  fs::current_path(root);
  cli_fixture::Workspace workspace;
  suite.Run(fixtures);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "node_evidence.h"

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

constexpr char kSpread[] = R"js(
const symbol = Symbol.for('spread');
function snapshot(v) {
  if (!v || typeof v !== 'object') return v;
  return Reflect.ownKeys(v).map(k => {
    const d = Object.getOwnPropertyDescriptor(v,k);
    if ('value' in d) d.value = snapshot(d.value);
    return [typeof k, String(k), d];
  });
}
function exercise(m, collect, failures) {
  const trace = [], results = [];
  collect(m,results);
  results.push(m.multiple({a:1,fixed:2},{b:3,fixed:4}));
  const source = {
    get p(){trace.push('get:p');return 8;},
    get q(){trace.push('get:q');return 9;}
  };
  results.push(m.ordered(() => {trace.push('first');return 1;},
                         () => {trace.push('source');return source;},
                         () => {trace.push('last');return 2;}));
  for (const failure of failures) {
    try {
      m.ordered(() => {
        trace.push('first');
        if (failure === 'first') throw new RangeError('first');
        return 1;
      }, () => {
        trace.push('source');
        if (failure === 'source') throw new TypeError('source');
        return {get p() {
          trace.push('get');
          if (failure === 'get') throw new SyntaxError('get');
          return 3;
        }};
      }, () => {
        trace.push('last');
        if (failure === 'last') throw new ReferenceError('last');
        return 2;
      });
    } catch (e) { results.push([e.constructor.name,e.message]); }
  }
  Object.defineProperty(Object.prototype,'trap',{configurable:true,set(){trace.push('BAD:setter');}});
  let trap;
  try { trap = Object.getOwnPropertyDescriptor(m.empty({trap:11}),'trap').value; }
  finally { delete Object.prototype.trap; }
  const discarded = m.discarded({get discarded(){trace.push('discarded:get');return 3;}});
  return {results,trace,trap,discarded};
}
const error = {};
const marker = Symbol('marker');

const properties = ['eventId', '__proto__', 'hidden', 'normal', marker, '9'];
const keyLabel = key => typeof key === 'symbol' ? '[symbol]' : key;

function observe(emit, flags, value, failure, sources) {
  const receivers = [];
  const log = [];
  const event = name => {
    log.push(name);
    if (name === failure) throw error;
  };
  const settings = {
    event() { receivers.push(this === settings); event('eventId'); return 'initial event'; },
    get level() { event('level'); return 4; },
    get initial() { event('extParam1'); return 5; },
    get first() { event('first'); return flags & 1; },
    get second() { event('second'); return flags & 2; },
    get third() { event('third'); return flags & 4 ? 'xy' : false; },
  };
  const source = name => {
    if (value !== 'proxy') return value;
    const target = Object.create(null);
    for (const key of properties) Object.defineProperty(target, key, {
      configurable: true,
      enumerable: key !== 'hidden',
      get() { event(`${name}:access:${keyLabel(key)}`); return `${name}:${keyLabel(key)}`; },
    });
    return new Proxy(target, {
      ownKeys(object) { event(`${name}:keys`); return Reflect.ownKeys(object).reverse(); },
      getOwnPropertyDescriptor(object, key) {
        event(`${name}:descriptor:${keyLabel(key)}`);
        return Reflect.getOwnPropertyDescriptor(object, key);
      },
      get(object, key, receiver) {
        event(`${name}:get:${keyLabel(key)}`);
        return Reflect.get(object, key, receiver);
      },
    });
  };
  const inputs = Object.fromEntries(sources.map(name => [name, source(name)]));
  for (const [name, input] of Object.entries(inputs)) Object.defineProperty(inputs, name, {
    get() { event(`get:${name}`); return input; },
  });
  const consumer = {
    get log() {
      event('get:log');
      return function(entry) {
        receivers.push(this === consumer);
        event('call:log');
        return {
          samePrototype: Object.getPrototypeOf(entry) === Object.prototype,
          properties: Reflect.ownKeys(entry).map(key => [keyLabel(key), Object.getOwnPropertyDescriptor(entry, key)]),
        };
      };
    },
  };
  try { return [receivers, log, 'return', emit(settings, inputs, consumer)]; }
  catch (caught) { return [receivers, log, 'throw', caught === error ? 'original' : String(caught)]; }
}

)js";

size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  Require(Read(emitted).find("...") != string::npos, "missing object spread");
  RunChecked({tools.node.string(), "--check", emitted.string()});
  std::ostringstream body;
  body << kSpread;
  if (Observe(tools, source, emitted, "rows.push('f' in old);").at(0) == true) {
    for (const auto* input : {"null", "undefined", "3", "'abc'", "{x:1}", "Object.create({p:2})"}) {
      body << "{const x=" << input << ";rows.push([snapshot(now.f(x)),snapshot(old.f(x))]);}\n";
    }
    body << "const key=Symbol.for('x');rows.push([snapshot(now.f({[key]:8})),snapshot(old.f({[key]:8}))]);";
    const auto rows = Observe(tools, source, emitted, body.str());
    Require(rows.size() == 7, "incomplete constructed spread observations");
    for (const auto& row : rows) Require(row.at(0) == row.at(1), row.dump());
    return rows.size();
  }
  body << "function collect(m,results) {\n";
  for (const auto* input : {"null", "undefined", "0", "false", "'abc'", "{}", "{a:3,b:4}",
                            "{[symbol]:5}", "Object.create({inherited:1})"}) {
    body << "{const x=" << input << ";\n";
    for (const auto* name : {"copy", "empty", "nested", "overwrite"}) {
      body << "results.push(['" << name << "',snapshot(m." << name << "(x))]);\n";
    }
    body << "}\n";
  }
  body << "}\n";
  for (const auto* module : {"now", "old"}) {
    body << "rows.push(exercise(" << module << ",collect,['first','source','get','last']));\n";
  }
  body << "rows.push(Object.getOwnPropertyDescriptor(now.copy({q:4}),'q'));\n";
  const Strings sources{"left", "right", "middle", "last"};
  body << "const sources=" << Json(sources).dump() << ";\n";
  Strings failures{"undefined", "'eventId'", "'level'", "'first'", "'second'", "'third'",
                   "'get:log'", "'call:log'"};
  for (const auto& name : sources) {
    for (const auto& event : {"get:" + name, name + ":keys", name + ":descriptor:__proto__",
                              name + ":get:[symbol]", name + ":access:normal"}) {
      failures.push_back(Json(event).dump());
    }
  }
  Strings labels;
  for (const auto* value : {"undefined", "null", "false", "0", "''", "'ab'", "'proxy'"}) {
    for (int flags = 0; flags < 8; ++flags) {
      for (const auto& failure : failures) {
        labels.push_back(std::to_string(flags) + "," + value + "," + failure);
        body << "{const args=[" << labels.back() << ",sources];"
             << "rows.push([observe(now.emit,...args),observe(old.emit,...args)]);}\n";
      }
    }
  }
  const auto rows = Observe(tools, source, emitted, body.str());
  Require(rows.size() == 3 + labels.size(), "incomplete conditional spread observations");
  for (size_t i : {0, 1}) {
    const auto& result = rows.at(i);
    const auto& trace = result.at("trace");
    Require(result.at("trap") == 11 && std::find(trace.begin(), trace.end(), "BAD:setter") == trace.end(),
            "spread invoked an inherited setter");
    Require(result.at("discarded") == 4 &&
            std::find(trace.begin(), trace.end(), "discarded:get") != trace.end(), "missing discarded getter");
  }
  Require(rows.at(0) == rows.at(1), "spread traces or properties differ: " + source.string());
  const Json descriptor = {{"value",4},{"writable",true},{"enumerable",true},{"configurable",true}};
  Require(rows.at(2) == descriptor, rows.at(2).dump());
  for (size_t i = 0; i < labels.size(); ++i) {
    const auto& pair = rows.at(i + 3);
    for (const auto& side : pair) {
      for (const auto& receiver : side.at(0)) Require(receiver == true, "wrong receiver: " + labels[i]);
    }
    if (pair.at(0) != pair.at(1)) Require(false, labels[i] + ": " + pair.dump());
  }
  return 44 + 1 + labels.size();
}

fs::path Pinned(const char* variable, const char* explicit_path, const fs::path& fallback) {
  const char* path = explicit_path ? explicit_path : std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned SDK tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  const bool sdk_only = argc > 1 && string(argv[argc - 1]) == "--sdk-only";
  if (sdk_only) --argc;
  Require(argc == 8 || argc == 10,
          "usage: object_spread_test engine probe scan decode generated_isa.h fixtures node [pinned_compiler pinned_disasm] [--sdk-only]");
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
  std::set<string> pending{"spread-default.abc", "spread-o0.abc", "spread-o1.abc"};
  for (const string kind : {"copydataproperties_v8", "deprecated_copydataproperties_pref_v8_v8"}) {
    for (const auto* profile : {"dynamic1206", "dynamic2400"}) pending.insert(kind + "-" + profile + ".abc");
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto file = entry.at("path").get<string>();
    Require(pending.erase(file) == 1, entry.dump());
    const auto abc = fixtures / file;
    const auto source = fixtures / entry.at("source").get<string>();
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), file);
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    if (sdk_only) {
      if (entry.at("origin") == "es2abc") Replay(tools, entry, source, fs::absolute(file));
      RunChecked({tools.disassembler.string(), fs::relative(abc).generic_string(), abc.stem().string() + ".pa"});
      continue;
    }
    Probe(tools, abc, entry.at("opcodes"));
    const auto out = fs::absolute("export-" + abc.stem().string());
    const auto record = Recover(tools, abc, out);
    Require(record.at("source_status") == 0, file + record.dump());
    const auto emitted = out / record.at("source").get<string>();
    tools.Record(abc, out, source, Compare(tools, source, emitted),
                 {"V7 CopyDataProperties preserves source accessors instead of invoking getters; "
                  "accessor/Proxy descriptor-vs-value observations are excluded from the Ark equivalence "
                  "claim. Node compares the two native sources only."});
  }
  Require(pending.empty(), "missing spread fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

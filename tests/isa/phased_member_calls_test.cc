// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "node_evidence.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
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

constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const a = await load(process.argv[2]), b = await load(process.argv[3]);
const rows = [];
function encode(key, value) {
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
function staged(m, mode, resultKind) {
  const log = [], sentinel = Object.assign(new RangeError('user failure'), {code: 17});
  const changed = resultKind === 'object' ? {changed: true} : resultKind === 'array' ? ['changed'] :
    resultKind === 'function' ? function changed() {} : 0;
  let reads = 0;
  const camera = {
    [Symbol.toPrimitive]() {
      log.push('coerce'); if (mode === 'coercion') throw sentinel; return 'C';
    },
    get length() { log.push('length'); if (mode === 'length-get') throw sentinel; return 4; }
  };
  const obj = {get cameras() {
    log.push(['cameras', ++reads]); if (mode === 'argument-get') throw sentinel;
    if (mode === 'null' || (mode === 'null-later' && reads === 2)) return null;
    if (mode === 'undefined') return undefined;
    return camera;
  }};
  const base = {get info() {
    log.push('info-get'); if (['callee-get', 'error-get', 'catch-throw'].includes(mode)) throw sentinel;
    if (mode === 'not-callable') return 3;
    return function(...args) {
      log.push(['info-call', this === base, args]); if (mode === 'call') throw sentinel;
    };
  }, get error() {
    log.push('error-get'); if (mode === 'error-get') throw sentinel;
    return function(...args) {
      log.push(['error-call', this === base, args]); if (mode === 'catch-throw') throw sentinel;
    };
  }};
  try {
    const result = m.run(base, obj, 'T', () => {
      log.push('fn'); if (mode === 'fn-throw') throw sentinel; return changed;
    });
    return {log, outcome: result === changed ? ['changed', resultKind] :
      ['initial', Array.isArray(result), result.length]};
  } catch (error) {
    return {log, outcome: ['throw', error.constructor.name, error === sentinel,
      error === sentinel ? error.message : undefined]};
  }
}
async function member(m, name, mode) {
  const log = [], sentinel = new Error('user failure');
  let reads = 0, receiver;
  const result = {[Symbol.toPrimitive]() { log.push(['nested-coercion']); return this.length; }, get length() {
    log.push(['nested-length']);
    if (mode === 'length-get') throw sentinel;
    return 8;
  }};
  const camera = {
    [Symbol.toPrimitive]() {
      log.push(['coercion']);
      if (mode === 'coercion') throw sentinel;
      return 'camera';
    },
    get length() {
      log.push(['length']);
      if (mode === 'length-get') throw sentinel;
      return 4;
    },
    get next() {
      log.push(['get-next']);
      return function(tag) {
        log.push(['next', this === camera, tag]);
        return result;
      };
    }
  };
  const target = Object.defineProperty({}, 'info', {configurable: true, get() {
    log.push(['get-info']);
    if (mode === 'callee-get') throw sentinel;
    if (mode === 'not-callable') return 42;
    return function(tag, message) {
      log.push(['call', this === receiver, tag, message]);
      if (mode === 'call') throw sentinel;
      return message;
    };
  }});
  receiver = target;
  const obj = mode === 'outer-null' ? null : {get cameras() {
    log.push(['get-cameras', ++reads]);
    if (mode === 'argument-get') throw sentinel;
    if (mode === 'replace-callee') Object.defineProperty(target, 'info', {
      configurable: true, value() { log.push(['replacement-called']); return 'wrong'; }
    });
    if (mode === 'null' || (mode === 'null-later' && reads === 2)) return null;
    if (mode === 'undefined') return undefined;
    return camera;
  }};
  const wait = x => {
    log.push(['wait', x]);
    return mode === 'wait-reject' ? Promise.reject(sentinel) : x;
  };
  const container = {get log() {
    log.push(['get-base']); if (mode === 'base-get') throw sentinel; return target;
  }};
  const value = await m[name](name === 'base' ? container : target, obj, 'tag', wait);
  const outcome = value instanceof Error ? ['error', value.constructor.name,
    value === sentinel, value === sentinel ? value.message : undefined] : ['return', value];
  return {outcome, log};
}
function nested(m, mode) {
  const log = [], sentinel = new RangeError('next failure');
  const camera = {
    [Symbol.toPrimitive]() { log.push('coerce'); return 'C'; },
    get next() {
      log.push('next-get');
      if (mode === 'next-missing') return undefined;
      return function(tag) {
        log.push(['next-call', this === camera, tag]);
        if (mode === 'next-throw') throw sentinel;
        return mode === 'result-null' ? null : {length: 3};
      };
    }
  };
  const base = {get info() {
    log.push('info-get');
    return function(...args) { log.push(['info-call', this === base, args]); return 7; };
  }};
  const value = m.nested(base, {get cameras() { log.push('cameras'); return camera; }}, 'T');
  return [value instanceof Error ? [value.constructor.name, value === sentinel] : value, log];
}
function choices(m, bits, failure) {
  const log = [], sentinel = new TypeError('argument failure');
  let tests = 0;
  const base = {get info() {
    log.push('callee');
    return function(tag, value) { log.push(['call', this === base, tag, value]); return value; };
  }};
  const value = m.choices(base, {}, 'tag', () => {
    log.push(['test', tests]); return bits[tests++];
  }, n => {
    log.push(['arg', n]); if (failure === n) throw sentinel;
    return {[Symbol.toPrimitive]() { log.push(['coerce', n]); return n; }};
  });
  return [value instanceof Error ? [value.constructor.name, value === sentinel] : value, log];
}
function optional(m, mode) {
  const log = [], sentinel = new SyntaxError('callback failure');
  const base = {get info() {
    log.push('info-get'); if (mode === 'callee-throw') throw sentinel;
    return function(...args) { log.push(['info-call', this === base, args]); return args[1]; };
  }};
  const cb = mode === 'null' ? null : mode === 'undefined' ? undefined : mode === 'not-callable' ? 3 :
    function(tag) { log.push(['callback', this === undefined, tag]); if (mode === 'argument-throw') throw sentinel; return 6; };
  const value = m.optionalCall(base, {get cameras() { log.push('cameras'); return 'C'; }}, 'T', cb);
  return [value instanceof Error ? [value.constructor.name, value === sentinel] : value, log];
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted,
               size_t minimum) {
  RunChecked({node.string(), "--check", emitted.string()});
  constexpr char kTemplate[] = R"js(
import {readFileSync} from 'node:fs';
const data = readFileSync(process.argv[1]).toString('base64');
console.log(JSON.stringify(Boolean((await import('data:text/javascript;base64,' + data)).template)));
)js";
  const bool has_template = Json::parse(RunChecked({node.string(), "--input-type=module", "-e",
                                                   kTemplate, source.string()})).get<bool>();
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& fn, const string& args) {
    labels.push_back(fn + "(" + args + ")");
    runtime << "{ const args = [" << args << "]; rows.push([await " << fn << "(b, ...args), "
            << "await " << fn << "(a, ...args)]); }\n";
  };
  if (!has_template) {
    for (const string mode : {"'ok'", "'fn-throw'", "'callee-get'", "'argument-get'", "'coercion'",
                              "'length-get'", "'call'", "'not-callable'", "'null'", "'undefined'",
                              "'null-later'", "'error-get'", "'catch-throw'"}) {
      for (const auto* kind : {"'array'", "'object'", "'function'", "'primitive'"}) {
        add("staged", mode + "," + kind);
      }
    }
  } else {
    for (const string name : {"'run'", "'template'", "'base'", "'before'", "'after'", "'nested'"}) {
      for (const auto* mode : {"'ok'", "'base-get'", "'callee-get'", "'argument-get'", "'coercion'",
                               "'length-get'", "'call'", "'not-callable'", "'null'", "'undefined'",
                               "'null-later'", "'outer-null'", "'replace-callee'", "'wait-reject'"}) {
        add("member", name + "," + mode);
      }
    }
    for (const auto* mode : {"'ok'", "'next-missing'", "'next-throw'", "'result-null'"}) {
      add("nested", mode);
    }
    for (const string bits : {"[false,false]", "[false,true]", "[true,false]", "[true,true]"}) {
      for (int failure = 0; failure <= 4; ++failure) add("choices", bits + "," + std::to_string(failure));
    }
    for (const auto* mode : {"'ok'", "'null'", "'undefined'", "'not-callable'",
                             "'argument-throw'", "'callee-throw'"}) {
      add("optional", mode);
    }
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 20 && rows.size() >= minimum,
          "incomplete observations: " + emitted.string());
  for (size_t i = 0; i < rows.size(); ++i) {
    const auto& pair = rows.at(i);
    if (!pair.is_array() || pair.size() != 2 || pair.at(0) != pair.at(1)) {
      Require(false, emitted.string() + " " + labels[i] + ": " + pair.dump());
    }
  }
  return rows.size();
}

fs::path Pinned(const char* variable, const fs::path& fallback) {
  const auto* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned tool: ") + path);
  return fs::canonical(path);
}

void CheckFixtures(const NodeEvidence& tools, const fs::path& root, const fs::path& directory,
                   std::initializer_list<const char*> files) {
  const auto manifest = Json::parse(Read(root / directory / "manifest.json"));
  if (!tools.destination.empty() && fs::is_regular_file(tools.compiler) &&
      fs::is_regular_file(tools.disassembler)) {
    Require(FileDigest(tools.compiler) == manifest.at("compiler_sha256").get<string>(),
            "pinned compiler mismatch");
    Require(FileDigest(tools.disassembler) == manifest.at("disassembler_sha256").get<string>(),
            "pinned disassembler mismatch");
  }

  std::set<fs::path> pending;
  for (auto file : files) pending.insert(directory / file);
  for (const auto& fixture : manifest.at("fixtures")) {
    const fs::path path = fixture.at("path").get<string>();
    Require(pending.erase(path) == 1, "unexpected or duplicate fixture: " + path.string());
    const auto abc = root / path;
    const auto source = root / fixture.at("source").get<string>();
    Require(FileDigest(abc) == fixture.at("sha256").get<string>(), "ABC digest mismatch: " + abc.string());
    Require(FileDigest(source) == fixture.at("source_sha256").get<string>(),
            "source digest mismatch: " + source.string());
    const auto out = fs::absolute(path.stem());
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--workers", "8",
                "--value-source", "--language-source", "--debug-artifacts"});
    const auto report = Json::parse(Read(out / "manifest.json"));
    const auto& records = report.at("records");
    Require(records.is_array() && !records.empty(), "no exported record: " + abc.string());
    const auto& record = records.back();
    if (fixture.contains("refusal") && !fixture.at("refusal").empty()) {
      Require(record.at("source_status") == 3 && !record.contains("source"), record.dump());
      const auto& failure = record.at("source_failure");
      Require(failure.at("causes") == fixture.at("refusal"), record.dump());
      Require(failure.at("call_reference").at("kind") == 1, record.dump());
      continue;
    }
    Require(record.at("source_status") == 0, abc.string() + ": " + record.dump());
    const auto emitted = out / record.at("source").get<string>();
    const auto cases = Compare(tools.node, source, emitted, fixture.value("minimum_cases", size_t{20}));
    tools.Record(abc, out, source, cases);
  }
  Require(pending.empty(), "missing frozen module in manifest");
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: frozen module test: engine probe source_root node");
  const auto root = fs::canonical(argv[3]);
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
      evidence, fs::canonical(argv[0]), fs::canonical(__FILE__), fs::canonical(argv[1]),
      fs::canonical(argv[2]), fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", compiler),
      Pinned("ABCD_PINNED_DISASM", disassembler)};
  cli_fixture::Workspace workspace;
  CheckFixtures(tools, root, "tests/fixtures/isa/phased_member_calls",
                {"calls-O0.abc", "calls-O1.abc", "guarded-O0.abc", "guarded-O1.abc",
                 "staged-O0.abc", "staged-O1.abc"});
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

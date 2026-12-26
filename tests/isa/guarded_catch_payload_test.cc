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
import {pathToFileURL} from 'node:url';
const a = await load(process.argv[2]), b = await import(pathToFileURL(process.argv[3]).href);
const rows = [];
function encode(key, value) {
  if (value === undefined) return {type:'undefined'};
  if (typeof value === 'number' && !Number.isFinite(value)) return {type:'number', value:String(value)};
  if (Object.is(value, -0)) return {type:'number', value:'-0'};
  return value;
}
async function observe(module, name, mode, closeMode) {
  const log = [];
  const user = new WeakSet();
  const error = message => {
    const value = new RangeError(message);
    user.add(value);
    return value;
  };
  const failure = {
    get message() {
      log.push('message:get');
      if (mode === 'message-throws') throw error('message failed');
      return {
        [Symbol.toPrimitive](hint) {
          log.push(['message:coerce', hint]);
          if (mode === 'coercion-throws') throw error('coercion failed');
          return 'detail';
        }
      };
    }
  };
  const thrown = mode === 'undefined' ? undefined : mode === 'null' ? null :
    mode === 'primitive' ? 13 : failure;
  const iterable = (values, label, close) => ({
    [Symbol.iterator]() {
      log.push(label + ':acquire');
      let index = 0;
      return {
        next() {
          log.push(label + ':next');
          if (closeMode === 'next-throws' && label === 'outer') throw error('next failed');
          return index < values.length ? {value: values[index++], done: false} : {done: true};
        },
        get return() {
          log.push(label + ':return:get');
          if (close && closeMode === 'getter-throws') throw error('return getter failed');
          if (close && closeMode === 'missing') return undefined;
          return function() {
            log.push([label + ':return:call', this !== undefined]);
            if (close && closeMode === 'call-throws') throw error('return call failed');
            return close && closeMode === 'primitive-result' ? 7 : {};
          };
        }
      };
    }
  });
  let rows;
  if (name === 'pattern') {
    rows = [iterable([1, 2], 'inner0', true), iterable([3, 4], 'inner1', true)];
  } else if (name === 'asyncPattern') {
    rows = iterable([1, 2], 'inner', true);
  } else {
    rows = iterable([1, 2], 'outer', true);
  }
  const visit = value => {
    log.push(['visit', value]);
    if (mode === 'continue') return false;
    if (mode === 'break') return true;
    if (mode === 'reject' && name.startsWith('async')) return Promise.reject(thrown);
    throw thrown;
  };
  const report = message => log.push(['report', message]);
  let outcome;
  try {
    const value = await module[name](rows, visit, report);
    outcome = ['return', value === undefined ? 'undefined' : value];
  } catch (caught) {
    if (caught === undefined || caught === null || typeof caught !== 'object')
      outcome = ['throw-value', caught === undefined ? 'undefined' : caught];
    else outcome = ['throw', caught.constructor.name, user.has(caught) ? caught.message : null];
  }
  return {log, outcome};
}
)js";

size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted) {
  RunChecked({node.string(), "--check", emitted.string()});
  std::ofstream runtime("observe.mjs", std::ios::binary);
  runtime << kRuntime;
  std::vector<string> labels;
  const auto add = [&](const string& fn, const string& args) {
    labels.push_back(fn + "(" + args + ")");
    runtime << "{ const args = [" << args << "]; rows.push([await " << fn << "(b, ...args), "
            << "await " << fn << "(a, ...args)]); }\n";
  };
  for (const string name : {"'sync'", "'pattern'", "'asyncBody'", "'asyncPattern'"}) {
    for (const auto* mode : {"'continue'", "'break'", "'object'", "'undefined'", "'null'",
                             "'primitive'", "'message-throws'", "'coercion-throws'", "'reject'"}) {
      for (const auto* close : {"'object'", "'missing'", "'getter-throws'", "'call-throws'",
                                "'primitive-result'", "'next-throws'"}) {
        add("observe", name + "," + mode + "," + close);
      }
    }
  }
  runtime << "console.log(JSON.stringify(rows, encode));\n";
  runtime.close();
  Require(runtime.good(), "cannot write observation module");
  const auto rows = Json::parse(RunChecked({node.string(), "observe.mjs",
                                           source.string(), emitted.string()}));
  Require(rows.is_array() && rows.size() == labels.size() && rows.size() >= 40,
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
    if (fixture.contains("refusal")) {
      Require(record.at("source_status") == 3 && !record.contains("source"), record.dump());
      const auto& failure = record.at("source_failure");
      Require(failure.at("causes") == fixture.at("refusal"), record.dump());
      continue;
    }
    Require(record.at("source_status") == 0, abc.string() + ": " + record.dump());
    const auto emitted = out / record.at("source").get<string>();
    const auto cases = Compare(tools.node, source, emitted);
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
  CheckFixtures(tools, root, "tests/fixtures/isa/guarded_catch_payload",
                {"main-O0.abc", "main-O1.abc", "combined-O0.abc", "combined-O1.abc"});
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

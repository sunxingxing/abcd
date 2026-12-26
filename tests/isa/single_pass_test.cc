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
#include <regex>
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

void Write(const fs::path& path, const string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

using Scenarios = std::vector<Json>;

Scenarios MakeScenarios() {
  constexpr const char* policies[]{"missing", "null", "object", "primitive", "noncallable",
                                   "getterThrow", "callThrow"};
  Scenarios cases;
  for (const auto* inner : policies) {
    for (const auto* outer : policies) {
      for (int outer_size : {0, 1, 3}) {
        for (int inner_size : {0, 1, 3}) {
          cases.push_back({{"inner", inner}, {"outer", outer}, {"outerSize", outer_size},
                           {"innerSize", inner_size}});
        }
      }
    }
  }
  for (const auto* inner : policies) {
    for (const auto* outer : policies) {
      cases.push_back({{"inner", inner}, {"outer", outer}, {"bodyThrow", true}});
      cases.push_back({{"inner", inner}, {"outer", outer}, {"reject", true}});
      cases.push_back({{"inner", inner}, {"outer", outer}, {"decision", false}});
    }
  }
  for (const auto* pattern : policies) {
    for (const auto* inner : {"missing", "object", "getterThrow", "primitive"}) {
      for (const auto* outer : {"missing", "object", "callThrow"}) {
        cases.push_back({{"pattern", pattern}, {"inner", inner}, {"outer", outer}});
      }
    }
  }
  for (const string which : {"inner", "outer", "pattern"}) {
    for (const auto* point : {"iterator-get", "next-get", "next-call", "done", "value"}) {
      cases.push_back({{"inner", "object"}, {"outer", "object"}, {"fail", which + ":" + point}});
    }
  }
  for (const auto* payload : {"undefined", "null", "primitive"}) {
    for (const auto* inner : {"getterThrow", "callThrow"}) {
      cases.push_back({{"inner", inner}, {"outer", "callThrow"}, {"payload", payload}, {"bodyThrow", true}});
    }
  }
  cases.push_back({{"inner", "object"}, {"outer", "object"}, {"mutate", true}});
  Require(cases.size() == 694, "incomplete single-pass scenario matrix");
  return cases;
}

// Only target values, iterator traps and the async visitor live in the fixture.
// Keep receiver observations separate from completion so a catch in the
// subject cannot hide an incorrectly bound next, return or iterator method.
string IteratorInputs(const string& name) {
  static const std::set<string> synchronous{
      "onceSync", "allReturn", "allThrow", "nestedTerminal", "stopOnEmpty",
      "observeEmpty", "returnInWhile", "nestedReturn"};
  string text = R"js(
function inputs(options) {
  const log=[], receivers=[], ids=new WeakMap(), errors=new Map();
  let identity=0, outerChanged=false;
  const error=key=>{const e=new Error(key);errors.set(e,key);return e};
  const bodyError=error('body'), failures={outer:error('outer'),inner:error('inner'),pattern:error('pattern')};
  const encode=x=>x===undefined?['undefined']:errors.has(x)?['user',errors.get(x),x.message]:
    x!==null&&(typeof x==='object'||typeof x==='function')?
      (ids.has(x)||ids.set(x,++identity),x instanceof Error?
        ['error-value',x.constructor.name,ids.get(x)]:['identity',ids.get(x)]):x;
  const thrown=e=>errors.has(e)?['throw',encode(e)]:
    e instanceof Error?['error',e.constructor.name]:['throw-value',encode(e)];
  const payload=which=>options.payload==='undefined'?undefined:options.payload==='null'?null:
    options.payload==='primitive'?13:failures[which];
  function iterable(which,values,policy){
    let index=0;
    const receiver={};
    Object.defineProperty(receiver,'next',{get(){
      log.push([which,'next-get']);
      if(options.fail===which+':next-get')throw failures[which];
      return function(){
        receivers.push(this===receiver);
        log.push([which,'next',index]);
        if(options.fail===which+':next-call')throw failures[which];
        const done=index>=values.length,value=values[index++];
        return {
          get done(){
            log.push([which,'done',done]);
            if(options.fail===which+':done')throw failures[which];
            return done;
          },
          get value(){
            log.push([which,'value',encode(value)]);
            if(options.fail===which+':value')throw failures[which];
            return value;
          }
        };
      };
    }});
    Object.defineProperty(receiver,'return',{get(){
      const p=which==='outer'&&outerChanged?'getterThrow':policy;
      log.push([which,'return-get',p]);
      if(p==='getterThrow')throw payload(which);
      if(p==='missing')return undefined;
      if(p==='null')return null;
      if(p==='noncallable')return 7;
      return function(){
        receivers.push(this===receiver);
        log.push([which,'return-call']);
        if(which==='inner'&&options.mutate)outerChanged=true;
        if(p==='callThrow')throw payload(which);
        return p==='primitive'?0:{};
      };
    }});
    const key=which==='outer'&&options.nativeAsync?Symbol.asyncIterator:Symbol.iterator;
    return {get [key](){
      log.push([which,'iterator-get']);
      if(options.fail===which+':iterator-get')throw failures[which];
      const source=this;
      return function(){receivers.push(this===source);log.push([which,'acquire']);return receiver};
    }};
  }
  const xs=iterable('outer',Array.from({length:options.outerSize??3},()=>({})),options.outer);
  const rows=x=>{
    log.push(['rows',encode(x)]);
    return iterable('inner',Array.from({length:options.innerSize??2},()=>)js";
  text += name == "destructured" ? "iterable('pattern',[{},{}],options.pattern ?? 'object')" : "({})";
  text += R"js(),options.inner);
  };
  const value={};
  const visit=(...args)=>{
    log.push(['visit:before',...args.map(encode)]);
    if(options.bodyThrow)throw bodyError;
    const result=options.decision===false?false:value;
)js";
  if (synchronous.contains(name)) {
    text += "return result;";
  } else {
    text += R"js(
    return {then(resolve,reject){
      log.push(['suspend']);
      queueMicrotask(()=>{
        log.push(['visit:after',Boolean(options.reject)]);
        if(options.reject)reject(bodyError);else resolve(result);
      });
    }};
)js";
  }
  return text + "};return {xs,rows,visit,encode,thrown,log,receivers};}\n";
}

constexpr auto kLoad = "import {readFileSync} from 'node:fs';"
                       "const subject=await import('data:text/javascript;base64,'+"
                       "readFileSync(process.argv.at(-1)).toString('base64'));";

Json Exports(const fs::path& node, const fs::path& path) {
  return Json::parse(RunChecked({node.string(), "--input-type=module", "-e",
                               string(kLoad) + "console.log(JSON.stringify(Object.keys(subject)));",
                               path.string()}));
}

std::size_t Compare(const fs::path& node, const fs::path& source, const fs::path& emitted,
                    const Scenarios& scenarios) {
  const auto text = Read(emitted);
  Require(text.find(" of ") != string::npos, "missing for-of: " + emitted.string());
  Require(!std::regex_search(text, std::regex(R"(\.\s*return\s*\()")), "explicit close: " + emitted.string());
  RunChecked({node.string(), "--check", emitted.string()});
  const auto names = Exports(node, source);
  Require(names.is_array() && Exports(node, emitted) == names, "export mismatch: " + emitted.string());
  std::size_t cases = 0;
  for (const auto& key : names) {
    const auto name = key.get<string>();
    const bool for_await = name == "unsupported";
    const string call = "subject[" + key.dump() + "]" +
                        (for_await ? "(x.xs,x.visit)" : "(x.xs,x.rows,x.visit)");
    string program = string(kLoad) + IteratorInputs(name) + "const results=[];\n";
    std::vector<string> labels;
    for (const auto& scenario : scenarios) {
      for (bool native_async : {false, true}) {
        if (native_async && !for_await) continue;
        auto options = scenario;
        options["nativeAsync"] = native_async;
        labels.push_back(options.dump());
        program += "{const x=inputs(" + labels.back() + ");let outcome;"
                   "try{outcome=['return',x.encode(await " + call + ")]}"
                   "catch(e){outcome=x.thrown(e)}results.push([outcome,x.log,x.receivers]);}\n";
      }
    }
    Write("inputs.mjs", program + "console.log(JSON.stringify(results));\n");
    auto observe = [&](const fs::path& path) {
      const auto rows = Json::parse(RunChecked({node.string(), "inputs.mjs", path.string()}));
      Require(rows.is_array() && rows.size() == labels.size(), path.string() + ": " + name);
      for (std::size_t i = 0; i < rows.size(); ++i) {
        for (const auto& receiver : rows[i].at(2)) {
          if (receiver != true) {
            throw std::runtime_error(path.string() + ": wrong receiver " + name + " " + labels[i]);
          }
        }
      }
      return rows;
    };
    const auto expected = observe(source);
    const auto actual = observe(emitted);
    for (std::size_t i = 0; i < labels.size(); ++i) {
      if (actual[i] != expected[i]) {
        throw std::runtime_error(emitted.string() + ": " + name + " " + labels[i] + " expected " +
                                 expected[i].dump() + " observed " + actual[i].dump());
      }
    }
    cases += labels.size();
  }
  Require(cases >= 600, "insufficient comparisons: " + source.string());
  std::cout << source.filename().string() << ": " << cases << " comparisons\n" << std::flush;
  return cases;
}

fs::path Pinned(const char* variable, const fs::path& fallback) {
  const char* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned SDK tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: engine probe source_root node");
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
      evidence, fs::canonical(argv[0]), fs::canonical(__FILE__), fs::canonical(argv[1]), fs::canonical(argv[2]),
      fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", compiler),
      Pinned("ABCD_PINNED_DISASM", disassembler)};
  cli_fixture::Workspace workspace;
  const auto fixtures = root / "tests/fixtures/isa/single_pass";
  const auto manifest = Json::parse(Read(fixtures / "manifest.json"));
  if (!tools.destination.empty() && fs::is_regular_file(tools.compiler) && fs::is_regular_file(tools.disassembler)) {
    Require(FileDigest(tools.compiler) == manifest.at("compiler_sha256").get<string>(), "pinned compiler mismatch");
    Require(FileDigest(tools.disassembler) == manifest.at("disassembler_sha256").get<string>(),
            "pinned disassembler mismatch");
  }
  const auto scenarios = MakeScenarios();
  std::set<string> pending{"exhaustion-O2.abc"};
  for (const string stem : {"once", "variants", "for_await", "nested_return_refused", "exhaustion"}) {
    for (const auto* opt : {"O0", "O1"}) pending.insert(stem + "-" + opt + ".abc");
  }
  for (const auto& entry : manifest.at("fixtures")) {
    const auto abc = root / entry.at("path").get<string>();
    const auto source = root / entry.at("source").get<string>();
    Require(abc.parent_path() == fixtures && pending.erase(abc.filename().string()) == 1, abc.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    const auto out = fs::absolute(abc.stem());
    RunChecked({tools.engine.string(), "decompile", abc.string(), "-o", out.string(), "-j8", "--debug-artifacts"});
    const auto report = Json::parse(Read(out / "manifest.json"));
    Require(report.at("source_contract") == "language_source_v10", abc.string());
    const auto& records = report.at("records");
    Require(records.is_array() && !records.empty(), abc.string());
    const auto& record = records.back();
    Require(record.at("source_status") == 0, record.dump());
    const auto cases = Compare(tools.node, source, out / record.at("source").get<string>(), scenarios);
    tools.Record(abc, out, source, cases);
  }
  Require(pending.empty(), "missing single-pass fixtures");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

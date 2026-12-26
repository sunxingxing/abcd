// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using cli_fixture::Read;
using std::string;
using Json = nlohmann::json;

void Write(const fs::path& path, const string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

struct Tools {
  fs::path engine, node, compiler;
};

string SelectedSource(const string& kind) {
  const bool imported = kind == "module";
  string source = imported ? "import { convert } from \"./dependency.mjs\";\n" : "";
  source += "export function run(base, input, lookup, unit";
  if (!imported) source += ", convert";
  source += ") {\n                        try {\n                            ";
  if (kind == "saved_getter") source += "const cached = lookup.converter;";
  if (kind == "closure") source += "const cached = v => convert(v);";
  source += "\n                            const out = {};\n                            out.value = ";
  if (kind == "parameter" || imported) {
    source += R"(base.method(convert(lookup.read(input, "a") ?? "") / unit.scale))";
  } else {
    const string inner = kind == "late_plain" ? "(0, lookup.converter)" :
                         kind == "late_member" ? "lookup.converter" : "cached";
    source += "base.method({value: unit.choose ? " + inner +
              R"((lookup.read(input, "a") ?? "") / unit.scale : "skipped"}))";
  }
  return source + R"(;
                            return out;
                        } catch (error) { return error; }
                    }
)" + string(20, ' ');
}

struct Sibling {
  string value, outer, before;
};

string SiblingSource(const Sibling& sibling) {
  const auto early = "p.left(p.guard(v = " + sibling.value +
                     ", null) || (p.observe, v === undefined) ? "
                     "(p.observe, undefined) : v[p.pick()](), null)";
  string expression = sibling.outer;
  expression.replace(expression.find("EARLY"), 5, early);
  return "export function run(p, q) {\n"
         "                        let v;\n"
         "                        try { " + sibling.before + " return " + expression + "; }\n"
         "                        catch (error) { return p.fail(error); }\n"
         "                    }\n" + string(20, ' ');
}

fs::path Recover(const Tools& tools, const string& program, const string& kind, int api, int level) {
  Write("original.mjs", program);
  RunChecked({tools.compiler.string(), "--module", "--merge-abc", "--extension=js",
              "--target-api-version=" + std::to_string(api), "--opt-level=" + std::to_string(level),
              "--output=entry.abc", "original.mjs"});
  const auto out = fs::absolute("out");
  RunChecked({tools.engine.string(), fs::absolute("entry.abc").string(), out.string(),
              "--value-source", "--debug-artifacts", "--workers", "8"});
  const auto records = Json::parse(Read(out / "manifest.json")).at("records");
  for (const auto& record : records) {
    const auto& status = record.at("source_status");
    if (status == 2) continue;
    if (kind == "late_plain" && status != 0) {
      Require(status == 5, record.dump());
      const auto emitted = out / record.at("approximate_source").get<string>();
      Require(Read(emitted).find("APPROXIMATE") != string::npos, emitted.string());
      return emitted;
    }
    Require(status == 0, record.dump());
    return out / record.at("source").get<string>();
  }
  throw std::runtime_error("no recoverable record: " + records.dump());
}

// Import this dependency first so the cycle reads convert in its temporal dead zone.
constexpr auto kDependency = R"js(
import {run} from './entry.mjs';
export const events = [];
export const early = run({ get method() { events.push('get method'); return () => {}; } }, null,
    { read() { events.push('unexpected argument'); } }, {}).name;
export let convert;
export function set(value) { convert = value; }
)js";

constexpr const char* kFields[] = {"out", "before", "first", "left", "guard", "produce", "key", "arg",
                          "observe", "pick", "flag", "yes", "no", "end", "last", "x", "test", "fail"};

// Only target objects and their observable traps live in the fixture. C++ emits
// each invocation below, including the failing operation and replacement point.
string SavedObjects() {
  string code = R"js(
function saved(selected,flag,test,fail,replace){
  const effects=[];
  let outReplaced=false;
  function observe(event,result,...args){
    effects.push([event,...args]);
    if(event===fail) throw fault;
    return result;
  }
  const item={get value(){
    return observe('get item.value',function(){return observe('call item.value',marker,this===item)});
  }};
  const input=selected===true?item:selected;
  const catalog={get value(){return observe('get catalog.value',input)}};
  const p={};
  const callbacks={
    out(value){return value},before(){return marker},first(){return marker},left(value){return value},
    guard(value,other){return value===other},produce(){return input},key(){return 'value'},
    pick(){return 'value'},yes(){return marker},no(){return null},end(value){return value},
    last(value){return value},test(){return test},fail(error){return error}
  };
  const fields={flag,observe:undefined,arg:marker,x:marker};
  function field(name){
    Object.defineProperty(p,name,{get(){
      const call=callbacks[name];
      if(!call)return observe('get '+name,fields[name]);
      const event=name==='out'&&outReplaced?'replacement':name;
      return observe('get '+event,function(...args){
        if(replace&&(name==='first'||name==='key'))outReplaced=true;
        return observe('call '+event,call(...args),this===p,...args.map(x=>x===item?'item':x));
      });
    }});
  }
)js";
  for (const string name : kFields) code += "field('" + name + "');";
  return code + "return {p,catalog,effects};}\n";
}

constexpr auto kSelectedObjects = R"js(
function selected(value,fail,nonCallable,choose){
  const effects=[],calls=[];
  function observe(event,result){
    effects.push(event);
    if(event===fail)throw fault;
    return result;
  }
  const base={get method(){
    Object.defineProperty(lookup,'converter',{get(){
      return observe('get late converter',function(input){
        calls.push(['late',this===lookup,this===undefined,input]);
        return observe('call late converter',24);
      });
    }});
    return observe('get method',function(number){
      calls.push(['method',this===base]);
      return observe('call method',number);
    });
  }};
  const lookup={
    get converter(){return observe('get converter',convert)},
    get read(){
      return observe('get read',function(input,key){
        calls.push(['read',this===lookup,input,key]);
        Object.defineProperty(base,'method',{value:()=>observe('late method')});
        set(()=>observe('late callee'));
        return observe('call read',value);
      });
    }
  };
  const unit={get choose(){return observe('choose',choose)},get scale(){return observe('get scale',2)}};
  const convert=nonCallable?null:function(input){
    calls.push(['convert',this===undefined,input]);
    return observe('convert',{[Symbol.toPrimitive](){return observe('coerce',12)}});
  };
  set(convert);
  return {base,value,lookup,unit,convert,effects,calls};
}
)js";

struct Batch {
  string inputs;
  std::vector<string> labels;
  std::vector<Json> values;
};

Batch SavedCases() {
  Batch batch;
  batch.inputs = SavedObjects();
  std::vector<string> failures{"", "get item.value", "call item.value", "get catalog.value"};
  for (const string name : kFields) {
    if (name == "fail") continue;
    failures.push_back("get " + name);
    failures.push_back("call " + name);
  }
  for (const string selected : {"null", "undefined", "true"}) {
    for (const string flag : {"false", "true"}) {
      for (const string test : {"false", "true"}) {
        for (const auto& failure : failures) {
          const string fail = failure.empty() ? "undefined" : Json(failure).dump();
          for (const string replace : {"false", "true"}) {
            const string args = selected + "," + flag + "," + test + "," + fail + "," + replace;
            batch.labels.push_back(args);
            batch.inputs += "{const {p,catalog,effects}=saved(" + args + ");"
                            "try{rows.push([effects,run(p,catalog),undefined])}"
                            "catch(error){rows.push([effects,undefined,error])}}\n";
          }
        }
      }
    }
  }
  return batch;
}

Batch SelectedCases(const string& kind) {
  Batch batch;
  batch.inputs = kSelectedObjects;
  const bool selected = kind != "parameter" && kind != "module";
  std::vector<string> failures{"", "get method", "get read", "call read", "convert",
                               "get scale", "coerce", "call method"};
  if (selected) failures.push_back("choose");
  if (kind.starts_with("late_")) {
    failures.push_back("get late converter");
    failures.push_back("call late converter");
  }
  if (kind == "saved_getter") failures.push_back("get converter");
  for (const string value : {"null", "undefined", "0", "false", "\"\"", "7"}) {
    const auto input = value == "undefined" ? Json("undefined") : Json::parse(value);
    for (const auto& failure : failures) {
      const string fail = failure.empty() ? "undefined" : Json(failure).dump();
      for (const string non_callable : {"false", "true"}) {
        for (const string choose : {"false", "true"}) {
          if (!selected && choose == "false") continue;
          const string args = value + "," + fail + "," + non_callable + "," + choose;
          batch.labels.push_back(args);
          batch.values.push_back(input);
          batch.inputs += "{const x=selected(" + args + ");"
                          "const result=run(x.base,x.value,x.lookup,x.unit,x.convert);"
                          "rows.push([x.effects,result instanceof TypeError?'TypeError':result,x.calls]);}\n";
        }
      }
    }
  }
  return batch;
}

void CheckCalls(const Json& calls, const Json& value, const string& kind, const string& label) {
  const Json converted = value.is_null() || value == "undefined" ? Json("") : value;
  for (const auto& call : calls) {
    const auto& name = call.at(0);
    Json expected;
    if (name == "method") expected = Json::array({"method", true});
    if (name == "read") expected = Json::array({"read", true, value, "a"});
    if (name == "convert") expected = Json::array({"convert", true, converted});
    if (name == "late") expected = Json::array({"late", kind == "late_member", kind != "late_member", converted});
    Require(call == expected, label + " call " + call.dump() + " expected " + expected.dump());
  }
}

Json Observe(const Tools& tools, const fs::path& path, const string& kind, const Batch& batch) {
  Write("entry.mjs", Read(path));
  string imports;
  if (kind == "module") {
    Write("dependency.mjs", kDependency);
    imports = "import {set,early,events} from './dependency.mjs';\n";
  } else {
    imports = "const set=()=>{},early=null,events=[];\n";
  }
  // A new Node process isolates live module bindings for the two subjects.
  Write("inputs.mjs", imports + "import {run} from './entry.mjs';\n"
        "const rows=[],marker={},fault=Symbol('fault');\n" + batch.inputs +
        "console.log(JSON.stringify({early,events,rows},(_,v)=>"
        "v===undefined?'undefined':v===fault?'fault':v===marker?'marker':"
        "v instanceof Error?['error',v.name,v.message]:v));\n");
  const auto result = Json::parse(RunChecked({tools.node.string(), "inputs.mjs"}));
  if (kind == "module") {
    Require(result.at("early") == "ReferenceError", path.string() + ": " + result.at("early").dump());
    Require(result.at("events") == Json::array({"get method"}), result.at("events").dump());
  }
  const auto& rows = result.at("rows");
  Require(rows.is_array() && rows.size() == batch.labels.size(), kind + " observation count");
  if (kind == "saved_siblings") {
    // A newly allocated return value or exception cannot be strictly identical
    // across the two runs. Shared sentinels are encoded before serialization.
    for (const auto& row : rows) {
      Require(row.at(1).is_primitive() && row.at(2).is_primitive(), row.dump());
    }
  } else {
    for (std::size_t i = 0; i < rows.size(); ++i) {
      CheckCalls(rows[i].at(2), batch.values.at(i), kind, kind + "/" + batch.labels[i]);
    }
  }
  return rows;
}

void Compare(const Tools& tools, const string& source, const string& kind, int api, const Batch& batch) {
  for (int level : {0, 1, 2}) {
    cli_fixture::Workspace workspace;
    const auto emitted = Recover(tools, source, kind, api, level);
    const auto expected = Observe(tools, "original.mjs", kind, batch);
    const auto actual = Observe(tools, emitted, kind, batch);
    for (std::size_t i = 0; i < batch.labels.size(); ++i) {
      if (expected[i] != actual[i]) {
        throw std::runtime_error(kind + "/O" + std::to_string(level) + "/" + batch.labels[i] +
                                 ": " + actual[i].dump() + " expected " + expected[i].dump());
      }
    }
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: phase_nested_callees_test engine node");
  fs::path compiler = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/"
                      "ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc";
  if (const char* path = std::getenv("ABCD_ES2ABC"); path && *path) compiler = fs::absolute(path);
  if (!fs::is_regular_file(compiler)) {
    std::cerr << "Missing SDK tool: " << compiler << '\n';
    return 77;
  }
  const Tools tools{fs::canonical(argv[1]), fs::canonical(argv[2]), fs::canonical(compiler)};
  const Sibling siblings[] = {
      {"p.produce(p.key())", "p.out(p.first(), EARLY, p.end(p.flag ? p.yes() : p.no()))", ""},
      {"q[p.key(p.arg)]", "p.out(EARLY, p.last(p.x === (p.flag || (p.observe, p.test()) ? "
                          "(p.observe, p.yes()) : p.no())))", ""},
      {"q[p.key(p.arg)]", "p.out(EARLY, p.end(p.flag ? p.yes() : p.no()))", "p.before();"},
  };
  const auto saved = SavedCases();
  for (const auto& sibling : siblings) {
    Compare(tools, SiblingSource(sibling), "saved_siblings", 24, saved);
  }
  for (const string kind : {"parameter", "module", "saved_getter", "closure", "late_plain", "late_member"}) {
    Compare(tools, SelectedSource(kind), kind, 18, SelectedCases(kind));
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

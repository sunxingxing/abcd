// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "module_entry_input_abc.h"
#include "node_evidence.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <initializer_list>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using cli_fixture::Read;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using isa_oracle::NodeEvidence;
using module_entry::Body;
using module_entry::Encoder;
using module_entry::Layout;
using module_entry::Module;
using std::string;
using Strings = std::vector<string>;

void Write(const fs::path& path, const string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

struct Variant {
  string name, family, source;
  Module module;
  std::vector<unsigned> opcodes;
};

std::vector<Variant> Variants(const Encoder& encoder) {
  std::vector<Variant> variants;
  auto add = [&](const string& name, unsigned arity, const string& family, const string& statement,
                 unsigned locals, auto emit) {
    Module module(encoder);
    module.exports = {"f"};
    module.pool = {"p"};
    module.entry.Op("DEFINEFUNC_IMM8_ID16_IMM8", {0, 1, arity});
    module.entry.Op("STMODULEVAR_IMM8", {0});
    module.entry.Op("RETURNUNDEFINED");
    auto& body = module.Function("f", locals);
    body.arguments = 3 + arity;
    emit(body);
    body.Op("RETURN");
    if (name.starts_with("DEPRECATED_STLEXVAR")) {
      auto& arrow = module.Function("g");
      arrow.kind = module_entry::FunctionKind::kArrow;
      arrow.Op("LDLEXVAR_IMM4_IMM4", {0, 1});
      arrow.Op("RETURN");
    } else if (family == "object") {
      auto& anonymous = module.Function("#*#");
      anonymous.arguments = 4;
      anonymous.Op("LDA_V8", {4});
      anonymous.Op("RETURN");
    }
    string source = "export function f(";
    for (unsigned i = 0; i < arity; ++i) {
      if (i) source += ", ";
      source += "abcd"[i];
    }
    source += ") {\n  " + statement + "\n}\n";
    variants.push_back({name, family, source, std::move(module), {encoder.Opcode(name)}});
  };
  auto single = [&](const string& name, std::initializer_list<unsigned> operands, unsigned arity,
                    const string& family, const string& statement) {
    add(name, arity, family, statement, 1, [&](Body& f) { f.Op(name, operands); });
  };
  single("DEPRECATED_INC_PREF_V8", {4}, 1, "unary", "return ++a;");
  single("DEPRECATED_DEC_PREF_V8", {4}, 1, "unary", "return --a;");
  single("DEPRECATED_NEG_PREF_V8", {4}, 1, "unary", "return -a;");
  single("DEPRECATED_NOT_PREF_V8", {4}, 1, "unary", "return ~a;");
  single("DEPRECATED_TONUMBER_PREF_V8", {4}, 1, "unary", "return +a;");
  single("DEPRECATED_TONUMERIC_PREF_V8", {4}, 1, "unary", "return a++;");
  single("DEPRECATED_CALLARG0_PREF_V8", {4}, 1, "call", "return a();");
  single("DEPRECATED_CALLARG1_PREF_V8_V8", {4, 5}, 2, "call", "return a(b);");
  single("DEPRECATED_CALLARGS2_PREF_V8_V8_V8", {4, 5, 6}, 3, "call", "return a(b, c);");
  single("DEPRECATED_CALLARGS3_PREF_V8_V8_V8_V8", {4, 5, 6, 7}, 4, "call", "return a(b, c, d);");
  single("DEPRECATED_CALLRANGE_PREF_IMM16_V8", {2, 4}, 3, "call", "return a(b, c);");
  single("DEPRECATED_LDOBJBYNAME_PREF_ID32_V8", {2, 4}, 1, "named", "return a.p;");
  single("DEPRECATED_DELOBJPROP_PREF_V8_V8", {4, 5}, 2, "delete", "return delete a[b];");
  single("DEPRECATED_DYNAMICIMPORT_PREF_V8", {4}, 1, "import", "return import(a);");
  add("DEPRECATED_COPYDATAPROPERTIES_PREF_V8_V8", 1, "spread", "return {...a};", 1, [](Body& f) {
    f.Op("CREATEEMPTYOBJECT");
    f.Op("STA_V8", {0});
    f.Op("DEPRECATED_COPYDATAPROPERTIES_PREF_V8_V8", {0, 4});
  });
  add("DEPRECATED_CALLTHISRANGE_PREF_IMM16_V8", 2, "method", "return a.p(b);", 3, [](Body& f) {
    f.Op("DEPRECATED_LDOBJBYNAME_PREF_ID32_V8", {2, 6});
    f.Op("STA_V8", {0});
    f.Op("MOV_V8_V8", {1, 6});
    f.Op("MOV_V8_V8", {2, 7});
    f.Op("DEPRECATED_CALLTHISRANGE_PREF_IMM16_V8", {2, 0});
  });
  add("DEPRECATED_CALLSPREAD_PREF_V8_V8_V8", 2, "spreadcall", "return a.p(...b);", 4, [](Body& f) {
    f.Op("DEPRECATED_LDOBJBYNAME_PREF_ID32_V8", {2, 7});
    f.Op("STA_V8", {0});
    f.Op("MOV_V8_V8", {1, 7});
    f.Op("CREATEEMPTYARRAY_IMM8", {0});
    f.Op("STA_V8", {2});
    f.Op("LDAI_IMM32", {0});
    f.Op("STA_V8", {3});
    f.Op("LDA_V8", {8});
    f.Op("STARRAYSPREAD_V8_V8", {2, 3});
    f.Op("DEPRECATED_CALLSPREAD_PREF_V8_V8_V8", {0, 1, 2});
  });
  for (const string width : {"4", "8", "16"}) {
    const auto store = "DEPRECATED_STLEXVAR_PREF_IMM" + width + "_IMM" + width + "_V8";
    add(store, 1, "unary", "let x = a;\n  const g = () => x;\n  return g();", 1, [&](Body& f) {
      f.Op("NEWLEXENV_IMM8", {2});
      f.Op(store, {0, 1, 4});
      f.Op("DEFINEFUNC_IMM8_ID16_IMM8", {0, 2, 0});
      f.Op("STA_V8", {0});
      f.Op("DEPRECATED_POPLEXENV_PREF_NONE");
      f.Op("CALLARG0_IMM8", {1});
    });
  }
  add("DEPRECATED_GETTEMPLATEOBJECT_PREF_V8", 2, "template", "return a`p${b}p`;", 5, [](Body& f) {
    const string define = "CALLRUNTIME_DEFINEFIELDBYVALUE_PREF_IMM8_V8_V8";
    for (unsigned i : {0u, 1u}) {
      f.Op("CREATEEMPTYARRAY_IMM8", {i});
      f.Op("STA_V8", {i});
    }
    for (unsigned i : {0u, 1u}) {
      f.Op("LDA_STR_ID16", {2});
      f.Op("STA_V8", {2});
      f.Op("LDAI_IMM32", {i});
      f.Op("STA_V8", {3 + i});
      f.Op("LDA_V8", {2});
      f.Op(define, {2 + 4 * i, 3 + i, 0});
      f.Op("LDA_STR_ID16", {2});
      f.Op(define, {4 + 4 * i, 3 + i, 1});
    }
    f.Op("CREATEEMPTYARRAY_IMM8", {10});
    f.Op("STA_V8", {2});
    f.Op("LDA_V8", {0});
    f.Op(define, {11, 3, 2});
    f.Op("LDA_V8", {1});
    f.Op(define, {13, 4, 2});
    f.Op("DEPRECATED_GETTEMPLATEOBJECT_PREF_V8", {2});
    f.Op("STA_V8", {0});
    f.Op("LDA_V8", {8});
    f.Op("CALLARGS2_IMM8_V8_V8", {16, 0, 9});
  });
  for (const string width : {"8", "16"}) {
    const auto store = "STOWNBYNAMEWITHNAMESET_IMM" + width + "_ID16_V8";
    add(store, 1, "object", "return {p: function (x) {\n    return x;\n  }};", 1, [&](Body& f) {
      f.Op("CREATEEMPTYOBJECT");
      f.Op("STA_V8", {0});
      f.Op("DEFINEFUNC_IMM8_ID16_IMM8", {0, 2, 1});
      f.Op(store, {1, 3, 0});
      f.Op("LDA_V8", {0});
    });
  }
  Module script(encoder, 2);
  script.script = true;
  script.pool = {"p", "q", "K", "scriptObservation"};
  script.Function("k").Op("RETURNUNDEFINED");
  auto& entry = script.entry;
  std::vector<unsigned> opcodes;
  for (const string kind : {"LET", "CONST", "CLASS"}) {
    const auto name = "DEPRECATED_ST" + kind + "TOGLOBALRECORD_PREF_ID32";
    const auto index = static_cast<unsigned>(opcodes.size());
    if (kind == "CLASS") entry.Op("DEFINEFUNC_IMM8_ID16_IMM8", {0, 1, 0});
    else entry.Op("LDAI_IMM32", {index + 1});
    entry.Op(name, {index + 2});
    opcodes.push_back(encoder.Opcode(name));
  }
  entry.Op("LDGLOBAL");
  entry.Op("STA_V8", {0});
  entry.Op("CREATEEMPTYARRAY_IMM8", {1});
  entry.Op("STA_V8", {1});
  for (unsigned i : {0u, 1u, 2u}) {
    entry.Op("TRYLDGLOBALBYNAME_IMM8_ID16", {2 + i * 3, 2 + i});
    if (i == 2) entry.Op("TYPEOF_IMM8", {9});
    entry.Op("STOWNBYINDEX_IMM8_V8_IMM16", {3 + i * 3 + (i == 2), 1, i});
  }
  entry.Op("LDA_V8", {1});
  entry.Op("STOBJBYNAME_IMM8_ID16_V8", {12, 5, 0});
  entry.Op("RETURNUNDEFINED");
  variants.push_back({"DEPRECATED_GLOBAL_RECORDS", "script",
                      "\"use strict\";\nlet p = 1;\nconst q = 2;\nlet K = function k() {};\n"
                      "globalThis.scriptObservation = [p, q, typeof K];\n", std::move(script), opcodes});
  return variants;
}

Strings Inputs(const string& family) {
  if (family == "unary") return {
      "0", "-0", "1", "-1", "2147483647", "-2147483648", "1.5", "NaN", "Infinity", "'7'", "''",
      "'x'", "true", "null", "undefined", "10n", "-1n", "{valueOf(){trace.push('valueOf');return 3}}",
      "{valueOf(){throw new RangeError('v')}}", "Symbol('s')"};
  if (family == "call") return {
      "recorder", "recorder,1", "recorder,1,'x'", "recorder,undefined,null,3n", "recorder,{},[],5",
      "thrower,1,2,3", "1,2,3,4", "undefined", "null,1", "{},1,2", "class C {},1", "Math.max,4,9,2"};
  if (family == "named") return {
      "{p:1}", "{get p(){trace.push(['get',this.q]);return 2},q:'q'}", "Object.create({p:3})",
      "{}", "null", "undefined", "1", "'s'", "logged({p:4})", "{get p(){throw new RangeError('v')}}", "[1]"};
  if (family == "delete") return {
      "{x:1},'x'", "{x:1},'y'", "Object.freeze({x:1}),'x'", "null,'x'", "undefined,'x'", "[1,2],0",
      "[1,2],'length'", "'s',0", "1,'x'", "logged({x:1}),'x'",
      "{x:1},{toString(){trace.push('key');return 'x'}}", "{},{toString(){throw new RangeError('v')}}",
      "{[Symbol.iterator]:1},Symbol.iterator", "Object.defineProperty({},Symbol.iterator,{value:1}),Symbol.iterator"};
  if (family == "import") return {
      "'node:path'", "'node:missing-module'", "{toString(){trace.push('specifier');return 'node:os'}}",
      "{toString(){throw new RangeError('v')}}", "Symbol('s')", "undefined"};
  if (family == "spread") return {
      "{x:1,y:2}", "null", "undefined", "'ab'", "[1,2]", "1", "{[key]:1,z:3}",
      "{get x(){trace.push('get');return 5}}", "logged({x:1,y:2})", "{get x(){throw new RangeError('v')}}",
      "Object.defineProperty({v:1},'hidden',{value:2,enumerable:false})",
      R"js(JSON.parse('{"__proto__": {"z": 1}}'))js"};
  if (family == "method") return {
      "o,1", "getter,2", "{p:1},3", "{},4", "null,5", "undefined,6", "'str',7",
      "{p(){throw new RangeError('v')}},8", "logged({p(x){return x*2}}),9"};
  if (family == "spreadcall") return {
      "o,[1,2]", "o,[]", "o,'ab'", "o,iterable", "o,[,3]", "o,null", "o,5", "null,[1]", "{p:1},[1]",
      "{get p(){trace.push('get');return o.p}},[4]", "o,{[Symbol.iterator](){throw new RangeError('v')}}"};
  if (family == "template") return {
      "tag,1", "tag,'x'", "tag,undefined", "tag,{}", "site,1", "site,2", "s=>s.length,3",
      "null,1", "undefined,1", "()=>{throw new RangeError('v')},1"};
  if (family == "object") return {"1", "'x'", "undefined", "{}"};
  throw std::invalid_argument("unknown family: " + family);
}

string Objects(const string& family) {
  string text;
  if (family == "call") text += R"js(
    function recorder(...args){trace.push([this===undefined,this===globalThis,args.length,...args]);return args.length}
    const thrower=()=>{throw new RangeError('v')};
)js";
  if (family == "method" || family == "spreadcall") text += R"js(
    const o={p(...args){trace.push(['p',this===o,...args]);return args.length}};
    const getter={get p(){trace.push('get');return function(...args){trace.push(['call',this===getter,...args]);return 7}}};
    const iterable={*[Symbol.iterator](){trace.push('next');yield 1;trace.push('next');yield 2}};
)js";
  if (family == "template") text += R"js(
    const tag=(strings,...values)=>{
      trace.push([strings.slice(),strings.raw.slice(),Array.isArray(strings),Object.isFrozen(strings),
        Object.isFrozen(strings.raw),Object.keys(strings).join(),values.length,...values.map(describe)]);
      return values[0];
    };
    const site=strings=>{trace.push(first===undefined?'first':first===strings);first ??= strings};
)js";
  if (family == "named" || family == "delete" || family == "spread" || family == "method") {
    text += "const logged=target=>new Proxy(target,{";
    for (const string trap : {"get", "has", "ownKeys", "deleteProperty", "getOwnPropertyDescriptor"}) {
      text += trap + "(...args){trace.push(['" + trap + "',typeof args[1]==='symbol'?'symbol':args[1]]);"
              "return Reflect." + trap + "(...args)},";
    }
    text += "});\n";
  }
  return text;
}

Json Observe(const fs::path& node, const fs::path& path, const string& family, const Strings& inputs) {
  // Keep one module instance per subject for template identity, with fresh
  // arguments for each invocation. Preserve values JSON would omit or coerce.
  string text = R"js(
    import {readFileSync} from 'node:fs';
    const {f}=await import('data:text/javascript;base64,'+readFileSync(process.argv[2]).toString('base64'));
    const key=Symbol('s'),rows=[];
    let first;
    const describe=v=>typeof v==='bigint'?String(v)+'n':Object.is(v,-0)?'-0':v;
    const encode=(_,v)=>v===undefined?{type:'undefined'}:typeof v==='bigint'?{bigint:String(v)}:
      typeof v==='number'&&!Number.isFinite(v)?{number:String(v)}:Object.is(v,-0)?{number:'-0'}:v;
)js";
  const auto objects = Objects(family);
  for (const auto& input : inputs) {
    text += "{const trace=[];\n" + objects + "const args=[" + input + "];\n";
    text += R"js(
      let output,error,settled;
      try{output=f(...args)}catch(e){error=[e.name,e.message==='v'?'v':'']}
      if(output instanceof Promise){
        const pending=output;
        output='promise';
        settled=await pending.then(v=>['fulfilled',Object.keys(v).sort().join()],
          e=>['rejected',e?.name??typeof e,e?.message==='v'?'v':'']);
      }
)js";
    if (family == "object") text += R"js(
      if(output && typeof output==='object'){
        output=JSON.stringify(Reflect.ownKeys(output).map(k=>{
          const d=Object.getOwnPropertyDescriptor(output,k),v=d.value;
          return [String(k),d.writable,d.enumerable,d.configurable,typeof v,
                  typeof v==='function'?[v.name,v.length,describe(v(...args))]:describe(v)];
        }));
      }
)js";
    text += R"js(
      const passed=args.findIndex(a=>((typeof a==='object'&&a!==null)||typeof a==='symbol')&&a===output);
      const value=passed>=0?'argument '+passed:describe(output);
)js";
    if (family == "spread") {
      text += "const symbols=output&&Object.getOwnPropertySymbols(output).map(s=>[s===key,output[s]]);"
              "rows.push({value,error,settled,trace,symbols});}\n";
    } else {
      text += "rows.push({value,error,settled,trace});}\n";
    }
  }
  Write("inputs.mjs", text + "console.log(JSON.stringify(rows,encode));\n");
  const auto rows = Json::parse(RunChecked({node.string(), "inputs.mjs", path.string()}));
  Require(rows.is_array() && rows.size() == inputs.size(), path.string() + ": missing observations");
  return rows;
}

std::size_t Compare(const fs::path& node, const fs::path& scripts, const fs::path& source,
                    const fs::path& emitted, const string& family) {
  RunChecked({node.string(), "--check", emitted.string()});
  if (family == "script") {
    const auto result = Json::parse(RunChecked({scripts.string(), "--deprecated-records", node.string(),
                                               source.string(), emitted.string()}));
    Require(result.at("cases") == 5, result.dump());
    return 5;
  }
  const auto inputs = Inputs(family);
  const auto expected = Observe(node, source, family, inputs);
  const auto actual = Observe(node, emitted, family, inputs);
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    Require(actual[i] == expected[i], emitted.string() + "/" + inputs[i] + ": " + actual[i].dump() +
                                       " expected " + expected[i].dump());
  }
  return inputs.size();
}

string Lower(string value) {
  for (auto& c : value) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return value;
}

constexpr auto kFixtures = "tests/fixtures/isa/deprecated_source/";

void Generate(const fs::path& root, const fs::path& output, std::vector<Variant>& variants) {
  Require(fs::create_directories(output), "expected a new output directory: " + output.string());
  auto registry = Json::parse(Read(root / "tests/isa/coverage_manifest.json"));
  auto& fixtures = registry.at("fixtures");
  for (auto it = fixtures.begin(); it != fixtures.end();) {
    if (it->at("path").get<string>().starts_with(kFixtures)) it = fixtures.erase(it);
    else ++it;
  }
  auto& producers = registry.at("oracle_producers");
  const string test = "isa_deprecated_source_test";
  for (auto it = producers.begin(); it != producers.end();) {
    if (it->at("test") == test) it = producers.erase(it);
    else ++it;
  }
  producers.push_back({{"test", test}, {"producer", "tests/isa/deprecated_source_test.cc"}});
  Json entries = Json::array();
  for (auto& variant : variants) {
    const string stem = Lower(variant.name);
    const auto source = stem + ".js";
    Write(output / source, variant.source);
    for (const string profile : {"DYNAMIC1206", "DYNAMIC2400"}) {
      variant.module.modern = profile == "DYNAMIC2400";
      const auto file = stem + "-" + Lower(profile) + ".abc";
      Write(output / file, Layout::Build(variant.module));
      const auto digest = FileDigest(output / file);
      entries.push_back({{"path", file}, {"sha256", digest}, {"source", source},
                         {"source_sha256", FileDigest(output / source)}, {"origin", "constructed"},
                         {"variant", variant.name}, {"family", variant.family},
                         {"profile", profile}, {"opcodes", variant.opcodes}});
      fixtures.push_back({{"path", kFixtures + file}, {"sha256", digest}, {"opcodes", variant.opcodes},
                          {"classification", "Unmeasured"}, {"oracles", Json::object()},
                          {"note", "Classification comes from executed occurrence evidence, never this registration."}});
    }
  }
  Write(output / "manifest.json", Json{{"fixtures", entries}}.dump(1) + "\n");
  Write(output / "coverage_manifest.json", registry.dump(2) + "\n");
}

void Verify(const NodeEvidence& tools, const fs::path& scripts, const fs::path& fixtures,
            std::vector<Variant>& variants) {
  const auto manifest = Json::parse(Read(fixtures / "manifest.json"));
  std::map<string, Variant*> pending;
  for (auto& variant : variants) {
    for (const string profile : {"DYNAMIC1206", "DYNAMIC2400"}) {
      const auto file = Lower(variant.name + "-" + profile) + ".abc";
      Require(pending.emplace(file, &variant).second, "duplicate variant: " + file);
    }
  }
  for (const auto& entry : manifest.at("fixtures")) {
    const auto file = entry.at("path").get<string>();
    const auto it = pending.find(file);
    Require(it != pending.end(), "unexpected or duplicate fixture: " + file);
    auto& variant = *it->second;
    pending.erase(it);
    const string profile = file.ends_with("-dynamic2400.abc") ? "DYNAMIC2400" : "DYNAMIC1206";
    const string source_name = Lower(variant.name) + ".js";
    Require(entry.at("profile") == profile && entry.at("variant") == variant.name &&
            entry.at("family") == variant.family && entry.at("source") == source_name &&
            entry.at("opcodes") == Json(variant.opcodes), entry.dump());
    const auto source = fixtures / source_name;
    const auto abc = fixtures / file;
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(), source.string());
    Require(FileDigest(abc) == entry.at("sha256").get<string>(), abc.string());
    Require(Read(source) == variant.source, "source mismatch: " + source.string());
    variant.module.modern = profile == "DYNAMIC2400";
    Require(Layout::Build(variant.module) == Read(abc), "ABC mismatch: " + file);

    const auto out = fs::absolute(abc.stem());
    RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source", "--debug-artifacts"});
    const auto records = Json::parse(Read(out / "manifest.json")).at("records");
    const Json* complete = nullptr;
    for (const auto& record : records) {
      if (record.at("source_status") == 2) continue;
      Require(!complete && record.at("source_status") == 0, file + ": " + record.dump());
      complete = &record;
    }
    Require(complete, "missing record: " + file);
    const auto emitted = out / complete->at("source").get<string>();
    const auto cases = Compare(tools.node, scripts, source, emitted, variant.family);
    if (variant.family == "script") tools.Record(abc, out, source, cases, {}, {scripts});
    else tools.Record(abc, out, source, cases);
  }
  Require(pending.empty(), "missing deprecated instruction fixtures");
}

fs::path Pinned(const char* variable, const fs::path& fallback) {
  const char* path = std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned SDK tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  const bool generate = argc == 9 && string(argv[7]) == "--generate";
  Require(argc == 7 || generate, "usage: engine probe source_root node generated_isa.h global_scripts_test "
                                 "[--generate new_directory]");
  const auto output = generate ? fs::absolute(argv[8]) : fs::path{};
  const auto header = fs::canonical(argv[5]);
  const auto scripts = fs::canonical(argv[6]);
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
  const auto catalog = isa_oracle::ReadCatalog(tools.probe.string(), header);
  const Encoder encoder(catalog);
  auto variants = Variants(encoder);
  if (generate) Generate(root, output, variants);
  else Verify(tools, scripts, root / kFixtures, variants);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

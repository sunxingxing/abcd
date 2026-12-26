// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "node_evidence.h"
#include "module_entry_input_abc.h"

#include <algorithm>
#include <iterator>
#include <chrono>
#include <regex>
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
using native_frame::Encoder;

void Write(const fs::path& path, const string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

Json Recover(const NodeEvidence& tools, const fs::path& abc, const fs::path& out) {
  RunChecked({tools.engine.string(), abc.string(), out.string(), "--debug-artifacts", "--workers", "8"});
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

constexpr char kNormal[] = "CREATEOBJECTWITHEXCLUDEDKEYS_IMM8_V8_V8";
constexpr char kWide[] = "WIDE_CREATEOBJECTWITHEXCLUDEDKEYS_PREF_IMM16_V8_V8";

string Specimen(const Encoder& encoder, const string& kind, const string& profile, bool guarded = true) {
  Require(profile == "DYNAMIC1206" || profile == "DYNAMIC2400", profile);
  const bool dynamic = kind == "dynamic";
  Require(dynamic || kind == kNormal || kind == kWide, kind);
  module_entry::Module module(encoder);
  module.modern = profile == "DYNAMIC2400";
  module.entry.Op("DEFINEFUNC_IMM8_ID16_IMM8", {0,1,dynamic ? 2u : 1u});
  module.entry.Op("STMODULEVAR_IMM8", {0});
  module.entry.Op("RETURNUNDEFINED");
  module.exports.push_back(dynamic ? "dynamic" : "f");
  auto& f = module.Function(module.exports.front(), dynamic ? 8 : 2);
  f.arguments = dynamic ? 5 : 4;
  if (dynamic) f.Op("MOV_V8_V8", {0,11});
  std::vector<size_t> guards;
  if (guarded) {
    f.Op("LDNULL");
    f.Op("STRICTNOTEQ_IMM8_V8", {0,dynamic ? 0u : 5u});
    guards.push_back(f.Branch("JEQZ_IMM8"));
    f.Op("LDUNDEFINED");
    f.Op("STRICTNOTEQ_IMM8_V8", {1,dynamic ? 0u : 5u});
    guards.push_back(f.Branch("JEQZ_IMM8"));
  }
  if (dynamic) {
    module.pool = {""};
    f.Op("LDA_V8", {12});
    f.Op("CALLARG0_IMM8", {2});
    f.Op("STA_V8", {1});
    f.Op("LDA_STR_ID16", {2});
    f.Op("STA_V8", {2});
    f.Op("LDA_V8", {1});
    f.Op("ADD2_IMM8_V8", {3,2});
    f.Op("STA_V8", {3});
    f.Op("LDA_V8", {3});
    f.Op("LDOBJBYVALUE_IMM8_V8", {4,0});
    f.Op("STA_V8", {4});
    f.Op(kNormal, {0,0,3});
    f.Op("STA_V8", {5});
    f.Op("CREATEEMPTYARRAY_IMM8", {6});
    f.Op("STA_V8", {6});
    f.Op("LDA_V8", {4});
    f.Op("STOWNBYINDEX_IMM8_V8_IMM16", {7,6,0});
    f.Op("LDA_V8", {5});
    f.Op("STOWNBYINDEX_IMM8_V8_IMM16", {9,6,1});
    f.Op("LDA_V8", {6});
  } else {
    f.Op("LDUNDEFINED");
    f.Op("STA_V8", {0});
    f.Op(kind, {0,5,0});
  }
  f.Op("RETURN");
  for (const auto guard : guards) f.Resume(guard);
  f.Op("THROW_PATTERNNONCOERCIBLE_PREF_NONE");
  return module_entry::Layout::Build(module);
}

constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
const load = p => import('data:text/javascript;base64,' + readFileSync(p).toString('base64'));
const [old,now,effectful,handler,recoveredEffectful] = await Promise.all(process.argv.slice(2).map(load));
const rows = [], identities = [], symbols = new Map();
function encode(key,v) {
  if (v === undefined) return {type:'undefined'};
  if (typeof v === 'symbol') {
    if (!symbols.has(v)) symbols.set(v,symbols.size);
    return {symbol:symbols.get(v)};
  }
  if (typeof v === 'number' && (!Number.isFinite(v) || Object.is(v,-0))) return {number:String(v),negative:Object.is(v,-0)};
  if (v && typeof v === 'object' && Object.getOwnPropertySymbols(v).length)
    return {entries:Reflect.ownKeys(v).map(k=>[k,v[k]])};
  return v;
}
function thrown(f) {
  try { f(); return false; } catch(e) { return e instanceof TypeError; }
}
function attempt(f) {
  try { return f(); } catch(e) { return e.constructor.name; }
}
)js";

struct Checks {
  std::ostringstream body;
  // A null expectation denotes a differential pair.
  std::vector<Json> expected;
  Checks() { body << kRuntime; }

  void Expect(const string& expr, const Json& value) {
    body << "rows.push(" << expr << ");\n";
    expected.push_back(value);
  }
  void Pair(const string& first, const string& second) {
    Expect("[" + first + "," + second + "]", nullptr);
  }
  void Nullish(const string& name) {
    for (const string value : {"null","undefined"}) for (const string m : {"old","now"}) {
      Expect("thrown(()=>" + m + "." + name + "(" + value + "))", true);
    }
  }
  Json Run(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted,
           const Strings& extra = {}, size_t different = string::npos) {
    body << "console.log(JSON.stringify({rows,identities},encode));\n";
    Write("observe.mjs", body.str());
    Strings command{tools.node.string(),"observe.mjs",source.string(),emitted.string()};
    command.insert(command.end(),extra.begin(),extra.end());
    const auto result = Json::parse(RunChecked(command));
    for (const auto& same : result.at("identities")) Require(same == true, "wrong receiver or thrown identity");
    const auto& rows = result.at("rows");
    Require(rows.is_array() && rows.size() == expected.size(), "incomplete rest observations");
    for (size_t i = 0; i < rows.size(); ++i) {
      const auto& row = rows.at(i);
      const bool same = expected[i].is_null() ? row.at(0) == row.at(1) : row == expected[i];
      const bool should_match = i != different;
      if (same != should_match) {
        Require(false, source.string() + " observation " + std::to_string(i) + ": " + row.dump());
      }
    }
    return rows;
  }
};

size_t Compare(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  Checks c;
  const auto stem = source.stem().string();
  if (stem == "dynamic") {
    c.body << R"js(
function run(m) {
  const trace=[];
  const input={get a(){trace.push('get:a');return 1;},get b(){trace.push('get:b');return 2;},undefined:9};
  const result=m.dynamic(input,()=>{
    trace.push('hook');
    return {[Symbol.toPrimitive](hint){trace.push('key:'+hint);return 'a';}};
  });
  return {result,trace};
}
function guard(m) {
  let called=false, same=false;
  const type=thrown(()=>m.dynamic(null,()=>{called=true;return 'a';}));
  const marker={error:true};
  try {m.dynamic({},()=>{throw marker;});} catch(e) {same=e===marker;}
  return [type,called,same,m.dynamic.length];
}
)js";
    c.Pair("run(now)","run(old)");
    for (const string key : {"'a'","'b'","'undefined'","''","0","undefined"}) {
      const auto call = ".dynamic({a:1,b:2,0:3,undefined:4},()=>" + key + ")";
      c.Pair("now" + call,"old" + call);
    }
    for (const string m : {"old","now"}) c.Expect("guard(" + m + ")",Json::array({true,false,true,2}));
    c.Run(tools,source,emitted);
    return 13;
  }
  if (stem.starts_with("wide") || stem.starts_with("scale")) {
    const auto text = Read(source);
    const std::regex key("k[0-9]+");
    const auto count = std::distance(std::sregex_iterator(text.begin(),text.end(),key),std::sregex_iterator()) / 2;
    Json indices = Json::array();
    for (int i = 0; i < count; ++i) indices.push_back(i);
    c.body << "const indices=" << indices.dump() << ";\n" << R"js(
function run(m) {
  const trace=[],input={tail:17};
  for (const i of indices) Object.defineProperty(input,'k'+i,{enumerable:true,configurable:true,
    get(){trace.push(i);identities.push(this===input);return i;}});
  return {result:m.wide(input),trace};
}
)js";
    c.Pair("run(now)","run(old)");
    c.Nullish("wide");
    const auto rows = c.Run(tools,source,emitted);
    for (const auto& side : rows.at(0)) Require(side.at("trace") == indices,"rest getter order");
    return 5;
  }
  if (stem == "constructed") {
    for (const auto* value : {"null","undefined","3","false","'abc'","{}","{a:1}","Object.create({inherited:2})"}) {
      c.body << "{const x=" << value << ";\n";
      c.Pair("attempt(()=>old.f(x))","attempt(()=>now.f(x))");
      c.body << "}\n";
    }
    c.Run(tools,source,emitted);
    return 8;
  }
  Require(stem == "rest",stem);
  c.body << R"js(
const symbol=Symbol.for('rest');
function exercise(m,collect,failures) {
  const results=[],trace=[];
  collect(m,results);
  for (const throwing of failures) {
    const get=k=>{trace.push(k);if(throwing===k)throw new RangeError(k);return k==='a'?1:k==='b'?2:3;};
    const source={get a(){return get('a');},get b(){return get('b');},get c(){return get('c');}};
    try { results.push(m.pick(source)); } catch(e) { results.push([e.constructor.name,e.message]); }
  }
  return {results,trace};
}
function markerThrown(m,marker) {
  try {m.pick({get a(){throw marker;}});return false;} catch(e) {return Object.is(e,marker);}
}
function setter() {
  let count=0;
  Object.defineProperty(Object.prototype,'restTrap',{configurable:true,set(){++count;}});
  try {return [now.only({restTrap:3}).restTrap,count];} finally {delete Object.prototype.restTrap;}
}
)js";
  c.body << "function collect(m,results){\n";
  for (const auto* value : {"null","undefined","3","false","'abc'","{}","{a:1,b:2,c:3}",
                            "Object.create({a:2})","{[symbol]:4,a:1}"}) {
    c.body << "{const x=" << value << ";\n";
    for (const auto* name : {"pick","assign","only","computed","copied"}) {
      c.body << "results.push(['" << name << "',attempt(()=>m." << name << "(x))]);\n";
    }
    c.body << "}\n";
  }
  c.body << "}\n";
  const string args = ",collect,['','a','b','c'])";
  c.Pair("exercise(now" + args,"exercise(old" + args);
  for (const auto* marker : {"null","undefined","0","Symbol.for('thrown')","{marker:1}"}) {
    c.body << "{const marker=" << marker << ";\n";
    c.Expect("markerThrown(old,marker)",true);
    c.Expect("markerThrown(now,marker)",true);
    c.body << "}\n";
  }
  c.Expect("Object.getOwnPropertyDescriptor(now.only({x:1}),'x')",
           Json{{"value",1},{"writable",true},{"enumerable",true},{"configurable",true}});
  c.Expect("setter()",Json::array({3,0}));
  c.Run(tools,source,emitted);
  return 57;
}

fs::path Compile(const NodeEvidence& tools, const fs::path& source, const string& stem,
                 const Strings& options, bool refuse = false) {
  Strings command{tools.compiler.string(), "--module", "--merge-abc"};
  command.insert(command.end(), options.begin(), options.end());
  const auto abc = stem + ".abc";
  command.insert(command.end(), {"--output=" + abc,fs::relative(source).generic_string()});
  RunChecked(command);
  const auto out = fs::absolute(stem);
  const auto record = Recover(tools, fs::absolute(abc), out);
  if (refuse) {
    Require(record.at("source_status") != 0, record.dump());
    return {};
  }
  Require(record.at("source_status") == 0, record.dump());
  return out / record.at("source").get<string>();
}

void PrivateCells(const NodeEvidence& tools) {
  struct Program { string name, text; bool complete; };
  const Program programs[]{
      {"normal", R"js(export function run(source = {}) {
   const {first = false, second = false, ...rest} = source;
   return [first, () => second, rest];
  })js", true},
      {"phased", R"js(export async function run(source = {}) {
   const {first = false, second = false, ...rest} = source;
   await 0;
   return [first, () => second, rest];
  })js", true},
      {"observed", R"js(export function run(source, register) {
   const get = () => second;
   register(get);
   var {first = false, second = false, ...rest} = source;
   return [first, get, rest];
  })js", false},
      {"caught", R"js(export function run(source, register) {
   var second;
   const get = () => second;
   register(get);
   try {
    var {first = false, second = false, ...rest} = source;
    return [first, get, rest];
   } catch (error) { return get(); }
  })js", false}};
  constexpr char observe[] = R"js(
const marker = Symbol('get failed');
const symbol = Symbol('enumerable tail');
const observe = async (run, value, failure) => {
 const events = [];
 let capture;
 const register = get => { capture = get; };
 const input = {};
 for (const [key, result] of [['first', undefined], ['second', value], ['tail', 8], [symbol, 9]]) {
  Object.defineProperty(input, key, {enumerable: true, get() {
   identities.push(this === input);
   events.push(key);
   if (key === 'tail' && capture) events.push(['captured', capture()]);
   if (key === failure) throw marker;
   return result;
  }});
 }
 try {
  const output = await run(input, register);
  if (!Array.isArray(output)) return {events, caught: output};
  const [first, get, rest] = output;
  return {events, first, second: get(), rest};
 } catch (error) {
  identities.push(error === marker);
  return {events, threw: true};
 }
};
async function nullInput(m) {
  try { await m.run(null); return false; } catch(e) { return e instanceof TypeError; }
}
async function empty(m) {
  const [first,get,rest] = await m.run();
  return [first,get(),rest];
}
)js";
  size_t cases = 0;
  for (const auto& [name, text, complete] : programs) {
    const auto source = name + ".js";
    Write(source, text);
    if (!complete) {
      Checks c;
      c.body << observe << "const result=await observe(old.run,undefined,"
             << (name == "caught" ? "'tail'" : "undefined") << ");\n";
      c.Expect("result.events[3]", Json::array({"captured",false}));
      if (name == "caught") c.Expect("result.caught", false);
      c.Run(tools, source, source);
    }
    for (int level : {0,1,2}) {
      const auto stem = name + "-O" + std::to_string(level);
      const auto abc = stem + ".abc";
      RunChecked({tools.compiler.string(),"--module","--merge-abc","--target-api-version=24",
                  "--opt-level=" + std::to_string(level),"--output=" + abc,source});
      const auto out = fs::absolute(stem);
      const auto record = Recover(tools, fs::absolute(abc), out);
      if (!complete) {
        Require(record.at("source_status") == 3, stem + record.dump());
        continue;
      }
      Require(record.at("source_complete") == true, stem + record.dump());
      Checks c;
      c.body << observe << "\n";
      for (const string value : {"undefined","null","false","3"}) {
        for (const auto* failure : {"undefined","'first'","'second'","'tail'","symbol"}) {
          const auto args = ".run," + value + "," + failure + ")";
          c.Pair("await observe(now" + args, "await observe(old" + args);
          ++cases;
        }
      }
      for (const string m : {"now","old"}) {
        c.Expect("await nullInput(" + m + ")",true);
        c.Expect("await empty(" + m + ")",Json::array({false,false,Json::object()}));
      }
      c.Run(tools,source,out / record.at("source").get<string>());
    }
  }
  std::cout << Json{{"cases",cases}}.dump() << '\n';
}

void Discarded(const NodeEvidence& tools, const fs::path& emitted) {
  Checks c;
  c.body << R"js(
const marker = {};
const tail = Symbol('rest tail');
function observe(module, entry, failure) {
 const events = [];
 const source = {};
 for (const key of ['first', 'second', 'tail', tail]) {
  Object.defineProperty(source, key, {enumerable: true, get() {
   identities.push(this === source);
   events.push(key);
   if (failure === key) throw marker;
   return key;
  }});
 }
 try {
  return {events, result: module[entry](source)};
 } catch (error) {
  identities.push(error === marker);
  return {events, threw: true};
 }
}
)js";
  for (const string name : {"discarded","mixed","noResult"}) {
    for (const auto* failure : {"undefined","'first'","'second'","'tail'","tail"}) {
      const auto args = ",'" + name + "'," + failure + ")";
      c.Pair("observe(old" + args,"observe(now" + args);
    }
    c.Nullish(name);
  }
  c.Run(tools,"discarded.js",emitted);
}

void Defaults(const NodeEvidence& tools, const fs::path& emitted, const fs::path& effectful) {
  Checks c;
  c.body << R"js(
const marker = {};
const key = Symbol('rest');
function observe(run, first, second, fault, effect) {
 const trace = [];
 const source = {};
 for (const [name, value] of [['first', first], ['second', second], ['tail', 8], [key, 9]]) {
  Object.defineProperty(source, name, {enumerable: true, get() {
   identities.push(this === source);
   trace.push(name);
   if (name === fault) throw marker;
   return value;
  }});
 }
 try {
  return {trace, output: run(source, () => {
   trace.push('default');
   if (fault === 'default') throw marker;
   return effect;
  })};
 }
 catch (error) { identities.push(error === marker); return {trace, threw: true}; }
}
function moved(source,effect) {
  const {first,...rest} = source;
  return [first === undefined ? effect() : first,rest];
}
)js";
  const Strings values{"undefined","null","false","0","'present'"};
  for (const string name : {"defaults","twoDefaults","afterRest","loop"}) {
    for (const auto& first : values) for (const auto* second : {"undefined","2"}) {
      for (const auto* fault : {"null","'first'","'second'","'tail'","key"}) {
        const auto args = "." + name + "," + first + "," + second + "," + fault + ")";
        c.Pair("observe(now" + args,"observe(old" + args);
      }
    }
    c.Nullish(name);
  }
  c.Expect("observe(effectful.defaults,undefined,1,'tail',3).trace",
           Json::array({"first","default","second","tail"}));
  c.body << "const movedTrace=observe(moved,undefined,1,'tail',3);\n"
         << "const reference=observe(effectful.defaults,undefined,1,'tail',3);\n";
  const auto control = c.expected.size();
  c.Expect("[movedTrace,reference]",nullptr);
  for (const auto& first : values) for (const auto* fault : {"null","'first'","'default'","'tail'","key"}) {
    const auto args = ".defaults," + first + ",1," + fault + ",3)";
    c.Pair("observe(recoveredEffectful" + args,"observe(effectful" + args);
  }
  c.Expect("handler.run({get tail(){throw marker;}})",7);
  c.Expect("handler.run({first:2,get tail(){throw marker;}})",1);
  c.Run(tools,"defaults.js",emitted,{"effectful.js","handler.js",effectful.string()},control);
}

void CompilerCases(const NodeEvidence& tools) {
  for (int count : {200,201,400,800}) {
    const auto stem = std::to_string(count), source = "scale" + stem + ".js";
    string keys;
    for (int i = 0; i < count; ++i) {
      if (i) keys += ',';
      keys += "k" + std::to_string(i);
    }
    Write(source,"export function wide(o){const {" + keys + ",...rest}=o;return [rest," + keys + "];}\n");
    const auto emitted = Compile(tools,source,stem,{});
    RunChecked({tools.node.string(),"--check",emitted.string()});
    Compare(tools,source,emitted);
  }
  Write("discarded.js",R"js(
export function discarded(input) {
  const {first, second, ...rest} = input;
  return rest;
}
export function mixed(input) {
  const {first, second, ...rest} = input;
  return [second, rest];
}
export function noResult(input) {
  const {first, second, ...rest} = input;
  return 1;
}
)js");
  Write("defaults.js",R"js(
export function defaults(o) {
  const {first = true, ...rest} = o;
  return [first, rest];
}
export function twoDefaults(o) {
  const {first = 7, second = 9, ...rest} = o;
  return [first, second, rest];
}
export function afterRest(o) {
  const {first, ...rest} = o;
  return [first === undefined ? 7 : first, rest];
}
export function loop(o) {
  let count = 0;
  for (let i = 0; i < 2; ++i) {
    const {first = 7, ...rest} = o;
    count += first + rest.tail;
  }
  return count;
}
)js");
  Write("effectful.js",R"js(
export function defaults(o, effect) {
  const {first = effect(), ...rest} = o;
  return [first, rest];
}
)js");
  Write("handler.js",R"js(
export function run(o) {
  let saved = 1;
  try {
    const {first = (saved = 7), ...rest} = o;
    return [first, rest];
  } catch (error) {
    return saved;
  }
}
)js");
  for (int api : {12,18}) for (int level : {0,1,2}) {
    const auto suffix = "-" + std::to_string(api) + "-O" + std::to_string(level);
    const Strings options{"--extension=js","--target-api-version=" + std::to_string(api),
                          "--opt-level=" + std::to_string(level)};
    Discarded(tools,Compile(tools,"discarded.js","discarded" + suffix,options));
    const auto defaults = Compile(tools,"defaults.js","defaults" + suffix,options);
    const auto effectful = Compile(tools,"effectful.js","effectful" + suffix,options);
    Compile(tools,"handler.js","handler" + suffix,options,true);
    Defaults(tools,defaults,effectful);
  }
  Write("unsaved-key.js","export function f(o,k){const {[k]:v,...rest}=o;return [v,rest];}");
  const auto key = Compile(tools,"unsaved-key.js","unsaved-key",{});
  Require(Read(key).find("selectRestKey") != string::npos, "missing parameter key selection");
}

// Each driver is evaluated by Previewer in a new VM. Keep object coercion
// probes isolated because prior invocations can affect their event counts.
constexpr char kArk[] = R"js(
const rows = [];
function observe(mode,fault,parameter) {
  const sentinel = {};
  const log = [];
  const mark = (event,value) => { log.push(event); if (event === fault) throw sentinel; return value; };
  const symbol = Symbol('entry');
  const objectKey = {[Symbol.toPrimitive]() { return mark('coerce',mode === 'repeat' ? 'b' : 'a'); }};
  const pair = mode === 'symbol' ? [symbol,symbol] : mode === 'number' ? [1,'b'] :
      (mode === 'object' || mode === 'repeat') ? [objectKey,objectKey] : mode === 'undefined' ? [undefined,'b'] :
      mode === 'same' ? ['a','a'] : ['a','b'];
  let reads = 0, bReads = 0;
  const key = {
    get name() { const value = pair[reads++]; return mark('key'+reads,value); },
    make() { if (this !== key) throw 'receiver'; return this.name; }
  };
  const source = {
    get key() { return mark('excluded',55); },
    get a() { return mark('get:a',11); },
    get b() { return mark(++bReads === 1 ? 'get:b' : 'get:b-again',22); },
    get '01'() { return mark('get:01',33); },
    get [symbol]() { return mark('get:s',44); }
  };
  globalThis.selectRestKey0 = key;
  try {
    const [value,rest] = globalThis.abcdOracleConstructor(mode === 'null-source' ? null : source,
                                                          parameter ? pair[1] : key);
    if (rest.caught) rows.push([mode,fault,log,value === sentinel ? 'sentinel' : value.name || value]);
    else rows.push([mode,fault,log,value,Object.keys(rest),rest[symbol]]);
  } catch(e) {
    rows.push([mode,fault,log,e === sentinel ? 'sentinel' : e.name || e]);
  }
}
)js";

void ArkKeys(const NodeEvidence& tools, const fs::path& oracle) {
  const auto compile = [&](const fs::path& source, const string& output, int level, const string& extension,
                           bool module = true) {
    Strings command{tools.compiler.string()};
    if (module) command.insert(command.end(), {"--module","--merge-abc","--record-name=fixture"});
    command.insert(command.end(), {"--extension=" + extension,"--target-api-version=24",
                                   "--opt-level=" + std::to_string(level),"--output=" + output,
                                   fs::relative(source).generic_string()});
    RunChecked(command);
  };
  Strings drivers[2];
  for (bool parameter : {false,true}) {
    const auto driver = [&](const Strings& modes, const Strings& faults) {
      const auto stem = "trace" + std::to_string(parameter) + "-" + std::to_string(drivers[parameter].size());
      std::ostringstream script;
      script << kArk;
      for (const auto& mode : modes) for (const auto& fault : faults) {
        script << "observe(" << Json(mode).dump() << "," << Json(fault).dump() << ","
               << (parameter ? "true" : "false") << ");\n";
      }
      script << "globalThis.abcdOracleTrace = JSON.stringify(rows);\n";
      Write(stem + ".js",script.str());
      compile(stem + ".js",stem + ".abc",2,"js",false);
      drivers[parameter].push_back(stem + ".abc");
    };
    driver({"different","same","symbol","number","undefined","null-source"},
           {"","key1","key2","get:a","get:b","get:b-again","get:s","coerce"});
    for (const auto* fault : {"","get:b","get:s","coerce"}) driver({"object"},{fault});
    for (const auto* fault : {"","get:a","get:b-again","coerce"}) driver({"repeat"},{fault});
  }
  const auto trace = [&](const string& abc, bool parameter) {
    auto rows = Json::array();
    for (const auto& driver : drivers[parameter]) {
      std::istringstream output(RunChecked({oracle.string(),fs::absolute(driver).string(),
          fs::absolute(abc).string(),"fixture","bind"},std::chrono::seconds(20)));
      const string prefix = "ABCD-ARK-TRACE ";
      string line;
      while (std::getline(output,line) && !line.starts_with(prefix)) {}
      Require(line.starts_with(prefix), "missing Ark trace: " + driver);
      const auto batch = Json::parse(line.substr(prefix.size()));
      Require(batch.is_array() && batch.size() == (rows.empty() ? 48u : 1u), "incomplete Ark trace");
      for (const auto& row : batch) rows.push_back(row);
    }
    return rows;
  };
  struct Case { string name, key; bool guarded; };
  size_t count = 0;
  for (const auto& [name,key,guarded] : std::vector<Case>{
           {"parameter","key",false},{"caught-parameter","key",true},{"member","key.name",false},
           {"call","key.make()",false},{"protected","key.name",true},{"reserved-name","selectRestKey0.name",true}}) {
    string body = "const {[" + key + "]: value, ...rest} = source;\nreturn [value, rest];\n";
    if (guarded) body = "try {\n" + body + "} catch (error) { return [error, {caught: true}]; }\n";
    Write("bind.js","export function bind(source, key) {\n" + body + "}\n");
    for (int original : {0,1,2}) {
      compile("bind.js","bind.abc",original,"js");
      const auto expected = trace("bind.abc",key == "key");
      const auto& first = expected.at(0).at(2);
      if (key == "key") {
        Require(first.at(0) == "get:b" && std::find(first.begin(),first.end(),"excluded") == first.end(),
                first.dump());
      } else {
        Require(first.at(0) == "key1" && first.at(1) == "key2" && first.at(2) == "get:b",first.dump());
      }
      const auto out = fs::absolute(name + "-" + std::to_string(original));
      const auto record = Recover(tools,fs::absolute("bind.abc"),out);
      Require(record.at("source_status") == 0,record.dump());
      const auto emitted = out / record.at("source").get<string>();
      Require(emitted.extension() == ".ets",emitted.string());
      if (name == "reserved-name") {
        Require(Read(emitted).find("let selectRestKey0 =") == string::npos,"reserved name collision");
      }
      for (int level : {0,1,2}) {
        compile(emitted,"roundtrip.abc",level,"ts");
        const auto actual = trace("roundtrip.abc",key == "key");
        Require(actual.size() == expected.size(),"Ark trace length");
        for (size_t i = 0; i < expected.size(); ++i) {
          if (expected.at(i) != actual.at(i)) {
            Require(false, out.string() + "/" + std::to_string(level) + ": " + expected.at(i).dump() +
                           " vs " + actual.at(i).dump());
          }
        }
        count += actual.size();
      }
    }
  }
  std::cout << count << " Ark object-rest behavior comparisons\n";
}

void Recertify(const NodeEvidence& tools, const fs::path& abc, const fs::path& out,
               const fs::path& source, const fs::path& emitted) {
  // Adapt standalone identifier export aliases just as NodeEvidence does.
  static const std::regex alias(R"re( as "([A-Za-z_$][\w$]*)")re");
  static const std::regex declaration(R"re(^\s*export\s*\{\s*[A-Za-z_$][\w$]* as "[A-Za-z_$][\w$]*"\s*,?\s*\}\s*;?\s*$)re");
  std::istringstream input(Read(emitted));
  string adapted;
  for (string line; std::getline(input,line);) {
    if (std::regex_match(line,declaration)) line = std::regex_replace(line,alias," as $1");
    adapted += line;
    if (!input.eof()) adapted += '\n';
  }
  Write("input.js",adapted);
  for (bool optimized : {false,true}) {
    const auto stem = abc.stem().string() + (optimized ? "-default" : "-O0");
    Strings options{"--extension=js","--record-name=isaOracle","--source-file=input.js"};
    if (!optimized) options.insert(options.begin(),"--opt-level=0");
    const auto recovered = Compile(tools,"input.js",stem,options);
    if (!optimized) {
      const auto rebuilt = fs::absolute(stem + ".abc");
      RunChecked({tools.disassembler.string(),fs::relative(rebuilt).generic_string(),stem + ".pa"});
      const auto before = isa_oracle::ReadEvents(out,tools.probe.string(),abc.string());
      const auto after = isa_oracle::ReadEvents(fs::absolute(stem),tools.probe.string(),rebuilt.string());
      // The oracle records mismatches separately from behavioral equivalence.
      const auto report = isa_oracle::CompareEvents(before.keys,after.keys,before.rows,after.rows);
      Require(report.at("mismatches").is_array() && report.at("events").is_array(), "missing event report");
    }
    Compare(tools,source,recovered);
  }
}

fs::path Pinned(const char* variable, const char* explicit_path, const fs::path& fallback) {
  const char* path = explicit_path ? explicit_path : std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned SDK tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc == 5 && (string(argv[1]) == "--ark-oracle" || string(argv[1]) == "--private-cell")) {
    NodeEvidence tools;
    if (string(argv[1]) == "--ark-oracle") {
      const auto oracle = fs::canonical(argv[2]);
      tools.engine = fs::canonical(argv[3]);
      tools.compiler = fs::canonical(argv[4]);
      cli_fixture::Workspace workspace;
      ArkKeys(tools,oracle);
    } else {
      tools.engine = fs::canonical(argv[2]);
      tools.compiler = fs::canonical(argv[3]);
      tools.node = fs::canonical(argv[4]);
      cli_fixture::Workspace workspace;
      PrivateCells(tools);
    }
    return 0;
  }
  const bool compiler_only = argc > 1 && string(argv[argc-1]) == "--compiler-only";
  if (compiler_only) --argc;
  fs::path generate;
  if (argc >= 10 && string(argv[argc - 2]) == "--generate") {
    generate = fs::absolute(argv[argc - 1]);
    argc -= 2;
  }
  const bool sdk_only = !generate.empty() || (argc > 1 && string(argv[argc - 1]) == "--sdk-only");
  if (sdk_only && generate.empty()) --argc;
  Require(argc == 8 || argc == 10,
          "usage: object_rest_test engine probe scan decode generated_isa.h fixtures node [pinned_compiler pinned_disasm] [--compiler-only | --sdk-only | --generate new_directory]");
  const auto header = fs::canonical(argv[5]);
  const auto fixtures = fs::canonical(argv[6]);
  const fs::path sdk = "/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony";
  auto compiler = sdk / "ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc";
  auto local = compiler;
  if (const auto* path = std::getenv("ABCD_ES2ABC"); path && *path) local = fs::absolute(path);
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
  if (compiler_only) {
    if (!fs::is_regular_file(local)) {
      std::cerr << "Missing SDK tool: es2abc for object rest\n";
      return 77;
    }
    auto compiler_tools = tools;
    compiler_tools.compiler = local;
    CompilerCases(compiler_tools);
    return 0;
  }
  const auto catalog = isa_oracle::ReadCatalog(tools.probe.string(), header);
  const Encoder encoder(catalog);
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
  if (!generate.empty()) Require(fs::create_directories(generate), "expected new output directory");
  std::set<string> pending;
  for (const string stem : {"rest","wide"}) {
    for (const auto* mode : {"default","o0","o1"}) pending.insert(stem + "-" + mode + ".abc");
  }
  for (const string profile : {"dynamic1206","dynamic2400"}) {
    for (const string kind : {"createobjectwithexcludedkeys_imm8_v8_v8",
                              "wide_createobjectwithexcludedkeys_pref_imm16_v8_v8","dynamic"}) {
      pending.insert(kind + "-" + profile + ".abc");
    }
  }
  if (!sdk_only) {
    for (const string profile : {"DYNAMIC1206","DYNAMIC2400"}) {
      const auto stem = "unguarded-" + profile;
      const auto abc = fs::absolute(stem + ".abc");
      Write(abc, Specimen(encoder,kNormal,profile,false));
      const auto record = Recover(tools,abc,fs::absolute(stem));
      Require(record.at("source_status") != 0,record.dump());
    }
  }
  for (const auto& entry : registry.at("fixtures")) {
    const auto file = entry.at("path").get<string>();
    Require(pending.erase(file) == 1,file);
    const auto abc = fixtures / file;
    const auto source = fixtures / entry.at("source").get<string>();
    Require(FileDigest(abc) == entry.at("sha256").get<string>(),file);
    Require(FileDigest(source) == entry.at("source_sha256").get<string>(),source.string());
    const bool dynamic = entry.value("kind","") == "dynamic";
    const bool constructed = entry.at("origin") == "constructed";
    if (constructed) {
      const auto bytes = Specimen(encoder,entry.at("kind").get<string>(),entry.at("profile").get<string>());
      Require(bytes == Read(abc),"constructed ABC mismatch: " + file);
      if (!generate.empty()) Write(generate / file,bytes);
    } else if (sdk_only) {
      Replay(tools,entry,source,(generate.empty() ? fs::current_path() : generate) / file);
    }
    if (!generate.empty()) {
      fs::copy_file(source,generate / source.filename(),fs::copy_options::skip_existing);
      if (!constructed) Require(Probe(tools,generate / file,nullptr) == entry.at("opcodes").get<std::set<unsigned>>(),file);
      continue;
    }
    if (sdk_only) {
      RunChecked({tools.disassembler.string(),fs::relative(abc).generic_string(),abc.stem().string() + ".pa"});
      if (!dynamic) continue;
    }
    Probe(tools,abc,entry.at("opcodes"));
    const auto out = fs::absolute("export-" + abc.stem().string());
    const auto record = Recover(tools,abc,out);
    Require(record.at("source_status") == 0,record.dump());
    const auto emitted = out / record.at("source").get<string>();
    Require(Read(emitted).find("...") != string::npos,emitted.string());
    RunChecked({tools.node.string(),"--check",emitted.string()});
    const auto cases = Compare(tools,source,emitted);
    if (dynamic && (sdk_only || (!tools.destination.empty() && available))) {
      Recertify(tools,abc,out,source,emitted);
    }
    if (!sdk_only) {
      tools.Record(abc,out,source,cases,
          {"V7 rest uses Set instead of CreateDataProperty and unwraps Proxy sources before copying. "
           "Node compares the two native sources; these two Ark observations are excluded."});
    }
  }
  Require(pending.empty(),"missing object rest fixtures");
  if (!generate.empty()) fs::copy_file(fixtures / "manifest.json",generate / "manifest.json");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

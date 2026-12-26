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

using Strings = std::vector<string>;

void Write(const fs::path& path, const string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

// Runtime probes record protocol calls and identity facts. The matrices below
// choose inputs and compare the observations, including exceptional exits.
constexpr char kRuntime[] = R"js(
import {readFileSync} from 'node:fs';
import {pathToFileURL} from 'node:url';
const load = path => import('data:text/javascript;base64,' + readFileSync(path).toString('base64'));
const file = path => import(pathToFileURL(path));
const read = process.argv[4] === 'files' ? file : load;
const a = await read(process.argv[2]);
const b = process.argv[3] === '-' ? null : await read(process.argv[3]);
const rows = [], identities = [], arities = [], separators = [], unexpected = [], controls = [];
function encode(k,v) {
  if (v === undefined) return {type:'undefined'};
  if (Object.is(v,-0)) return {number:'-0'};
  if (v instanceof Error) return {error:v.constructor.name,message:v.message};
  return v;
}
)js";

constexpr char kPatterns[] = R"js(
const logged = (log, values, {fail = -1, closeThrows = false} = {}) => ({
  [Symbol.iterator]() {
    log.push('iterator'); let i = 0;
    return {
      get next() { log.push('get next'); return () => {
        log.push('next ' + i);
        if (i === fail) throw new Error('step ' + i);
        return i < values.length ? {done: false, value: values[i++]} : {done: true, value: 'end'};
      }; },
      return() { log.push('return'); if (closeThrows) throw new Error('close'); return {}; },
    };
  },
});

const outcome = async f => { try { return ['ok', await f()]; } catch (e) { return ['throw', e.constructor.name, e instanceof TypeError ? '' : e.message]; } };

async function run(m,invoke) {
  const log = [];
  const result = await outcome(() => invoke(m,log));
  return [result,log];
}
const arkPatterns = {
  holes(p) { const [first, unused, last] = p; return [first, last]; },
  trailing(p) { const [first, unused] = p; return first; },
  assignedHoles(p, repeat) {
    let first = 1;
    while (repeat()) { let unused; [first, unused] = p; }
    return [first, 73];
  },
  discarded(p) { const [first, last] = p; return 73; },
};
const withValueGetter = (log, count, fail) => ({
  [Symbol.iterator]() {
    let n = 0;
    return {
      next() {
        const at = n++;
        log.push(`next ${at}`);
        return {
          get done() { log.push(`done ${at}`); return at >= count; },
          get value() {
            log.push(`value ${at}`);
            if (at === fail) throw new Error(`value ${at}`);
            return at;
          },
        };
      },
      return() { log.push('return'); return {}; },
    };
  },
});
const runPattern = async (entry, count, fail) => {
  const log = [];
  let iterations = 0;
  const result = await outcome(() => entry(withValueGetter(log, count, fail), () => iterations++ < 2));
  return [result, log];
};
)js";

constexpr char kCaptured[] = R"js(
const failure = new Error('iterator hook failed');


function iterable(log, count, fault) {
  return {
    [Symbol.iterator]() {
      log.push('acquire');
      let index = 0;
      const event = name => {
        log.push(name);
        if (name === fault) throw failure;
      };
      return {
        get next() {
          event('get next');
          const iterator = this;
          return function() {
            identities.push(this === iterator);
            const at = index++;
            event(`next ${at}`);
            return {
              get done() { event(`done ${at}`); return at >= count; },
              get value() { event(`value ${at}`); return at + 3; },
            };
          };
        },
        get return() {
          event('get return');
          const iterator = this;
          return function() { identities.push(this === iterator); event('return'); return {}; };
        },
      };
    },
  };
}


async function run(module,invoke) {
  const log = [];
  try { return ['return',await invoke(module,log),log]; }
  catch (error) { return ['throw',error === failure ? 'original' : error,log]; }
}
const captured = (m,count,fault) => run(m,(module,log) => module.captured(iterable(log,count,fault))());
const stepped = (m,count,fault) => run(m,async (module,log) => (await module.stepped(Promise.resolve(),()=>{
  log.push('source');
  return iterable(log,count,fault);
}))());
const capturedLoop = (m,count,fault) => run(m,(module,log) => {
  const rows = [0,1].map(row=>({split(separator) {
    log.push('split '+row+' '+separator);
    return iterable(log,count,fault);
  }}));
  return module.capturedLoop(rows).map(fn=>fn());
});
const rejected = m => run(m,async module => (await module.stepped(Promise.reject(failure),()=>{
  unexpected.push('source called');
}))());
)js";

constexpr char kParameters[] = R"js(
const iteratorSymbol = Symbol.iterator;
const originalIterator = Array.prototype[iteratorSymbol];
const failure = new Error('selected evaluation failed');

async function run(program, asynchronous, leftValue, count, fault) {
  const trace = [];
  const event = name => {
    trace.push(name);
    if (name === fault) throw failure;
  };
  const left = {valueOf() { event('compare left'); return leftValue; }};
  const right = {valueOf() { event('compare right'); return 2; }};
  const label = value => value === left ? 'left' : value === right ? 'right' : value;
  const observe = (first, second) => {
    event('observe');
    return [label(first), label(second)];
  };
  Array.prototype[iteratorSymbol] = function () {
    if (this.length !== 2 || this[0] !== right || this[1] !== left)
      return Reflect.apply(originalIterator, this, []);
    event('acquire');
    let index = 0;
    return {
      get next() {
        event('get next');
        const iterator = this;
        return function () {
          identities.push(this === iterator);
          const at = index++;
          event(`next ${at}`);
          return {
            get done() { event(`done ${at}`); return at >= count; },
            get value() { event(`value ${at}`); return at === 0 ? right : left; },
          };
        };
      },
      get return() {
        event('get return');
        const iterator = this;
        return function () { identities.push(this === iterator); event('return'); return {}; };
      },
    };
  };
  try {
    const value = asynchronous
      ? await program.swapAfter(() => { event('await'); }, left, right, observe)
      : program.swap(left, right, observe);
    return {value, trace};
  } catch (error) {
    identities.push(error === failure);
    return {error, trace};
  } finally {
    Array.prototype[iteratorSymbol] = originalIterator;
  }
}
)js";

constexpr char kJoin[] = R"js(
const failure = Symbol('iterator hook threw');

function trace(run, key, length, count, fault) {
    const events = [];
    const event = name => {
        events.push(name);
        if (name === fault) throw failure;
    };
    const iterable = {
        get length() { event('length'); return length; },
        [Symbol.iterator]() {
            event('iterator');
            let at = 0;
            return {
                get next() {
                    event('get next');
                    const iterator = this;
                    return function () {
                        identities.push(this === iterator);
                        const index = at++;
                        event(`next ${index}`);
                        return {
                            get done() { event(`done ${index}`); return index >= count; },
                            get value() { event(`value ${index}`); return index + 7; },
                        };
                    };
                },
                get return() {
                    event('get return');
                    const iterator = this;
                    return function () { identities.push(this === iterator); event('return'); return {}; };
                },
            };
        },
    };
    let outcome;
    try { outcome = run(iterable, {}, key); }
    catch (error) { identities.push(error === failure); outcome = {original:error === failure}; }
    return [outcome, events];
}
)js";

constexpr char kMembers[] = R"js(
const fault = Symbol('original failure');
const closeFault = Symbol('close failure');

function trace(run, count, failure, invalidBase, closeResult) {
    const events = [];
    const hit = (event, value) => {
        events.push(event);
        if (event === failure) throw fault;
        return value;
    };
    const target = {};
    const out = new Proxy(target, {
        set(object, key, value, receiver) {
            identities.push(receiver === out);
            hit(`set ${key}`);
            object[key] = value;
            return true;
        },
    });
    const keys = ['a', 'b', 'c'].map(key => ({[Symbol.toPrimitive]() { return hit(`key ${key}`, key); }}));
    const first = keys[0];
    keys[0] = Object.assign(() => hit('call key', first), first);
    const xs = {
        [Symbol.iterator]() {
            hit('acquire');
            let index = 0;
            return {
                get next() {
                    hit('get next');
                    const self = this;
                    return function () {
                        identities.push(this === self);
                        const at = index++;
                        hit(`next ${at}`);
                        return {
                            get done() { return hit(`done ${at}`, at >= count); },
                            get value() { return hit(`value ${at}`, 9 + at); },
                        };
                    };
                },
                get return() {
                    hit('get return');
                    const self = this;
                    if (closeResult === 'absent') return undefined;
                    if (closeResult === 'lookup error') throw closeFault;
                    return function () {
                        identities.push(this === self);
                        hit('return');
                        if (closeResult === 'call error') throw closeFault;
                        return closeResult === 'primitive' ? 0 : {};
                    };
                },
            };
        },
    };
    let outcome;
    try {
        const returned = run(xs, invalidBase ? null : out, ...keys);
        outcome = returned === out ? 'original' : returned === keys[1] ? 'rebound' : 'unexpected';
    }
    catch (error) { outcome = error instanceof TypeError ? 'TypeError' : error; }

    return {outcome:outcome === fault ? 'fault' : outcome === closeFault ? 'close fault' : outcome, target, events, rebound: [keys[1].b, keys[1].c]};
}
)js";

constexpr char kLoop[] = R"js(
const errors = new Map(
  ['lookup', 'call', 'step', 'done', 'value', 'consume', 'outer-close',
    'project lookup', 'project key', 'project call'].map((label) => [label, {label}])
);

async function outcome(invoke, options) {
  const observed = [];
  const fail = (what) => { throw errors.get(what); };
  const rows = {
    [Symbol.iterator]() {
      identities.push(this === rows);
      observed.push('outer acquire');
      let row = 0;
      return {
        get next() {
          observed.push('outer cache next');
          const iterator = this;
          return function() {
            identities.push(this === iterator);
            observed.push(`outer next ${row}`);
            if (row > 1) return {done:true};
            const rowNumber = row++;
            const source = {
              [Symbol.iterator]() {
                identities.push(this === source);
                observed.push(`inner acquire ${rowNumber}`);
                let step = 0;
                const iterator = {
                  get next() {
                    observed.push('inner cache next');
                    return function() {
                      identities.push(this === iterator);
                      const current = step++;
                      observed.push(`inner next ${current}`);
                      if (options.failure === 'step' && current === options.index) fail('step');
                      if (options.failure === 'step primitive' && current === options.index) return 17;
                      return {
                        get done() {
                          observed.push(`done ${current}`);
                          if (options.failure === 'done' && current === options.index) fail('done');
                          return current === options.limit ? 'exhausted' : 0;
                        },
                        get value() {
                          observed.push(`value ${current}`);
                          if (options.failure === 'value' && current === options.index) fail('value');
                          return rowNumber * 10 + current;
                        },
                      };
                    };
                  },
                };
                if (options.close !== 'absent') Object.defineProperty(iterator, 'return', {
                  get() {
                    observed.push('inner get return');
                    if (options.close === 'lookup') fail('lookup');
                    if (options.close === 'undefined') return undefined;
                    if (options.close === 'null') return null;
                    if (options.close === 'noncallable') return 22;
                    return function(...args) {
                      identities.push(this === iterator);
                      arities.push(args.length);
                      observed.push('inner call return');
                      if (options.close === 'call') fail('call');
                      if (options.close === 'primitive') return 'invalid';
                      return {};
                    };
                  },
                });
                return iterator;
              },
            };
            if (mode === '--projected') Object.defineProperties(source, {
              key: {get() {
                identities.push(this === source);
                observed.push('project key');
                if (options.failure === 'project key') fail('project key');
                return ',';
              }},
              split: {get() {
                identities.push(this === source);
                observed.push('project lookup');
                if (options.failure === 'project lookup') fail('project lookup');
                return function (separator) {
                  identities.push(this === source);
                  separators.push(separator);
                  observed.push('project call');
                  if (options.failure === 'project call') fail('project call');
                  return source;
                };
              }},
            });
            return {done:false, value:source};
          };
        },
        get return() {
          observed.push('outer get return');
          const iterator = this;
          return function() {
            identities.push(this === iterator);
            observed.push('outer call return');
            if (options.outerFailure) fail('outer-close');
            return {};
          };
        },
      };
    },
  };
  let result;
  try {
    result = ['return', await invoke(rows, (...args) => {
      observed.push(['consume', ...args]);
      if (options.failure === 'consume') fail('consume');
      if (options.failure === 'await rejection' && args.length === 2)
        return Promise.reject(errors.get('consume'));
      return args[0] === 10;
    })];
  } catch (error) {
    result = ['throw', [...errors].find(([,instance]) => instance === error)?.[0] ??
      (error instanceof TypeError ? 'TypeError' : String(error))];
  }
  return {observed,result};
}
)js";

struct Batch {
  std::ostringstream script;
  Strings labels;

  explicit Batch(const string& runtime) { script << kRuntime << runtime << '\n'; }

  void Pair(const string& fn, const string& args, const string& first = "b", const string& second = "a") {
    labels.push_back(fn + "(" + first + "," + args + ")");
    script << "{const args=[" << args << "];rows.push([await " << fn << "(" << first
           << ",...args),await " << fn << "(" << second << ",...args)]);}\n";
  }

  size_t Check(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted,
               size_t count, const Json& controls = Json::array(), bool files = false, bool members = false) {
    script << "console.log(JSON.stringify({rows,identities,arities,separators,unexpected,controls},encode));\n";
    Write("observe.mjs", script.str());
    const auto result = Json::parse(RunChecked({tools.node.string(), "observe.mjs", source.string(),
                                               emitted.string(), files ? "files" : "data"}));
    const auto context = source.string() + " / " + emitted.string();
    for (const auto& same : result.at("identities")) {
      if (same != true) Require(false, context + " identity mismatch");
    }
    for (const auto& n : result.at("arities")) if (n != 0) Require(false, context + " return argument count");
    for (const auto& s : result.at("separators")) if (s != ",") Require(false, context + " split separator");
    Require(result.at("unexpected").empty(), context + " source called after rejection");
    const auto& observed = result.at("controls");
    if (controls.is_null()) Require(observed.at(0) != observed.at(1), "expected observable elision");
    else Require(observed == controls, context + " control: " + observed.dump());
    const auto& rows = result.at("rows");
    Require(rows.is_array() && rows.size() == labels.size() && rows.size() == count,
            context + " incomplete observations: " + std::to_string(rows.size()));
    for (size_t i = 0; i < rows.size(); ++i) {
      const auto& pair = rows.at(i);
      if (members) {
        for (const auto& side : pair) Require(side.at("outcome") != "unexpected", labels[i]);
      }
      if (pair.at(0) != pair.at(1)) Require(false, context + " " + labels[i] + ": " + pair.dump());
    }
    return rows.size();
  }
};

size_t Patterns(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  Batch batch(kPatterns);
  for (const string values : {"[]","[1]","[1,2]","[1,2,3]"}) {
    for (const string name : {"pair","holes","trailing","reassign","swap","guarded"}) {
      const auto extra = name == "reassign" ? ",logged(log," + values + ".slice(1))" : "";
      batch.Pair("run", "(m,log)=>m." + name + "(logged(log," + values + ")" + extra + ")");
    }
  }
  for (const string fail : {"0","1","2"}) {
    batch.Pair("run", "(m,log)=>m.pair(logged(log,[1,2,3],{fail:" + fail + "}))");
    batch.Pair("run", "(m,log)=>m.guarded(logged(log,[4,5,6],{fail:" + fail + "}))");
  }
  for (const string name : {"pair","guarded"}) {
    batch.Pair("run", "(m,log)=>m." + name + "(logged(log,[1,2,3],{closeThrows:true}))");
  }
  for (const string bad : {"null","5","{}","{[Symbol.iterator]:()=>1}"}) {
    batch.Pair("run", "m=>m.guarded(" + bad + ")");
  }
  batch.Pair("run", "m=>[m.pair('ab'),m.holes(new Set([7,8,9])),m.pair(new Map([[1,2]]))]");
  batch.Pair("run", R"js((m,log)=>{
    let n=0;
    return m.looped({more:()=>n<4,next:()=>{n++;return logged(log,[n%2,n*10,'extra']);}});
  })js");
  batch.Pair("run", "(m,log)=>m.awaited(Promise.resolve(logged(log,[3,4,5])))");
  // Ark reads omitted elements. First prove the independent reference differs
  // from ordinary JS elision for a throwing value getter.
  batch.script << "controls.push(await runPattern(a.holes,3,1),await runPattern(arkPatterns.holes,3,1));\n";
  for (const string name : {"holes","trailing","assignedHoles","discarded"}) {
    for (int count = 0; count <= 4; ++count) {
      for (int fail = -1; fail <= 3; ++fail) {
        batch.Pair("runPattern", std::to_string(count) + "," + std::to_string(fail),
                   "b." + name, "arkPatterns." + name);
      }
    }
  }
  return batch.Check(tools, source, emitted, 139, nullptr);
}

size_t Captured(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  Batch batch(kCaptured);
  for (int count = 0; count <= 3; ++count) {
    for (const auto* fault : {"undefined","'get next'","'next 0'","'next 1'","'done 0'","'value 1'",
                              "'get return'","'return'"}) {
      for (const auto* fn : {"captured","stepped","capturedLoop"}) {
        batch.Pair(fn, std::to_string(count) + "," + fault, "a", "b");
      }
    }
  }
  batch.Pair("run", "module=>module.capturedLoop([])", "a", "b");
  batch.Pair("rejected", "", "a", "b");
  return batch.Check(tools, source, emitted, 98);
}

size_t Parameters(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  Batch batch(kParameters);
  for (const string asynchronous : {"false","true"}) for (const auto* left : {"1","3"}) {
    for (int count = 0; count <= 4; ++count) {
      for (const auto* fault : {"undefined","'await'","'acquire'","'get next'","'next 1'","'done 1'",
                                "'value 1'","'get return'","'return'"}) {
        batch.Pair("run", asynchronous + "," + left + "," + std::to_string(count) + "," + fault);
      }
    }
  }
  return batch.Check(tools, source, emitted, 180);
}

size_t Loop(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted, const string& group) {
  Batch batch(kLoop);
  const bool async = group == "async_loop", projected = group == "projected_loop";
  batch.script << "const mode='" << (projected ? "--projected" : async ? "--async" : "") << "';\n";
  Strings failures{"undefined","'step'","'step primitive'","'done'","'value'","'consume'"};
  if (async) failures.push_back("'await rejection'");
  if (projected) failures.insert(failures.end(), {"'project lookup'","'project key'","'project call'"});
  for (const string close : {"absent","undefined","null","noncallable","lookup","call","primitive","success"}) {
    for (const auto& failure : failures) for (const auto* limit : {"0","1","3"}) {
      for (const auto* index : {"0","1"}) for (const auto* outer : {"false","true"}) {
        const auto options = "{close:'" + close + "',failure:" + failure + ",limit:" + limit +
                             ",index:" + index + ",outerFailure:" + outer + "}";
        for (const string name : {"read","choose"}) batch.Pair("outcome", options, "b." + name, "a." + name);
      }
    }
  }
  return batch.Check(tools, source, emitted, projected ? 1728 : async ? 1344 : 1152);
}

void Join(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  Batch batch(kJoin);
  for (const string key : {"0","1","2"}) for (const auto* length : {"0","2","4"}) {
    for (const auto* count : {"0","1","3","4"}) {
      for (const auto* fault : {"undefined","'length'","'iterator'","'get next'","'next 0'","'done 1'",
                                "'value 1'","'get return'","'return'"}) {
        batch.Pair("trace", key + "," + length + "," + count + "," + fault, "b.run", "a.run");
      }
    }
  }
  batch.Check(tools, source, emitted, 324, Json::array(), true);
}

void Members(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted) {
  Batch batch(kMembers);
  for (const string count : {"0","1","3","5"}) for (const auto* invalid : {"false","true"}) {
    for (const auto* failure : {"undefined","'call key'","'acquire'","'get next'","'next 0'","'done 0'",
                                "'value 0'","'next 1'","'done 1'","'value 1'","'key a'","'key b'","'key c'",
                                "'set a'","'set b'","'set c'","'get return'","'return'"}) {
      for (const auto* close : {"'object'","'primitive'","'absent'","'lookup error'","'call error'"}) {
        batch.Pair("trace", count + "," + failure + "," + invalid + "," + close, "b.run", "a.run");
      }
    }
  }
  batch.Check(tools, source, emitted, 720, Json::array(), true, true);
}

void Saves(const NodeEvidence& tools, const fs::path& source, const fs::path& emitted, const string& mode) {
  Batch batch(R"js(
async function trace(run,count,fault,mode) {
  const events = [], error = {}, initial = {};
  const value = x => x === initial ? 'initialized' : x;
  const step = name => {events.push(name);if (name === fault) throw error;};
  let next = 0;
  const input = {[Symbol.iterator]() {
    step('iterator');
    return {
      get next() {
        step('get next');
        return () => {
          const at = next++;
          step('next ' + at);
          return {
            get done() {step('done ' + at);return at >= count;},
            get value() {step('value ' + at);return at === 0 ? 42 : undefined;}
          };
        };
      },
      get return() {step('get return');return () => {step('return');return {};};}
    };
  }};
  const o = {
    begin() {
      if (mode === 'async' && fault === 'begin') return Promise.reject(error);
      step('begin');
      return mode === 'changed' ? input : initial;
    },
    values() {step('values');return input;},
    finish(a,b) {step('finish');return [a,b];},
    caught(state,failure) {identities.push(failure === error);return ['caught',value(state)];}
  };
  return [await run(o),events];
}
)js");
  auto controls = Json::array();
  if (mode == "changed") {
    for (int i : {0, 1}) {
      batch.script << "controls.push((await trace(a.run,2,'next " << i << "','changed'))[0]);\n";
      controls.push_back(Json::array({"caught", i == 0 ? 0 : 42}));
    }
  }
  if (emitted != "-") {
    const auto text = Read(emitted);
    Require(std::regex_search(text, std::regex(R"(\[[^\]\n]+, [^\]\n]+\] = )")), emitted.string());
    for (int count = 0; count <= 3; ++count) {
      for (const auto* fault : {"null","'begin'","'values'","'iterator'","'get next'","'next 0'","'next 1'",
                                "'done 0'","'done 1'","'value 0'","'value 1'","'get return'","'return'","'finish'"}) {
        batch.Pair("trace", std::to_string(count) + "," + fault + ",'" + mode + "'", "b.run", "a.run");
      }
    }
  }
  batch.Check(tools, source, emitted, emitted == "-" ? 0 : 56, controls, true);
}

void CompilerCases(const NodeEvidence& tools, const fs::path& compiler) {
  enum class Group { Saves, Join, Members };
  const auto compile = [&](Group group, const string& name, const string& body) {
    for (int level : {0,1,2}) {
      const auto directory = fs::absolute(name + "-" + std::to_string(level));
      fs::create_directory(directory);
      const auto source = directory / "entry.mjs", abc = directory / "entry.abc", out = directory / "recovered";
      Write(source, body);
      RunChecked({compiler.string(), "--module", "--merge-abc", "--extension=js", "--target-api-version=18",
                  "--opt-level=" + std::to_string(level), "--output=" + fs::relative(abc).generic_string(),
                  fs::relative(source).generic_string()});
      RunChecked({tools.engine.string(), abc.string(), out.string(), "--debug-artifacts", "--workers", "8"});
      const auto product = Json::parse(Read(out / "manifest.json"));
      const auto& records = product.at("records");
      Require(records.is_array() && !records.empty(), directory.string());
      if (group == Group::Saves) {
        const auto it = std::find_if(records.begin(), records.end(), [](const Json& row) {
          return row.at("source_status") != 2 && row.at("source_status") != 4;
        });
        Require(it != records.end(), "missing source record: " + directory.string());
        const bool complete = it->at("source_complete").get<bool>();
        Require(complete || name == "changed", it->dump());
        Saves(tools, source, complete ? out / it->at("source").get<string>() : fs::path("-"), name);
      } else {
        const auto& record = records.back();
        Require(record.at("source_status") == 0, record.dump());
        const auto emitted = out / record.at("source").get<string>();
        if (group == Group::Join) Join(tools, source, emitted);
        else Members(tools, source, emitted);
      }
    }
  };
  compile(Group::Saves, "sync", R"js(export function run(o) {
     let state = 0;
     try { state = o.begin(); const [a, b] = o.values(); return o.finish(a, b); }
     catch (error) { return o.caught(state, error); }
   })js");
  compile(Group::Saves, "async", R"js(export async function run(o) {
     let state = 0;
     try { state = await o.begin(); const [a, b] = o.values(); return o.finish(a, b); }
     catch (error) { return o.caught(state, error); }
   })js");
  compile(Group::Saves, "changed", R"js(export async function run(o) {
     let state = 0, b;
     try { const source = await o.begin(); [state, b] = source; return o.finish(state, b); }
     catch (error) { return o.caught(state, error); }
   })js");
  const auto join = [&](const string& name, const string& body) {
    compile(Group::Join, name, "export function run(xs,out,key) { " + body + " }\n");
  };
  join("local", "let a,b,c; if (xs.length > 2) { [a,b,c] = xs; } else { [a,b] = xs; }"
                " out.a=a; out.b=b; out.c=c; return out;");
  join("parameter", "if (key) { [key,out] = xs; } else { [out] = xs; } return [key,out];");
  join("separate_arm", "let a=4,b=5; if (key>1) { [a,b]=xs; } else if (key) { a=xs.length; b=key; }"
                       " return [a,b];");
  join("separate_getters", "let a=4,b=5; if (key>1) { [a,b]=xs; } else if (key) { a=xs.length; b=xs.length; }"
                           " return a+b;");
  const auto member = [&](const string& name, const string& target) {
    compile(Group::Members, name, "export function run(xs,out,a,b,c) { [" + target + "] = xs; return out; }\n");
  };
  member("named", "out.a, out.b, out.c");
  member("computed", "out[a], out[b], out[c]");
  member("effectful", "out[a()], out[b], out[c]");
  member("rebind", "out[(out = b, a())], out[b], out[c]");
}

fs::path Pinned(const char* variable, const char* explicit_path, const fs::path& fallback) {
  const char* path = explicit_path ? explicit_path : std::getenv(variable);
  if (!path || !*path) return fallback;
  Require(fs::is_regular_file(path), string("missing explicitly pinned SDK tool: ") + path);
  return fs::canonical(path);
}
}  // namespace

int main(int argc, char** argv) try {
  const bool extra = argc == 6 && string(argv[5]) == "--compiler-only";
  Require(argc == 5 || extra, "usage: engine probe source_root node [--compiler-only]");
  const auto root = fs::canonical(argv[3]);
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
      fs::canonical(argv[4]), Pinned("ABCD_PINNED_ES2ABC", nullptr, compiler),
      Pinned("ABCD_PINNED_DISASM", nullptr, disassembler)};
  cli_fixture::Workspace workspace;
  if (extra) {
    if (!fs::is_regular_file(local)) {
      std::cerr << "Missing SDK tool: es2abc for array patterns\n";
      return 77;
    }
    CompilerCases(tools, local);
    return 0;
  }
  const auto directory = root / "tests/fixtures/isa/array_patterns";
  const auto manifest = Json::parse(Read(directory / "manifest.json"));
  if (!tools.destination.empty() && fs::is_regular_file(tools.compiler) &&
      fs::is_regular_file(tools.disassembler)) {
    Require(FileDigest(tools.compiler) == manifest.at("compiler_sha256").get<string>(), "compiler mismatch");
    Require(FileDigest(tools.disassembler) == manifest.at("disassembler_sha256").get<string>(),
            "disassembler mismatch");
  }
  const auto check = [&](const string& group, std::set<string> pending) {
    for (const auto& fixture : manifest.at(group)) {
      const auto abc = root / fixture.at("path").get<string>();
      const auto source = root / fixture.at("source").get<string>();
      Require(abc.parent_path() == directory && pending.erase(abc.filename().string()) == 1, abc.string());
      Require(FileDigest(abc) == fixture.at("sha256").get<string>(), abc.string());
      Require(FileDigest(source) == fixture.at("source_sha256").get<string>(), source.string());
      const auto out = fs::absolute(abc.stem());
      Strings command{tools.engine.string(), abc.string(), out.string()};
      if (group != "captured" && group != "parameters") {
        command.insert(command.end(), {"--value-source", "--language-source"});
      }
      command.push_back("--debug-artifacts");
      RunChecked(command);
      const auto product = Json::parse(Read(out / "manifest.json"));
      const auto& records = product.at("records");
      Require(records.is_array() && !records.empty(), abc.string());
      const auto& record = records.back();
      Require(record.at("source_status") == 0, record.dump());
      const auto emitted = out / record.at("source").get<string>();
      RunChecked({tools.node.string(), "--check", emitted.string()});
      size_t cases = 0;
      if (group == "captured") cases = Captured(tools, source, emitted);
      else if (group == "parameters") cases = Parameters(tools, source, emitted);
      else if (group == "fixtures") {
        const auto text = Read(emitted);
        for (const auto* marker : {"const [","discardedElement0_","{ let discardedElement0_"}) {
          Require(text.find(marker) != string::npos, emitted.string() + " missing " + marker);
        }
        for (const auto* marker : {"Symbol.iterator",", ,"}) {
          Require(text.find(marker) == string::npos, emitted.string() + " unexpected " + marker);
        }
        cases = Patterns(tools, source, emitted);
      } else {
        const auto text = Read(emitted);
        Require(text.find("for (") != string::npos && text.find("] = ") != string::npos, emitted.string());
        cases = Loop(tools, source, emitted, group);
      }
      tools.Record(abc, out, source, cases);
    }
    Require(pending.empty(), "incomplete array patterns: " + group);
  };
  check("fixtures", {"patterns-O0.abc","patterns-O1.abc"});
  check("optimized_loop", {"optimized-loop.abc","optimized-loop-O1.abc"});
  check("async_loop", {"async-loop-O0.abc","async-loop-O1.abc","async-loop-O2.abc"});
  check("projected_loop", {"projected-loop-O0.abc","projected-loop-O1.abc","projected-loop-O2.abc"});
  check("captured", {"captured-O2.abc","captured-O1.abc"});
  check("parameters", {"parameters-O0.abc","parameters-O1.abc","parameters-O2.abc"});
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

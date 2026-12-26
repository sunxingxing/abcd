// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generated_js_fixture.h"

#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string_view>

namespace {
using namespace generated_js;

void CheckConstructed(const Fixture& fixture) {
  fixture.Emit("--emit-constructed", "constructed.mjs");
  const auto observed = fixture.Observe(R"js(
    import {identity as instance} from './constructed.mjs';
    console.log(JSON.stringify([typeof instance, instance.constructor.name,
      Object.getPrototypeOf(instance) === instance.constructor.prototype, Object.keys(instance)]));
  )js");
  Require(observed == Json::array({"object", "identity", true, Json::array()}), observed.dump());
}

void CheckFunctions(const Fixture& fixture) {
  fixture.Emit("--emit", "sync.mjs");
  fixture.Emit("--emit-async", "async.mjs");
  fixture.Emit("--emit-initial-local", "initial-local.mjs");
  fixture.Emit("--emit-saved", "saved.mjs");
  fixture.Emit("--emit-different", "different.mjs");

  // Object.is and receiver identity must be observed before JSON serialization.
  struct Input { const char* expression; bool replaces_instance = false; };
  constexpr Input inputs[] = {{"undefined"}, {"null"}, {"false"}, {"0"}, {"-0"}, {"NaN"},
                              {"Infinity"}, {"42"}, {"1n"}, {"Symbol('value')"},
                              {"{}", true}, {"[]", true}};
  std::string program = R"js(
    const sync = await import('./sync.mjs');
    const async = await import('./async.mjs');
    const initial = await import('./initial-local.mjs');
    const saved = await import('./saved.mjs');
    const different = await import('./different.mjs');
    const observations = [];
    function method() { observations.push(this); return this; }
    Object.defineProperty(method, 'call', {get() { throw Error('unexpected .call lookup'); }});
    const receiver = {get key() { observations.push('read'); return method; }};
    const trace = () => observations.splice(0).map(x => [typeof x, x === receiver, typeof x === 'string' ? x : null]);
    const savedResult = saved.identity.call('key', receiver);
    const savedTrace = trace();
    const differentResult = different.identity.call('key', receiver);
    const differentTrace = trace();
    const thrown = {};
    let propagated;
    try { saved.identity.call('key', {get key() {throw thrown;}}); }
    catch (error) { propagated = error === thrown; }
    const locals = [typeof initial.identity(false), initial.identity(true)];
    const descriptors = [sync.identity, async.identity].map(fn => {
      const d = Object.getOwnPropertyDescriptor(fn, 'length');
      return [fn.name, fn.length, d.writable, d.enumerable, d.configurable];
    });
    const identities = [];
    async function observe(value) {
      const direct = Object.is(sync.identity(value), value);
      const promise = async.identity(value);
      const isPromise = promise instanceof Promise;
      const resolved = Object.is(await promise, value);
      const instance = new sync.identity(value);
      identities.push([direct, isPromise, resolved, instance === value,
        Object.getPrototypeOf(instance) === sync.identity.prototype]);
    }
  )js";
  for (const auto& input : inputs)
    program += std::string("await observe(") + input.expression + ");\n";
  program += R"js(
    let constructionError;
    try { Reflect.construct(async.identity, []); }
    catch (error) { constructionError = error.name; }
    let assimilated = 0;
    const token = {};
    const resolved = await async.identity({then(resolve) { ++assimilated; resolve(token); }});
    const sentinel = {};
    let rejected;
    const pending = async.identity({get then() { throw sentinel; }});
    try { await pending; } catch (error) { rejected = error === sentinel; }
    console.log(JSON.stringify({savedMethod:savedResult === method, savedTrace,
      differentResult, differentTrace, propagated, locals, descriptors, identities,
      constructionError, token:resolved === token, assimilated, rejected}));
  )js";
  const auto row = fixture.Observe(program);

  Require(row.at("savedMethod") == true &&
              row.at("savedTrace") == Json::array({{"string", false, "read"}, {"object", true, nullptr}}),
          "saved receiver: " + row.dump());
  Require(row.at("differentResult") == "key" && row.at("differentTrace") == Json::array({{"string", false, "read"}, {"string", false, "key"}}),
          "different receiver: " + row.dump());
  Require(row.at("propagated") == true, "lost getter exception");
  Require(row.at("locals") == Json::array({"undefined", true}), "initial local mismatch");
  const auto descriptor = Json::array({"identity", 1, false, false, true});
  Require(row.at("descriptors") == Json::array({descriptor, descriptor}), "wrong identity descriptors");
  const auto& identities = row.at("identities");
  Require(identities.size() == std::size(inputs), "missing identity input");
  for (std::size_t i = 0; i < identities.size(); ++i) {
    const auto& result = identities.at(i);

    Require(result.at(0) == true && result.at(1) == true && result.at(2) == true &&
                result.at(inputs[i].replaces_instance ? 3 : 4) == true,
            "identity input " + std::to_string(i) + ": " + result.dump());
  }
  Require(row.at("constructionError") == "TypeError", "async function construction");
  Require(row.at("token") == true && row.at("assimilated") == 1, "thenable assimilation");
  Require(row.at("rejected") == true, "lost then getter rejection");
  std::cout << "value-tree record functions: identity, descriptors, construction, async assimilation passed\n";
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: record_function_runtime_test functions|constructed generator node");
  const std::string_view mode = argv[1];
  const generated_js::Fixture fixture(argv[2], argv[3]);
  if (mode == "functions") CheckFunctions(fixture);
  else if (mode == "constructed") CheckConstructed(fixture);
  else throw std::invalid_argument("unknown record function mode");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

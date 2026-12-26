// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generated_js_fixture.h"

#include <iostream>
#include <iterator>
#include <regex>
#include <stdexcept>
#include <string_view>

namespace {
using namespace generated_js;

// Ordered pairs preserve numeric key order and expose extra symbol keys.
// JSON alone would collapse holes, undefined, NaN and infinity into null.
constexpr auto observe = R"js(
  import vm from 'node:vm';
  import {readFileSync} from 'node:fs';
  const read = name => readFileSync(name, 'utf8');
  const context = vm.createContext({});
  const load = name => vm.runInContext('[' + read(name) + ']', context);
  const properties = value => Reflect.ownKeys(value).map(key =>
    [key, Object.getOwnPropertyDescriptor(value, key)]);
  const print = value => console.log(JSON.stringify(value, (_, v) => {
    if (typeof v === 'undefined' || typeof v === 'symbol' || typeof v === 'function' ||
        (typeof v === 'number' && (!Number.isFinite(v) || Object.is(v, -0))))
      return {type:typeof v, text:String(v)};
    return v;
  }));
)js";

void Property(const Json& properties, std::size_t index, const string& key,
              const Json& value, bool length = false) {
  const auto& pair = properties.at(index);
  const Json descriptor{{"value", value}, {"writable", true},
                        {"enumerable", !length}, {"configurable", !length}};
  if (pair.at(0) != key || pair.at(1) != descriptor)
    throw std::runtime_error("wrong key or descriptor for " + key + ": " + pair.dump());
}

void CheckConstants(const Fixture& fixture) {
  fixture.Emit("--source", "constants.js");
  const auto text = cli_fixture::Read("constants.js");
  Require(!std::regex_search(text, std::regex(R"(INCOMPLETE|\bvalue\d+\b)")),
          "incomplete array constants: " + text);
  const auto result = fixture.Observe(string(observe) + R"js(
    const create = vm.runInNewContext('(' + read('constants.js') + ')');
    const a = create(), b = create();
    const before = [Array.isArray(a), a === b, a.length, a[0], a[1], a[2],
                    Object.is(a[3], -0), a[4], a[5]];
    const flags = Array.from({length:a.length}, (_, i) => {
      const d = Object.getOwnPropertyDescriptor(a, i);
      return [d.writable, d.enumerable, d.configurable];
    });
    a[4] = 'changed';
    print({before, flags, other:b[4]});
  )js");
  Require(result.at("before") == Json::array({true, false, 6, nullptr, true, 4294967295ULL,
                                              true, "hello", 1.5}),
          "array constants: " + result.dump());
  Require(result.at("flags").size() == 6 && result.at("other") == "hello", "array alias or length");
  for (const auto& flags : result.at("flags"))
    Require(flags == Json::array({true, true, true}), "array constant descriptor");
}

void CheckSparse(const Fixture& fixture) {
  fixture.Emit("--sparse-array-source", "sparse.js");
  auto prefixes = Json::array();
  constexpr int counts[] = {2, 200, 201, 402};
  for (int prefix : {0, 2})
    for (std::size_t i = 0; i < std::size(counts); ++i) prefixes.push_back(prefix);
  const auto rows = fixture.Observe(string(observe) + R"js(
    const prefixes = JSON.parse(process.argv[1]);
    const arrays = load('sparse.js');
    print(arrays.map((_, i) => {
      const actual = arrays[i](), prefix = prefixes[i];
      const row = {length:actual.length, properties:properties(actual)};
      const prototype = Object.getPrototypeOf(actual);
      Object.defineProperty(prototype, prefix, {get:() => 'inherited', configurable:true});
      try {
        row.own = Object.hasOwn(actual, prefix);
        row.read = actual[prefix];
      } finally { delete prototype[prefix]; }
      return row;
    }));
  )js", {prefixes.dump()});
  Require(rows.size() == prefixes.size(), "sparse factory count");
  std::size_t index = 0;
  for (int prefix : {0, 2}) {
    for (int count : counts) {
      const auto& row = rows.at(index++);
      const auto& props = row.at("properties");
      std::size_t slot = 0;
      for (int i = 0; i < prefix; ++i) Property(props, slot++, std::to_string(i), nullptr);
      int length = 0;
      for (int i = 0; i < count; ++i) {
        const int key = prefix + 3 * i + 1 + i % 2;
        Property(props, slot++, std::to_string(key), 1);
        length = key + 1;
      }
      Property(props, slot++, "length", length, true);
      Require(props.size() == slot && row.at("length") == length, "sparse array extent");
      Require(row.at("own") == false && row.at("read") == "inherited", "sparse hole shadowed");
    }
  }
}

void CheckBuffers(const Fixture& fixture) {
  fixture.Emit("--buffer-source", "buffer.js");
  fixture.Emit("--consumer-source", "consumers.js");
  fixture.Emit("--array-buffer-source", "arrays.js");
  fixture.Emit("--late-string-source", "strings.js");
  const auto rows = fixture.Observe(string(observe) + R"js(
    vm.runInContext('Object.defineProperty(Object.prototype, "field1", {set() { throw new Error("inherited setter"); }, configurable: true});', context);
    const prototype = vm.runInContext('Object.prototype', context);
    const objects = load('buffer.js');
    const buffers = objects.map((_, i) => {
      const value = objects[i]();
      return [Object.getPrototypeOf(value) === prototype, properties(value)];
    });
    const functions = load('consumers.js');
    const consumers = functions.map((_, i) => {
      const value = functions[i]();
      return typeof value === 'object' ? [Array.isArray(value), properties(value)] : value;
    });
    const arrays = load('arrays.js').map(create => {
      const a = create(), b = create();
      const row = {array:Array.isArray(a), same:a === b, properties:properties(a)};
      a[0] = 'changed';
      row.other = b[0];
      return row;
    });
    const strings = load('strings.js').map(create => {
      const a = create(), b = create();
      const row = {outer:Array.isArray(a), inner:Array.isArray(a[0]), length:a.length,
                   size:a[0].length, same:a === b, shared:a[0] === b[0], properties:properties(a[0])};
      a[0][0] = 'changed';
      row.other = b[0][0];
      return row;
    });
    print({buffers, consumers, arrays, strings});
  )js");

  const auto& buffers = rows.at("buffers");
  std::size_t index = 0;
  for (int count : {2, 200, 201, 402}) {
    for (int mode : {0, 1, 2}) {
      const auto& row = buffers.at(index++);
      const auto& props = row.at(1);
      Require(row.at(0) == true && props.size() == static_cast<std::size_t>(count),
              "buffer prototype or own key count");
      // Initial insertion fixes the order even for reversed or repeated definitions.
      for (int i = 0; i < count; ++i) {
        const auto key = i == 0 ? "__proto__" : "field" + std::to_string(i);
        Property(props, i, key, 10 + (mode == 1 ? count - 1 - i : i));
      }
    }
  }
  Require(index == buffers.size(), "buffer factory count");

  constexpr std::size_t counts[] = {1, 200, 201, 402};
  const auto& consumers = rows.at("consumers");
  index = 0;
  for (bool array : {false, true}) {
    for (const auto count : counts) {
      const auto& unique = consumers.at(index++);
      Require(consumers.at(index++) == true, "shared producer allocated twice");
      const auto& barrier = consumers.at(index++);
      for (const auto* row : {&unique, &barrier}) {
        const auto& props = row->at(1);
        Require(row->at(0) == array && props.size() == count + array, "consumer shape");
        for (std::size_t i = 0; i < count; ++i)
          Property(props, i, (array ? "" : "field") + std::to_string(i), 1);
        if (array) Require(props.at(count).at(0) == "length", "array length key");
      }
    }
  }
  Require(index == consumers.size(), "consumer factory count");

  index = 0;
  for (const auto count : counts) {
    const auto& array = rows.at("arrays").at(index);
    const auto& props = array.at("properties");
    Require(array.at("array") == true && array.at("same") == false && array.at("other").is_null(),
            "buffered arrays must be independent");
    Require(props.size() == count + 2, "buffered array key count");
    Property(props, 0, "0", nullptr);
    for (std::size_t i = 1; i <= count; ++i) Property(props, i, std::to_string(i), 1);
    Property(props, count + 1, "length", count + 1, true);

    const auto& nested = rows.at("strings").at(index++);
    Require(nested.at("outer") == true && nested.at("inner") == true &&
                nested.at("length") == 1 && nested.at("size") == count &&
                nested.at("same") == false && nested.at("shared") == false &&
                nested.at("other") == "late", "nested array shape or identity");
    for (std::size_t i = 0; i < count; ++i)
      Property(nested.at("properties"), i, std::to_string(i), "late");
  }
  Require(rows.at("arrays").size() == index && rows.at("strings").size() == index,
          "array factory count");
}

void CheckReads(const Fixture& fixture) {
  fixture.Emit("--late-read-source", "reads.js");
  for (bool fail : {false, true}) {
    const auto rows = fixture.Observe(string(observe) + R"js(
      const trace = [];
      const fixture = {get items() {
        trace.push('items');
        return new Proxy({}, {get(_, key) {
          trace.push('index:' + key);
          if (process.argv[1] === 'fail' && key === '0') throw new Error('getter sentinel');
          return trace.length;
        }});
      }};
      const functions = vm.runInNewContext('let input = fixture; [' + read('reads.js') + ']', {fixture});
      print(functions.map((_, i) => {
        trace.length = 0;
        let actual;
        try { actual = functions[i](); }
        catch (error) { return {trace:[...trace], error:error.message}; }
        return {trace:[...trace], properties:properties(actual)};
      }));
    )js", {fail ? "fail" : "normal"});
    std::size_t index = 0;
    for (std::size_t count : {1U, 200U, 201U}) {
      const auto& row = rows.at(index++);
      if (fail) {
        Require(row.at("error") == "getter sentinel" &&
                    row.at("trace") == Json::array({"items", "index:0"}), "late getter exception");
        continue;
      }
      const auto& props = row.at("properties");
      const auto& trace = row.at("trace");
      Require(props.size() == count && trace.size() == 2 * count, "late read count");
      for (std::size_t i = 0; i < count; ++i) {
        const auto suffix = std::to_string(i);
        Require(trace.at(2 * i) == "items" && trace.at(2 * i + 1) == "index:" + suffix,
                "late read order at " + suffix);
        Property(props, i, "field" + suffix, 2 * (i + 1));
      }
    }
  }
}

void CheckCalls(const Fixture& fixture) {
  fixture.Emit("--late-call-source", "calls.js");
  auto cases = Json::array();
  for (bool native : {false, true})
    for (int fail = 0; fail <= 6; ++fail) cases.push_back(Json::array({native, fail}));
  const auto rows = fixture.Observe(string(observe) + R"js(
    const generated = vm.runInNewContext(read('calls.js'));
    const reference = value => ({field0:value.method.bind(value), field1:value.method.bind(value)});
    function invoke(fn, native, fail) {
      const events = [], results = [], receivers = [];
      let step = 0, reads = 0;
      function event(name, id) {
        events.push([name, id]);
        if (++step === fail) throw new Error('step-' + step);
      }
      const receiver = {get method() {
        receivers.push(this === receiver);
        const id = ++reads;
        event('method', id);
        const callable = function() { receivers.push(this === receiver); return id; };
        Object.defineProperty(callable, 'bind', {get() {
          receivers.push(this === callable);
          event('bind-get', id);
          return function(value) {
            receivers.push(this === callable, value === receiver);
            event('bind-call', id);
            const result = native ? Function.prototype.bind.call(callable, value) : {id};
            results.push(result);
            return result;
          };
        }});
        return callable;
      }};
      let result;
      try { result = fn(receiver); }
      catch (error) { return {events, receivers, error:error.message}; }
      const keys = Object.keys(result);
      const fields = keys.map((key, i) => {
        const same = result[key] === results[i];
        const d = Object.getOwnPropertyDescriptor(result, key);
        const row = [same, d.writable, d.configurable, d.enumerable];
        if (native) row.push(result[key].call({wrong:true}));
        return row;
      });
      return {events, receivers, keys, fields};
    }
    print(JSON.parse(process.argv[1]).map(([native, fail]) =>
      [invoke(generated, native, fail), invoke(reference, native, fail)]));
  )js", {cases.dump()});
  Require(rows.size() == cases.size(), "missing literal call scenarios");
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const bool native = cases.at(i).at(0).get<bool>();
    const int fail = cases.at(i).at(1).get<int>();
    const auto& actual = rows.at(i).at(0);
    const auto& reference = rows.at(i).at(1);
    Require(actual == reference, "member call mismatch: " + rows.at(i).dump());
    for (const auto& same : actual.at("receivers"))
      Require(same == true, "wrong method, bind or bound receiver: " + actual.dump());
    if (fail) {
      Require(actual.at("error") == "step-" + std::to_string(fail), "wrong member call exception");
    } else {
      Require(actual.at("keys") == Json::array({"field0", "field1"}), "member call keys");
      for (int field : {0, 1}) {
        auto expected = Json::array({true, true, true, true});
        if (native) expected.push_back(field + 1);
        Require(actual.at("fields").at(field) == expected, "member call identity, flags or value");
      }
    }
  }
  std::cout << "Literal member calls: " << cases.size() << " behavior scenarios passed\n";
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: literal_runtime_test constants|buffer|sparse|calls generator node");
  const std::string_view mode = argv[1];
  const generated_js::Fixture fixture(argv[2], argv[3]);
  if (mode == "constants") CheckConstants(fixture);
  else if (mode == "sparse") CheckSparse(fixture);
  else if (mode == "calls") CheckCalls(fixture);
  else if (mode == "buffer") {
    CheckBuffers(fixture);
    CheckReads(fixture);
  } else throw std::invalid_argument("unknown literal mode");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::Run;
using Json = nlohmann::json;
using std::string;

// JSON alone loses undefined, symbol keys and object identity. Collect these
// observations in the same realm as the generated functions.
constexpr auto observe = R"js(
import factories from './accessors.mjs';
const identities = new Map();
function id(value) {
  if (!identities.has(value)) identities.set(value, identities.size);
  return identities.get(value);
}
function tagged(value) {
  return {type: typeof value, value};
}
function construct(method) {
  try {
    Reflect.construct(method, []);
    return {threw: false};
  } catch (error) {
    const prototypes = [];
    for (let p = Object.getPrototypeOf(error); p; p = Object.getPrototypeOf(p))
      prototypes.push(id(p));
    return {threw: true, prototypes};
  }
}
function methodInfo(method) {
  return {id: id(method), name: method.name, length: method.length,
          ownPrototype: Object.hasOwn(method, 'prototype'), construction: construct(method)};
}
const rows = [];
for (const factory of factories) {
  const object = factory();
  const keys = Reflect.ownKeys(object);
  const key = keys[0];
  const descriptor = Object.getOwnPropertyDescriptor(object, key);
  const row = {keys: keys.map(tagged), prototype: id(Object.getPrototypeOf(object)),
               enumerable: descriptor.enumerable, configurable: descriptor.configurable,
               hasValue: 'value' in descriptor};
  row.setUndefined = tagged(descriptor.set.call(object, undefined));
  row.read = tagged(object[key]);
  row.setNumber = tagged(descriptor.set.call(object, 17));
  row.get = methodInfo(descriptor.get);
  row.set = methodInfo(descriptor.set);
  const second = Object.getOwnPropertyDescriptor(factory(), key);
  row.secondGet = id(second.get);
  row.secondSet = id(second.set);
  rows.push(row);
}
process.stdout.write(JSON.stringify({length: factories.length, rows,
    objectPrototype: id(Object.prototype), typeErrorPrototype: id(TypeError.prototype)}));
)js";

void CheckMethod(const Json& method, const Json& second, const Json& type_error,
                 const string& name, int length) {
  Require(method.at("name") == name, "wrong accessor name for " + name);
  Require(method.at("length") == length, "wrong arity for " + name);
  Require(method.at("ownPrototype") == false, "own prototype on " + name);
  const auto& construction = method.at("construction");
  Require(construction.at("threw") == true, "construction succeeded for " + name);
  const auto& prototypes = construction.at("prototypes");
  Require(std::find(prototypes.begin(), prototypes.end(), type_error) != prototypes.end(),
          "construction did not throw TypeError for " + name);
  Require(method.at("id") != second, "reused function for " + name);
}

void CheckObservations(const Json& observations) {
  constexpr const char* keys[] = {"value", "__proto__", "constructor", "prototype", "name",
                                  "length", "", "a b", "0", "\xe5\x80\xbc"};
  const auto& rows = observations.at("rows");
  Require(observations.at("length") == 2 * std::size(keys) && rows.size() == 2 * std::size(keys),
          "unexpected factory count");
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    const string key = keys[i / 2];
    const bool has_default = i % 2 == 1;
    const string context = "factory " + std::to_string(i) + " (" + key + "): ";
    const auto& own = row.at("keys");
    Require(own.size() == 1 && own.at(0).at("type") == "string" && own.at(0).at("value") == key,
            context + "unexpected own keys: " + own.dump());
    Require(row.at("prototype") == observations.at("objectPrototype"), context + "wrong prototype");
    Require(row.at("enumerable") == true && row.at("configurable") == true &&
                row.at("hasValue") == false,
            context + "wrong accessor descriptor");
    const auto& type_error = observations.at("typeErrorPrototype");
    CheckMethod(row.at("get"), row.at("secondGet"), type_error, "get " + key, 0);
    CheckMethod(row.at("set"), row.at("secondSet"), type_error, "set " + key, has_default ? 0 : 1);
    const auto& result = row.at("setUndefined");
    if (has_default) {
      Require(result.at("type") == "boolean" && result.at("value") == false,
              context + "default setter result was not false");
    } else {
      Require(result.at("type") == "undefined", context + "setter result was not undefined");
    }
    const auto& read = row.at("read");
    Require(read.at("type") == "boolean" && read.at("value") == true, context + "wrong getter result");
    const auto& number = row.at("setNumber");
    Require(number.at("type") == "number" && number.at("value") == 17,
            context + "wrong numeric setter result");
  }
  std::cout << nlohmann::ordered_json{{"syntax_cases", rows.size()}, {"abc_equivalence", false}}.dump() << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: object_accessor_syntax_test generator node");
  const auto generator = fs::absolute(argv[1]).string();
  const fs::path runtime = argv[2];
  const auto node = runtime.has_parent_path() ? fs::absolute(runtime).string() : runtime.string();
  cli_fixture::Workspace workspace;
  const auto source = (fs::current_path() / "accessors.mjs").string();
  Require(Run({generator, source}).status == 0, "accessor generator failed");
  Require(Run({node, "--check", source}).status == 0, "invalid accessor syntax");
  const auto result = Run({node, "--input-type=module", "--eval", observe});
  Require(result.status == 0, "accessor observation failed: " + result.output);
  CheckObservations(Json::parse(result.output));
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

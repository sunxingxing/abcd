// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "source/generated_fixture.h"

#include <array>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using Json = nlohmann::json;
using Ast = nlohmann::ordered_json;
using std::string;
using std::to_string;

constexpr std::size_t kMaxBytes = 16'000'000;

struct Source {
  string text;
  bool positive;
};

std::vector<Source> Sources(const fs::path& generator, const fs::path& publication) {
  std::istringstream rows(source_fixture::Read(generator, {"--source"}, kMaxBytes, publication));
  std::vector<Source> result;
  for (string line; std::getline(rows, line);) {
    const auto row = Json::parse(line);
    result.push_back({"(" + row.at("source").get<string>() + ")", row.at("positive").get<bool>()});
  }
  Require(result.size() == 208, "expected 208 decoded completion sources");
  return result;
}

void Parse(const std::vector<Source>& sources, const string& node, const string& adapter) {
  std::ofstream out("parse.mjs", std::ios::binary);
  out << "import {pathToFileURL} from 'node:url';\n"
         "const {parseJavaScript}=await import(pathToFileURL(process.argv[2]).href);\n";
  for (const auto& source : sources) {
    out << "console.log(JSON.stringify(parseJavaScript(" << Json(source.text) << ")));\n";
  }
  out.close();
  Require(out.good(), "write parser input");
  cli_fixture::RunTo({node, "--expose-internals", "parse.mjs", adapter}, "trees.jsonl");
}

// Acorn reports UTF-16 code units. The parsed JSON contains validated UTF-8.
std::size_t Offset(const string& source, std::size_t target) {
  std::size_t units = 0, byte = 0;
  while (units < target && byte < source.size()) {
    const auto lead = static_cast<unsigned char>(source[byte]);
    units += lead >= 0xf0 ? 2 : 1;
    byte += lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
  }
  Require(units == target && byte <= source.size(), "invalid Acorn offset");
  return byte;
}

std::array<string, 2> Mutations(const string& source, const Ast& ast) {
  const Ast* debugger = nullptr;
  const Ast* comparison = nullptr;
  std::vector<const Ast*> pending{&ast};
  // Retain property order and visit the last child first, as in the original traversal.
  while (!pending.empty() && (!debugger || !comparison)) {
    const auto* node = pending.back();
    pending.pop_back();
    if (!node->is_object()) continue;
    const auto type = node->value("type", "");
    if (!debugger && type == "DebuggerStatement") debugger = node;
    if (!comparison && type == "BinaryExpression") {
      const auto& op = node->at("operator");
      if (op == "===" || op == "!==") comparison = node;
    }
    for (const auto& value : *node) {
      if (value.is_array()) {
        for (const auto& child : value) pending.push_back(&child);
      } else if (value.is_object()) {
        pending.push_back(&value);
      }
    }
  }
  Require(debugger != nullptr, "missing debugger statement");
  Require(comparison != nullptr, "missing strict comparison");
  auto replace = [&](const Ast& node, const string& text) {
    const auto start = Offset(source, node.at("start").get<std::size_t>());
    const auto end = Offset(source, node.at("end").get<std::size_t>());
    Require(start < end, "empty mutation range");
    return source.substr(0, start) + text + source.substr(end);
  };
  // Inverting the printed condition may also have swapped the arms.
  return {replace(*debugger, ";"), replace(*comparison, comparison->at("operator") == "===" ? "false" : "true")};
}

struct Input {
  const char* expression;
  bool strict_zero = false;
};
constexpr std::array<Input, 14> kInputs{{
    {"undefined"}, {"null"}, {"false"}, {"true"}, {"0", true}, {"-0", true}, {"1"}, {"7"},
    {"NaN"}, {"Infinity"}, {"0n"}, {"Symbol('input')"}, {"{}"}, {"[]"}}};
constexpr Input kCoercion{
    "({[Symbol.toPrimitive](){throw new Error('strict comparison coerced an object');}})"};
constexpr Input kZero{"0", true};

// Native Inspector pause notifications and callback observations only.
// Identity is observed before JSON serialization can erase it.
constexpr char kObserver[] = R"js(
const {Session}=require('node:inspector');
const session=new Session();
session.connect();
let active;
session.on('Debugger.paused',()=>{active?.push('debugger');session.post('Debugger.resume');});
session.post('Debugger.enable');
session.post('Debugger.setPauseOnExceptions',{state:'none'});
const failure=Symbol('input failure');
function observe(fn,value,throws) {
  const trace=[];
  active=trace;
  const input=()=>{trace.push('input');if(throws)throw failure;return value;};
  try {
    const result=fn(input,Symbol('scratch'));
    const data=Array.isArray(result)?['array',result.length,Object.is(result,value)]:
      [typeof result,Object.is(result,-0)?'-0':String(result)];
    return [trace,'return',data];
  } catch(error) {
    return [trace,'throw',Object.is(error,failure),error?.name];
  } finally {active=undefined;}
}
function allocations(a,b) {
  return [Array.isArray(a),Array.isArray(b),Object.is(a,b)];
}
)js";

string Next(std::istream& input) {
  string line;
  Require(static_cast<bool>(std::getline(input, line)), "missing Node observation");
  return line;
}

void Execute(const std::vector<Source>& sources, const string& node) {
  std::ifstream trees("trees.jsonl");
  std::ofstream out("execute.cjs", std::ios::binary);
  out << kObserver << "const values=[";
  for (const auto& input : kInputs) out << input.expression << ',';
  out << "];\ntry {\n";
  for (const auto& source : sources) {
    const auto mutants = Mutations(source.text, Ast::parse(Next(trees)));
    out << "{\nconst fn=Function(" << Json("return " + source.text) << ")();\n"
        << "console.log(JSON.stringify([\n";
    for (std::size_t i = 0; i < kInputs.size(); ++i) {
      for (bool throws : {false, true}) {
        out << "observe(fn,values[" << i << "]," << (throws ? "true" : "false") << "),\n";
      }
    }
    out << "observe(fn," << kCoercion.expression << ",false),\n";
    const auto array_input = source.positive ? 1 : 0;
    out << "allocations(fn(()=>" << array_input << "),fn(()=>" << array_input << ")),\n";
    for (const auto& mutant : mutants) {
      out << "observe(Function(" << Json("return " + mutant) << ")(),0,false),\n";
    }
    out << "]));\n}\n";
  }
  out << "} finally {session.post('Debugger.disable');session.disconnect();}\n";
  out.close();
  Require(out.good(), "write execution input");
  Require(trees.peek() == std::char_traits<char>::eof() && !trees.bad(), "extra syntax trees");
  cli_fixture::RunTo({node, "--expose-internals", "execute.cjs"}, "observations.jsonl");
}

Json Reference(bool positive, Input input, bool throws) {
  const auto trace = Json::array({"debugger", "input"});
  if (throws) return Json::array({trace, "throw", true, nullptr});
  const auto result = positive == input.strict_zero ? Json::array({"number", "7"}) : Json::array({"array", 0, false});
  return Json::array({trace, "return", result});
}

void Compare(const std::vector<Source>& sources) {
  std::ifstream observations("observations.jsonl");
  std::size_t comparisons = 0, mutants = 0;
  for (std::size_t i = 0; i < sources.size(); ++i) {
    const auto batch = Json::parse(Next(observations));
    const auto positive = sources[i].positive;
    Require(batch.is_array() && batch.size() == kInputs.size() * 2 + 4, "incomplete observations");
    std::size_t index = 0;
    auto compare = [&](Input input, bool throws) {
      const auto& actual = batch.at(index++);
      const auto expected = Reference(positive, input, throws);
      if (actual != expected) {
        throw std::runtime_error("source " + to_string(i) + " input " + input.expression +
                                 (throws ? " throwing" : " normal") + " expected " + expected.dump() +
                                 " observed " + actual.dump());
      }
      ++comparisons;
    };
    for (const auto& input : kInputs) {
      for (bool throws : {false, true}) compare(input, throws);
    }
    compare(kCoercion, false);
    Require(batch.at(index++) == Json::array({true, true, false}), "array allocation reused in source " + to_string(i));
    const auto expected = Reference(positive, kZero, false);
    for (const auto* mutation : {"missing debugger", "reversed comparison"}) {
      Require(batch.at(index++) != expected, "undetected " + string(mutation) + " in source " + to_string(i));
      ++mutants;
    }
  }
  Require(observations.peek() == std::char_traits<char>::eof() && !observations.bad(), "extra observations");
  Require(comparisons == 6032 && mutants == 416, "incomplete completion coverage");
  std::cout << sources.size() << " decoded completion sources / " << comparisons
            << " execution and debugger-trace comparisons / " << mutants << " adverse mutants\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: original_completion_source_test original_completion_test node class_reference.mjs");
  const auto generator = fs::absolute(argv[1]);
  const auto node = fs::absolute(argv[2]).string();
  const auto adapter = fs::absolute(argv[3]).string();
  const auto publication = source_fixture::Publication();
  cli_fixture::Workspace workspace;
  const auto sources = Sources(generator, publication);
  Parse(sources, node, adapter);
  Execute(sources, node);
  Compare(sources);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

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

// The tags are indices into the shared JS identity table. A value outside
// this table has identity -1 and cannot match any reference result.
enum Value {
  kUndefined, kNull, kFalse, kZero, kNegativeZero, kNaN, kSeven, kBigInt, kString, kSymbol, kObject,
  kTrue, kInputFailure, kReportFailure, kNextFailure
};
constexpr std::array<const char*, 15> kValues{
    "undefined", "null", "false", "0", "-0", "NaN", "7", "8n", "'value'", "Symbol('value')", "{}",
    "true", "Symbol('input failure')", "Symbol('report failure')", "Symbol('next failure')"};

struct Case {
  int value, rounds, mask, fail_report, fail_next;

  Json Reference() const {
    Json trace = Json::array();
    int reports = 0;
    auto report = [&](int identity) {
      trace.push_back({"report", identity});
      return ++reports == fail_report;
    };
    for (int i = 0;; ++i) {
      trace.push_back({"next", i});
      if (i + 1 == fail_next) return Json::array({trace, "throw", kNextFailure});
      if (i == rounds) return Json::array({trace, "return", kUndefined});
      trace.push_back({"input", i + 1});
      int cell = kTrue;
      if (mask & (1 << i)) {
        if (report(kInputFailure)) return Json::array({trace, "throw", kReportFailure});
      } else {
        cell = value;
      }
      if (report(cell)) return Json::array({trace, "throw", kReportFailure});
    }
  }
};

std::vector<Case> Scenarios() {
  std::vector<Case> cases;
  for (int value = kUndefined; value <= kObject; ++value) {
    for (int rounds : {0, 1, 2, 4}) {
      for (int mask : {0, 1, 2, 5, 15}) {
        for (int report : {0, 1, 3}) {
          for (int next : {0, 1, 3}) cases.push_back({value, rounds, mask, report, next});
        }
      }
    }
  }
  return cases;
}

// Preserve Acorn property order and the original last-in-first-out traversal.
template <class Predicate>
const Ast& Find(const Ast& root, const string& type, Predicate matches) {
  std::vector<const Ast*> pending{&root};
  while (!pending.empty()) {
    const auto* node = pending.back();
    pending.pop_back();
    if (!node->is_object()) continue;
    if (node->value("type", "") == type && matches(*node)) return *node;
    for (const auto& value : *node) {
      if (value.is_array()) {
        for (const auto& child : value) pending.push_back(&child);
      } else if (value.is_object()) {
        pending.push_back(&value);
      }
    }
  }
  throw std::runtime_error("missing " + type + " in generated source");
}

// Acorn offsets count UTF-16 code units. The JSON decoder already validated UTF-8.
std::size_t Offset(const string& source, const Ast& node, const char* field) {
  const auto target = node.at(field).get<std::size_t>();
  std::size_t units = 0, byte = 0;
  while (units < target && byte < source.size()) {
    const auto lead = static_cast<unsigned char>(source[byte]);
    units += lead >= 0xf0 ? 2 : 1;
    byte += lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
  }
  Require(units == target && byte <= source.size(), "invalid Acorn range");
  return byte;
}

std::array<string, 3> Mutations(const string& source, const Ast& ast) {
  const auto any = [](const Ast&) { return true; };
  const auto& loop = Find(ast, "WhileStatement", any);
  string binding;
  const auto& declaration = Find(ast, "VariableDeclaration", [&](const Ast& node) {
    for (const auto& item : node.at("declarations")) {
      const auto& init = item.at("init");
      if (init.contains("value") && init.at("value") == true) {
        binding = item.at("id").at("name").get<string>();
        return true;
      }
    }
    return false;
  });
  const auto start = Offset(source, loop, "start");
  const auto begin = Offset(source, declaration, "start");
  const auto end = Offset(source, declaration, "end");
  Require(begin > start, "per-entry initializer must remain in the loop");
  const auto& assignment = Find(ast, "AssignmentExpression", [&](const Ast& node) {
    return node.at("left").value("name", "") == binding;
  });
  const auto& caught = Find(ast, "CatchClause", any);
  const auto& read = Find(caught.at("body"), "Identifier", [&](const Ast& node) {
    return node.at("name") == caught.at("param").at("name");
  });
  const auto write = Offset(source, assignment, "start");
  const auto finish = Offset(source, assignment, "end");
  const auto hoisted = source.substr(0, start) + source.substr(begin, end - begin) +
                       source.substr(start, begin - start) + source.substr(end);
  const auto premature = source.substr(0, write) + "(" + binding + "=false, " +
                         source.substr(write, finish - write) + ")" + source.substr(finish);
  const auto wrong_catch = source.substr(0, Offset(source, read, "start")) + binding +
                           source.substr(Offset(source, read, "end"));
  return {hoisted, premature, wrong_catch};
}

std::vector<string> Sources(const string& generator) {
  std::istringstream rows(cli_fixture::RunChecked({generator, "--unit-loops"}));
  std::vector<string> sources;
  for (string row; std::getline(rows, row);) {
    sources.push_back("(" + Json::parse(row).at("source").get<string>() + ")");
  }
  Require(sources.size() == 24, "expected 24 decoded loop/catch sources");
  return sources;
}

void Parse(const std::vector<string>& sources, const string& node, const string& adapter) {
  std::ofstream input("parse.mjs", std::ios::binary);
  input << "import {pathToFileURL} from 'node:url';\n"
           "const {parseJavaScript}=await import(pathToFileURL(process.argv[2]).href);\n";
  for (const auto& source : sources) {
    input << "console.log(JSON.stringify(parseJavaScript(" << Json(source) << ")));\n";
  }
  input.close();
  Require(input.good(), "write parser input");
  cli_fixture::RunTo({node, "--expose-internals", "parse.mjs", adapter}, "trees.jsonl");
}

// Only the callable inputs and value/exception observations run in Node.
constexpr char kObserver[] = R"js(
const identify=x=>values.findIndex(v=>Object.is(v,x));
function observe(fn,value,rounds,mask,failReport,failNext) {
  const trace=[];
  let calls=0,reports=0,iterations=0;
  const next=()=>{
    trace.push(['next',iterations]);
    if(++calls===failNext) throw nextFailure;
    return iterations++<rounds;
  };
  const input=()=>{
    trace.push(['input',iterations]);
    if(mask & (1<<(iterations-1))) throw inputFailure;
    return value;
  };
  const report=value=>{
    trace.push(['report',identify(value)]);
    if(++reports===failReport) throw reportFailure;
  };
  try { return [trace,'return',identify(fn(next,input,report))]; }
  catch(error) { return [trace,'throw',identify(error)]; }
}
)js";

void Batch(std::ostream& out, const string& name, const std::vector<Case>& cases) {
  out << "function " << name << "(fn){return [\n";
  for (const auto& c : cases) {
    out << "observe(fn,values[" << c.value << "]," << c.rounds << ',' << c.mask << ','
        << c.fail_report << ',' << c.fail_next << "),\n";
  }
  out << "];}\n";
}

string Next(std::istream& stream) {
  string line;
  Require(static_cast<bool>(std::getline(stream, line)), "missing Node output");
  return line;
}

void Execute(const std::vector<string>& sources, const string& node, const std::vector<Case>& cases,
             const std::vector<Case>& adverse) {
  std::ifstream trees("trees.jsonl");
  std::ofstream out("observe.cjs", std::ios::binary);
  out << "const values=[";
  for (const auto* value : kValues) out << value << ',';
  out << "];\nconst inputFailure=values[" << kInputFailure << "],reportFailure=values[" << kReportFailure
      << "],nextFailure=values[" << kNextFailure << "];\n" << kObserver;
  Batch(out, "original", cases);
  Batch(out, "adverse", adverse);
  auto call = [&](const string& batch, const string& source) {
    out << "console.log(JSON.stringify(" << batch << "(Function(" << Json("return " + source) << ")())));\n";
  };
  for (const auto& source : sources) {
    const auto mutations = Mutations(source, Ast::parse(Next(trees)));
    call("original", source);
    for (const auto& mutant : mutations) call("adverse", mutant);
  }
  Require(trees.peek() == std::char_traits<char>::eof() && !trees.bad(), "extra syntax trees");
  out.close();
  Require(out.good(), "write execution input");
  cli_fixture::RunTo({node, "observe.cjs"}, "observations.jsonl");
}

Json Reference(const std::vector<Case>& cases) {
  Json results = Json::array();
  for (const auto& c : cases) results.push_back(c.Reference());
  return results;
}

void Compare(std::size_t count, const std::vector<Case>& cases, const std::vector<Case>& adverse) {
  const auto expected = Reference(cases);
  const auto witnesses = Reference(adverse);
  std::ifstream observations("observations.jsonl");
  std::size_t comparisons = 0, mutants = 0;
  for (std::size_t row = 0; row < count; ++row) {
    const auto actual = Json::parse(Next(observations));
    Require(actual.is_array() && actual.size() == cases.size(), "incomplete original batch");
    for (std::size_t i = 0; i < cases.size(); ++i) {
      if (actual.at(i) != expected.at(i)) {
        throw std::runtime_error("source " + to_string(row) + " case " + to_string(i) +
                                 " expected " + expected.at(i).dump() + " observed " + actual.at(i).dump());
      }
      ++comparisons;
    }
    for (const auto* name : {"hoisted initializer", "premature write", "wrong catch value"}) {
      const auto changed = Json::parse(Next(observations));
      Require(changed.is_array() && changed.size() == adverse.size(), "incomplete mutant batch");
      Require(changed != witnesses, "undetected " + string(name) + " in source " + to_string(row));
      ++mutants;
    }
  }
  Require(observations.peek() == std::char_traits<char>::eof() && !observations.bad(), "extra observations");
  Require(comparisons == 47520 && mutants == 72, "incomplete loop/catch coverage");
  std::cout << count << " decoded loop/catch sources / " << comparisons << " independent comparisons / "
            << mutants << " adverse mutants\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: flow_units_source_test function_tree_test node class_reference.mjs");
  const auto generator = fs::absolute(argv[1]).string();
  const auto node = fs::absolute(argv[2]).string();
  const auto adapter = fs::absolute(argv[3]).string();
  cli_fixture::Workspace workspace;
  const auto sources = Sources(generator);
  const auto cases = Scenarios();
  std::vector<Case> adverse;
  for (int mask : {1, 2, 5}) adverse.push_back({kSeven, 4, mask, 0, 0});
  Parse(sources, node, adapter);
  Execute(sources, node, cases, adverse);
  Compare(sources.size(), cases, adverse);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

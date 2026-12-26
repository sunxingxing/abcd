// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using Json = nlohmann::json;
using std::string;
using std::to_string;

// Emit explicit invocations from C++. Node only runs the supplied functions
// and records the identity of values that JSON cannot represent directly.
constexpr char kOutput[] = R"js(
let batch = '';
function record(observation) {
  batch += JSON.stringify(observation) + '\n';
  if (batch.length >= 65536) flush();
}
function flush() { process.stdout.write(batch); batch = ''; }
)js";

constexpr char kTreeObserver[] = R"js(
const tokens=[{},{}], failure={};
function observe(fn,flag,limit,point,fault) {
  const trace=[];
  let seeds=0,checks=0;
  function touch(event) { trace.push(event); if(trace.length===point) throw fault; }
  function seed() { touch('seed'); return tokens[limit===null ? seeds++ : seeds++%tokens.length]; }
  function report(value) { touch(['report',tokens.indexOf(value)]); }
  function condition() { touch('condition'); return checks++<limit; }
  let result;
  try { result=['return',tokens.indexOf(fn(seed,report,limit===null ? flag : condition))]; }
  catch(e) { result=['throw',e===failure?'failure':e===undefined?'undefined':String(e)]; }
  record([trace,result]);
}
)js";

constexpr char kLayoutObserver[] = R"js(
function observe(fn,bits,point,undef) {
  const trace=[], fault={};
  function event(x) { trace.push(x); if(trace.length===point) throw undef?undefined:fault; }
  let thrown=0;
  try { fn(n=>event(n),e=>event(-1-e),n=>bits[n]==='1'); }
  catch(e) { thrown=e===fault?1:e===undefined?2:3; }
  record([trace,thrown]);
}
function nested(fn,route,first,second) {
  const trace=[], result={}, fault={};
  const identity=value=>[undefined,fault,result].indexOf(value);
  function emit(name,payload) {
    trace.push([name,identity(payload)]);
    if(name===second) throw fault;
    if(name===first) throw undefined;
    return result;
  }
  let outcome;
  try { outcome=['return',identity(fn(route,emit))]; }
  catch(e) { outcome=['throw',identity(e)]; }
  record([trace,outcome]);
}
)js";

struct Oracle {
  struct Check {
    string expected;
    int mutation;
  };
  std::ofstream input{"observations.cjs", std::ios::binary};
  std::vector<Check> checks;
  int groups = 0;

  void Expect(const Json& expected, int mutation = 0) {
    checks.push_back({expected.dump(), mutation});
  }

  int Compare(const string& node, int layout_groups = 0) {
    input << "\nflush();\n";
    input.close();
    Require(input.good(), "write Node inputs");
    cli_fixture::RunTo({node, "observations.cjs"}, "observations.jsonl");
    std::ifstream observations("observations.jsonl");
    auto next = [&] {
      string line;
      Require(static_cast<bool>(std::getline(observations, line)), "missing Node observation");
      if (line.ends_with('\r')) line.pop_back();
      return line;
    };
    std::set<int> detected;
    for (std::size_t i = 0; i < checks.size(); ++i) {
      const auto& [expected, mutation] = checks[i];
      const auto actual = next();
      // All observations are arrays of ASCII event names and small integer identities.
      if (actual != expected) {
        throw std::runtime_error("case " + to_string(i) + " expected " + expected + " observed " + actual);
      }
      if (!mutation) continue;
      const auto changed = next();
      if (layout_groups && mutation > layout_groups) {
        // Lost exits must each be detected on the fault-free route and still return the result object.
        Require(changed != expected, "undetected nested mutation in case " + to_string(i));
        Require(Json::parse(changed).at(1) == Json::array({"return", 2}), changed);
      }
      if (changed != expected) detected.insert(mutation);
    }
    Require(observations.peek() == std::char_traits<char>::eof() && !observations.bad(), "extra Node output");
    return static_cast<int>(detected.size());
  }
};

Json TreeResult(bool loop, bool phi, bool branch, int limit, int point, bool undef) {
  Json trace = Json::array();
  auto touch = [&](const Json& event) {
    trace.push_back(event);
    return static_cast<int>(trace.size()) == point;
  };
  auto thrown = [&] { return Json::array({trace, {"throw", undef ? "undefined" : "failure"}}); };
  int saved = 0;
  if (touch("seed")) return thrown();
  auto update = [&] {
    if (!phi) return touch({"report", saved});
    if (touch("seed")) return true;
    saved ^= 1;
    return false;
  };
  if (loop) {
    for (int i = 0;; ++i) {
      if (touch("condition")) return thrown();
      if (i == limit) break;
      if (update() || touch({"report", saved})) return thrown();
    }
  } else {
    if (branch && update()) return thrown();
    if (touch({"report", saved})) return thrown();
  }
  return Json::array({trace, {"return", saved}});
}

string ReplaceFirst(const string& source, const std::regex& pattern, const string& replacement) {
  return std::regex_replace(source, pattern, replacement, std::regex_constants::format_first_only);
}

Json Trees(const std::vector<Json>& rows, const string& node) {
  Oracle oracle;
  oracle.input << kOutput << kTreeObserver;
  int transfers = 0, branches = 0;
  const std::regex labelled(R"(\bbreak\s+[$\w]+\s*;)");
  const std::regex exit(R"(\bbreak\s*;)");
  const std::regex branch(R"(\bif \([^\n]+\) \{)");
  for (const auto& row : rows) {
    const bool loop = row.at("loop").get<bool>();
    const bool phi = row.at("phi").get<bool>();
    const auto source = row.at("source").get<string>();
    const bool transfer = loop || std::regex_search(source, labelled);
    // Never disable the loop termination test.
    const auto mutant = loop ? ReplaceFirst(source, exit, "return;")
                             : transfer ? ReplaceFirst(source, labelled, ";")
                                        : ReplaceFirst(source, branch, "if (false) {");
    Require(mutant != source, source);
    ++(transfer ? transfers : branches);
    const int group = ++oracle.groups;
    oracle.input << "{\nconst original=Function(" << Json("return (" + source + ");") << ")();\n"
                 << "const mutant=Function(" << Json("return (" + mutant + ");") << ")();\n";
    auto cases = [&](const string& flag, int limit, bool take) {
      for (int point = 0; point < (loop ? 16 : 4); ++point) {
        for (bool undef : {false, true}) {
          for (auto fn : {"original", "mutant"}) {
            oracle.input << "observe(" << fn << ',' << flag << ',' << (loop ? to_string(limit) : "null")
                         << ',' << point << ',' << (undef ? "undefined" : "failure") << ");\n";
          }
          oracle.Expect(TreeResult(loop, phi, take, limit, point, undef), group);
        }
      }
    };
    if (loop) {
      for (int limit : {0, 1, 2, 5}) cases("undefined", limit, false);
    } else {
      for (const string flag : {"false", "0", "true", "1", "null", "undefined", "''", "{}", "NaN"}) {
        cases(flag, 0, flag != "false" && flag != "0");
      }
    }
    oracle.input << "}\n";
  }
  Require(transfers > 0 && branches > 0, "missing transfer or branch mutations");
  Require(oracle.Compare(node) == oracle.groups, "undetected tree mutation");
  return {{"graphs", rows.size()}, {"cases", oracle.checks.size()},
          {"mutants", {{"transfer", transfers}, {"branch", branches}}}};
}

using Arc = std::array<int, 2>;
using Index = std::map<int, int>;
struct Counts {
  int closed = 0, trees = 0, guards = 0, joins = 0, mixed = 0, local = 0, peak = 0;
};

Index Pairs(const Json& row, const char* key) {
  Index result;
  for (const auto& pair : row.value(key, std::vector<Arc>{})) result[pair[0]] = pair[1];
  return result;
}

string Edge(int edge) { return "edge(" + to_string(edge) + ");"; }
string Choose(int id) { return "choose(" + to_string(id) + ")"; }
string Node(int id) { return "node(" + to_string(id) + ");"; }

struct Layout {
  const Json& row;
  Counts& counts;
  const std::vector<int> order = row.at("order").get<std::vector<int>>();
  const std::vector<std::vector<Arc>> edges = row.at("edges").get<std::vector<std::vector<Arc>>>();
  const Index local = Pairs(row, "local"), bodies = Pairs(row, "closedArms"), ends = Pairs(row, "trees"),
              follows = Pairs(row, "guards"), cuts = Pairs(row, "joins");

  void Tree(int start, int end, string& source) const {
    Require(start < end && end <= static_cast<int>(order.size()), "tree extent");
    const int root = order.at(start);
    const int cut = cuts.contains(start) ? cuts.at(start) : -1;
    if (cuts.contains(start)) {
      Require(order.at(end) == cut, "tree join");
      ++counts.joins;
      if (std::any_of(order.begin() + start, order.begin() + end,
                      [&](int id) { return edges.at(id).empty(); })) ++counts.mixed;
    }
    ++counts.trees;
    for (int i = start + 1; i < end; ++i) {
      Require(row.at("openings").at(i) == Json::array(), "label inside decision tree");
    }
    // The outer sequence owns the cut. Local continuations resume after both arms.
    struct Resume { int id; };
    std::vector<std::variant<int, string, Resume>> pending{root};
    std::set<int> remaining(order.begin() + start, order.begin() + end), deferred;
    while (!pending.empty()) {
      auto item = std::move(pending.back());
      pending.pop_back();
      if (const auto* text = std::get_if<string>(&item)) {
        source += *text;
        continue;
      }
      int id;
      if (const auto* resume = std::get_if<Resume>(&item)) {
        id = resume->id;
        Require(deferred.erase(id) == 1, "unexpected local resume");
      } else {
        id = std::get<int>(item);
      }
      if (id == cut || deferred.contains(id)) continue;
      if (local.contains(id)) {
        const int next = local.at(id);
        Require(!follows.contains(id) && !deferred.contains(next) && remaining.contains(next), "invalid local join");
        deferred.insert(next);
        pending.emplace_back(Resume{next});
        ++counts.local;
      }
      Require(remaining.erase(id) == 1, "duplicate or foreign tree node");
      if (id != root) Require(row.at("targets").at(id).is_null(), "labelled tree interior");
      source += Node(id);
      const auto& arcs = edges.at(id);
      if (arcs.empty()) {
        source += "break exit;";
      } else if (arcs.size() == 1) {
        source += Edge(arcs[0][0]);
        pending.emplace_back(arcs[0][1]);
      } else {
        Require(arcs.size() == 2, "tree arity");
        if (follows.contains(id)) {
          ++counts.guards;
          const int after = arcs[0][1] == follows.at(id) ? 0 : 1;
          Require(arcs[after][1] == follows.at(id), "guard continuation");
          const auto& arm = arcs[1 - after];
          source += string("if(") + (after ? "" : "!") + Choose(id) + "){" + Edge(arm[0]);
          pending.emplace_back(arcs[after][1]);
          pending.emplace_back("}" + Edge(arcs[after][0]));
          pending.emplace_back(arm[1]);
        } else {
          source += "if(" + Choose(id) + "){" + Edge(arcs[0][0]);
          pending.emplace_back(string("}"));
          pending.emplace_back(arcs[1][1]);
          pending.emplace_back("}else{" + Edge(arcs[1][0]));
          pending.emplace_back(arcs[0][1]);
        }
      }
    }
    Require(remaining.empty() && deferred.empty(), "unvisited nodes or deferred continuations");
  }

  string Source() const {
    string source = "\"use strict\"; exit: {\n";
    int depth = 0;
    std::vector<Arc> resume;
    const auto size = static_cast<int>(order.size());
    for (int i = 0; i < size; ++i) {
      const int id = order.at(i);
      while (!resume.empty() && resume.back()[0] == i) {
        source += "}else{" + Edge(resume.back()[1]) + "}";
        resume.pop_back();
      }
      if (!row.at("targets").at(id).is_null()) {
        source += "}\n";
        --depth;
      }
      for (const auto& scope : row.at("openings").at(i)) {
        source += "L" + row.at("scopes").at(scope.get<int>()).at(1).dump() + ": {\n";
        counts.peak = std::max(counts.peak, ++depth);
      }
      const auto& arcs = edges.at(id);
      if (bodies.contains(i)) {
        const int stop = bodies.at(i);
        const bool inverted = arcs.at(1)[1] == order.at(i + 1);
        const auto& body = arcs.at(inverted ? 1 : 0);
        const auto& other = arcs.at(inverted ? 0 : 1);
        Require(body[1] == order.at(i + 1) && other[1] == order.at(stop), "closed arm targets");
        Require(resume.empty() || stop <= resume.back()[0], "crossing closed arms");
        resume.push_back({stop, other[0]});
        source += Node(id) + "if(" + (inverted ? "!" : "") + Choose(id) + "){" + Edge(body[0]);
        ++counts.closed;
      } else if (ends.contains(i)) {
        const int end = ends.at(i);
        Tree(i, end, source);
        i = end - 1;
      } else {
        source += Node(id) + "\n";
        auto emit = [&](Arc arc) {
          return Edge(arc[0]) + (i + 1 < size && arc[1] == order[i + 1] ? "" : "break L" + to_string(arc[1]) + ";");
        };
        if (arcs.empty()) source += "break exit;\n";
        else if (arcs.size() == 1) source += emit(arcs[0]) + "\n";
        else {
          Require(arcs.size() == 2, "layout arity");
          source += "if(" + Choose(id) + "){" + emit(arcs[0]) + "}else{" + emit(arcs[1]) + "}\n";
        }
      }
    }
    Require(resume.empty() && depth == 0, "unbalanced layout");
    return source + "}";
  }

  void Observe(Oracle& oracle) const {
    const auto source = Source();
    static const std::regex transfer(R"(break L\d+;)");
    const auto mutant = ReplaceFirst(source, transfer, "");
    const int group = mutant == source ? 0 : ++oracle.groups;
    auto& out = oracle.input;
    out << "{\nconst f=Function('node','edge','choose'," << Json(source) << ");\n";
    if (group) out << "const m=Function('node','edge','choose'," << Json(mutant) << ");\n";
    for (std::uint32_t seed = 0; seed < 32; ++seed) {
      string bits;
      // Unsigned wraparound implements the low 32 bits of Math.imul and >>>.
      for (std::uint32_t n = 0; n < edges.size(); ++n) {
        const std::uint32_t word = (n + 1) * 1103515245u + (seed + 1) * 12345u;
        bits += (word >> ((n + seed) % 16)) & 1u ? '1' : '0';
      }
      out << "{const bits='" << bits << "';\n";
      // Original graph interpreter, with disjoint integer tags for nodes and edges.
      std::vector<int> events;
      int id = order.at(0);
      for (;;) {
        events.push_back(id);
        const auto& arcs = edges.at(id);
        if (arcs.empty()) break;
        const auto& arc = arcs.at(arcs.size() == 1 || bits.at(id) == '1' ? 0 : 1);
        events.push_back(-1 - arc[0]);
        id = arc[1];
      }
      for (std::size_t point = 0; point < 8; ++point) {
        const bool throws = point && point <= events.size();
        const std::vector<int> trace(events.begin(), throws ? events.begin() + point : events.end());
        for (bool undef : {false, true}) {
          const auto args = ",bits," + to_string(point) + (undef ? ",true);\n" : ",false);\n");
          out << "observe(f" << args;
          if (group) out << "observe(m" << args;
          oracle.Expect(Json::array({trace, throws ? (undef ? 2 : 1) : 0}), group);
        }
      }
      out << "}\n";
    }
    out << "}\n";
  }
};

string NestedSource(const Json& row, bool cleanup, const string& route_two) {
  const auto& targets = row.at("continuations");
  const auto early = targets.at(0).dump(), middle = targets.at(1).dump(), late = targets.at(2).dump();
  const auto body = "try {emit('body');" + route_two + "if (route === 1) break L" + middle +
                    ";break L" + early + ";} catch (error) {emit('handler', error);"
                    "if (route === 3) break L" + late + ";break L" + middle + ";}";
  string source = "\"use strict\";\n";
  std::size_t i = 0;
  for (const auto& id : row.at("order")) {
    if (row.at("ends").at(i).get<bool>()) source += "}\n";
    for (const auto& label : row.at("openings").at(i)) source += "L" + label.dump() + ": {\n";
    if (id == row.at("anchor")) {
      source += cleanup ? "try {" + body + "} finally { emit('cleanup'); }\n" : body + "\n";
    } else if (id == targets.at(2)) source += "return emit('suffix');\n";
    else if (id == targets.at(1)) source += "emit('middle');\n";
    else if (id == targets.at(0)) source += "emit('early');\n";
    else source += "emit('entry');\n";
    ++i;
  }
  return source;
}

Json NestedResult(int route, bool cleanup, const string& first, const string& second) {
  // Payload identities: 0 undefined, 1 injected object, 2 return object.
  Json trace = Json::array();
  struct Fault { int identity; };
  auto emit = [&](const string& name, int payload = 0) {
    trace.push_back({name, payload});
    if (name == second) throw Fault{1};
    if (name == first) throw Fault{0};
  };
  try {
    emit("entry");
    int target;
    try {
      try {
        emit("body");
        target = route == 2 ? 2 : route == 1 ? 1 : 0;
      } catch (Fault error) {
        emit("handler", error.identity);
        target = route == 3 ? 2 : 1;
      }
    } catch (Fault) {
      if (cleanup) emit("cleanup");
      throw;
    }
    if (cleanup) emit("cleanup");
    if (target == 0) emit("early");
    if (target != 2) emit("middle");
    emit("suffix");
    return Json::array({trace, {"return", 2}});
  } catch (Fault thrown) {
    return Json::array({trace, {"throw", thrown.identity}});
  }
}

void Nested(const Json& row, Oracle& oracle) {
  const auto route_two = "if (route === 2) break L" + row.at("continuations").at(2).dump() + ";";
  for (bool cleanup : {false, true}) {
    const auto source = NestedSource(row, cleanup, route_two);
    auto lost = source;
    lost.erase(lost.find(route_two), route_two.size());
    auto& out = oracle.input;
    out << "{\nconst f=Function('route','emit'," << Json(source) << ");\n"
        << "const m=Function('route','emit'," << Json(lost) << ");\n";
    for (int route : {0, 1, 2, 3}) {
      for (const string first : {"", "entry", "body", "handler", "cleanup", "early", "middle", "suffix"}) {
        for (const string second : {"", "handler", "cleanup", "middle", "suffix"}) {
          const auto args = "," + to_string(route) + "," + (first.empty() ? "undefined" : Json(first).dump()) +
                            "," + (second.empty() ? "undefined" : Json(second).dump()) + ");\n";
          out << "nested(f" << args;
          const bool mutate = route == 2 && first.empty() && second.empty();
          if (mutate) out << "nested(m" << args;
          oracle.Expect(NestedResult(route, cleanup, first, second), mutate ? ++oracle.groups : 0);
        }
      }
    }
    out << "}\n";
  }
}

Json Layouts(const std::vector<Json>& rows, const string& node) {
  Oracle oracle;
  oracle.input << kOutput << kLayoutObserver;
  Counts counts;
  for (const auto& row : rows) {
    if (!row.value("nested", false)) Layout{row, counts}.Observe(oracle);
  }
  const auto cases = oracle.checks.size();
  const int layout_groups = oracle.groups;
  Require(counts.closed && counts.trees && counts.guards && counts.joins && counts.mixed && counts.local,
          "missing forward layout coverage");
  for (const auto& row : rows) {
    if (row.value("nested", false)) Nested(row, oracle);
  }
  const auto nested = oracle.checks.size() - cases;
  Require(nested > 0, "missing nested cases");
  Require(layout_groups > 0, "missing layout mutations");
  const int mutations = oracle.Compare(node, layout_groups);
  Require(mutations > oracle.groups - layout_groups, "no layout mutation detected");
  return {{"graphs", rows.size()}, {"cases", cases}, {"nestedCases", nested}, {"trees", counts.trees},
          {"guards", counts.guards}, {"closedArms", counts.closed}, {"joins", counts.joins},
          {"localJoins", counts.local}, {"mixed", counts.mixed}, {"mutations", mutations}, {"peakDepth", counts.peak},
          {"scope", "forward layout and original edge events; not decompiler integration"}};
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: forward_source_test tree|layout generator node");
  const string mode = argv[1];
  Require(mode == "tree" || mode == "layout", mode);
  const auto generator = fs::absolute(argv[2]).string();
  const auto node = fs::absolute(argv[3]).string();
  cli_fixture::Workspace workspace;
  std::istringstream output(cli_fixture::RunChecked({generator}));
  std::vector<Json> rows;
  for (string line; std::getline(output, line);) {
    if (line.ends_with('\r')) line.pop_back();
    if (mode == "tree" || line.starts_with('{')) rows.push_back(Json::parse(line));
  }
  std::cout << (mode == "tree" ? Trees(rows, node) : Layouts(rows, node)) << '\n';
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

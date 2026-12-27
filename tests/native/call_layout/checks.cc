// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "contract.h"
#include "cli_fixture.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace call_layout {
namespace {
using cli_fixture::Require;
using Json = nlohmann::json;
using std::string;
using std::string_view;
using std::to_string;

std::size_t Index(const Layout& layout, const string& symbol) {
  const auto it = std::ranges::find(layout.order, symbol);
  Require(it != layout.order.end(), layout.name + " missing " + symbol);
  return static_cast<std::size_t>(it - layout.order.begin());
}

void Ordered(const string& text, std::initializer_list<string_view> parts) {
  std::size_t next = 0;
  for (const auto part : parts) {
    const auto at = text.find(part);
    if (at == string::npos || at < next)
      throw std::runtime_error("missing or out of order: " + string(part) + "\n" + text);
    next = at + part.size();
  }
}

std::size_t Count(string_view text, string_view part) {
  std::size_t count = 0;
  for (auto at = text.find(part); at != text.npos; at = text.find(part, at + part.size()))
    ++count;
  return count;
}

void PrivateArguments(const string& caller, const string& call, unsigned count) {
  const auto at = caller.find(call);
  Require(at != string::npos, caller);
  for (unsigned slot = 0; slot < count; ++slot)
    Require(caller.find("s.x" + to_string(slot) + " =") >= at, caller);
}

// The stack reload after BL can fault. The body must publish X0 before
// returning, and the adapter must not defer or duplicate that publication.
void CheckEffect(const Json& row, const string& caller, std::size_t id,
                 unsigned result, std::initializer_list<unsigned> widths, bool alias, bool named,
                 const string& local = {}) {
  Json inputs = Json::array();
  string parameters = "RegisterState& s", arguments = "s";
  unsigned slot = 0;
  for (auto width : widths) {
    const bool reference = alias && slot == 0;
    inputs.push_back({{"register", slot}, {"bits", width}, {"aliases_state_slot", reference}});
    const auto reg = to_string(slot++);
    parameters += reference ? ", u64& inout" + reg : ", const u" + to_string(width) + " input" + reg;
    arguments += width == 32 ? ", u32(s.x" + reg + ")" : ", s.x" + reg;
  }
  const Json expected{{"inputs", inputs}, {"result_register", 0}, {"result_bits", result},
                      {"requires_register_state", true}, {"preserves_effects", true},
                      {"result_on_normal_return", true}, {"adapter_commits_result", false}};
  Require(!row.contains("scalar_projection") && row.at("stateful_interface") == expected, row.dump());
  const auto effect = "effect_" + to_string(id);
  const string returned = !local.empty() ? local : named ? "result" : alias ? "inout0"
                                                                      : result == 32 ? "u32(s.x0)" : "s.x0";
  Ordered(caller, {"u" + to_string(result) + " " + effect + "(" + parameters + ") {",
                   "return " + returned + ";", "void function_" + to_string(id) + "(RegisterState& s) {",
                   "\n  " + effect + "(" + arguments + ");"});
}

void CheckFinalCall(const string& caller, const string& width, const string& link,
                    const string& helper, const string& arguments) {
  const auto call = helper + "(" + arguments + ");";
  Ordered(caller, {width + " " + helper + "(", link,
                   "const " + width + " result = " + call, "s.x0 = result;",
                   "s.x30 = s.load_le<64>(", "return result;"});
  Require(Count(caller, call) == 1 && Count(caller, "s.x0 =") == 1, caller);
}

void CheckTail(unsigned i, const Layout& layout, const std::vector<string>& sources,
               const string& link) {
  const auto worker_id = Index(layout, "worker");
  const auto middle_id = Index(layout, "middle");
  const auto worker = "compute_" + to_string(worker_id);
  const auto middle = "compute_" + to_string(middle_id);
  const bool narrow = i >= 46 && i < 48;
  const string result = i >= 48 && i < 50 ? "u32" : "u64";
  for (const auto id : {worker_id, middle_id}) {
    const auto& helper = id == worker_id ? worker : middle;
    const bool word = id == middle_id && narrow;
    const string width = word ? "u32" : "u64";
    const string argument = word ? "u32(s.x1)" : "s.x1";
    Ordered(sources.at(id), {result + " " + helper + "(u64 input0, " + width + " input1, u64& output1) {",
                             "s.x0 = " + helper + "(s.x0, " + argument + ", s.x1);"});
  }
  const auto& wrapper = sources.at(middle_id);
  if (i >= 50) {
    Ordered(wrapper, {i >= 52 ? "const u64 result = input0 + input1;" : "const u64 local1 = input1 + input0;",
                      i >= 52 ? "const u64 local1 = u32(u32(input1) + 1u);" : "const u64 result = input0 + local1;",
                      "return " + worker + "(result, local1, output1);"});
  } else if ((i >= 40 && i < 44) || narrow) {
    const string arg = narrow ? "u64(local1)" : "local1";
    Ordered(wrapper, {narrow ? "const u32 local1 = input1 + 1u;" : "const u64 local1 = input1 + 1ull;",
                      "return " + worker + "(input0, " + arg + ", output1);"});
    Require(wrapper.find("u32 result") == string::npos && wrapper.find("u64 result") == string::npos,
            wrapper);
  } else {
    const string arg = i >= 38 && i < 40 ? "result" : "input0";
    Ordered(wrapper, {"return " + worker + "(" + arg + ", input1, output1);"});
  }
  if (i >= 42 && i < 46) {
    const string bypass = i < 44 ? "output1 = local1;" : "output1 = input1;";
    const auto at = wrapper.find(bypass);
    Require(at != string::npos, wrapper);
    const auto next = wrapper.find_first_not_of(" \t\r\n\f\v", at + bypass.size());
    Require(next != string::npos && string_view(wrapper).substr(next).starts_with("return input0;"), wrapper);
  }
  const auto& caller = sources.at(Index(layout, "outer"));
  string arguments = "input0, input1, s.x1";
  if (narrow || i >= 52) {
    Ordered(caller, {"const u64 value2 = input1 | ", link});
    arguments = narrow ? "input0, u32(value2), s.x1" : "input0, value2, s.x1";
  } else if (i >= 48 && i < 50) {
    Ordered(caller, {"const u64 value2 = input0 | ", link});
    arguments = "value2, input1, s.x1";
  }
  CheckFinalCall(caller, result, link, middle, arguments);
}
}  // namespace

void CheckSource(unsigned i, const Layout& layout, const Json& rows, const std::vector<string>& sources) {
  Require(rows.size() == layout.order.size() && sources.size() == rows.size(), layout.name);
  for (std::size_t j = 0; j < rows.size(); ++j) {
    const auto& row = rows.at(j);
    Require(row.at("symbol") == layout.order[j], row.dump());
    if ((i >= 4 && i < 12) || (i >= 36 && i < 58) || (i >= 64 && i < 68))
      Require(!row.contains("scalar_projection"), row.dump());
  }
  if (i < 24) return;
  const auto outer = Index(layout, "outer");
  const auto& row = rows.at(outer);
  const auto& caller = sources.at(outer);
  auto link = [&](unsigned offset) {
    return "s.x30 = " + to_string(row.at("va").get<std::uint64_t>() + offset) + "ull;";
  };
  auto scalar = [&](const string& symbol) { return "scalar_" + to_string(Index(layout, symbol)); };
  auto effect = [&](unsigned bits, std::initializer_list<unsigned> inputs, bool alias = false) {
    const bool named = i < 26 || (i >= 34 && i < 58) || (i >= 60 && i < 68) || i >= 72;
    CheckEffect(row, caller, outer, bits, inputs, alias, named);
  };
  if (i >= 76) {
    const unsigned bits = i < 78 ? 32 : 64;
    CheckEffect(row, caller, outer, bits, {bits, 64}, false, false, "call_result2");
    const auto call = scalar("worker") + (bits == 32 ? "(input0, u32(input1));" : "(input0, input1);");
    Ordered(caller, {link(8), "const u" + to_string(bits) + " call_result2 = " + call,
                     "s.x0 = call_result2;",
                     bits == 32 ? "s.x2 = u64(call_result2) + input1;" : "s.x2 = call_result2 + input1;",
                     "s.x30 = s.load_le<64>(", "return call_result2;"});
    Require(Count(caller, call) == 1 && Count(caller, "s.x0 =") == 1, caller);
    return;
  }
  if (i < 32) {
    const unsigned width = i < 30 ? 32 : 64;
    const Json projection{{"inputs", Json::array({{{"register", 0}, {"bits", width}},
                                                  {{"register", 1}, {"bits", 32}}})},
                          {"result_register", 0}, {"result_bits", width}};
    for (std::size_t j = 0; j < rows.size(); ++j) {
      const auto& symbol = layout.order[j];
      if (j == outer && i < 28) {
        // A resolved BLR still reads architectural operands.
        if (i < 26) {
          effect(32, {32, 32});
          CheckFinalCall(caller, "u32", link(8), scalar("middle"), "input0, input1");
        } else {
          Require(!row.contains("stateful_interface") && !row.contains("scalar_projection"), row.dump());
          Ordered(caller, {link(12), "s.x0 = " + scalar("middle") + "(u32(s.x0), u32(s.x1));"});
        }
      } else {
        Require(rows.at(j).at("scalar_projection") == projection, rows.at(j).dump());
        const auto& text = sources.at(j);
        Ordered(text, {"(u" + to_string(width) + " input0, u32 input1)"});
        if (symbol != "worker")
          Ordered(text, {"return " + scalar(symbol == "middle" ? "worker" : "middle") + "(input0, input1);"});
      }
    }
    return;
  }
  if (i < 36) {
    // Both definitions of the private Phi now share one conditional
    // initializer. The single-use addition after the call folds into SUB.
    Require(!row.contains("scalar_projection") && Count(caller, "value3 = ") == 1, caller);
    const string x = i < 34 ? "s.x0" : "input0";
    const string y = i < 34 ? "s.x1" : "input1";
    const auto select = "const u64 value3 = (" + y + (i % 2 ? " == 0" : " != 0") +
                        ") ? " + x + " - 1ull : " + x + " + 1ull;";
    if (i >= 34) {
      effect(64, {64, 64});
      Require(Count(caller, "s.x0 =") == 1, caller);
      Ordered(caller, {select, "const u64 value6 = value3 + 2ull;", link(28),
                       "const u64 call_result7 = " + scalar("middle") + "(value6, input1);",
                       "result = call_result7 + 7ull - input1;", "s.x0 = result;",
                       "s.x30 = s.load_le<64>(", "return result;"});
    } else {
      Require(caller.find("s.x0 = scalar_") == string::npos, caller);
      Ordered(caller, {select, "s.x0 = value3 + 2ull;", link(28),
                       "s.x0 = s.x0 + 7ull - s.x1;"});
    }
    return;
  }
  if (i < 54) {
    effect(i >= 48 && i < 50 ? 32 : 64, {64, 64});
    CheckTail(i, layout, sources, link((i >= 46 && i < 50) || i >= 52 ? 12 : 8));
    return;
  }
  const auto worker = "compute_" + to_string(Index(layout, "worker"));
  if (i < 58) {
    const string from = i < 56 ? "u32" : "u64";
    const string to = i < 56 ? "u64" : "u32";
    const unsigned bits = i < 56 ? 32 : 64;
    effect(i < 56 ? 64 : 32, {bits, bits});
    const auto args = to + "(value2), " + to + "(value3), s.x1";
    Ordered(caller, {"const " + from + " value2 = ", "const " + from + " value3 = ", link(16)});
    CheckFinalCall(caller, to, link(16), worker, args);
    PrivateArguments(caller, worker + "(" + args + ");", 2);
  } else if (i < 60) {
    // No incoming register is needed. All eight arguments are local.
    Require(!row.contains("stateful_interface"), row.dump());
    string args;
    for (unsigned r = 0; r < 8; ++r) {
      if (r) args += ", ";
      args += "value" + to_string(9 - r);
    }
    for (unsigned r = 1; r < 8; ++r) args += ", s.x" + to_string(r);
    PrivateArguments(caller, "s.x0 = " + worker + "(" + args + ");", 8);
  } else if (i < 64) {
    const string from = i < 62 ? "u32" : "u64";
    const string to = i < 62 ? "u64" : "u32";
    effect(i < 62 ? 64 : 32, {i < 62 ? 32u : 64u});
    Ordered(caller, {link(8), "const " + from + " call_result2 = " + scalar("middle") + "(input0);",
                     link(12)});
    CheckFinalCall(caller, to, link(12), scalar("worker"), to + "(call_result2)");
  } else if (i < 68) {
    // The reference output follows the six instruction-based names.
    effect(i < 66 ? 64 : 32, {64, 64});
    const auto call = "const u64 call_result2 = " + worker + "(input0, input1, value7);";
    Ordered(caller, {"u64 value7;", call, i < 66 ? "const u64 result = call_result2 + value7;"
                                                 : "const u32 result = u32(u32(call_result2) + u32(value7));",
                     "s.x0 = result;", "s.x1 = 17ull;", "return result;"});
    Ordered(caller, {link(8), call});
    Require(Count(caller, "s.x1") == 2, caller);
  } else if (i < 72) {
    // X0 can bypass the call. Its entry operand aliases the live register.
    effect(64, {64, 64}, true);
    Ordered(caller, {"u64 value10;", worker + "(inout0, input1, value10);"});
    Ordered(caller, {"value10 = u32(9u);", "inout0 = inout0 + value10;"});
  } else if (i < 74) {
    effect(64, {32, 64});
    Ordered(caller, {"const u64 value2 = input1 | ", link(12),
                     "const u32 call_result3 = " + scalar("worker") + "(input0, u32(value2));",
                     "const u64 result = u64(call_result3) + value2;", "s.x0 = result;",
                     "s.x1 = 17ull;", "return result;"});
    Require(Count(caller, "s.x1") == 2, caller);
  } else {
    effect(64, {32, 64});
    Require(caller.find("value3") == string::npos, caller);
    Ordered(caller, {"const u32 call_result4 = " + scalar("middle") + "(input0, u32(value2));",
                     "const u64 call_result5 = " + scalar("worker") + "(u64(call_result4), value2);",
                     "const u64 result = call_result5 + 7ull;", "s.x0 = result;",
                     "s.x1 = 17ull;", "s.x2 = 19ull;", "return result;"});
    Require(Count(caller, "s.x1") == 2 && Count(caller, "s.x2") == 1, caller);
  }
}

void CheckResults(unsigned i, std::string_view actual) {
  if (i < 36) return;
  auto check = [&](std::initializer_list<std::uint64_t> expected) {
    Require(actual.size() >= expected.size() * 8, "short call result");
    unsigned reg = 0;
    for (auto value : expected) {
      std::uint64_t observed = 0;
      for (unsigned byte = 0; byte < 8; ++byte)
        observed |= std::uint64_t{static_cast<unsigned char>(actual[8 * reg + byte])} << (8 * byte);
      if (observed != value)
        throw std::runtime_error("layout " + to_string(i) + " X" + to_string(reg) + " expected " +
                                 to_string(value) + ", observed " + to_string(observed));
      ++reg;
    }
  };
  if (i >= 76) check({42, 1, 43});
  else if (i >= 74) check({0x200000032ull, 17, 19});
  else if (i >= 72) check({0x20000002bull, 17});
  else if (i >= 68) check({i < 70 ? 0x20000002bull : 50, 17});
  else if (i >= 64) check({i < 66 ? 0x20000002bull : 43, 17});
  else if (i >= 60) check({i < 62 ? 0x100000001ull : 1, 1});
  else if (i >= 58) check({43, 3, 4});
  else if (i >= 56) check({2, 0xfffffffdu});
  else if (i >= 54) check({0x100000002ull, 0x1fffffffdull});
  else if (i >= 52) {
    const auto entry = i == 52 ? 0x100000001ull : 0x1ffffffffull;
    const auto prepared = entry + 41;
    const auto written = prepared + static_cast<std::uint32_t>(entry + 1);
    check({written ^ prepared, written});
  } else if (i >= 50) check({46, 125});
  else if (i == 49) check({0xffffffd5u, 0xfffffffffffffffeull});
  else if (i == 48) check({47, 6});
  else if (i == 47) check({0, 41});
  else if (i == 46) check({2, 43});
  else if (i >= 42) {
    constexpr unsigned bypass[][2]{{2, 43}, {41, 2}, {3, 42}, {41, 1}};
    const auto& pair = bypass[i - 42];
    check({pair[0], pair[1]});
  } else {
    constexpr unsigned prepared[][2]{{3, 42}, {1, 43}, {2, 43}};
    const auto& pair = prepared[(i - 36) / 2];
    check({pair[0], pair[1]});
  }
}
}  // namespace call_layout

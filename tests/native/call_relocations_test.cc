// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <cstddef>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Require;
using floating_guest::Function;
using floating_guest::Source;
using floating_guest::Tools;
using Json = nlohmann::json;
using std::string;
using std::string_view;

string Caller(const string& site) {
  return "str x30,[sp,#-16]!\n" + site + "\nldr x30,[sp],#16\nret";
}

std::size_t Count(string_view source, string_view token) {
  std::size_t count = 0;
  for (auto pos = source.find(token); pos != string_view::npos; pos = source.find(token, pos + token.size()))
    ++count;
  return count;
}

void RelocationBoundaries(const Tools& tools, bool big) {
  const string call = ".reloc .,R_AARCH64_CALL26,local_target\n";
  const string jump = ".reloc .,R_AARCH64_JUMP26,local_target\n";
  struct Case {
    string name;
    string body;
    const char* refusal;
    const char* alternative = nullptr;
    std::size_t calls = 0;
  };
  const Case cases[]{
      {"weak_case", Caller("bl weak_target"), "unresolved_relocation"},
      {"global_case", Caller("bl global_target"), "unresolved_relocation"},
      {"missing_case", Caller("bl absent"), "unresolved_relocation"},
      {"duplicate_case", Caller(call + call + ".inst 0x94000000"), "unresolved_relocation"},
      {"wrong_opcode", Caller(call + "nop"), "invalid_call_fixup"},
      {"interior_case", Caller("bl local_target+4"), "unresolved_call_target", "unresolved_relocation"},
      {"partial_case", Caller(call + ".reloc .+2,R_AARCH64_ABS16,local_target\n.inst 0x94000000"),
       "unresolved_relocation"},
      {"two_calls", Caller("bl local_target\nbl local_target"), nullptr, nullptr, 2},
      {"placeholder", Caller(call + ".inst 0x97ffffff"), nullptr, nullptr, 1},
      {"wrong_register_jump", jump + "br x8", "invalid_call_fixup"},
      {"wrong_register", call + "blr x8", "invalid_call_fixup"},
      {"wrong_link", call + ".inst 0x14000000", "invalid_call_fixup"},
      {"wrong_jump", jump + ".inst 0x94000000", "invalid_call_fixup"},
      {"dirty_stack", "sub sp,sp,#16\nb local_target", "unbalanced_stack"},
      {"dirty_saved", "str x19,[sp,#-16]!\nmov x19,x0\nadd sp,sp,#16\nb local_target", "unrestored_register"},
      {"dirty_link", "str x30,[sp,#-16]!\nbl local_target\nadd sp,sp,#16\nb local_target", "unrestored_register"},
      {"weak_tail", "b weak_target", "unresolved_relocation"},
      {"missing_tail", "b absent", "unresolved_relocation"},
  };
  string program;
  for (const auto& test : cases) program += Function(test.name, test.body);
  program += Function("mixed_tail", "cbz x0,1f\nb local_target\n1: ret");
  // Keep the local function in another section so the assembler must emit relocations.
  program += R"(.section .text.other,"ax"
.type local_target,%function
local_target:
    add x0,x0,#1
    ret
.size local_target,.-local_target
)";
  program += Function("global_target", "ret");
  auto weak = Function("weak_target", "ret");
  weak.replace(weak.find(".global weak_target"), string_view(".global").size(), ".weak");
  program += weak;

  const string name = big ? "relocations-be" : "relocations-le";
  const string output = name + "-out";
  floating_guest::Assemble(name, program, big);
  std::map<string, Json> entries;
  for (const auto& row : floating_guest::Export(tools, name + ".o", output, 3)) {
    const auto symbol = row.at("symbol").get<string>();
    Require(entries.emplace(symbol, row).second, name + ": duplicate symbol " + symbol);
  }

  auto target = entries.at("local_target").at("id").get<string>();
  constexpr string_view prefix = "function_";
  Require(target.starts_with(prefix), name + ": unexpected local target " + target);
  target.replace(0, prefix.size(), "scalar_");
  const string assignment = "s.x0 = " + target + "(s.x0);";
  for (const auto& test : cases) {
    const auto& row = entries.at(test.name);
    const string context = name + ": " + row.dump();
    if (test.refusal) {
      const auto& reason = row.at("refused");
      Require(reason == test.refusal || (test.alternative && reason == test.alternative), context);
      continue;
    }
    const auto source = Source(output, row);
    const auto& calls = row.at("call_summary").at("calls");
    Require(calls.size() == test.calls, context);
    for (const auto& edge : calls) {
      Require(edge.at("address_domain") == "section" && !edge.contains("target_va") &&
              edge.at("target_section") == entries.at("local_target").at("section") &&
              edge.at("target_offset") == entries.at("local_target").at("offset") &&
              edge.at("target_evidence") == "relocation" &&
              edge.at("link_symbol").at("table") != 0 && edge.at("link_symbol").at("index") != 0 &&
              edge.at("entry_symbol") == "local_target", context);
    }
    Require(Count(source, "s.require_direct_call(") == test.calls && Count(source, assignment) == test.calls,
            context + "\n" + source);
  }
  const auto& mixed = entries.at("mixed_tail");
  const auto source = Source(output, mixed);
  Require(!mixed.contains("scalar_projection") && source.find("s.require_direct_jump(") != string::npos &&
              source.find(assignment) != string::npos,
          name + ": " + mixed.dump() + "\n" + source);
  std::cout << name << ": CALL26 and JUMP26 boundaries, 2 resolved callers and a mixed tail\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: native_call_relocations_test abcd");
  const Tools tools{std::filesystem::absolute(argv[1]).string(), {}, {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) RelocationBoundaries(tools, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

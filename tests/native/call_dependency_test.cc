// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

int main(int argc, char** argv) try {
  using cli_fixture::Require;
  using cli_fixture::RunChecked;
  using Json = nlohmann::json;
  Require(argc == 4, "expected abcd, clang and ld.lld");
  const auto recover = [&](const std::vector<std::string>& bodies, std::string profile = {}) {
    cli_fixture::Workspace workspace;
    std::ofstream assembly("input.s");
    assembly << ".text\n";
    for (std::size_t i = 0; i < bodies.size(); ++i) {
      const auto name = "f" + std::to_string(i);
      assembly << ".type " << name << ",%function\n" << name << ":\n" << bodies[i]
               << "\n.size " << name << ",.-" << name << '\n';
    }
    assembly.close();
    RunChecked({"ccache", argv[2], "--target=aarch64-linux-gnu", "-c", "input.s", "-o", "input.o"});
    RunChecked({argv[3], "-shared", "input.o", "-o", "input.so"});
    std::vector<std::string> command{argv[1], "d", "input.so", "-o", "out", "--json"};
    if (!profile.empty()) command.push_back("--target-profile=" + profile);
    const auto result = cli_fixture::RunSeparate(command);
    Require(result.status == 0 || result.status == 3, result.output + result.error);
    auto entries = Json::parse(cli_fixture::Read("out/manifest.json")).at("entries");
    Require(entries.size() == bodies.size(), "incomplete function coverage");
    return entries;
  };
  const auto rows = recover({
      "b f1", "b f2", "bl missing; ret", "b f2", "b f5", "b f4",
      "b f7", "str x1,[x0]; str x2,[x0,#8]; ret", "b f9", "add x0,x0,#1; ret",
      "b f11", "blr x9; ret", "b f13", ".inst 0xd503245f; ret", "b f5",
      ".inst 0xd503233f; blr x9; ret",
      "str x30,[sp,#-16]!; bl f7; ldr x30,[sp],#16; ret",
      "b f18", "str x1,[x0]; dmb ish; ret",
      "str x30,[sp,#-16]!; bl f18; ldr x30,[sp],#16; ret",
      "str x30,[sp,#-16]!; bl f9; bl missing; bl other; ldr x30,[sp],#16; ret",
      "b missing", "b f20"});
  const auto imported = [](unsigned site) {
    return Json{{"call_index", site}, {"binding", "import"}};
  };
  for (unsigned i : {2, 20, 21}) {
    const auto& row = rows.at(i);
    const unsigned site = i == 20 ? 1 : 0;
    Require(row.contains("call_blocker") && row.at("call_blocker") == imported(site), row.dump());
    const auto& call = row.at("call_summary").at("calls").at(site);
    Require(call.at("link_symbol").at("name") == "missing" && call.at("tail") == (i == 21) &&
            call.at("byte_offset") == row.at("byte_offset") && !row.contains("source"), row.dump());
  }
  for (unsigned i : {0, 4, 7, 9, 12, 13, 22})
    Require(!rows.at(i).contains("call_blocker"), rows.at(i).dump());
  for (const auto& row : rows)
    Require(row.contains("callee_dependency") == (row.value("refused", "") == "unproven_callee"), row.dump());
  const auto edge = [&](unsigned i) -> const Json& { return rows.at(i).at("callee_dependency"); };
  for (unsigned i : {0, 1, 3})
    Require(edge(i) == Json{{"function", i ? 2 : 1}, {"endpoint", 2}, {"status", "refused"},
                            {"reason", "unresolved_call_target"}, {"endpoint_call", imported(0)}}, edge(i).dump());
  Require(edge(22).at("endpoint") == 20 && edge(22).at("endpoint_call") == imported(1), edge(22).dump());
  for (unsigned i : {4, 5, 14})
    Require(edge(i) == Json{{"function", i == 5 ? 4 : 5}, {"status", "dependency_cycle"}}, edge(i).dump());
  // Ordinary callers still have a live link save across the write.
  for (unsigned i : {16, 19}) {
    const auto target = i == 16 ? 7 : 18;
    Require(edge(i) == Json{{"function", target}, {"endpoint", target},
                            {"status", "source_without_applicable_contract"}}, edge(i).dump());
  }
  for (unsigned i : {6, 7, 8, 9, 17, 18}) Require(rows.at(i).contains("source"), rows.at(i).dump());
  for (unsigned i : {6, 17})
    Require(!rows.at(i).contains("stateful_calls") && !rows.at(i).contains("callee_dependency"),
            rows.at(i).dump());
  Require(edge(10).at("reason") == "unproven_register_target", edge(10).dump());
  Require(edge(12).at("reason") == "requires_bti", edge(12).dump());
  Require(!rows.at(13).at("semantic_verification").contains("extension_retry"), rows.at(13).dump());
  const auto& retry = rows.at(15).at("semantic_verification").at("extension_retry");
  Require(rows.at(15).at("refused") == "requires_pauth" && retry.at("byte_offset") == 4 &&
          retry.at("refused") == "unproven_register_target", rows.at(15).dump());
  const std::vector<std::string> extensions{
      ".inst 0xd503245f; bl missing; ret",
      ".inst 0xd503245f; b missing",
      ".inst 0xd503245f; str x30,[sp,#-16]!; bl f3; bl missing; bl other; ldr x30,[sp],#16; ret",
      "add x0,x0,#1; ret", ".inst 0xd503245f; blr x9; ret"};
  const auto automatic = recover(extensions);
  const auto explicit_isa = recover(extensions, "arm64+bti");
  for (unsigned i : {0, 1, 2, 4}) {
    const auto& row = automatic.at(i);
    const auto& other = explicit_isa.at(i);
    const auto& view = row.at("conditional_reading");
    const auto& failure = row.at("semantic_verification").at("extension_retry");
    Require(row.at("refused") == "requires_bti" && !row.contains("call_blocker") &&
            !row.contains("source") && failure.at("refused") == other.at("refused") &&
            failure.at("byte_offset") == other.at("byte_offset"), row.dump());
    if (i == 4) {
      Require(!view.contains("call_blocker") && !other.contains("call_blocker"), view.dump());
      continue;
    }
    const unsigned site = i == 2 ? 1 : 0;
    Require(view.contains("call_blocker") && view.at("call_blocker") == imported(site) &&
            view.at("call_blocker") == other.at("call_blocker"), view.dump());
    const auto& call = view.at("calls").at(site);
    Require(call.at("byte_offset") == failure.at("byte_offset") && call.at("tail") == (i == 1) &&
            call.at("link_symbol").at("name") == "missing", call.dump());
  }
  for (unsigned size : {200, 201, 402, 804}) {
    for (bool reverse : {true, false}) {
      const unsigned stop = reverse ? 0 : size;
      std::vector<std::string> calls(size + 1);
      for (unsigned i = 0; i <= size; ++i)
        calls[i] = i == stop ? "bl missing; ret" : "b f" + std::to_string(reverse ? i - 1 : i + 1);
      const auto chain = recover(calls);
      for (unsigned i = 0; i <= size; ++i)
        if (i != stop) Require(chain.at(i).at("callee_dependency").at("endpoint") == stop &&
                               chain.at(i).at("callee_dependency").at("endpoint_call") == imported(0),
                               "wrong endpoint at " + std::to_string(i));
    }
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

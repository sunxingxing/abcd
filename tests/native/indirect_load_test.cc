// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <fstream>
#include <iostream>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

void Verify(const string& cli, const string& clang, const string& linker,
            const string& setup, std::optional<unsigned> expected) {
  cli_fixture::Workspace workspace;
  std::ofstream("action.s") << ".text\n.global action\n.type action,%function\naction:\n"
      << "stp x29,x30,[sp,#-16]!\n" << setup << "\nblr x9\nldp x29,x30,[sp],#16\nret\n.size action,.-action\n";
  RunChecked({"ccache", clang, "--target=aarch64-linux-gnu", "-c", "action.s"});
  RunChecked({linker, "-shared", "action.o", "-o", "action.so"});
  const auto result = cli_fixture::RunSeparate({cli, "d", "action.so", "-o", "out", "--json"});
  Require(result.status == 0 || result.status == 3, result.output + result.error);
  const auto rows = Json::parse(Read("out/manifest.json")).at("entries");
  Require(rows.size() == 1, rows.dump());
  const auto& row = rows.at(0);
  const auto& calls = row.at("call_summary").at("calls");
  Require(!row.contains("source") && !calls.empty(), row.dump());
  const auto& call = calls.back();
  Require(call.at("target_register") == 9 && call.at("implementation") == "unknown", call.dump());
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  if (!expected) {
    Require(!call.contains("target_load") && text.find("target_from_load_") == string::npos, call.dump() + text);
    return;
  }
  Require(call.at("target_load") == Json{{"byte_offset", *expected}, {"value_known", false}}, call.dump());
  const auto alias = "target_from_load_" + std::to_string(*expected) + "_at_" + call.at("byte_offset").dump();
  const auto first = text.find(alias);
  Require(first != string::npos && text.find("normal_return_of(" + alias + ",") != string::npos, text);
  const auto second = text.find(alias, first + alias.size());
  Require(second != string::npos && text.find(alias, second + alias.size()) == string::npos, text);
  const auto load = text.find(".load_le");
  Require(load != string::npos && text.find(".load_le", load + 1) == string::npos, text);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "expected abcd, clang and ld.lld");
  for (auto setup : {"ldr x9,[x0,#16]", "ldr x8,[x0,#16]; mov x9,x8",
                     "ldr x9,[x0,x1,lsl #3]; str x2,[x0]", "ldr x9,[x9]; mov x0,x1"})
    Verify(argv[1], argv[2], argv[3], setup, 4);
  for (auto setup : {"ldr x8,[x0]; mov w9,w8", "cbz x1,1f; ldr x9,[x0]; b 2f; 1: ldr x9,[x0]; 2: nop",
                     "ldr x9,[x0]; mov x9,x1", "ldr x19,[x0]; blr x1; mov x9,x19"})
    Verify(argv[1], argv[2], argv[3], setup, std::nullopt);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

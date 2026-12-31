// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <fstream>
#include <iostream>
#include <map>
#include <string>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

void Check(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  std::ofstream input("exits.s");
  input << ".text\n";
  auto function = [&](string name, string body) {
    input << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
          << body << "\n.size " << name << ",.-" << name << "\n";
  };
  function("service", "blr x1; mov w8,#17; svc #0");
  function("next_entry", "mov w0,#19; ret");
  function("monitor", "cbnz x0,1f; ret; 1: smc #3");
  function("retry", ".inst 0xd503245f; hvc #1");
  function("relative", ".inst 0xd503245f; adr x0,.; ret");
  function("spin", "1: str w2,[x1]; add w2,w2,#1; b 1b");
  function("ordinary", "1: bl external; str w0,[x2]; b 1b");
  function("returning", "1: sub x0,x0,#1; cbnz x0,1b; ret");
  function("computed", "cbz x0,1f; ret; 1: nop; ret x7");
  function("both", "blr x3; cbnz w1,1f; ret x5; 1: ret x9");
  function("indirect", ".cfi_startproc\n.cfi_personality 0x1b,cycle\n.cfi_lsda 0x1b,.Ltable\n"
                       "1: blr x3; str w0,[x2]; b 1b\n.cfi_endproc");
  function("cycle", ".cfi_startproc\n.cfi_personality 0x1b,cycle\n.cfi_lsda 0x1b,.Ltable\n"
                    "1: bl external; str w0,[x2]; b 1b\n.cfi_endproc");
  input << ".protected cycle\n.section .gcc_except_table,\"a\",%progbits\n.Ltable: .byte 255,255,1,4,0,4,0,0\n";
  input.close();
  RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-c", "exits.s", "-o", "exits.o"});
  RunChecked({linker, "-shared", "--eh-frame-hdr", "exits.o", "-o", "exits.so"});
  RunChecked({cli, "d", "exits.so", "-o", "out", "--json"});
  const auto entries = Json::parse(Read("out/manifest.json")).at("entries");
  std::map<string, Json> rows;
  for (const auto& entry : entries)
    if (entry.contains("symbol")) rows.emplace(entry.at("symbol").get<string>(), entry);
  auto body = [&](const string& name, const string& key = "reading") {
    const auto& row = rows.at(name);
    Require(!row.contains("source") && !row.contains("open_adapter") && row.contains(key) &&
            !row.at(key).at("executable").get<bool>(), row.dump());
    return Read("out/" + row.at(key).at("path").get<string>());
  };
  for (const auto* name : {"service", "monitor"}) {
    const auto text = body(name);
    const auto& row = rows.at(name);
    const auto& view = row.at("reading");
    const auto resume = text.find("normal_resume_of(");
    const auto stop = text.find("s.incomplete_before(12)");
    Require(row.at("refused") == "fallthrough_outside" && view.at("continuation") == "bounded_paths" &&
            view.at("incomplete_before") == 12 && view.at("environment_boundary").at("state") == "unconstrained" &&
            resume < stop && stop != string::npos, row.dump() + text);
  }
  const auto service = body("service");
  Require(service.find("normal_return_of(") < service.find("normal_resume_of(supervisor_call") &&
          rows.at("service").at("reading").at("resume_location").at("scope") == "physical_only" &&
          rows.at("next_entry").contains("source"), service);
  const auto retry = body("retry", "conditional_reading");
  const auto& relative = rows.at("relative");
  const auto& proof = relative.at("semantic_verification");
  Require(!relative.contains("source") && proof.contains("profile_leaf") &&
          proof.at("profile_leaf").at("target_profile") == "arm64+bti" &&
          !rows.at("retry").at("semantic_verification").contains("profile_leaf"), relative.dump());
  const auto definition = Read("out/" + proof.at("profile_leaf").at("path").get<string>());
  RunChecked({cli, "d", "exits.so", "-o", "explicit", "--json", "--target-profile", "arm64+bti"});
  const auto replay = Json::parse(Read("explicit/manifest.json")).at("entries");
  bool matched = false;
  for (std::size_t i = 0; i < replay.size(); ++i) {
    const auto& row = replay.at(i);
    if (row.value("symbol", "") != "relative") continue;
    matched = i && row.contains("source") &&
              definition.find("s.function_address(" + std::to_string(i) + ")") != string::npos &&
              definition.ends_with(Read("explicit/" + row.at("source").get<string>()));
  }
  Require(matched, definition);
  Require(rows.at("retry").at("refused") == "requires_bti" &&
          rows.at("retry").at("conditional_reading").contains("environment_boundary") &&
          retry.find("normal_resume_of(hypervisor_call") < retry.find("incomplete_before(8)") &&
          retry.find("incomplete_before(8)") != string::npos, retry);
  for (const auto* name : {"spin", "cycle", "indirect"}) {
    const auto text = body(name);
    const auto& row = rows.at(name);
    const auto& proof = row.at("semantic_verification");
    const auto scope = row.at("reading").contains("exception_boundary") ? "unwind_prefix" : "state_prefix";
    Require(proof.contains(scope) && proof.at(scope).at("continuation") == "no_local_exit" &&
            !proof.at(scope).at("global_dispatch").get<bool>() &&
            row.at("refused") == "no_proven_return" && row.at("reading").at("continuation") == "no_local_exit" &&
            !row.at("call_summary").at("has_return_site").get<bool>() &&
            text.find("return_to(") == string::npos && text.find("incomplete_before(") == string::npos &&
            text.find("for (;;)") < text.find(".store_") && text.find(".store_") != string::npos,
            row.dump() + text);
  }
  const auto& ordinary = rows.at("ordinary");
  Require(ordinary.at("refused") == "unresolved_call_target" &&
          ordinary.at("reading").at("continuation") == "no_local_exit" &&
          !ordinary.contains("source"), ordinary.dump());
  Require(rows.at("cycle").at("reading").contains("exception_boundary") &&
          body("cycle").find("normal_return_of(") != string::npos &&
          rows.at("returning").contains("source"), rows.at("cycle").dump());
  const auto computed = body("computed");
  const auto both = body("both");
  for (const string name : {"computed", "both"}) {
    const auto& proof = rows.at(name).at("semantic_verification");
    Require(proof.contains("state_prefix") &&
            proof.at("state_prefix").at("explicit_return_sites") == (name == "both" ? 2 : 1) &&
            proof.at("state_prefix").at("return_sites") == 2, rows.at(name).dump());
  }
  Require(computed.find("return_to(s.x7, s)") != string::npos && computed.find("return_to(s.x30, s)") != string::npos &&
          both.find("return_to(s.x5, s)") != string::npos && both.find("return_to(s.x9, s)") != string::npos &&
          both.find("return_to(s.x30, s)") == string::npos, computed + both);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "expected abcd, clang and ld.lld");
  for (bool big : {false, true}) Check(argv[1], argv[2], argv[3], big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

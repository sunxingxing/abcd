// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <fstream>
#include <iostream>
#include <string>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

struct Case {
  string symbol;
  string provider = "libc.so", version = "LIBC";
  bool weak = false, branch = false, resume = false, bti = false, expected = false;
};

void Check(const Case& test, const string& cli, const string& clang, const string& linker) {
  cli_fixture::Workspace workspace;
  const auto assemble = [&](const string& name, const string& body) {
    std::ofstream(name + ".s") << ".text\n" << body << '\n';
    RunChecked({"ccache", clang, "--target=aarch64-linux-gnu", "-c", name + ".s", "-o", name + ".o"});
  };
  // Even a provider that violates the ABI must not result in a strict claim.
  const auto& symbol = test.symbol;
  assemble("provider", ".global " + symbol + "\n.type " + symbol + ",%function\n" + symbol +
                       ":\nret\n.size " + symbol + ",.-" + symbol);
  std::ofstream("exports") << test.version << " { global: " << symbol << "; };\n";
  RunChecked({linker, "-shared", "provider.o", "-soname", test.provider,
              "--version-script=exports", "-o", "provider.so"});
  assemble("caller", ".global action\n.type action,%function\n" +
                     (test.weak ? ".weak " + symbol + "\n" : "") + "action:\n" +
                     (test.bti ? ".inst 0xd503245f\n" : "") +
                     (test.branch ? "cbnz w0,1f\nret\n1:\n" : "") + "bl " + symbol +
                     (test.resume ? "\nbrk #1" : "") + "\n.size action,.-action");
  RunChecked({linker, "-shared", "caller.o", "provider.so", "-o", "caller.so"});
  const auto result = cli_fixture::RunSeparate({cli, "d", "caller.so", "-o", "out", "--json"});
  Require(result.status == 0 || result.status == 3, result.output + result.error);
  const auto entries = Json::parse(Read("out/manifest.json")).at("entries");
  Require(entries.size() == 1, entries.dump());
  const auto& row = entries.at(0);
  const auto conditional = row.value("conditional_reading", Json::object());
  Require(!row.contains("source") && conditional.contains("requires_no_normal_return") == test.expected,
          row.dump());
  if (test.bti) {
    Require(!conditional.at("observed_extensions").empty() && row.at("refused") == "requires_bti" &&
            conditional.at("fragment") == !test.expected, row.dump());
    const auto& verification = row.at("semantic_verification");
    const auto& retry = verification.at("extension_retry");
    Require(verification.at("feature_disabled") == true && retry.at("feature_disabled") == false &&
            retry.at("refused") == "fallthrough_outside", row.dump());
  }
  if (!test.expected) return;
  const int offset = (test.branch ? 8 : 0) + (test.bti ? 4 : 0);
  if (!test.bti) {
    const auto& reading = row.at("reading");
    Require(row.at("refused") == "fallthrough_outside" && reading.at("incomplete_before") == offset + 4 &&
            Read("out/" + reading.at("path").get<string>()).find("incomplete_before") != string::npos,
            row.dump());
  }
  Require(conditional.at("fragment") == false && conditional.at("executable") == false &&
          conditional.at("requires_no_normal_return") == Json{{"byte_offset", offset}, {"binding_verified", false}},
          conditional.dump());
  const auto text = Read("out/" + conditional.at("path").get<string>());
  const auto stop = text.find("unexpected_normal_return");
  Require(text.find("incomplete_before") == string::npos && stop != string::npos &&
          text.find("unexpected_normal_return", stop + 1) == string::npos &&
          text.find("normal_return_of") < stop && (text.find("return_to(") != string::npos) == test.branch, text);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "expected abcd, clang and ld.lld");
  const Case cases[]{
      {.symbol = "abort", .expected = true},
      {.symbol = "__stack_chk_fail", .branch = true, .expected = true},
      {.symbol = "abort", .bti = true, .expected = true},
      {.symbol = "__stack_chk_fail", .branch = true, .bti = true, .expected = true},
      {.symbol = "abort", .weak = true, .bti = true},
      {.symbol = "exit", .branch = true, .expected = true},
      {.symbol = "_exit", .expected = true},
      {.symbol = "_Exit", .expected = true},
      {.symbol = "abort", .provider = "other.so"},
      {.symbol = "abort", .version = "OTHER"},
      {.symbol = "abort", .weak = true},
      {.symbol = "abort", .resume = true},
      {.symbol = "other", .branch = true},
  };
  for (const auto& test : cases) Check(test, argv[1], argv[2], argv[3]);
  for (const auto* name : {"abort", "exit", "_Exit", "_exit", "quick_exit", "__stack_chk_fail",
                           "__assert_fail", "__assert_perror_fail", "err", "errx", "verr", "verrx",
                           "pthread_exit", "longjmp", "_longjmp", "siglongjmp", "__longjmp_chk"})
    Check({.symbol = name, .provider = "libc.so.6", .version = "GLIBC_2.17", .branch = true, .expected = true},
          argv[1], argv[2], argv[3]);
  const Case versions[]{
      {.symbol = "quick_exit", .provider = "libc.so.6", .version = "GLIBC_2.24", .expected = true},
      {.symbol = "abort", .provider = "libc.so.6", .version = "GLIBC_2.17", .bti = true, .expected = true},
      {.symbol = "abort", .provider = "libc.so.6", .version = "GLIBC_2.24"},
      {.symbol = "abort", .provider = "libc.so.6"},
      {.symbol = "exit", .version = "GLIBC_2.17"},
      {.symbol = "exit", .provider = "other.so", .version = "GLIBC_2.17"},
      {.symbol = "__stack_chk_fail", .provider = "libc.so.6", .version = "GLIBC_2.17", .weak = true},
      {.symbol = "__assert_fail", .provider = "libc.so.6", .version = "GLIBC_2.17", .resume = true},
      {.symbol = "__assert_fail", .provider = "libc.so.6", .version = "GLIBC_PRIVATE"},
      {.symbol = "error", .provider = "libc.so.6", .version = "GLIBC_2.17"},
      {.symbol = "warn", .provider = "libc.so.6", .version = "GLIBC_2.17"},
      {.symbol = "setjmp", .provider = "libc.so.6", .version = "GLIBC_2.17"},
  };
  for (const auto& test : versions) Check(test, argv[1], argv[2], argv[3]);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

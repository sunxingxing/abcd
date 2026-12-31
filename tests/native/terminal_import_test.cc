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
  bool handlers = false;
  bool landing = false;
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
  const string frame = test.handlers ?
      ".cfi_startproc\n.cfi_personality 0x1b,action\n.cfi_lsda 0x1b,.Ltable\n" : "";
  const string table = test.handlers ?
      string(".cfi_endproc\n.protected action\n.section .gcc_except_table,\"a\",%progbits\n"
             ".Ltable: .byte 255,255,1,4,0,4,") + (test.landing ? "8,0\n" : "0,0\n") : "";
  assemble("caller", ".global action\n.type action,%function\n" +
                     (test.weak ? ".weak " + symbol + "\n" : "") + "action:\n" +
                     frame + (test.bti ? ".inst 0xd503245f\n" : "") +
                     (test.landing ? "blr x3\nb 2f\nret\n2:\n" : "") +
                     (test.branch ? "cbnz w0,1f\nret\n1:\n" : "") + "bl " + symbol +
                     (test.resume ? "\nbrk #1" : "") + "\n.size action,.-action\n" + table);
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
            conditional.at("fragment") == (!test.expected || test.handlers), row.dump());
    const auto& verification = row.at("semantic_verification");
    const auto& retry = verification.at("extension_retry");
    Require(verification.at("feature_disabled") == true && retry.at("feature_disabled") == false &&
            retry.at("refused") == "fallthrough_outside", row.dump());
  }
  if (!test.expected) {
    if (test.bti) Require(conditional.contains("exception_boundary") == test.handlers, row.dump());
    return;
  }
  const int offset = (test.branch ? 8 : 0) + (test.bti ? 4 : 0) + (test.landing ? 12 : 0);
  if (!test.bti) {
    const auto& reading = row.at("reading");
    Require(row.at("refused") == "fallthrough_outside" && reading.at("incomplete_before") == offset + 4 &&
            Read("out/" + reading.at("path").get<string>()).find("incomplete_before") != string::npos,
            row.dump());
  }
  Require(conditional.contains("exception_boundary") == test.handlers, row.dump());
  if (test.handlers) {
    Require(row.at("recovery_level") == "partial", row.dump());
    const auto& boundary = conditional.at("exception_boundary");
    Require(boundary.at("scope") == "normal_paths_only" && boundary.at("handlers") == "not_projected" &&
            boundary.at("on_throw_or_fault") == "stop", row.dump());
    if (!test.bti) Require(row.at("reading").contains("exception_boundary"), row.dump());
  }
  Require(conditional.at("fragment") == test.handlers && conditional.at("executable") == false &&
          conditional.at("requires_no_normal_return") == Json{{"byte_offset", offset}, {"binding_verified", false}},
          conditional.dump());
  const auto text = Read("out/" + conditional.at("path").get<string>());
  Require((text.find("Exception handlers are not projected") != string::npos) == test.handlers, text);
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
      {.symbol = "_Unwind_Resume", .provider = "libgcc_s.so.1", .version = "GCC_3.0",
       .expected = true, .handlers = true},
      {.symbol = "_Unwind_Resume", .provider = "libgcc_s.so.1", .version = "GCC_3.0",
       .expected = true, .handlers = true, .landing = true},
      {.symbol = "_Unwind_Resume", .provider = "libgcc_s.so.1", .version = "GCC_3.3",
       .bti = true, .handlers = true},
      {.symbol = "_Unwind_Resume", .provider = "libgcc_s.so.1", .version = "GCC_3.0", .expected = true},
      {.symbol = "_Unwind_Resume_or_Rethrow", .provider = "libgcc_s.so.1", .version = "GCC_3.3", .handlers = true},
      {.symbol = "_Unwind_RaiseException", .provider = "libgcc_s.so.1", .version = "GCC_3.0"},
      {.symbol = "__cxa_throw", .provider = "libstdc++.so.6", .version = "CXXABI_1.3",
       .branch = true, .expected = true, .handlers = true},
      {.symbol = "__cxa_rethrow", .provider = "libstdc++.so.6", .version = "CXXABI_1.3",
       .bti = true, .expected = true, .handlers = true},
      {.symbol = "__cxa_throw_bad_array_new_length", .provider = "libstdc++.so.6", .version = "CXXABI_1.3.8", .expected = true},
      {.symbol = "__cxa_begin_catch", .provider = "libstdc++.so.6", .version = "CXXABI_1.3"},
      {.symbol = "__cxa_throw", .provider = "libstdc++.so.6", .version = "CXXABI_1.3.8"},
      {.symbol = "_ZSt20__throw_length_errorPKc", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4", .expected = true},
      {.symbol = "_ZSt19__throw_ios_failurePKci", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4"},
      {.symbol = "_ZSt19__throw_ios_failurePKci", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4.26", .expected = true},
      {.symbol = "_ZSt20__throw_system_errori", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4.11", .expected = true},
      {.symbol = "_ZSt20__throw_future_errori", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4.14", .expected = true},
      {.symbol = "_ZSt24__throw_out_of_range_fmtPKcz", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4.20", .expected = true},
      {.symbol = "_ZSt28__throw_bad_array_new_lengthv", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4.29", .expected = true},
      {.symbol = "abort", .expected = true, .handlers = true},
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

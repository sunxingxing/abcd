// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Assemble;
using floating_guest::Capture;
using floating_guest::Export;
using floating_guest::Function;
using floating_guest::Source;
using floating_guest::Tools;
using Json = nlohmann::json;
using std::string;

enum class Transfer { Call, Tail, RegisterJump };

string Program(bool cross_section, Transfer transfer) {
  // Place ADRP just across a page boundary at the first link address. Its raw
  // encoding has zero page displacement and must not acquire a linker fixup.
  string program = R"(.text
.global _start
_start:
    bl outer
    sub sp,sp,#32
    stp x0,x1,[sp]
    stp x2,x3,[sp,#16]
    mov x1,sp
    mov x0,#1
    mov x2,#32
    mov x8,#64
    svc #0
    mov x0,#0
    mov x8,#93
    svc #0
.org 4088
.type outer,%function
outer:
    str x30,[sp,#-16]!
    adr x0,.Ldata
    .inst 0x90000001
    ldr x2,.Ldata
)";
  switch (transfer) {
    case Transfer::Call:
      program += "    bl inner\n    ldr x30,[sp],#16\n    ret\n";
      break;
    case Transfer::Tail:
      program += "    ldr x30,[sp],#16\n    b inner\n    nop\n";
      break;
    case Transfer::RegisterJump:
      program += "    ldr x30,[sp],#16\n    adr x3,inner\n    br x3\n";
      break;
  }
  program += ".size outer,.-outer\n";
  if (cross_section) program += "nop\nnop\n.section .text.worker,\"ax\"\n.org 16\n";
  program += ".type inner,%function\ninner:\n    mov x3,x30\n    ret\n.size inner,.-inner\n";
  if (cross_section) program += ".text\n";
  return program + ".Ldata:\n    .quad 0xdeadbeefabcdef12\n";
}

void CompileHost(const Tools& tools, const string& recovered, bool big) {
  const string order = big ? "be" : "le";
  const string host = R"(
#include <cstdio>
#include <cstdlib>
using u64 = unsigned long long;
struct RegisterState {
    u64 x0=0,x1=0,x2=0,x3=0,x30=30,sp=128,slot=0,start=0;
    u64 function_address(unsigned id) const {
        if(id>1) std::abort();
        return id ? start+60 : start;
    }
    void require_direct_jump(u64 address,u64 target) const {
        if(address!=start+20 || target!=start+60) std::abort();
    }
    void require_direct_call(u64 address,u64 target) const {
        if(address!=start+16 || target!=start+60) std::abort();
    }
    template<unsigned bits> void store_)" + order + R"((u64 address,u64 value,bool stack,bool tag) {
        if(bits!=64 || address!=112 || !stack || !tag) std::abort();
        slot=value;
    }
    template<unsigned bits> u64 load_)" + order + R"((u64 address,bool stack,bool tag) {
        if(bits!=64) std::abort();
        if(stack && tag && address==112) return slot;
        if(!stack && !tag && address==start+36) return 0xdeadbeefabcdef12ull;
        std::abort();
    }
};
)" + recovered + R"(
int main(int argc,char** argv){
    RegisterState s;
    s.start=std::strtoull(argv[1],nullptr,10);
    s.x30=s.start-4088+4;
    function_0(s);
    if(s.sp!=128 || s.x30!=s.start-4088+4) return 1;
    u64 results[]{s.x0,s.x1,s.x2,s.x3};
    return std::fwrite(results,8,4,stdout)!=4;
}
)";
  floating_guest::Write("movable.cc", host);
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-c", "movable.cc", "-o", "movable-host.o"});
  RunChecked({tools.compiler, "movable-host.o", "-o", "movable-host"});
}

void CheckLinkedTail(const Tools& tools, const string& folder) {
  const auto rows = Export(tools, "movable", folder, 0);
  const auto outer = std::find_if(rows.begin(), rows.end(), [](const Json& row) {
    return row.at("symbol") == "outer";
  });
  Require(outer != rows.end(), folder + ": missing outer: " + rows.dump());
  const auto source = Source(folder, *outer);
  Require(source.find("return function_1(s);") != string::npos && source.find("require_direct_jump") == string::npos,
          folder + ": " + source);
}

void Relocatable(const Tools& tools, bool big, bool cross_section, Transfer transfer) {
  const bool tail = transfer != Transfer::Call;
  string output = cross_section ? "cross-out" : "movable-out";
  if (tail) output = "tail-" + output;
  if (transfer == Transfer::RegisterJump) output = "br-" + output;
  output += big ? "-be" : "-le";
  Assemble("movable", Program(cross_section, transfer), big);
  const auto rows = Export(tools, "movable.o", output, 0);
  Require(rows.size() == 2 && rows.at(0).at("symbol") == "outer" && rows.at(1).at("symbol") == "inner",
          output + ": " + rows.dump());
  const auto recovered = Source(output, rows.at(0)) + "\n" + Source(output, rows.at(1));
  Require((recovered.find("s.require_direct_call(") != string::npos) == (cross_section && !tail) &&
              (recovered.find("s.require_direct_jump(") != string::npos) == (cross_section && tail) &&
              (recovered.find("return function_1(s);") != string::npos) == tail,
          output + ": " + recovered);
  CompileHost(tools, recovered, big);

  for (const string address : {"0x400000", "0x500080"}) {
    const auto base = std::stoull(address, nullptr, 16);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=" + address,
                "-o", "movable", "movable.o"});
    const auto expected = Capture({floating_guest::Emulator(big), "movable"}, 32);
    auto actual = Capture({"./movable-host", std::to_string(base + 4088)}, 32);
    // The guest stores four target-order registers. The host writes native u64s.
    if (big != (std::endian::native == std::endian::big)) {
      for (std::size_t i = 0; i < actual.size(); i += 8)
        std::reverse(actual.begin() + i, actual.begin() + i + 8);
    }
    Require(actual == expected, output + " at " + address + ": guest=" + floating_guest::Hex(expected) +
                                    " host=" + floating_guest::Hex(actual));
    if (tail) CheckLinkedTail(tools, output + "-" + address);
  }
}

void CheckRefusals(const Tools& tools, bool big) {
  // An equal offset in another section cannot supply a missing destination.
  Assemble("domains", R"(.section .text.a,"ax"
.type from_a,%function
from_a:
    str x30,[sp,#-16]!
    .inst 0x94000003
    ldr x30,[sp],#16
    ret
.size from_a,.-from_a
.section .text.b,"ax"
.org 16
.type only_b,%function
only_b:
    ret
.size only_b,.-only_b
)", big);
  const string order = big ? "-be" : "-le";
  const auto domains = Export(tools, "domains.o", "domains-out" + order, 3);
  Require(domains.size() == 2 && domains.at(0).at("refused") == "unresolved_call_target" &&
              domains.at(1).contains("source"),
          "domains" + order + ": " + domains.dump());
  const auto symbolic = Function("index", "sub sp,sp,#16\nmov x2,#0\nadr x2,.\nldr x1,[sp,x2]\nadd sp,sp,#16\nret") +
                        Function("external", "adrp x0,missing\nret") + Function("protected", "adr x19,.\nret");
  Assemble("symbolic", symbolic, big);
  const auto rows = Export(tools, "symbolic.o", "symbolic-out" + order, 3);
  constexpr std::array reasons{"unproven_stack_index", "unresolved_relocation", "preserved_register_modified"};
  Require(rows.size() == reasons.size(), "symbolic" + order + ": " + rows.dump());
  for (std::size_t i = 0; i < reasons.size(); ++i)
    Require(rows.at(i).at("refused") == reasons[i], "symbolic" + order + ": " + rows.dump());
}

void CheckOrder(const Tools& tools, bool big) {
  Relocatable(tools, big, false, Transfer::Call);
  CheckRefusals(tools, big);
  Relocatable(tools, big, true, Transfer::Call);
  Relocatable(tools, big, false, Transfer::Tail);
  Relocatable(tools, big, true, Transfer::Tail);
  Relocatable(tools, big, false, Transfer::RegisterJump);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_call_relocatable_execution_test abcd host_cxx");
  const fs::path compiler = argv[2];
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(), {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "qemu-aarch64",
                           tools.compiler.c_str(), tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const bool have_big = cli_fixture::Available("qemu-aarch64_be");
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  if (!have_big && evidence && *evidence) {
    std::cerr << "missing qemu-aarch64_be for coverage\n";
    return 77;
  }
  cli_fixture::Workspace workspace;
  CheckOrder(tools, false);
  if (have_big) CheckOrder(tools, true);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

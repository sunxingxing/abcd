// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "execution_evidence.h"
#include "floating_guest.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Function;
using floating_guest::Tools;
using Json = nlohmann::json;
using std::string;
using std::to_string;

constexpr std::array cpus{"cortex-a53", "max"};
struct Trap {
  const char* entry;
  const char* symbol;
  unsigned offset;
  std::uint32_t word;
  int signal;
};

constexpr Trap traps[]{
    {"bad", "stop", 0, 0, SIGILL},
    {"mixed", "choose", 4, 0xffff, SIGILL},
    {"debug_entry", "breakpoint_stop", 0, 0xd4224680, SIGTRAP},
    {"debug_mixed", "breakpoint_choose", 4, 0xd43fffe0, SIGTRAP},
};

string Program() {
  string program = R"(.text
.global _start, bad, mixed, debug_entry, debug_mixed
_start:
    mov x0,#0
    bl shared_return
    cmp x0,#45
    b.ne failed
    mov x0,#0
    bl return_or_stop
    cmp x0,#44
    b.ne failed
    mov x0,#0
    bl tail_or_stop
    mov x8,#93
    svc #0
failed:
    mov x0,#99
    mov x8,#93
    svc #0
mixed:
    mov x0,#1
    b choose
bad:
    mov x0,#1
    b return_or_stop
debug_entry:
    mov x0,#1
    b tail_or_stop
debug_mixed:
    mov x0,#1
    b breakpoint_choose
.global alias_fault
alias_fault:
    sub sp,sp,#16
    mov x1,sp
    str xzr,[x1]
    mov x0,#17
    mov x2,#0
    b call_stop
.global resume_fault, early_fault
resume_fault:
    mov x0,#0
    b nested_fault
early_fault:
    mov x0,#1
    b nested_fault
.global transferred_fault
transferred_fault:
    mov x2,#73
    mov x0,#0
    b through_calls
)";
  program += Function("choose", "cbz x0,1f\nudf #65535\n1: mov x0,#42\nret");
  program += Function("stop", "udf #0\nmov x8,#93\nsvc #0");
  program += Function("breakpoint_choose", "cbz x0,1f\nbrk #65535\n1: mov x0,#43\nret");
  program += Function("breakpoint_stop", "brk #4660\nmov x8,#93\nsvc #0");
  program += Function("via_stop", "b stop");
  program += Function("via_two", "b via_stop");
  program += Function("via_choice", "cbz x0,1f\nb breakpoint_stop\n1: b via_two");
  program += Function("return_or_stop", "cbz x0,1f\nb via_two\n1: mov x0,#44\nret");
  program += Function("tail_or_stop", "cbz x0,1f\nb via_choice\n1: b choose");
  program += Function("write_stop", "str x0,[x1]\nldr x2,[x1]\nudf #42");
  program += Function("write_or_return", "cbz x0,1f\nb write_stop\n1: ret");
  // BL with the minimum displacement would underflow this linked image.
  // It must never consume a target after write_stop has faulted.
  program += Function("call_stop", "bl write_stop\nstr x0,[x1]\n.inst 0x96000000\nbl .+0x10000\nb call_stop");
  program += Function("shared_return", "cbz x0,1f\nbl stop\n1: mov x0,#45\nret");
  program += Function("split_calls", "cbz x0,1f\nbl stop\nbl split_calls\n"
                                     "1: bl breakpoint_stop\nb split_calls");
  program += Function("indirect_stop", "str x30,[sp,#-16]!\nadr x30,stop\nblr x30\nblr x8\nret");
  program += Function("after_choice", "bl choose\nudf #77");
  program += Function("nested_fault", "bl after_choice\nmov x9,#3\nblr x9\nblr x8\nret");
  program += Function("return_then_stop", "mov x19,x2\nbl choose\nbl stop\nblr x8\nret");
  program += Function("through_calls", "bl return_then_stop\nblr x9\nret");
  program += Function("private_or_return", "cbz x0,1f\nbl indirect_stop\nblr x9\n1: ret");
  program += Function("forward_private", "b private_or_return");
  program += Function("final_bl", "bl stop");
  program += Function("final_blr", "adr x30,stop\nblr x30");
  return program;
}

// Resolve each fault from the linked symbol table independently of the exported manifest.
std::uint64_t VerifyInstruction(const Trap& trap) {
  constexpr std::uint64_t base = 0x400000;
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "--defined-only", trap.entry}));
  std::uint64_t start = 0;
  const string suffix = string(" T ") + trap.symbol;
  for (string line; std::getline(symbols, line);) {
    if (!line.ends_with(suffix)) continue;
    Require(!start, "duplicate symbol" + suffix);
    start = std::stoull(line, nullptr, 16);
    Require(start >= base, "invalid address" + suffix);
  }
  const auto text = floating_guest::Text(trap.entry);
  Require(start >= base && start - base < text.size(), "missing or out of range" + suffix);
  Require(floating_guest::Word(text, start - base + trap.offset) == trap.word,
          string(trap.entry) + ": unexpected instruction at " + trap.symbol + "+" + to_string(trap.offset));
  return start + trap.offset;
}

void TraceFault(const string& emulator, const char* cpu, const char* step, const Trap& trap, std::uint64_t pc) {
  const string context = emulator + " " + cpu + " " + trap.entry;
  // RunChecked rejects signals. Here the signal itself is part of the observation.
  fs::remove("fault.trace");
  const auto child = fork();
  Require(child >= 0, "fork " + context);
  if (child == 0) {
    const rlimit limit{0, 0};
    if (setrlimit(RLIMIT_CORE, &limit) != 0) _exit(126);
    execlp(emulator.c_str(), emulator.c_str(), "-cpu", cpu, step, "-d", "cpu", "-D", "fault.trace",
           trap.entry, static_cast<char*>(nullptr));
    _exit(127);
  }
  int status = 0;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) throw std::runtime_error("wait for " + context);
  Require(WIFSIGNALED(status) && WTERMSIG(status) == trap.signal,
          context + ": expected signal " + to_string(trap.signal) + ", wait status " + to_string(status));
  const auto trace = cli_fixture::Read("fault.trace");
  static const std::regex address(R"(\bPC=([0-9a-fA-F]+))");
  unsigned hits = 0;
  std::uint64_t last = 0;
  for (std::sregex_iterator it(trace.begin(), trace.end(), address), end; it != end; ++it) {
    last = std::stoull((*it)[1].str(), nullptr, 16);
    if (last == pc) ++hits;
  }
  Require(hits == 1 && last == pc, context + ": expected one final PC " + to_string(pc) +
                                    ", got " + to_string(hits) + " hits, last PC " + to_string(last));
}

void CheckHost(const Tools& tools, const string& folder, const Json& rows) {
  string host = R"(
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState {
    u64 x0 = 0, x1 = 64, x2 = 0, x19 = 0, x30 = 0, cell = 0, sp = 80;
    unsigned accesses = 0;
    bool expect_stack = false;
    template<unsigned Bits> void store_le(u64 p, u64 value, bool stack, bool tagged) {
        static_assert(Bits == 64);
        if (p != 64 || stack != expect_stack || !tagged || accesses++ != 0) throw 21;
        cell = value;
    }
    template<unsigned Bits> u64 load_le(u64 p, bool stack, bool tagged) {
        static_assert(Bits == 64);
        if (p != 64 || stack || !tagged || accesses++ != 1) throw 22;
        return cell;
    }
    template<unsigned Bits> void store_be(u64 p, u64 v, bool a, bool b) { store_le<Bits>(p, v, a, b); }
    template<unsigned Bits> u64 load_be(u64 p, bool a, bool b) { return load_le<Bits>(p, a, b); }
    [[noreturn]] void undefined_instruction(u32 imm) { throw imm; }
    struct Breakpoint { u32 comment; };
    [[noreturn]] void software_breakpoint(u32 imm) { throw Breakpoint{imm}; }
};
)";
  for (const auto& row : rows) host += floating_guest::Source(folder, row) + "\n";
  host += "constexpr u64 final_link = " + rows.at(21).at("va").dump() + "ull + 4;\n";
  host += "constexpr u64 final_register_link = " + rows.at(22).at("va").dump() + "ull + 8;\n";
  host += "constexpr u64 link_stop = " + rows.at(11).at("va").dump() + "ull + 4;\n";
  host += "constexpr u64 link_shared = " + rows.at(12).at("va").dump() + "ull + 8;\n";
  host += "constexpr u64 indirect_link = " + rows.at(14).at("va").dump() + "ull + 12;\n";
  host += "constexpr u64 private_link = " + rows.at(19).at("va").dump() + "ull + 8;\n";
  host += "constexpr u64 stopped_link = " + rows.at(17).at("va").dump() + "ull + 12;\n";
  host += "constexpr u64 resumed_link = " + rows.at(15).at("va").dump() + "ull + 4;\n";
  host += "constexpr u64 split = " + rows.at(13).at("va").dump() + "ull;\n";
  host += R"(
int main() {
    RegisterState s;
    function_0(s);
    if (s.x0 != 42) return 1;
    s.x0 = 1;
    try { function_0(s); return 2; }
    catch (unsigned imm) { if (imm != 65535 || s.x0 != 1) return 3; }
    try { function_1(s); return 4; }
    catch (unsigned imm) { if (imm || s.x0 != 1) return 5; }
    s.x0 = 0;
    function_2(s);
    if (s.x0 != 43) return 6;
    s.x0 = 1;
    try { function_2(s); return 7; }
    catch (RegisterState::Breakpoint b) { if (b.comment != 65535 || s.x0 != 1) return 8; }
    try { function_3(s); return 9; }
    catch (RegisterState::Breakpoint b) { if (b.comment != 4660 || s.x0 != 1) return 10; }
    try { function_6(s); return 11; }
    catch (RegisterState::Breakpoint b) { if (b.comment != 4660 || s.x0 != 1) return 12; }
    s.x0 = 0;
    try { function_6(s); return 13; }
    catch (unsigned imm) { if (imm || s.x0) return 14; }
    function_7(s);
    if (s.x0 != 44) return 15;
    s.x0 = 0;
    function_8(s);
    if (s.x0 != 42) return 16;
    s.x0 = 1;
    try { function_7(s); return 17; }
    catch (unsigned imm) { if (imm || s.x0 != 1) return 18; }
    try { function_8(s); return 19; }
    catch (RegisterState::Breakpoint b) { if (b.comment != 4660 || s.x0 != 1) return 20; }
    s.x0 = 0;
    function_10(s);
    if (s.accesses) return 23;
    s.x0 = 17;
    try { function_10(s); return 24; }
    catch (unsigned imm) {
        if (imm != 42 || s.accesses != 2 || s.cell != 17 || s.x2 != 17) return 25;
    }
    s.accesses = s.cell = s.x2 = 0;
    try { function_11(s); return 26; }
    catch (unsigned imm) {
        if (imm != 42 || s.accesses != 2 || s.x2 != 17 || s.x30 != link_stop) return 27;
    }
    s.x0 = 0;
    function_12(s);
    if (s.x0 != 45 || s.x30 != link_stop) return 28;
    s.x0 = 1;
    try { function_12(s); return 29; }
    catch (unsigned imm) { if (imm || s.x0 != 1 || s.x30 != link_shared) return 30; }
    try { function_13(s); return 31; }
    catch (unsigned imm) { if (imm || s.x30 != split + 8) return 32; }
    s.x0 = 0;
    try { function_13(s); return 33; }
    catch (RegisterState::Breakpoint b) {
        if (b.comment != 4660 || s.x30 != split + 16) return 34;
    }
    s.accesses = 0;
    s.expect_stack = true;
    try { function_14(s); return 35; }
    catch (unsigned imm) {
        if (imm || s.x30 != indirect_link || s.sp != 64 ||
            s.cell != split + 16 || s.accesses != 1) return 36;
    }
    s.x0 = 0;
    try { function_16(s); return 37; }
    catch (unsigned imm) {
        if (imm != 77 || s.x0 != 42 || s.x30 != resumed_link) return 38;
    }
    s.x0 = 1;
    try { function_16(s); return 39; }
    catch (unsigned imm) {
        if (imm != 65535 || s.x0 != 1 || s.x30 != resumed_link) return 40;
    }
    s.x2 = 73;
    s.x0 = 0;
    try { function_18(s); return 41; }
    catch (unsigned imm) {
        if (imm || s.x0 != 42 || s.x19 != 73 || s.x30 != stopped_link) return 42;
    }
    s.x2 = 85;
    s.x0 = 1;
    try { function_18(s); return 43; }
    catch (unsigned imm) {
        if (imm != 65535 || s.x0 != 1 || s.x19 != 85 || s.x30 != stopped_link - 4) return 44;
    }
    s = RegisterState{};
    s.expect_stack = true;
    s.x30 = 99;
    function_20(s);
    if (s.accesses || s.x30 != 99 || s.sp != 80) return 45;
    s.x0 = 1;
    try { function_20(s); return 46; }
    catch (unsigned imm) {
        if (imm || s.x30 != indirect_link || s.sp != 64 ||
            s.cell != private_link || s.accesses != 1) return 47;
    }
    s = RegisterState{};
    try { function_21(s); return 48; }
    catch (unsigned imm) {
        if (imm || s.x30 != final_link || s.accesses) return 49;
    }
    s = RegisterState{};
    try { function_22(s); return 50; }
    catch (unsigned imm) {
        if (imm || s.x30 != final_register_link || s.accesses) return 51;
    }
}
)";
  floating_guest::Write("trap.cc", host);
  const auto include = fs::canonical(__FILE__).parent_path().parent_path().parent_path() / "include";
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", include.string(), "-c", "trap.cc",
              "-o", "trap-host.o"});
  RunChecked({tools.compiler, "trap-host.o", "-o", "trap-host"});
  RunChecked({"./trap-host"});
}

void CheckSharedBoundary(const Tools& tools, bool big) {
  const string folder = big ? "boundary-be" : "boundary-le";
  // The constant equals the link-time address of stop,
  // but cannot track the load bias. Only the ADR cases bind locally.
  floating_guest::Assemble("boundary", ".hidden stop\n" + Function("stop", "udf #7") +
      Function("by_register", "adr x9,stop\nblr x9") +
      Function("earlier", "adr x9,stop\nblr x9\nblr x0") +
      Function("constant", "mov x9,#0x3000\nblr x9") +
      Function("alternate", "cbz x0,1f\nbl .+0x10000\nret\n1: blr x1\nret") +
      Function("outer", "bl suffix\nret") + ".hidden suffix\n" +
      Function("suffix", "bl stop\nstr x1,[x2]\nmov x19,x3") +
      Function("register_suffix", "adr x9,stop\nblr x9\nmov x9,xzr") +
      Function("bypass", "cbz x0,1f\nbl stop\n1: add x0,x0,#1") +
      Function("loop_suffix", "bl stop\n1: cbnz x1,1b") +
      Function("loop_bypass", "cbz x0,1f\nbl stop\n1: cbnz x1,1b") +
      Function("unbound_suffix", "bl stop\nbl .+0x10000\nmov x0,x1") +
      Function("returns", "bl .+0x10000\nmov x0,x1"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-z", "max-page-size=4096",
              "-Ttext=0x3000", "-o", "boundary.so", "boundary.o"});
  const auto rows = floating_guest::Export(tools, "boundary.so", folder, 3);
  Require(rows.size() == 13 && rows[0].at("va") == 0x3000, rows.dump());
  for (auto i : {5, 6, 9, 11}) {
    const auto& row = rows.at(i);
    const auto& summary = row.at("call_summary");
    const auto& guarantees = summary.at("entry_guarantees");
    Require(row.contains("source") && !summary.contains("incomplete_continuation") &&
            summary.at("calls").size() == 1 && summary.at("calls")[0].at("function") == (i == 5 ? 6 : 0) &&
            std::count(guarantees.begin(), guarantees.end(), "no_normal_return") == 1, row.dump());
  }
  for (auto i : {8, 10, 12}) {
    const auto& row = rows.at(i);
    Require(!row.contains("source") && row.at("refused") == "fallthrough_outside" &&
            row.at("byte_offset") == (i == 12 ? 4 : 8) && row.at("call_summary").at("incomplete_continuation") &&
            row.contains("reading"), row.dump());
  }
  for (auto i : {1, 2, 7}) {
    const auto& row = rows.at(i);
    Require(row.contains("source"), row.dump());
    const auto& summary = row.at("call_summary");
    const auto& calls = summary.at("calls");
    const auto& guarantees = summary.at("entry_guarantees");
    Require(calls.size() == 1 && calls[0].at("function") == 0 &&
                calls[0].at("target_source") == "indirect" && calls[0].at("target_register") == 9 &&
                calls[0].at("address_domain") == "image" && calls[0].at("tail") == false &&
                std::count(guarantees.begin(), guarantees.end(), "no_normal_return") == 1, row.dump());
  }
  Require(!rows[3].contains("source") && rows[3].at("refused") == "fallthrough_outside", rows[3].dump());
  // A failed direct binding on the other arm cannot erase the first
  // unresolved register operand or its independently observed entry slot.
  Require(rows[4].at("refused") == "unproven_register_target" && rows[4].at("byte_offset") == 12 &&
              rows[4].at("indirect_call_origin").at("target_entry_register") == 1 &&
              rows[4].at("call_summary").at("calls").at(1).at("target_input").at("entry_register") == 1,
          rows[4].dump());
  const auto& handoff = rows.at(8).at("semantic_verification").at("range_prefix");
  const auto& requirements = handoff.at("requires");
  Require(handoff.at("resume_offset") == 12 && handoff.at("requests") == 1 &&
          std::count(requirements.begin(), requirements.end(), "fallthrough") == 1 &&
          std::count(requirements.begin(), requirements.end(), "redirect_on_extent_end") == 0, handoff.dump());
  string host = R"(
using u64 = unsigned long long;
struct RegisterState {
  u64 bias, x9 = 0, x30 = 0, x0 = 0;
  [[noreturn]] void undefined_instruction(unsigned n) { throw n; }
  u64 function_address(unsigned i) const {
    constexpr u64 addresses[] = {)";
  for (const auto& row : rows) host += row.at("va").dump() + "ull,";
  host += "}; return bias + addresses[i]; }\n};\n";
  for (auto i : {0, 1, 2, 6, 5, 7, 9, 11}) host += floating_guest::Source(folder, rows[i]) + "\n";
  host += R"(
struct Environment {
  u64 bias;
  unsigned mode, calls = 0, exits = 0, redirects = 0;
  u64 image_load_bias() const { return bias; }
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(RegisterState& s, u64 pc, u64 target) {
    if (++calls != 1 || pc != s.function_address(8) + 4 || s.x30 != pc + 4 ||
        target != s.function_address(0)) throw 3;
    s.x0 = 19;
    return {mode != 2, mode == 3 ? pc + 8 : pc + 4};
  }
  void redirect(RegisterState& s, u64 pc, u64 to) {
    if (++redirects != 1 || mode != 3 || pc != s.function_address(8) + 4 ||
        to != pc + 8 || s.x0 != 19) throw 4;
  }
  void fallthrough(RegisterState& s, u64 pc) {
    if (++exits != 1 || mode > 1 || pc != s.function_address(8) + 12 ||
        s.x0 != (mode ? 20 : 1)) throw 5;
  }
};
void run_prefix(RegisterState& s, Environment& env) {
)" + cli_fixture::Read(fs::path(folder) / handoff.at("path").get<string>()) + R"(
}
int main() {
  for (u64 bias : {0x100000ull, 0x100000000ull}) {
    for (unsigned mode = 0; mode < 4; ++mode) {
      RegisterState s{bias};
      s.x0 = mode;
      Environment env{bias, mode};
      run_prefix(s, env);
      if (env.calls != (mode != 0) || env.exits != (mode < 2) || env.redirects != (mode == 3) ||
          (mode >= 2 && s.x0 != 19) || (!mode && s.x30)) return 6;
    }
    for (unsigned i : {1u, 2u, 5u, 6u, 7u, 9u, 11u}) {
      RegisterState s{bias};
      using Invoke = void (*)(RegisterState&);
      constexpr Invoke invoke[] = {nullptr, function_1, function_2, nullptr, nullptr, function_5,
                                   function_6, function_7, nullptr, function_9, nullptr, function_11};
      try { invoke[i](s); return 1; }
      catch (unsigned n) {
        const bool indirect = i == 1 || i == 2 || i == 7;
        if (n != 7 || s.x9 != (indirect ? s.function_address(0) : 0) ||
            s.x30 != s.function_address(i == 5 ? 6 : i) + (indirect ? 8 : 4)) return 2;
      }
    }
  }
}
)";
  floating_guest::Write("boundary.cc", "#include <initializer_list>\n" + host);
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "boundary.cc", "-o", "host.o"});
  RunChecked({tools.compiler, "host.o", "-o", "boundary-host"});
  RunChecked({"./boundary-host"});
}

void TrapOrder(const Tools& tools, bool big) {
  CheckSharedBoundary(tools, big);
  const string order = big ? "be" : "le";
  const auto emulator = floating_guest::Emulator(big);
  const auto endian = big ? "-EB" : "-EL";
  floating_guest::Assemble("trap", Program(), big);
  RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-Ttext=0x400000", "-o", "trap", "trap.o"});
  const string folder = "trap-" + order;
  const auto rows = floating_guest::Export(tools, "trap", folder, 0);
  constexpr std::array names{"choose", "stop", "breakpoint_choose", "breakpoint_stop",
                             "via_stop", "via_two", "via_choice", "return_or_stop", "tail_or_stop",
                             "write_stop", "write_or_return", "call_stop", "shared_return", "split_calls", "indirect_stop",
                             "after_choice", "nested_fault", "return_then_stop", "through_calls",
                             "private_or_return", "forward_private", "final_bl", "final_blr"};
  Require(rows.size() == names.size(), folder + ": " + rows.dump());
  for (std::size_t i = 0; i < names.size(); ++i) {
    const auto& row = rows.at(i);
    Require(row.at("symbol") == names[i] && !row.contains("scalar_projection"), folder + ": " + row.dump());
    const auto& summary = row.at("call_summary");
    const auto& guarantees = summary.at("entry_guarantees");
    const bool trap_only = i == 1 || (i >= 3 && i <= 6) || i == 9 || i == 11 || (i >= 13 && i <= 18) || i == 21 || i == 22;
    if (i == 17 || i == 18) {
      const auto& calls = summary.at("calls");
      if (i == 17)
        Require(calls.size() == 2 && calls[0].at("function") == 0 && calls[1].at("function") == 1 &&
                calls[0].at("byte_offset") == 4 && calls[1].at("byte_offset") == 8, row.dump());
      else
        Require(calls.size() == 1 && calls.front().at("function") == 17, row.dump());
    }
    if (i == 15 || i == 16) {
      const auto& calls = summary.at("calls");
      Require(calls.size() == 1 && calls.front().at("function") == (i == 15 ? 0 : 15) &&
              calls.front().at("byte_offset") == 0 && calls.front().at("tail") == false, row.dump());
    }
    if (i == 14 || i == 22) {
      const auto& calls = summary.at("calls");
      Require(calls.size() == 1 && calls.at(0).at("target_source") == "indirect" &&
              calls.at(0).at("target_register") == 30 &&
              calls.at(0).at("byte_offset") == (i == 14 ? 8 : 4) && calls.at(0).at("function") == 1 &&
              calls.at(0).at("tail") == false, row.dump());
    }
    if (i == 13) {
      const auto& calls = summary.at("calls");
      Require(calls.size() == 2 && calls.at(0).at("byte_offset") == 4 &&
              calls.at(1).at("byte_offset") == 12, row.dump());
    }
    if (i == 11 || i == 12 || i == 21) {
      Require(summary.at("calls").size() == 1 && summary.at("calls").at(0).at("tail") == false,
              row.dump());
      if (i == 11) Require(floating_guest::Source(folder, row).find("store_") == string::npos, row.dump());
    }
    if (i == 9 || i == 11)
      Require(guarantees == Json::array({"no_throw", "no_normal_return"}), row.dump());
    else if (i == 14)
      Require(guarantees == Json::array({"preserves_caller_frame", "no_memory_read",
                                         "no_throw", "no_normal_return"}), row.dump());
    else if (i == 19 || i == 20)
      Require(guarantees == Json::array({"return_convention", "preserves_caller_frame",
                                         "no_memory_read", "no_throw"}), row.dump());
    else if (i == 10)
      Require(guarantees.empty(), row.dump());
    else if (trap_only)
      Require(guarantees == Json::array({"preserves_caller_frame", "no_memory_read",
                                         "no_memory_write", "no_throw",
                                         "no_normal_return"}), row.dump());
    else
      Require(std::count(guarantees.begin(), guarantees.end(), "return_convention") == 1 &&
              std::count(guarantees.begin(), guarantees.end(), "no_fault") == 0, row.dump());
    Require(summary.at("machine_fault_possible") == true &&
            summary.at("has_return_site") == (!trap_only && i != 8 && i != 20) &&
            std::count(guarantees.begin(), guarantees.end(), "no_normal_return") == int(trap_only),
            folder + ": " + row.dump());
  }
  for (const auto* cpu : cpus) RunChecked({emulator, "-cpu", cpu, "trap"}, 42);
  const auto step = RunChecked({emulator, "-help"}).find("-one-insn-per-tb") != string::npos
                        ? "-one-insn-per-tb" : "-singlestep";
  auto runtime = floating_guest::Runtime(floating_guest::Version(big), {"fault_pc", "signal"});
  runtime["cpus"] = cpus;
  auto probes = Json::array();
  for (const auto& trap : traps) {
    RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-Ttext=0x400000", "-e", trap.entry,
                "-o", trap.entry, "trap.o"});
    const auto pc = VerifyInstruction(trap);
    for (const auto* cpu : cpus) TraceFault(emulator, cpu, step, trap, pc);
    probes.push_back({{"probe", string(trap.symbol) + "+" + to_string(trap.offset)}, {"word", trap.word},
                      {"disabled", nullptr}, {"byte_order", order}, {"executions", 1}, {"oracle", "qemu"},
                      {"runtime", runtime}, {"signal", trap.signal == SIGILL ? "SIGILL" : "SIGTRAP"}});
  }
  // Inspect the final state at the fault, independently of the ISA coverage probes.
  constexpr Trap alias{"alias_fault", "write_stop", 8, 42, SIGILL};
  RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-Ttext=0x400000", "-e", alias.entry,
              "-o", alias.entry, "trap.o"});
  const auto pc = VerifyInstruction(alias);
  for (const auto* cpu : cpus) {
    TraceFault(emulator, cpu, step, alias, pc);
    const auto trace = cli_fixture::Read("fault.trace");
    const auto link = trace.find("X30=", trace.rfind("PC="));
    Require(link != string::npos && std::stoull(trace.substr(link + 4), nullptr, 16) ==
                rows.at(11).at("va").get<std::uint64_t>() + 4, folder + ": incorrect link");
    Require(trace.find("X02=0000000000000011", trace.rfind("PC=")) != string::npos,
            folder + ": missing write before fault");
  }
  constexpr Trap indirect{"indirect_stop", "stop", 0, 0, SIGILL};
  RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-Ttext=0x400000", "-e", indirect.entry,
              "-o", indirect.entry, "trap.o"});
  const auto destination = VerifyInstruction(indirect);
  for (const auto* cpu : cpus) {
    TraceFault(emulator, cpu, step, indirect, destination);
    const auto trace = cli_fixture::Read("fault.trace");
    const auto link = trace.find("X30=", trace.rfind("PC="));
    Require(link != string::npos && std::stoull(trace.substr(link + 4), nullptr, 16) ==
                rows.at(14).at("va").get<std::uint64_t>() + 12, folder + ": incorrect BLR link");
  }
  for (const auto& probe : {Trap{"resume_fault", "after_choice", 4, 77, SIGILL},
                            Trap{"early_fault", "choose", 4, 65535, SIGILL}}) {
    RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-Ttext=0x400000", "-e", probe.entry,
                "-o", probe.entry, "trap.o"});
    const auto fault = VerifyInstruction(probe);
    for (const auto* cpu : cpus) {
      TraceFault(emulator, cpu, step, probe, fault);
      const auto trace = cli_fixture::Read("fault.trace");
      const auto last = trace.rfind("PC=");
      const auto link = trace.find("X30=", last);
      const auto value = trace.find("X00=", last);
      Require(link != string::npos && value != string::npos &&
              std::stoull(trace.substr(link + 4), nullptr, 16) == rows.at(15).at("va").get<std::uint64_t>() + 4 &&
              std::stoull(trace.substr(value + 4), nullptr, 16) == (probe.word == 77 ? 42u : 1u),
              folder + ": unexpected nested fault state");
    }
  }
  constexpr Trap transferred{"transferred_fault", "stop", 0, 0, SIGILL};
  RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-Ttext=0x400000", "-e", transferred.entry,
              "-o", transferred.entry, "trap.o"});
  const auto stopped = VerifyInstruction(transferred);
  for (const auto* cpu : cpus) {
    TraceFault(emulator, cpu, step, transferred, stopped);
    const auto trace = cli_fixture::Read("fault.trace");
    const auto read = [&](const char* name) {
      const auto pos = trace.find(name, trace.rfind("PC="));
      Require(pos != string::npos, folder + ": missing final register " + name);
      return std::stoull(trace.substr(pos + 4), nullptr, 16);
    };
    Require(read("X00=") == 42 && read("X19=") == 73 &&
            read("X30=") == rows.at(17).at("va").get<std::uint64_t>() + 12,
            folder + ": lost state at the second call");
  }
  for (const auto& [entry, index] : {std::pair{"final_bl", 21}, std::pair{"final_blr", 22}}) {
    const Trap last{entry, "stop", 0, 0, SIGILL};
    RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-Ttext=0x400000", "-e", entry,
                "-o", entry, "trap.o"});
    const auto final_fault = VerifyInstruction(last);
    for (const auto* cpu : cpus) {
      TraceFault(emulator, cpu, step, last, final_fault);
      const auto trace = cli_fixture::Read("fault.trace");
      const auto link = trace.find("X30=", trace.rfind("PC="));
      Require(link != string::npos && std::stoull(trace.substr(link + 4), nullptr, 16) ==
              rows.at(index).at("va").get<std::uint64_t>() + (index == 21 ? 4 : 8),
              folder + ": missing final link");
    }
  }
  CheckHost(tools, folder, rows);
  if (!tools.evidence.empty())
    cli_fixture::WriteEvidenceFile(tools.evidence / ("traps." + order + ".json"), probes.dump());
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_call_traps_test abcd host_cxx");
  const fs::path compiler = argv[2];
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(),
                    {}, evidence && *evidence ? fs::absolute(evidence) : fs::path{}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "aarch64-linux-gnu-nm",
                           "aarch64-linux-gnu-objcopy", "qemu-aarch64", tools.compiler.c_str(), tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  TrapOrder(tools, false);
  if (cli_fixture::Available("qemu-aarch64_be") || !tools.evidence.empty()) TrapOrder(tools, true);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

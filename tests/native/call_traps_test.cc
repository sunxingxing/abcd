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
    bl choose
    mov x8,#93
    svc #0
mixed:
    mov x0,#1
    b choose
bad:
    b via_two
debug_entry:
    mov x0,#1
    b via_choice
debug_mixed:
    mov x0,#1
    b breakpoint_choose
)";
  program += Function("choose", "cbz x0,1f\nudf #65535\n1: mov x0,#42\nret");
  program += Function("stop", "udf #0\nmov x8,#93\nsvc #0");
  program += Function("breakpoint_choose", "cbz x0,1f\nbrk #65535\n1: mov x0,#43\nret");
  program += Function("breakpoint_stop", "brk #4660\nmov x8,#93\nsvc #0");
  program += Function("via_stop", "b stop");
  program += Function("via_two", "b via_stop");
  program += Function("via_choice", "cbz x0,1f\nb breakpoint_stop\n1: b via_two");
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
    u64 x0 = 0;
    [[noreturn]] void undefined_instruction(u32 imm) { throw imm; }
    struct Breakpoint { u32 comment; };
    [[noreturn]] void software_breakpoint(u32 imm) { throw Breakpoint{imm}; }
};
)";
  for (const auto& row : rows) host += floating_guest::Source(folder, row) + "\n";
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
}
)";
  floating_guest::Write("trap.cc", host);
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "trap.cc", "-o", "trap-host.o"});
  RunChecked({tools.compiler, "trap-host.o", "-o", "trap-host"});
  RunChecked({"./trap-host"});
}

void TrapOrder(const Tools& tools, bool big) {
  const string order = big ? "be" : "le";
  const auto emulator = floating_guest::Emulator(big);
  const auto endian = big ? "-EB" : "-EL";
  floating_guest::Assemble("trap", Program(), big);
  RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-Ttext=0x400000", "-o", "trap", "trap.o"});
  const string folder = "trap-" + order;
  const auto rows = floating_guest::Export(tools, "trap", folder, 0);
  constexpr std::array names{"choose", "stop", "breakpoint_choose", "breakpoint_stop",
                             "via_stop", "via_two", "via_choice"};
  Require(rows.size() == names.size(), folder + ": " + rows.dump());
  for (std::size_t i = 0; i < names.size(); ++i) {
    const auto& row = rows.at(i);
    Require(row.at("symbol") == names[i] && !row.contains("scalar_projection"), folder + ": " + row.dump());
    const auto& summary = row.at("call_summary");
    const auto& guarantees = summary.at("entry_guarantees");
    const bool trap_only = i == 1 || i >= 3;
    if (trap_only) Require(guarantees == Json::array({"no_normal_return"}), row.dump());
    Require(summary.at("machine_fault_possible") == true &&
            summary.at("has_return_site") == !trap_only &&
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

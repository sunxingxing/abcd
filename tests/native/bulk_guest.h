// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "floating_guest.h"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <regex>
#include <set>

namespace bulk_guest {
using namespace floating_guest;
using Value = std::uint64_t;
constexpr std::size_t window = 24576;
constexpr std::size_t stage_bytes = 32;
constexpr std::size_t page_record = 3 * stage_bytes + window;

struct Form {
  std::uint32_t word;
  string assembly;
  unsigned kind, step, options;

  bool Copy() const { return kind < 2; }
};
using Cases = std::vector<Form>;

struct Trial {
  std::size_t index;
  unsigned destination, count, source;
};
using Trials = std::vector<Trial>;

inline string Instruction(std::uint32_t word) {
  std::ostringstream out;
  out << ".inst 0x" << std::hex << word << '\n';
  return out.str();
}

inline string Sequence(const Cases& cases, std::size_t i) {
  return Instruction(cases.at(i).word) + Instruction(cases.at(i + 1).word) + Instruction(cases.at(i + 2).word);
}

inline string Label(std::size_t i) { return "trial" + to_string(i); }

inline string SmallProgram(const Cases& cases, const Trials& trials) {
  std::ostringstream code;
  code << ".text\n.global _start\n_start:\nadr x10,samples\n";
  for (const auto& [i, dst, count, src] : trials) {
    code << "add x0,x10,#" << dst << "\nmov x1,#" << count << '\n'
         << (cases[i].Copy() ? "add x2,x10,#" : "mov x2,#") << src << "\ncmp x1,x1\n"
         << Sequence(cases, i) << "mrs x3,nzcv\nsub x0,x0,x10\n";
    if (cases[i].Copy()) code << "sub x2,x2,x10\n";
    code << "stp x0,x1,[x10,#96]\nstp x2,x3,[x10,#112]\nadd x10,x10,#128\n";
  }
  code << "mov x0,#1\nadr x1,samples\nmov x2,#" << 128 * trials.size()
       << "\nmov x8,#64\nsvc #0\nmov x0,#0\nmov x8,#93\nsvc #0\n.data\n.balign 16\nsamples:\n.rept "
       << trials.size() << "\n.byte 1";
  for (int n = 2; n <= 96; ++n) code << ',' << n;
  code << "\n.zero 32\n.endr\n";
  return code.str();
}

// Keep SIGILL distinct from normal process exit. Only this initial run can
// report lack of MOPS. Once supported, all traced sequences must succeed.
inline bool RunSmall(const string& emulator) {
  const auto child = fork();
  Require(child >= 0, "fork MOPS guest");
  if (!child) {
    const rlimit limit{0, 0};
    if (setrlimit(RLIMIT_CORE, &limit) != 0) _exit(126);
    const int fd = open("bulk.bin", O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0) _exit(126);
    if (fd != STDOUT_FILENO) close(fd);
    execlp(emulator.c_str(), emulator.c_str(), "-cpu", "max", "bulk_guest", static_cast<char*>(nullptr));
    _exit(127);
  }
  int status = 0;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) throw std::runtime_error("wait for MOPS guest");
  if (WIFSIGNALED(status) && WTERMSIG(status) == SIGILL) return false;
  Require(WIFEXITED(status) && WEXITSTATUS(status) == 0, emulator + " MOPS status " + to_string(status));
  return true;
}

inline bool CompareSmall(const Cases& cases, const Trials& trials, bool big, string_view host) {
  Assemble("bulk_guest", SmallProgram(cases, trials), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "bulk_guest", "bulk_guest.o"});
  if (!RunSmall(Emulator(big))) return false;
  auto guest = Read("bulk.bin");
  Require(guest.size() == trials.size() * 128, "MOPS guest record count");
  for (std::size_t i = 0; i < trials.size(); ++i) {
    const auto pos = i * 128;
    // The memory prefix is raw bytes. Only the final four words use guest data order.
    if (big)
      for (auto j = pos + 96; j < pos + 128; j += 8)
        std::reverse(guest.begin() + j, guest.begin() + j + 8);
    const auto& trial = trials[i];
    Require(host.substr(pos, 128) == string_view(guest).substr(pos, 128),
            Emulator(big) + " " + cases[trial.index].assembly + " dst " + to_string(trial.destination) +
            " count " + to_string(trial.count) + " src " + to_string(trial.source));
  }
  std::cout << "MOPS complete QEMU sequences: " << trials.size() << '\n';
  return true;
}

inline string StageProgram(const Cases& cases) {
  std::ostringstream code;
  code << ".text\n.global _start\n_start:\nadr x10,samples\n";
  for (std::size_t i = 0; i < cases.size(); i += 3) {
    code << "add x0,x10,#12288\nmov x1,#8208\n" << (cases[i].Copy() ? "mov x2,x10" : "mov x2,#421")
         << "\ncmp x1,x1\n" << Label(i) << ":\n" << Sequence(cases, i) << "add x10,x10,#24576\n";
  }
  code << "adr x1,samples\nmov x2,#" << window * (cases.size() / 3) << R"(
mov x8,#64
1: mov x0,#1
svc #0
cmp x0,#0
b.le 2f
add x1,x1,x0
subs x2,x2,x0
b.ne 1b
mov x0,#0
2: mov x8,#93
svc #0
.data
.balign 4096
samples:
.rept )" << cases.size() / 3 << "\n.rept 48\n.byte 0";
  for (int i = 1; i < 256; ++i) code << ',' << i;
  code << "\n.endr\n.zero 12288\n.endr\n";
  return code.str();
}

using Registers = std::map<string, Value>;
using Snapshots = std::map<Value, std::vector<Registers>>;

inline Snapshots Trace(const string& trace) {
  Snapshots snapshots;
  const std::regex pattern(R"(\b(X00|X01|X02|X10|PSTATE)=([0-9a-fA-F]+))");
  for (auto pos = trace.find("PC="); pos != string::npos;) {
    const auto next = trace.find("PC=", pos + 3);
    const auto block = trace.substr(pos + 3, next == string::npos ? next : next - pos - 3);
    auto& regs = snapshots[std::stoull(block, nullptr, 16)].emplace_back();
    for (std::sregex_iterator it(block.begin(), block.end(), pattern), end; it != end; ++it)
      regs[(*it)[1].str()] = std::stoull((*it)[2].str(), nullptr, 16);
    pos = next;
  }
  return snapshots;
}

inline void CompareStages(const Cases& cases, bool big, string_view pages) {
  // Two pages plus one granule exercise all stages. Read state at the next
  // PC so instrumentation never separates the three adjacent instructions.
  Assemble("stages", StageProgram(cases), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=0x400000",
              "-o", "stages", "stages.o"});
  const auto emulator = Emulator(big);
  const auto help = RunChecked({emulator, "-help"});
  const auto step = help.find("-one-insn-per-tb") != string::npos ? "-one-insn-per-tb" : "-singlestep";
  const auto memory = Capture({emulator, "-cpu", "max", step, "-d", "cpu", "-D", "stages.trace", "stages"},
                              window * (cases.size() / 3));
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "--defined-only", "stages"}));
  std::map<string, Value> labels;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    Value address;
    string kind, name;
    Require(bool(fields >> std::hex >> address >> kind >> name), "invalid stage symbol " + line);
    labels[name] = address;
  }
  const auto text = Text("stages");
  const auto snapshots = Trace(Read("stages.trace"));
  Require(pages.size() == page_record * (cases.size() / 3), "MOPS host page count");
  for (std::size_t i = 0; i < cases.size(); i += 3) {
    const auto start = labels.at(Label(i));
    const auto offset = i / 3 * window;
    const auto base = labels.at("samples") + offset;
    const auto record = pages.substr(i / 3 * page_record, page_record);
    Require(start >= 0x400000, "invalid stage PC");
    std::set<Value> remaining;
    for (unsigned n = 0; n <= 3; ++n) {
      const auto pc = start + 4 * n;
      if (n < 3) Require(Word(text, pc - 0x400000) == cases[i + n].word, Label(i) + " instruction mismatch");
      const auto& hits = snapshots.at(pc);
      Require(hits.size() == 1 && hits.front().at("X10") == base, Label(i) + " stage trace");
      const auto& regs = hits.front();
      remaining.insert(regs.at("X01"));
      if (!n) continue;
      const auto source_base = cases[i].Copy() ? base : 0;
      Require(regs.at("X00") >= base && regs.at("X02") >= source_base, Label(i) + " address underflow");
      const Value expected[]{regs.at("X00") - base, regs.at("X01"), regs.at("X02") - source_base,
                             regs.at("PSTATE") & 0xf0000000u};
      for (unsigned r = 0; r < 4; ++r) {
        const auto pos = (n - 1) * stage_bytes + 8 * r;
        const auto actual = Value{Word(record, pos)} | (Value{Word(record, pos + 4)} << 32);
        Require(expected[r] == actual, Label(i) + " stage " + to_string(n - 1) + " field " + to_string(r) +
                ": expected " + to_string(expected[r]) + ", got " + to_string(actual));
      }
    }
    Require(remaining.size() == 4, Label(i) + " inactive MOPS stage");
    Require(record.substr(3 * stage_bytes) == string_view(memory).substr(offset, window), Label(i) + " page memory");
  }
  std::cout << "MOPS QEMU stage snapshots: " << cases.size() << '\n';
}
}  // namespace bulk_guest

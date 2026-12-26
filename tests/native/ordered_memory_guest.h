// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "floating_guest.h"

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <random>
#include <regex>

namespace ordered_memory {
using namespace floating_guest;

enum class Kind { scalar, pair, lane, vector };

struct Transfer {
  std::uint32_t word;
  bool load;
  int width;
  Kind kind;
  int offset, delta;

  bool Stack() const { return ((word >> 5) & 31) == 31; }
};

using Cases = std::vector<Transfer>;
using Availability = std::map<std::uint32_t, bool>;
constexpr unsigned samples = 16;
constexpr unsigned record_size = 176;

inline string Name(std::size_t i) { return "ordered" + to_string(i); }

// Preserve the original single-word MT19937 array seed and low-byte-first
// extraction. The standard scalar seed constructor initializes different data.
struct InputSeed {
  using result_type = std::uint32_t;
  std::size_t size() const { return 1; }
  template<class Output>
  void param(Output out) const { *out = 0x3108u; }
  template<class Iterator>
  void generate(Iterator first, Iterator last) {
    constexpr auto length = std::mt19937::state_size;
    Require(last - first == 624, "unexpected MT19937 state size");
    first[0] = 19650218u;
    auto mix = [&](unsigned i, result_type factor) {
      return (first[i - 1] ^ (first[i - 1] >> 30)) * factor;
    };
    for (unsigned i = 1; i < length; ++i) first[i] = mix(i, 1812433253u) + i;
    unsigned index = 1;
    auto advance = [&] {
      if (++index == length) {
        first[0] = first[length - 1];
        index = 1;
      }
    };
    for (unsigned i = 0; i < length; ++i) {
      first[index] = (first[index] ^ mix(index, 1664525u)) + 0x3108u;
      advance();
    }
    for (unsigned i = 1; i < length; ++i) {
      first[index] = (first[index] ^ mix(index, 1566083941u)) - index;
      advance();
    }
    first[0] = 0x80000000u;
  }
};

struct Snapshot {
  std::array<std::uint64_t, 5> registers;
  std::array<unsigned char, 128> memory;

  void Append(string& host, string& guest, bool big) const {
    host.append(reinterpret_cast<const char*>(registers.data()), 40);
    for (auto value : registers)
      for (unsigned i = 0; i < 8; ++i)
        guest += static_cast<char>(value >> (8 * (big ? 7 - i : i)));
    guest.append(8, '\0');  // Align the guest SP and memory window.
    for (auto* output : {&host, &guest})
      output->append(reinterpret_cast<const char*>(memory.data()), memory.size());
  }

  // Decode only the instruction bits. No callback or fixture offsets enter the byte model.
  void Apply(std::uint32_t word, bool big) {
    const auto base = (word >> 5) & 31;
    Require(base == 3 || base == 31, "unexpected ordered base");
    const bool load = word & (1u << 22);
    const auto family = (word >> 24) & 63;
    const bool vector = family == 0x1d, lane = family == 0x0d;
    const bool pair = !(vector || lane || (word & (1u << 23)));
    int size = (word >> 30) == 3 ? 8 : 4;
    int delta = 0, offset = 0;
    if (vector) {
      size = word & (1u << 23) ? 16 : 1 << (word >> 30);
      const int immediate = (word >> 12) & 511;
      offset = immediate >= 256 ? immediate - 512 : immediate;
    } else if (lane) {
      size = 8;
    } else if (!pair || !(word & (1u << 12))) {
      delta = size * (pair ? 2 : 1) * (load ? 1 : -1);
      offset = std::min(0, delta);
    }
    for (unsigned half = 0; half < (pair ? 2u : 1u); ++half) {
      const auto index = vector ? 2u : lane ? 2u + (word >> 30) : (word >> (16 * half)) & 31;
      Require(vector || lane || index == half || index == 31, "unexpected ordered data register");
      const int start = static_cast<int>(registers[4]) + offset + size * static_cast<int>(half);
      if (load && index != 31) {
        registers.at(index) = 0;
        if (vector) registers[3] = 0;
      }
      for (int i = 0; i < size; ++i) {
        auto& byte = memory.at(start + (big ? size - 1 - i : i));
        const auto shift = 8 * (i % 8);
        if (index == 31) {
          if (!load) byte = 0;
        } else if (load) {
          registers.at(index + i / 8) |= std::uint64_t(byte) << shift;
        } else {
          byte = static_cast<unsigned char>(registers.at(index + i / 8) >> shift);
        }
      }
    }
    registers[4] += delta;
  }
};

inline string Prepare(const Cases& cases, bool big) {
  InputSeed seed;
  std::mt19937 engine(seed);
  string host, inputs, expected;
  for (const auto& transfer : cases) {
    for (unsigned i = 0; i < samples; ++i) {
      Snapshot state{};
      for (unsigned r = 0; r < 4; ++r) {
        state.registers[r] = engine();
        state.registers[r] |= std::uint64_t(engine()) << 32;
      }
      state.registers[4] = 64;
      for (unsigned j = 0; j < state.memory.size(); j += 4) {
        const auto value = engine();
        for (unsigned k = 0; k < 4; ++k)
          state.memory[j + k] = static_cast<unsigned char>(value >> (8 * k));
      }
      if (i < 2) state.memory.fill(i ? 255 : 0);
      state.Append(host, inputs, big);
      state.Apply(transfer.word, big);
      state.Append(host, expected, big);
    }
  }
  Require(inputs.size() == cases.size() * samples * record_size && inputs.size() == expected.size() &&
          host.size() == cases.size() * samples * 336, "ordered sample layout");
  Write("samples.bin", host);
  Write("ordered_inputs.bin", inputs);
  return expected;
}

// Build ordinary ARMv8 instructions from the fixture, independently of the byte model.
inline string Reference(const Transfer& t) {
  const string base = t.Stack() ? "sp" : "x3";
  const string op = t.load ? "ld" : "st";
  if (t.kind == Kind::lane)
    return op + "1 {v0.d}[" + to_string(t.word >> 30) + "],[" + base + "]";
  if (t.kind == Kind::vector) {
    static const std::map<int, string> suffix{{1,"b"}, {2,"h"}, {4,"s"}, {8,"d"}, {16,"q"}};
    return op + "ur " + suffix.at(t.width) + "0,[" + base + ",#" + to_string(t.offset) + "]";
  }
  const auto reg = [&](unsigned n) {
    return string(t.width == 8 ? "x" : "w") + (n == 31 ? "zr" : to_string(n));
  };
  auto operands = reg(t.word & 31);
  if (t.kind == Kind::pair) operands += "," + reg((t.word >> 16) & 31);
  const auto address = t.delta > 0 ? "[" + base + "],#" + to_string(t.delta)
                                   : "[" + base + ",#" + to_string(t.offset) + "]" + (t.delta ? "!" : "");
  return op + (t.kind == Kind::pair ? "p " : "r ") + operands + "," + address;
}

inline bool Probe(Args args, std::size_t index, std::size_t pc) {
  // argc selects a single linked leaf. Only SIGILL at that instruction means unavailable.
  args.insert(args.end(), index, "x");
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(arg.data());
  argv.push_back(nullptr);
  Write("fault.trace", "");
  const auto child = fork();
  Require(child >= 0, "fork ordered probe");
  if (!child) {
    const rlimit limit{0, 0};
    if (setrlimit(RLIMIT_CORE, &limit) != 0) _exit(126);
    execvp(argv.front(), argv.data());
    _exit(127);
  }
  int status = 0;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) throw std::runtime_error("wait for " + Name(index));
  const bool unsupported = WIFSIGNALED(status) && WTERMSIG(status) == SIGILL;
  Require(unsupported || (WIFEXITED(status) && WEXITSTATUS(status) == 0),
          Name(index) + " probe status " + to_string(status));
  const auto trace = Read("fault.trace");
  static const std::regex pattern(R"(\bPC=([0-9a-fA-F]+))");
  std::size_t last = 0, hits = 0;
  for (std::sregex_iterator it(trace.begin(), trace.end(), pattern), end; it != end; ++it) {
    last = std::stoull((*it)[1].str(), nullptr, 16);
    hits += last == pc;
  }
  Require(hits == 1 && (!unsupported || last == pc), Name(index) + " unexpected trace\n" + trace);
  return !unsupported;
}

inline Availability Capabilities(const string& feature, const Cases& cases, bool big) {
  string dispatch = R"(ldr x9,[sp]
sub x9,x9,#1
sub sp,sp,#256
add sp,sp,#128
mov x3,sp
mov x4,sp
stp xzr,xzr,[sp]
stp xzr,xzr,[sp,#16]
mov x0,#1
adr x10,1f
add x10,x10,x9,lsl #3
br x10
1:
)";
  for (std::size_t i = 0; i < cases.size(); ++i) dispatch += "bl " + Name(i) + "\nb 2f\n";
  dispatch += "2: mov x0,#0\nmov x8,#93\nsvc #0";
  Assemble("transfer_dispatch", Function("_start", dispatch), big);
  const string entry = "transfer_capabilities";
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=0x400000",
              "-o", entry, "transfer_dispatch.o", feature + ".o"});
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "--defined-only", entry}));
  std::map<string, std::size_t> addresses;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    string type, name;
    std::size_t address;
    if (fields >> std::hex >> address >> type >> name && type == "T")
      Require(addresses.emplace(name, address).second, "duplicate " + name);
  }
  const auto text = Text(entry);
  const auto emulator = Emulator(big);
  const auto help = RunChecked({emulator, "-help"});
  const auto step = help.find("-one-insn-per-tb") != string::npos ? "-one-insn-per-tb" : "-singlestep";
  const Args args{emulator, "-cpu", "max", step, "-d", "cpu", "-D", "fault.trace", entry};
  Availability available;
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto pc = addresses.at(Name(i));
    const auto word = cases[i].word;
    Require(pc >= 0x400000 && Word(text, pc - 0x400000) == word && !available.contains(word),
            Name(i) + ": mismatched or duplicate instruction");
    available.emplace(word, Probe(args, i, pc));
  }
  return available;
}

inline Availability CompareGuest(const string& feature, const Cases& cases, bool big, const string& expected) {
  string driver = ".text\n.global _start\n_start:\nmov x20,sp\nadr x19,fixtures\n";
  string leaves;
  for (std::size_t i = 0; i < cases.size(); ++i) {
    leaves += Function(Name(i), Reference(cases[i]) + "\nret");
    driver += "mov x21,#" + to_string(samples) + R"(
1: ldp x0,x1,[x19]
ldp x4,x5,[x19,#16]
fmov d0,x4
mov v0.d[1],x5
add x22,x19,#48
ldr x3,[x19,#32]
add x3,x22,x3
mov sp,x3
bl )" + Name(i) + "\nmov x6," + (cases[i].Stack() ? "sp" : "x3") + R"(
mov sp,x20
sub x6,x6,x22
stp x0,x1,[x19]
fmov x4,d0
mov x5,v0.d[1]
stp x4,x5,[x19,#16]
str x6,[x19,#32]
add x19,x19,#)" + to_string(record_size) + "\nsubs x21,x21,#1\nb.ne 1b\n";
  }
  driver += "adr x1,fixtures\nldr x2,=" + to_string(expected.size()) + R"(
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
.ltorg
.data
.balign 16
fixtures: .incbin "ordered_inputs.bin"
)";
  Assemble("transfer_driver", driver, big);
  Assemble("transfer_reference", leaves, big);
  auto run = [&](const string& object, const string& cpu, const Args& extra) {
    Args args{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "transfer_guest",
              "transfer_driver.o", object};
    args.insert(args.end(), extra.begin(), extra.end());
    RunChecked(args);
    return Capture({Emulator(big), "-cpu", cpu, "transfer_guest"}, expected.size());
  };
  auto compare = [&](const string& actual, const string& reference, const string& oracle) {
    const auto pos = std::mismatch(actual.begin(), actual.end(), reference.begin()).first - actual.begin();
    const auto offset = static_cast<std::size_t>(pos);
    Require(offset == reference.size(), feature + " " + Emulator(big) + " " + oracle + " " +
            Name(offset / record_size / samples) + " sample " + to_string(offset / record_size % samples) +
            " byte " + to_string(offset % record_size));
  };
  const auto reference = run("transfer_reference.o", "cortex-a53", {});
  const auto available = Capabilities(feature, cases, big);
  const auto count = std::count_if(available.begin(), available.end(), [](const auto& p) { return p.second; });
  std::cout << feature << ' ' << Version(big) << " available transfer words: " << count << '/' << cases.size() << '\n';
  if (count) {
    // Wrap only unsupported leaves. Never count those replacements as native executions.
    string fallback;
    Args extra;
    for (std::size_t i = 0; i < cases.size(); ++i) {
      if (available.at(cases[i].word)) continue;
      fallback += Function("__wrap_" + Name(i), Reference(cases[i]) + "\nret");
      extra.push_back("--wrap=" + Name(i));
    }
    if (!fallback.empty()) {
      Assemble("transfer_fallback", fallback, big);
      extra.insert(extra.begin(), "transfer_fallback.o");
    }
    compare(run(feature + ".o", "max", extra), reference, "guest vs reference");
  }
  compare(reference, expected, "reference vs byte model");
  return available;
}
}  // namespace ordered_memory

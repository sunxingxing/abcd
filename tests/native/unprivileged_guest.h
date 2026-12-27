// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "ordered_memory_guest.h"

namespace unprivileged {
using namespace floating_guest;
using Availability = ordered_memory::Availability;
using Value = std::uint64_t;
using Snapshot = std::array<Value, 16>;
constexpr unsigned variants = 4;

enum class Result { none, scalar, pair, vector, status };
struct Transfer {
  std::uint32_t word;
  string assembly, callback;
  unsigned bits, address, base;
  string inputs;
  Result result;
};
using Cases = std::vector<Transfer>;

inline string Name(std::size_t index) { return "transfer" + to_string(index); }

inline string Ordinary(const string& assembly) {
  const auto space = assembly.find(' ');
  auto op = assembly.substr(0, space);
  if (op.starts_with("cas")) op.pop_back();
  else if (op.starts_with("ldtnp") || op.starts_with("sttnp")) op = op.substr(0, 2) + "np";
  else if (op.ends_with("txr")) op.erase(op.size() - 3, 1);
  else op.erase(op.find('t'), 1);
  return op + assembly.substr(space);
}

inline Snapshot Input(const string& assembly, unsigned i) {
  Snapshot values{0xffeeddccbbaa9988ull, 0x8877665544332211ull, 0x13579bdf12345678ull,
                  0xabcdef0187654321ull, 11, 22, 33, 44, 0, 0, 2, 3,
                  0x1234123412341234ull, 0xfedcba9876543210ull, 6, 7};
  values[8] = i == 3 ? ~Value{0} : values[0] ^ (i & 1);
  values[9] = values[1] ^ (i >> 1);
  if (assembly.find("[x3") != string::npos) values[3] = 0;
  return values;
}

// Model bytes at increasing addresses from assembly operands, independently
// of the callback descriptors and the recovered RegisterState implementation.
inline Snapshot Model(const string& assembly, const Snapshot& values, bool reserved, bool big) {
  const auto space = assembly.find(' ');
  const auto op = assembly.substr(0, space), args = assembly.substr(space + 1);
  auto result = values;
  std::array<unsigned char, 64> memory{};
  const auto write = [&](unsigned address, unsigned size, Value value) {
    for (unsigned i = 0; i < size; ++i)
      memory.at(address + (big ? size - 1 - i : i)) = static_cast<unsigned char>(value >> (8 * i));
  };
  const auto read = [&](unsigned address, unsigned size) {
    Value value = 0;
    for (unsigned i = 0; i < size; ++i)
      value |= Value{memory.at(address + (big ? size - 1 - i : i))} << (8 * i);
    return value;
  };
  for (unsigned i = 0; i < 8; ++i) write(i * 8, 8, values[8 + i]);
  if (op.starts_with("ldtp") || op.starts_with("sttp") || op.starts_with("ldtnp") || op.starts_with("sttnp")) {
    const bool post = args.find("[x3],") != string::npos;
    const unsigned reg = args.starts_with("q") ? 4 : 0;
    for (unsigned i = 0; i < (reg ? 4u : 2u); ++i) {
      const auto address = (post ? 0 : 32) + 8 * i;
      if (op.starts_with("ld")) result[reg + i] = read(address, 8);
      else write(address, 8, values[reg + i]);
    }
    if (post || args.ends_with("!")) result[3] += 32;
  } else if (op.starts_with("cas")) {
    const auto count = op.starts_with("casp") ? 2 : 1;
    std::copy_n(values.begin() + 8, count, result.begin());
    if (std::equal(values.begin(), values.begin() + count, result.begin()))
      std::copy_n(values.begin() + 2, count, result.begin() + 8);
    return result;
  } else {
    const unsigned size = args.find("w0,") != string::npos ? 4 : 8;
    const auto old = read(0, size);
    auto next = old;
    if (op.starts_with("st")) {
      Require(op.ends_with("txr"), assembly);
      result[2] = !reserved;
      if (reserved) next = values[0];
    } else {
      result[0] = old;
      if (op.ends_with("txr")) next = old;
      else if (op.starts_with("ldtadd")) next = old + values[1];
      else if (op.starts_with("ldtclr")) next = old & ~values[1];
      else if (op.starts_with("ldtset")) next = old | values[1];
      else {
        Require(op.starts_with("swpt"), assembly);
        next = values[1];
      }
    }
    write(0, size, next);
  }
  for (unsigned i = 0; i < 8; ++i) result[8 + i] = read(i * 8, 8);
  return result;
}

inline Availability Capabilities(const Cases& cases, bool big) {
  // Select one original leaf by argc in each process, with X3 and X4 both
  // pointing at an aligned private window. Never infer support from a family.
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
              "-o", entry, "transfer_dispatch.o", "lsui.o"});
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
    available.emplace(word, ordered_memory::Probe(args, i, pc));
  }
  return available;
}

inline string Driver(const Cases& cases) {
  string program = ".global _start\n_start:\nldr x19,=fixtures\n";
  std::ostringstream fixtures;
  for (std::size_t index = 0; index < cases.size(); ++index) {
    const auto& assembly = cases[index].assembly;
    const auto op = Ordinary(assembly);
    const bool base = assembly.find("[x3") != string::npos;
    for (unsigned i = 0; i < variants; ++i) {
      const auto values = Input(assembly, i);
      fixtures << ".quad " << values[0];
      for (std::size_t j = 1; j < values.size(); ++j) fixtures << ',' << values[j];
      fixtures << '\n';
      program += "ldp x0,x1,[x19]\nldp x2,x3,[x19,#16]\nldp q0,q1,[x19,#32]\nadd x4,x19,#64\n";
      if (base) program += "mov x3,x4\n";
      // No intervening memory access between establishing the reservation and STXR.
      if (op.starts_with("st") && op.find("xr ") != string::npos) {
        if (!(i & 1)) program += "clrex\n";
        else program += op.find("x0,") != string::npos ? "ldxr x5,[x3]\n" : "ldxr w5,[x3]\n";
      }
      program += "bl " + Name(index) + "\nclrex\nadd x5,x19,#64\ncmp x4,x5\nb.ne failed\n";
      if (base) program += "sub x3,x3,x4\n";
      program += "stp x0,x1,[x19]\nstp x2,x3,[x19,#16]\nstp q0,q1,[x19,#32]\nadd x19,x19,#128\n";
    }
  }
  return program + "ldr x1,=fixtures\nmov x2,#" + to_string(128 * cases.size() * variants) + R"(
mov x8,#64
1: mov x0,#1
svc #0
cmp x0,#0
b.le failed
add x1,x1,x0
subs x2,x2,x0
b.ne 1b
mov x0,#0
mov x8,#93
svc #0
failed: mov x0,#1
mov x8,#93
svc #0
.data
.balign 16
fixtures:
)" + fixtures.str();
}

inline string Guest(const Cases& cases, bool big, Availability& available) {
  Assemble("transfer_driver", Driver(cases), big);
  string leaves;
  for (std::size_t i = 0; i < cases.size(); ++i)
    leaves += Function(Name(i), Ordinary(cases[i].assembly) + "\nret");
  Assemble("transfer_reference", leaves, big, "armv8.1-a+lse");
  const auto run = [&](const string& object, const Args& extra) {
    Args args{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "transfer_guest",
              "transfer_driver.o", object};
    args.insert(args.end(), extra.begin(), extra.end());
    RunChecked(args);
    return Capture({Emulator(big), "-cpu", "max", "transfer_guest"}, cases.size() * variants * 128);
  };
  const auto reference = run("transfer_reference.o", {});
  available = Capabilities(cases, big);
  const auto count = std::count_if(available.begin(), available.end(), [](const auto& p) { return p.second; });
  std::cout << "lsui " << Version(big) << " available transfer words: " << count << '/' << cases.size() << '\n';
  if (!count) return reference;
  Args extra;
  string fallback;
  for (std::size_t i = 0; i < cases.size(); ++i) {
    if (available.at(cases[i].word)) continue;
    fallback += Function("__wrap_" + Name(i), Ordinary(cases[i].assembly) + "\nret");
    extra.push_back("--wrap=" + Name(i));
  }
  if (!fallback.empty()) {
    Assemble("transfer_fallback", fallback, big, "armv8.1-a+lse");
    extra.insert(extra.begin(), "transfer_fallback.o");
  }
  const auto actual = run("lsui.o", extra);
  const auto pos = std::mismatch(reference.begin(), reference.end(), actual.begin()).first - reference.begin();
  Require(actual == reference, Emulator(big) + " LSUI guest mismatch at byte " + to_string(pos));
  return reference;
}
}  // namespace unprivileged

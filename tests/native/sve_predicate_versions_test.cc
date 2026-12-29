// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "sve_predicate_forms.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <unordered_set>

namespace {
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;
using std::to_string;

// Enumerate equality partitions in operand order. Each newly encountered
// class can use the next label. Multiplication by five permutes all 16
// register numbers, preserving the exact alias pattern.
template <std::size_t N, class Visit>
void RegisterPatterns(Visit visit) {
  std::array<unsigned, N> labels{}, registers{};
  auto assign = [&](auto& self, std::size_t i, unsigned classes) -> void {
    if (i == N) {
      for (unsigned start = 0; start < 16; ++start) {
        for (std::size_t j = 0; j < N; ++j) registers[j] = (5 * labels[j] + start) % 16;
        visit(registers);
      }
      return;
    }
    for (unsigned label = 0; label <= classes; ++label) {
      labels[i] = label;
      self(self, i + 1, classes + (label == classes));
    }
  };
  assign(assign, 0, 0);
}

struct Form {
  std::uint32_t base;
  string mnemonic;
};

string Predicate(unsigned reg, unsigned size) {
  return "p" + to_string(reg) + "." + "bhsd"[size];
}

string EncodingBytes() {
  std::ofstream source;
  source.exceptions(std::ios::failbit | std::ios::badbit);
  source.open("pred.S");
  source << ".text\n";
  string expected;
  std::unordered_set<std::uint32_t> unique;
  auto emit = [&](const string& instruction, std::uint32_t word) {
    Require(unique.insert(word).second, instruction);
    source << instruction << '\n';
    for (unsigned i = 0; i < 32; i += 8) expected.push_back(static_cast<char>((word >> i) & 255u));
  };
  for (const auto& [base, mnemonic] : {Form{0x2518e000, "ptrue"}, Form{0x2519e000, "ptrues"}})
    for (unsigned size = 0; size < 4; ++size)
      for (unsigned pattern = 0; pattern < 32; ++pattern)
        for (unsigned reg = 0; reg < 16; ++reg)
          emit(mnemonic + " " + Predicate(reg, size) + ",#" + to_string(pattern),
               base | (size << 22) | (pattern << 5) | reg);
  for (unsigned reg = 0; reg < 16; ++reg)
    emit("pfalse " + Predicate(reg, 0), 0x2518e400u | reg);
  Require(unique.size() == 4112, "predicate initializer inventory");

  std::array<int, 32> destinations{};
  std::iota(destinations.begin(), destinations.end(), 0);
  for (const auto& reader : sve_predicate_forms::Readers(destinations))
    emit(reader.instruction, reader.word);
  Require(unique.size() == 4112 + 33024, "predicate reader inventory");

  const Form logic[]{{0x25004000, "and"}, {0x25004010, "bic"}, {0x25004200, "eor"}, {0x25004210, "sel"},
                     {0x25804000, "orr"}, {0x25804010, "orn"}, {0x25804200, "nor"}, {0x25804210, "nand"}};
  for (const auto& [base, name] : logic) {
    for (unsigned flags = 0; flags < (name == "sel" ? 1u : 2u); ++flags) {
      RegisterPatterns<4>([&](const auto& regs) {
        const auto [pg, pn, pm, pd] = regs;
        const auto mask = "p" + to_string(pg) + (name == "sel" ? "" : "/z");
        emit(name + (flags ? "s " : " ") + Predicate(pd, 0) + "," + mask + "," +
                 Predicate(pn, 0) + "," + Predicate(pm, 0),
             base | (flags << 22) | (pm << 16) | (pg << 10) | (pn << 5) | pd);
      });
    }
  }
  Require(unique.size() == 4112 + 33024 + 3600, "predicate logic inventory");

  const Form permute[]{{0x05204000, "zip"}, {0x05204800, "uzp"}, {0x05205000, "trn"}};
  for (const auto& [base, name] : permute)
    for (unsigned part = 0; part < 2; ++part)
      for (unsigned size = 0; size < 4; ++size)
        RegisterPatterns<3>([&](const auto& regs) {
          const auto [pn, pm, pd] = regs;
          emit(name + to_string(part + 1) + " " + Predicate(pd, size) + "," +
                   Predicate(pn, size) + "," + Predicate(pm, size),
               base | (size << 22) | (pm << 16) | (part << 10) | (pn << 5) | pd);
        });
  Require(unique.size() == 4112 + 33024 + 3600 + 1920, "predicate permutation inventory");
  for (unsigned size = 0; size < 4; ++size)
    for (unsigned pn = 0; pn < 16; ++pn)
      for (unsigned pd = 0; pd < 16; ++pd)
        emit("rev " + Predicate(pd, size) + "," + Predicate(pn, size),
             0x05344000u | (size << 22) | (pn << 5) | pd);
  Require(unique.size() == 43680, "predicate reverse inventory");
  for (unsigned high : {0u, 1u})
    for (unsigned pn = 0; pn < 16; ++pn)
      for (unsigned pd = 0; pd < 16; ++pd)
        emit((high ? "punpkhi " : "punpklo ") + Predicate(pd, 1) + "," + Predicate(pn, 0),
             0x05304000u | (high << 16) | (pn << 5) | pd);
  Require(unique.size() == 44192, "predicate unpack inventory");
  for (const auto& probe : sve_predicate_forms::WhilePredicates()) emit(probe.instruction, probe.word);
  Require(unique.size() == 44192 + 128, "scalar WHILE inventory");
  source.close();
  return expected;
}
}  // namespace

int main() try {
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-objcopy"}) {
    if (!cli_fixture::Available(tool)) {
      std::cout << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  const auto expected = EncodingBytes();
  unsigned versions = 0;
  for (unsigned major : {8u, 9u}) {
    for (unsigned minor = 0; minor < (major == 8 ? 10u : 8u); ++minor) {
      const auto arch = "armv" + to_string(major) + (minor ? "." + to_string(minor) : "") + "-a+sve";
      RunChecked({"ccache", "aarch64-linux-gnu-gcc", "-Wa,-march=" + arch, "-c", "pred.S", "-o", "pred.o"});
      RunChecked({"aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", "pred.o", "pred.bin"});
      const auto actual = cli_fixture::Read("pred.bin");
      Require(actual.size() == expected.size(), arch + " text size mismatch");
      if (actual != expected) {
        const auto offset = std::mismatch(actual.begin(), actual.end(), expected.begin()).first - actual.begin();
        throw std::runtime_error(arch + " mismatched predicate at index " + to_string(offset / 4));
      }
      ++versions;
    }
  }
  std::cout << versions << " explicit +sve versions x " << expected.size() / 4
            << " distinct predicate words (assembler agreement only)\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

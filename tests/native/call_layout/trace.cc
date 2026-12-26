// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "contract.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "cli_fixture.h"

namespace call_layout {
namespace {
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;
using std::string_view;
using std::to_string;
using Json = nlohmann::json;

constexpr std::array cpus{"cortex-a53", "max"};
constexpr std::uint64_t text_address = 0x400000;

struct Site {
  unsigned index;
  std::uint32_t mask, opcode, word = 0;
};

std::uint64_t ReadSites(const string& name, std::vector<Site>& sites) {
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", name}));
  std::uint64_t start = 0, size = 0;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    std::uint64_t address, length;
    string type, symbol, extra;
    if (!(fields >> std::hex >> address >> length >> type >> symbol) || type != "T" ||
        symbol != "outer" || (fields >> extra))
      continue;
    Require(!start, name + ": duplicate outer");
    start = address;
    size = length;
  }
  Require(start >= text_address, name + ": missing or invalid outer");
  RunChecked({"aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", name, "linked.bin"});
  const auto text = cli_fixture::Read("linked.bin");
  const auto base = start - text_address;
  Require(base <= text.size() && size <= text.size() - base, name + ": outer outside .text");
  for (auto& site : sites) {
    Require(site.index < size / 4, name + ": branch outside outer");
    // ARM64 instructions are little-endian even with big-endian data.
    for (unsigned j = 0; j < 4; ++j) {
      const auto byte = static_cast<unsigned char>(text[base + 4 * site.index + j]);
      site.word |= std::uint32_t{byte} << (8 * j);
    }
    Require((site.word & site.mask) == site.opcode,
            name + ": unexpected instruction at outer+" + to_string(4 * site.index));
  }
  return start;
}

std::uint64_t Field(string_view state, string_view key) {
  const auto pos = state.find(key);
  if (pos == string_view::npos) throw std::runtime_error("missing QEMU field " + string(key));
  state.remove_prefix(pos + key.size());
  std::uint64_t value;
  const auto parsed = std::from_chars(state.data(), state.data() + state.size(), value, 16);
  if (parsed.ec != std::errc{}) throw std::runtime_error("invalid QEMU field " + string(key));
  return value;
}

void CheckSteps(string_view trace, std::uint64_t start, const std::vector<Site>& sites,
                bool indirect, const string& context) {
  std::vector<unsigned> counts(sites.size());
  for (auto pos = trace.find("PC="); pos != string_view::npos;) {
    const auto next = trace.find("PC=", pos + 3);
    const auto before = trace.substr(pos, next - pos);
    pos = next;
    const auto pc = Field(before, "PC=");
    if (indirect) {
      // BR skips two invalid words and nonzero X1 bypasses the ADRP arm.
      for (unsigned skipped : {4u, 7u, 16u, 17u})
        if (pc == start + 4 * skipped)
          throw std::runtime_error(context + ": executed skipped word " + to_string(skipped));
    }
    for (std::size_t j = 0; j < sites.size(); ++j) {
      const auto& site = sites[j];
      if (pc != start + 4 * site.index) continue;
      const auto where = context + " outer+" + to_string(4 * site.index);
      Require(++counts[j] == 1 && next != string_view::npos, where + ": invalid step count");
      const auto after = trace.substr(next, trace.find("PC=", next + 3) - next);
      const bool direct = (site.word & 0xfc000000u) == 0x94000000u;
      std::uint64_t target;
      if (direct) {
        const auto immediate = site.word & 0x03ffffffu;
        const auto displacement = std::int64_t(immediate ^ 0x02000000u) - 0x02000000;
        target = pc + static_cast<std::uint64_t>(4 * displacement);
      } else {
        // In particular BLR X30 reads the old link before replacing it.
        const auto reg = (site.word >> 5) & 31;
        target = Field(before, string(reg < 10 ? "X0" : "X") + to_string(reg) + "=");
      }
      const bool call = direct || (site.word & 0xfffffc1fu) == 0xd63f0000u;
      Require(Field(after, "PC=") == target, where + ": wrong successor");
      Require(Field(after, "SP=") == Field(before, "SP="), where + ": SP changed");
      Require(Field(after, "X30=") == (call ? pc + 4 : Field(before, "X30=")),
              where + ": wrong link register");
    }
  }
  for (std::size_t j = 0; j < sites.size(); ++j)
    Require(counts[j] == 1, context + ": missing outer+" + to_string(4 * sites[j].index));
}

void WriteEvidence(const std::filesystem::path& path, const string& order, const string& emulator,
                   const std::vector<Site>& sites) {
  const auto version = RunChecked({emulator, "--version"});
  const Json runtime{{"environment", "linux-user"},
                     {"version", version.substr(0, version.find_first_of("\r\n"))},
                     {"cpus", cpus},
                     {"observed", {"x0", "x1", "x2", "x19", "x29", "x30", "sp", "stack128", "next_pc"}}};
  Json cases = Json::array();
  for (const auto& site : sites)
    cases.push_back({{"word", site.word}, {"probe", "outer+" + to_string(4 * site.index)},
                     {"executions", 1}, {"byte_order", order}, {"oracle", "qemu"},
                     {"disabled", nullptr}, {"runtime", runtime}});
  const auto data = cases.dump();
  auto* output = std::fopen(path.string().c_str(), "wbx");
  Require(output != nullptr, "cannot exclusively create " + path.string());
  const auto written = std::fwrite(data.data(), 1, data.size(), output);
  const auto status = std::fclose(output);
  if (written != data.size() || status != 0) {
    std::filesystem::remove(path);
    throw std::runtime_error("write " + path.string());
  }
}
}  // namespace

void CheckTrace(unsigned i, const std::string& name, std::string_view actual, bool big,
                const std::filesystem::path& evidence) {
  Require(i == 0 || i == 2, name + ": unsupported trace layout");
  Require(actual.size() == 176, name + ": expected 176 host bytes");
  std::vector<Site> sites;
  if (i == 0)
    sites = {{2, 0xfc000000u, 0x94000000u}, {6, 0xffffffffu, 0xd65f03c0u}};
  else
    sites = {{3, 0xffffffffu, 0xd61f0100u}, {6, 0xffffffffu, 0xd61f0120u},
             {18, 0xffffffffu, 0xd63f0120u}, {21, 0xffffffffu, 0xd63f03c0u}};
  const auto start = ReadSites(name, sites);
  const string order = big ? "be" : "le";
  const string emulator = big ? "qemu-aarch64_be" : "qemu-aarch64";
  const auto step = RunChecked({emulator, "-help"}).find("-one-insn-per-tb") != string::npos
                        ? "-one-insn-per-tb" : "-singlestep";
  const auto path = name + ".trace";
  for (const auto* cpu : cpus) {
    const auto context = name + " " + order + " " + cpu;
    auto expected = RunChecked({emulator, "-cpu", cpu, step, "-d", "cpu", "-D", path, name});
    Require(expected.size() == actual.size(), context + ": wrong guest snapshot size");
    // Normalize only X0, X1, X2, X19, X29, X30. Stack bytes retain target order.
    if (big)
      for (unsigned offset = 0; offset < 48; offset += 8)
        std::reverse(expected.begin() + offset, expected.begin() + offset + 8);
    if (expected != actual) {
      const auto mismatch = std::mismatch(expected.begin(), expected.end(), actual.begin());
      throw std::runtime_error(context + ": snapshot mismatch at byte " +
                               to_string(mismatch.first - expected.begin()));
    }
    CheckSteps(cli_fixture::Read(path), start, sites, i == 2, context);
  }
  if (!evidence.empty())
    WriteEvidence(evidence / (name + "." + order + ".json"), order, emulator, sites);
}
}  // namespace call_layout

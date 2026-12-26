// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <algorithm>
#include <cstdint>
#include <elf.h>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Export;
using floating_guest::Source;
using floating_guest::Tools;
using floating_guest::Write;
using Json = nlohmann::json;
using std::string;
using std::uint64_t;

// Read offsets from the linked ELF64 fixture, independently of the decompiler.
// Every mutation starts from an intact image, never a previous negative case.
struct Image {
  string bytes;
  bool big;

  uint64_t Get(std::size_t offset, unsigned width = 8) const {
    uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) {
      const auto byte = static_cast<unsigned char>(bytes.at(offset + (big ? i : width - 1 - i)));
      value = (value << 8) | byte;
    }
    return value;
  }

  void Set(std::size_t offset, uint64_t value, unsigned width = 8) {
    for (unsigned i = 0; i < width; ++i) {
      bytes.at(offset + (big ? width - 1 - i : i)) = static_cast<char>(value & 255);
      value >>= 8;
    }
    Require(value == 0, "ELF field overflow");
  }

  void RemoveSections() {
    Set(40, 0);
    Set(58, 0, 6);
  }

  uint64_t Section(unsigned type) const {
    const auto first = Get(40);
    const auto end = first + 64 * Get(60, 2);
    for (auto p = first; p < end; p += 64)
      if (Get(p + 4, 4) == type) return p;
    throw std::runtime_error("missing section type " + std::to_string(type));
  }

  uint64_t Segment(unsigned type, uint64_t address = 0) const {
    const auto first = Get(32);
    const auto end = first + 56 * Get(56, 2);
    for (auto p = first; p < end; p += 56) {
      if (Get(p, 4) != type) continue;
      const auto base = Get(p + 16);
      if (type != PT_LOAD || (address >= base && address - base < Get(p + 32))) return p;
    }
    throw std::runtime_error("missing segment type " + std::to_string(type));
  }

  uint64_t Offset(uint64_t address) const {
    const auto load = Segment(PT_LOAD, address);
    return Get(load + 8) + (address - Get(load + 16));
  }

  std::map<uint64_t, uint64_t> TagValues() const {
    const auto dynamic = Segment(PT_DYNAMIC);
    const auto start = Get(dynamic + 8);
    const auto end = start + Get(dynamic + 32);
    std::map<uint64_t, uint64_t> tags;
    for (auto p = start; p < end; p += 16) tags[Get(p)] = p + 8;
    return tags;
  }
};

void Reject(const Tools& tools, const string& name, const string& output, const Image& image) {
  Write(name, image.bytes);
  const auto rows = Export(tools, name, output, 3);
  Require(rows.empty(), output + ": " + rows.dump());
}

void CheckPie(const Tools& tools, const string& name, const Image& raw, const std::vector<string>& expected) {
  const auto tags = raw.TagValues();
  const auto flags = tags.at(DT_FLAGS_1);
  Require((raw.Get(flags) & DF_1_PIE) != 0, name + ": missing PIE flag");
  for (bool bare : {false, true}) {
    auto image = raw;
    if (bare) image.RemoveSections();
    const auto output = name + (bare ? "-bare" : "-sections");
    Write(name, image.bytes);
    const auto rows = Export(tools, name, output, 0);
    Require(rows.size() == 2 && rows.at(0).at("size") == 20 && rows.at(0).at("evidence") == "entry" &&
                rows.at(1).at("size") == 8 && rows.at(1).at("evidence") == "direct_call",
            output + ": " + rows.dump());
    Require(rows.size() == expected.size(), output + ": symbol count differs");
    for (std::size_t i = 0; i < rows.size(); ++i)
      Require(Source(output, rows.at(i)) == expected.at(i), output + ": source differs at " + std::to_string(i));
    image.Set(flags, 0);
    Reject(tools, name, output + "-not-pie", image);
  }

  const auto relocation = raw.Offset(raw.Get(tags.at(DT_RELA)));
  const auto symbols = raw.Section(SHT_DYNSYM);
  const auto size = raw.Get(symbols + 32);
  constexpr uint64_t symbol_size = 24;
  const auto count = size / symbol_size;
  Require(count > 0, name + ": empty dynamic symbol table");

  // A local prefix beyond the table must fail parsing, before any entry recovery.
  auto malformed = raw;
  malformed.Set(symbols + 44, count + 1, 4);
  Write(name, malformed.bytes);
  const auto error = Json::parse(RunChecked({tools.engine, "d", "--json", name, "-o", name + "-invalid-prefix",
                                             "--require-complete"}, 1));
  Require(error.at("error") == "symbol_table", name + ": " + error.dump());

  auto shifted = raw;
  shifted.Set(tags.at(DT_SYMTAB), raw.Get(tags.at(DT_SYMTAB)) + symbol_size);
  Reject(tools, name, name + "-bad-symbols", shifted);

  // Keep sh_info consistent so the shortened table fails the hash lower bound.
  auto shortened = raw;
  shortened.Set(symbols + 32, size - symbol_size);
  const auto locals = raw.Get(symbols + 44, 4);
  shortened.Set(symbols + 44, std::min(locals, count - 1), 4);
  if (!tags.contains(DT_HASH)) {
    // Empty GNU buckets may leave symoffset at one despite additional local symbols.
    const auto bound = raw.Get(raw.Section(SHT_GNU_HASH) + 24) + 4;
    Require(count == locals, name + ": expected only local dynamic symbols");
    auto control = raw;
    control.Set(bound, count, 4);
    Write(name, control.bytes);
    Require(Export(tools, name, name + "-explicit-bound", 0).size() == 2, name + ": explicit bound rejected");
    shortened.Set(bound, count, 4);
  }
  Reject(tools, name, name + "-short-symbols", shortened);
  auto write_code = raw;
  write_code.Set(relocation, raw.Get(24));
  Reject(tools, name, name + "-write-code", write_code);
}

void PieEntryRanges(const Tools& tools, bool big) {
  Write("entry.S", R"(.text
.global _start
.type _start,%function
_start:
str x30,[sp,#-16]!
adr x0,helper
bl helper
ldr x30,[sp],#16
ret
.size _start,.-_start
.balign 32
.type helper,%function
helper:
mov x1,x30
ret
.size helper,.-helper
.data
.balign 8
.quad helper
)");
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", "entry.S", "-o", "entry.o"});
  struct Mode {
    const char* name;
    const char* hash;
    bool no_interpreter;
  };
  constexpr Mode modes[]{
      {"interp", "gnu", false}, {"static", "gnu", true}, {"both", "both", false}, {"sysv", "sysv", false},
  };
  const string prefix = big ? "seed-pie-be-" : "seed-pie-le-";
  for (const auto& mode : modes) {
    const string name = prefix + mode.name;
    std::vector<string> link{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-pie"};
    if (mode.no_interpreter) link.push_back("--no-dynamic-linker");
    link.insert(link.end(), {string("--hash-style=") + mode.hash, "--no-eh-frame-hdr", "--no-relax",
                             "-o", name, "entry.o"});
    RunChecked(link);
    const auto folder = name + "-symbols";
    std::vector<string> expected;
    for (const auto& row : Export(tools, name, folder, 0)) expected.push_back(Source(folder, row));
    Require(expected.at(0).find("s.function_address(0)") != string::npos, name + ": missing function address");
    link.push_back("-s");
    RunChecked(link);
    CheckPie(tools, name, {Read(name), big}, expected);
  }
}

constexpr unsigned function_count = 35;

auto SymbolSources(const Tools& tools, const string& name) {
  const auto folder = name + "-out";
  const auto rows = Export(tools, name, folder, 0);
  Require(rows.size() == function_count, name + ": " + rows.dump());
  std::map<std::pair<string, uint64_t>, string> sources;
  for (const auto& row : rows) {
    const auto key = std::make_pair(row.at("symbol").get<string>(), row.at("va").get<uint64_t>());
    Require(sources.emplace(key, Source(folder, row)).second, name + ": duplicate " + row.dump());
  }
  return sources;
}

void CheckSectionless(const Tools& tools, const string& prefix, const Image& stripped) {
  const auto tags = stripped.TagValues();
  const auto offset = [&](uint64_t tag) { return stripped.Offset(stripped.Get(tags.at(tag))); };
  const auto gnu = offset(DT_GNU_HASH);
  const auto sysv = offset(DT_HASH);
  const auto buckets = gnu + 16 + stripped.Get(gnu + 8, 4) * 8;
  const auto chains = buckets + stripped.Get(gnu, 4) * 4;
  const auto first = stripped.Get(gnu + 4, 4);
  const auto count = stripped.Get(sysv + 4, 4);
  Require(count > first, prefix + ": missing GNU hash chains");
  const auto last = chains + 4 * (count - first - 1);
  const auto terminal = stripped.Get(last, 4);
  Require((terminal & 1) != 0, prefix + ": missing GNU hash terminator");
  const auto symbol = offset(DT_SYMTAB) + 24 * first;

  struct Mutation {
    const char* label;
    uint64_t position;
    unsigned width;
    uint64_t value;
  };
  const Mutation invalid[]{
      {"gnu_hash_chain", last, 4, terminal & ~uint64_t{1}},
      {"dynamic_symbol_table", tags.at(DT_SYMENT), 8, 8},
      {"dynamic_symbol_overlap", tags.at(DT_SYMTAB), 8, stripped.Get(tags.at(DT_STRTAB))},
      {"sysv_hash_header", sysv + 4, 4, 0xffffffff},
      {"sysv_hash_index", sysv + 8, 4, 0xffffffff},
      {"gnu_hash_header", gnu + 8, 4, 3},
      {"gnu_hash_bucket", buckets, 4, 0xffffffff},
      {"symbol_strings", offset(DT_STRTAB), 1, 1},
      {"symbol_name", symbol, 4, 0xffffffff},
  };
  for (const auto& mutation : invalid) {
    auto image = stripped;
    image.Set(mutation.position, mutation.value, mutation.width);
    const auto name = prefix + "invalid-bare";
    Write(name, image.bytes);
    const auto result = Json::parse(RunChecked({tools.engine, "i", "--json", name}, 1));
    Require(result.at("error") == mutation.label, name + ": expected " + mutation.label + ", got " + result.dump());
  }

  // Corrupt the relocation stream, symbol index or write location independently.
  const Mutation unsafe[]{
      {"unknown_stream", tags.at(DT_RELA) - 8, 8, DT_REL},
      {"outside_symbols", offset(DT_RELA) + (stripped.big ? 8u : 12u), 4, 0xffffffff},
      {"executable_write", offset(DT_RELA), 8, stripped.Get(symbol + 8)},
  };
  for (const auto& mutation : unsafe) {
    auto image = stripped;
    image.Set(mutation.position, mutation.value, mutation.width);
    const auto name = prefix + mutation.label;
    Write(name, image.bytes);
    const auto rows = Export(tools, name, name + "-out", 3);
    Require(rows.size() == function_count, name + ": " + rows.dump());
    for (const auto& row : rows)
      Require(row.at("refused") == "dynamic_binding_unverified", name + ": " + row.dump());
  }
}

void DynamicSymbols(const Tools& tools, bool big) {
  string program;
  for (unsigned i = 0; i < function_count; ++i)
    program += floating_guest::Function("export_" + std::to_string(i), "add x0,x0,#" + std::to_string(i) + "\nret");
  floating_guest::Assemble("exports", program + ".data\n.quad external_data\n", big);
  const string prefix = big ? "exports-be-" : "exports-le-";
  for (const string style : {"sysv", "gnu", "both"}) {
    const auto name = prefix + style;
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "--hash-style=" + style,
                "exports.o", "-o", name});
    Image stripped{Read(name), big};
    stripped.RemoveSections();
    Write(name + "-bare", stripped.bytes);
    const auto reference = SymbolSources(tools, name);
    Require(reference == SymbolSources(tools, name + "-bare"), name + ": sectionless symbol sources differ");
    if (style == "both") CheckSectionless(tools, prefix, stripped);
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: native_call_dynamic_entries_test abcd");
  const Tools tools{std::filesystem::absolute(argv[1]).string(), {}, {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) PieEntryRanges(tools, big);
  for (bool big : {false, true}) DynamicSymbols(tools, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

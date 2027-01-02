// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Assemble;
using floating_guest::Export;
using floating_guest::Function;
using floating_guest::Source;
using floating_guest::Tools;
using floating_guest::Write;
using Json = nlohmann::json;
using std::string;
using std::to_string;

std::vector<string> Sources(const string& directory, const Json& rows) {
  std::vector<string> sources;
  for (const auto& row : rows) sources.push_back(Source(directory, row));
  return sources;
}

Json Single(const Tools& tools, const string& object, const string& output, const string& profile,
            const string& refusal = {}) {
  const auto rows = Export(tools, object, output, refusal.empty() ? 0 : 3, profile);
  Require(rows.size() == 1, output + ": " + rows.dump());
  const auto& row = rows.at(0);
  if (refusal.empty())
    Require(row.contains("source"), output + ": " + row.dump());
  else
    Require(row.at("refused") == refusal, output + ": expected " + refusal + ", got " + row.dump());
  return row;
}

void EqualRegisterInputs(const Tools& tools, bool big) {
  string program;
  std::vector<string> expected;
  auto add = [&](const string& name, const string& body, const string& refusal = {}) {
    program += Function(name, body);
    expected.push_back(refusal);
  };
  for (const string op : {"and", "orr", "smin", "smax", "umin", "umax"}) {
    add("target_" + op, "adr x9,1f\nadr x10,1f\n" + op + " x9,x9,x10\nbr x9\n1: ret");
    add("save_" + op, "mov x8,x19\nmov x9,x19\nmov x19,x2\n" + op + " x19,x8,x9\nret");
    add("different_" + op, "mov x8,x19\nmov x9,x20\n" + op + " x19,x8,x9\nret",
        "unrestored_register");
    add("narrow_" + op, "adr x9,1f\nmov x10,x9\n" + op + " w9,w9,w10\nbr x9\n1: ret",
        "unproven_register_target");
  }
  for (const string op : {"madd", "msub", "smaddl", "smsubl", "umaddl", "umsubl"}) {
    const string reg = op.back() == 'l' ? "w" : "x";
    const string restore = "mov x8,x19\nmov x19,x2\n" + op + " x19," + reg;
    add("left_zero_" + op, restore + "zr," + reg + "19,x8\nret");
    add("right_zero_" + op, restore + "8," + reg + "zr,x8\nret");
    add("product_" + op, restore + "1," + reg + "2,x8\nret", "unrestored_register");
  }
  add("narrow_sum", "mov x8,x19\nmadd w19,wzr,w2,w8\nret", "unrestored_register");
  add("old_sum", "msub x19,x0,xzr,x19\nret");
  add("shifted", "adr x9,1f\nmov x10,x9\norr x9,x9,x10,lsl #1\nbr x9\n1: ret",
      "unproven_register_target");
  add("divergent", "adr x9,1f\nmov x10,x9\ncbz x1,2f\nadd x10,x10,#4\n"
                   "2: and x9,x9,x10\nbr x9\n1: ret", "unproven_register_target");
  add("convergent", "adr x9,1f\nmov x10,x9\ncbz x1,2f\nadr x10,1f\n"
                    "2: ands x9,x9,x10\nbr x9\n1: cset x0,eq\nret");
  add("invoke", "str x30,[sp,#-16]!\nadr x9,local_target\nmov x10,x9\n"
                "orr x11,x9,x10\nblr x11\nldr x30,[sp],#16\nret");
  program += ".hidden local_target\n";
  add("local_target", "add x0,x0,#1\nret");
  Assemble("equal", program, big, "armv8-a+cssc");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-o", "equal.so", "equal.o"});
  const auto rows = Export(tools, "equal.so", "equal-out", 3, "arm64+cssc");
  Require(rows.size() == expected.size(), rows.dump());
  for (unsigned i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    if (expected[i].empty())
      Require(row.contains("source"), row.dump());
    else
      Require(row.value("refused", "") == expected[i], row.dump());
  }
}

void PreservedRegisters(const Tools& tools, bool big) {
  // A full-width identity preserves the incoming value but cannot repair an earlier clobber.
  Assemble("preserve", Function("self", "mov x19,x19\nsub x30,x30,#0\nmov w0,#9\nret") +
                       Function("narrow", "mov w19,w19\nret") +
                       Function("dirty", "mov x19,x0\nmov x19,x19\nret"), big);
  const auto rows = Export(tools, "preserve.o", "preserve-out", 3);
  const Json projection{{"inputs", Json::array()}, {"result_register", 0}, {"result_bits", 32}};
  Require(rows.size() == 3 && rows.at(0).at("scalar_projection") == projection &&
              rows.at(1).at("refused") == "preserved_register_modified" &&
              rows.at(2).at("refused") == "preserved_register_modified", rows.dump());
}

string Branches(const string& prefix) {
  string program;
  for (const string cc : {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
                          "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"}) {
    const auto fallthrough = cc == "al" || cc == "nv" ? " .byte 192,3,95,214" : "add x0,x0,#1";
    program += Function("branch_" + cc, prefix + "." + cc + " 1f\n" + fallthrough + "\n1: ret");
  }
  return program;
}

// Check the assembler's defaults independently of the decompiler's target profile.
void AssembleDefault(const string& stem, const string& arch, bool big, bool enabled) {
  floating_guest::Args args{"ccache", "aarch64-linux-gnu-gcc"};
  if (big) args.push_back("-mbig-endian");
  args.insert(args.end(), {"-Wa,-march=" + arch, "-c", stem + ".S", "-o", stem + ".o"});
  RunChecked(args, enabled ? 0 : 1);
}

void FeatureDefaults(const Tools& tools, bool big, const string& arch, unsigned index, const string& folder) {
  struct Feature {
    string name, body;
    unsigned first;
    string disabled_profile = "arm64";
  };
  // The version list starts with Armv8.0 through v8.9, then Armv9.0 through v9.7.
  const Feature features[]{
      {"dotprod", "sdot v0.4s,v1.16b,v2.4b[3]", 4, "arm64+i8mm"},
      {"jscvt", "fjcvtzs w0,d1", 3},
      {"fcma", "fcadd v0.2s,v1.2s,v2.2s,#90\nfcmla v0.4s,v1.4s,v2.s[1],#270", 3},
      {"rdm", "sqrdmlah v0.4h,v1.4h,v2.4h", 1},
      {"i8mm", "smmla v0.4s,v1.16b,v2.16b", arch.starts_with("armv9") ? 11u : 6u, "arm64+dotprod"},
      {"crc", "crc32b w0,w1,w0\ncrc32cx w0,w0,x1", 1},
      {"sb", "sb", 5},
      {"lse", "ldadd x0,x1,[x2]\ncasal x0,x1,[x2]\ncaspal x0,x1,x2,x3,[x4]", 1},
      {"lor", "ldlar x0,[x1]\nstllr x0,[x1]", 1},
      {"rcpc", "ldapr x0,[x1]", 3},
      {"rcpc2", "ldapur x0,[x1,#8]\nstlur x0,[x1,#8]", 4, "arm64+rcpc"},
      {"flagm", "cfinv\nrmif x0,#3,#7\nsetf8 w1\nsetf16 w0", 4, ""},
      {"flagm2", "axflag\nxaflag", 5, ""},
  };
  for (const auto& feature : features) {
    Write("flags.S", Function("flags", feature.body + "\nret"));
    AssembleDefault("flags", arch, big, index >= feature.first);
    if (index < feature.first) continue;
    const auto output = folder + "-" + feature.name;
    Single(tools, "flags.o", output, "arm64+" + feature.name);
    if (index == feature.first && !feature.disabled_profile.empty())
      Single(tools, "flags.o", output + "-off", feature.disabled_profile, "requires_" + feature.name);
  }
}

void ProductsAndConversions(const Tools& tools, bool big, const string& arch, unsigned index,
                            const string& folder, string& half_reference) {
  const bool v9 = arch.starts_with("armv9");
  const bool cssc = arch == "armv8.9-a" || (v9 && index >= 14);
  const auto count = Function("count_bits", "cnt x0,x1\nret");
  Write("count.S", count);
  AssembleDefault("count", arch, big, cssc);
  if (!cssc) Assemble("count", count, big, arch + "+cssc");
  Single(tools, "count.o", folder + "-off", "", "requires_cssc");
  const auto enabled = Single(tools, "count.o", folder + "-on", "arm64+cssc");
  const auto source = Source(folder + "-on", enabled);
  Require(source.find("u64 scalar_0(u64 input1)") != string::npos &&
              source.find("return popcount(input1);") != string::npos &&
              source.find("s.x0 = scalar_0(s.x1);") != string::npos, arch + ": " + source);

  const auto half = Function("half", "fmov h31,w0\nfmin h1,h31,h0\nfcmp h1,#0.0\nret");
  Write("half.S", half);
  AssembleDefault("half", arch, big, v9);
  if (!v9) Assemble("half", half, big, arch + "+fp16");
  Single(tools, "half.o", folder + "-half-off", "", "requires_fp16");
  const auto row = Single(tools, "half.o", folder + "-half-on", "arm64+fp16");
  const auto half_code = Source(folder + "-half-on", row);
  if (!index) half_reference = half_code;
  Require(half_code == half_reference, arch + ": half source differs");

  // Byte products are baseline SIMD. Doubleword products require PMULL.
  Assemble("byte_product", Function("byte_product", "pmul v0.8b,v1.8b,v2.8b\npmull2 v0.8h,v0.16b,v2.16b\nret"),
           big, arch);
  Single(tools, "byte_product.o", folder + "-byte-product", "");
  Assemble("long_product", Function("long_product", "pmull v0.1q,v1.1d,v2.1d\npmull2 v0.1q,v0.2d,v2.2d\nret"),
           big, arch + "+crypto");
  Single(tools, "long_product.o", folder + "-product-off", "arm64+crc", "requires_pmull");
  Single(tools, "long_product.o", folder + "-product-on", "arm64+pmull");

  const auto widen = Function("widen", "fmlal v0.4s,v1.4h,v2.4h\nfmlsl2 v0.2s,v1.2h,v2.h[7]\nret");
  Write("widen.S", widen);
  AssembleDefault("widen", arch, big, v9);
  if (!v9) Assemble("widen", widen, big, arch + (index >= 4 ? "+fp16" : "+fp16fml"));
  Single(tools, "widen.o", folder + "-widen-off", "arm64+fp16", "requires_fp16fml");
  Single(tools, "widen.o", folder + "-widen-on", "arm64+fp16fml");
}

std::vector<string> Profiles(const Tools& tools, bool big) {
  const auto mix = Function("mix", R"(add w0,w0,w1
    cbz w0, 1f
    eor w0,w0,#0xff
1:  ret)");
  const auto flags = Function("flag_probe",
      "adcs w0,w0,w1\nccmn x0,x1,#15,ne\nccmp w1,#31,#0,eq\nsbc x0,x0,x1\nldaxr x0,[x3]\n"
      "stlxr w2,x1,[x3]\ndmb ish\ndsb sy\nisb\nldxp x0,x1,[x3]\nstxp w2,x0,x1,[x3]\nclrex\nret");
  const auto indexed = Function("indexed_probe",
      "str x0,[x3,w2,uxtw #3]\nldrsh x1,[x3,w2,sxtw #1]\nldr w0,[x3,x2,lsl #2]\nldrb w2,[x3,x2,sxtx]\nret");
  std::vector<string> versions;
  for (unsigned major : {8u, 9u}) {
    const auto prefix = "armv" + to_string(major);
    versions.push_back(prefix + "-a");
    for (unsigned minor = 1; minor <= (major == 8 ? 9u : 7u); ++minor)
      versions.push_back(prefix + "." + to_string(minor) + "-a");
  }
  Assemble("regular", Branches("b"), big, versions.front());
  const auto branches = Sources("regular-out", Export(tools, "regular.o", "regular-out", 0));
  Require(branches.size() == 16, "expected 16 branch conditions");
  Write("consistent.S", Branches("bc"));
  Write("branch_ops.S", Function("branch_ops", "cbbge w0,w1,1f\ncbhhi w0,w1,1f\ncblt x0,#63,1f\n1: ret"));

  std::vector<string> reference;
  string half_reference;
  for (unsigned index = 0; index < versions.size(); ++index) {
    const auto& arch = versions[index];
    const auto number = to_string(index);
    const bool cmpbr = arch == "armv9.6-a" || arch == "armv9.7-a";
    AssembleDefault("branch_ops", arch, big, cmpbr);
    if (cmpbr) Single(tools, "branch_ops.o", "branch-ops-" + number, "arm64+cmpbr");
    const bool hbc = arch == "armv8.8-a" || arch == "armv8.9-a" || index >= 13;
    AssembleDefault("consistent", arch, big, hbc);
    if (hbc) {
      const auto off = Export(tools, "consistent.o", "hbc-off" + number, 3);
      Require(off.size() == 16, arch + ": " + off.dump());
      for (const auto& row : off) Require(row.at("refused") == "requires_hbc", arch + ": " + row.dump());
      const auto directory = "hbc-on" + number;
      const auto on = Export(tools, "consistent.o", directory, 0, "arm64+hbc");
      Require(Sources(directory, on) == branches, arch + ": consistent and regular branch sources differ");
    }
    Assemble("mix", mix + flags + indexed, big, arch);
    const auto folder = "obj" + number;
    const auto rows = Export(tools, "mix.o", folder, 0);
    Require(rows.size() == 3 && rows.at(0).at("offset") == 0 && rows.at(0).at("symbol") == "mix" &&
                rows.at(1).at("symbol") == "flag_probe" && rows.at(2).at("symbol") == "indexed_probe",
            arch + ": " + rows.dump());
    const auto current = Sources(folder, rows);
    if (!index) reference = current;
    Require(current == reference, arch + ": baseline sources differ");
    ProductsAndConversions(tools, big, arch, index, folder, half_reference);
    FeatureDefaults(tools, big, arch, index, folder);
  }
  return reference;
}

void LinkedExecution(const Tools& tools, bool big, const std::vector<string>& reference) {
  Assemble("start", R"(.text
.global _start
_start:
mov w0, #40
mov w1, #2
bl mix
mov x8, #93
svc #0
)", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "app", "start.o", "mix.o"});
  const auto info = Json::parse(RunChecked({tools.engine, "i", "--json", "app"}));
  Require(info.at("machine") == "arm64", info.dump());
  const auto rows = Export(tools, "app", "linked", 0);
  Require(rows.size() == 3 && rows.at(0).at("va") > 0, rows.dump());
  const auto linked = Sources("linked", rows);
  Require(linked == reference, "linked sources differ from object sources");

  constexpr int expected = 42 ^ 255;
  if (!big || cli_fixture::Available("qemu-aarch64_be"))
    RunChecked({floating_guest::Emulator(big), "app"}, expected);
  else
    std::cout << "missing qemu-aarch64_be, skipping only big-endian guest execution\n";

  const auto harness = R"(#include <initializer_list>
using u32 = unsigned;
struct RegisterState { unsigned long long x0,x1; };
)" + linked.at(0) + R"(
int main() {
  for (u32 x : {0u,1u,40u,0xffffffffu}) {
    for (u32 y : {0u,1u,2u,0xfffffffeu}) {
      RegisterState s{x,y};
      function_0(s);
      if (s.x0 != (x+y ? ((x+y)^255u) : 0u)) return 1;
    }
  }
  RegisterState s{40,2};
  function_0(s);
  return s.x0;
}
)";
  Write("check.cc", harness);
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "check.cc", "-o", "check.o"});
  RunChecked({tools.compiler, "check.o", "-o", "check"});
  RunChecked({"./check"}, expected);
}

void Refusals(const Tools& tools, bool big) {
  Assemble("bad", Function("indirect", "br x0") + Function("unresolved", "bl other\nret") +
                  Function("outside", "b .+8") + Function("future", ".inst 0xffffffff\nret"), big);
  const auto bad = Export(tools, "bad.o", "negative", 3);
  constexpr std::array reasons{"unproven_register_target", "unresolved_relocation",
                               "external_target", "unknown_encoding"};
  Require(bad.size() == reasons.size(), bad.dump());
  for (std::size_t i = 0; i < reasons.size(); ++i)
    Require(bad.at(i).at("refused") == reasons[i], bad.at(i).dump());
  for (const auto& file : fs::directory_iterator("negative"))
    Require(!file.path().filename().string().ends_with(".pseudo.c"), "unexpected " + file.path().string());

  auto second = Function("two", "sub x0,x0,#1\nret");
  second.replace(0, sizeof(".text\n") - 1, ".section .second,\"ax\"\n");
  Assemble("separate", Function("one", "add x0,x0,#1\nret") + second, big);
  const auto sections = Export(tools, "separate.o", "sections", 0);
  Require(sections.size() == 2 && sections.at(0).at("section") != sections.at(1).at("section") &&
              sections.at(0).at("offset") == 0 && sections.at(1).at("offset") == 0, sections.dump());

  Assemble("returns", Function("good", "cbz x0,1f\nret\n1: ret") +
                      Function("bad_link", "cbz x0,1f\nret\n1: ret x1") +
                      Function("bad_alias", "cbz x0,1f\nret\n1: mov w19,w1\nret") +
                      Function("unreachable", "b 1f\nmov x30,x1\n1: ret") +
                      Function("stack", "add sp,sp,#16\nret"), big);
  const auto rows = Export(tools, "returns.o", "returns_output", 3);
  auto refused = Json::array();
  auto offsets = Json::array();
  for (const auto& row : rows) {
    refused.push_back(row.value("refused", Json(nullptr)));
    if (row.contains("refused")) offsets.push_back(row.at("byte_offset"));
  }
  Require(refused == Json::array({nullptr, "nonstandard_return", "preserved_register_modified", nullptr,
                                  "stack_above_entry"}) && offsets == Json::array({8, 8, 0}) &&
              rows.at(0).at("instructions") == 3 && rows.at(3).at("instructions") == 2, rows.dump());
}

void InvalidRelocations(const Tools& tools, bool big) {
  Assemble("fixups", Function("adjacent", "bl external") + Function("after", "ret"), big);
  const auto rows = Export(tools, "fixups.o", "adjacent", 3);
  Require(rows.size() == 2 && rows.at(0).at("refused") == "unresolved_relocation" &&
              rows.at(1).contains("source"), rows.dump());

  const auto data = Read("fixups.o");
  const auto field = [&](std::size_t offset, unsigned width) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) {
      const auto byte = static_cast<unsigned char>(data.at(offset + (big ? i : width - 1 - i)));
      value = (value << 8) | byte;
    }
    return value;
  };
  auto relocation = field(40, 8);
  const auto end = relocation + 64 * field(60, 2);
  while (relocation < end && field(relocation + 4, 4) != 4) relocation += 64;
  Require(relocation < end, "fixups.o: missing SHT_RELA");
  const auto where = field(relocation + 24, 8);
  // The symbol index is the high half of ELF64 r_info in either byte order.
  const auto corrupt = [&](std::size_t at, std::size_t width, const string& key) {
    auto altered = data;
    altered.replace(at, width, width, '\xff');
    Write("invalid.o", altered);
    const auto error = Json::parse(RunChecked({tools.engine, "i", "--json", "invalid.o"}, 1));
    Require(error.at("error") == key, "expected " + key + ", got " + error.dump());
  };
  corrupt(relocation + 40, 4, "relocation_link");
  corrupt(where + (big ? 8 : 12), 4, "relocation_symbol");
  corrupt(where, 8, "relocation_target");
}

void InvalidHeaders(const Tools& tools, bool big) {
  struct Mutation {
    std::size_t offset, width;
    unsigned value;
  };
  // Preserve the same invalid field values when the low byte moves to the end.
  constexpr Mutation changes[]{
      {4, 1, 1}, {5, 1, 3}, {6, 1, 2}, {7, 1, 9}, {8, 1, 1}, {16, 2, 4},
      {20, 4, 2}, {48, 4, 1}, {18, 2, 0x3e}, {40, 8, 0xff}, {54, 2, 8}, {58, 2, 16},
  };
  const auto original = Read("app");
  for (const auto& change : changes) {
    auto mutated = original;
    if (change.width == 8)
      mutated.replace(change.offset, change.width, change.width, '\xff');
    else
      mutated.at(change.offset + (big ? change.width - 1 : 0)) = static_cast<char>(change.value);
    Write("broken", mutated);
    const auto error = Json::parse(RunChecked({tools.engine, "i", "broken", "--json"}, 1));
    Require(error.contains("error"), "header offset " + to_string(change.offset) + ": " + error.dump());
  }
}

void Check(const Tools& tools, bool big) {
  cli_fixture::Workspace workspace;
  PreservedRegisters(tools, big);
  EqualRegisterInputs(tools, big);
  const auto reference = Profiles(tools, big);
  LinkedExecution(tools, big, reference);
  Refusals(tools, big);
  InvalidRelocations(tools, big);
  InvalidHeaders(tools, big);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_elf_frontend_cli_test abcd host_cxx");
  const fs::path compiler = argv[2];
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(), {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           "qemu-aarch64", tools.compiler.c_str(), tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  for (bool big : {false, true}) Check(tools, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

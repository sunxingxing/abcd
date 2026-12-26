// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;
using std::to_string;
using Args = std::vector<string>;

constexpr std::array<unsigned, 16> kLengths{
    128, 256, 384, 512, 640, 768, 896, 1024, 1152, 1280, 1408, 1536, 1664, 1792, 1920, 2048};

enum class Base { kZero, kX0, kX1, kStack };
struct Probe {
  string symbol, instruction;
  std::uint32_t word;
  unsigned width, pattern;
  int scale;
  Base base = Base::kZero;
};

std::vector<Probe> Probes() {
  std::vector<Probe> probes;
  auto patterned = [&](unsigned size, const string& operation, std::uint32_t opcode, int direction) {
    const string suffix(1, "bhwd"[size]);
    const bool count = operation == "cnt";
    const string prefix = count ? "length_" : "lane_" + operation + "_";
    for (unsigned pattern = 0; pattern < 32; ++pattern) {
      for (int scale = 1; scale <= 16; ++scale) {
        const auto word = opcode | (size << 22) | (static_cast<unsigned>(scale - 1) << 16) | (pattern << 5);
        const auto name = prefix + suffix + "_" + to_string(pattern) + "_" + to_string(scale);
        const auto instruction = operation + suffix + (count ? " x0, #" : " x0,#") + to_string(pattern) +
                                 (count ? ", mul #" : ",mul #") + to_string(scale);
        probes.push_back({name, instruction, word, 8u << size, pattern, direction * scale,
                          count ? Base::kZero : Base::kX0});
      }
    }
  };
  for (unsigned size = 0; size < 4; ++size) patterned(size, "cnt", 0x0420e000, 1);
  probes.push_back({"length_discard", "cntb xzr", 0x0420e3ff, 8, 31, 1});
  auto immediate = [](int scale) { return (static_cast<unsigned>(scale) & 63u) << 5; };
  for (int scale = -32; scale < 32; ++scale) {
    probes.push_back({"length_bytes_" + to_string(scale + 32), "rdvl x0, #" + to_string(scale),
                      0x04bf5000u | immediate(scale), 8, 31, scale});
  }
  probes.push_back({"length_bytes_discard", "rdvl xzr, #0", 0x04bf501f, 8, 31, 0});

  struct Address {
    unsigned reg;
    const char* name;
    Base base;
  };
  constexpr Address bases[]{{0, "x0", Base::kX0}, {1, "x1", Base::kX1}, {31, "sp", Base::kStack}};
  for (const string family : {"addvl", "addpl"}) {
    const bool vector = family == "addvl";
    const auto opcode = vector ? 0x04205000u : 0x04605000u;
    for (const auto& [reg, name, base] : bases) {
      for (int scale = -32; scale < 32; ++scale) {
        probes.push_back({"address_" + family + "_" + to_string(reg) + "_" + to_string(scale + 32),
                          family + " x0," + name + ",#" + to_string(scale),
                          opcode | (reg << 16) | immediate(scale), vector ? 8u : 64u, 31, scale, base});
      }
    }
  }
  for (unsigned size = 0; size < 4; ++size) {
    patterned(size, "inc", 0x0430e000, 1);
    patterned(size, "dec", 0x0430e400, -1);
  }
  probes.push_back({"lane_inc_discard", "incb xzr", 0x0430e3ff, 8, 31, 1});
  probes.push_back({"lane_dec_discard", "decd xzr", 0x04f0e7ff, 64, 31, -1});
  Require(probes.size() == 6596, "incomplete SVE length matrix");
  return probes;
}

// Independent of the runtime helper used by the exported source.
std::uint64_t Expected(const Probe& probe, unsigned bits, std::uint64_t stack) {
  if ((probe.word & 31u) == 31u) return 7;  // XZR discards the result.
  constexpr unsigned exact[]{0, 1, 2, 3, 4, 5, 6, 7, 8, 16, 32, 64, 128, 256};
  const unsigned lanes = bits / probe.width;
  unsigned count = 0;
  if (probe.pattern == 0) {
    count = 1;
    while (count * 2 <= lanes) count *= 2;
  } else if (probe.pattern < 14) {
    if (exact[probe.pattern] <= lanes) count = exact[probe.pattern];
  } else if (probe.pattern == 29 || probe.pattern == 30) {
    const unsigned unit = probe.pattern == 29 ? 4 : 3;
    count = (lanes / unit) * unit;
  } else if (probe.pattern == 31) {
    count = lanes;
  }
  std::uint64_t base = 0;
  switch (probe.base) {
    case Base::kZero: break;
    case Base::kX0: base = 7; break;
    case Base::kX1: base = ~std::uint64_t{15}; break;
    case Base::kStack: base = stack; break;
  }
  return base + static_cast<std::uint64_t>(static_cast<std::int64_t>(count) * probe.scale);
}

string Function(const string& name, const string& body) {
  return ".text\n.global " + name + "\n.type " + name + ", %function\n" + name + ":\n" + body +
         "\n.size " + name + ", .-" + name + "\n";
}

void Assemble(const string& name, const string& source, bool big) {
  std::ofstream file(name + ".S", std::ios::binary);
  file << source;
  file.close();
  Require(file.good(), "write " + name + ".S");
  Args command{"ccache", "aarch64-linux-gnu-gcc"};
  if (big) command.push_back("-mbig-endian");
  command.insert(command.end(), {"-Wa,-march=armv8.2-a+sve", "-c", name + ".S", "-o", name + ".o"});
  RunChecked(command);
}

std::uint64_t Word(const string& bytes, std::size_t offset, unsigned size, bool big) {
  std::uint64_t value = 0;
  for (unsigned i = 0; i < size; ++i) {
    const auto byte = static_cast<unsigned char>(bytes.at(offset + (big ? i : size - 1 - i)));
    value = (value << 8) | byte;
  }
  return value;
}

void CheckEncoding(const std::vector<Probe>& probes, bool big) {
  string source;
  for (const auto& probe : probes) source += Function(probe.symbol, probe.instruction + "\nret");
  Assemble("sve", source, big);
  RunChecked({"aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", "sve.o", "sve.bin"});
  const auto bytes = Read("sve.bin");
  Require(bytes.size() == probes.size() * 8, "unexpected instruction pair count");
  // ARM64 instruction words are little endian in both data orders.
  for (std::size_t i = 0; i < probes.size(); ++i) {
    Require(Word(bytes, i * 8, 4, false) == probes[i].word && Word(bytes, i * 8 + 4, 4, false) == 0xd65f03c0,
            "assembler mismatch: " + probes[i].instruction);
  }
}

Json Export(const string& engine, const string& object, const string& output, int status, bool sve) {
  Args command{engine, "d", "--json", object, "-o", output, "--require-complete"};
  if (sve) command.insert(command.end(), {"--target-profile", "arm64+sve"});
  const auto report = Json::parse(RunChecked(command, status));
  auto manifest = Json::parse(Read(fs::path(output) / "manifest.json"));
  auto& entries = manifest.at("entries");
  const auto written = std::count_if(entries.begin(), entries.end(), [](const Json& row) {
    return row.contains("source");
  });
  Require(entries.is_array() && report.at("written") == written, report.dump());
  return std::move(entries);
}

void CheckRefusals(const string& engine, bool big, const string& order) {
  struct Refusal {
    const char* body;
    const char* reason;
  };
  constexpr Refusal cases[]{
      {"adr x8, 1f\ncntb x8\nbr x8\n1: ret", "unproven_register_target"},
      {"cntb x19\nret", "preserved_register_modified"},
      {"adr x8, 1f\naddvl x8,x8,#1\nbr x8\n1: ret", "unproven_register_target"},
      {"addpl x19,x1,#1\nret", "preserved_register_modified"},
      {"addvl sp,sp,#-1\naddvl sp,sp,#1\nret", "unproven_scalable_stack"},
      {"addpl sp,sp,#0\nret", "unproven_scalable_stack"}};
  string program;
  std::map<string, string> expected, actual;
  for (const auto& test : cases) {
    const auto symbol = "proof_" + to_string(expected.size());
    expected.emplace(symbol, test.reason);
    program += Function(symbol, test.body);
  }
  Assemble("proof", program, big);
  const auto proofs = Export(engine, "proof.o", "refused-" + order, 3, true);
  for (const auto& row : proofs) actual.emplace(row.at("symbol").get<string>(), row.at("refused").get<string>());
  Require(proofs.size() == expected.size() && actual == expected, proofs.dump());
}

void CompileHost(const string& compiler, const string& include, const string& directory, const Json& rows) {
  std::ofstream out("sve.cc", std::ios::binary);
  out << R"cpp(
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/scalable_vector_length.h"
using u64 = unsigned long long;
static_assert(sizeof(u64) == 8);
struct RegisterState {
  u64 x0 = 7, x1 = ~15ull, sp = 0;
  unsigned vl, reads = 0;
  bool fault = false;
  unsigned sve_vector_bits() {
    if (++reads != 1) std::abort();
    if (fault) throw 42;
    return vl;
  }
};
)cpp";
  for (const auto& row : rows) out << Read(fs::path(directory) / row.at("source").get<string>()) << '\n';
  out << "using Test = void(*)(RegisterState&);\nconst Test cases[] = {\n";
  for (const auto& row : rows) out << row.at("id").get<string>() << ",\n";
  out << R"cpp(};
int main(int argc, char** argv) {
  if (argc != 3) return 2;
  const auto bits = static_cast<unsigned>(std::atoi(argv[1]));
  const auto stack = std::strtoull(argv[2], nullptr, 10);
  for (auto run : cases) {
    RegisterState normal{.sp = stack, .vl = bits};
    run(normal);
    if (normal.reads != 1 || normal.sp != stack || normal.x1 != ~15ull ||
        std::fwrite(&normal.x0, sizeof(normal.x0), 1, stdout) != 1) std::abort();
    RegisterState fault{.sp = stack, .vl = bits, .fault = true};
    try {
      run(fault);
      std::abort();
    } catch (int error) {
      if (error != 42 || fault.x0 != 7 || fault.x1 != ~15ull ||
          fault.sp != stack || fault.reads != 1) std::abort();
    }
  }
}
)cpp";
  out.close();
  Require(out.good(), "write sve.cc");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "sve.cc", "-o", "host.o"});
  RunChecked({compiler, "host.o", "-o", "host"});
}

void LinkGuest(const std::vector<Probe>& probes, bool big) {
  const auto size = to_string(8 * (2 + probes.size()));
  string body = ".text\n.global _start\n_start:\nadr x19,buffer\nrdvl x0,#1\nstr x0,[x19],#8\n"
                "mov x0,sp\nstr x0,[x19],#8\n";
  for (const auto& probe : probes) {
    body += "mov x0,#7\nmov x1,#-16\nbl " + probe.symbol + "\nstr x0,[x19],#8\n";
  }
  body += "adr x1,buffer\nmov x0,#1\nmov x2,#" + size +
          "\nmov x8,#64\nsvc #0\nmov x0,#0\nmov x8,#93\nsvc #0\n.bss\n.balign 8\nbuffer: .skip " + size + "\n";
  Assemble("driver", body, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "guest", "driver.o", "sve.o"});
}

void Compare(const std::vector<Probe>& probes, const string& emulator, unsigned bits, bool big) {
  const auto cpu = "max,sve-default-vector-length=" + to_string(bits / 8);
  const auto guest = RunChecked({emulator, "-cpu", cpu, "guest"});
  Require(guest.size() == 8 * (2 + probes.size()), emulator + " result size: " + cpu);
  const auto bytes = Word(guest, 0, 8, big);
  Require(bytes == bits / 8, emulator + " " + cpu + " returned vector bytes " + to_string(bytes));
  const auto stack = Word(guest, 8, 8, big);
  const auto host = RunChecked({"./host", to_string(bits), to_string(stack)});
  Require(host.size() == 8 * probes.size(), "host result size: " + cpu);
  for (std::size_t i = 0; i < probes.size(); ++i) {
    const auto original = Word(guest, (i + 2) * 8, 8, big);
    const auto emitted = Word(host, i * 8, 8, std::endian::native == std::endian::big);
    const auto expected = Expected(probes[i], bits, stack);
    if (original != expected || emitted != expected) {
      throw std::runtime_error(emulator + " " + cpu + " " + probes[i].symbol + " (" + probes[i].instruction +
                               ") guest=" + to_string(original) + " host=" + to_string(emitted) +
                               " expected=" + to_string(expected));
    }
  }
}

void WriteEvidence(const fs::path& directory, const string& order, const string& emulator,
                   const std::vector<Probe>& probes) {
  const auto version = RunChecked({emulator, "--version"});
  const Json runtime{{"environment", "linux-user"}, {"version", version.substr(0, version.find_first_of("\r\n"))},
                     {"cpus", Json::array({"max"})}, {"vector_bits", kLengths}};
  Json cases = Json::array();
  for (const auto& probe : probes) {
    cases.push_back({{"word", probe.word}, {"probe", probe.symbol}, {"executions", kLengths.size()},
                     {"byte_order", order}, {"oracle", "qemu"}, {"disabled", "requires_sve"}, {"runtime", runtime}});
  }
  const auto data = cases.dump();
  const auto path = directory / ("sve_count." + order + ".json");
  auto* output = std::fopen(path.c_str(), "wbx");
  Require(output != nullptr, "cannot exclusively create " + path.string());
  const auto written = std::fwrite(data.data(), 1, data.size(), output);
  const auto status = std::fclose(output);
  if (written != data.size() || status != 0) {
    fs::remove(path);
    throw std::runtime_error("write " + path.string());
  }
}

struct Suite {
  string engine, compiler, include;
  fs::path evidence;

  void Check(const std::vector<Probe>& probes, bool big) const {
    const string order = big ? "be" : "le";
    CheckEncoding(probes, big);
    {
      const auto disabled = Export(engine, "sve.o", "off-" + order, 3, false);
      Require(disabled.size() == probes.size(), "disabled probe count " + order);
      for (const auto& row : disabled) {
        if (row.at("refused") != "requires_sve") throw std::runtime_error(row.dump());
      }
    }
    const auto directory = "on-" + order;
    const auto rows = Export(engine, "sve.o", directory, 0, true);
    Require(rows.size() == probes.size(), "enabled probe count " + order);
    for (std::size_t i = 0; i < probes.size(); ++i) {
      const auto& row = rows.at(i);
      if (row.at("symbol") != probes[i].symbol || row.contains("scalar_projection")) {
        throw std::runtime_error("expected " + probes[i].symbol + ", got " + row.dump());
      }
    }
    CheckRefusals(engine, big, order);
    CompileHost(compiler, include, directory, rows);
    LinkGuest(probes, big);
    const string emulator = big ? "qemu-aarch64_be" : "qemu-aarch64";
    for (unsigned bits : kLengths) Compare(probes, emulator, bits, big);
    if (!evidence.empty()) WriteEvidence(evidence, order, emulator, probes);
    std::cout << order << ' ' << probes.size() << " length queries at vector sizes (";
    for (unsigned bits : kLengths) std::cout << (bits == kLengths.front() ? "" : ", ") << bits;
    std::cout << ")\n" << std::flush;
  }
};
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: native_sve_length_test abc_structure host_cxx include_dir");
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           "aarch64-linux-gnu-objcopy", "qemu-aarch64", "qemu-aarch64_be"}) {
    if (!cli_fixture::Available(tool)) {
      std::cout << "missing: " << tool << '\n';
      return 77;
    }
  }
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  const fs::path compiler = argv[2];
  const Suite suite{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(),
                    fs::absolute(argv[3]).string(),
                    evidence ? fs::absolute(*evidence ? evidence : ".") : fs::path{}};
  cli_fixture::Workspace workspace;
  const auto probes = Probes();
  for (bool big : {false, true}) suite.Check(probes, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_guest.h"

#include <bit>
#include <sstream>
#include <stdexcept>

namespace {
using namespace sve_predicate_guest;

struct Probe {
  string name, instruction;
  std::uint32_t word;
  unsigned reg, width, pattern;
  bool write_flags;
};

std::vector<Probe> Probes() {
  std::vector<Probe> probes;
  probes.reserve(2 * 4 * 32 * 16 + 16);
  for (bool flags : {false, true}) {
    const string mnemonic = flags ? "ptrues" : "ptrue";
    const auto opcode = flags ? 0x2519e000u : 0x2518e000u;
    for (unsigned size = 0; size < 4; ++size) {
      const char suffix = "bhsd"[size];
      for (unsigned pattern = 0; pattern < 32; ++pattern) {
        for (unsigned reg = 0; reg < 16; ++reg) {
          const auto word = opcode | (size << 22) | (pattern << 5) | reg;
          probes.push_back({mnemonic + "_" + suffix + "_" + to_string(pattern) + "_" + to_string(reg),
                            mnemonic + " p" + to_string(reg) + "." + suffix + ",#" + to_string(pattern),
                            word, reg, 8u << size, pattern, flags});
        }
      }
    }
  }
  for (unsigned reg = 0; reg < 16; ++reg)
    probes.push_back({"pfalse_" + to_string(reg), "pfalse p" + to_string(reg) + ".b",
                      0x2518e400u | reg, reg, 0, 0, false});
  Require(probes.size() == 4112, "predicate initializer inventory");
  return probes;
}

// Derive active lanes directly from the assembly operands. Fixed counts
// greater than the available lane count produce an empty predicate.
unsigned ActiveLanes(unsigned bits, const Probe& probe) {
  if (!probe.width) return 0;
  const auto lanes = bits / probe.width;
  const auto pattern = probe.pattern;
  if (pattern == 0) return std::bit_floor(lanes);
  if (pattern <= 13) {
    const auto exact = pattern <= 8 ? pattern : 1u << (pattern - 5);
    return exact <= lanes ? exact : 0;
  }
  if (pattern == 29) return lanes - lanes % 4;
  if (pattern == 30) return lanes - lanes % 3;
  return pattern == 31 ? lanes : 0;
}

string Expected(unsigned bits, const Probe& probe) {
  const auto count = ActiveLanes(bits, probe);
  string result(bits / 64, '\0');
  for (unsigned lane = 0; lane < count; ++lane) {
    const auto bit = lane * (probe.width / 8);
    result[bit / 8] = static_cast<char>(static_cast<unsigned char>(result[bit / 8]) | (1u << (bit % 8)));
  }
  // PTRUES tests the result against itself. Empty sets Z and C, nonempty
  // sets N. PTRUE and PFALSE must preserve the input NZCV nibble.
  result += static_cast<char>(probe.write_flags ? (count ? 8u : 6u) : probe.reg);
  result += '\0';
  return result;
}

void Proofs(const Target& target) {
  auto guarded = [](const string& operation) {
    return "str x30,[sp,#-16]!\nadr x8,.Lleaf\ncmp xzr,xzr\n" + operation +
           " p0.s,vl64\ncsel x8,x8,x0,eq\nblr x8\nldr x30,[sp],#16\nret";
  };
  // Predicate writes must not kill a same-numbered integer or vector target.
  const auto code = Function("gpr_target", "adr x8,1f\nptrue p8.b\nbr x8\n1: ret") +
                    Function("leaf", ".Lleaf: ret") +
                    Function("vector_target", "str x30,[sp,#-16]!\nadr x8,.Lleaf\nfmov d0,x8\n"
                                              "pfalse p0.b\nfmov x9,d0\nblr x9\nldr x30,[sp],#16\nret") +
                    Function("keep_flags", guarded("ptrue")) +
                    Function("replace_flags", guarded("ptrues"));
  Assemble("proof", code, target.big);
  // The vector transfer proof needs the final linked virtual address.
  RunChecked({"aarch64-linux-gnu-ld", target.big ? "-EB" : "-EL", "-static", "-e", "gpr_target",
              "-o", "proof", "proof.o"});
  const auto rows = Export(target.tools, "proof", "proof-" + target.order, 3, true);
  std::map<string, string> expected{{"gpr_target", ""}, {"leaf", ""}, {"vector_target", ""},
                                    {"keep_flags", ""}, {"replace_flags", "unproven_register_target"}};
  for (const auto& row : rows) {
    const auto name = row.at("symbol").get<string>();
    Require(expected.contains(name), row.dump());
    const auto& reason = expected.at(name);
    Require(row.contains("source") == reason.empty() &&
            (reason.empty() ? !row.contains("refused") : row.at("refused") == reason), row.dump());
    expected.erase(name);
  }
  Require(expected.empty(), "missing proof cases: " + rows.dump());
}

constexpr auto host_state = R"cpp(
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include "abcd/arm64/scalable_predicate.h"

struct RegisterState {
  unsigned vl;
  bool fault = false;
  unsigned reads = 0;
  unsigned written = 16;
  bool n, z, c, v;
  std::array<std::array<std::uint8_t, 32>, 16> predicates;

  RegisterState(unsigned bits, unsigned flags)
      : vl(bits), n(flags & 8), z(flags & 4), c(flags & 2), v(flags & 1) {
    for (auto& p : predicates) p.fill(0xa5);
  }
  unsigned Flags() const { return n * 8 + z * 4 + c * 2 + v; }
  unsigned sve_vector_bits() {
    if (++reads != 1 || written != 16) std::abort();
    if (fault) throw 42;
    return vl;
  }
  void write_sve_predicate(unsigned reg, const abcd::arm64::ScalablePredicate& value) {
    if (reg >= predicates.size() || written != 16 || reads != 1 || fault) std::abort();
    const auto bytes = value.Bytes();
    if (bytes.size() != vl / 64) std::abort();
    written = reg;
    std::copy(bytes.begin(), bytes.end(), predicates[reg].begin());
  }
  void CheckOtherRegisters(unsigned reg) const {
    for (unsigned i = 0; i < predicates.size(); ++i)
      if (i != reg && !std::ranges::all_of(predicates[i], [](auto b) { return b == 0xa5; }))
        std::abort();
  }
};
)cpp";

constexpr auto host_checks = R"cpp(
int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const unsigned bits = std::atoi(argv[1]);
  for (auto [run, reg] : probes) {
    RegisterState normal(bits, reg);
    run(normal);
    normal.CheckOtherRegisters(reg);
    if (normal.written != reg || normal.reads != 1 ||
        std::fwrite(normal.predicates[reg].data(), bits / 64, 1, stdout) != 1 ||
        std::fputc(normal.Flags(), stdout) == EOF || std::fputc(0, stdout) == EOF)
      std::abort();
    RegisterState fault(bits, reg);
    fault.fault = true;
    try { run(fault); std::abort(); }
    catch (int error) {
      fault.CheckOtherRegisters(16);
      if (error != 42 || fault.written != 16 || fault.reads != 1 || fault.Flags() != reg)
        std::abort();
    }
  }
}
)cpp";

string Host(const Target& target, const Json& rows, const std::vector<Probe>& probes) {
  std::ostringstream code;
  code << host_state;
  for (const auto& row : rows) code << target.Source(row) << '\n';
  code << "struct Probe { void (*run)(RegisterState&); unsigned reg; };\nconst Probe probes[] = {\n";
  for (std::size_t i = 0; i < probes.size(); ++i)
    code << '{' << rows.at(i).at("id").get<string>() << ',' << probes[i].reg << "},\n";
  code << "};\n" << host_checks;
  return code.str();
}

string Guest(const std::vector<Probe>& probes) {
  std::ostringstream code;
  code << ".text\n.global _start\n_start:\nadr x19,buffer\nadr x20,initial\nrdvl x0,#1\nstr x0,[x19],#8\n";
  for (const auto& p : probes) {
    // Keep each STR P aligned by reserving a padding byte after NZCV.
    code << "ldr p" << p.reg << ",[x20]\nmov x21,#" << (p.reg << 28) << "\nmsr nzcv,x21\nbl " << p.name
         << "\nmrs x3,nzcv\nlsr x3,x3,#28\nstr p" << p.reg << ",[x19]\naddpl x19,x19,#1\nstrb w3,[x19],#2\n";
  }
  code << "adr x1,buffer\nsub x2,x19,x1\n1: mov x0,#1\nmov x8,#64\nsvc #0\ncmp x0,#0\nb.le failed\n"
          "add x1,x1,x0\nsubs x2,x2,x0\nb.ne 1b\nmov x0,#0\nb exit\nfailed: mov x0,#1\nexit: mov x8,#93\n"
          "svc #0\n.section .rodata\ninitial: .fill 32,1,0xa5\n.bss\n.balign 8\nbuffer: .skip "
       << 8 + probes.size() * (lengths.back() / 64 + 2) << '\n';
  return code.str();
}

void Check(const Target& target) {
  const auto probes = Probes();
  const auto rows = target.Recover("predicates", probes);
  Proofs(target);
  target.Compile(Host(target, rows, probes), Guest(probes), "predicates.o");
  target.Execute([&](const string& cpu, unsigned bits, string_view guest, string_view host) {
    const auto stride = bits / 64 + 2;
    Require(guest.size() == probes.size() * stride && host.size() == guest.size(),
            target.order + " " + cpu + ": predicate record length mismatch");
    for (std::size_t i = 0; i < probes.size(); ++i) {
      const auto actual = guest.substr(i * stride, stride);
      const auto recovered = host.substr(i * stride, stride);
      const auto expected = Expected(bits, probes[i]);
      if (actual != expected || recovered != expected)
        throw std::runtime_error(target.order + " " + cpu + " " + probes[i].instruction +
                                 " guest=" + Hex(actual) + " host=" + Hex(recovered) + " expected=" + Hex(expected));
    }
  });
  target.Evidence("sve_predicate", probes);
  std::cout << target.order << ' ' << probes.size() << " predicate initializers per CPU/length";
  for (const auto& model : models) std::cout << ' ' << model.name << '=' << Json(model.bits).dump();
  std::cout << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: native_sve_predicate_test abcd host_cxx include_dir");
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

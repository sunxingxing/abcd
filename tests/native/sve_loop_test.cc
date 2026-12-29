// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_guest.h"

#include <sstream>

namespace {
using namespace sve_predicate_guest;

struct Program {
  const char* name;
  const char* instructions;
  unsigned arguments, predicate;
};

constexpr Program programs[] = {
    {"advance", "1: whilelo p0.s,x0,x1\nb.none 2f\nincw x0\nb 1b\n2: ret", 2, 0},
    {"count", "whilelo p5.s,x0,x1\ncntp x0,p5,p5.s\nret", 2, 5},
    {"computed", "add x2,x0,#4\nwhilelt p2.s,x2,x1\nadd x0,x2,#1\nret", 2, 2},
    {"choose", "whilelo p0.b,x0,x1\ncsel x0,x0,x1,mi\nret", 2, 0},
    {"chunks", "mov x2,#0\n1: whilelo p0.s,x2,x0\nincw x2\nb.mi 1b\nmov x0,x2\nret", 1, 0},
    {"joined", "whilelo p0.s,x0,x1\nb.none 1f\ncntp x0,p0,p0.s\nb 2f\n1: cntw x0\n2: ret", 2, 0},
    {"publish", "incw x0\nwhilelo p0.s,x0,x1\nret", 2, 0}};

struct Input { unsigned start, end; };
constexpr Input inputs[] = {{0, 0}, {0, 1}, {1, 0}, {1, 4}, {2, 7}, {3, 67}, {128, 128}, {65, 257}};

string Host(const Target& target, const Json& rows) {
  std::ostringstream code;
  code << R"cpp(
#include "abcd/arm64/scalable_predicate.h"
#include <cstdio>
#include <cstdlib>
using u64 = std::uint64_t;
struct RegisterState {
  u64 x0, x1, x2 = 0;
  unsigned vl, fault = 0, reads = 0, writes = 0, reg = 16;
  bool n = false, z = false, c = false, v = true;
  std::array<std::uint8_t, 32> predicate{};
  unsigned sve_vector_bits() {
    if (++reads == fault) throw 42;
    return vl;
  }
  void write_sve_predicate(unsigned id, const abcd::arm64::ScalablePredicate& p) {
    ++writes;
    reg = id;
    if (p.Bytes().size() != vl / 64) std::abort();
    std::ranges::copy(p.Bytes(), predicate.begin());
  }
  std::span<const std::uint8_t> read_sve_predicate(unsigned id, unsigned bits) const {
    if (id != reg || bits != vl) std::abort();
    return {predicate.data(), vl / 64};
  }
};
)cpp";
  for (const auto& row : rows) code << target.Source(row) << '\n';
  code << "struct Probe { void (*run)(RegisterState&); unsigned reg; };\nconst Probe probes[] = {\n";
  for (std::size_t i = 0; i < rows.size(); ++i)
    code << '{' << rows[i].at("id").get<string>() << ',' << programs[i].predicate << "},\n";
  code << "};\nconst unsigned inputs[][2] = {\n";
  for (auto [a, b] : inputs) code << '{' << a << ',' << b << "},\n";
  code << R"cpp(};
int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const unsigned bits = std::atoi(argv[1]);
  // Fault on WHILE, the length increment, or the next trip's WHILE.
  for (unsigned fault : {1u, 2u, 3u}) {
    RegisterState s{1, 257, 0, bits, fault};
    try { probes[0].run(s); std::abort(); }
    catch (int error) {
      if (error != 42 || s.reads != fault || s.writes != (fault != 1) ||
          s.x0 != 1 + (fault == 3 ? bits / 32 : 0) || s.x1 != 257 ||
          s.n != (fault != 1) || s.z || s.c || s.v != (fault == 1)) std::abort();
    }
  }
  // A fault after a completed definition must see its published value,
  // even though the function never reaches the normal return adapter.
  RegisterState published{7, 257, 0, bits, 2};
  try { probes[std::size(probes) - 1].run(published); std::abort(); }
  catch (int error) {
    if (error != 42 || published.reads != 2 || published.writes ||
        published.x0 != 7 + bits / 32 || !published.v) std::abort();
  }
  for (auto [run, reg] : probes) {
    for (auto [a, b] : inputs) {
      RegisterState s{a, b, 0, bits};
      run(s);
      if (s.reg != reg || s.x1 != b || s.x0 > 65535) std::abort();
      std::putchar(s.x0 & 255);
      std::putchar(s.x0 >> 8);
      std::putchar(s.n * 8 + s.z * 4 + s.c * 2 + s.v);
      std::putchar(0);
      if (std::fwrite(s.predicate.data(), bits / 64, 1, stdout) != 1) std::abort();
    }
  }
}
)cpp";
  return code.str();
}

string Guest() {
  std::ostringstream code;
  code << ".text\n.global _start\n_start:\nadr x19,buffer\nrdvl x0,#1\nstr x0,[x19],#8\n";
  for (const auto& p : programs) {
    for (auto [a, b] : inputs)
      code << "mov x0,#" << a << "\nmov x1,#" << b << "\nbl " << p.name
           << "\nmrs x3,nzcv\nlsr x3,x3,#28\nstrb w0,[x19],#1\nlsr x0,x0,#8\n"
              "strb w0,[x19],#1\nstrb w3,[x19],#2\nstr p" << p.predicate << ",[x19]\naddpl x19,x19,#1\n";
  }
  code << "adr x1,buffer\nsub x2,x19,x1\nmov x0,#1\nmov x8,#64\nsvc #0\ncmp x0,x2\n"
          "cset w0,ne\nmov x8,#93\nsvc #0\n.bss\n.balign 8\nbuffer: .skip "
       << 8 + std::size(programs) * std::size(inputs) * (lengths.back() / 64 + 4) << '\n';
  return code.str();
}

void Check(const Target& target) {
  string source;
  for (const auto& p : programs) source += Function(p.name, p.instructions);
  Assemble("loops", source, target.big);
  const auto rows = Export(target.tools, "loops.o", "on-" + target.order, 0, true);
  Require(rows.size() == std::size(programs), rows.dump());
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows[i];
    Require(row.at("symbol") == programs[i].name && row.contains("stateful_interface"), row.dump());
    const auto& signature = row.at("stateful_interface");
    const auto& args = signature.at("inputs");
    Require(args.size() == programs[i].arguments && signature.at("result_bits") == 64 &&
            signature.at("result_register") == 0, signature.dump());
    for (std::size_t j = 0; j < args.size(); ++j)
      Require(args[j].at("register") == j && args[j].at("bits") == 64 &&
              args[j].at("aliases_state_slot") == (i == 0 && j == 0), signature.dump());
  }
  target.Compile(Host(target, rows), Guest(), "loops.o");
  target.Execute([&](const string& cpu, unsigned bits, string_view guest, string_view host) {
    const auto stride = bits / 64 + 4;
    Require(guest.size() == std::size(programs) * std::size(inputs) * stride && guest.size() == host.size(),
            "unexpected output size");
    for (std::size_t i = 0; i < guest.size() / stride; ++i) {
      const auto a = guest.substr(i * stride, stride), b = host.substr(i * stride, stride);
      if (a != b)
        throw std::runtime_error(target.order + " " + cpu + " " + programs[i / std::size(inputs)].name +
            " input=" + to_string(i % std::size(inputs)) + " guest=" + Hex(a) + " recovered=" + Hex(b));
    }
  });
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: native_sve_loop_test abcd host_cxx include_dir");
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

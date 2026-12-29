// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_forms.h"
#include "sve_predicate_guest.h"

#include <bit>
#include <sstream>
#include <type_traits>

namespace {
using namespace sve_predicate_guest;
using Probe = sve_predicate_forms::WhileProbe;

struct Input { std::uint64_t first, limit; };
constexpr Input inputs[] = {
    {0, 0}, {1, 0}, {0, 1}, {0, 7}, {0, 8}, {2, 9}, {0, 255}, {0, 256},
    {UINT32_MAX, 0}, {0x7fffffff, 0x80000000}, {0x80000000, 0x7fffffff},
    {UINT32_MAX - 1, UINT32_MAX}, {0xffffffff00000000ull, 1},
    {INT64_MAX - 1, INT64_MAX}, {UINT64_MAX - 1, UINT64_MAX}, {UINT64_MAX, 0},
    {1ull << 63, INT64_MAX}, {INT64_MAX, 1ull << 63}, {0, UINT64_MAX}};

// Deliberately step the counter at its architectural width. Stop at the
// first false comparison, even if a later increment would wrap into range.
template<class Counter>
string Expected(const Probe& probe, unsigned bits, Input input) {
  using Signed = std::make_signed_t<Counter>;
  const auto word = probe.word;
  const unsigned width = 8u << ((word >> 22) & 3);
  const auto value = [&](unsigned reg) -> Counter {
    return reg == 31 ? 0 : reg == 0 ? input.first : input.limit;
  };
  Counter current = value((word >> 5) & 31);
  const Counter limit = value((word >> 16) & 31);
  string result(bits / 64, '\0');
  unsigned lane = 0;
  for (; lane < bits / width; ++lane, ++current) {
    const bool less = (word & 0x800) ? current < limit
        : std::bit_cast<Signed>(current) < std::bit_cast<Signed>(limit);
    if (!less && !((word & 16) && current == limit)) break;
    const auto bit = lane * width / 8;
    result[bit / 8] = static_cast<char>(static_cast<unsigned char>(result[bit / 8]) | (1u << (bit % 8)));
  }
  result += static_cast<char>((lane ? 8 : 4) | (lane == bits / width ? 0 : 2));
  result += '\0';
  return result;
}

string Host(const Target& target, const Json& rows, const std::vector<Probe>& probes) {
  std::ostringstream code;
  code << predicate_write_state << "using u32 = std::uint32_t; using u64 = std::uint64_t;\n";
  for (const auto& row : rows) code << target.Source(row) << '\n';
  code << "struct Probe { void (*run)(RegisterState&); unsigned reg; };\nconst Probe probes[] = {\n";
  for (std::size_t i = 0; i < probes.size(); ++i)
    code << '{' << rows.at(i).at("id").get<string>() << ',' << probes[i].reg << "},\n";
  code << "};\nconst std::uint64_t inputs[][2] = {\n";
  for (auto [a, b] : inputs) code << '{' << a << "ull," << b << "ull},\n";
  code << R"cpp(};
int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const unsigned bits = std::atoi(argv[1]);
  for (auto [run, reg] : probes) {
    RegisterState fault(bits, 15);
    fault.fault = true;
    try { run(fault); std::abort(); }
    catch (int error) {
      fault.CheckOtherRegisters(16);
      if (error != 42 || fault.written != 16 || fault.reads != 1 || fault.Flags() != 15)
        std::abort();
    }
    for (auto [a, b] : inputs) {
      RegisterState s(bits, 15);
      s.x0 = a;
      s.x1 = b;
      run(s);
      s.CheckOtherRegisters(reg);
      if (s.x0 != a || s.x1 != b || s.written != reg || s.reads != 1 ||
          std::fwrite(s.predicates[reg].data(), bits / 64, 1, stdout) != 1 ||
          std::fputc(s.Flags(), stdout) == EOF || std::fputc(0, stdout) == EOF)
        std::abort();
    }
  }
}
)cpp";
  return code.str();
}

string Guest(const std::vector<Probe>& probes) {
  std::ostringstream code;
  code << ".text\n.global _start\n_start:\nadr x19,buffer\nrdvl x0,#1\nstr x0,[x19],#8\n";
  for (const auto& p : probes)
    code << "adr x20,inputs\nmov x21,#" << std::size(inputs) << "\n1: ldp x0,x1,[x20],#16\nbl "
         << p.name << "\nmrs x3,nzcv\nlsr x3,x3,#28\nstr p" << p.reg
         << ",[x19]\naddpl x19,x19,#1\nstrb w3,[x19],#2\nsubs x21,x21,#1\nb.ne 1b\n";
  code << "adr x1,buffer\nsub x2,x19,x1\n1: mov x0,#1\nmov x8,#64\nsvc #0\ncmp x0,#0\nb.le failed\n"
          "add x1,x1,x0\nsubs x2,x2,x0\nb.ne 1b\nmov x0,#0\nb exit\nfailed: mov x0,#1\nexit: mov x8,#93\n"
          "svc #0\n.section .rodata\n.balign 8\ninputs:\n";
  for (auto [a, b] : inputs) code << ".quad " << a << ',' << b << '\n';
  code << ".bss\n.balign 8\nbuffer: .skip "
       << 8 + probes.size() * std::size(inputs) * (lengths.back() / 64 + 2) << '\n';
  return code.str();
}

void CheckProofs(const Target& target) {
  const auto program = Function("keep_target", "adr x8,1f\nwhilelo p8.s,x0,x1\nbr x8\n1: ret") +
      Function("leaf", ".Lleaf: ret") +
      Function("replace_flags", "str x30,[sp,#-16]!\nadr x8,.Lleaf\ncmp xzr,xzr\n"
                                "whilelt p8.s,w0,w1\ncsel x8,x8,x0,eq\nblr x8\nldr x30,[sp],#16\nret");
  Assemble("proof", program, target.big);
  RunChecked({"aarch64-linux-gnu-ld", target.big ? "-EB" : "-EL", "-static", "-e", "keep_target",
              "-o", "proof", "proof.o"});
  auto rows = Export(target.tools, "proof", "proof-" + target.order, 3, true);
  std::map<string, string> expected{{"keep_target", ""}, {"leaf", ""},
                                    {"replace_flags", "unproven_register_target"}};
  for (const auto& row : rows) {
    const auto name = row.at("symbol").get<string>();
    Require(expected.contains(name), row.dump());
    const auto& reason = expected.at(name);
    Require(row.contains("source") == reason.empty() && row.value("refused", "") == reason, row.dump());
    expected.erase(name);
  }
  Require(expected.empty(), "missing WHILE proof cases");
}

void Check(const Target& target) {
  CheckProofs(target);
  const auto probes = sve_predicate_forms::WhilePredicates();
  const auto rows = target.Recover("predicates", probes);
  target.Compile(Host(target, rows, probes), Guest(probes), "predicates.o");
  target.Execute([&](const string& cpu, unsigned bits, string_view guest, string_view host) {
    const auto stride = bits / 64 + 2;
    Require(guest.size() == probes.size() * std::size(inputs) * stride && guest.size() == host.size(),
            "unexpected predicate output length");
    for (std::size_t i = 0; i < guest.size() / stride; ++i) {
      const auto actual = guest.substr(i * stride, stride);
      const auto recovered = host.substr(i * stride, stride);
      const auto& probe = probes[i / std::size(inputs)];
      const auto input = inputs[i % std::size(inputs)];
      const auto expected = (probe.word & 0x1000) ? Expected<std::uint64_t>(probe, bits, input)
                                                  : Expected<std::uint32_t>(probe, bits, input);
      if (actual != expected || recovered != expected)
        throw std::runtime_error(target.order + " " + cpu + " " + probes[i / std::size(inputs)].instruction +
                                 " input=" + to_string(i % std::size(inputs)) + " guest=" + Hex(actual) +
                                 " host=" + Hex(recovered) + " expected=" + Hex(expected));
    }
  });
  std::cout << target.order << ' ' << probes.size() << " WHILE encodings, " << std::size(inputs)
            << " inputs per CPU/length\n";
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: native_sve_while_test abcd host_cxx include_dir");
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

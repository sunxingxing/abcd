// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_write_fixture.h"

namespace {
using namespace sve_predicate_write;
using sve_predicate_guest::Function;

struct Iteration {
  bool next;
  unsigned width;
  auto operator<=>(const Iteration&) const = default;
};

constexpr auto inputs = [] {
  Mask early{}, mixed{}, sparse{};
  early[0] = 0x81;
  early[1] = 0x20;
  for (unsigned i = 0; i < mixed.size(); ++i) {
    mixed[i] = static_cast<std::uint8_t>(i * 71 + 0x62);
    sparse[i] = i % 3 ? 0x81 : 0x44;
  }
  return Inputs<3>{{{Fill(0), Fill(255), {}}, {Fill(255), Fill(0), {}},
                    {mixed, early, {}}, {sparse, Fill(0xfe), {}}, {Fill(255), sparse, {}}}};
}();

std::vector<Probe<3, Iteration>> Probes() {
  std::vector<Probe<3, Iteration>> probes;
  for (unsigned form = 0; form < 5; ++form) {
    const unsigned size = form ? form - 1 : 0;
    const string suffix(1, "bhsd"[size]);
    const string mnemonic = form ? "pnext" : "pfirst";
    const unsigned base = form ? 0x2519c400u | (size << 22) : 0x2558c000u;
    for (unsigned mask = 0; mask < 16; ++mask) {
      for (unsigned dst = 0; dst < 16; ++dst) {
        const auto operand = "p" + to_string(dst) + "." + suffix;
        const auto name = mnemonic + "_" + suffix + "_" + to_string(mask) + "_" + to_string(dst);
        const auto text = mnemonic + " " + operand + ",p" + to_string(mask) + "," + operand;
        probes.push_back({name, text, base | (mask << 5) | dst, {form != 0, 8u << size}, {mask, dst, dst}});
      }
    }
  }
  return probes;
}

string Reference(unsigned bits, Iteration op, const Registers<3>& shape, const Input<3>& input) {
  const auto& mask = input[shape[0]];
  const auto& old = input[shape[1]];
  const unsigned stride = op.width / 8;
  std::vector<unsigned> active;
  unsigned start = 0;
  for (unsigned bit = 0; bit < bits / 8; bit += stride) {
    const auto flag = 1u << (bit % 8);
    if (mask[bit / 8] & flag) active.push_back(bit);
    if (op.next && (old[bit / 8] & flag)) start = bit + stride;
  }
  Mask result = op.next ? Mask{} : old;
  auto chosen = std::ranges::lower_bound(active, start);
  if (chosen != active.end()) result[*chosen / 8] |= 1u << (*chosen % 8);
  const auto selected = [&](unsigned bit) { return result[bit / 8] & (1u << (bit % 8)); };
  unsigned flags = std::ranges::none_of(active, selected) ? 4 : 0;
  if (!active.empty() && selected(active.front())) flags |= 8;
  if (active.empty() || !selected(active.back())) flags |= 2;
  string bytes(reinterpret_cast<const char*>(result.data()), bits / 64);
  bytes += static_cast<char>(flags);
  bytes += '\0';
  return bytes;
}

void Proofs(const Target& target) {
  const auto program = Function("leaf", ".Lleaf: ret") +
      Function("vector_target", "str x30,[sp,#-16]!\nadr x8,.Lleaf\nfmov d0,x8\npfirst p0.b,p8,p0.b\n"
                                "fmov x9,d0\nblr x9\nldr x30,[sp],#16\nret") +
      Function("gpr_target", "adr x8,1f\npnext p8.d,p8,p8.d\nbr x8\n1: ret");
  Proof(target, "iteration", program, 0, {{"leaf", ""}, {"vector_target", ""}, {"gpr_target", ""}});
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: native_sve_predicate_iteration_test abcd host_cxx include_dir");
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], [](const Target& target) {
    CheckWrites(target, "sve_predicate_iteration", Probes(), inputs, Reference, Proofs);
  });
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

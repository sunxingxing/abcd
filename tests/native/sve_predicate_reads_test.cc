// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_forms.h"
#include "sve_predicate_guest.h"

#include <bit>
#include <sstream>
#include <stdexcept>

namespace {
using namespace sve_predicate_guest;

using Probe = sve_predicate_forms::Reader;

using Mask = std::array<std::uint8_t, lengths.back() / 64>;
struct Input {
  Mask mask, operand;
};

constexpr auto inputs = [] {
  Mask empty{}, full{}, cuts{}, even{}, odd{}, first{}, high{}, middle{}, a{}, b{};
  full.fill(255);
  cuts.fill(0x91);
  even.fill(0x55);
  odd.fill(0xaa);
  first[0] = 1;
  high.fill(0x80);
  middle.fill(0x10);
  for (unsigned i = 0; i < a.size(); ++i) {
    a[i] = static_cast<std::uint8_t>(37 * i + 217);
    b[i] = static_cast<std::uint8_t>(103 * i + 113);
  }
  return std::array<Input, 7>{{{empty, full}, {full, empty}, {even, odd}, {cuts, first},
                               {cuts, high}, {cuts, middle}, {a, b}}};
}();

string InputBytes() {
  string bytes;
  for (const auto& input : inputs)
    for (const auto* mask : {&input.mask, &input.operand})
      bytes.append(reinterpret_cast<const char*>(mask->data()), mask->size());
  return bytes;
}

// Predicate bits are numbered from the low bit of the first byte, even
// for a big-endian guest. Only the first bit of each element participates.
bool Active(const Mask& mask, unsigned bit) {
  return (mask[bit / 8] & (1u << (bit % 8))) != 0;
}

unsigned Observe(unsigned bits, unsigned size, bool same, bool flags, const Input& input) {
  const auto& operand = same ? input.mask : input.operand;
  bool seen = false, negative = false, carry = true;
  unsigned count = 0;
  for (unsigned i = 0; i < bits / 8; i += 1u << size) {
    if (!Active(input.mask, i)) continue;
    const bool active = Active(operand, i);
    if (!seen) negative = active;
    seen = true;
    carry = !active;
    count += active;
  }
  return flags ? 8u * negative + 4u * (count == 0) + 2u * carry : count;
}

void Proofs(const Target& target) {
  auto guarded = [](const string& instruction) {
    return "str x30,[sp,#-16]!\nadr x8,.Lcallee\ncmp xzr,xzr\n" + instruction +
           "\ncsel x8,x8,x0,eq\nblr x8\nldr x30,[sp],#16\nret";
  };
  const auto program = Function("leaf", ".Lcallee: ret") +
                       Function("flags_kept", guarded("cntp x17,p8,p8.h")) +
                       Function("flags_killed", guarded("ptest p0,p1.b")) +
                       Function("target_killed", guarded("cntp x8,p8,p8.s")) +
                       Function("protected", "cntp x19,p15,p9.d\nret");
  Assemble("proof", program, target.big);
  RunChecked({"aarch64-linux-gnu-ld", target.big ? "-EB" : "-EL", "-static", "-e", "leaf", "-o", "proof", "proof.o"});
  const auto rows = Export(target.tools, "proof", "proof-" + target.order, 3, true);
  std::map<string, string> expected{{"leaf", ""}, {"flags_kept", ""},
                                    {"flags_killed", "unproven_register_target"},
                                    {"target_killed", "unproven_register_target"},
                                    {"protected", "preserved_register_modified"}};
  for (const auto& row : rows) {
    const auto name = row.at("symbol").get<string>();
    Require(expected.contains(name), row.dump());
    const auto& reason = expected.at(name);
    Require(row.contains("source") == reason.empty() &&
            (reason.empty() ? !row.contains("refused") : row.at("refused") == reason), row.dump());
    expected.erase(name);
  }
  Require(expected.empty(), "missing predicate proof: " + rows.dump());
}

constexpr auto host_state = R"cpp(
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <stdexcept>
#include "abcd/arm64/scalable_predicate.h"

struct RegisterState {
  const std::uint8_t (&inputs)[2][32];
  const unsigned vl, pg, pn;
  bool fault = false, bad_view = false;
  unsigned vl_reads = 0, reads = 0;
  std::uint64_t x0 = 7, x17 = 9;
  bool n = true, z = false, c = false, v = true;
  unsigned Flags() const { return n * 8 + z * 4 + c * 2 + v; }
  unsigned sve_vector_bits() {
    if (++vl_reads != 1 || reads) std::abort();
    if (fault) throw 42;
    return vl;
  }
  std::span<const std::uint8_t> read_sve_predicate(unsigned reg, unsigned bits) {
    if (fault || vl_reads != 1 || bits != vl ||
        reads >= (pg == pn ? 1u : 2u) || reg != (reads ? pn : pg)) std::abort();
    return {inputs[reads++], bits / 64 - unsigned(bad_view)};
  }
  void CheckUnchanged() const {
    if (x0 != 7 || x17 != 9 || Flags() != 9) std::abort();
  }
};
)cpp";

constexpr auto host_checks = R"cpp(
int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const unsigned bits = std::atoi(argv[1]);
  for (auto [run, pg, pn, discard] : probes) {
    for (const auto& input : inputs) {
      RegisterState normal{input, bits, pg, pn};
      run(normal);
      const std::uint64_t output[]{normal.x0, normal.x17, normal.Flags()};
      if (normal.vl_reads != 1 || normal.reads != (discard ? 0u : pg == pn ? 1u : 2u) ||
          std::fwrite(output, sizeof output, 1, stdout) != 1) std::abort();
    }
    RegisterState fault{inputs[0], bits, pg, pn};
    fault.fault = true;
    try { run(fault); std::abort(); }
    catch (int error) {
      if (error != 42 || fault.vl_reads != 1 || fault.reads) std::abort();
      fault.CheckUnchanged();
    }
    if (!discard) {
      RegisterState short_view{inputs[0], bits, pg, pn};
      short_view.bad_view = true;
      try { run(short_view); std::abort(); }
      catch (const std::invalid_argument&) { short_view.CheckUnchanged(); }
    }
  }
}
)cpp";

string Host(const Target& target, const Json& rows, const std::vector<Probe>& probes) {
  std::ostringstream code;
  code << host_state;
  for (const auto& row : rows) code << target.Source(row) << '\n';
  code << "struct Probe { void (*run)(RegisterState&); unsigned pg, pn; bool discard; };\n"
          "const Probe probes[] = {\n";
  for (std::size_t i = 0; i < probes.size(); ++i) {
    const auto& p = probes[i];
    code << '{' << rows.at(i).at("id").get<string>() << ',' << p.governing << ',' << p.operand << ','
         << (p.destination == 31) << "},\n";
  }
  code << "};\nconst std::uint8_t inputs[][2][32] = {\n";
  for (const auto& input : inputs) {
    code << '{';
    for (const auto* mask : {&input.mask, &input.operand}) {
      code << '{';
      for (unsigned byte : *mask) code << byte << ',';
      code << "},";
    }
    code << "},\n";
  }
  code << "};\n" << host_checks;
  return code.str();
}

constexpr unsigned record_bytes = 24;

string Guest(const std::vector<Probe>& probes) {
  std::ostringstream code;
  code << ".text\n.global _start\n_start:\nadr x19,results\nrdvl x0,#1\nstr x0,[x19],#8\nmov x23,#0x90000000\n";
  for (const auto& p : probes) {
    code << "adr x20,inputs\nmov x22,#" << inputs.size() << "\n1: ldr p" << p.governing << ",[x20]\n";
    if (p.governing != p.operand)
      code << "add x24,x20,#32\nldr p" << p.operand << ",[x24]\n";
    code << "mov x0,#7\nmov x17,#9\nmsr nzcv,x23\nbl " << p.name <<
            "\nmrs x3,nzcv\nlsr x3,x3,#28\nstp x0,x17,[x19],#16\nstr x3,[x19],#8\n"
            "add x20,x20,#64\nsubs x22,x22,#1\nb.ne 1b\n";
  }
  code << "adr x1,results\nsub x2,x19,x1\n1: mov x0,#1\nmov x8,#64\nsvc #0\ncmp x0,#0\nb.le failed\n"
          "add x1,x1,x0\nsubs x2,x2,x0\nb.ne 1b\nmov x0,#0\nb exit\nfailed: mov x0,#1\n"
          "exit: mov x8,#93\nsvc #0\n.section .rodata\n.balign 2\ninputs:\n";
  for (const auto& input : inputs) {
    for (const auto* mask : {&input.mask, &input.operand}) {
      code << ".byte ";
      for (std::size_t i = 0; i < mask->size(); ++i) code << (i ? "," : "") << unsigned((*mask)[i]);
      code << '\n';
    }
  }
  code << ".bss\n.balign 8\nresults: .skip " << 8 + record_bytes * probes.size() * inputs.size() << '\n';
  return code.str();
}

using Snapshot = std::array<std::uint64_t, 3>;
Snapshot Decode(string_view bytes, std::size_t offset, bool big) {
  return {Word(bytes, offset, 8, big), Word(bytes, offset + 8, 8, big), Word(bytes, offset + 16, 8, big)};
}

void Check(const Target& target) {
  constexpr int destinations[]{0, 17, 31};
  const auto probes = sve_predicate_forms::Readers(destinations);
  Require(probes.size() == 3328, "predicate reader inventory");
  const auto rows = target.Recover("reads", probes);
  Proofs(target);
  target.Compile(Host(target, rows, probes), Guest(probes), "reads.o");
  const auto bytes = InputBytes();
  target.Execute([&](const string& cpu, unsigned bits, string_view guest, string_view host) {
    const auto size = record_bytes * probes.size() * inputs.size();
    Require(guest.size() == size && host.size() == size, target.order + " " + cpu + ": result size mismatch");
    unsigned values[4][2][2][inputs.size()]{};
    for (unsigned width = 0; width < 4; ++width)
      for (bool same : {false, true})
        for (bool flags : {false, true})
          for (std::size_t i = 0; i < inputs.size(); ++i)
            values[width][same][flags][i] = Observe(bits, width, same, flags, inputs[i]);
    std::size_t offset = 0;
    for (const auto& p : probes) {
      for (std::size_t i = 0; i < inputs.size(); ++i) {
        const auto value = values[p.size][p.governing == p.operand][p.destination < 0][i];
        const Snapshot expected{p.destination == 0 ? value : 7u, p.destination == 17 ? value : 9u,
                                p.destination < 0 ? value : 9u};
        const auto actual = Decode(guest, offset, target.big);
        const auto recovered = Decode(host, offset, std::endian::native == std::endian::big);
        if (actual != expected || recovered != expected)
          throw std::runtime_error(target.order + " " + cpu + " " + p.instruction +
                                   " input=" + Hex(string_view(bytes).substr(i * 64, 64)) +
                                   " guest=" + Json(actual).dump() + " host=" + Json(recovered).dump() +
                                   " expected=" + Json(expected).dump());
        offset += record_bytes;
      }
    }
  });
  target.Evidence("sve_predicate_reads", probes, bytes, "predicate_pairs", inputs.size());
  std::cout << target.order << ' ' << probes.size() << " readers x " << inputs.size() << " input pairs per CPU/length";
  for (const auto& model : models) std::cout << ' ' << model.name << '=' << Json(model.bits).dump();
  std::cout << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: native_sve_predicate_reads_test abcd host_cxx include_dir");
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

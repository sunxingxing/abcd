// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "sve_predicate_guest.h"

#include <compare>
#include <set>
#include <sstream>
#include <stdexcept>

namespace sve_predicate_write {
using sve_predicate_guest::Hex;
using sve_predicate_guest::Json;
using sve_predicate_guest::Model;
using sve_predicate_guest::Target;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;
using std::string_view;
using std::to_string;

using Mask = std::array<std::uint8_t, sve_predicate_guest::lengths.back() / 64>;
template<std::size_t Roles>
using Registers = std::array<unsigned, Roles>;
template<std::size_t Roles>
using Input = std::array<Mask, Roles>;
template<std::size_t Roles>
using Inputs = std::array<Input<Roles>, 5>;

constexpr Mask Fill(std::uint8_t byte) {
  Mask bytes{};
  bytes.fill(byte);
  return bytes;
}

template<std::size_t Roles, class Operation>
struct Probe {
  string name, instruction;
  std::uint32_t word;
  Operation operation;
  Registers<Roles> regs;
};

// Restricted growth strings enumerate every equality partition once.
// Rotate each partition through every physical predicate register.
template<std::size_t Roles, class Emit>
void Assignments(Emit emit) {
  Registers<Roles> labels{};
  auto visit = [&](auto& self, unsigned position, unsigned distinct) -> void {
    if (position == Roles) {
      for (unsigned offset = 0; offset < 16; ++offset) {
        Registers<Roles> regs{};
        for (unsigned i = 0; i < Roles; ++i) regs[i] = (5 * labels[i] + offset) % 16;
        emit(regs);
      }
      return;
    }
    for (unsigned label = 0; label <= distinct; ++label) {
      labels[position] = label;
      self(self, position + 1, std::max(distinct, label + 1));
    }
  };
  visit(visit, 0, 0);
}

inline void Proof(const Target& target, const string& stem, const string& code, int status,
                  std::map<string, string> expected) {
  sve_predicate_guest::Assemble(stem, code, target.big);
  RunChecked({"aarch64-linux-gnu-ld", target.big ? "-EB" : "-EL", "-static", "-e", "leaf",
              "-o", "proof", stem + ".o"});
  const auto rows = sve_predicate_guest::Export(target.tools, "proof", "proof-" + target.order, status, true);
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

inline constexpr auto host_state = R"cpp(
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <stdexcept>
#include "abcd/arm64/scalable_predicate.h"

struct RegisterState {
    using Bytes = std::array<std::uint8_t, 32>;
    using Bank = std::array<Bytes, 16>;
    const unsigned vl, pd;
    unsigned lengths = 0, reads = 0, writes = 0, count = 0, short_read = Roles - 1;
    std::array<unsigned, Roles - 1> read_order{};
    Bank bank;
    bool fault = false, n = true, z = false, c = false, v = true;
    RegisterState(unsigned bits, const std::array<unsigned, Roles>& roles, const std::uint8_t (&input)[Roles][32])
        : vl(bits), pd(roles.back()) {
        for (auto& p : bank) p.fill(0x67);
        unsigned seen = 0;
        for (unsigned i = 0; i < roles.size(); ++i) {
            unsigned reg = roles[i], bit = 1u << reg;
            if (seen & bit) continue;
            seen |= bit;
            if (i+1 < Roles) read_order[count++] = reg;
            std::copy_n(input[i], sizeof input[i], bank[reg].begin());
        }
    }
    unsigned Flags() const { return n*8 + z*4 + c*2 + v; }
    unsigned sve_vector_bits() {
        if (++lengths != 1 || reads || writes) std::abort();
        if (fault) throw 42;
        return vl;
    }
    std::span<const std::uint8_t> read_sve_predicate(unsigned reg, unsigned bits) {
        if (fault || lengths != 1 || bits != vl || writes ||
            reads >= count || reg != read_order[reads]) std::abort();
        const unsigned size = bits / 64 - unsigned(reads++ == short_read);
        return {bank[reg].data(), size};
    }
    void write_sve_predicate(unsigned reg, const abcd::arm64::ScalablePredicate& value) {
        if (fault || lengths != 1 || writes++ || reads != count || reg != pd) std::abort();
        const auto bytes = value.Bytes();
        if (bytes.size() != vl/64) std::abort();
        std::copy(bytes.begin(), bytes.end(), bank[pd].begin());
    }
};
)cpp";

inline constexpr auto host_checks = R"cpp(};
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const unsigned bits = std::atoi(argv[1]);
    for (const auto& [run, roles] : probes) {
        for (const auto& input : inputs) {
            RegisterState normal(bits, roles, input);
            const auto before = normal.bank;
            run(normal);
            for (unsigned reg = 0; reg < normal.bank.size(); ++reg) {
                const unsigned offset = reg == normal.pd ? bits/64 : 0;
                if (!std::equal(normal.bank[reg].begin()+offset, normal.bank[reg].end(),
                                before[reg].begin()+offset)) std::abort();
            }
            if (normal.lengths != 1 || normal.writes != 1 || normal.reads != normal.count ||
                std::fwrite(normal.bank[normal.pd].data(), bits/64, 1, stdout) != 1 ||
                std::fputc(normal.Flags(), stdout) == EOF || std::fputc(0, stdout) == EOF) std::abort();
        }
        RegisterState fault(bits, roles, inputs[0]);
        const auto before = fault.bank;
        fault.fault = true;
        try { run(fault); std::abort(); }
        catch (int error) {
            if (error != 42 || fault.lengths != 1 || fault.reads || fault.writes || fault.Flags() != 9 ||
                fault.bank != before) std::abort();
        }
        RegisterState bad(bits, roles, inputs[0]);
        bad.short_read = bad.count - 1;
        try { run(bad); std::abort(); }
        catch (const std::invalid_argument&) {
            if (bad.writes || bad.Flags() != 9 || bad.bank != before) std::abort();
        }
    }
}
)cpp";

template<std::size_t Roles, class Operation, std::size_t Count>
string Host(const Target& target, const Json& rows, const std::vector<Probe<Roles, Operation>>& probes,
            const std::array<Input<Roles>, Count>& inputs) {
  std::ostringstream code;
  code << "constexpr unsigned Roles = " << Roles << ";\n" << host_state;
  for (const auto& row : rows) code << target.Source(row) << '\n';
  code << "struct Probe { void (*run)(RegisterState&); std::array<unsigned, Roles> roles; };\n"
          "const Probe probes[] = {\n";
  for (std::size_t i = 0; i < probes.size(); ++i) {
    code << '{' << rows.at(i).at("id").get<string>() << ",{";
    for (auto reg : probes[i].regs) code << reg << ',';
    code << "}},\n";
  }
  code << "};\nconst std::uint8_t inputs[][Roles][32] = {\n";
  for (const auto& group : inputs) {
    code << '{';
    for (const auto& mask : group) {
      code << '{';
      for (unsigned byte : mask) code << byte << ',';
      code << "},";
    }
    code << "},\n";
  }
  code << host_checks;
  return code.str();
}

template<std::size_t Roles, class Operation, std::size_t Count>
string Guest(const std::vector<Probe<Roles, Operation>>& probes, const std::array<Input<Roles>, Count>& inputs) {
  std::ostringstream code;
  code << ".text\n.global _start\n_start:\nadr x19,results\nrdvl x0,#1\nstr x0,[x19],#8\nmov x23,#0x90000000\n";
  for (const auto& p : probes) {
    code << "adr x20,inputs\nmov x22,#" << inputs.size() << "\n1:\n";
    unsigned loaded = 0;
    for (std::size_t i = 0; i < Roles; ++i) {
      const auto reg = p.regs[i];
      if (loaded & (1u << reg)) continue;
      loaded |= 1u << reg;
      code << "add x24,x20,#" << i * Mask{}.size() << "\nldr p" << reg << ",[x24]\n";
    }
    code << "msr nzcv,x23\nbl " << p.name << "\nmrs x3,nzcv\nlsr x3,x3,#28\nstr p" << p.regs.back()
         << ",[x19]\naddpl x19,x19,#1\nstrb w3,[x19],#2\nadd x20,x20,#" << Roles * Mask{}.size()
         << "\nsubs x22,x22,#1\nb.ne 1b\n";
  }
  code << "adr x1,results\nsub x2,x19,x1\n1: mov x0,#1\nmov x8,#64\nsvc #0\ncmp x0,#0\nb.le failed\n"
          "add x1,x1,x0\nsubs x2,x2,x0\nb.ne 1b\nmov x0,#0\nb exit\nfailed: mov x0,#1\n"
          "exit: mov x8,#93\nsvc #0\n.section .rodata\n.balign 2\ninputs:\n";
  for (const auto& group : inputs) {
    for (const auto& mask : group) {
      code << ".byte ";
      for (std::size_t i = 0; i < mask.size(); ++i) code << (i ? "," : "") << unsigned(mask[i]);
      code << '\n';
    }
  }
  code << ".bss\n.balign 8\nresults: .skip " << 8 + probes.size() * inputs.size() * (Mask{}.size() + 2) << '\n';
  return code.str();
}

template<class Operation>
struct Control {
  std::set<Operation> limited;
  string alternate;
  string control_mask;
};

template<std::size_t Roles, class Operation, class Reference>
void CheckWrites(const Target& target, const string& stem, const std::vector<Probe<Roles, Operation>>& probes,
                 const Inputs<Roles>& inputs, Reference reference, void (*proofs)(const Target&),
                 void (*setup)(const Target&, const std::vector<Probe<Roles, Operation>>&) = nullptr,
                 Control<Operation> (*control)(const Target&, const Model&, const string&, unsigned) = nullptr) {
  static_assert(Roles >= 2 && Mask{}.size() == 32);
  Require(!probes.empty() && !inputs.empty(), "empty predicate matrix");
  std::set<std::uint32_t> words;
  for (const auto& p : probes) Require(words.insert(p.word).second, "duplicate " + p.name);
  const auto rows = target.Recover("predicate", probes);
  proofs(target);
  target.Compile(Host(target, rows, probes, inputs), Guest(probes, inputs), "predicate.o");
  if (setup) setup(target, probes);
  sve_predicate_guest::OracleLimits limits;
  std::size_t mismatches = 0, excluded = 0, outside_omission = 0;
  target.ExecuteModels([&](const Model& model, const string& cpu, unsigned bits, string_view guest, string_view host) {
    const auto stride = bits / 64 + 2;
    const auto size = stride * probes.size() * inputs.size();
    Require(guest.size() == size && host.size() == size, target.order + " " + cpu + ": result length");
    const auto oracle = control ? control(target, model, cpu, bits) : Control<Operation>{};
    Require(oracle.limited.empty() || (oracle.alternate.size() == size && oracle.control_mask.size() == stride - 2),
            cpu + ": invalid control length");
    // First occurrence determines the physical register's initial bytes.
    // Cache only across assignments with the same operation and alias shape.
    std::map<std::pair<Operation, Registers<Roles>>, std::array<string, 5>> expected;
    std::size_t offset = 0;
    for (const auto& p : probes) {
      Registers<Roles> shape{};
      for (std::size_t i = 0; i < Roles; ++i)
        shape[i] = std::find(p.regs.begin(), p.regs.end(), p.regs[i]) - p.regs.begin();
      auto [it, inserted] = expected.try_emplace(std::pair{p.operation, shape});
      if (inserted) {
        for (std::size_t i = 0; i < inputs.size(); ++i)
          it->second[i] = reference(bits, p.operation, shape, inputs[i]);
      }
      const bool limited = oracle.limited.contains(p.operation);
      if (limited) {
        limits[{model.name, p.word}].push_back(bits);
        excluded += inputs.size();
      }
      for (std::size_t i = 0; i < inputs.size(); ++i, offset += stride) {
        const auto actual = guest.substr(offset, stride);
        const auto recovered = host.substr(offset, stride);
        const auto& wanted = it->second[i];
        const auto scalar = limited ? string_view(oracle.alternate).substr(offset, stride) : string_view{};
        const bool valid = limited ? scalar == wanted && actual.substr(stride - 2) == scalar.substr(stride - 2)
                                   : actual == wanted;
        if (limited) {
          // The all-ones control identifies a broken operation. It is
          // not a correction mask for the results of mixed inputs.
          for (unsigned byte = 0; byte < stride - 2; ++byte) {
            if ((actual[byte] ^ wanted[byte]) & oracle.control_mask[byte]) {
              ++outside_omission;
              break;
            }
          }
        }
        if (recovered != wanted || !valid)
          throw std::runtime_error(target.order + " " + cpu + " " + p.instruction + " input " + to_string(i) +
                                   " host=" + Hex(recovered) + " guest=" + Hex(actual) + " scalar=" + Hex(scalar) +
                                   " expected=" + Hex(wanted));
        mismatches += actual != wanted;
      }
    }
  });
  string bytes;
  for (const auto& group : inputs)
    for (const auto& mask : group) bytes.append(reinterpret_cast<const char*>(mask.data()), mask.size());
  target.Evidence(stem, probes, bytes, "predicate_inputs", inputs.size(), limits);
  std::cout << target.order << ' ' << probes.size() << ' ' << stem << " encodings x " << inputs.size()
            << " input groups per CPU/length";
  for (const auto& model : sve_predicate_guest::models) std::cout << ' ' << model.name << '=' << Json(model.bits).dump();
  std::cout << '\n';
  if (!limits.empty())
    std::cout << target.order << " oracle limited: " << excluded << " direct comparisons not credited, "
              << mismatches << " mismatches, " << outside_omission << " differ outside control omissions\n";
}
}  // namespace sve_predicate_write

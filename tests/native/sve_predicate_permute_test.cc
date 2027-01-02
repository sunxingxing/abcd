// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_write_fixture.h"

#include <bit>

namespace {
using namespace sve_predicate_write;
using sve_predicate_guest::Assemble;
using sve_predicate_guest::Function;

enum class Kind { Zip, Unzip, Transpose };
struct Permutation {
  Kind kind;
  unsigned part, width;
  auto operator<=>(const Permutation&) const = default;
};
using Case = Probe<3, Permutation>;

constexpr auto inputs = [] {
  Mask a{}, b{}, c{}, d{};
  for (unsigned i = 0; i < a.size(); ++i) {
    a[i] = static_cast<std::uint8_t>(37 * i + 143);
    b[i] = static_cast<std::uint8_t>(103 * i + 37);
    c[i] = static_cast<std::uint8_t>(i ^ 0x85);
    d[i] = static_cast<std::uint8_t>(0xa6 ^ (7 * i));
  }
  return Inputs<3>{{{Fill(0), Fill(255), Fill(0x67)},
                    {Fill(255), Fill(0), Fill(0x15)},
                    {Fill(0xee), Fill(0xaa), Fill(0x9c)},
                    {a, b, Fill(0x73)}, {c, d, Fill(0xc4)}}};
}();

std::vector<Case> Probes() {
  struct Form {
    std::uint32_t base;
    string_view mnemonic;
    Kind kind;
  };
  constexpr Form forms[]{{0x05204000, "zip", Kind::Zip}, {0x05204800, "uzp", Kind::Unzip},
                         {0x05205000, "trn", Kind::Transpose}};
  std::vector<Case> probes;
  for (const auto& form : forms) {
    for (unsigned part : {0u, 1u}) {
      const auto mnemonic = string(form.mnemonic) + to_string(part + 1);
      for (unsigned size = 0; size < 4; ++size) {
        const char suffix = "bhsd"[size];
        Assignments<3>([&](const Registers<3>& regs) {
          const auto [pn, pm, pd] = regs;
          const auto word = form.base | (size << 22) | (pm << 16) | (part << 10) | (pn << 5) | pd;
          const auto name = mnemonic + "_" + suffix + "_" + to_string(pn) + "_" + to_string(pm) + "_" + to_string(pd);
          const auto instruction = mnemonic + " p" + to_string(pd) + "." + suffix + ",p" + to_string(pn) +
                                   "." + suffix + ",p" + to_string(pm) + "." + suffix;
          probes.push_back({name, instruction, word, {form.kind, part, 8u << size}, regs});
        });
      }
    }
  }
  Require(probes.size() == 6 * 4 * 5 * 16, "predicate permutation inventory");
  return probes;
}

// Permute whole predicate groups, including the bits between lane starts.
// Every group is contained in one byte and independent of guest byte order.
string Reference(unsigned bits, Permutation op, const Registers<3>& shape, const Input<3>& input) {
  const auto group = op.width / 8;
  const auto mask = (1u << group) - 1;
  const auto lanes = bits / op.width;
  const auto half = lanes / 2;
  string result(bits / 64, '\0');
  for (unsigned lane = 0; lane < lanes; ++lane) {
    const unsigned side = op.kind == Kind::Unzip ? lane / half : lane % 2;
    unsigned index = 0;
    switch (op.kind) {
      case Kind::Unzip: index = 2 * (lane % half) + op.part; break;
      case Kind::Zip: index = op.part * half + lane / 2; break;
      case Kind::Transpose: index = 2 * (lane / 2) + op.part; break;
    }
    const auto from = index * group, to = lane * group;
    const auto value = (input[shape[side]][from / 8] >> (from % 8)) & mask;
    result[to / 8] = static_cast<char>(static_cast<unsigned char>(result[to / 8]) | (value << (to % 8)));
  }
  result += '\x09';
  result += '\0';
  return result;
}

void Proofs(const Target& target) {
  const auto program = Function("leaf", ".Lleaf: ret") +
                       Function("vector_target", "str x30,[sp,#-16]!\nadr x8,.Lleaf\nfmov d0,x8\n"
                                                 "zip1 p0.s,p8.s,p2.s\nfmov x9,d0\nblr x9\nldr x30,[sp],#16\nret") +
                       Function("gpr_target", "adr x8,1f\ntrn2 p8.b,p8.b,p4.b\nbr x8\n1: ret");
  Proof(target, "proof_permutes", program, 0, {{"leaf", ""}, {"vector_target", ""}, {"gpr_target", ""}});
}

void CompileControl(const Target& target, const std::vector<Case>& probes) {
  string code = ".text\n.global _start\n_start:\nadr x19,buffer\nrdvl x0,#1\nstr x0,[x19],#8\nptrue p0.b\n";
  for (unsigned part : {1u, 2u})
    for (char suffix : string_view("bhsd"))
      code += "uzp" + to_string(part) + " p1." + suffix + ",p0." + suffix + ",p0." + suffix +
              "\nstr p1,[x19]\naddpl x19,x19,#1\n";
  code += "adr x1,buffer\nsub x2,x19,x1\nmov x0,#1\nmov x8,#64\nsvc #0\nmov x0,#0\nmov x8,#93\n"
          "svc #0\n.bss\n.balign 8\nbuffer: .skip " + to_string(8 + 8 * Mask{}.size()) + "\n";
  Assemble("uzp_control", code, target.big);
  const string endian = target.big ? "-EB" : "-EL";
  RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-o", "uzp_control", "uzp_control.o"});

  // Use the same driver and record offsets. Only UZP is replaced, with
  // LDR/STR P transporting bytes to the independent general-register guest.
  string alternate, vector_code;
  for (const auto& p : probes) {
    string body = p.instruction + "\nret";
    string vector_body = body;
    if (p.operation.kind == Kind::Unzip) {
      const auto [pn, pm, pd] = p.regs;
      // Expand each predicate bit to a byte before grouping. Vector UZP
      // then permutes full groups, including bits between lane starts.
      // Consume both operands before borrowing P0 as the governing mask.
      const string suffix = string(".") + "bhsd"[std::countr_zero(p.operation.width / 8)];
      vector_body = "mrs x9,nzcv\ncpy z0.b,p" + to_string(pn) + "/z,#-1\ncpy z1.b,p" +
                    to_string(pm) + "/z,#-1\nuzp" + to_string(p.operation.part + 1) + " z2" +
                    suffix + ",z0" + suffix + ",z1" + suffix + "\n";
      if (pd != 0) vector_body += "sub sp,sp,#32\nstr p0,[sp]\n";
      vector_body += "ptrue p0.b\ncmpne p" + to_string(pd) + ".b,p0/z,z2.b,#0\n";
      if (pd != 0) vector_body += "ldr p0,[sp]\nadd sp,sp,#32\n";
      vector_body += "msr nzcv,x9\nret";
      body = "sub sp,sp,#112\nmrs x9,nzcv\nstp x30,x9,[sp,#96]\nstr p" + to_string(pn) +
             ",[sp]\nadd x1,sp,#32\nstr p" + to_string(pm) +
             ",[x1]\nmov x0,sp\nadd x2,sp,#64\nrdvl x3,#1\nlsr x3,x3,#3\nmov w4,#" +
             to_string(p.operation.width / 8) + "\nmov w5,#" + to_string(p.operation.part) +
             "\nbl reference_uzp\nadd x2,sp,#64\nldr p" + to_string(pd) +
             ",[x2]\nldp x30,x9,[sp,#96]\nadd sp,sp,#112\nmsr nzcv,x9\nret";
    }
    alternate += Function(p.name, body);
    vector_code += Function(p.name, vector_body);
  }
  Assemble("vector_permutes", vector_code, target.big);
  RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-o", "vector_guest",
              "driver.o", "vector_permutes.o"});
  Assemble("scalar_permutes", alternate, target.big);
  const auto source = std::filesystem::path(target.tools.include) / ".." / "tests/native/sve_predicate_uzp_reference.cc";
  std::vector<string> command{"ccache", "clang++", "--target=aarch64-linux-gnu", "-std=c++20"};
  if (target.big) command.push_back("-mbig-endian");
  command.insert(command.end(), {"-O2", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                                 "-mgeneral-regs-only", "-c", source.lexically_normal().string(), "-o", "scalar_uzp.o"});
  RunChecked(command);
  RunChecked({"aarch64-linux-gnu-ld", endian, "-static", "-o", "scalar_guest",
              "driver.o", "scalar_permutes.o", "scalar_uzp.o"});
}

// Some QEMU versions clear a tail in each half of an all-ones UZP.
// Grant no exception without reproducing this exact signature for the
// particular part, element width and vector length in this execution.
Control<Permutation> CheckControl(const Target& target, const Model& model, const string& cpu, unsigned bits) {
  static const std::map<unsigned, unsigned> tails{{640, 8}, {768, 8}, {896, 4},
                                                  {1664, 8}, {1792, 8}, {1920, 4}};
  if (model.name != "max" || !tails.contains(bits)) return {};
  const auto guest = RunChecked({target.emulator, "-cpu", cpu, "uzp_control"});
  const auto size = bits / 64;
  Require(guest.size() == 8 + 8 * size && sve_predicate_guest::Word(guest, 0, 8, target.big) == bits / 8,
          cpu + ": invalid UZP control length");
  const unsigned half = bits / 16;
  const string full(size, static_cast<char>(255));
  string omission = full;
  for (unsigned end : {half, 2 * half}) {
    for (unsigned bit = end - tails.at(bits); bit < end; ++bit)
      omission[bit / 8] = static_cast<char>(static_cast<unsigned char>(omission[bit / 8]) & ~(1u << (bit % 8)));
  }
  Control<Permutation> result;
  for (unsigned i = 0; i < 8; ++i) {
    const auto actual = string_view(guest).substr(8 + i * size, size);
    if (actual == full) continue;
    const auto part = i / 4, width = 8u << (i % 4);
    Require(actual == omission, cpu + " UZP" + to_string(part + 1) + " width " + to_string(width) +
            " control=" + Hex(actual) + " known omission=" + Hex(omission));
    result.limited.insert({Kind::Unzip, part, width});
  }
  if (!result.limited.empty()) {
    result.alternate = RunChecked({target.emulator, "-cpu", cpu, "scalar_guest"});
    Require(result.alternate.compare(0, 8, guest, 0, 8) == 0, cpu + ": scalar VL mismatch");
    const auto vector_result = RunChecked({target.emulator, "-cpu", cpu, "vector_guest"});
    if (vector_result != result.alternate) {
      const auto mismatch = std::ranges::mismatch(vector_result, result.alternate);
      throw std::runtime_error(cpu + ": vector and scalar UZP disagree at byte " +
                               to_string(mismatch.in1 - vector_result.begin()));
    }
    result.control_mask = omission;
    result.alternate.erase(0, 8);
  }
  return result;
}

void Check(const Target& target) {
  CheckWrites(target, "sve_predicate_permute", Probes(), inputs, Reference, Proofs, CompileControl, CheckControl);
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: native_sve_predicate_permute_test abcd host_cxx include_dir");
  if (!cli_fixture::Available("clang++")) {
    std::cout << "missing: clang++\n";
    return 77;
  }
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

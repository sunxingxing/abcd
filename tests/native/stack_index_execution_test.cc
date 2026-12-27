// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using cli_fixture::Require;
using floating_guest::Tools;
using std::string;
using std::to_string;
using Forms = std::vector<string>;
using Value = std::uint64_t;
using Operands = std::pair<Value, Value>;

const string setup = "mov x8,#0\nmov x9,#8\n";

string Constant(unsigned reg, Value value) {
  string result;
  for (unsigned shift = 0; shift < 64; shift += 16)
    result += string(shift ? "\nmovk x" : "movz x") + to_string(reg) + ",#" +
              to_string((value >> shift) & 65535) + ",lsl #" + to_string(shift);
  return result;
}

std::vector<Value> IndexResults(const Forms& forms, const string& arch) {
  string program = ".text\n.global _start\n_start:\nmov x0,#1\nadr x10,results\n" + setup;
  for (const auto& form : forms) program += form + "\nstr x2,[x10],#8\n";
  const auto size = 8 * forms.size();
  program += "mov x0,#1\nadr x1,results\nmov x2,#" + to_string(size) +
             "\nmov x8,#64\nsvc #0\nmov x0,#0\nmov x8,#93\nsvc #0\n.bss\nresults: .skip " + to_string(size) + "\n";
  floating_guest::Assemble("flags_oracle", program, false, arch);
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", "-o", "flags_oracle", "flags_oracle.o"});
  const auto data = floating_guest::Capture({"qemu-aarch64", "-cpu", "max", "flags_oracle"}, size);
  std::vector<Value> results;
  for (std::size_t pos = 0; pos < size; pos += 8)
    results.push_back(floating_guest::Word(data, pos) | (Value{floating_guest::Word(data, pos + 4)} << 32));
  return results;
}

enum class Result { offset, full_width };

string Symbol(std::size_t index, unsigned wrong) {
  return "index" + to_string(index) + "_" + to_string(wrong);
}

void CheckRestores(const Tools& tools, const string& name, Forms forms, std::size_t count,
                   Result kind = Result::offset, const string& arch = "armv8.5-a",
                   const string& profile = "arm64+flagm2") {
  Require(forms.size() == count, name + " inventory: " + to_string(forms.size()));
  const auto results = IndexResults(forms, arch);
  Require(results.size() == forms.size(), name + " missing QEMU results");
  string program;
  bool zero = false, eight = false;
  for (std::size_t i = 0; i < forms.size(); ++i) {
    auto& form = forms[i];
    auto offset = results[i];
    if (kind == Result::full_width) {
      // A wrong bit anywhere in X2, including stale high bits after a W write,
      // changes the address used to save X19.
      offset = 8 * (i % 2);
      form += "\n" + Constant(4, results[i] ^ offset) + "\neor x2,x2,x4";
    }
    Require(offset == 0 || offset == 8, name + " unexpected offset " + to_string(offset) + "\n" + form);
    zero |= offset == 0;
    eight |= offset == 8;
    for (unsigned wrong : {0u, 8u}) {
      const auto body = "sub sp,sp,#16\n" + setup + form + "\nstr x19,[sp,x2]\nmov x19,x0\nldr x19,[sp,#" +
                        to_string(offset ^ wrong) + "]\nadd sp,sp,#16\nret";
      program += floating_guest::Function(Symbol(i, wrong), body);
    }
  }
  Require(zero && eight, name + " missing one stack slot");
  floating_guest::Assemble("flag_indices", program, false, arch);
  const auto rows = floating_guest::Export(tools, "flag_indices.o", name + "-out", 3, profile);
  Require(rows.size() == 2 * forms.size(), name + " restore count");
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    const unsigned wrong = 8 * (i % 2);
    Require(row.at("symbol") == Symbol(i / 2, wrong) &&
            (wrong ? row.value("refused", "") == "unrestored_register" : row.contains("source")),
            name + " " + row.dump() + "\n" + forms[i / 2]);
  }
  std::cout << name << " index differential: " << count << " QEMU offsets and mismatched restores\n";
}

void CheckUnknown(const Tools& tools, const Forms& forms, bool vector) {
  Require(forms.size() == (vector ? 21u : 4u), "unproven index inventory");
  string program;
  for (std::size_t i = 0; i < forms.size(); ++i) {
    const auto body = "sub sp,sp,#16\n" + (vector ? setup : "") + forms[i] +
                      (vector ? "\nldr" : "\nstr") + " x0,[sp,x2]\nadd sp,sp,#16\nret";
    program += floating_guest::Function("lost" + to_string(i), body);
  }
  const string object = vector ? "lost_vectors" : "lost_fields";
  floating_guest::Assemble(object, program, false, vector ? "armv8.5-a+sha3" : "armv8-a");
  const auto rows = floating_guest::Export(tools, object + ".o", vector ? "lost-vector-out" : "lost-field-out",
                                           3, vector ? "arm64+sha3" : "");
  Require(rows.size() == forms.size(), object + " refusal count");
  for (std::size_t i = 0; i < rows.size(); ++i)
    Require(rows.at(i).value("refused", "") == "unproven_stack_index", forms[i] + "\n" + rows.at(i).dump());
}

void FlagIndices(const Tools& tools) {
  Forms forms;
  for (unsigned bits = 0; bits < 16; ++bits)
    for (const auto* cond : {"eq","ne","cs","cc","mi","pl","vs","vc","hi","ls","ge","lt","gt","le","al","nv"})
      forms.push_back("cmp xzr,xzr\nccmp xzr,xzr,#" + to_string(bits) + ",ne\ncsel x2,x8,x9," + cond);
  for (unsigned width : {32u, 64u}) {
    const string r = width == 32 ? "w" : "x";
    const auto sign = Value{1} << (width - 1);
    for (const auto& initial : Forms{"0", "-1", to_string(sign - 1), to_string(sign)})
      for (const auto* op : {"adds", "subs", "adcs", "sbcs", "ands", "bics"})
        for (const auto* cond : {"eq", "cs", "mi", "vs"})
          forms.push_back("mov " + r + "2,#" + initial + "\ncmp xzr,xzr\n" + op + " " + r + "2," + r +
                          "2," + r + "9\ncsel x2,x8,x9," + cond);
  }
  forms.insert(forms.end(), {
      "cmp xzr,xzr\nadc x2,xzr,xzr\nadd x2,x2,#7",
      "cmp xzr,xzr\nsbc x2,x9,xzr",
      "cmp xzr,xzr\ncsinc x2,xzr,xzr,ne\nadd x2,x2,#7",
      "cmp xzr,xzr\ncsinv x2,xzr,xzr,ne\nadd x2,x2,#9",
      "cmp xzr,xzr\ncsneg x2,xzr,x9,ne\nadd x2,x2,#16",
      "cmp xzr,xzr\nccmn x9,#1,#4,eq\ncsel x2,x8,x9,ne",
      "cmp xzr,xzr\nccmp x9,#8,#0,eq\ncsel x2,x8,x9,eq",
      // Distinct NZCV tuples both satisfy GE. Preserve N/V correlation.
      "cmp xzr,xzr\ncbz x0,1f\nccmp xzr,xzr,#9,ne\n1: csel x2,x8,x9,ge",
      "cmp xzr,xzr\ncsel x2,x9,x1,eq",
      "csel w2,w9,w9,ne",
  });
  Forms updates{"cfinv", "axflag", "xaflag", "mov w2,#0x180\nsetf8 w2", "mov w2,#0x8000\nsetf16 w2"};
  for (unsigned mask = 0; mask < 16; ++mask) updates.push_back("rmif x9,#3,#" + to_string(mask));
  for (std::size_t i = 0; i < updates.size(); ++i)
    for (const auto* cond : {"mi", "eq", "cs", "vs"})
      forms.push_back("cmp xzr,xzr\nccmp xzr,xzr,#" + to_string((i + 5) % 16) + ",ne\n" + updates[i] +
                      "\ncsel x2,x8,x9," + cond);
  forms.push_back("cmp xzr,xzr\nsetf8 w1\ncsel x2,x8,x9,cs");
  forms.push_back("cmp xzr,xzr\nrmif x1,#0,#3\ncsel x2,x8,x9,eq");
  for (unsigned bits = 0; bits < 16; ++bits) {
    const auto flags = "mov x3,#" + to_string(bits << 28) + "\nmsr nzcv,x3\n";
    forms.push_back(flags + "mrs x2,nzcv\nlsr x2,x2,#28\nand x2,x2,#8");
    forms.push_back(flags + "csel x2,x8,x9,gt");
  }
  forms.push_back("msr nzcv,xzr\nmrs x2,nzcv");
  forms.push_back("msr nzcv,x1\nmsr nzcv,xzr\ncsel x2,x8,x9,eq");
  forms.push_back("cmp xzr,xzr\nmrs x2,nzcv\nlsr x2,x2,#28\nand x2,x2,#8");
  for (int width : {32, 64}) {
    const string r = width == 32 ? "w" : "x";
    const auto reg = r + "2";
    const auto one = "mov " + reg + ",#1\n";
    const auto eight = "mov " + reg + ",#8\n";
    forms.push_back(one + "bfi " + r + "8," + reg + ",#3,#1\nmov x2,x8\nmov x8,#0");
    forms.push_back(one + "bfi " + reg + "," + reg + ",#3,#1\nand x2,x2,#8");
    forms.push_back(one + "sbfiz " + reg + "," + reg + ",#3,#1\nand x2,x2,#8");
    forms.push_back(eight + "sbfx " + reg + "," + reg + ",#3,#1\nand x2,x2,#8");
    forms.push_back("bfm " + reg + "," + r + "9,#0,#" + to_string(width - 1));
    forms.push_back(eight + "bfxil " + reg + "," + r + "8,#2,#2");
    forms.push_back(one + "lsl " + reg + "," + reg + ",#" + to_string(width - 1) +
                    "\nlsr " + reg + "," + reg + ",#" + to_string(width - 4));
  }
  CheckRestores(tools, "flags", std::move(forms), 593);
  CheckUnknown(tools, {"msr nzcv,xzr\ncbz x0,1f\ncmp xzr,xzr\n1: mrs x2,nzcv",
                       "msr nzcv,x1\nmrs x2,nzcv", "bfi x2,xzr,#3,#1", "ubfx x2,x1,#2,#4"}, false);
}

void ScalarIndices(const Tools& tools) {
  Forms forms;
  for (unsigned bits : {32u, 64u}) {
    const string reg = bits == 32 ? "w" : "x";
    const Operands inputs[]{{0, 0}, {Value{1} << (bits - 1), ~Value{0}}, {Value{0} - 7, 3},
                            {0x0123456789abcdefull, bits}, {0x8877665544332211ull, bits + 1}, {~Value{0}, bits - 1}};
    for (auto [a, b] : inputs) {
      const auto initial = Constant(2, a) + "\n" + Constant(3, b) + "\n";
      const auto unary = " " + reg + "2," + reg + "2";
      const auto binary = unary + "," + reg + "3";
      for (const auto* op : {"lslv","lsrv","asrv","rorv","sdiv","udiv","smax","umax","smin","umin"})
        forms.push_back(initial + op + binary);
      for (const auto* op : {"clz","cls","ctz","cnt","abs","rev","rev16","rbit"})
        forms.push_back(initial + op + unary);
      if (bits == 64) forms.push_back(initial + "rev32" + unary);
      for (const auto* op : {"smax","smin","umax","umin"})
        forms.push_back(initial + op + unary + (op[0] == 's' ? ",#-128" : ",#255"));
      for (const auto* op : {"madd", "msub"})
        for (const auto* acc : {"2", "zr", "5"})
          forms.push_back(initial + Constant(5, 0xfedcba9876543210ull) + "\n" + op + binary + "," + reg + acc);
      if (bits == 64) {
        for (const auto* op : {"smaddl","umaddl","smsubl","umsubl"})
          forms.push_back(initial + op + " x2,w2,w3,x2");
        for (const auto* op : {"smulh", "umulh"}) {
          forms.push_back(initial + op + " x2,x2,x3");
          forms.push_back(initial + op + " x2,x2,x2");
        }
      }
      for (unsigned shift : {0u, 1u, bits - 1})
        forms.push_back(initial + "extr" + binary + ",#" + to_string(shift));
    }
  }
  CheckRestores(tools, "scalar", std::move(forms), 426, Result::full_width, "armv8.5-a+cssc", "arm64+cssc");

  Forms checksums;
  constexpr Operands inputs[]{{0, 0}, {~Value{0}, ~Value{0}}, {0xfeedface12345678ull, 0x8000000000000000ull},
                              {0x12345678, 0x0123456789abcdefull}, {1, 0x100}};
  for (const auto* op : {"crc32", "crc32c"}) {
    for (char size : string("bhwx")) {
      const string data = size == 'x' ? "x" : "w";
      const auto instruction = "\n" + string(op) + size + " w2,";
      for (auto [seed, value] : inputs)
        checksums.push_back(Constant(2, seed) + "\n" + Constant(3, value) + instruction + "w2," + data + "3");
      const auto initial = Constant(2, 0xfedcba9876543210ull) + instruction;
      checksums.push_back(initial + "w2," + data + "2");
      checksums.push_back(initial + "wzr," + data + "2");
      checksums.push_back(initial + "w2," + data + "zr");
    }
  }
  CheckRestores(tools, "checksum", std::move(checksums), 64, Result::full_width, "armv8-a+crc", "arm64+crc");
}

struct Element {
  int bytes;
  char suffix;
};
constexpr Element elements[]{{1, 'b'}, {2, 'h'}, {4, 's'}, {8, 'd'}};

Forms PermutationIndices() {
  const string initial = "movi v0.16b,#8\nfmov v0.d[1],x8\n"
                         "movi v1.16b,#0\nins v1.b[7],w9\nins v1.b[8],w9\nins v1.b[15],w9\n";
  Forms forms;
  for (int width : {8, 16}) {
    // Alternate the overlapping destination and observe each byte of each operand arrangement.
    const auto add = [&](const string& op, const string& shape, int dst, int byte, const string& extra) {
      const auto output = "v" + to_string(dst);
      forms.push_back(initial + op + " " + output + "." + shape + ",v0." + shape + ",v1." + shape + extra +
                      "\numov w2," + output + ".b[" + to_string(byte) + "]");
    };
    for (auto [size, element] : elements) {
      if (size == width) continue;
      const auto shape = to_string(width / size) + element;
      for (const auto* op : {"zip1","zip2","uzp1","uzp2","trn1","trn2"})
        for (int i = 0; i < width; ++i) add(op, shape, i % 2, i, "");
    }
    for (int distance = 0; distance < width; ++distance)
      for (int i = 0; i < width; ++i) add("ext", to_string(width) + "b", distance % 2, i, ",#" + to_string(distance));
  }
  forms.push_back("ins v0.b[8],w9\nzip2 v0.16b,v0.16b,v1.16b\numov w2,v0.b[0]");
  forms.push_back("ins v1.b[5],w9\ntrn2 v1.4s,v0.4s,v1.4s\numov w2,v1.b[5]");
  forms.push_back("ins v0.b[15],w9\next v0.16b,v0.16b,v0.16b,#1\numov w2,v0.b[14]");
  forms.push_back("movi v0.16b,#8\nuzp1 v0.8b,v0.8b,v0.8b\nfmov x2,v0.d[1]");
  forms.push_back("movi v0.16b,#8\ncbz x0,1f\nins v0.b[3],w8\n1: uzp1 v0.16b,v0.16b,v1.16b\numov w2,v0.b[1]");
  return forms;
}

Forms VectorMaskIndices() {
  Forms forms;
  const string initial = "movi v0.16b,#0xa5\nins v0.b[11],w9\n";
  for (const auto* op : {"orr", "bic"})
    for (int bits : {16, 32})
      for (int width : {64, 128})
        for (int shift = 0; shift < bits; shift += 8)
          for (const auto* output : {"d0", "v0.d[1]"})
            forms.push_back(initial + op + " v0." + to_string(width / bits) + (bits == 16 ? "h" : "s") +
                            ",#0x93,lsl #" + to_string(shift) + "\nfmov x2," + output);
  forms.push_back("orr v0.4s,#255,lsl #24\numov w2,v0.b[15]");
  forms.push_back("bic v0.8h,#255,lsl #8\numov w2,v0.b[9]");
  forms.push_back("orr v0.2s,#1\nfmov x2,v0.d[1]");
  for (const auto& op : Forms{"and", "orr", "bic", "orn"}) {
    const int byte = op == "orr" || op == "bic" ? 255 : 0;
    forms.push_back("movi v1.16b,#" + to_string(byte) + "\n" + op + " v0.16b,v0.16b,v1.16b\nfmov x2,d0");
  }
  for (int byte : {0, 255})
    forms.push_back("movi v0.16b,#" + to_string(byte) + "\nmovi v" + (byte ? "1" : "2") +
                    ".16b,#8\nbsl v0.16b,v1.16b,v2.16b\nfmov x2,v0.d[1]");
  forms.push_back("ins v1.b[3],w9\nins v2.b[3],w9\nbsl v0.16b,v1.16b,v2.16b\numov w2,v0.b[3]");
  forms.push_back("fmov d0,x9\nmovi v2.16b,#255\nbcax v0.16b,v0.16b,v1.16b,v2.16b\nfmov x2,d0");
  return forms;
}

Forms VectorLogicIndices() {
  Forms forms;
  const string initial = "movi v0.16b,#0x5a\nmovi v1.16b,#0x87\nmovi v2.16b,#0xb6\n"
                         "ins v0.b[8],w9\nins v1.b[7],w8\nins v2.b[15],w9\n";
  for (const auto* op : {"and", "bic", "orr", "orn", "eor", "bsl", "bit", "bif"}) {
    for (int width : {8, 16}) {
      const auto shape = "." + to_string(width) + "b";
      for (const auto* output : {"d0", "v0.d[1]"})
        forms.push_back(initial + op + " v0" + shape + ",v1" + shape + ",v2" + shape + "\nfmov x2," + output);
    }
  }
  for (int dst : {0, 1, 2}) {
    const auto reg = "v" + to_string(dst);
    for (const auto& output : Forms{"d" + to_string(dst), reg + ".d[1]"}) {
      const auto read = "\nfmov x2," + output;
      for (const auto* op : {"eor3", "bcax"})
        forms.push_back(initial + op + " " + reg + ".16b,v0.16b,v1.16b,v2.16b" + read);
      forms.push_back(initial + "rax1 " + reg + ".2d,v0.2d,v1.2d" + read);
      for (int distance : {0, 1, 8, 31, 63})
        forms.push_back(initial + "xar " + reg + ".2d,v0.2d,v1.2d,#" + to_string(distance) + read);
    }
  }
  forms.push_back("mov w3,#2\nmovi v0.16b,#8\nmovi v1.16b,#0\n"
                  "1: eor v0.16b,v0.16b,v1.16b\nsubs w3,w3,#1\nb.ne 1b\nfmov x2,d0");
  forms.push_back("eor v0.16b,v1.16b,v1.16b\nfmov x2,v0.d[1]");
  forms.push_back("ins v0.b[15],w9\neor3 v0.16b,v1.16b,v0.16b,v1.16b\numov w2,v0.b[15]");
  forms.push_back("ins v1.b[8],w9\nins v1.b[9],w8\nmovi v2.16b,#0\n"
                  "xar v1.2d,v1.2d,v2.2d,#1\numov w2,v1.b[8]");
  return forms;
}

void VectorIndices(const Tools& tools) {
  Forms forms{
      "fmov d0,x9\nfmov v0.d[1],x8\nfmov x2,d0",
      "fmov v0.d[1],x9\nfmov x2,v0.d[1]",
      "fmov v0.d[1],x9\nfmov s0,w9\nfmov x2,v0.d[1]",
      "fmov v0.d[1],x9\nins v0.b[0],w0\nfmov x2,v0.d[1]",
      "fmov s0,w9\nfmov s1,s0\nfmov x2,d1",
      "movi v31.16b,#8\numov w2,v31.b[15]",
      "mov w2,#255\nins v2.b[9],w2\nsmov x2,v2.b[9]\nadd x2,x2,#9",
      "ins v0.b[5],w9\nins v0.b[11],v0.b[5]\numov w2,v0.b[11]",
      "ins v0.b[5],w9\nld1 {v0.b}[6],[sp]\numov w2,v0.b[5]",
      "ins v0.b[5],w9\nins v0.b[4],w1\numov w2,v0.b[5]",
      "fmov d0,x9\ncbz x0,1f\nins v0.b[1],w9\n1: umov w2,v0.b[0]",
      "mov x3,#2\nfmov d0,x9\n1: ins v0.b[2],w1\nsub x3,x3,#1\ncbnz x3,1b\numov w2,v0.b[0]",
      "dup v0.16b,w9\ndup v1.4s,v0.s[3]\numov w2,v1.b[13]",
  };
  for (auto [size, suffix] : elements) {
    const int lanes = 16 / size;
    const string reg = suffix == 'd' ? "x" : "w";
    for (int i = 0; i < lanes; ++i) {
      const auto element = string("v31.") + suffix + "[" + to_string(i) + "]";
      forms.push_back("ins " + element + "," + reg + "9\numov " + reg + "2," + element);
      forms.push_back("dup v31." + to_string(lanes) + suffix + "," + reg + "8\numov " + reg + "2," + element);
    }
  }
  CheckRestores(tools, "vector", std::move(forms), 73);
  CheckRestores(tools, "permutation", PermutationIndices(), 853);
  CheckRestores(tools, "mask", VectorMaskIndices(), 59, Result::full_width, "armv8.5-a+sha3", "arm64+sha3");
  CheckRestores(tools, "logic", VectorLogicIndices(), 84, Result::full_width, "armv8.5-a+sha3", "arm64+sha3");
  const Forms lost{
      "bic v0.8h,#254\numov w2,v0.b[0]",
      "orr v0.4s,#255,lsl #24\numov w2,v0.b[14]",
      "movi v0.16b,#127\nmovi v1.16b,#8\nbsl v0.16b,v1.16b,v2.16b\nfmov x2,d0",
      "ins v1.b[3],w9\nins v2.b[3],w8\nbsl v0.16b,v1.16b,v2.16b\numov w2,v0.b[3]",
      "movi v0.16b,#0\n1: and v2.16b,v0.16b,v1.16b\nins v0.b[0],w9\ncbnz x1,1b\numov w2,v2.b[0]",
      "eor v0.16b,v1.16b,v2.16b\nfmov x2,d0",
      "movi v0.16b,#0\nmovi v1.16b,#8\n1: umov w2,v0.b[0]\neor v0.16b,v0.16b,v1.16b\ncbnz x1,1b",
      "movi v0.16b,#0\nmovi v1.16b,#0\neor3 v0.16b,v0.16b,v1.16b,v2.16b\nfmov x2,d0",
      "ins v1.b[8],w9\nmovi v2.16b,#0\nxar v1.2d,v1.2d,v2.2d,#1\numov w2,v1.b[8]",
      "movi v0.16b,#0\ncbz x0,1f\nins v0.b[0],w9\n1: orr v0.16b,v0.16b,v0.16b\nfmov x2,d0",
      "ins v0.b[8],w9\nzip2 v0.16b,v0.16b,v1.16b\numov w2,v0.h[0]",
      "ins v0.b[1],w9\ntrn2 v0.4s,v0.4s,v1.4s\numov w2,v0.b[1]",
      "ins v0.b[15],w9\next v0.16b,v0.16b,v0.16b,#1\numov w2,v0.b[15]",
      "movi v0.16b,#8\ncbz x0,1f\nins v0.b[3],w8\n1: uzp2 v0.16b,v0.16b,v1.16b\numov w2,v0.b[1]",
      "ins v0.b[1],w9\numov w2,v0.h[0]",
      "fmov d0,x9\nins v0.b[1],w0\nfmov x2,d0",
      "fmov d0,x9\nld1 {v0.b}[0],[sp]\numov w2,v0.b[0]",
      "fmov d0,x9\nldp d1,d0,[sp]\nfmov x2,d0",
      "fmov d0,x9\nld1 {v31.8b,v0.8b},[sp]\nfmov x2,d0",
      "fmov d0,x9\ncbz x0,1f\nins v0.b[0],w8\n1: umov w2,v0.b[0]",
      "fmov d0,x9\n1: umov w2,v0.b[0]\nins v0.b[0],w8\ncbnz x1,1b",
  };
  CheckUnknown(tools, lost, true);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: native_stack_index_execution_test abcd");
  const Tools tools{std::filesystem::absolute(argv[1]).string(), {}, {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "qemu-aarch64", tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  FlagIndices(tools);
  ScalarIndices(tools);
  VectorIndices(tools);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

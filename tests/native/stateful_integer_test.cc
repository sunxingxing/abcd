// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "cli_fixture.h"

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;
using std::to_string;

struct Probe {
  string body;
  std::vector<string> required, excluded;
  bool stateful = true;
  bool scalar = false;
  unsigned shift_width = 0;
  bool uses_count = false;
  enum class ShiftUse { Unchecked, Mask, SignedWord, SignedLong };
  ShiftUse shift_use = ShiftUse::Unchecked;
};

// The body precedes the loop header in physical order. In the third
// layout, only the ordinary exit executes the subtraction before the join.
std::vector<Probe> IntegerProbes() {
  std::vector<Probe> result{
    {"movz x9,#1\nmovk x9,#2,lsl #16\nmovk x9,#3,lsl #32\nmovk x9,#4,lsl #48\nadds x0,x0,x9",
     {"s.x9 = 1125912791875585ull;", "add_flags("}, {" & ~", "value1", "value2", "value3"}},
    {"movn x9,#0\nmovk w9,#1,lsl #16\nadds x0,x0,x9", {"s.x9 = 131071u;"}, {" & ~"}},
    {"mov w9,#1\nmovk x9,#2,lsl #48\nadds x0,x1,x9", {"562949953421313ull"}, {" & ~"}},
    {"mov x9,#3\nadds x1,x0,x9\nmovk x9,#1,lsl #16\nadds x0,x1,x9",
     {"3ull", "65539ull", "add_flags("}, {" & ~"}},
    {"mov w9,#-2\nadd w9,w9,#4\nadds x0,x0,x9", {"s.x9 = 2u;"}, {"4294967294u + "}},
    {"mov w9,#0x1234\nrev w9,w9\nclz w9,w9\nadds x0,x0,x9",
     {"s.x9 = 2u;", "add_flags("}, {"byteswap(", "clz("}},
    {"mov x9,#-2\nsbfx x9,x9,#1,#7\nlsr x9,x9,#60\nadds x0,x0,x9",
     {"s.x9 = 15ull;", "add_flags("}, {" >> "}},
    {"mov x9,#1\nror x9,x9,#3\nadds x0,x0,x9",
     {"s.x9 = 2305843009213693952ull;"}, {"std::rotr("}},
    {"mov x9,#3\nbfi x9,x0,#4,#12\nadds x0,x0,x9", {"add_flags(", " << "}, {}},
    {"mov x9,#3\nbfi x0,x9,#4,#12\nadds x0,x0,x1", {"add_flags(", " & ~"}, {}},
    {"cbz x1,1f\nmov x9,#3\nb 2f\n1: mov x9,#4\n2: movk x9,#7,lsl #16\nadds x0,x0,x9",
     {" & ~", "add_flags("}, {}},
    {"movk x0,#1,lsl #16\nadds x0,x0,x1", {" & ~", "add_flags("}, {}},
    // Compare the entire register, then reduce in the consumer's width.
    {"cbz x1,1f\nmov w9,#13\nb 2f\n1: mov x9,#13\n2: adds x0,x0,x9",
     {"s.x9 = 13ull;", "add_flags("}, {" ? "}},
    {"cbz x1,1f\nmov x9,#1\nb 2f\n1: mov w9,#1\n2: mul x9,x0,x9\nadds x0,x1,x9",
     {"add_flags("}, {" ? ", " * "}},
    {"cbz x1,1f\nmov w9,#-1\nb 2f\n1: mov x9,#-1\n2: and x9,x0,x9\nadds x0,x1,x9",
     {" ? ", " & ", "add_flags("}, {}},
    {"mov x9,#1\nmov x1,#2\n1: mul x0,x9,x0\nadd x0,x0,#1\nmov w9,#1\n"
     "sub x1,x1,#1\ncbnz x1,1b\nadds x0,x0,#7", {"add_flags(", "s.x9 = 1ull;"}, {" * ", "value1"}},
    {"mov x9,#1\nmov x1,#2\n1: mul x0,x9,x0\nadd x0,x0,#1\nmov w9,#2\n"
     "sub x1,x1,#1\ncbnz x1,1b\nadds x0,x0,#7", {"add_flags(", " * ", "value1"}, {}},
    {"mov x9,#1\nudiv x9,x1,x9\nadds x0,x0,x9", {"add_flags("}, {" / "}},
    {"mov w9,#1\nsdiv w9,w1,w9\nadds x0,x0,x9", {"add_flags("}, {"sdiv_wrap_zero"}},
    {"mov x9,#-1\nand x9,x0,x9\nadds x0,x1,x9", {"add_flags("}, {" & "}},
    {"mov w9,#-1\nand x9,x0,x9\nadds x0,x1,x9", {" & ", "add_flags("}, {}},
    {"mov w9,#-1\norr w9,w9,w0\nadds x0,x1,x9", {"add_flags("}, {" | "}},
    {"mov x9,#-1\neon x9,x1,x9\nadds x0,x0,x9", {"add_flags("}, {" ^ ~"}},
    {"mov x9,#-1\norn x9,x1,x9\nadds x0,x0,x9", {"add_flags("}, {" | ~"}},
    {"mov x9,#-1\nbic x9,x1,x9\nadds x0,x0,x9", {"add_flags("}, {" & ~"}},
    // One does not cancel an addend or a widening signed conversion.
    {"mov x9,#1\nmadd x9,x1,x9,x0\nadds x0,x0,x9", {" * ", "add_flags("}, {}},
    {"mov w9,#1\nsmull x9,w9,w1\nadds x0,x0,x9", {" * ", "add_flags("}, {}},
    // A W write and an X write both clear the full register. The widest
    // storage owner can be the second arm or a later loop backedge.
    {"cbz x1,1f\nmov w9,#0\nb 2f\n1: mov x9,#0\n2: mul x9,x0,x9\nadds x0,x1,x9",
     {"s.x9 = 0ull;", "add_flags(s, input1, 0ull);"}, {" * ", " ? ", " + 0ull"}},
    {"cbz x1,1f\nmov w9,#0\nmov x1,#4\nb 2f\n1: mov x9,#0\nmov x1,#5\n"
     "2: adds x0,x0,x9\neor x0,x0,x1",
     {"s.x9 = 0ull;", "add_flags(", " ? "}, {" ? 0ull : 0u", " + 0ull"}},
    {"mov x9,#0\ncbz x1,1f\nmov w9,#0\n1: mul x9,x0,x9\nadds x0,x1,x9",
     {"add_flags("}, {" * "}},
    {"mov w9,#0\nmov x1,#2\n1: mul x0,x0,x9\nadd x0,x0,#1\nmov x9,#0\n"
     "sub x1,x1,#1\ncbnz x1,1b\nadds x0,x0,#7",
     {"add_flags("}, {" * "}},
    // A nonzero high half, a bypass carrying the original input and a
    // nonzero backedge must each veto the whole-register zero proof.
    {"cbz x1,1f\nmov w9,#0\nb 2f\n1: mov x9,#0x100000000\n2: mul x9,x0,x9\nadds x0,x1,x9",
     {" * ", "add_flags("}, {}},
    {"cbz x0,1f\nmov x1,#0\n1: mul x9,x1,x1\nadds x0,x0,x9",
     {" * ", "add_flags("}, {}},
    {"mov w9,#0\nmov x1,#2\n1: mul x0,x0,x9\nadd x0,x0,#1\nmov x9,#3\n"
     "sub x1,x1,#1\ncbnz x1,1b\nadds x0,x0,#7",
     {" * ", "add_flags("}, {}},
    // The live flag writer consumes the reduced value, and the guest
    // snapshot checks that X9 is still published at its original width.
    {"mov x9,#0\nmul x9,x0,x9\nadds x0,x1,x9",
     {"s.x9 = 0ull;", "add_flags("}, {" * "}},
    {"mov w9,#0\nmsub w9,w9,w0,w1\nadds x0,x0,x9",
     {"add_flags("}, {" * "}},
    {"mov w9,#0\numaddl x9,w0,w9,x1\nadds x0,x0,x9",
     {"add_flags("}, {" * "}},
    {"mov x9,#0\nand x9,x9,x0\neor x9,x9,x1\nadds x0,x0,x9",
     {"add_flags("}, {" & ", " ^ "}},
    {"mov w9,#0\nudiv w9,w1,w9\nadds x0,x0,x9",
     {"s.x9 = 0u;", "add_flags("}, {" / "}},
    {"mov x9,#0\nsdiv x9,x9,x1\nadds x0,x0,x9",
     {"s.x9 = 0ull;", "add_flags("}, {"sdiv_wrap_zero"}},
    {"mov x9,#0\numulh x9,x1,x9\nadds x0,x0,x9",
     {"s.x9 = 0ull;", "add_flags("}, {"unsigned_multiply_high"}},
    {"mov x9,#0\nsmulh x9,x9,x1\nadds x0,x0,x9",
     {"s.x9 = 0ull;", "add_flags("}, {"signed_multiply_high"}},
    {"mov x9,#0\nbic x9,x1,x9\nadds x0,x0,x9",
     {"add_flags("}, {" & ~"}},
    {"mov x9,#0\nsub x9,x9,x1\nadds x0,x0,x9",
     {"0ull - ", "add_flags("}, {}},
    {"mov x9,#0\nadd x9,x9,x1,lsl #3\nadds x0,x0,x9",
     {" << 3", "add_flags("}, {}},
    {"mov x9,#0\ncbz x1,1f\nmov x9,#3\n1: mul x9,x0,x9\nadds x0,x1,x9",
     {" * ", "add_flags("}, {}},
    // Read the same immutable word through a copy and a wider register
    // view. Both physical writes and the carry out remain observable.
    {"mov w9,#-1\nmov w1,w9\nadds x0,x0,x1",
     {"s.x9 = 4294967295u;", "s.x1 = 4294967295u;", "add_flags("},
     {"value1", "value2"}},
    {"mov x9,#7\nadd x0,x0,x9\nmov x9,#11\nadds x0,x0,x9",
     {"7ull", "11ull", "add_flags("}, {"const u64 value1 =", "const u64 value3 ="}},
    // Separate definitions require the selector, even for two literals.
    {"cbz x1,1f\nmov x9,#7\nb 2f\n1: mov x9,#11\n2: adds x0,x0,x9",
     {"(input1 == 0) ? 11ull : 7ull;", "s.x9 = value2;", "add_flags("}, {}},
    {"mov x1,#4\nb 2f\n1: add x0,x0,#1\nsub x1,x1,#1\n2: cbnz x1,1b\nadds x0,x0,#9",
     {"while (countdown1 != 0)", "--countdown1;", "s.x1 = countdown1;", "u64& inout0"},
     {"goto ", "block_", "break;"}},
    {"mov x1,#4\nb 2f\n1: add x0,x0,#1\nsub x1,x1,#1\ncbz x0,3f\n2: cbnz x1,1b\n3: adds x0,x0,#9",
     {"while (countdown1 != 0)", "--countdown1;", "s.x1 = countdown1;", "break;", "inout0 == 0"},
     {"goto ", "block_"}},
    {"mov x1,#4\nb 2f\n1: add x0,x0,#1\nsub x1,x1,#1\ncbz x0,3f\n2: cbnz x1,1b\n"
     "sub x0,x0,#5\n3: adds x0,x0,#9",
     {"for (;;)", "break;", "inout0 - 5ull", "continue;"}, {"goto ", "block_"}},
    {"mov x1,#4\n1: cbz x1,2f\nadd x0,x0,x1\nsub x1,x1,#1\nb 1b\n2: adds x0,x0,#9",
     {"while (countdown1 != 0)", "--countdown1;", "s.x1 = countdown1;"}, {"goto "}},
    {"mov x1,#4\n1: cbz x1,2f\nsub x1,x1,#1\nsub x1,x1,#1\nb 1b\n2: adds x0,x0,#9",
     {"while ("}, {"countdown"}},
    {"mov x1,#4\nb 2f\n1: add x0,x0,#1\nsub x1,x1,#2\n2: cbnz x1,1b\nadds x0,x0,#9",
     {"while ("}, {"countdown"}},
    {"clz w0,w0\nadd x0,x0,x1\ncmp x0,x1\nrev x0,x0\nsub x0,x0,x1",
     {"const u32 value1", "const u64 value2 = u64(value1) + input1;",
      "sub_flags(s, value2, input1);", "const u64 value4 = byteswap(value2);",
      "return value4 - input1;"},
     {"scalar_", "byteswap(s.x0)", "sub_flags(s, s.x0", "value3", "s.x0 = value2;"}},
  };
  // Shift before combining, including the sign bit and aliased Rd/Rm.
  for (const string reg : {"w", "x"}) {
    const string distance = reg == "w" ? "31" : "63";
    const string view = reg == "w" ? "u32(int(" : "u64(static_cast<long long>(";
    const string operands = reg + "9," + reg + "0,";
    const string consume = "\nadds " + reg + "0," + reg + "9," + reg + "1";
    result.push_back({"ror " + operands + "#" + distance + consume,
                      {"std::rotr(", ", " + distance + ")"}, {" << "}});
    result.push_back({"extr " + operands + reg + "1,#7" + consume,
                      {" << ", " >> 7)"}, {"std::rotr("}});
    for (unsigned shift : {1u, 7u, reg == "w" ? 31u : 63u}) {
      const auto amount = to_string(shift);
      const auto complement = to_string((reg == "w" ? 32u : 64u) - shift);
      result.push_back({"extr " + operands + reg + "zr,#" + amount + consume,
                        {" << " + complement + ")"}, {" >> ", " | ", "std::rotr("}});
      result.push_back({"extr " + reg + "9," + reg + "zr," + reg + "0,#" + amount + consume,
                        {" >> " + amount + ")"}, {" << ", " | ", "std::rotr("}});
    }
    result.push_back({"extr " + operands + reg + "1,#0" + consume,
                      {"add_flags("}, {"std::rotr(", " >> 0)", " << "}});
    result.push_back({"ror " + reg + "0," + reg + "0,#1\nadds x0,x0,x1",
                      {"std::rotr(", ", 1)"}, {" << "}});
    result.push_back({"asr " + operands + "#" + distance + consume,
                      {view, " >> " + distance + ")", "sign_mask"}, {" ^ 1u"}});
    result.back().shift_use = Probe::ShiftUse::Mask;
    result.push_back({"asr " + operands + "#7" + consume,
                      {view, " >> 7)"}, {"sign_mask"}});
    result.back().shift_use = reg == "w" ? Probe::ShiftUse::SignedWord : Probe::ShiftUse::SignedLong;
    result.push_back({"sbfx " + operands + "#7,#1" + consume,
                      {" >> 7", " & 1u"}, {"sign_mask", view}});
    result.push_back({"lsr " + operands + "#" + distance + consume,
                      {" >> " + distance}, {"sign_mask", view}});
    const string args = reg + "0," + reg + "1," + reg + "0,";
    for (const string shift : {"lsl", "lsr", "asr", "ror"}) {
      const string op = shift == "ror" ? "eor " : "adds ";
      const string token = shift == "ror" ? "std::rotr(" : shift == "asr"
          ? (reg == "w" ? "u32(int(" : "u64(static_cast<long long>(")
          : (shift == "lsl" ? " << " : " >> ") + distance + ")";
      const string instruction = op + args + shift + " #";
      result.push_back({instruction + distance + "\nadds x0,x0,x1",
                        {token, "add_flags("}, {"lsl(", "lsr(", "asr(", " ror("}});
      if (shift == "asr") result.back().shift_use = Probe::ShiftUse::Mask;
      // No later flag writer may hide a bad carry or overflow from ADDS.
      if (shift != "ror")
        result.push_back({instruction + "5", {"add_flags(", shift == "lsl" ? " << 5)" : " >> 5)"},
                          {"lsl(", "lsr(", "asr("}});
      if (shift == "asr")
        result.back().shift_use = reg == "w" ? Probe::ShiftUse::SignedWord : Probe::ShiftUse::SignedLong;
    }
  }
  // ASRV preserves the sign bit for every count, including counts
  // above the operation width. Neither register is an ABI input.
  result.push_back({"mov w0,#0x80000000\nasrv w0,w0,w1\nlsr w0,w0,#31",
                    {"return 1u;", "() {"}, {"input1", "s.x1", "asr_masked"}, false, true});
  result.push_back({"mov x0,#0x8000000000000000\nasrv x0,x0,x1\nlsr x0,x0,#63",
                    {"return 1ull;", "() {"}, {"input1", "s.x1", "asr_masked"}, false, true});
  // The low five count bits suffice for W even when value and count alias.
  result.push_back({"orr x0,x1,#31\nlslv w0,w0,w0\nlsr w0,w0,#31",
                    {"return 1u;", "() {"}, {"input1", "s.x1", " << "}, false, true});
  // Varying the count cannot affect the sign, but can change the bit
  // below it. A separate use of the count must also keep the input live.
  for (const unsigned bits : {32u, 64u}) {
    const string r = bits == 32 ? "w" : "x";
    const string args = r + "0," + r + "0," + r + "1";
    const string shift = "asrv " + args + "\nlsr " + r + "0," + r + "0,#";
    const string sign = shift + to_string(bits - 1);
    const string mask = " & " + to_string(bits - 1) + ")";
    result.push_back({sign, {" >> " + to_string(bits - 1)}, {"input1", "s.x1", mask}, false, true, bits});
    result.push_back({shift + to_string(bits - 2), {mask, "input1"}, {"asr_masked"}, false, true, bits, true});
    result.push_back({"rorv " + args, {"std::rotr(", mask}, {"ror_masked"}, false, true, bits, true});
    result.push_back({sign + "\neor w0,w0,w1", {"input1", " ^ "}, {"asr_masked"}, false, true});
    // Branch on the data, not the count. Only the second diamond
    // observes a bit which can vary with the shift distance.
    const string branch = "tbz w0,#0,1f\n" + sign + "\nb 2f\n1: ";
    result.push_back({branch + "mov " + r + "0,#5\n2: nop",
                      {" >> " + to_string(bits - 1)}, {"input1", "s.x1", mask}, false, true, bits});
    result.push_back({branch + shift + to_string(bits - 2) + "\n2: nop",
                      {mask}, {"asr_masked"}, false, true, bits, true});
  }
  result.push_back({"sbfx x0,x0,#32,#8\nasrv x0,x0,x1\nlsr x0,x0,#63",
                    {" >> 63"}, {"input1", "s.x1", "asr_masked"}, false, true, 64});
  // A shifted contribution starts immediately above or at the sign
  // bit. Only the former permits the second argument to disappear.
  for (const string op : {"add", "sub", "orr", "eor", "bic"}) {
    const auto start = op + " x0,x0,x1,lsl #";
    result.push_back({start + "16\nsxth x0,w0", {"short("}, {"input1", "s.x1", " << 16"}, false, true});
    result.push_back({start + "15\nsxth x0,w0", {"short(", "input1", " << 15"}, {}, false, true});
  }
  // CMP is the final consumer of the first result. One layout bypasses
  // the flag update, but both paths overwrite the register before RET.
  result.push_back({"add x0,x0,x1\ncmp x0,x1\nmov x0,x1",
                    {"sub_flags(s, value1,"}, {"s.x0 = value1;"}});
  result.push_back({"add x0,x0,x1\ncbz x1,1f\ncmp x0,x1\n1: mov x0,x1",
                    {"sub_flags(s, value1,"}, {"s.x0 = value1;"}});
  // Keep the full register result and NZCV observable. Cross the sign
  // boundary in both widths, including identical W inputs with different
  // high halves, and distinguish signed overflow from the sign bit.
  constexpr const char* conditions[]{"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc",
                                     "hi", "ls", "ge", "lt", "gt", "le"};
  constexpr const char* tests[]{" == ", " != ", " >= ", " < ", " < 0", " >= 0", "(s.v)", "(!s.v)",
                                " > ", " <= ", " >= ", " < ", " > ", " <= "};
  constexpr const char* logical[]{" == 0", " != 0", "(false)", "(true)", " < 0", " >= 0",
                                  "(false)", "(true)", "(false)", "(true)", " >= 0", " < 0",
                                  " > 0", " <= 0"};
  for (const string reg : {"w", "x"}) {
    const string operands = reg + "0," + reg + "0," + reg + "1\n";
    const string signed_result = reg == "w" ? "int(value" : "static_cast<long long>(value";
    result.push_back({"adds " + operands + "csel x9,x0,x1,mi\ncsneg x0,x9,x1,pl",
                      {signed_result, " < 0) ? ", " >= 0) ? "}, {"s.n", "s.v", "(input0 + input1)"}});
    result.push_back({"subs " + operands + "ccmp x0,x1,#4,mi\ncsel x0,x0,x1,eq",
                      {signed_result, " < 0)", "set_nzcv(s, 4u);", "(s.z) ? "}, {"s.n"}});
    result.push_back({"ands " + operands + "csel x9,x0,x1,gt\nadc x0,x9,x1",
                      {signed_result, " > 0) ? ", " + (false)"}, {"s.n", "s.c", "s.z"}});
    for (const string instruction : {"adds ", "subs ", "ands ", "bics "}) {
      const bool logical_result = instruction == "ands " || instruction == "bics ";
      for (const string condition : {"mi", "pl", "gt", "le"}) {
        if (!logical_result && (condition == "gt" || condition == "le")) continue;
        // The 64-bit arithmetic return has separate publication storage.
        // Its immutable inputs still prove the comparison.
        const string expression = reg == "w" ? "int(value" :
            logical_result ? "static_cast<long long>(value" :
            instruction == "adds " ? "static_cast<long long>(input0 + input1)" :
                                     "static_cast<long long>(input0 - input1)";
        result.push_back({instruction + operands + "b." + condition + " 1f\nadd x0,x0,#3\n1: nop",
                          {expression, " 0)"},
                          {"s.n", "s.v", "s.z"}});
      }
    }
    const string add = "cmn " + reg + "0," + reg + "1\n";
    const string width = reg == "w" ? "0u" : "0ull";
    for (const string condition : {"hs", "lo", "eq", "ne"}) {
      const string relation = condition == "hs" ? " > (~" : condition == "lo" ? " <= (~" :
                              condition == "eq" ? " == (" : " != (";
      result.push_back({add + "csel x0,x0,x1," + condition,
                        {"add_flags(s,", relation + width + " - "}, {"s.z", "s.c"}});
    }
    result.push_back({add + "adc x0,x0,x1", {" > (~" + width + " - "}, {"s.c"}});
    result.push_back({add + "sbc x0,x0,x1", {" <= (~" + width + " - "}, {"s.c"}});
    result.push_back({"cmn " + reg + "0,#1\ncsel x0,x0,x1,eq",
                      {reg == "w" ? " == 4294967295u" : " == 18446744073709551615ull"}, {"s.z"}});
    result.push_back({"cmn " + reg + "0,#2\ncsel x0,x0,x1,hs",
                      {reg == "w" ? " > 4294967293u" : " > 18446744073709551613ull"}, {"s.c"}});
    for (unsigned i = 8; i < std::size(conditions); ++i) {
      const string select = string("csel x0,x0,x1,") + conditions[i];
      const string op = i % 2 ? " <= " : " > ";
      const string join = i % 2 ? " || " : " && ";
      result.push_back({add + select, {"add_flags(s,", op, (i == 10 || i == 11) ? "~" : join},
                        {"s.c", "s.z", "s.n", "s.v", " > (~"}});
      const string threshold = i >= 10 ? (reg == "w" ? "-3" : "-3ll")
                                       : (reg == "w" ? "4294967293u" : "18446744073709551613ull");
      result.push_back({"cmn " + reg + "0,#3\n" + select,
                        {"add_flags(s,", tests[i] + threshold}, {"s.c", "s.z", "s.n", "s.v", " && ", " || "}});
      result.push_back({"cmn " + reg + "0," + reg + "1,lsl #1\n" + select,
                        {op, " << 1)"}, {"s.c", "s.z", "s.n", "s.v"}});
    }
    result.push_back({"cmn " + reg + "0,#0\ncsel x0,x0,x1,hi", {"(false)"}, {"s.c", "s.z"}});
    result.push_back({"cmn " + reg + "0,#0\ncsel x0,x0,x1,ls", {"(true)"}, {"s.c", "s.z"}});
    result.push_back({"cbz x1,1f\n" + add + "1: csel x0,x0,x1,hi", {"s.c && !s.z"}, {" > (~"}, false});
    result.push_back({add + "csel x0,x0,x1,vs", {"s.v"}, {" > (~"}});
    result.push_back({"cmn " + reg + "0," + reg + "1,lsl #1\ncsel x0,x0,x1,hs",
                      {"add_flags(s,", " > (~" + width + " - (", " << 1)"}, {"s.c"}});
    result.push_back({"cbz x1,1f\ncmn " + reg + "0," + reg + "1,lsl #1\n1: csel x0,x0,x1,hs",
                      {"add_flags(s,", "s.c"}, {" > (~"}, false});
    result.push_back({"cmp " + reg + "0," + reg + "1,asr #7\ncsel x0,x0,x1,lt",
                      {"sub_flags(s,", " < ", " >> 7)"}, {"s.n", "s.v"}});
    result.push_back({"cmp " + reg + "0," + reg + "1,lsr #3\nadc x0,x0,x1",
                      {"sub_flags(s,", " >= ", " >> 3)"}, {"s.c"}});
    result.push_back({"bics " + reg + "zr," + reg + "0," + reg + "1,ror #5\ncsel x0,x0,x1,ne",
                      {"logical_flags(s,", " & ~std::rotr(", ") != 0"}, {"s.z"}});
    for (const string extension : {"uxtb", "uxth", "uxtw", "sxtb", "sxth", "sxtw"}) {
      for (const string distance : {"", " #4"}) {
        const string args = reg + "0,w1," + extension + distance;
        result.push_back({"cmp " + args + "\ncsel x0,x0,x1,lt",
                          {"sub_flags(s,", " < "}, {"s.n", "s.v"}});
        result.push_back({"cmn " + args + "\ncsel x0,x0,x1,hs",
                          {"add_flags(s,", " > (~" + width + " - "}, {"s.c"}});
      }
    }
    result.push_back({"cbz x1,1f\ncmp " + reg + "0,w1,sxth #2\n1: csel x0,x0,x1,lo",
                      {"sub_flags(s,", "short(", "!s.c"}, {" < "}, false});
    result.push_back({"cbz x1,1f\n" + add + "1: csel x0,x0,x1,hs",
                      {"s.c"}, {" > (~"}, false});
    // Every path overwrites Rd, but the last NZCV update survives.
    // Exercise both planners and both carry inputs, including narrow
    // arithmetic where bit 31 and bit 63 disagree.
    for (const string op : {"adds", "subs", "ands", "bics", "adcs", "sbcs"}) {
      const string effect = op == "adds" ? "add_flags(s," : op == "subs" ? "sub_flags(s," :
                            op == "ands" || op == "bics" ? "logical_flags(s," : "add_carry_flags(s,";
      const auto update = op + " " + reg + "0," + reg + "0," + reg + "1\n";
      const bool carry = op == "adcs" || op == "sbcs";
      for (const string prefix : {"", "cbz x1,1f\n"})
        result.push_back({prefix + update + "1: mov x0,x1", {effect},
                          {"s.x0 = u32(", "s.x0 = add_carry_flags(", "s.x0 = input0 ", "value1 =", "value2 ="},
                          !carry});
    }
    for (const string op : {"adc", "sbc", "adcs", "sbcs"}) {
      const auto update = op + " " + reg + "0," + reg + "0," + reg + "1";
      const string compare = "cmp " + reg + "0," + reg + "1\n";
      const string relation = op == "sbc" ? " < " : " >= ";
      result.push_back({compare + update, {"sub_flags(s,", "(input0" + relation + "input1)"}, {"s.c"}});
      const string other = reg == "w" ? "x" : "w";
      const string guard = other == "w" ? "(u32(input0)" + relation + "u32(input1))"
                                         : "(input0" + relation + "input1)";
      result.push_back({"cmp " + other + "0," + other + "1\n" + update, {guard}, {"s.c"}});
      result.push_back({"cbz x1,1f\n" + compare + "1: " + update,
                        {"sub_flags(s,", "s.c"}, {"effect_"}, false});
    }
    for (const string op : {"ccmp", "ccmn"}) {
      const string compare = "cmp " + reg + "0," + reg + "1\n";
      const string guarded = op + " " + reg + "1,";
      const string effect = op == "ccmp" ? "sub_flags(s," : "add_flags(s,";
      for (const auto& rhs : {reg + "0", string("#31")}) {
        const string update = guarded + rhs + ",#10,hs\n";
        const string select = "csel x0,x0,x1,eq";
        result.push_back({compare + update + select,
                          {"if (", " >= ", effect, "set_nzcv(s, 10u);", "(s.z) ? "},
                          {"if (s.c)", "s.x0 = input0;"}});
        // A bypass leaves the incoming carry live on one edge.
        result.push_back({"cbz x1,1f\n" + compare + "1: " + update + select,
                          {"if (s.c)", effect, "set_nzcv(s, 10u);"}, {"effect_"}, false});
      }
      // The initial select preserves the comparison while changing X0.
      // The next guard must see the conditional result or its fallback.
      result.push_back({compare + "csel x0,x0,x1,ne\n" + guarded + reg + "0,#4,lo\n" +
                        "ccmp " + reg + "0,#0,#2,eq\ncsel x0,x1,x0,hs",
                        {"input0", "input1", " < ", "if (s.z)", "set_nzcv(s, 4u);",
                         "set_nzcv(s, 2u);", "(s.c) ? "}, {"if (!s.c)"}});
    }
    for (unsigned i = 0; i < std::size(conditions); ++i) {
      Probe probe{"cmp " + reg + "0," + reg + "1\ncsel x0,x0,x1," + conditions[i],
                  {"sub_flags(", tests[i], " ? "}, {}};
      if (i >= 10 || i == 4 || i == 5)
        probe.required.push_back(reg == "w" ? "int(" : "static_cast<long long>(");
      if (i != 6 && i != 7) probe.excluded = {"s.c", "s.z", "s.v", "s.n"};
      result.push_back(std::move(probe));
      const string select = string("\ncsel x0,x0,x1,") + conditions[i];
      for (const string mask : {"tst " + reg + "0," + reg + "1",
                                "bics " + reg + "9," + reg + "0," + reg + "1,ror #3"})
        result.push_back({mask + select, {"logical_flags(s,", logical[i], " ? "},
                          {"s.c", "s.z", "s.v", "s.n"}});
      if (i == 4 || i == 5)
        result.push_back({"cmn " + reg + "0," + reg + "1,lsl #1" + select,
                          {"add_flags(s,", " + ", tests[i]}, {"s.n", "s.v"}});
    }
    result.push_back({"cbz x1,1f\ntst " + reg + "0," + reg + "1\n1: csel x0,x0,x1,vs",
                      {"logical_flags(s,", "(s.v)"}, {"(false)"}, false});
  }
  // Reusing X0 does not change the original immutable comparison.
  result.push_back({"cmp x0,x1\nadc x0,x0,x1\nsbc x0,x0,x1\ncsel x0,x0,x1,hs",
                    {" + (input0 >= input1)", " - (input0 < input1)", "(input0 >= input1) ? "},
                    {"s.c"}});
  // ADCS writes a new carry. The second consumer cannot use CMP again.
  result.push_back({"cmp x0,x1\nadcs x0,x0,x1\nsbc x0,x0,x1",
                    {"add_carry_flags(s,", "(input0 >= input1)", " + s.c"}, {"(input0 < input1)"}});
  for (const string select : {"csinc", "csinv", "csneg"})
    result.push_back({"cmp x0,#1\n" + select + " x0,x0,x1,ne",
                      {"sub_flags(", " != 1ull", " ? "}, {"s.z"}});
  // The first choice overwrites X0. Every following test must still
  // compare the original inputs, including when signedness changes.
  result.push_back({"cmp x0,x1\ncsel x0,x0,x1,hs\ncsinc x0,x0,x1,ne\n"
                    "csinv x0,x0,x1,lt\ncsneg x0,x0,x1,hi",
                    {"input0 >= input1", "input0 != input1",
                     "static_cast<long long>(input0) < static_cast<long long>(input1)",
                     "input0 > input1"}, {"s.c", "s.z", "s.n", "s.v"}});
  result.push_back({"cmp x0,x1\ncsel x0,x0,x1,lo\nb.eq 1f\nadd x0,x0,#3\n1: add x0,x0,#1",
                    {"input0 < input1", "input0 != input1"}, {"s.c", "s.z"}});
  // A new flag source invalidates the previous comparison even when
  // a second select consumes the same condition code.
  result.push_back({"cmp x0,x1\ncsel x0,x0,x1,ne\ncmp x1,#1\ncsel x0,x0,x1,ne",
                    {"input0 != input1", "input1 != 1ull"}, {"s.z"}});
  // Both inputs survive to the branch, even without entry snapshots.
  result.push_back({"cmp x0,x1\nb.hs 1f\nadd x0,x0,#3\n1: nop",
                    {"sub_flags(s, s.x0, s.x1)", "if (s.x0 < s.x1)"}, {"if (!s.c)"}, false});
  // Both arms define the result. Rendering fallthrough must invert
  // the relation without changing its unsigned interpretation.
  result.push_back({"cmp x0,x1\nb.hs 1f\nadd x0,x1,#3\nb 2f\n1: sub x0,x1,#2\n2: nop",
                    {"sub_flags(", " < ", "if ("}, {"s.c"}});
  // A single guard owns its parentheses. The leaf direction is independent
  // of the orientation of a surrounding short-circuit group.
  result.push_back({"cbz x0,1f\nadd x0,x0,#3\ncbz x1,2f\nsub x0,x0,x1\nb 2f\n1: ret\n2: add x0,x0,#5",
                    {"if (result == 0) {", "    return result;"}, {"goto ", "block_", "} else {"}, false, true});
  const string loops = "mov x1,#2\n1: cbz x1,4f\nmov x0,#2\n2: cbz x0,3f\nb.eq 4f\n";
  const string latch = "sub x0,x0,#1\nb 2b\n3: sub x1,x1,#1\nadd x0,x0,#5\nb 1b\n4: ";
  result.push_back({loops + "b.mi 4f\n" + latch + "adds x0,x0,#9",
                    {"[&] {", "while (", "(s.z) || (s.n)", "}();", "add_flags("},
                    {"goto ", "block_", "break;"}, false});
  result.push_back({"mov x1,#3\n1: cbz x1,9f\n2: tbz x1,#0,4f\n3: tbz x1,#1,5f\nb.eq 9f\n"
                    "sub x1,x1,#2\nb 3b\n5: sub x1,x1,#1\nadd x0,x0,#2\nb 2b\n"
                    "4: mov x1,#0\nadd x0,x0,#3\nb 1b\n9: adds x0,x0,#9",
                    {"[&] {", "        while (", "}();"}, {"goto ", "block_"}, false});
  result.push_back({loops + latch + "nop", {"    while (", "if (s.z) return;"}, {"goto ", "break;"}, false});
  result.push_back({loops + latch + "adds x0,x0,#9", {"[&] {", "while (", "if (s.z)", "}();"},
                    {"goto ", "block_", "break;"}, false});
  result.push_back({loops + "b.mi 3f\n" + latch + "adds x0,x0,#9",
                    {"[&] {", "break;", "if (s.z)", "if (s.n)", "}();"}, {"goto ", "block_"}, false});
  result.push_back({"b.mi 1f\nadd x0,x0,#3\ncbz x0,1f\ncbz x1,2f\n1: tbz x0,#3,2f\nsub x0,x0,#1\n2: nop",
                    {"    if (", " && ", ") return;", "\n  }\n  if ((u32(s.x0) & 8u) != 0)"},
                    {"goto ", "if (!("}, false});
  result.push_back({"add x0,x0,#1\ncbz x0,1f\nsub x0,x0,#1\n1: eor x0,x0,x1",
                    {"value1 = result + 1ull;", "value1 != 0", "result = value1 ^ input1;"},
                    {"if (result != 0)"}, false, true});
  result.push_back({"add w0,w1,#1\ncbz x0,1f\nmov w0,#7\nret\n1: mov w0,#9",
                    {"const u32 value1 = input1 + 1u;", "u64(value1) != 0", "return result;"},
                    {"input0"}, false, true});
  result.push_back({"add x0,x1,#1\ncbnz x0,1f\nmov x0,#3\n1: nop",
                    {"result = input1 + ", "result == 0", "return result;"}, {"u64 value"}, false, true});
  // Each input flag tuple is exercised, including the cases where only
  // one side of a compound unsigned or signed condition holds.
  constexpr const char* inverse[]{"!s.z", "s.z", "!s.c", "s.c", "!s.n", "s.n", "!s.v", "s.v",
                                  "!s.c || s.z", "s.c && !s.z", "s.n != s.v", "s.n == s.v",
                                  "s.z || s.n != s.v", "!s.z && s.n == s.v"};
  static_assert(std::size(inverse) == std::size(conditions));
  for (unsigned i = 0; i < std::size(conditions); ++i)
    result.push_back({string("b.") + conditions[i] + " 1f\nadd x0,x0,#3\n1: nop",
                      {string("if (") + inverse[i] + ")"}, {"if (!("}, false});
  // The zero-trip path must retain X9. Otherwise the final iteration
  // publishes X9 once, before its post-loop use.
  for (const string width : {"x", "w"})
    result.push_back({"and x1,x1,#15\ncbz x1,2f\n1: eor " + width + "9," + width +
                      "0," + width + "0,lsr #7\nsubs x1,x1,#1\nadd x0,x9,x1\n"
                      "b.ne 1b\nadd x0,x9,#3\n2:",
                      {"do {", "} while (", "s.x9 = value"}, {"goto "}, width == "x"});
  // The latch itself reads X9. Iterations use the current SSA value even
  // when the old architectural slot contains an all-ones sentinel.
  for (const string branch : {"cbnz x9,1b", "cbz w9,1b", "tbnz w9,#0,1b", "tbz x9,#0,1b"})
    result.push_back({"and x1,x1,#15\ncbz x1,2f\n1: sub x9,x1,#1\nadd x0,x0,x9\n"
                      "mov x1,x9\n" + branch + "\nadd x0,x0,x9\n2:",
                      {"do {", "} while (", "s.x9 = value", "s.x0 = value"},
                      {"goto ", "while (s.x9", "while ((s.x9"},
                      false});
  // The second write replaces the first and also feeds the latch.
  // Read the first value separately so dead assignment removal cannot
  // turn this into a single-definition loop.
  for (const string width : {"x", "w"})
    for (const string branch : {"cbnz x9,1b", "tbnz w9,#0,1b"})
      result.push_back({"and x1,x1,#15\ncbz x1,2f\n1: eor x9,x0,x1\nadd x0,x9,x0\nsub " +
                        width + "9," + width + "1,#1\nmov x1,x9\n" + branch + "\nadd x0,x0,x9\n2:",
                        {"do {", "} while (", "s.x9 = value", "s.x1 = value1;"},
                        {"goto ", "while (s.x9", "while ((s.x9"}, false});
  // The condition consumes the new counter. The flag helper must see
  // the old one, including for the final subtraction and the zero bypass.
  for (const string width : {"w", "x"}) {
    const auto counter = width + "9";
    result.push_back({"ands " + counter + "," + width + "1,#15\nb.eq 2f\n"
                      "1: add x0,x0,x9\nsubs " + counter + "," + counter + ",#1\nb.ne 1b\n2:",
                      {"sub_flags(s, countdown", "--countdown", "while (countdown"},
                      {"goto ", "while (s.z", "while (!s.z"}});
  }
  result.push_back({"mov x9,#4\n1: add x0,x0,x9\nsubs x9,x9,#2\nb.ne 1b",
                    {"sub_flags(", "while ("}, {"--countdown", "goto "}});
  result.push_back({"mov x9,#4\nmovk x9,#1,lsl #32\n1: add x0,x0,x9\nsubs w9,w9,#1\nb.ne 1b",
                    {"while (", "u32(", "sub_flags("}, {"--countdown", "goto "}});
  return result;
}
const auto probes = IntegerProbes();

struct Input {
  std::uint64_t x0, x1;
};
constexpr Input inputs[]{
    {0x8000000000000000ull, 0xffffffffffffffffull}, {0x80000000, 0xffffffff},
    {0x7fffffff, 1}, {0x7fffffffffffffff, 1}, {0xffffffffffffffffull, 0},
    {0x8000000000000000ull, 1}, {0x80000000, 1}, {0, 0}, {1, 0xffffffffffffffffull},
    // Same even input takes the alternate branch with both zero and
    // nonzero effective counts. Exercise truncation at both boundaries.
    {0x8000000000000000ull, 64}, {0x80000000, 32},
    {0x7fffffff, 0x80000000}, {0x8000000000000000ull, 0x7fffffffffffffff},
    {0, 0x7fffffff}, {1, 0x8000000000000000ull}, {0x0123456789abcdef, 0xfedcba9876543210ull},
    // Hold each low word fixed while varying the upper halves independently.
    {0xffffffff, 33}, {0xffffffff, 0xfedcba9800000021ull},
    {0x81234567ffffffffull, 33}, {0x81234567ffffffffull, 0xfedcba9800000021ull},
};
constexpr auto trials = std::size(inputs) * 16;
constexpr auto record_bytes = 4 * sizeof(std::uint64_t);
const auto snapshot_bytes = 16 + record_bytes * trials * probes.size();

void Assemble(const string& name, bool big) {
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-Wa,-march=armv8.8-a+cssc+memtag", "-c", name + ".S", "-o", name + ".o"});
}

void BuildGuest(bool big) {
  std::ofstream functions("integer.S"), driver("driver.S");
  driver << ".text\n.global _start\n_start:\nadr x20,results\nmov x23,sp\nstp x23,xzr,[x20],#16\n";
  for (std::size_t i = 0; i < probes.size(); ++i) {
    const auto name = "probe" + to_string(i);
    functions << ".text\n.global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
              << probes[i].body << "\nret\n.size " << name << ",.-" << name << '\n';
    driver << "adr x21,inputs\nmov x22,#" << trials << "\n1:\n"
           << "ldp x0,x1,[x21],#16\nmov x9,#-1\nldr x2,[x21],#8\nmsr nzcv,x2\nbl " << name << '\n'
           << "mrs x2,nzcv\ncmp sp,x23\nb.ne bad_stack\nstp x0,x1,[x20],#16\n"
              "stp x2,x9,[x20],#16\nsubs x22,x22,#1\nb.ne 1b\n";
  }
  driver << "mov x0,#1\nadr x1,results\nldr x2,=" << snapshot_bytes << '\n'
         << "mov x8,#64\nsvc #0\nmov x0,#0\nmov x8,#93\nsvc #0\n"
            "bad_stack:\nmov x0,#1\nmov x8,#93\nsvc #0\n.ltorg\n.balign 8\ninputs:\n";
  for (auto [a, b] : inputs)
    for (unsigned flags = 0; flags < 16; ++flags)
      driver << ".quad " << a << ',' << b << ',' << (flags << 28) << '\n';
  driver << ".bss\n.balign 8\nresults:\n.skip " << snapshot_bytes << '\n';
  functions.close();
  driver.close();
  Require(functions.good() && driver.good(), "writing integer assembly");
  Assemble("integer", big);
  Assemble("driver", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "guest",
              "driver.o", "integer.o"});
}

struct Exported {
  string program;
  Json interfaces = Json::array();
  bool operator==(const Exported&) const = default;
};

Exported Export(const string& cli, const string& directory, bool profile) {
  std::vector<string> command{cli, "d", "--json", "integer.o", "-o", directory, "--require-complete"};
  if (profile)
    command.insert(command.end(), {"--target-profile", "arm64+flagm2+cssc+crc+hbc+mte"});
  const auto report = Json::parse(RunChecked(command));
  const auto rows = Json::parse(cli_fixture::Read(fs::path(directory) / "manifest.json")).at("entries");
  Require(report.at("written") == probes.size() && rows.size() == probes.size(), report.dump());
  Exported result;
  string mismatches;
  for (std::size_t i = 0; i < probes.size(); ++i) {
    const auto& row = rows.at(i);
    const auto symbol = "probe" + to_string(i);
    Require(row.at("symbol") == symbol && row.at("id") == "function_" + to_string(i) &&
                row.contains("source") && !row.contains("refused") &&
                row.contains("scalar_projection") == probes[i].scalar,
            row.dump());
    if (const auto use = probes[i].shift_use; use != Probe::ShiftUse::Unchecked) {
      if (use == Probe::ShiftUse::Mask) {
        Require(!row.contains("integer_parameter_uses"), row.dump());
      } else {
        const unsigned bits = use == Probe::ShiftUse::SignedWord ? 32 : 64;
        const Json expected = Json::array({{{"register", 0}, {"bits", bits},
                                            {"signed", true}, {"unsigned", false}}});
        Require(row.contains("integer_parameter_uses") && row.at("integer_parameter_uses") == expected,
                row.dump());
      }
    }
    if (const auto bits = probes[i].shift_width) {
      Json args = Json::array({{{"register", 0}, {"bits", bits}}});
      if (probes[i].uses_count) args.push_back({{"register", 1}, {"bits", 32}});
      const Json expected{{"inputs", args}, {"result_register", 0}, {"result_bits", bits}};
      Require(row.at("scalar_projection") == expected, row.dump());
    }
    const auto source = cli_fixture::Read(fs::path(directory) / row.at("source").get<string>());
    const auto before = mismatches.size();
    for (const auto& token : probes[i].required) {
      if (source.find(token) == string::npos) mismatches += symbol + " missing " + token + "\n";
      if (token == "s.x1 = value1;" && source.find("do {") != string::npos) {
        const auto loop = source.find("do {");
        const auto latch = source.find("} while (", loop);
        if (source.find(token) >= loop || source.find(token, loop) <= latch ||
            source.find(token, loop) == string::npos)
          mismatches += symbol + " misplaced preheader or carried counter publication\n";
      }
      if (token == "s.x0 = value" && source.find(token) < source.find("} while ("))
        mismatches += symbol + " published the loop-carried value before exit\n";
      if (token == "s.x9 = value" && (source.find(token) < source.find("} while (") ||
                                     source.find(token) != source.rfind(token)))
        mismatches += symbol + " misplaced final register publication\n";
      if (token == "[&] {") {
        const auto open = source.find(token), close = source.find("}();");
        const auto exit = source.find("return;");
        if (!(open < exit && exit < close && close < source.find("add_flags(") &&
              source.find("add_flags(") != string::npos && open == source.rfind(token) &&
              close == source.rfind("}();")))
          mismatches += symbol + " misplaced loop completion\n";
      }
    }
    for (const auto& token : probes[i].excluded)
      if (source.find(token) != string::npos) mismatches += symbol + " unexpected " + token + "\n";
    if (before != mismatches.size()) mismatches += source + "\n";
    Require(row.contains("stateful_interface") == probes[i].stateful, row.dump() + "\n" + source);
    result.interfaces.push_back(probes[i].stateful ? row.at("stateful_interface") : Json(nullptr));
    result.program += source + '\n';
  }
  Require(mismatches.empty(), mismatches);
  return result;
}

void BuildHost(const string& compiler, const string& program) {
  std::ofstream host("integer.cc");
  host << R"cpp(
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState { u64 x0, x1; bool n, z, c, v; u64 sp; u64 x9 = ~0ull; };
void set_nzcv(RegisterState& s, unsigned flags) {
  s.n = flags & 8;
  s.z = flags & 4;
  s.c = flags & 2;
  s.v = flags & 1;
}
u32 clz(u32 x) { return std::countl_zero(x); }
u64 byteswap(u64 x) {
  u64 result = 0;
  for (unsigned i = 0; i < 8; ++i, x >>= 8) result = (result << 8) | (x & 255);
  return result;
}
template<class UInt>
UInt add_carry_flags(RegisterState& s, UInt a, UInt b, bool carry) {
  constexpr auto sign = sizeof(UInt) * 8 - 1;
  const UInt sum = a + b, result = sum + UInt(carry);
  s.n = result >> sign;
  s.z = result == 0;
  s.c = sum < a || result < sum;
  s.v = (~(a ^ b) & (a ^ result)) >> sign;
  return result;
}
template<class UInt>
void add_flags(RegisterState& s, UInt a, UInt b) {
  add_carry_flags(s, a, b, false);
}
template<class UInt>
void logical_flags(RegisterState& s, UInt value) {
  s.n = value >> (sizeof(UInt) * 8 - 1);
  s.z = value == 0;
  s.c = s.v = false;
}
template<class UInt>
void sub_flags(RegisterState& s, UInt a, UInt b) {
  constexpr auto sign = sizeof(UInt) * 8 - 1;
  const auto difference = a - b;
  s.n = difference >> sign;
  s.z = difference == 0;
  s.c = a >= b;
  s.v = ((a ^ b) & (a ^ difference)) >> sign;
}
)cpp" << program << "void (*cases[])(RegisterState&) = {";
  for (std::size_t i = 0; i < probes.size(); ++i) host << "function_" << i << ',';
  host << "};\nconstexpr u64 data[][2] = {";
  for (auto [a, b] : inputs) host << '{' << a << "ull," << b << "ull},";
  host << R"cpp(};
int main(int argc, char** argv) {
  if (argc != 2) return 1;
  const auto sp = std::strtoull(argv[1], nullptr, 10);
  for (auto run : cases) for (auto [a, b] : data) for (unsigned f = 0; f < 16; ++f) {
    RegisterState s{a, b, bool(f & 8), bool(f & 4), bool(f & 2), bool(f & 1), sp};
    run(s);
    if (s.sp != sp) return 2;
    const u64 flags = (u64(s.n) << 31) | (u64(s.z) << 30) | (u64(s.c) << 29) | (u64(s.v) << 28);
    const u64 row[]{s.x0, s.x1, flags, s.x9};
    if (std::fwrite(row, sizeof(row), 1, stdout) != 1) return 3;
  }
}
)cpp";
  host.close();
  Require(host.good(), "writing integer host");
  RunChecked({"ccache", compiler, "-std=c++20", "-O2", "-c", "integer.cc", "-o", "integer-host.o"});
  RunChecked({compiler, "integer-host.o", "-o", "integer-host"});
}

void Compare(bool big, const string& cpu) {
  const string emulator = big ? "qemu-aarch64_be" : "qemu-aarch64";
  const auto context = emulator + " " + cpu;
  auto guest = RunChecked({emulator, "-cpu", cpu, "guest"});
  Require(guest.size() == snapshot_bytes, context + " snapshot size");
  if (big != (std::endian::native == std::endian::big))
    for (std::size_t pos = 0; pos < guest.size(); pos += 8)
      std::reverse(guest.begin() + pos, guest.begin() + pos + 8);
  std::uint64_t header[2];
  std::memcpy(header, guest.data(), sizeof(header));
  Require(header[0] && header[0] % 16 == 0 && !header[1], context + " entry SP");
  const auto host = RunChecked({"./integer-host", to_string(header[0])});
  Require(host.size() + sizeof(header) == guest.size(), context + " host size");
  const auto diff = std::mismatch(host.begin(), host.end(), guest.begin() + sizeof(header));
  if (diff.first != host.end()) {
    const auto row = (diff.first - host.begin()) / record_bytes;
    throw std::runtime_error(context + " probe" + to_string(row / trials) + " input " +
                             to_string(row % trials / 16) + " NZCV " + to_string(row % 16));
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: stateful_integer_test cli host_cxx");
  for (auto tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                    "qemu-aarch64", "qemu-aarch64_be"})
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  const auto cli = fs::absolute(argv[1]).string();
  const fs::path host(argv[2]);
  const auto compiler = host.has_parent_path() ? fs::absolute(host).string() : host.string();
  cli_fixture::Workspace workspace;
  Exported reference;
  for (bool big : {false, true}) {
    BuildGuest(big);
    const string order = big ? "be" : "le";
    const auto baseline = Export(cli, order + "-base", false);
    const auto enabled = Export(cli, order + "-profile", true);
    Require(baseline == enabled, order + " profile changed integer interface or source");
    if (big)
      Require(enabled == reference, "data order changed integer interface or source");
    else {
      reference = enabled;
      BuildHost(compiler, reference.program);
    }
    for (auto cpu : {"cortex-a53", "max"}) Compare(big, cpu);
  }
  std::cout << "Stateful integer differential: " << probes.size() * trials * 4 << " comparisons\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

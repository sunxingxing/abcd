// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <barrier>
#include <cstdint>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "abcd/artifact/frontend.h"
#include "abcd/ir/integer_use.h"
#include "cli_fixture.h"

namespace {
namespace artifact = abcd::artifact;
using abcd::ir::IntegerInterpretation;
using cli_fixture::Require;
using std::string;

constexpr auto signed_use = IntegerInterpretation::kSigned;
constexpr auto unsigned_use = IntegerInterpretation::kUnsigned;

struct Use {
  unsigned slot, bits;
  IntegerInterpretation interpretation;
};

// Every spill probe uses the interval starting eight bytes below entry SP.
// Zero bits denotes an overlap that must fail static slot selection.
struct Spill {
  unsigned inputs = 0, bits = 64, stores = 1, loads = 1;
};

struct Example {
  string symbol, body;
  std::vector<Use> expected;
  bool has_interface = true;
  Spill spill{};
};

void AddSpills(std::vector<Example>& examples) {
  const Use dividend{1, 64, signed_use}, divisor{2, 64, signed_use};
  const Use low_dividend{1, 32, signed_use}, low_divisor{2, 32, signed_use};
  const string save = "str x1,[sp,#8]\n";
  const string reload = "ldr x0,[sp,#8]\nsdiv x0,x0,x2";
  const string word = "sdiv w0,w0,w2";
  const string wide = "sdiv x0,x0,x2";
  auto add = [&](string name, const string& body, std::vector<Use> uses, Spill spill) {
    examples.push_back({std::move(name), "sub sp,sp,#16\n" + body + "\nadd sp,sp,#16\nret",
                        std::move(uses), true, spill});
  };
  add("loaded", save + reload, {dividend, divisor}, {6});
  add("reload_twice", save + reload + "\nldr x5,[sp,#8]\nudiv x0,x0,x5",
      {dividend, divisor, {1, 64, unsigned_use}}, {6, 64, 1, 2});
  add("word_slot", "str w1,[sp,#8]\nldr w0,[sp,#8]\n" + word,
      {low_dividend, low_divisor}, {6, 32});
  for (const bool sign : {false, true}) {
    const string prefix = sign ? "sign_extend" : "zero_extend";
    const string read = sign ? "ldrsw x0,[sp,#8]\n" : "ldr w0,[sp,#8]\n";
    const string transfer = "str w1,[sp,#8]\n" + read;
    auto expected = std::vector<Use>{divisor};
    if (sign) expected.push_back(low_dividend);
    add(prefix + "_wide", transfer + wide, expected, {6, 32});
    if (sign) add(prefix + "_low", transfer + word, {low_dividend, low_divisor}, {6, 32});
  }
  // Identical memory widths do not recover high bits lost before the store.
  const string narrowed = "mov w5,w1\nstr x5,[sp,#8]\nldr x0,[sp,#8]\n";
  add("narrow_store_low", narrowed + word, {low_dividend, low_divisor}, {6});
  add("narrow_store_wide", narrowed + wide, {divisor}, {6});
  add("byte_slot", "strb w1,[sp,#8]\nldrsb w0,[sp,#8]\n" + word,
      {{1, 8, signed_use}, low_divisor}, {6, 8});
  add("half_slot", "strh w1,[sp,#8]\nldrh w0,[sp,#8]\n" + word, {low_divisor}, {6, 16});
  add("signed_replaced", "strh w1,[sp,#8]\nstrh w4,[sp,#8]\nldrsh x0,[sp,#8]\n" + wide,
      {{4, 16, signed_use}, divisor}, {22, 16, 2});
  add("signed_conflict", "cbz x3,1f\nstrh w1,[sp,#8]\nb 2f\n1: strh w4,[sp,#8]\n"
                         "2: ldrsh x0,[sp,#8]\n" + wide, {divisor}, {30, 16, 2});

  add("replace_slot", save + "str x4,[sp,#8]\n" + reload,
      {{4, 64, signed_use}, divisor}, {22, 64, 2});
  add("replace_unknown", save + "add x4,x1,#1\nstr x4,[sp,#8]\n" + reload,
      {divisor}, {6, 64, 2});
  add("zero_slot", "mov x4,#0\nstr x4,[sp,#8]\nldr x0,[sp,#8]\nsdiv x0,x2,x0\nadd x0,x0,x2",
      {}, {4});
  add("nonzero_slot", "mov x4,#3\nstr x4,[sp,#8]\nldr x0,[sp,#8]\nsdiv x0,x2,x0\nadd x0,x0,x2",
      {divisor}, {4});
  for (const bool same : {true, false}) {
    const string suffix = same ? "_same" : "_changed";
    const string store = same ? save : "str x4,[sp,#8]\n";
    const std::vector<Use> expected = same ? std::vector<Use>{dividend, divisor}
                                           : std::vector<Use>{divisor};
    const Spill slot{same ? 14u : 30u, 64, 2};
    add("slot_phi" + suffix, "cbz x3,1f\n" + save + "b 2f\n1: " + store + "2: " + reload,
        expected, slot);
    // A provisional first iteration observes X1. Replaying the header must
    // retract that observation if later iterations read a different entry.
    add("slot_loop" + suffix, save + "1: " + reload + "\n" + store +
        "sub x3,x3,#1\ncbnz x3,1b", expected, slot);
    // Every register agrees with the preheader at the backedge. Only the
    // frame fact can trigger a second visit and withdraw the first use.
    add("slot_only_loop" + suffix, save + "mov x0,#0\n1: " + reload + "\n" + store +
        "mov x0,#0\ncbnz x3,1b", expected, slot);
  }
  const string merged = "cbz x3,1f\n" + save +
                        "b 2f\n1: mov w5,w1\nstr x5,[sp,#8]\n2: ldr x0,[sp,#8]\n";
  add("common_low", merged + word, {low_dividend, low_divisor}, {14, 64, 2});
  add("common_wide", merged + wide, {divisor}, {14, 64, 2});

  // These barriers leave the static slot intact. A disjoint ordinary
  // stack write, unlike an unknown pointer store, preserves the origin.
  add("disjoint", save + "str x4,[sp]\nldr x5,[sp]\n" + reload + "\nudiv x0,x0,x5",
      {dividend, divisor, {4, 64, unsigned_use}}, {22});
  add("disjoint_write", save + "str x4,[sp]\n" + reload, {dividend, divisor}, {22});
  // The neighbouring range is unsuitable for scalar recovery, but its
  // exact write footprint is still independent of the dividend.
  add("disjoint_link", save + "str x30,[sp]\n" + reload, {dividend, divisor}, {6});
  add("disjoint_pair", save + "stp w4,w5,[sp]\n" + reload, {dividend, divisor}, {54});
  add("disjoint_mixed", save + "str x4,[sp]\nstr w4,[sp,#4]\n" + reload,
      {dividend, divisor}, {22});
  add("overlapping_pair", save + "stp w4,w5,[sp,#4]\n" + reload, {divisor}, {54, 0});
  add("may_alias", save + "str x4,[x3]\n" + reload, {divisor}, {30});
  add("reallocated", save + "add sp,sp,#16\nsub sp,sp,#16\n" + reload, {divisor}, {6});
  add("adjusted", save + "sub sp,sp,#16\nadd sp,sp,#16\n" + reload, {divisor}, {6});
  add("writeback", save + "str x4,[sp,#-16]!\nldr x4,[sp],#16\n" + reload, {divisor}, {22});
  examples.push_back({"post_index_load", "sub sp,sp,#32\nstr x4,[sp]\nstr x1,[sp,#24]\n"
                      "ldr x4,[sp],#16\n" + reload + "\nadd sp,sp,#16\nret",
                      {divisor}, true, {22}});
  add("after_call", "str x30,[sp]\nbl divide\n" + save + reload + "\nldr x30,[sp]",
      {dividend, divisor}, {7});
  add("across_call", "str x30,[sp]\n" + save + "bl divide\n" + reload + "\nldr x30,[sp]",
      {dividend, divisor}, {7});
  const string derived = "str x30,[sp]\nadd x8,sp,#16\nstur x1,[x8,#-8]\nbl divide\n";
  add("derived_call", derived + reload + "\nldr x30,[sp]", {dividend, divisor}, {7});
  add("derived_call_alias", derived + "ldr x30,[sp]\nstr x4,[x3]\n" + reload,
      {divisor}, {31});
  add("derived_call_epoch", derived + "ldr x30,[sp]\nadd sp,sp,#16\nsub sp,sp,#16\n" + reload,
      {divisor}, {7});
  // The leaf cannot write this slot, but a later pointer store may alias it.
  // Restore LR first so that the write can invalidate the data without
  // also invalidating the independent return-address proof.
  add("across_call_alias", "str x30,[sp]\n" + save + "bl divide\nldr x30,[sp]\nstr x4,[x3]\n" +
      reload, {divisor}, {31});

  // Neither half of an X store qualifies as an equal-width W slot, even
  // when that half happens to hold the low word in the current byte order.
  for (const auto offset : {"8", "12"}) {
    add(string("partial_") + offset, save + "str w4,[sp,#" + offset + "]\n" + reload,
        {divisor}, {22, 0});
    add(string("mixed_") + offset, save + "ldr w0,[sp,#" + offset + "]\n" + word,
        {low_divisor}, {6, 0});
  }
}

std::vector<Example> Examples() {
  std::vector<Example> examples{
      // Both kinds of call consume the leaf signature, never its local uses.
      {"tail", "b divide", {}},
      {"ordinary", "str x30,[sp,#-16]!\nbl high_unsigned\nldr x30,[sp],#16\nret", {}},
      {"returned", "str x30,[sp,#-16]!\nbl divide\nudiv x0,x0,x2\nldr x30,[sp],#16\nret",
       {{2, 64, unsigned_use}}},
      {"divide", "sdiv x0,x0,x1\nret", {{0, 64, signed_use}, {1, 64, signed_use}}},
      {"unsigned_word", "udiv w0,w7,w1\nret", {{7, 32, unsigned_use}, {1, 32, unsigned_use}}},
      {"high_signed", "smulh x0,x1,x2\nret", {{1, 64, signed_use}, {2, 64, signed_use}}},
      {"high_unsigned", "umulh x0,x0,x7\nret", {{0, 64, unsigned_use}, {7, 64, unsigned_use}}},
      {"long_add", "smaddl x0,w1,w2,x0\nret", {{1, 32, signed_use}, {2, 32, signed_use}}},
      {"long_sub", "umsubl x0,w0,w1,x2\nret", {{0, 32, unsigned_use}, {1, 32, unsigned_use}}},
      // X1 occurs twice. Only its low word is a signed multiplicand.
      {"overlap", "smaddl x0,w1,w2,x1\nret", {{1, 32, signed_use}, {2, 32, signed_use}}},
      {"low_product", "madd x0,x1,x2,x0\nret", {}},
      {"word_scale", "add w0,w1,w1,lsl #31\nret", {}},
      {"long_scale", "add x0,x1,x1,lsl #63\nret", {}},
      {"local_scale", "sub x0,x1,x2\nadd x0,x0,x0,lsl #2\nret", {}},
      {"different_scale", "add x0,x1,x2,lsl #2\nret", {}},
      {"flag_scale", "adds x0,x1,x1,lsl #2\nret", {}},
      {"right_scale", "add x0,x1,x1,lsr #2\nret", {}},
      {"word_shift", "lsl w0,w1,#5\nret", {}},
      {"long_shift", "lsl x0,x1,#3\nret", {}},
      {"short_field", "ubfiz x0,x1,#3,#12\nret", {}},
      {"signed_shift", "sbfiz x0,x1,#3,#16\nret", {{1, 16, signed_use}}},
      {"masked_word", "and x0,x3,#0xffffffff\nudiv w0,w0,w1\nret",
       {{3, 32, unsigned_use}, {1, 32, unsigned_use}}},
      {"partial_word", "and x0,x3,#0x7fffffff\nudiv w0,w0,w1\nret", {{1, 32, unsigned_use}}},
      {"masked_half", "and x0,x3,#0x1ffff\nsxth x0,w0\nret", {{3, 16, signed_use}}},
      {"hole_in_half", "and x0,x3,#0xff00ff00ff00ff\nsxth x0,w0\nret", {}},
      {"prefix_extension", "sxtw x0,w3\nudiv w0,w0,w1\nret",
       {{3, 32, unsigned_use}, {1, 32, unsigned_use}}},
      {"prefix_merged", "mov x0,x3\nbfi x0,x2,#16,#8\nsxth x0,w0\nret", {{3, 16, signed_use}}},
      {"prefix_clipped", "mov x0,x3\nbfi x0,x2,#15,#8\nsxth x0,w0\nret", {}},
      {"prefix_high", "orr x0,x3,#0x10000\nsxth x0,w0\nret", {{3, 16, signed_use}}},
      {"prefix_carry", "add x0,x3,#256\nsxtb x0,w0\nret", {{3, 8, signed_use}}},
      {"prefix_borrow", "sub x0,x3,#128\nsxtb x0,w0\nret", {}},
      {"prefix_offset", "ubfx x0,x3,#1,#16\nsxth x0,w0\nret", {}},
      {"prefix_phi", "cbz x2,1f\nuxth w0,w3\nb 2f\n1: and x0,x3,#0x1ffff\n2: sxth x0,w0\nret",
       {{3, 16, signed_use}}},
      {"prefix_phi_short", "cbz x2,1f\nuxth w0,w3\nb 2f\n1: and x0,x3,#0x7fff\n2: sxth x0,w0\nret", {}},
      {"prefix_nonzero", "mov x0,#0\norr x0,x0,#0x10000\nudiv x0,x3,x0\nret", {{3, 64, unsigned_use}}},
      {"patch_upper", "movk x0,#42,lsl #48\nudiv w0,w0,w1\nret",
       {{0, 32, unsigned_use}, {1, 32, unsigned_use}}},
      {"patch_inside", "movk x0,#42,lsl #16\nudiv w0,w0,w1\nret", {{1, 32, unsigned_use}}},
      {"patch_zero", "mov x0,#0\nmovk x0,#1,lsl #32\nudiv x0,x3,x0\nret", {{3, 64, unsigned_use}}},
      {"signed_byte_to_word", "sxtb w0,w3\nret", {{3, 8, signed_use}}},
      {"signed_half_to_long", "sxth x0,w2\nret", {{2, 16, signed_use}}},
      {"signed_word_to_long", "sxtw x0,w1\nret", {{1, 32, signed_use}}},
      {"signed_insert", "sbfiz x0,x4,#4,#16\nret", {{4, 16, signed_use}}},
      {"field_inside", "sbfx x0,x4,#4,#16\nret", {}},
      {"no_fill", "sbfiz x0,x4,#48,#16\nret", {}},
      {"odd_width", "sbfx x0,x4,#0,#13\nret", {}},
      {"low_only", "sxtb x0,w2\nand x0,x0,#255\nret", {}},
      {"sign_only", "sxtb x0,w2\nlsr x0,x0,#63\nret", {{2, 8, signed_use}}},
      {"shifted_low_only", "sbfiz x0,x4,#4,#16\nubfx x0,x0,#4,#16\nret", {}},
      {"shifted_fill", "sbfiz x0,x4,#4,#16\nlsr x0,x0,#20\nret", {{4, 16, signed_use}}},
      {"conflict", "sdiv x0,x0,x1\nudiv x0,x0,x1\nret",
       {{0, 64, signed_use}, {1, 64, signed_use}, {1, 64, unsigned_use}}},
      {"two_widths", "udiv w0,w0,w1\nsdiv x0,x0,x1\nret",
       {{0, 32, unsigned_use}, {1, 32, unsigned_use}, {1, 64, signed_use}}},
      {"arithmetic", "add x0,x0,x1\nsdiv x0,x0,x2\nret", {{2, 64, signed_use}}},
      {"zero_divisor", "mov x0,xzr\nsdiv x0,x1,x0\nadd x0,x0,x1\nret", {}},
      {"dead_divide", "udiv x0,x1,x2\nadd x0,x1,x2\nret", {}},
      {"flags_before", "adds x4,x1,x2\nsdiv x0,x1,x2\nret",
       {{1, 64, signed_use}, {2, 64, signed_use}}},
      // X1 is an actual parameter on the bypass path. The other arm's
      // self-division only supplies bit zero, which is discarded.
      {"masked", "cbz x2,1f\nsdiv x0,x1,x1\nand x0,x0,#2\nret\n1: mov x0,x1\nret", {}},
      {"kept", "cbz x2,1f\nsdiv x0,x1,x1\nand x0,x0,#1\nret\n1: mov x0,x1\nret",
       {{1, 64, signed_use}}},
      {"both_zero", "cbz x3,1f\nmov x2,xzr\nb 2f\n1: mov x2,#0\n2: udiv x0,x1,x2\n"
                    "add x0,x0,x1\nret", {}},
      {"maybe_zero", "cbz x3,1f\nmov x2,xzr\nb 2f\n1: mov x2,x4\n2: udiv x0,x1,x2\n"
                     "add x0,x0,x1\nret", {{1, 64, unsigned_use}}},
      {"extended_right", "asr x0,x0,#3\nadd x0,x0,w1,sxtw\nret",
       {{0, 64, signed_use}, {1, 32, signed_use}}},
      {"shift_word", "asr w0,w1,#1\nret", {{1, 32, signed_use}}},
      {"shift_boundary", "asr x0,x1,#62\nret", {{1, 64, signed_use}}},
      {"shift_only_sign", "asr x0,x1,#63\nret", {}},
      {"shift_high", "asr x0,x1,#8\nand x0,x0,#0xff00000000000000\nret", {}},
      {"shift_low", "asr x0,x1,#8\nand x0,x0,#0xffffffffffffff\nret", {}},
      {"shift_middle", "sbfx x0,x1,#3,#16\nret", {}},
      {"shift_logical", "lsr x0,x1,#1\nret", {}},
      {"shift_truncated", "mov w2,w1\nasr x0,x2,#3\nret", {}},
      {"shift_copy", "mov w2,w1\nasr w0,w2,#3\nret", {{1, 32, signed_use}}},
      {"shifted_sum", "add x0,x1,x2,asr #3\nret", {{2, 64, signed_use}}},
      {"shifted_word", "sub w0,w1,w2,asr #1\nret", {{2, 32, signed_use}}},
      {"shifted_logic", "eon x0,x1,x2,asr #62\nret", {{2, 64, signed_use}}},
      {"shifted_alias", "add x0,x1,x1,asr #3\nret", {{1, 64, signed_use}}},
      {"shifted_mask", "eor x0,x1,x2,asr #63\nret", {}},
      {"shifted_low", "add x0,x1,x2,asr #8\nand x0,x0,#0xffffffffffffff\nret", {}},
      {"shifted_high", "eor x0,x1,x2,asr #8\nand x0,x0,#0xff00000000000000\nret", {}},
      {"shifted_logical", "orr x0,x1,x2,lsr #8\nret", {}},
      {"shifted_narrow", "mov w2,w1\nadd x0,x0,x2,asr #7\nret", {}},
      {"shifted_zero", "and x0,xzr,x1,asr #2\nadd x0,x0,x1\nret", {}},
      {"shift_phi", "cbz x3,1f\nmov x2,x1\nb 2f\n1: mov x2,x4\n2: asr x0,x2,#3\nret", {}},
      {"extended_shift", "sub x0,x1,w3,sxth #3\nret", {{3, 16, signed_use}}},
      {"extended_low", "add x0,x1,w2,sxtb #2\nand x0,x0,#1023\nret", {}},
      {"extended_unsigned", "sub x0,x1,w2,uxtw\nret", {}},
      {"flags", "adds x0,x0,x1\nb.lt 1f\nadd x0,x0,#1\n1: ret", {}},
      {"no_interface", "sdiv x0,x8,x1\nret", {}, false},
      {"full_copy", "mov x2,x0\nsdiv x0,x2,x1\nret", {{0, 64, signed_use}, {1, 64, signed_use}}},
      {"same_phi", "cbz x3,1f\nmov x2,x0\nb 2f\n1: mov x2,x0\n2: udiv x0,x2,x1\nret",
       {{0, 64, unsigned_use}, {1, 64, unsigned_use}}},
      {"other_phi", "cbz x3,1f\nmov x2,x0\nb 2f\n1: mov x2,x4\n2: udiv x0,x2,x1\nret",
       {{1, 64, unsigned_use}}},
  };

  // The W copy preserves the queried low word but destroys the high half.
  // In the loop the first use precedes the copy on the backedge.
  for (const bool word : {true, false}) {
    const string suffix = word ? "_word" : "_wide";
    const string divide = word ? "sdiv w0,w2,w1\n" : "sdiv x0,x2,x1\n";
    const unsigned bits = word ? 32 : 64;
    const std::vector<Use> divisor{{1, bits, signed_use}};
    auto both = divisor;
    both.push_back({0, bits, signed_use});
    const auto& narrowed = word ? both : divisor;
    examples.push_back({"copy" + suffix, "mov w2,w0\n" + divide + "ret", narrowed});
    examples.push_back({"mixed_phi" + suffix,
                        "cbz x3,1f\nmov x2,x0\nb 2f\n1: mov w2,w0\n2: " + divide + "ret",
                        narrowed});
    const string loop = "mov x2,x0\n1: " + divide + "sub x3,x3,#1\ncbz x3,2f\n";
    const string end = "\nb 1b\n2: ret";
    // A genuine cyclic copy web, a width change, and a different entry.
    examples.push_back({"stable" + suffix, loop + "mov x5,x2\nmov x2,x5" + end, both});
    examples.push_back({"narrow" + suffix, loop + "mov w2,w2" + end, narrowed});
    examples.push_back({"changed" + suffix, loop + "mov x2,x4" + end, divisor});
  }
  AddSpills(examples);
  examples.push_back({"write_pair", "str w1,[x0]\nstr w1,[x0,#8]\nmov x0,x1\nret", {}});
  for (const bool overlap : {false, true}) {
    const string offset = overlap ? "8" : "4";
    examples.push_back({overlap ? "alias_writer" : "disjoint_writer",
                        "sub sp,sp,#32\nstr x30,[sp,#24]\nstr w1,[sp,#" + offset +
                        "]\nmov x0,sp\nbl write_pair\nldrsw x0,[sp,#" + offset +
                        "]\nldr x30,[sp,#24]\nadd sp,sp,#32\nret",
                        overlap ? std::vector<Use>{} : std::vector<Use>{{1, 32, signed_use}}});
  }
  return examples;
}

void Assemble(const std::vector<Example>& examples, bool big) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("parameters.S");
  out << ".text\n";
  for (const auto& example : examples) {
    const auto& name = example.symbol;
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << example.body << "\n.size " << name << ",.-" << name << '\n';
  }
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           big ? "-mbig-endian" : "-mlittle-endian",
                           "-c", "parameters.S", "-o", "parameters.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static",
                           "-Ttext=0x400000", "-e", "tail", "-o", "sample", "parameters.o"});
}

void CheckSpill(const Example& example, const artifact::Source& source, bool big) {
  const auto& spill = example.spill;
  const auto& name = example.symbol;
  Require(source.stateful.result_bits && source.stateful.inputs == spill.inputs,
          name + ": wrong spill inputs\n" + source.text);
  const string order = big ? "_be" : "_le";
  const auto slot_declaration = source.text.find("GuestFrameSlot<" + std::to_string(spill.bits) +
                                                 "> stack_8{s.sp - 8ull}");
  const bool named = slot_declaration != string::npos;
  const auto store = named ? source.text.find("stack_8.store" + order + "(s, ", slot_declaration)
                           : source.text.find("s.store" + order + "<");
  const auto load = named ? source.text.find("stack_8.load" + order + "(s)", store)
                          : source.text.find("s.load" + order + "<", store);
  const auto divide = source.text.find("sdiv_wrap_zero", load);
  Require(store < load && load < divide && divide != string::npos,
          name + ": missing ordered stack accesses or division\n" + source.text);
  if (!spill.bits) {
    Require(source.frame_slots.empty(), name + ": overlapping accesses promoted");
    return;
  }
  const auto& slots = source.frame_slots;
  if (name == "disjoint_write") Require(slots.size() == 1, "write-only spill promoted");
  if (name == "disjoint") {
    const auto other = std::ranges::find(slots, -16, &artifact::FrameSlot::offset);
    Require(other != slots.end() && other->bits == 64 && other->loads == 1 && other->stores == 1,
            name + ": missing adjacent slot");
  }
  const auto slot = std::ranges::find(slots, -8, &artifact::FrameSlot::offset);
  Require(slot != slots.end() && slot->bits == spill.bits && slot->loads == spill.loads &&
              slot->stores == spill.stores,
          name + ": missing or incorrect static spill candidate");
}

void Check(const Example& example, const artifact::Source& source) {
  const auto& name = example.symbol;
  auto contains = [&](const char* text) {
    Require(source.text.find(text) != string::npos, name + ": missing " + text + "\n" + source.text);
  };
  if (name == "word_scale") contains(" * 2147483649u;");
  if (name == "long_scale") contains(" * 9223372036854775809ull;");
  if (name == "local_scale") contains(" * 5ull;");
  if (name == "different_scale" || name == "flag_scale") contains(" << 2)");
  if (name == "flag_scale") contains("add_flags(");
  if (name == "right_scale") contains(" >> 2)");
  if (name == "word_shift") contains("(input1 << 5)");
  if (name == "long_shift") contains("(input1 << 3)");
  if (name == "short_field") contains(" & 4095ull) << 3");
  if (name == "signed_shift") contains("u64(short(input1)) << 3");
  if (name == "signed_word_to_long") contains("u64(int(input1))");
  const auto& signature = source.scalar.result_bits ? source.scalar :
                          source.computation.result_bits ? source.computation : source.stateful;
  Require(bool(signature.result_bits) == example.has_interface &&
              !source.load_result && !source.store_bits,
          name + ": unexpected interface\n" + source.text);
  if (name == "tail" || name == "ordinary" || name == "returned") {
    const unsigned inputs = name == "tail" ? 3u : name == "ordinary" ? 0x81u : 7u;
    Require(signature.inputs == inputs, name + ": lost call arguments");
  }
  for (const auto& use : example.expected)
    Require(signature.inputs & (1u << use.slot), name + ": missing entry argument");

  // Compare the full list, including physical order and absence of duplicates.
  using Key = std::pair<unsigned, unsigned>;
  std::map<Key, std::pair<bool, bool>> wanted;
  for (const auto& use : example.expected) {
    auto& [sign, unsign] = wanted[{use.slot, use.bits}];
    (use.interpretation == signed_use ? sign : unsign) = true;
  }
  auto expected = wanted.begin();
  for (const auto& row : source.integer_parameter_uses) {
    Require(expected != wanted.end() && expected->first == Key{row.slot, row.bits} &&
                expected->second == std::pair{row.signed_use, row.unsigned_use},
            name + ": unexpected use at slot " + std::to_string(row.slot) +
                " width " + std::to_string(row.bits));
    ++expected;
  }
  Require(expected == wanted.end(), name + ": missing integer use");
}

using Sources = std::map<string, string>;
enum class Order { kCallerFirst, kCalleeFirst, kConcurrent };

Sources Inspect(const string& image, const std::vector<Example>& examples, Order order, bool big) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  Sources sources;
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
    Require(backend.Describe().order == (big ? artifact::ByteOrder::kBig : artifact::ByteOrder::kLittle),
            "incorrect ELF byte order");
    std::map<string, std::size_t> slots;
    for (const auto& function : backend.Functions())
      Require(slots.emplace(string(function.name), slots.size()).second, "duplicate function");
    auto sweep = [&](bool reverse) {
      Sources texts;
      for (std::size_t i = 0; i < examples.size(); ++i) {
        const auto& example = examples[reverse ? examples.size() - 1 - i : i];
        auto result = backend.Recover(slots.at(example.symbol));
        if (const auto* failure = std::get_if<artifact::Failure>(&result))
          throw std::runtime_error(example.symbol + ": " + string(failure->reason));
        auto& source = std::get<artifact::Source>(result);
        if (example.spill.inputs) CheckSpill(example, source, big);
        Check(example, source);
        texts.emplace(example.symbol, std::move(source.text));
      }
      return texts;
    };
    if (order == Order::kConcurrent) {
      std::barrier start(2);
      auto reader = [&] {
        start.arrive_and_wait();
        return sweep(false);
      };
      auto other = std::async(std::launch::async, reader);
      sources = reader();
      Require(other.get() == sources, "concurrent recovery changed source");
    } else {
      sources = sweep(order == Order::kCalleeFirst);
      Require(sweep(order == Order::kCallerFirst) == sources, "cached recovery changed source");
    }
    return 0;
  });
  if (const auto* failure = std::get_if<artifact::Failure>(&status))
    throw std::runtime_error("ELF rejected: " + string(failure->reason));
  Require(std::get<int>(status) == 0 && sources.size() == examples.size(), "incomplete ELF visit");
  return sources;
}
}  // namespace

int main() try {
  for (const auto* tool : {"ccache", "clang", "aarch64-linux-gnu-ld"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  const auto examples = Examples();
  for (const bool big : {false, true}) {
    Assemble(examples, big);
    const auto image = cli_fixture::Read("sample");
    const auto first = Inspect(image, examples, Order::kCallerFirst, big);
    Require(Inspect(image, examples, Order::kCalleeFirst, big) == first, "order-dependent source");
    Require(Inspect(image, examples, Order::kConcurrent, big) == first, "thread-dependent source");
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

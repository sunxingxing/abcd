// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <barrier>
#include <cstdint>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "abcd/artifact/frontend.h"
#include "cli_fixture.h"

namespace {
namespace artifact = abcd::artifact;
using cli_fixture::Require;
using std::string;
using Product = artifact::HighProductResult;
using Uses = std::vector<artifact::IntegerParameterUse>;

struct Example {
  string symbol, body;
  unsigned inputs;
  Uses local, forwarded;
  std::optional<Product> result;
};

string Call(const string& callee, const string& prepare = {}, const string& after = {}) {
  return "str x30,[sp,#-16]!\n" + prepare + "\nbl " + callee + "\n" + after +
         "\nldr x30,[sp],#16\nret";
}

std::vector<Example> Examples() {
  const Product signed_pair{0, 1, true}, unsigned_pair{0, 1, false};
  const Uses signed_words{{0, 64, true, false}, {1, 64, true, false}};
  const Uses unsigned_words{{0, 64, false, true}, {1, 64, false, true}};
  const Uses conflict{{0, 64, true, true}, {1, 64, true, true}};
  const Uses mixed{{0, 32, true, false}, {1, 32, true, false}, {1, 64, false, true}};
  const Uses surviving{{1, 64, true, false}};
  const Uses third{{2, 64, false, true}};
  const Uses aggregate{{0, 64, true, false}, {1, 64, true, false}, {2, 64, false, true}};

  return {
      {"binary_shift_relay", "b binary_shift_caller", 5, {}, {{2, 64, true, false}}, std::nullopt},
      {"binary_shift_caller", Call("binary_shift_leaf", "mov x1,x2"), 5, {},
       {{2, 64, true, false}}, std::nullopt},
      {"binary_shift_narrow", Call("binary_shift_leaf", "mov w1,w2"), 5, {}, {}, std::nullopt},
      {"binary_shift_leaf", "sub x0,x0,x1,asr #4\nret", 3, surviving, {}, std::nullopt},
      {"shift_relay", "b shift_caller", 4, {}, {{2, 64, true, false}}, std::nullopt},
      {"shift_caller", Call("shift_leaf", "mov x0,x2"), 4, {}, {{2, 64, true, false}}, std::nullopt},
      {"shift_narrow", Call("shift_leaf", "mov w0,w2"), 4, {}, {}, std::nullopt},
      {"shift_leaf", "asr x0,x0,#4\nret", 1, {{0, 64, true, false}}, {}, std::nullopt},
      // Callers precede their targets. A reverse sweep sees the same proofs
      // through already published summaries, without borrowing a leaf Source.
      {"outer", "b middle", 3, {}, signed_words, signed_pair},
      {"middle", "b ordinary", 3, {}, signed_words, signed_pair},
      {"ordinary", Call("signed_leaf"), 3, {}, signed_words, signed_pair},
      {"bare", "b unsigned_leaf", 3, {}, unsigned_words, unsigned_pair},
      {"swap", Call("signed_leaf", "mov x4,x0\nmov x0,x1\nmov x1,x4"),
       3, {}, signed_words, signed_pair},
      {"rename", Call("unsigned_leaf", "mov x0,x7\nmov x1,x3"),
       0x88, {}, {{3, 64, false, true}, {7, 64, false, true}}, Product{3, 7, false}},
      {"square", "mov x0,x1\nb signed_leaf", 2, {}, surviving, Product{1, 1, true}},
      {"word_copy", "mov w0,w2\nb signed_leaf", 6, {}, surviving, std::nullopt},
      {"mask_wide", "and x0,x2,#0xffffffff\nb signed_leaf", 6, {}, surviving, std::nullopt},
      {"mask_half", "and x0,x2,#0x1ffff\nb half_leaf", 4, {}, {{2, 16, true, false}}, std::nullopt},
      {"mask_short", "and x0,x2,#0x7fff\nb half_leaf", 4, {}, {}, std::nullopt},
      {"shift_half", "add x0,x2,x3,lsl #16\nb half_leaf", 4, {},
       {{2, 16, true, false}}, std::nullopt},
      {"shift_short", "sub x0,x2,x3,lsl #15\nb half_leaf", 12, {}, {}, std::nullopt},
      {"shift_right", "eor x0,x2,x3,lsr #16\nb half_leaf", 12, {}, {}, std::nullopt},
      {"shift_local", "bic w0,w2,w3,lsl #17\nsxth x0,w0\nret", 4,
       {{2, 16, true, false}}, {}, std::nullopt},
      {"shift_outer", "b shift_half", 4, {}, {{2, 16, true, false}}, std::nullopt},
      {"shift_call", Call("half_leaf", "eor x0,x2,x3,lsl #16"), 12, {},
       {{2, 16, true, false}}, std::nullopt},
      {"shift_join", Call("half_leaf", "cbz x4,1f\nadd x0,x2,x3,lsl #16\nb 2f\n"
          "1: sub x0,x2,x3,lsl #17\n2: nop"), 28, {}, {{2, 16, true, false}}, std::nullopt},
      {"shift_join_short", Call("half_leaf", "cbz x4,1f\nadd x0,x2,x3,lsl #16\nb 2f\n"
          "1: sub x0,x2,x3,lsl #15\n2: nop"), 28, {}, {}, std::nullopt},
      {"shift_wide", "orr x0,x2,x3,lsl #32\nb signed_leaf", 14, {}, surviving, std::nullopt},
      {"insert_half", Call("half_leaf", "ubfx x0,x2,#0,#16"), 4, {},
       {{2, 16, true, false}}, std::nullopt},
      {"half_leaf", "sxth x0,w0\nret", 1, {{0, 16, true, false}}, {}, std::nullopt},
      // Three inputs and a second output force dense ABI packing. A
      // partial dependency must not be rounded up into an interpretation.
      {"masked_tail", "b masked_leaf", 7, {}, {}, std::nullopt},
      {"masked_leaf", "umaddl x0,w0,w1,x2\nand x0,x0,#0x1ffff\nadd x3,x0,#1\nret",
       7, {{0, 32, false, true}, {1, 32, false, true}}, {}, std::nullopt},
      {"full_tail", "b full_leaf", 7, {}, {{0, 32, false, true}, {1, 32, false, true}}, std::nullopt},
      {"full_leaf", "umaddl x0,w0,w1,x2\nand x0,x0,#0xffffffff\nadd x3,x0,#1\nret",
       7, {{0, 32, false, true}, {1, 32, false, true}}, {}, std::nullopt},
      {"calculated", Call("signed_leaf", "add x0,x2,#1"), 6, {}, surviving, std::nullopt},
      {"unknown_result", Call("signed_leaf", {}, "eor x0,x0,x2"), 7, {}, signed_words, std::nullopt},
      {"biased", Call("signed_leaf", {}, "add x0,x0,#1"), 3, {}, signed_words, std::nullopt},
      {"biased_corrected", Call("corrected_leaf", {}, "add x0,x0,#1"), 3, {}, unsigned_words,
       std::nullopt},
      {"biased_relay", Call("biased_corrected", {}, "add x0,x0,#2"), 3, {}, unsigned_words,
       std::nullopt},
      {"divide_then_adjust", "sdiv x3,x0,x1\nadd x0,x3,#7\nret", 3, signed_words, {}, std::nullopt},
      {"quotient_join", "cbz x2,1f\nudiv x3,x0,x1\nb 2f\n1: udiv x3,x1,x0\n"
                        "2: add x0,x3,#1\nret", 7, unsigned_words, {}, std::nullopt},
      {"incoming_quotient", "cbz x2,1f\nudiv x3,x0,x1\n1: add x0,x3,#1\nret",
       15, unsigned_words, {}, std::nullopt},
      {"mixed_quotient", "cbz x2,1f\nudiv x3,x0,x1\nb 2f\n1: sdiv x3,x1,x0\n"
                         "2: add x0,x3,#1\nret", 7, conflict, {}, std::nullopt},

      // The division consumes the returned X0, never the old argument.
      // A further caller observes both kinds of use as forwarded evidence.
      {"aggregate_outer", "b local_after_call", 7, {}, aggregate, std::nullopt},
      {"local_after_call", Call("signed_leaf", {}, "udiv x0,x0,x2"),
       7, third, signed_words, std::nullopt},
      {"two_calls", Call("signed_leaf", {}, "bl unsigned_leaf"), 3, {},
       {{0, 64, true, false}, {1, 64, true, true}}, std::nullopt},

      // A word copy passes only the 32-bit interpretation of the second
      // argument. Exchanging the two views makes their uses distinguishable.
      {"mixed_tail", "b mixed_leaf", 3, {}, mixed, std::nullopt},
      {"mixed_word", Call("mixed_leaf", "mov w1,w2"), 5, {},
       {{0, 32, true, false}, {2, 32, true, false}}, std::nullopt},
      {"mixed_swap", Call("mixed_leaf", "mov x4,x0\nmov x0,x1\nmov x1,x4"), 3, {},
       {{0, 32, true, false}, {0, 64, false, true}, {1, 32, true, false}}, std::nullopt},

      // Union the uses of reachable sites but intersect their normal results.
      {"either_sign", "cbz x2,1f\nb signed_leaf\n1: b unsigned_leaf",
       7, {}, conflict, std::nullopt},
      {"same_result", "cbz x2,1f\nsmulh x0,x1,x0\nret\n1: b signed_leaf",
       7, signed_words, signed_words, signed_pair},
      {"different_result", "cbz x2,1f\numulh x0,x1,x0\nret\n1: b signed_leaf",
       7, unsigned_words, signed_words, std::nullopt},
      {"unknown_exit", "cbz x2,1f\nb signed_leaf\n1: add x0,x0,x1\nret",
       7, {}, signed_words, std::nullopt},
      {"merged_same", Call("signed_leaf", "cbz x3,1f\nmov x0,x2\nb 2f\n1: mov x0,x2\n2: nop"),
       14, {}, {{1, 64, true, false}, {2, 64, true, false}}, Product{1, 2, true}},
      {"merged_other", Call("signed_leaf", "cbz x3,1f\nmov x0,x2\nb 2f\n1: mov x0,x4\n2: nop"),
       30, {}, surviving, std::nullopt},

      // The loop counter aliases the actual entry slot. The product depends
      // only on X0 and the reloaded X1, not on the changing counter.
      {"effect_tail", "b stack_leaf", 7, {}, signed_words, signed_pair},
      {"effect_call", Call("stack_leaf"), 7, {}, signed_words, signed_pair},
      {"stack_leaf", "sub sp,sp,#16\nstr x1,[sp,#8]\n1: cbz x2,2f\nsub x2,x2,#1\n"
                     "b 1b\n2: ldr x3,[sp,#8]\nsmulh x0,x0,x3\nadd sp,sp,#16\nret",
       7, signed_words, {}, signed_pair},

      // Corrections change the normal result, not the machine interpretation.
      {"corrected_tail", "b corrected_leaf", 3, {}, unsigned_words, signed_pair},
      {"corrected_return", Call("unsigned_leaf", "mov x4,x0",
          "asr x5,x4,#63\nmadd x0,x5,x1,x0\nasr x5,x1,#63\nmadd x0,x5,x4,x0"),
       3, {}, unsigned_words, signed_pair},
      {"corrected_leaf", "umulh x4,x0,x1\nasr x5,x0,#63\nmadd x4,x5,x1,x4\n"
                         "asr x5,x1,#63\nmadd x0,x5,x0,x4\nret",
       3, unsigned_words, {}, signed_pair},
      {"mixed_leaf", "sdiv w0,w0,w1\nudiv x0,x0,x1\nret", 3, mixed, {}, std::nullopt},
      {"signed_leaf", "smulh x0,x0,x1\nret", 3, signed_words, {}, signed_pair},
      {"unsigned_leaf", "umulh x0,x0,x1\nret", 3, unsigned_words, {}, unsigned_pair},
  };
}

string Assemble(const std::vector<Example>& examples, bool big) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("calls.S");
  out << ".text\n";
  for (const auto& example : examples) {
    const auto& name = example.symbol;
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << example.body << "\n.size " << name << ",.-" << name << '\n';
  }
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           big ? "-mbig-endian" : "-mlittle-endian",
                           "-c", "calls.S", "-o", "calls.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static",
                           "-Ttext=0x400000", "-e", "outer", "-o", "sample", "calls.o"});
  return cli_fixture::Read("sample");
}

void CheckUses(const string& context, const Uses& actual, const Uses& expected) {
  Require(actual.size() == expected.size(),
          context + ": unexpected use count " + std::to_string(actual.size()));
  for (std::size_t i = 0; i < expected.size(); ++i) {
    const auto& a = actual[i];
    const auto& e = expected[i];
    Require(a.slot == e.slot && a.bits == e.bits && a.signed_use == e.signed_use &&
                a.unsigned_use == e.unsigned_use,
            context + ": wrong slot, width or interpretation at row " + std::to_string(i));
  }
}

void Check(const Example& example, const artifact::Source& source) {
  const auto& name = example.symbol;
  const auto& signature = source.scalar.result_bits ? source.scalar :
                          source.computation.result_bits ? source.computation : source.stateful;
  Require(signature.result_register == 0 && signature.result_bits == 64 &&
              signature.inputs == example.inputs,
          name + ": missing or incorrect machine interface\n" + source.text);
  if (name == "stack_leaf") {
    Require(source.stateful_references == 4 && source.frame_slots.size() == 1 &&
                source.frame_slots.front().offset == -8 && source.frame_slots.front().bits == 64,
            name + ": lost loop reference or stack slot");
  }
  if (name == "effect_call" || name == "effect_tail") {
    Require(source.stateful_calls.size() == 1 && source.stateful_calls.front().references == 4 &&
                source.stateful_calls.front().tail == (name == "effect_tail"),
            name + ": missing reference call proof");
  }
  CheckUses(name + " local", source.integer_parameter_uses, example.local);
  CheckUses(name + " forwarded", source.forwarded_integer_uses, example.forwarded);
  const auto factors = source.forwarded_product_inputs;
  if (name == "corrected_tail" || name == "outer" || name == "effect_call")
    Require(factors.signed_inputs == 3 && !factors.unsigned_inputs, name + ": lost signed factors");
  if (name == "corrected_return" || name == "rename")
    Require(factors.unsigned_inputs == example.inputs && !factors.signed_inputs, name + ": wrong factors");
  if (name == "merged_other" || name == "word_copy")
    Require(factors.signed_inputs == 2 && !factors.unsigned_inputs, name + ": stale factor");
  Require(source.high_product_result == example.result, name + ": incorrect high product result");
  const auto has = [&](const char* text) { return source.text.find(text) != string::npos; };
  if (name == "biased" || name == "biased_corrected")
    Require(has("const u64 signed_high_product") && !has("unsigned_high_product"), source.text);
  if (name == "biased_relay")
    Require(factors.signed_inputs == 3 && !has("high_product"), source.text);
  if (name == "divide_then_adjust") Require(has("const u64 signed_quotient"), source.text);
  if (name == "quotient_join") Require(has("unsigned_quotient"), source.text);
  if (name == "mixed_quotient" || name == "incoming_quotient")
    Require(!has("quotient"), source.text);
}

using Sources = std::map<string, string>;
enum class Order { kCallerFirst, kCalleeFirst, kConcurrent };

Sources Inspect(const string& image, const std::vector<Example>& examples, bool big, Order order) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  Sources sources;
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
    const auto expected_order = big ? artifact::ByteOrder::kBig : artifact::ByteOrder::kLittle;
    Require(backend.Describe().order == expected_order, "wrong ELF byte order");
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
  for (bool big : {false, true}) {
    const auto image = Assemble(examples, big);
    const auto first = Inspect(image, examples, big, Order::kCallerFirst);
    Require(Inspect(image, examples, big, Order::kCalleeFirst) == first, "order-dependent source");
    Require(Inspect(image, examples, big, Order::kConcurrent) == first, "thread-dependent source");
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

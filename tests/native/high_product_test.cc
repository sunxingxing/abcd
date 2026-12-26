// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <barrier>
#include <bit>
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

struct Example {
  string symbol, body;
  // Independent masks of physical SMULH and UMULH operands. Arithmetic
  // corrections change the result interpretation, never these observations.
  unsigned signed_inputs, unsigned_inputs;
  std::optional<artifact::HighProductResult> result;
  unsigned result_bits = 64;
};

std::vector<Example> Examples() {
  using Product = artifact::HighProductResult;
  const Product signed_pair{1, 2, true}, unsigned_pair{1, 2, false};
  constexpr unsigned pair = (1u << 1) | (1u << 2);
  const string high = "umulh x0,x2,x1\n";
  // ASR yields -1 or 0, so add the two products modulo 2^64.
  const string first = "asr x3,x1,#63\nmul x3,x2,x3\nadd x0,x0,x3\n";
  const string second = "asr x4,x2,#63\nmadd x0,x4,x1,x0\n";
  const string corrected = high + first + second;
  // LSR yields +1 or 0 instead. The selected terms must be subtracted.
  const string bits = "lsr x3,x1,#63\nmsub x0,x3,x2,x0\nlsr x4,x2,#63\nmsub x0,x1,x4,x0\n";
  const string masks = "asr x3,x2,#63\nand x3,x3,x1\nsub x0,x0,x3\n"
                       "asr x4,x1,#63\nand x4,x2,x4\nsub x0,x0,x4\n";
  const string prologue = "sub sp,sp,#16\nstr x1,[sp]\nstr x2,[sp,#8]\n";
  const string reload = "ldr x5,[sp,#8]\nldr x6,[sp]\numulh x0,x5,x6\n";
  const string epilogue = "add sp,sp,#16\nret";
  const string loop = high + "1: cbz x7,2f\nsub x7,x7,#1\n";
  const string back = "b 1b\n2: ret";
  return {
      // A forwarded signature alone supplies no local multiplication proof.
      {"tail", "b direct_signed", 0, 0, std::nullopt},
      {"direct_signed", "smulh x0,x1,x2\nret", pair, 0, signed_pair},
      {"direct_unsigned", high + "ret", 0, pair, unsigned_pair},
      {"in_place", "smulh x0,x7,x0\nret", 0x81, 0, Product{0, 7, true}},
      {"square", "umulh x0,x2,x2\nret", 0, 4, Product{2, 2, false}},
      {"signed_square", "smulh x0,x1,x1\nret", 2, 0, Product{1, 1, true}},
      {"corrected_square", "umulh x0,x1,x1\nasr x3,x1,#63\nmadd x0,x3,x1,x0\n"
                           "madd x0,x1,x3,x0\nret", 0, 2, Product{1, 1, true}},
      {"corrected_add", corrected + "ret", 0, pair, signed_pair},
      {"corrected_bits", high + bits + "ret", 0, pair, signed_pair},
      {"corrected_masks", high + masks + "ret", 0, pair, signed_pair},
      {"spilled_inputs", prologue + reload + epilogue, 0, pair, unsigned_pair},
      {"spilled_corrected", prologue + reload + first + second + epilogue, 0, pair, signed_pair},
      {"reload_result", "sub sp,sp,#16\n" + corrected +
                        "str x0,[sp]\nmov x0,#0\nldr x0,[sp]\n" + epilogue, 0, pair, signed_pair},
      {"reload_narrow", "sub sp,sp,#16\n" + high +
                        "str w0,[sp]\nldrsw x0,[sp]\n" + epilogue, 0, pair, std::nullopt},
      {"undo_corrections", "smulh x0,x1,x2\nasr x3,x1,#63\nmsub x0,x3,x2,x0\n"
                           "asr x3,x2,#63\nmsub x0,x3,x1,x0\nret", pair, 0, unsigned_pair},

      // Each mutation preserves a real UMULH and a callable interface.
      {"missing_term", high + first + "ret", 0, pair, std::nullopt},
      {"duplicate_term", high + first + first + "ret", 0, pair, std::nullopt},
      {"wrong_factor", high + first + "asr x4,x2,#63\nmadd x0,x4,x5,x0\nret",
       0, pair, std::nullopt},
      {"wrong_sign_bit", high + first + "asr x4,x2,#62\nmadd x0,x4,x1,x0\nret",
       0, pair, std::nullopt},
      {"added_bit", high + first + "lsr x4,x2,#63\nmadd x0,x4,x1,x0\nret",
       0, pair, std::nullopt},
      {"subtracted_mask", high + first + "asr x4,x2,#63\nmsub x0,x4,x1,x0\nret",
       0, pair, std::nullopt},
      {"bit_not_mask", high + first + "lsr x4,x2,#63\nand x4,x4,x1\nsub x0,x0,x4\nret",
       0, pair, std::nullopt},
      {"narrow_mask", high + first + "asr w4,w2,#31\nmadd x0,x4,x1,x0\nret",
       0, pair, std::nullopt},
      {"narrow_result", high + "mov w0,w0\nret", 0, pair, std::nullopt, 32},
      {"lost_high_bits", high + "mov w3,w0\nmov x0,x3\nret", 0, pair, std::nullopt},
      {"biased", corrected + "add x0,x0,#1\nret", 0, pair, std::nullopt},
      {"unknown_expression", high + "eor x0,x0,x3\nret", 0, pair, std::nullopt},
      {"different_result", "sub sp,sp,#16\numulh x3,x1,x2\nstr x3,[sp]\nmov x0,x1\n" +
                           epilogue, 0, pair, std::nullopt},

      // Exercise both a common return and physically distinct RET sites.
      {"joined", "cbz x7,1f\numulh x0,x1,x2\nb 2f\n1: " + high + "2: ret",
       0, pair, unsigned_pair},
      {"equivalent_join", "cbz x7,1f\nsmulh x0,x1,x2\nb 2f\n1: " + corrected + "2: ret",
       pair, pair, signed_pair},
      {"replaced_spill", "sub sp,sp,#16\n" + high +
                         "str x0,[sp]\ncbz x7,1f\nstr x1,[sp]\n1: ldr x0,[sp]\n" + epilogue,
       0, pair, std::nullopt},
      {"equivalent_returns", "cbz x7,1f\nsmulh x0,x1,x2\nret\n1: " + corrected + "ret",
       pair, pair, signed_pair},
      {"conflicting_sign", "cbz x7,1f\nsmulh x0,x1,x2\nret\n1: " + high + "ret",
       pair, pair, std::nullopt},
      {"conflicting_slot", "cbz x7,1f\numulh x0,x1,x3\nret\n1: " + high + "ret",
       0, pair | 8, std::nullopt},
      {"unknown_return", "cbz x7,1f\n" + high + "ret\n1: add x0,x1,x2\nret",
       0, pair, std::nullopt},
      {"unknown_first", "cbz x7,1f\nadd x0,x1,x2\nret\n1: " + high + "ret",
       0, pair, std::nullopt},
      {"mixed_tail", "cbz x7,1f\n" + high + "ret\n1: b direct_signed", 0, pair, std::nullopt},
      {"unknown_join", high + "cbz x7,1f\nadd x0,x0,#1\n1: ret", 0, pair, std::nullopt},
      // Both loops can return immediately. Only the second backedge
      // invalidates the initial result, without changing either input.
      {"stable_loop", loop + "mov x5,x0\nmov x0,x5\n" + back, 0, pair, unsigned_pair},
      {"changed_loop", loop + "add x0,x0,#1\n" + back, 0, pair, std::nullopt},
  };
}

string Assemble(const std::vector<Example>& examples, bool big) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("products.S");
  out << ".text\n";
  for (const auto& example : examples) {
    const auto& name = example.symbol;
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << example.body << "\n.size " << name << ",.-" << name << '\n';
  }
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           big ? "-mbig-endian" : "-mlittle-endian",
                           "-c", "products.S", "-o", "products.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static",
                           "-Ttext=0x400000", "-e", "tail", "-o", "sample", "products.o"});
  return cli_fixture::Read("sample");
}

void Check(const Example& example, const artifact::Source& source) {
  const auto& name = example.symbol;
  const auto& signature = source.scalar.result_bits ? source.scalar :
                          source.computation.result_bits ? source.computation : source.stateful;
  const unsigned operands = example.signed_inputs | example.unsigned_inputs;
  Require(signature.result_register == 0 && signature.result_bits == example.result_bits &&
              (signature.inputs & operands) == operands && (signature.wide_inputs & operands) == operands,
          name + ": missing machine interface\n" + source.text);
  if (name == "tail")
    Require(signature.inputs == 6 && signature.wide_inputs == 6, "lost forwarded arguments");
  if (name.starts_with("spilled_")) {
    for (auto offset : {-16, -8}) {
      const auto& slots = source.frame_slots;
      const auto slot = std::ranges::find(slots, offset, &artifact::FrameSlot::offset);
      Require(slot != slots.end() && slot->bits == 64 && slot->loads == 1 && slot->stores == 1,
              name + ": missing input spill");
    }
  }
  auto uses = source.integer_parameter_uses.begin();
  for (auto mask = operands; mask; mask &= mask - 1) {
    const auto slot = std::countr_zero(mask);
    const unsigned bit = 1u << slot;
    Require(uses != source.integer_parameter_uses.end() && uses->slot == slot && uses->bits == 64 &&
                uses->signed_use == bool(example.signed_inputs & bit) &&
                uses->unsigned_use == bool(example.unsigned_inputs & bit),
            name + ": incorrect machine use at slot " + std::to_string(slot));
    ++uses;
  }
  Require(uses == source.integer_parameter_uses.end(), name + ": unexpected machine use");
  const auto& result = source.high_product_result;
  Require(result.has_value() == example.result.has_value(), name + ": incorrect result presence");
  if (result)
    Require(result->first == example.result->first && result->second == example.result->second &&
                result->is_signed == example.result->is_signed,
            name + ": wrong high product operands or sign");
}

using Sources = std::map<string, string>;

Sources Inspect(const string& image, const std::vector<Example>& examples, bool big, bool parallel) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  Sources sources;
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
    Require(backend.Describe().order == (big ? artifact::ByteOrder::kBig : artifact::ByteOrder::kLittle),
            "wrong ELF byte order");
    std::map<string, std::size_t> slots;
    for (const auto& function : backend.Functions())
      Require(slots.emplace(string(function.name), slots.size()).second, "duplicate function");
    auto sweep = [&] {
      Sources texts;
      for (const auto& example : examples) {
        auto result = backend.Recover(slots.at(example.symbol));
        if (const auto* failure = std::get_if<artifact::Failure>(&result))
          throw std::runtime_error(example.symbol + ": " + string(failure->reason));
        auto& source = std::get<artifact::Source>(result);
        Check(example, source);
        texts.emplace(example.symbol, std::move(source.text));
      }
      return texts;
    };
    if (parallel) {
      std::barrier start(2);
      auto reader = [&] {
        start.arrive_and_wait();
        return sweep();
      };
      auto other = std::async(std::launch::async, reader);
      sources = reader();
      Require(other.get() == sources, "concurrent recovery changed source");
    } else {
      sources = sweep();
      Require(sweep() == sources, "cached recovery changed source");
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
    const auto first = Inspect(image, examples, big, false);
    Require(Inspect(image, examples, big, true) == first, "thread-dependent source");
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

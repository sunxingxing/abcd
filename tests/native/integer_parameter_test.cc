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

struct Example {
  string symbol, body;
  std::vector<Use> expected;
  bool has_interface = true;
};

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
      {"loaded", "sub sp,sp,#16\nstr x1,[sp,#8]\nldr x0,[sp,#8]\nsdiv x0,x0,x2\n"
                 "add sp,sp,#16\nret", {{2, 64, signed_use}}},
      {"neutral", "asr x0,x0,#3\nadd x0,x0,w1,sxtw\nret", {}},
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
  return examples;
}

void Assemble(const std::vector<Example>& examples) {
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
                           "-c", "parameters.S", "-o", "parameters.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "tail",
                           "-o", "sample", "parameters.o"});
}

void Check(const Example& example, const artifact::Source& source) {
  const auto& name = example.symbol;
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

Sources Inspect(const string& image, const std::vector<Example>& examples, Order order) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  Sources sources;
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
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
  Assemble(examples);
  const auto image = cli_fixture::Read("sample");
  const auto first = Inspect(image, examples, Order::kCallerFirst);
  Require(Inspect(image, examples, Order::kCalleeFirst) == first, "order-dependent source");
  Require(Inspect(image, examples, Order::kConcurrent) == first, "thread-dependent source");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <barrier>
#include <cstdint>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <memory>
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

using Members = artifact::AddressMembers;
using Layouts = std::vector<artifact::ParameterLayout>;

struct Example {
  string symbol, body;
  Layouts expected;
};

string Ordinary(const string& prepare, const string& callee) {
  return "str x30,[sp,#-16]!\n" + prepare + "\nbl " + callee + "\nldr x30,[sp],#16\nret";
}

// Keep the entry pointer in a preserved register across the first BL.
string TwoReads(const string& first, const string& second) {
  return "stp x19,x30,[sp,#-16]!\nmov x19,x1\n" + first + "\nbl read_word\n" +
         second + "\nbl read_wide\nldp x19,x30,[sp],#16\nret";
}

std::vector<Example> Examples() {
  const auto record = std::make_shared<const Members>(
      Members{{0, 64, true, false}, {8, 16, true, false}});
  const auto byte = std::make_shared<const Members>(
      Members{{5, 8, true, false}});
  const auto half = std::make_shared<const Members>(
      Members{{6, 16, false, true}});
  const auto updated = std::make_shared<const Members>(
      Members{{2, 16, true, true}, {8, 32, true, false}});
  const auto relative = std::make_shared<const Members>(
      Members{{0, 32, true, false}, {8, 64, true, false}});
  const auto normalized = std::make_shared<const Members>(
      Members{{8, 32, true, false}, {24, 64, true, false}});
  const artifact::AddressIndex scaled{2, 32, false, 16};
  std::vector<Example> examples{
      // Callers precede callees. The first solve must compose a negative
      // displacement through a rename, a BL and another tail transfer.
      {"outer", "mov x5,x7\nb ordinary", {{7, -16, {}, record, true}}},
      {"ordinary", Ordinary("sub x2,x5,#32", "shifted"), {{5, -16, {}, record, true}}},
      {"shifted", "add x3,x2,#16\nb read_record", {{2, 16, {}, record, true}}},

      // The dynamic term belongs to the caller, not to either member.
      {"rename_base", "mov x1,x6\nb scaled", {{6, 0, scaled, record, true}}},
      {"scaled", "add x3,x1,w2,uxtw #4\nb read_record", {{1, 0, scaled, record, true}}},
      {"double_stride", Ordinary("add x3,x1,x2,lsl #5", "read_record"),
       {{1, 0, {2, 64, false, 32}, record, true}}},
      {"word_scaled", "mov w8,w2\nadd x3,x1,x8,lsl #5\nb read_record",
       {{1, 0, {2, 32, false, 32}, record, true}}},
      {"word_signed", "mov w8,w2\nadd x3,x1,w8,sxtw #4\nb read_record",
       {{1, 0, {2, 32, true, 16}, record, true}}},
      {"word_arithmetic", "add w8,w2,#1\nadd x3,x1,x8,lsl #5\nb read_record", {}},
      {"truncated_sum", "add x8,x2,#1\nmov w8,w8\nadd x3,x1,x8,lsl #5\nb read_record", {}},
      {"two_indices", "add x1,x5,x4,lsl #5\nb scaled", {}},
      {"indexed_leaf", "add x8,x3,w2,uxtw #4\nldr x1,[x8]\nldrh w0,[x8,#8]\nadd x0,x1,x0\nret",
       {{3, 0, scaled, record, false}}},
      {"independent_indices", "add x3,x1,x4,lsl #5\nb indexed_leaf", {}},
      {"renamed_index", "mov x3,x1\nmov x2,x4\nb indexed_leaf",
       {{1, 0, {4, 32, false, 16}, record, true}}},
      {"renamed_word", "mov x3,x1\nmov w2,w4\nb indexed_leaf",
       {{1, 0, {4, 32, false, 16}, record, true}}},
      {"truncated_wide", "mov w2,w4\nb double_stride", {}},
      {"scaled_word", "lsl w2,w4,#1\nb indexed_leaf", {}},
      {"overwritten_index", "mov x2,#1\nb indexed_leaf", {}},
      {"unresolved_index", "cbz x0,1f\nmov x2,x4\n1: b indexed_leaf", {}},
      {"shift_before_extension", "add x2,x2,#1\nb indexed_leaf", {}},
      // [8,10) lies outside an eight-byte element. Do not keep a partial layout.
      {"short_stride", "add x3,x1,x2,lsl #3\nb read_record", {}},
      {"narrowed", "mov w3,w1\nb read_record", {}},
      {"unknown_base", "mov x3,x8\nb read_record", {}},

      // Separate physical tail sites give two valid arguments. Combining
      // them is legal only when their anchors agree for each entry base.
      {"conflict", "cbz x0,1f\nadd x3,x1,#16\nb read_byte\n1: add x3,x1,#32\nb read_byte", {}},
      {"same_anchor", "cbz x0,1f\nadd x3,x1,#16\nb read_byte\n1: add x3,x1,#16\nb read_byte",
       {{1, 16, {}, byte, true}}},
      {"two_bases", "cbz x0,1f\nmov x3,x5\nb read_byte\n1: mov x3,x1\nb read_byte",
       {{1, 0, {}, byte, true}, {5, 0, {}, byte, true}}},

      // Only the common caller normalizes distinct anchors. Its caller
      // adds a new displacement without shifting either member again.
      {"relay_reads", "add x1,x5,#16\nb separate_reads", {{5, 16, {}, normalized, true}}},
      {"separate_reads", TwoReads("add x3,x19,#8", "add x3,x19,#16"),
       {{1, 0, {}, normalized, true}}},
      {"common_reads", TwoReads("add x3,x19,#8", "add x3,x19,#8"),
       {{1, 8, {}, relative, true}}},
      {"overlap_reads", TwoReads("add x3,x19,#12", "mov x3,x19"), {}},
      {"negative_reads", TwoReads("sub x3,x19,#8", "mov x3,x19"), {}},
      {"branch_reads", "cbz x0,1f\nadd x3,x1,#8\nb read_word\n1: add x3,x1,#8\nb read_wide",
       {{1, 8, {}, relative, true}}},
      {"split_reads", "cbz x0,1f\nadd x3,x1,#8\nb read_word\n1: add x3,x1,#16\nb read_wide", {}},
      {"scaled_reads", "stp x19,x30,[sp,#-16]!\nadd x19,x1,w2,uxtw #4\nmov x3,x19\n"
                       "bl read_word\nmov x3,x19\nbl read_wide\nldp x19,x30,[sp],#16\nret",
       {{1, 0, scaled, relative, true}}},
      {"different_extensions", "stp x19,x20,[sp,#-32]!\nstr x30,[sp,#16]\nmov x19,x1\nmov w20,w2\n"
                               "add x3,x19,w20,uxtw #4\nbl read_word\nadd x3,x19,w20,sxtw #4\n"
                               "bl read_wide\nldr x30,[sp,#16]\nldp x19,x20,[sp],#32\nret", {}},
      {"read_word", "ldr w0,[x3]\nret",
       {{3, 0, {}, std::make_shared<const Members>(Members{{0, 32, true, false}}), false}}},
      {"read_wide", "ldr x0,[x3,#8]\nret",
       {{3, 0, {}, std::make_shared<const Members>(Members{{8, 64, true, false}}), false}}},

      // The same interval can be read or written on mutually exclusive exits.
      {"access_half", "cbz x1,1f\nb read_half\n1: b write_half",
       {{3, 0, {}, std::make_shared<const Members>(Members{{6, 16, true, true}}), true}}},
      {"read_half", "ldrh w0,[x3,#6]\nret",
       {{3, 0, {}, std::make_shared<const Members>(Members{{6, 16, true, false}}), false}}},

      // The field offset stays relative to its object at every level.
      {"byte_outer", Ordinary("mov x1,x6", "byte_middle"), {{6, -8, {}, byte, true}}},
      {"byte_middle", Ordinary("sub x3,x1,#8", "read_byte"), {{1, -8, {}, byte, true}}},
      {"write_tail", "b write_half", {{3, 0, {}, half, true}}},
      {"write_half", "strh w0,[x3,#6]\nret", {{3, 0, {}, half, false}}},
      // Sign extension changes the result width, never the memory width.
      {"read_byte", "ldrsb x0,[x3,#5]\nret", {{3, 0, {}, byte, false}}},
      {"read_record", "ldr x8,[x3]\nldrh w0,[x3,#8]\nadd x0,x8,x0\nret",
       {{3, 0, {}, record, false}}},
      {"update_fields", "ldrh w8,[x3,#2]\nstrh w1,[x3,#2]\nldr w0,[x3,#8]\nadd w0,w0,w8\nret",
       {{3, 0, {}, updated, false}}},
  };
  // Exercise multiple directory pages and a deep chain in reverse
  // dependency order. Every transfer shares the leaf's relative members.
  constexpr unsigned depth = 257;
  for (unsigned n = 0; n < depth; ++n) {
    auto next = n + 1 == depth ? "read_byte" : "level" + std::to_string(n + 1);
    examples.push_back({"level" + std::to_string(n), "add x3,x3,#8\nb " + next,
                        {{3, 8 * (depth - n), {}, byte, true}}});
  }
  return examples;
}

void Assemble(const std::vector<Example>& examples) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("layouts.S");
  out << ".text\n";
  for (const auto& [name, body, expected] : examples)
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << body << "\n.size " << name << ",.-" << name << '\n';
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           "-c", "layouts.S", "-o", "layouts.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "outer",
                           "-o", "sample", "layouts.o"});
}

void Check(const Example& example, const artifact::Source& source) {
  const auto& name = example.symbol;
  const auto& layouts = source.parameter_layouts;
  Require(layouts.size() == example.expected.size(), name + ": unexpected layout count");
  for (std::size_t i = 0; i < layouts.size(); ++i) {
    const auto& actual = layouts[i];
    const auto& expected = example.expected[i];
    Require(actual.base == expected.base && actual.displacement == expected.displacement &&
                actual.index == expected.index && actual.through_call == expected.through_call &&
                actual.combined == expected.combined,
            name + ": incorrect layout anchor or provenance");
    Require(actual.members && *actual.members == *expected.members, name + ": incorrect members");
  }
  if (name == "read_byte")
    Require(source.load_bits == 64 && source.load_result == 0, "expected sign-extended X0");
  if (name == "conflict" || name == "same_anchor" || name == "two_bases")
    Require(source.address_arguments.size() == 2, name + ": lost one of the two call sites");
  if (name == "read_record" || name == "update_fields" || name == "indexed_leaf")
    Require(source.address_fields.size() == 2, name + ": missing local fields");
  if (layouts.empty() || layouts.front().through_call)
    Require(!source.addresses.Registers() && source.address_fields.empty() &&
                source.indexed_accesses.empty(),
            name + ": callee layout incorrectly attributed to local memory accesses");
}

void Inspect(const string& image, const std::vector<Example>& examples, bool concurrent) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  std::shared_ptr<const Members> retained;
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
    std::map<string, std::size_t> slots;
    for (const auto& function : backend.Functions())
      Require(slots.emplace(string(function.name), slots.size()).second, "duplicate function");
    auto recover = [&](const Example& example) {
      auto result = backend.Recover(slots.at(example.symbol));
      if (const auto* failure = std::get_if<artifact::Failure>(&result))
        throw std::runtime_error(example.symbol + ": " + string(failure->reason));
      auto& source = std::get<artifact::Source>(result);
      Check(example, source);
      const auto& name = example.symbol;
      using Steps = std::vector<artifact::AddressStep>;
      if (name == "relay_reads") {
        Require(source.address_steps == Steps{{0, slots.at("separate_reads")}},
                name + ": expected only the immediate hop");
      } else if (name == "access_half") {
        Require(source.address_steps == Steps{{0, slots.at("read_half")}, {1, slots.at("write_half")}},
                name + ": missing read or write edge");
      } else if (name == "separate_reads" || name == "common_reads" || name == "scaled_reads" ||
                 name == "branch_reads" || name == "split_reads" || name == "overlap_reads" ||
                 name == "negative_reads" || name == "different_extensions") {
        const auto& arguments = source.address_arguments;
        Require(arguments.size() == 2 && arguments[0].base == 1 && arguments[1].base == 1,
                name + ": both calls must retain their entry origin");
        const Steps expected{{0, slots.at("read_word")}, {1, slots.at("read_wide")}};
        Require(source.address_steps == (example.expected.empty() ? Steps{} : expected),
                name + ": incorrect layout paths");
        if (name == "different_extensions")
          Require(arguments[0].index == artifact::AddressIndex{2, 32, false, 16} &&
                      arguments[1].index == artifact::AddressIndex{2, 32, true, 16},
                  name + ": missing conflicting index evidence");
      }
      return std::move(source.text);
    };
    auto sweep = [&] {
      std::vector<string> texts;
      for (const auto& example : examples) texts.push_back(recover(example));
      return texts;
    };
    if (concurrent) {
      // Race two readers on the same fresh backend, including its first
      // call-index construction. Neither thread owns a separate frontend.
      std::barrier start(2);
      auto reader = [&] {
        start.arrive_and_wait();
        return sweep();
      };
      auto other = std::async(std::launch::async, reader);
      const auto texts = reader();
      Require(other.get() == texts, "concurrent recovery changed source");
    } else {
      const auto cold = sweep();
      Require(sweep() == cold, "cached recovery changed source");
    }
    const auto first = std::get<artifact::Source>(backend.Recover(slots.at("level0")));
    const auto last = std::get<artifact::Source>(backend.Recover(slots.at("level256")));
    retained = first.parameter_layouts.at(0).members;
    Require(retained == last.parameter_layouts.at(0).members, "copied members along the call chain");
    return 0;
  });
  if (const auto* failure = std::get_if<artifact::Failure>(&status))
    throw std::runtime_error("ELF rejected: " + string(failure->reason));
  Require(std::get<int>(status) == 0, "ELF visit failed");
  Require(retained && *retained == Members{{5, 8, true, false}},
          "members must outlive the backend and the call index");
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
  Inspect(image, examples, false);
  Inspect(image, examples, true);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

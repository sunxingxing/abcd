// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <exception>
#include <fstream>
#include <iostream>
#include <map>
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
  string symbol, prepare, access;
  bool ordinary;
  std::vector<artifact::AddressArgument> arguments;
  artifact::AddressInputs forwarded{};
  unsigned local_reads = 0;
};

// The access describes the callee. Only the caller's instructions contribute
// to the displacement and index in the argument passed at the call site.
const std::vector<Example> examples{
    {"unchanged", "", "ldr x0,[x3]", false,
     {{0, 3, 3, 0, {}, true, false, false}}, {8, 0, 0}},
    {"renamed", "mov x3,x1", "ldr x0,[x3,x4,lsl #3]", false,
     {{4, 3, 1, 0, {}, true, false, true}}, {2, 0, 2}},
    {"writer", "", "str x0,[x3]", false,
     {{0, 3, 3, 0, {}, false, true, false}}, {0, 8, 0}},
    {"ordinary", "", "ldr x0,[x3]", true,
     {{4, 3, 3, 0, {}, true, false, false}}, {8, 0, 0}},
    {"displaced", "add x3,x1,#24", "ldr x0,[x3,#8]", true,
     {{8, 3, 1, 24, {}, true, false, false}}},
    {"negative_offset", "sub x3,x3,#16", "ldr x0,[x3]", false,
     {{4, 3, 3, -16, {}, true, false, false}}},
    {"post_increment", "ldr x8,[x3],#8", "ldr x0,[x3]", false,
     {{4, 3, 3, 8, {}, true, false, false}}, {}, 8},
    {"pre_decrement", "ldr x8,[x3,#-8]!", "ldr x0,[x3]", false,
     {{4, 3, 3, -8, {}, true, false, false}}, {}, 8},
    {"two_increments", "ldr x8,[x3],#8\nldr x9,[x3],#8", "ldr x0,[x3]", false,
     {{8, 3, 3, 16, {}, true, false, false}}},
    {"conditional_update", "cbz x0,1f\nldr x8,[x3],#8\n1:", "ldr x0,[x3]", false, {}, {}, 8},
    {"scaled", "add x3,x1,x2,lsl #3", "ldr x0,[x3]", false,
     {{4, 3, 1, 0, {2, 64, false, 8}, true, false, false}}},
    {"read_then_forward", "ldr x9,[x1,x2,lsl #3]\nadd x3,x1,x2,lsl #3", "ldr x0,[x3]", false,
     {{8, 3, 1, 0, {2, 64, false, 8}, true, false, false}}, {}, 2},
    {"interior_then_forward", "add x3,x1,x2,lsl #4\nldr x9,[x3,#8]", "ldr x0,[x3,#8]", false,
     {{8, 3, 1, 0, {2, 64, false, 16}, true, false, false}}, {}, 2},
    {"signed_index", "add x3,x1,w2,sxtw #2", "ldr w0,[x3]", true,
     {{8, 3, 1, 0, {2, 32, true, 4}, true, false, false}}},
    {"scaled_field", "add x3,x1,w2,uxtw #4\nadd x3,x3,#8", "ldr x0,[x3]", true,
     {{12, 3, 1, 8, {2, 32, false, 16}, true, false, false}}},
    {"word_field", "mov w8,w2\nadd x3,x1,x8,lsl #5\nadd x3,x3,#8", "ldr x0,[x3]", true,
     {{16, 3, 1, 8, {2, 32, false, 32}, true, false, false}}},
    {"negative_stride", "sub x3,x1,x2,lsl #3", "ldr w0,[x3]", true,
     {{8, 3, 1, 0, {2, 64, false, 0ull - 8}, true, false, false}}},
    {"distinct_terms", "cbz x0,1f\nadd x3,x1,w2,sxtw #3\nb 2f\n1: add x3,x1,w2,uxtw #3\n2:",
     "ldr x0,[x3]", false, {}},
    {"double_index", "add x3,x1,x2,lsl #3\nadd x3,x3,x4,lsl #2", "ldr x0,[x3]", false, {}},
    {"argument_and_index", "add x3,x1,w2,uxtw #4", "ldr x0,[x3,x4,lsl #3]", true,
     {{8, 3, 1, 0, {2, 32, false, 16}, true, false, true}}},
    {"same_origin", "cbz x0,1f\nmov x3,x1\nb 2f\n1: mov x3,x1\n2:", "ldr x0,[x3]", false,
     {{16, 3, 1, 0, {}, true, false, false}}, {2, 0, 0}},
    {"same_offset", "cbz x0,1f\nadd x3,x1,#8\nb 2f\n1: add x3,x1,#8\n2:", "ldr x0,[x3]", false,
     {{16, 3, 1, 8, {}, true, false, false}}},
    {"narrow", "mov w3,w1", "ldr x0,[x3]", false, {}},
    {"different_origin", "cbz x0,1f\nmov x3,x1\nb 2f\n1: mov x3,x2\n2:", "ldr x0,[x3]", false, {}},
    {"different_offset", "cbz x0,1f\nadd x3,x1,#8\nb 2f\n1: add x3,x1,#16\n2:",
     "ldr x0,[x3]", false, {}},
    {"frame", "mov x3,sp", "ldr x0,[x3,#8]", true, {}},
    {"outside_abi", "mov x3,x8", "ldr x0,[x3]", false, {}},
    {"constant", "mov x3,#32", "ldr x0,[x3]", false, {}},
};

void Assemble() {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("arguments.S");
  out << ".text\n";
  auto function = [&](const string& name, const string& body) {
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << body << "\n.size " << name << ",.-" << name << '\n';
  };
  // Each caller owns a distinct leaf so no earlier example warms its summary.
  for (const auto& example : examples) {
    const auto leaf = "leaf_" + example.symbol;
    string body;
    if (example.ordinary) body = "str x30,[sp,#-16]!\n";
    body += example.prepare + (example.ordinary ? "\nbl " : "\nb ") + leaf;
    if (example.ordinary) body += "\nldr x30,[sp],#16\nret";
    function(example.symbol, body);
    function(leaf, example.access + "\nret");
  }
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           "-c", "arguments.S", "-o", "arguments.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "unchanged",
                           "-o", "sample", "arguments.o"});
}

artifact::Source Recover(const artifact::Backend& backend, std::size_t index) {
  auto result = backend.Recover(index);
  if (const auto* failure = std::get_if<artifact::Failure>(&result))
    throw std::runtime_error(string(backend.Functions()[index].name) + ": " + string(failure->reason));
  return std::get<artifact::Source>(std::move(result));
}

void Check(const Example& example, const artifact::Source& source) {
  Require(source.address_arguments == example.arguments, example.symbol + ": wrong address arguments");
  if (example.symbol == "scaled_field" || example.symbol == "word_field" ||
      example.symbol == "negative_stride")
    Require(source.address_fields.empty() && source.text.find("InputElement") == string::npos,
            example.symbol + ": address forwarding invented a local record\n" + source.text);
  if (example.symbol == "scaled_field") {
    const auto member = source.text.find("ElementField<8, 64> element_field3{element2_address};");
    Require(source.text.find("AddressArray<16> array1{address1}") != string::npos &&
                source.text.find("element2_address = array1[index2]") < member &&
                member != string::npos && source.text.find("(s, element_field3.address);", member) != string::npos &&
                source.stateful.ParameterBits(2) == 32, "missing word subscript\n" + source.text);
  } else if (example.symbol == "word_field") {
    const auto publish = source.text.find("s.x8 = index2;");
    const auto element = source.text.find("element3_address = array1[index2];");
    const auto member = source.text.find("ElementField<8, 64> element_field4{element3_address};");
    Require(source.text.find("AddressArray<32> array1{address1}") != string::npos &&
                source.stateful.ParameterBits(2) == 32 && source.text.find("value2") == string::npos &&
                publish == source.text.rfind("s.x8 = index2;") && publish < element && element < member &&
                member != string::npos && source.text.find("(s, element_field4.address);", member) != string::npos,
            "lost the zero-extended input or its publication\n" + source.text);
  } else if (example.symbol == "negative_stride") {
    Require(source.text.find("AddressArray<8> array1{address1}") != string::npos &&
                source.text.find("array1[0ull - index2]") != string::npos &&
                source.stateful.ParameterBits(2) == 64, "missing reverse subscript\n" + source.text);
  }
  const auto& actual = source.forwarded_addresses;
  const auto& expected = example.forwarded;
  Require(actual.reads == expected.reads && actual.writes == expected.writes &&
              actual.indexed == expected.indexed,
          example.symbol + ": incorrect identity forwarding");
  const bool interior = example.symbol == "interior_then_forward";
  const bool shared = example.symbol == "read_then_forward" || interior;
  if (interior) {
    const auto select = source.text.find("const auto element1 = array1[index2];");
    const auto address = source.text.find("element1.address");
    const auto load = source.text.find("element1.field_8.load_le(s)");
    Require(source.strided_fields == 2 && !source.scalar_arrays && source.address_arrays == 2 &&
                select < address && address < load && load != string::npos &&
                source.text.find("array1[") == source.text.rfind("array1[") &&
                source.text.find("element1.field_8.address") == string::npos, source.text);
  } else if (shared) {
    const auto select = source.text.find("const auto element1 = array1[index2];");
    const auto load = source.text.find("element1.load_le(s)");
    const auto forward = source.text.find("element1.address");
    Require(source.scalar_arrays == 2 && source.address_arrays == 2 &&
                source.text.find("GuestArray<64> array1{address1}") < select && select < load &&
                source.text.find("array1[") == source.text.rfind("array1[") &&
                load < forward && forward != string::npos &&
                source.text.find("AddressArray<") == string::npos, source.text);
  }
  Require(source.addresses.reads == example.local_reads && !source.addresses.writes &&
              source.addresses.indexed == (shared ? 2u : 0u),
          example.symbol + ": attributed a callee access to the caller");
}

void Inspect(const string& image) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  const auto status = frontend->Visit(bytes, [](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
    std::map<string, std::size_t> slots;
    for (const auto& function : backend.Functions())
      Require(slots.emplace(string(function.name), slots.size()).second, "duplicate function");
    for (const auto& example : examples) {
      const auto caller = slots.at(example.symbol);
      const auto cold = Recover(backend, caller);
      Check(example, cold);
      const auto leaf = Recover(backend, slots.at("leaf_" + example.symbol));
      Require(leaf.address_arguments.empty(), example.symbol + ": leaf has no calls");
      const auto warm = Recover(backend, caller);
      Check(example, warm);
      Require(cold.text == warm.text && cold.address_arguments == warm.address_arguments,
              example.symbol + ": cold and cached recovery disagree");
    }
    return 0;
  });
  if (const auto* failure = std::get_if<artifact::Failure>(&status))
    throw std::runtime_error("ELF rejected: " + string(failure->reason));
  Require(std::get<int>(status) == 0, "ELF visit failed");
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
  Assemble();
  Inspect(cli_fixture::Read("sample"));
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

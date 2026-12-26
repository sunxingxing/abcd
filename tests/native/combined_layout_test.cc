// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <barrier>
#include <cstdint>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "abcd/artifact/frontend.h"
#include "cli_fixture.h"

namespace {
namespace artifact = abcd::artifact;
using cli_fixture::Require;
using std::string;
using Members = artifact::AddressMembers;
using Slots = std::map<string, std::size_t>;

struct Example {
  string symbol, body;
  Members members;
  std::vector<artifact::AddressField> local;
  std::vector<string> targets;
  std::size_t arguments = 1;
  unsigned base = 0;
  std::int64_t anchor = 0;
  artifact::AddressIndex index{};
  std::optional<artifact::AddressArgument> argument{};
};

std::vector<Example> Examples() {
  const Members pair{{0, 32, true, false}, {8, 64, true, false}};
  const artifact::AddressField word{0, 32, 0, 1, 0};
  const artifact::AddressIndex term{1, 32, false, 16};
  // The local load is independent of the spill proof. Losing the pointer
  // must retract the call edge, not the caller's own word at offset zero.
  auto frame = [&](string name, const string& transfers, unsigned call_word) {
    Example test{name, "stp x29,x30,[sp,#-48]!\nldr w8,[x0]\n" + transfers +
                       "\nadd x3,x3,#8\nbl wide\nldp x29,x30,[sp],#48\nret",
                 {{0, 32, true, false}}, {}, {}, 0};
    if (call_word) {
      test.members = pair;
      test.local = {word};
      test.targets = {"wide"};
      test.arguments = 1;
      test.argument = artifact::AddressArgument{4u * call_word, 3, 0, 8, {}, true, false, false};
    }
    return test;
  };
  return {
      // Pure callers retain a relative member list, not the child's combined flag.
      {"outer", "add x0,x0,#16\nb relay", pair, {}, {"relay"}, 1, 0, 16},
      {"relay", "b ordinary", pair, {}, {"ordinary"}},
      {"ordinary", "str x30,[sp,#-16]!\nldr w8,[x0]\nadd x3,x0,#8\nbl wide\n"
                   "ldr x30,[sp],#16\nret", pair, {word}, {"wide"}},
      {"repeated", "ldr w8,[x0]\nldr w9,[x0]\nadd x3,x0,#8\nb wide",
       pair, {{0, 32, 0, 2, 0}}, {"wide"}},
      {"local_update", "ldr w8,[x0]\nstr w1,[x0]\nadd x3,x0,#8\nb wide",
       {{0, 32, true, true}, {8, 64, true, false}}, {{0, 32, 0, 1, 1}}, {"wide"}},
      {"interleave", "ldr w8,[x0,#16]\nldr w9,[x0]\nadd x3,x0,#8\nb wide",
       {{0, 32, true, false}, {8, 64, true, false}, {16, 32, true, false}},
       {word, {0, 32, 16, 1, 0}}, {"wide"}},
      // The downstream write changes the layout, never the local store count.
      {"same_range", "ldr w8,[x0]\nmov x3,x0\nb writer",
       {{0, 32, true, true}}, {}, {"writer"}},
      {"shared_range", "ldr w8,[x0]\nldr w9,[x0,#4]\nmov x3,x0\nb writer",
       {{0, 32, true, true}, {4, 32, true, false}}, {word, {0, 32, 4, 1, 0}}, {"writer"}},
      {"translated", "ldr w8,[x0]\nsub x3,x0,#4\nb offset_read",
       {{0, 32, true, false}, {4, 32, true, false}}, {word}, {"offset_read"}},
      {"negative", "ldr w8,[x0]\nsub x3,x0,#12\nb offset_read", {}, {}, {}},
      {"overlap", "ldr x8,[x0]\nadd x3,x0,#4\nb wide", {}, {}, {}},
      {"incomplete", "ldr x8,[x0]\nldr w9,[x0,#4]\nadd x3,x0,#16\nb wide", {}, {}, {}},

      // Agree on every downstream shape before adding even one local field.
      {"agree", "ldr w8,[x0]\ncbz x4,1f\nadd x3,x0,#8\nb wide\n1: add x3,x0,#8\nb other",
       pair, {word}, {"wide", "other"}, 2},
      {"different_anchor", "ldr w8,[x0]\ncbz x4,1f\nadd x3,x0,#8\nb wide\n"
                           "1: add x3,x0,#16\nb wide", {}, {}, {}, 2},
      {"different_width", "ldr w8,[x0]\ncbz x4,1f\nadd x3,x0,#8\nb wide\n"
                          "1: add x3,x0,#8\nb narrow", {}, {}, {}, 2},
      {"independent", "ldr x8,[x0]\nldr w9,[x5]\ncbz x4,1f\nadd x3,x0,#4\nb wide\n"
                      "1: add x3,x5,#8\nb wide", pair, {{5, 32, 0, 1, 0}}, {"wide"}, 2, 5},

      {"indexed", "add x8,x0,w1,uxtw #4\nldr w9,[x8]\nadd x3,x8,#8\nb wide",
       pair, {{0, 32, 0, 1, 0, term}}, {"wide"}, 1, 0, 0, term},
      {"different_extension", "add x8,x0,w1,uxtw #4\nldr w9,[x8]\n"
                              "add x3,x0,w1,sxtw #4\nadd x3,x3,#8\nb wide", {}, {}, {}},
      {"crosses_stride", "add x8,x0,w1,uxtw #4\nldr w9,[x8]\nadd x3,x8,#12\nb wide",
       {}, {}, {}},
      // The pointer at SP+32 can be accessed through either coordinate.
      frame("frame_reload", "str x0,[sp,#32]\nadd x29,sp,#16\nldr x3,[x29,#16]", 6),
      frame("alias_reload", "str x0,[sp,#32]\nadd x10,sp,#24\nldr x3,[x10,#8]", 6),
      frame("alias_store", "add x10,sp,#24\nstr x0,[x10,#8]\nldr x3,[sp,#32]", 6),
      frame("alias_overlap", "str x0,[sp,#32]\nadd x10,sp,#24\nstr w1,[x10,#12]\n"
                             "ldr x3,[sp,#32]", 0),
      frame("alias_replaced", "str xzr,[sp,#24]\nstr x0,[sp,#32]\nadd x10,sp,#24\n"
                              "add x10,sp,#16\nldr x3,[x10,#8]", 0),
      // The same numerical address is not sufficient across an SP change.
      frame("alias_epoch", "str x0,[sp,#32]\nadd x10,sp,#24\nsub sp,sp,#16\n"
                           "ldr x3,[x10,#8]\nadd sp,sp,#16", 0),
      frame("alias_call", "str x0,[sp,#32]\nbl increment\nadd x10,sp,#24\nldr x3,[x10,#8]", 0),
      {"increment", "add x0,x0,#1\nret", {}, {}, {}, 0},

      // Post-indexing defines the call operand only on successful completion.
      {"post_index", "ldr w8,[x3],#8\nb wide", pair, {{3, 32, 0, 1, 0}}, {"wide"}, 1, 3, 0, {},
       artifact::AddressArgument{4, 3, 3, 8, {}, true, false, false}},
      {"post_overwrite", "ldr w8,[x3],#8\nmov x3,#32\nb wide",
       {{0, 32, true, false}}, {}, {}, 0, 3},
      {"post_phi", "ldr w8,[x3],#8\ncbz x1,1f\nadd x3,x3,#8\n1: b wide",
       {{0, 32, true, false}}, {}, {}, 0, 3},
      {"wide", "ldr x0,[x3]\nret", {{0, 64, true, false}}, {}, {}, 0, 3},
      {"other", "ldr x0,[x3]\nret", {{0, 64, true, false}}, {}, {}, 0, 3},
      {"narrow", "ldr w0,[x3]\nret", {{0, 32, true, false}}, {}, {}, 0, 3},
      {"offset_read", "ldr w0,[x3,#8]\nret", {{8, 32, true, false}}, {}, {}, 0, 3},
      {"writer", "str w1,[x3]\nret", {{0, 32, false, true}}, {}, {}, 0, 3},
  };
}

string Assemble(const std::vector<Example>& examples, bool big) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("combined.S");
  out << ".text\n";
  for (const auto& test : examples)
    out << ".global " << test.symbol << "\n.type " << test.symbol << ",%function\n"
        << test.symbol << ":\n" << test.body << "\n.size " << test.symbol << ",.-"
        << test.symbol << '\n';
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           big ? "-mbig-endian" : "-mlittle-endian",
                           "-c", "combined.S", "-o", "combined.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static",
                           "-Ttext=0x400000", "-e", "outer", "-o", "sample", "combined.o"});
  return cli_fixture::Read("sample");
}

void CheckPostIndex(const Example& test, const artifact::Source& source, const Slots& slots,
                    bool big) {
  string text = source.text;
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
  const string load = big ? "s.load_be<32>" : "s.load_le<32>";
  const string call = "read_" + std::to_string(slots.at("wide")) + "(s,";
  const auto access = text.find(load);
  const auto invoke = text.find(call);
  Require(access < invoke && invoke != string::npos && access == text.rfind(load),
          test.symbol + ": missing or reordered access\n" + source.text);
  if (!test.argument) {
    Require(text.find(call + "member_8_address1)") == string::npos,
            test.symbol + ": stale writeback used as argument\n" + source.text);
    return;
  }
  const auto definition = text.find("constu64member_8_address1=");
  const auto publication = text.find("s.x3=member_8_address1;");
  Require(access < definition && definition < publication && publication < invoke &&
              text.find("s.x3=") == publication && text.rfind("s.x3=") == publication &&
              text.find(call + "member_8_address1)") == invoke,
          test.symbol + ": writeback must follow the load and feed the call\n" + source.text);
}

void Check(const Example& test, const artifact::Source& source, const Slots& slots, bool big) {
  const auto& name = test.symbol;
  const bool forwarded = name == "outer" || name == "relay";
  const bool combined = !test.targets.empty() && !forwarded;
  Require(source.address_arguments.size() == test.arguments, name + ": missing argument proof");
  if (test.argument)
    Require(source.address_arguments.at(0) == *test.argument, name + ": wrong argument expression");
  if (name.starts_with("post_")) CheckPostIndex(test, source, slots, big);
  Require(source.address_steps.size() == test.targets.size(), name + ": incorrect step count");
  for (std::size_t i = 0; i < test.targets.size(); ++i) {
    const auto& step = source.address_steps[i];
    Require(step.argument_index == (name == "independent" ? 1 : i) &&
                step.target == slots.at(test.targets[i]) &&
                source.address_arguments.at(step.argument_index).base == test.base,
            name + ": wrong argument or target");
  }
  if ((test.arguments && !forwarded) || name.starts_with("post_") ||
      name.starts_with("alias_")) {
    const unsigned reads = (1u << test.base) | (name == "independent" ? 1u : 0u);
    const unsigned writes = name == "local_update" ? 1u : 0u;
    Require(source.addresses.reads == reads && source.addresses.writes == writes,
            name + ": local access lost or remote store attributed locally");
  }
  Require(source.address_fields.size() == test.local.size(), name + ": wrong local field count");
  for (std::size_t i = 0; i < test.local.size(); ++i) {
    const auto& field = source.address_fields[i];
    const auto& expected = test.local[i];
    Require(field.base == expected.base && field.bits == expected.bits &&
                field.displacement == expected.displacement && field.index == expected.index &&
                field.loads == expected.loads && field.stores == expected.stores,
            name + ": local field includes nonlocal evidence");
    const auto access = "record" + std::to_string(field.base) + ".field_" +
                        std::to_string(field.displacement);
    Require(source.text.find(access) != string::npos, name + ": unused local field " + access);
  }
  if (test.index.width) {
    const string declaration = "array0{";
    Require(source.text.find(declaration) != string::npos &&
                source.text.find(declaration) == source.text.rfind(declaration),
            name + ": missing or duplicate array declaration");
  }
  Require(source.parameter_layouts.size() == (test.members.empty() ? 0u : 1u),
          name + ": incorrect layout count");
  if (test.members.empty()) return;
  const auto& shape = source.parameter_layouts.front();
  Require(shape.base == test.base && shape.displacement == test.anchor && shape.index == test.index &&
              shape.through_call == !test.targets.empty() && shape.combined == combined &&
              shape.members && *shape.members == test.members, name + ": incorrect composed layout");
}

void Inspect(const string& image, const std::vector<Example>& examples, bool big, bool concurrent) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF");
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Slots slots;
    for (const auto& function : backend.Functions())
      Require(slots.emplace(string(function.name), slots.size()).second, "duplicate symbol");
    auto sweep = [&] {
      std::vector<string> texts;
      std::shared_ptr<const Members> outer;
      for (const auto& test : examples) {
        auto result = backend.Recover(slots.at(test.symbol));
        if (const auto* error = std::get_if<artifact::Failure>(&result))
          throw std::runtime_error(test.symbol + ": " + string(error->reason));
        const auto& source = std::get<artifact::Source>(result);
        Check(test, source, slots, big);
        if (test.symbol == "outer") outer = source.parameter_layouts.front().members;
        if (test.symbol == "relay")
          Require(outer == source.parameter_layouts.front().members, "copied forwarded members");
        texts.push_back(source.text);
      }
      return texts;
    };
    if (concurrent) {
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
      Require(sweep() == cold, "warm recovery changed source");
    }
    return 0;
  });
  if (const auto* error = std::get_if<artifact::Failure>(&status))
    throw std::runtime_error("ELF rejected: " + string(error->reason));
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
  const auto examples = Examples();
  for (bool big : {false, true}) {
    const auto image = Assemble(examples, big);
    Inspect(image, examples, big, false);
    Inspect(image, examples, big, true);
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

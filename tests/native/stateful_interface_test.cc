// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "quality/contract.h"

#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "cli_fixture.h"

namespace {
namespace artifact = abcd::artifact;
namespace fs = std::filesystem;
using cli_fixture::Require;
using std::string;

struct Example {
  const char* symbol;
  const char* body;
  bool pointer;
};

constexpr Example examples[] = {
    // Put the caller first to exercise a cold discovery and a later cached
    // call. Both arguments are prepared before entering the state adapter.
    {"prepared", R"(
  str x30,[sp,#-16]!
  add x0,x0,x2
  eor x1,x1,x2
  bl stack_x
  ldr x30,[sp],#16
  ret
)", false},
    {"stack_x", R"(
  sub sp,sp,#16
  str x1,[sp,#8]
  ldr x8,[sp,#8]
  add x0,x8,x0
  add sp,sp,#16
  ret
)", false},
    {"stack_w", R"(
  sub sp,sp,#16
  str w1,[sp,#8]
  ldr w8,[sp,#8]
  add x0,x8,x0
  add sp,sp,#16
  ret
)", false},
    {"update", R"(
  ldr x8,[x0]
  add x9,x8,x1
  str x9,[x0]
  eor x0,x9,x8
  ret
)", true},
    // Separate offsets leave the original eight bytes untouched.
    {"displaced", R"(
  ldr x8,[x0,#8]
  add x9,x8,x1
  str x9,[x0,#24]
  eor x0,x9,x8
  ret
)", true},
    // A nonzero X2 redirects both accesses. Reusing the entry pointer
    // after the join would update a different part of the caller's buffer.
    {"redirect", R"(
  cbz x2,1f
  add x0,x0,#16
1:
  ldr x8,[x0]
  add x9,x8,x1
  str x9,[x0]
  eor x0,x9,x8
  ret
)", true},
    // One path replaces X1 with a zero-extended word. The bypass must
    // still pass all 64 bits of the original X1 to the stack store.
    {"replace", R"(
  sub sp,sp,#16
  cbz x2,1f
  add w1,w1,#1
1:
  str x1,[sp,#8]
  ldr x8,[sp,#8]
  add x0,x8,x0
  add sp,sp,#16
  ret
)", false},
    {"clobbered", R"(
  str x30,[sp,#-16]!
  add x0,x0,x2
  eor x1,x1,x2
  bl stack_x
  add x0,x0,x8
  ldr x30,[sp],#16
  ret
)", false},
    {"unprepared", R"(
  str x30,[sp,#-16]!
  add x0,x0,x2
  bl stack_x
  ldr x30,[sp],#16
  ret
)", false},
    {"loop_value", R"(
  ands x8,x1,#7
  b.eq 2f
1:
  add x0,x0,x2
  add x2,x2,#5
  subs x8,x8,#1
  b.ne 1b
2:
  ret
)", false},
    {"outer_exit", R"(
  ands x1,x1,#3
1:
  cbz x1,4f
  adds x0,x1,#1
2:
  cbz x0,3f
  cbnz x2,4f
  subs x0,x0,#1
  b 2b
3:
  subs x1,x1,#1
  adds x0,x0,#5
  b 1b
4:
  adds x0,x1,x2
  ret
)", false},
    {"two_returns", R"(
  cbz x2,1f
  ldr w0,[x0]
  ret
1:
  ldr x0,[x0,#8]
  ret
)", true},
    {"before_store", R"(
  mov x8,x0
  ldr x9,[x8]
  add x0,x9,x1
  str x0,[x8]
  ret
)", true},
};

void Assemble() {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("stateful.S");
  out << ".text\n";
  for (const auto& item : examples) {
    out << ".global " << item.symbol << "\n.type " << item.symbol << ",%function\n"
        << item.symbol << ':' << item.body << ".size " << item.symbol << ",.-" << item.symbol << '\n';
  }
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           "-c", "stateful.S", "-o", "stateful.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "stack_x",
                           "-o", "sample", "stateful.o"});
}

void CheckInterface(const string& symbol, const artifact::Source& source) {
  const auto& entry = source.stateful;
  Require(!source.scalar.result_bits && !source.computation.result_bits,
          symbol + ": effects exposed as pure computation");
  if (symbol == "clobbered" || symbol == "unprepared") {
    Require(!entry.result_bits && !entry.inputs, symbol + ": unproven call state");
    return;
  }
  if (symbol == "prepared") {
    Require(entry.result_bits == 64 && entry.wide_inputs == 7 &&
                !source.adapter_commits_result && source.text.find("(s);") != string::npos,
            symbol + ": lost private call or signature\n" + source.text);
    return;
  }
  if (symbol == "loop_value") {
    Require(entry.result_bits == 64 && entry.wide_inputs == 7 && source.stateful_references == 5 &&
                !source.adapter_commits_result, symbol + ": loop feedback not preserved\n" + source.text);
    return;
  }
  if (symbol == "outer_exit") {
    Require(entry.result_bits == 64 && entry.wide_inputs == 6 &&
                source.text.find("[&] {") < source.text.find("if ((input2") &&
                source.text.find("if ((input2") != string::npos,
            symbol + ": missing parameter for nested control flow\n" + source.text);
    return;
  }
  if (symbol == "two_returns") {
    Require(!source.adapter_commits_result && entry.result_bits == 64 &&
                source.text.find("return result;") == string::npos,
            symbol + ": cannot defer one arm of a two-return function\n" + source.text);
    return;
  }
  if (symbol == "before_store") {
    Require(entry.result_bits == 64 && !source.adapter_commits_result &&
                source.text.find("s.x0 = ") < source.text.find("s.store_le<64>"),
            symbol + ": post-write fault would see old result");
    return;
  }
  if (symbol != "stack_x" && symbol != "stack_w") return;
  const bool word = symbol == "stack_w";
  Require(entry.result_bits == 64 && entry.result_register == 0, symbol + ": expected X0 result");
  Require(entry.inputs == 3 && entry.wide_inputs == (word ? 1u : 3u),
          symbol + ": wrong stateful input slots");
  Require(entry.ParameterBits(0) == 64 && entry.ParameterBits(1) == (word ? 32u : 64u),
          symbol + ": wrong parameter widths");
}

using Code = std::pair<std::uint64_t, string>;
std::map<string, Code> Inspect(const string& image, std::vector<quality::Translation>* translations) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  std::map<string, Code> code;
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
    unsigned index = 0;
    for (const auto& function : backend.Functions()) {
      const string symbol(function.name);
      const auto address = std::get<artifact::VirtualAddress>(function.start).value;
      code.emplace(symbol, Code{address, string(function.code.begin(), function.code.end())});
      if (translations) {
        auto result = backend.Recover(index);
        if (const auto* failure = std::get_if<artifact::Failure>(&result))
          throw std::runtime_error(symbol + ": " + string(failure->reason));
        auto& source = std::get<artifact::Source>(result);
        CheckInterface(symbol, source);
        if (symbol == "prepared") {
          const auto cached = std::get<artifact::Source>(backend.Recover(index));
          CheckInterface(symbol, cached);
          Require(source.text == cached.text, "cold and cached signatures disagree");
        }
        translations->push_back({symbol, index, std::move(source.text)});
      }
      ++index;
    }
    return 0;
  });
  if (const auto* failure = std::get_if<artifact::Failure>(&status))
    throw std::runtime_error("ELF rejected: " + string(failure->reason));
  Require(std::get<int>(status) == 0, "ELF visit failed");
  return code;
}

// A failure on the second access must distinguish a result already
// published before a store from a result computed only after the store.
void CheckFaults(const std::vector<quality::Translation>& functions,
                 const string& compiler, const fs::path& state) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("faults.cc");
  out << cli_fixture::Read(state) << '\n';
  for (const auto& fn : functions) {
    if (fn.symbol != "update" && fn.symbol != "before_store") continue;
    out << fn.text << "\nauto " << fn.symbol << " = function_" << fn.index << ";\n";
  }
  out << R"cpp(
int main() {
  for (auto run : {before_store, update}) {
    for (int fault : {0, 1}) {
      RegisterState s;
      s.x0 = 16;
      s.x1 = 5;
      s.memory[16] = 7;
      s.fault = fault;
      const auto original = s.memory;
      try {
        run(s);
        return 1;
      } catch (int error) {
        if (error != 1 || s.accesses != unsigned(fault + 1) || s.memory != original) return 2;
        if (s.x0 != ((fault == 1 && run == before_store) ? 12u : 16u)) return 3;
      }
    }
  }
}
)cpp";
  out.close();
  cli_fixture::RunChecked({"ccache", compiler, "-std=c++20", "-c", "faults.cc", "-o", "faults.o"});
  cli_fixture::RunChecked({compiler, "faults.o", "-o", "faults"});
  cli_fixture::RunChecked({"./faults"});
}

std::vector<quality::Trial> Inputs() {
  // Equal low words with different high halves distinguish W and X reads.
  constexpr std::uint64_t values[]{0, 0xffffffffu, 0x80000000ffffffffull,
                                   0x100000000ull, 0xffffffffffffffffull};
  std::vector<quality::Trial> trials;
  for (auto value : values) {
    for (auto guard : {0ull, 0x100000000ull}) {
      for (const auto& item : examples) {
        quality::Trial trial;
        trial.symbol = item.symbol;
        trial.pointer = item.pointer;
        trial.arguments = {item.pointer ? 0ull : 0x12345678fffffff0ull, value, guard};
        for (std::size_t i = 0; i < trial.memory.size(); ++i)
          trial.memory[i] = static_cast<std::uint8_t>(37 * i + 11);
        trials.push_back(trial);
      }
    }
  }
  return trials;
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: stateful_interface_test host_cxx include_dir memory_state.inc");
  if constexpr (std::endian::native != std::endian::little) return 77;
  for (const auto* tool : {"ccache", "clang", "aarch64-linux-gnu-ld", "qemu-aarch64"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const fs::path host(argv[1]);
  const auto compiler = host.has_parent_path() ? fs::absolute(host).string() : host.string();
  const auto include_dir = fs::absolute(argv[2]);
  const auto state = fs::absolute(argv[3]);
  cli_fixture::Workspace workspace;
  Assemble();
  const auto trials = Inputs();
  const auto expected = quality::Guest(trials, "stateful.o");
  std::vector<quality::Translation> translations;
  const auto sample = Inspect(cli_fixture::Read("sample"), &translations);
  const auto guest = Inspect(cli_fixture::Read("guest"), nullptr);
  Require(translations.size() == std::size(examples), "incomplete translation batch");
  for (const auto& item : examples) {
    Require(sample.contains(item.symbol) && guest.contains(item.symbol) &&
                sample.at(item.symbol) == guest.at(item.symbol),
            string(item.symbol) + ": guest address or code mismatch");
  }

  CheckFaults(translations, compiler, state);
  const auto runs = quality::Host(trials, translations, compiler, include_dir, state);
  Require(runs.size() == translations.size(), "incomplete host batch");
  for (std::size_t i = 0; i < runs.size(); ++i) {
    const auto& symbol = translations[i].symbol;
    const auto& run = runs[i];
    Require(run.compiled && run.ran, symbol + ": " + run.error);
    std::size_t offset = 0;
    for (std::size_t j = 0; j < trials.size(); ++j) {
      if (trials[j].symbol != symbol) continue;
      const auto actual = std::string_view(run.records).substr(offset, quality::record_size);
      const auto reference =
          std::string_view(expected).substr(j * quality::record_size, quality::record_size);
      const auto context = symbol + " trial " + std::to_string(j);
      Require(actual.size() == quality::record_size, context + ": missing record");
      Require(actual.substr(0, 8) == reference.substr(0, 8), context + ": X0 mismatch");
      Require(actual.substr(8) == reference.substr(8), context + ": external memory mismatch");
      offset += quality::record_size;
    }
    Require(offset == run.records.size(), symbol + ": extra records");
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

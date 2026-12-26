// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "contract.h"

#include <algorithm>
#include <bit>
#include <fstream>
#include <stdexcept>

namespace address_views {
namespace {
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::to_string;

// X0, X1, X2, X3 relative to its entry value, then memory[0..48).
constexpr std::size_t register_bytes = 4 * 8;
constexpr std::size_t record_bytes = register_bytes + 48;

string Guest(std::span<const Probe> cases) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("memory_start.S");
  out << ".text\n.global _start\n_start:\n  adr x20,results\n  mov x21,sp\n";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    // Each zero-filled row owns its 48-byte window. X3 and X4 alias byte
    // 16 of that window, including room for negative signed indices.
    out << R"(
  ldr x0,=0xabcd1234cafe8123
  ldr x1,=0x0123456789abcdef
  mov x19,#19
  mov x29,#29
  add x3,x20,#48
  mov x4,x3
  mvn x2,x0
  stp x1,x2,[x3]
  ldr x2,=)" << cases[i].index << "\n  bl memory" << i << R"(
1:
  cmp sp,x21
  b.ne fail
  adr x16,1b
  cmp x30,x16
  b.ne fail
  adr x16,results+)" << i * record_bytes << R"(
  cmp x20,x16
  b.ne fail
  cmp x19,#19
  b.ne fail
  cmp x29,#29
  b.ne fail
  sub x3,x3,x4
  stp x0,x1,[x20]
  stp x2,x3,[x20,#16]
  add x20,x20,#80
)";
  }
  const auto bytes = cases.size() * record_bytes;
  out << "  mov x0,#1\n  adr x1,results\n  ldr x2,=" << bytes << R"(
  mov x8,#64
  svc #0
  mov x0,#0
  b exit
fail:
  mov x0,#1
exit:
  mov x8,#93
  svc #0
.ltorg
.bss
.balign 16
results:
  .skip )" << bytes << '\n';
  out.close();
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", "-Wa,-march=armv8-a", "-c",
              "memory_start.S", "-o", "memory_start.o"});
  RunChecked({"aarch64-linux-gnu-ld", "-static", "-o", "memory_app", "memory_start.o", "memory.o"});
  auto expected = RunChecked({"qemu-aarch64", "-cpu", "max", "memory_app"});
  Require(expected.size() == bytes, "incomplete guest memory snapshots");
  return expected;
}

string Host(std::span<const Probe> cases, Outputs output, const string& compiler,
            const string& state, const string& include_dir) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("memory_host.cc");
  out << state << R"(
u64 lsl(u64 x, unsigned n) { return x << n; }
)";
  for (const auto& recovered : output) out << recovered.text << '\n';
  out << R"(
// Stop at each of two requests. The successful prefix must already be
// visible, including an address writeback or the high field loaded first.
void faults(Procedure run, bool writeback, bool loads) {
  for (int fault : {0, 1}) {
    RegisterState state;
    state.x2 = 1;
    state.memory[24] = 0x5a;
    auto expected = state;
    if (writeback) expected.x8 = 16 + fault * 8;
    if (fault && loads) expected.x1 = 0x5a;
    if (fault && !loads)
      for (unsigned i = 0; i < 8; ++i)
        expected.memory[(writeback ? 16 : 24) + i] = expected.x0 >> (8 * i);
    state.fault = fault;
    try {
      run(state);
      std::abort();
    } catch (int code) {
      if (code != 1 || state.accesses != unsigned(fault + 1) ||
          state.last_stack || !state.last_tag_check || state.memory != expected.memory ||
          state.x8 != expected.x8 || state.x0 != expected.x0 || state.x1 != expected.x1 ||
          state.x2 != expected.x2 || state.x3 != expected.x3) std::abort();
    }
  }
}
int main() {
)";
  // The runtime seeds X1 and ~X0, checks SP and preserved registers,
  // then emits all four register values and the entire observable window.
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& id = output[i].row.at("id").get_ref<const string&>();
    if (const auto order = cases[i].faults; order != FaultOrder::None)
      out << "  faults(" << id << ", " << (order == FaultOrder::PostStore) << ", "
          << (order == FaultOrder::ReverseLoads) << ");\n";
    out << "  compare(" << id << ", true, 0, false, " << cases[i].index << "ull);\n";
  }
  out << "}\n";
  out.close();
  RunChecked({"ccache", compiler, "-std=c++20", "-O2", "-I", include_dir, "-c",
              "memory_host.cc", "-o", "memory_host.o"});
  RunChecked({compiler, "memory_host.o", "-o", "memory_host"});
  return RunChecked({"./memory_host"});
}
}  // namespace

void Compare(std::span<const Probe> cases, Outputs output, const string& compiler,
             const string& state, const string& include_dir) {
  Require(!cases.empty() && cases.size() == output.size(), "address view probe count mismatch");
  const auto expected = Guest(cases);
  auto actual = Host(cases, output, compiler, state, include_dir);
  Require(actual.size() == expected.size(), "incomplete host memory snapshots");
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto start = i * record_bytes;
    // The runtime writes native register words followed by guest-order bytes.
    if constexpr (std::endian::native == std::endian::big)
      for (auto pos = start; pos < start + register_bytes; pos += 8)
        std::reverse(actual.begin() + pos, actual.begin() + pos + 8);
    const auto first = actual.begin() + start;
    const auto diff = std::mismatch(first, first + record_bytes, expected.begin() + start);
    if (diff.first != first + record_bytes)
      throw std::runtime_error("memory" + to_string(i) + " X2=" + to_string(cases[i].index) +
                               " mismatch at byte " + to_string(diff.first - first) +
                               " guest=" + to_string(static_cast<unsigned char>(*diff.second)) +
                               " host=" + to_string(static_cast<unsigned char>(*diff.first)) +
                               "\n" + cases[i].body);
  }
}
}  // namespace address_views

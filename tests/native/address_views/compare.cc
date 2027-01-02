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

string Guest(std::span<const Probe> cases, bool big) {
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
  mov x5,#0
  mvn x2,x0
)";
    // compare() seeds the same raw bytes for both guest byte orders.
    // Only the initial memory image needs swapping. X1 remains live.
    if (big) out << "  rev x16,x1\n  rev x2,x2\n  stp x16,x2,[x3]\n";
    else out << "  stp x1,x2,[x3]\n";
    out << "  ldr x2,=" << cases[i].index << "\n  bl memory" << i << R"(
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
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-Wa,-march=armv8-a", "-c",
              "memory_start.S", "-o", "memory_start.o"});
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "memory_app",
              "memory_start.o", "memory.o"});
  auto expected = RunChecked({big ? "qemu-aarch64_be" : "qemu-aarch64", "-cpu", "max", "memory_app"});
  Require(expected.size() == bytes, "incomplete guest memory snapshots");
  return expected;
}

string Host(std::span<const Probe> cases, Outputs output, const string& compiler,
            const string& state, const string& include_dir, bool big) {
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
// The base points to the slot holding its own saved copy. The external
// store changes the pointer, so a stale entry view reads the wrong byte.
void aliased_reload(Procedure run) {
  for (int fault : {0, 1, 2, 3, -1}) {
    RegisterState state;
    state.x3 = state.sp - 16;
    state.x2 = 32;
    state.memory[state.x3 + 8] = 7;
    state.memory[state.x2 + 8] = 0x81;
    auto expected = state;
    const unsigned completed = fault < 0 ? 4 : unsigned(fault);
    if (completed) expected.memory[state.x3] = completed == 1 ? state.x3 : state.x2;
    if (completed >= 3) expected.x8 = state.x2;
    if (completed == 4) expected.x0 = 0xffffffffffffff81ull;
    else expected.sp -= 16;
    state.fault = fault;
    try {
      run(state);
      if (fault >= 0) std::abort();
    } catch (int code) {
      if (fault < 0 || code != 1) std::abort();
    }
    const bool stack = fault == 0 || fault == 2;
    if (state.accesses != completed + (fault >= 0) || state.last_stack != stack ||
        state.last_tag_check == stack || state.memory != expected.memory ||
        state.sp != expected.sp || state.x8 != expected.x8 || state.x0 != expected.x0 ||
        state.x2 != expected.x2 || state.x3 != expected.x3) std::abort();
  }
}
// Two independent transfers of the same 64-bit cell at X3 + 8.
void repeated(Procedure run, bool load, bool big) {
  for (int fault : {-1, 0, 1}) {
    RegisterState state;
    state.memory.fill(0x5a);
    state.memory[24] = 0x81;
    auto expected = state;
    const int completed = fault < 0 ? 2 : fault;
    if (load) {
      const u64 word = big ? 0x815a5a5a5a5a5a5aull : 0x5a5a5a5a5a5a5a81ull;
      if (completed) expected.x1 = word;
      if (completed == 2) expected.x0 = word;
    } else if (completed) {
      const auto value = completed == 1 ? state.x0 : state.x1;
      for (unsigned i = 0; i < 8; ++i)
        expected.memory[24 + (big ? 7 - i : i)] = value >> (8 * i);
    }
    state.fault = fault;
    try {
      run(state);
      if (fault >= 0) std::abort();
    } catch (int code) {
      if (fault < 0 || code != 1) std::abort();
    }
    if (state.accesses != unsigned(completed + (fault >= 0)) || state.last_stack ||
        !state.last_tag_check || state.memory != expected.memory || state.x3 != expected.x3 ||
        state.x0 != expected.x0 || state.x1 != expected.x1) std::abort();
  }
}
// Independent byte oracle. Begin at an unaligned address and leave sentinel
// bytes around each field so that an over-wide store cannot go unnoticed.
void transfer(Procedure run, unsigned store_bits, unsigned bits, unsigned displacement,
              unsigned result_bits, bool big, u64 input) {
  for (int fault : {-1, 0, 1, 2}) {
    RegisterState state;
    using Byte = abcd::native::GuestField<8>;
    static_assert(std::is_unsigned_v<decltype(Byte{}.load_signed_le<32>(state))>);
    static_assert(std::is_unsigned_v<decltype(Byte{}.load_signed_le<64>(state))>);
    static_assert(std::is_unsigned_v<decltype(Byte{}.load_signed_be<32>(state))>);
    static_assert(std::is_unsigned_v<decltype(Byte{}.load_signed_be<64>(state))>);
    state.x0 = input;
    state.x3 = 17;
    state.memory.fill(0x5a);
    auto expected = state;
    const unsigned completed = fault < 0 ? 3 : unsigned(fault);
    const auto bytes = [&](unsigned offset, unsigned count, u64 value) {
      for (unsigned i = 0; i < count; ++i) {
        const auto shift = 8 * (big ? count - 1 - i : i);
        expected.memory[expected.x3 + offset + i] = static_cast<unsigned char>(value >> shift);
      }
    };
    if (completed >= 1) bytes(displacement, store_bits / 8, state.x0);
    if (completed >= 2) {
      // Decode the guest bytes independently of the generated field methods.
      u64 raw = 0;
      for (unsigned i = 0; i < bits / 8; ++i) {
        const unsigned offset = big ? i : bits / 8 - 1 - i;
        raw = (raw << 8) | expected.memory[expected.x3 + displacement + offset];
      }
      if (raw & (1ull << (bits - 1))) raw |= ~(~0ull >> (64 - bits));
      expected.x1 = result_bits == 32 ? u32(raw) : raw;
    }
    if (completed == 3) bytes(8, 8, expected.x1);
    state.fault = fault;
    try {
      run(state);
      if (fault >= 0) std::abort();
    } catch (int code) {
      if (fault < 0 || code != 1) std::abort();
    }
    if (state.accesses != (fault < 0 ? 3u : completed + 1) ||
        state.last_stack || !state.last_tag_check || state.memory != expected.memory ||
        state.x0 != expected.x0 || state.x1 != expected.x1 || state.x2 != expected.x2 ||
        state.x3 != expected.x3 || state.x4 != expected.x4 ||
        state.sp != expected.sp || state.x30 != expected.x30)
      std::abort();
  }
}
void paired(Procedure run, bool load, unsigned bits, unsigned result_bits,
            unsigned offset, int writeback, bool big, bool computed, bool sum) {
  const unsigned width = bits / 8;
  // Vary each lane's sign independently in both byte orders.
  const unsigned patterns = sum ? 4 : 1;
  for (unsigned pattern = 0; pattern < patterns; ++pattern)
  for (int fault : {-1, 0, 1}) {
    RegisterState state;
    const auto start = state.x3 + offset;
    for (unsigned i = 0; i < 2 * width; ++i) {
      const bool negative = sum ? (pattern & (1u << (i / width))) != 0 : i < width;
      state.memory.at(start + i) = (negative ? 0x80 : 0x40) + i;
    }
    auto expected = state;
    if (computed && load) {
      ++expected.x2;
    } else if (computed) {
      state.x2 = expected.x2 = 3;
      expected.x0 += expected.x2;
      expected.x1 -= expected.x2;
    }
    // The test runtime commits load destinations together, but exposes
    // the completed store prefix if the second access faults.
    for (unsigned member = 0; member < 2; ++member) {
      const bool reversed = computed && !load;
      auto& reg = (member == 1) != reversed ? expected.x1 : expected.x0;
      u64 value = 0;
      for (unsigned i = 0; i < width; ++i) {
        const auto address = start + member * width + i;
        const auto shift = 8 * (big ? width - 1 - i : i);
        if (load) value |= u64(state.memory.at(address)) << shift;
        else if (fault < 0 || int(member) < fault)
          expected.memory.at(address) = reg >> shift;
      }
      if (load && fault < 0) {
        if (bits == 32 && result_bits == 64 && (value & 0x80000000ull))
          value |= 0xffffffff00000000ull;
        reg = value;
      }
    }
    if (fault < 0) {
      expected.x3 += writeback;
      if (computed && load) expected.x0 ^= expected.x2;
      if (sum) expected.x0 += expected.x1;
    }
    state.fault = fault;
    try {
      run(state);
      if (fault >= 0) std::abort();
    } catch (int code) {
      if (fault < 0 || code != 1) std::abort();
    }
    if (state.accesses != (fault == 0 ? 1u : 2u) || state.last_stack ||
        !state.last_tag_check || state.memory != expected.memory ||
        state.x0 != expected.x0 || state.x1 != expected.x1 ||
        state.x2 != expected.x2 || state.x3 != expected.x3)
      std::abort();
  }
}
void transfers(Procedure run, unsigned store_bits, unsigned bits, unsigned displacement,
               unsigned result_bits, bool big) {
  const u64 sign = 1ull << (bits - 1);
  for (u64 input : {0ull, sign - 1, sign, ~0ull, 0xfedcba988765fa81ull})
    transfer(run, store_bits, bits, displacement, result_bits, big, input);
}
int main() {
)";
  // The runtime seeds X1 and ~X0, checks SP and preserved registers,
  // then emits all four register values and the entire observable window.
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& id = output[i].row.at("id").get_ref<const string&>();
    const auto& probe = cases[i];
    const auto order = probe.faults;
    const bool computed = order == FaultOrder::ComputedPairStore || order == FaultOrder::LiveAcrossPairLoad;
    const bool sum = order == FaultOrder::PairSum;
    const bool load = order == FaultOrder::PairLoad || order == FaultOrder::LiveAcrossPairLoad || sum;
    const bool pair = load || order == FaultOrder::PairStore || order == FaultOrder::ComputedPairStore;
    if (pair)
      out << "  paired(" << id << ", " << load << ", "
          << probe.field_bits << ", " << probe.result_bits << ", " << probe.transfer_offset
          << ", " << probe.pair_writeback << ", " << big << ", " << computed << ", " << sum << ");\n";
    else if (order == FaultOrder::AliasedReload)
      out << "  aliased_reload(" << id << ");\n";
    else if (order == FaultOrder::RepeatedLoad || order == FaultOrder::RepeatedStore)
      out << "  repeated(" << id << ", " << (order == FaultOrder::RepeatedLoad)
          << ", " << big << ");\n";
    else if (order != FaultOrder::None)
      out << "  faults(" << id << ", " << (order == FaultOrder::PostStore) << ", "
          << (order == FaultOrder::ReverseLoads) << ");\n";
    if (probe.field_bits && !pair) {
      const auto bits = probe.reload_bits ? probe.reload_bits : probe.field_bits;
      out << "  transfers(" << id << ", " << probe.field_bits << ", " << bits << ", "
          << probe.transfer_offset << ", " << probe.result_bits << ", " << big << ");\n";
    }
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
             const string& state, const string& include_dir, bool big) {
  Require(!cases.empty() && cases.size() == output.size(), "address view probe count mismatch");
  if (big)
    for (const auto& probe : cases)
      Require(probe.field_bits != 0 || probe.faults == FaultOrder::RepeatedLoad ||
                  probe.faults == FaultOrder::RepeatedStore, "missing big-endian oracle");
  auto actual = Host(cases, output, compiler, state, include_dir, big);
  Require(actual.size() == cases.size() * record_bytes, "unexpected host snapshot count");
  if (big && !cli_fixture::Available("qemu-aarch64_be")) return;
  const auto expected = Guest(cases, big);
  Require(actual.size() == expected.size(), "incomplete host memory snapshots");
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto start = i * record_bytes;
    // The runtime writes native register words followed by guest-order bytes.
    if (big != (std::endian::native == std::endian::big))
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

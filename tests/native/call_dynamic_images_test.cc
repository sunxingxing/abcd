// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <elf.h>
#include <filesystem>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Export;
using floating_guest::Source;
using floating_guest::Tools;
using floating_guest::Write;
using Json = nlohmann::json;
using std::string;
using std::uint64_t;

// Read offsets from the linked ELF64 fixture, independently of the decompiler.
// Every mutation starts from an intact image, never a previous negative case.
struct Image {
  string bytes;
  bool big;

  uint64_t Get(std::size_t offset, unsigned width = 8) const {
    uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) {
      const auto byte = static_cast<unsigned char>(bytes.at(offset + (big ? i : width - 1 - i)));
      value = (value << 8) | byte;
    }
    return value;
  }

  void Set(std::size_t offset, uint64_t value, unsigned width = 8) {
    for (unsigned i = 0; i < width; ++i) {
      bytes.at(offset + (big ? width - 1 - i : i)) = static_cast<char>(value & 255);
      value >>= 8;
    }
    Require(value == 0, "ELF field overflow");
  }

  void RemoveSections() {
    Set(40, 0);
    Set(58, 0, 6);
  }

  uint64_t Segment(unsigned type, uint64_t address = 0) const {
    const auto first = Get(32);
    const auto end = first + 56 * Get(56, 2);
    for (auto p = first; p < end; p += 56) {
      if (Get(p, 4) != type) continue;
      const auto base = Get(p + 16);
      if (type != PT_LOAD || (address >= base && address - base < Get(p + 32))) return p;
    }
    throw std::runtime_error("missing segment type " + std::to_string(type));
  }

  uint64_t Offset(uint64_t address) const {
    const auto load = Segment(PT_LOAD, address);
    return Get(load + 8) + (address - Get(load + 16));
  }

  std::map<uint64_t, uint64_t> TagValues(bool stop_at_null) const {
    const auto dynamic = Segment(PT_DYNAMIC);
    const auto start = Get(dynamic + 8);
    const auto end = start + Get(dynamic + 32);
    std::map<uint64_t, uint64_t> tags;
    for (auto p = start; p < end; p += 16) {
      const auto tag = Get(p);
      if (stop_at_null && tag == DT_NULL) break;
      tags[tag] = p + 8;
    }
    return tags;
  }
};

struct Mutation {
  const char* label;
  uint64_t offset;
  uint64_t value;
  bool check_bare = false;
};

void IndexedJumps(const Tools& tools, bool big) {
  const string name = big ? "indexed-be" : "indexed-le";
  // A query starting inside a bitmap after a checkpoint. The gap, a
  // misaligned pointer and a data address must remain unknown.
  Write(name + ".S", floating_guest::Function("leaf", "nop\nret") +
      floating_guest::Function("jump", "adrp x8,slots\nadd x8,x8,:lo12:slots\n"
                                      "and x1,x1,#7\nldr x9,[x8,x1,lsl #3]\nbr x9") +
      floating_guest::Function("narrow", "adrp x8,slots\nadd x8,x8,:lo12:slots\n"
                                        "and x1,x1,#1\nldr x9,[x8,x1,lsl #3]\nbr x9") +
      floating_guest::Function("active_frame", "sub sp,sp,#16\nadrp x8,slots\nadd x8,x8,:lo12:slots\n"
                                             "and x1,x1,#7\nldr x9,[x8,x1,lsl #3]\nbr x9") +
      floating_guest::Function("joined_dirty", "stp x19,x30,[sp,#-16]!\ncbz x0,1f\nmov x19,x1\n"
                                             "1: add sp,sp,#16\nbr x9") +
      floating_guest::Function("loop_dirty", "stp x19,x30,[sp,#-16]!\n1: cbz x0,2f\n"
                                           "mov x30,x1\nsub x0,x0,#1\nb 1b\n2: add sp,sp,#16\nbr x9") +
      floating_guest::Function("restored", "stp x19,x30,[sp,#-16]!\nmov x19,x1\nmov x30,x2\n"
                                         "ldp x19,x30,[sp],#16\nbr x9") +
      floating_guest::Function("two_frames", "cbz x0,1f\nsub sp,sp,#16\nbr x9\n1: br x10") +
      floating_guest::Function("mixed_return", "cbz x0,1f\nadrp x8,slots\nadd x8,x8,:lo12:slots\n"
                                               "and x1,x1,#7\nldr x9,[x8,x1,lsl #3]\nbr x9\n1: ret") +
      floating_guest::Function("mixed_fault", "cbz x0,1f\nadrp x8,slots\nadd x8,x8,:lo12:slots\n"
                                              "and x1,x1,#7\nldr x9,[x8,x1,lsl #3]\nbr x9\n1: brk #5") +
      floating_guest::Function("initial_base", "adrp x8,base_slot\nldr x8,[x8,:lo12:base_slot]\n"
                                               "and x1,x1,#7\nldr x9,[x8,x1,lsl #3]\nbr x9") +
      floating_guest::Function("object_base", "adrp x8,object_slot\nldr x8,[x8,:lo12:object_slot]\n"
                                              "ldr x9,[x8,x1,lsl #3]\nbr x9") +
      floating_guest::Function("dirty_base", "sub sp,sp,#16\nadrp x8,object_slot\n"
                                             "ldr x8,[x8,:lo12:object_slot]\nldr x9,[x8,x1,lsl #3]\nbr x9") +
      floating_guest::Function("self_first", "adrp x8,self_slot\nldr x8,[x8,:lo12:self_slot]\n"
                                             "cbz x0,1f\nand x1,x1,#1\nldr x9,[x8,x1,lsl #3]\nbr x9\n"
                                             "1: and x1,x1,#3\nldr x9,[x8,x1,lsl #3]\nbr x9") +
      floating_guest::Function("other_source", "adrp x8,other_table\nadd x8,x8,:lo12:other_table\n"
                                              "and x1,x1,#3\nldr x9,[x8,x1,lsl #3]\nbr x9") +
      floating_guest::Function("other_target", "mov x0,x1\nbr x8") +
      floating_guest::Function("single", "adrp x8,slots\nldr x9,[x8,:lo12:slots]\nbr x9") +
      floating_guest::Function("choice", "adr x8,slots\nldp x9,x10,[x8]\ncmp x0,#0\n"
                                         "csel x11,x9,x10,eq\ncbz x2,1f\nbr x11\n1: br x9") +
      floating_guest::Function("dirty_single", "sub sp,sp,#16\nadr x8,slots\nldr x9,[x8]\nbr x9") +
      floating_guest::Function("inside", "adr x8,slots\nldr x9,[x8,#16]\nbr x9") +
      floating_guest::Function("computed", "adr x8,slots\nldr x9,[x8]\neor x9,x9,x0\nbr x9") +
      floating_guest::Function("declared", "adr x8,self_table\nldr x9,[x8,#16]\nbr x9") +
      floating_guest::Function("self_only", "adr x8,own\nldr x9,[x8]\nbr x9") + R"(
.data
.balign 8
.rept 4095
.quad .text
.endr
.weak observed
.type observed,%object
.size observed,16
observed:
slots:
.quad .text,.text+8,.text+4,.text+1,slots,.text+28,0,.text,.text
base_slot: .quad slots
object_slot: .quad observed
self_slot: .quad self_table
self_table: .quad self_first,self_first,leaf,leaf
other_table: .quad other_target,other_target,mixed_return,leaf
own: .quad self_only
)");
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", name + ".S", "-o", name + ".o"});
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-z",
              "pack-relative-relocs", name + ".o", "-o", name});
  const auto rows = Export(tools, name, name + "-out", 3);
  const auto manifest = Json::parse(Read(name + "-out/manifest.json"));
  const auto& tables = manifest.at("dispatch_tables");
  Require(tables.size() == 3 && rows.size() == 23, tables.dump());
  const auto& singles = manifest.at("entry_jump_lookup");
  Require(singles.at("sources") == 4 && singles.at("physical_entries") == 2 &&
          singles.at("loaded_handoff").at("entry") == "entry_jump_try_loaded" &&
          !singles.at("automatic"), singles.dump());
  for (unsigned i = 16; i < 23; ++i) {
    const auto& row = rows.at(i);
    for (const auto& stop : row.at("entry_region").at("transfers"))
      Require(stop.contains("entry_jump_lookup") == (i == 16 || i == 17 || i == 21) &&
              !stop.contains("target_va") && !row.contains("source"), row.dump());
  }
  const auto& group = tables.at(0);
  // Index zero is bit 63 of the 65th bitmap (after the first direct
  // relocation). Verify the fixture exercises this restart boundary.
  const Image raw{Read(name), big};
  const auto stream = raw.Offset(raw.Get(raw.TagValues(false).at(36)));
  Require(raw.Get(stream + 65 * 8) == UINT64_MAX &&
          raw.Get(stream) + 4095 * 8 == group.at("linked_base_va"),
          "fixture did not exercise the high bitmap bit");
  const auto& slots = group.at("initial_code_slots");
  const auto leaf = rows.at(0).at("va").get<uint64_t>();
  Require(!group.at("exhaustive") && group.at("index_upper_examined") == 7 &&
          slots == Json::array({Json{{"index", 0}, {"linked_target_va", leaf}},
                                Json{{"index", 1}, {"linked_target_va", leaf + 8}},
                                Json{{"index", 2}, {"linked_target_va", leaf + 4}},
                                Json{{"index", 5}, {"linked_target_va", leaf + 28}},
                                Json{{"index", 7}, {"linked_target_va", leaf}}}), group.dump());
  const auto& lookup = group.at("jump_lookup");
  const auto& loaded = group.at("loaded_handoff");
  Require(loaded.at("entry") == "jump_table_0_try_loaded" &&
          loaded.at("loaded_leaves") == 1 && !loaded.at("automatic"), loaded.dump());
  for (unsigned i : {10, 11, 12}) {
    const auto& row = rows.at(i);
    const auto& transfer = row.at("entry_region").at("transfers").at(0);
    const auto& load = transfer.at("target_load");
    Require(load.at(i == 10 ? "initial_dispatch_table" : "object_dispatch_table") == 0 &&
            !load.contains("dispatch_table") && !transfer.contains("target_va") &&
            !row.contains("source") && !row.contains("guarded_dispatch"), row.dump());
    if (i != 10) Require(load.at("object_index_upper_examined") == 1 &&
                         !load.at("index").contains("upper_inclusive"), load.dump());
  }
  const auto& landings = group.at("jump_landings");
  Require(!lookup.at("executes_transfer") && lookup.at("miss") == "unknown" &&
          landings.size() == 4 && landings[0].at("function") == rows.at(0).at("id") &&
          landings[0].at("byte_offset") == 0 && landings[0].at("first_index") == 0 &&
          landings[1].at("byte_offset") == 4 && landings[1].at("first_index") == 2, group.dump());
  const auto& self = tables.at(1);
  Require(!self.contains("initial_code_slots") && self.at("definition_slots").size() == 4 &&
          self.at("jump_landings").size() == 2 && self.at("entry_handoff").at("sources") == 1,
          self.dump());
  const auto& other = tables.at(2);
  const auto code = Read(std::filesystem::path(name + "-out") / singles.at("path").get<string>()) +
      Read(std::filesystem::path(name + "-out") / lookup.at("path").get<string>()) +
      Read(std::filesystem::path(name + "-out") / self.at("jump_lookup").at("path").get<string>()) +
      Read(std::filesystem::path(name + "-out") / other.at("jump_lookup").at("path").get<string>());
  const auto targets = Read(std::filesystem::path(name + "-out") /
                            other.at("entry_follow").at("prefix_cases").get<string>());
  Require(targets.find("function_15.entry.inc") != string::npos &&
          targets.find("function_8.entry.inc") == string::npos &&
          targets.find("function_0.entry.inc") == string::npos, targets);
  const auto cases = Read(std::filesystem::path(name + "-out") /
                          group.at("entry_follow").at("prefix_cases").get<string>());
  Require(cases.find("function_8.entry.inc") == string::npos &&
          cases.find("function_3.entry.inc") == string::npos, cases);
  Require(group.at("entry_follow").at("entry") == "jump_table_0_follow" &&
          group.at("entry_follow").at("termination") == "unproved", group.dump());
  Write(name + ".cc", code + "\nconstexpr auto destination = " + rows.at(15).at("va").dump() +
      "ull, table = " + group.at("linked_base_va").dump() +
      "ull, leaf = " + std::to_string(leaf) + R"(ull;
using u64 = unsigned long long;
constexpr u64 base = 0x78000000ull;
struct State {
  u64 x0 = 0, x1 = 5, x8 = 0, x9 = 0, x30 = 99, pc = leaf + base + 8;
  unsigned loads = 0;
  u64 function_address(u64 at) { return pc + at; }
  struct Result { bool stopped; u64 byte_offset; };
  unsigned fault = 0;
  Result incomplete_before(u64 at) { return {true, at}; }
  Result software_breakpoint(unsigned value) { fault = value; return {false, 0}; }
  template<unsigned Bits> u64 load(u64 address) {
    static_assert(Bits == 64);
    if (++loads > 3 || address != base + table + (loads == 1 ? 40 : 8)) throw 1;
    // The second access to slot 1 sees a changed value.
    return base + leaf + (loads == 1 ? 28 : loads == 2 ? 8 : 0);
  }
  template<unsigned Bits> u64 load_le(u64 a, bool, bool) { return load<Bits>(a); }
  template<unsigned Bits> u64 load_be(u64 a, bool, bool) { return load<Bits>(a); }
};
using RegisterState = State;
struct Boundary {
  u64 returned = 0;
  u64 image_load_bias() const { return base; }
  void return_to(State&, u64 address) { returned = address; }
};
#include ")" + name + R"(-out/loaded-leaves.inc"
using Step = jump_table_0_step;
template<class Enter>
Step prefix(State& s, u64 id, u64& offset, Enter enter) {
  switch (id) {
#include ")" + name + R"(-out/jump_table_0.prefixes.inc"
    default: return Step::declined;
  }
}
int main() {
  constexpr auto bias = 0x78000000ull;
  {
    using Step = entry_jump_step;
    State s;
    LoadedLeaves<Boundary> env;
    unsigned reads = 0, attempts = 0, expected = 9;
    u64 actual = leaf + bias;
    const auto read = [&](unsigned reg) {
      if (reg != expected) throw 13;
      ++reads;
      return actual;
    };
    const unsigned rejected[] = {18,19,20,22};
    for (auto id : rejected)
      if (entry_jump_handoff(id, id == 18 || id == 20 ? 12 : 8, bias, read).known) return 30;
    if (entry_jump_handoff(16, 4, bias, read).known || reads) return 31;
    auto enter = [&](auto from, u64 target, u64 next) {
      if (from.function != 16 || from.byte_offset != 8 || next || target != actual) throw 14;
      return ++attempts == 2;
    };
    const auto run = [&] { return entry_jump_try_loaded({16,8}, s, env, read, enter); };
    if (run() != Step::declined || attempts != 1 || reads != 1 || env.returned) return 32;
    actual += 4;
    if (run() != Step::stopped || attempts != 1 || reads != 2 || env.returned) return 33;
    actual = leaf + bias;
    if (run() != Step::departed || attempts != 2 || reads != 3 || env.returned != 99 ||
        s.loads || s.x30 != 99) return 34;
    if (!entry_jump_handoff(21, 8, bias, read).known) return 35;
    actual += 8;
    if (entry_jump_handoff(17, 24, bias, read).known) return 36;
    expected = 11;
    const auto other = entry_jump_handoff(17, 20, bias, read);
    if (!other.known || other.function != 1 || reads != 6) return 37;
    actual = leaf + bias;
    const auto first = entry_jump_handoff(17, 20, bias, read);
    if (!first.known || first.function || reads != 7) return 38;
    expected = 9;
    actual = leaf + bias + 1;
    if (entry_jump_handoff(16, 8, bias + 1, read).known) return 39;
    actual = leaf;
    if (entry_jump_handoff(16, 8, bias, read).known || reads != 9) return 40;
  }
  {
    State s;
    LoadedLeaves<Boundary> env;
    u64 actual = leaf + bias;
    unsigned reads = 0, attempts = 0;
    auto observe = [&](unsigned reg) {
      if (reg != 9) throw 9;
      ++reads;
      return actual;
    };
    auto enter = [&](auto from, u64 target, u64 next) {
      if (from.function != 1 || from.byte_offset != 16 || target != actual || next) throw 10;
      return ++attempts == 2;
    };
    const auto run = [&] { return jump_table_0_try_loaded({1,16}, s, env, observe, enter); };
    if (run() != Step::declined || reads != 1 || attempts != 1 || env.returned || s.x30 != 99) return 21;
    actual += 4;
    if (run() != Step::stopped || reads != 2 || attempts != 1 || env.returned) return 22;
    actual = leaf + bias;
    if (run() != Step::departed || reads != 3 || attempts != 2 || env.returned != 99 ||
        s.x30 != 99 || s.loads) return 23;
  }
  {
    using Step = jump_table_2_step;
    State s;
    jump_table_2_stop current{14, 16};
    unsigned transfers = 0;
    bool allow = false;
    auto observe = [&](unsigned reg) { return reg == 9 ? destination + bias : 0ull; };
    auto advance = [&](auto from, u64 loaded, u64 next, u64& offset) {
      auto enter = [&] {
        if (!allow) return false;
        ++transfers;
        s.pc = loaded;
        return true;
      };
      switch (next) {
#include ")" + name + R"(-out/jump_table_2.prefixes.inc"
        default: return Step::declined;
      }
    };
    if (jump_table_2_follow(current, bias, observe, advance) != Step::declined ||
        current.function != 14 || current.byte_offset != 16 || transfers || s.x0) return 19;
    allow = true;
    if (jump_table_2_follow(current, bias, observe, advance) != Step::stopped ||
        current.function != 15 || current.byte_offset != 4 || transfers != 1 ||
        s.pc != destination + bias || s.x0 != s.x1 || s.loads) return 20;
  }
  auto first = jump_table_0(leaf + bias, bias, 0);
  auto second = jump_table_0(leaf + bias + 4, bias, 7);
  if (!first.known || first.function || first.byte_offset ||
      !second.known || second.function || second.byte_offset != 4) return 1;
  if (jump_table_0(leaf + bias + 4, bias, 1).known ||
      jump_table_0(leaf + bias + 12, bias, 7).known ||
      jump_table_0(leaf + bias + 1, bias + 1, 7).known ||
      jump_table_0(leaf, bias, 7).known) return 2;
  unsigned reads = 0;
  auto read = [&](unsigned reg) { ++reads; return reg == 9 ? leaf + bias : 0ull; };
  auto hit = jump_table_0_handoff(1, 16, bias, read);
  if (!hit.known || hit.function || hit.byte_offset || reads != 1) return 3;
  if (jump_table_0_handoff(1, 12, bias, read).known ||
      jump_table_0_handoff(3, 20, bias, read).known || reads != 1) return 4;
  unsigned observed = 0;
  u64 actual = leaf + bias + 28;
  auto loaded = [&](unsigned reg) { ++observed; return reg == 9 ? actual : 0ull; };
  if (!jump_table_0_handoff(10, 16, bias, loaded).known ||
      jump_table_0_handoff(11, 12, bias, loaded).known || observed != 2) return 15;
  actual = leaf + bias + 8;
  auto from_object = jump_table_0_handoff(11, 12, bias, loaded);
  if (!from_object.known || from_object.function != 1 ||
      jump_table_0_handoff(12, 16, bias, loaded).known || observed != 3) return 16;
  actual = leaf + bias + 12;
  if (jump_table_0_handoff(10, 16, bias, loaded).known || observed != 4) return 17;
  actual = leaf + bias;
  if (jump_table_1_handoff(13, 20, bias, loaded).known || observed != 4 ||
      !jump_table_1_handoff(13, 32, bias, loaded).known || observed != 5) return 18;
  if (jump_table_0_handoff(1, 16, bias, [&](unsigned) { return leaf + bias + 8; }).known ||
      jump_table_0_handoff(1, 16, bias, [&](unsigned) { return leaf + bias + 4; }).known ||
      jump_table_0_handoff(2, 16, bias, [&](unsigned) { return leaf + bias + 28; }).known) return 5;
  State s;
  jump_table_0_stop current{1, 0};
  if (prefix(s, 1, current.byte_offset, [] { return true; }) != Step::stopped) return 9;
  unsigned branches = 0, observations = 0;
  auto observe = [&](unsigned reg) {
    if (reg != 9 || ++observations != s.loads) throw 3;
    return s.x9;
  };
  auto advance = [&](auto from, u64 loaded, u64 next, u64& at) {
    if (from.function != current.function || from.byte_offset != 16 || loaded != s.x9) throw 4;
    return prefix(s, next, at, [&] {
      ++branches;
      s.pc = loaded;
      return true;
    });
  };
  if (jump_table_0_follow(current, bias, observe, advance) != Step::declined ||
      current.function != 1 || current.byte_offset != 16 || branches != 2 ||
      observations != 3 || s.x30 != 99 || s.x1 != 1 || s.x9 != leaf + bias) return 6;
  auto depart = [](auto, u64, u64, u64&) { return Step::departed; };
  if (jump_table_0_follow(current, bias, read, depart) != Step::departed) return 7;
  auto no_offset = [](auto, u64, u64, u64&) { return Step::stopped; };
  if (jump_table_0_follow(current, bias, read, no_offset) != Step::departed) return 13;
  // A changing environment can leave the same cycle arbitrarily late.
  unsigned steps = 0;
  auto cycle = [&](unsigned reg) {
    if (reg != 9 || steps > 65536) throw 6;
    if (steps == 65536) return leaf + base + 4;
    return leaf + base + (current.function == 1 ? 28 : 8);
  };
  auto resume = [&](auto from, u64 loaded, u64 next, u64& at) {
    if (from.function + next != 3 || loaded != leaf + base + (next == 1 ? 8 : 28)) throw 7;
    ++steps;
    at = 16;
    return Step::stopped;
  };
  if (jump_table_0_follow(current, bias, cycle, resume) != Step::stopped ||
      steps != 65536 || current.function != 1 || current.byte_offset != 16) return 14;
  current.function = 3;
  if (jump_table_0_follow(current, bias, read, depart) != Step::stopped || reads != 3) return 8;
  State trap;
  u64 offset = 77;
  if (prefix(trap, 9, offset, [] { return false; }) != Step::declined || trap.fault) return 10;
  if (prefix(trap, 9, offset, [] { return true; }) != Step::departed ||
      trap.fault != 5 || trap.loads || offset != 77) return 11;
  trap.x0 = 1;
  if (prefix(trap, 9, offset, [] { return true; }) != Step::stopped ||
      offset != 20 || trap.loads != 1 || trap.x9 != leaf + base + 28) return 12;
}
)");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({tools.compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
  Require(group.at("entry_handoff").at("sources") == 6 &&
          !group.at("entry_handoff").at("executes_transfer"), group.dump());
  const auto frame = [&](unsigned i, const char* result, unsigned stop = 0) {
    const auto& row = rows.at(i);
    Require(row.contains("entry_region") &&
            row.at("entry_region").at("transfers").at(stop).at("exit_frame") == result, row.dump());
  };
  frame(1, "restored");
  frame(2, "restored");
  frame(3, "unbalanced_stack");
  frame(4, "unrestored_register");
  frame(5, "unrestored_register");
  frame(6, "restored");
  frame(7, "unbalanced_stack");
  frame(7, "restored", 1);
  frame(8, "restored");
  frame(9, "restored");
  for (unsigned i : {1, 2}) {
    const auto& row = rows.at(i);
    const auto& transfer = row.at("entry_region").at("transfers").at(0);
    const auto& load = transfer.at("target_load");
    Require(transfer.at("kind") == "jump" && load.at("dispatch_table") == 0 &&
            load.at("index").at("upper_inclusive") == (i == 1 ? 7 : 1) &&
            !row.contains("guarded_dispatch") && !row.contains("source"), row.dump());
  }
}

void SymbolicTableSlots(const Tools& tools, bool big) {
  const string name = big ? "symbol-slots-be" : "symbol-slots-le";
  floating_guest::Assemble(name, floating_guest::Function("leaf", "nop\nret") +
      floating_guest::Function("dispatch", "adrp x8,slots\nadd x8,x8,:lo12:slots\n"
          "and x1,x1,#7\nldr x9,[x8,x1,lsl #3]\nbr x9") + R"(
.type external,%function
.data
.balign 8
slots:
.quad .text,leaf,external,0,leaf+4,.text+4,external+4,leaf,external
)", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  Image image{Read(name), big};
  for (bool bare : {false, true}) {
    if (bare) image.RemoveSections();
    const auto path = name + (bare ? "-bare" : "-full");
    Write(path, image.bytes);
    const auto rows = Export(tools, path, path + "-out", 3);
    const auto report = Json::parse(Read(path + "-out/manifest.json"));
    const auto& group = report.at("dispatch_tables").at(0);
    const auto& module = report.at("module");
    const auto base = group.at("linked_base_va").get<uint64_t>();
    const auto leaf = rows.at(0).at("va").get<uint64_t>();
    Require(!group.at("exhaustive") && group.at("index_upper_examined") == 7 &&
            group.at("initial_code_slots") == Json::array({Json{{"index", 0}, {"linked_target_va", leaf}},
                Json{{"index", 5}, {"linked_target_va", leaf + 4}}}) &&
            group.at("jump_landings").size() == 2 && !rows.at(1).contains("source") &&
            !rows.at(1).contains("guarded_dispatch"), group.dump());
    const auto& definitions = group.at("definition_slots");
    Require(definitions.size() == 2 && definitions.at(0).at("index") == 1 &&
            definitions.at(1).at("index") == 7, group.dump());
    for (const auto& item : definitions) {
      const auto& slot = module.at("pointer_definitions").at(item.at("pointer_definition").get<unsigned>());
      Require(slot.at("name") == "leaf" && !slot.at("value_known") &&
              slot.at("slot_va") == base + 8 * item.at("index").get<unsigned>(), slot.dump());
    }
    const auto& imports = group.at("import_slots");
    Require(imports.size() == 1 && imports.at(0).at("index") == 2 &&
            module.at("import_writes").at(imports.at(0).at("import_write").get<unsigned>()).at("va") ==
                base + 16, group.dump());
  }
}

void ObjectPointerLoads(const Tools& tools, bool big) {
  for (bool weak : {false, true}) {
    const string name = string(big ? "object-be" : "object-le") + (weak ? "-weak" : "-global");
    const string base = weak ? "adrp x9,:got:state\nldr x9,[x9,:got_lo12:state]\n"
                             : "adrp x9,ptr\nldr x9,[x9,:lo12:ptr]\n";
    floating_guest::Assemble(name,
        floating_guest::Function("nested", "blr x1\n" + base + "ldr x10,[x9,#16]\nblr x10\nret") +
        floating_guest::Function("direct", base + "br x9") +
        (weak ? ".bss\n.weak state\n" : ".data\n.balign 8\nptr: .quad state\n.global state\n") +
        ".balign 8\n.type state,%object\nstate: .zero 24\n.size state,.-state\n", big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
    const Image raw{Read(name), big};
    const auto tags = raw.TagValues(true);
    const auto rel = raw.Offset(raw.Get(tags.at(DT_RELA)));
    const auto index = raw.Get(rel + 8) >> 32;
    const auto symbol = raw.Offset(raw.Get(tags.at(DT_SYMTAB))) + index * 24;
    Require(raw.Get(tags.at(DT_RELASZ)) == 24 && index &&
            (raw.Get(rel + 8) & UINT32_MAX) == (weak ? R_AARCH64_GLOB_DAT : R_AARCH64_ABS64), name);
    enum class Case { kValid, kAddend, kZeroSize, kOverflow, kUntyped, kThreadLocal };
    for (bool bare : {false, true}) {
      for (auto mode : {Case::kValid, Case::kAddend, Case::kZeroSize, Case::kOverflow,
                        Case::kUntyped, Case::kThreadLocal}) {
        auto image = raw;
        if (bare) image.RemoveSections();
        if (mode == Case::kAddend) image.Set(rel + 16, 8);
        if (mode == Case::kZeroSize) image.Set(symbol + 16, 0);
        if (mode == Case::kOverflow) image.Set(symbol + 16, UINT64_MAX);
        if (mode == Case::kUntyped || mode == Case::kThreadLocal)
          image.Set(symbol + 4, (raw.Get(symbol + 4, 1) & 0xf0) |
                    (mode == Case::kUntyped ? STT_NOTYPE : STT_TLS), 1);
        const auto path = name + (bare ? "-bare" : "-full") + std::to_string(int(mode));
        Write(path, image.bytes);
        const auto rows = Export(tools, path, path + "-out", 3);
        const auto module = Json::parse(Read(path + "-out/manifest.json")).at("module");
        const bool valid = mode == Case::kValid;
        Require(rows.size() == 2 && module.contains("object_slots") == valid &&
                !module.contains("pointer_definitions"), path + module.dump());
        const auto& row = rows.at(0);
        const auto& summary = row.at("call_summary");
        const auto& node = summary.at("target_base_loads").at(0);
        const auto& call = summary.at("calls").back();
        Require(node.contains("object_definition") == valid && !node.contains("slot_import") &&
                !node.at("value_known") && !row.contains("source") && call.at("implementation") == "unknown" &&
                !call.contains("function") && !call.contains("target_va") &&
                !call.at("target_load").contains("object_definition"), row.dump());
        const auto& direct = rows.at(1).at("entry_region").at("transfers").front().at("target_load");
        Require(!direct.contains("slot_definition") && !direct.contains("initial_code_slot") &&
                !direct.contains("object_definition"), direct.dump());
        const auto body = Read(std::filesystem::path(path + "-out") / row.at("reading").at("path").get<string>());
        Require((body.find("object definition \"state\"") != string::npos) == valid &&
                body.find("Loaded value unknown") != string::npos, body);
        if (!valid) continue;
        const auto& slot = node.at("object_definition");
        Require(module.at("object_slots").size() == 1 && module.at("object_slots").front() == slot &&
                slot.at("index") == index && slot.at("name") == "state" && slot.at("weak") == weak &&
                slot.at("slot_va") == raw.Get(rel) && slot.at("definition_va") == raw.Get(symbol + 8) &&
                slot.at("bytes") == 24 && !slot.at("value_known"), slot.dump());
      }
    }
  }
}

void InitialDataLoads(const Tools& tools, bool big) {
  const string name = big ? "base-be" : "base-le";
  const string base = "blr x1\nadrp x8,slots\nadd x8,x8,:lo12:slots\n";
  const string use = "\nldr x10,[x9,#8]\nblr x10\nret";
  floating_guest::Assemble(name,
      floating_guest::Function("direct", base + "ldr x9,[x8]" + use) +
      floating_guest::Function("upper", base + "ldp x11,x9,[x8]" + use) +
      floating_guest::Function("code", base + "ldr x9,[x8,#16]" + use) +
      floating_guest::Function("literal", base + "ldr x9,[x8,#24]" + use) +
      floating_guest::Function("indexed", base + "ldr x9,[x8,x2,lsl #3]" + use) +
      ".data\n.balign 8\nslots: .quad slots+1,zero,.text,0\n.bss\n.balign 8\nzero: .zero 16\n", big);
  for (bool packed : {false, true}) {
    const auto linked = name + (packed ? "-relr" : "-rela");
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-z",
                packed ? "pack-relative-relocs" : "nopack-relative-relocs", name + ".o", "-o", linked});
    Image image{Read(linked), big};
    const auto tags = image.TagValues(true);
    const auto table = image.Offset(image.Get(tags.at(packed ? DT_RELR : DT_RELA)));
    const auto slots = image.Get(table);
    const auto file = image.Offset(slots);
    const auto zero = image.Get(packed ? file + 8 : table + 24 + 16);
    image.Set(file + 24, slots + 1);
    if (!packed) image.Set(file, 0);
    for (bool bare : {false, true}) {
      if (bare) image.RemoveSections();
      const auto path = linked + (bare ? "-bare" : "-full");
      Write(path, image.bytes);
      const auto rows = Export(tools, path, path + "-out", 3);
      Require(rows.size() == 5, rows.dump());
      for (unsigned i = 0; i < rows.size(); ++i) {
        const auto& row = rows.at(i);
        const auto& summary = row.at("call_summary");
        const auto& node = summary.at("target_base_loads").at(0);
        const auto& edge = summary.at("calls").back();
        Require(node.contains("initial_data_va") == (i < 2) && !node.at("value_known") &&
                !node.contains("slot_import") && !node.contains("object_definition") &&
                !edge.contains("function") && !edge.contains("target_va") && !row.contains("source") &&
                !edge.at("target_load").contains("initial_code_slot") &&
                !edge.at("target_load").contains("initial_data_va"), row.dump());
        if (i >= 2) continue;
        const auto& address = node.at("linked_address");
        Require(address.at("va") == slots + i * 8 && address.at("requires_bias_multiple_of") == 4096 &&
                node.at("initial_data_va") == (i ? zero : slots + 1), node.dump());
        const auto body = Read(std::filesystem::path(path + "-out") / row.at("reading").at("path").get<string>());
        Require(body.find("initial linked data address ") != string::npos &&
                body.find("Loaded value unknown") != string::npos, body);
      }
    }
  }
}

void InitialPointerLoads(const Tools& tools, bool big) {
  const string name = big ? "initial-be" : "initial-le";
  const string base = "adrp x8,slots\nadd x8,x8,:lo12:slots\n";
  for (bool direct : {false, true}) {
    const auto path = name + (direct ? "-preemptible" : "-pointers");
    floating_guest::Assemble(path,
        floating_guest::Function("route", direct ? "bl compute\nret" :
            "adrp x9,:got:compute\nldr x9,[x9,:got_lo12:compute]\nblr x9\nret") +
        floating_guest::Function("initial", base + "ldr x10,[x8]\nblr x10\nret") +
        floating_guest::Function("interior", base + "ldr x10,[x8,#8]\nblr x10\nret") +
        floating_guest::Function("compute", ".Lcompute:\nadd x0,x3,#5\nret") +
        ".data\n.balign 8\nslots:\n.quad .Lcompute,.Lcompute+4\n", big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                direct ? "-Bsymbolic-functions" : "--no-relax", path + ".o", "-o", path});
    const auto rows = Export(tools, path, path + "-out", 3);
    Require(rows.size() == 4 && rows.at(3).contains("scalar_projection"), rows.dump());
    for (unsigned i = 0; i < 3; ++i) {
      const auto& row = rows.at(i);
      const auto& edge = row.at("call_summary").at("calls").at(0);
      const auto& reading = row.at("reading");
      const auto& note = reading.at("calls").at(0);
      Require(!edge.contains("function") && !note.contains("entry_interface") &&
              note.contains("image_interface") == (i != 2), row.dump());
      if (!i && direct) Require(edge.at("implementation") == "preemptible", edge.dump());
      else {
        const auto& slot = edge.at("target_load").at(i ? "initial_code_slot" : "slot_definition");
        Require(!slot.at("value_known") && !edge.contains("target_va") &&
                (!i || slot.at("byte_offset") == (i == 1 ? 0 : 4)), edge.dump());
      }
      if (i != 2) {
        const auto& shape = note.at("image_interface");
        Require(shape.at("entry") == rows.at(3).at("id") && !shape.at("binding_verified") &&
                shape.at("projection") == "scalar_projection", row.dump());
      }
      const auto body = Read(path + "-out/" + reading.at("path").get<string>());
      Require((body.find("image implementation only (reg[3]:64) -> reg[0]:64") != string::npos) ==
              (i != 2), body);
    }
  }
  floating_guest::Assemble(name, floating_guest::Function("leaf", "nop\nret") +
      floating_guest::Function("jump", base + "ldr x9,[x8]\nbr x9") +
      floating_guest::Function("invoke", base + "ldp x10,x9,[x8]\nblr x9\nret") +
      floating_guest::Function("resumed", "blr x1\n" + base + "ldr x9,[x8]\nblr x9\nret") +
      floating_guest::Function("expired", base + "blr x1\nldr x9,[x8]\nblr x9\nret") +
      floating_guest::Function("data", base + "ldr x9,[x8,#16]\nbr x9") +
      floating_guest::Function("indexed", base + "ldr x9,[x8,x0,lsl #3]\nbr x9") +
      floating_guest::Function("copied", base + "ldr x9,[x8]\nmov x12,x9\nbr x12") +
      floating_guest::Function("first", base + "ldp x8,x10,[x8]\nbr x8") +
      floating_guest::Function("changed", base + "mov x8,x0\nldp x9,x11,[x8]\nbr x11") +
      ".data\n.balign 8\nslots:\n.quad .text,.text+4,slots\n", big);
  for (bool packed : {false, true}) {
    const auto linked = name + (packed ? "-relr" : "-rela");
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-z",
                packed ? "pack-relative-relocs" : "nopack-relative-relocs", name + ".o", "-o", linked});
    Image image{Read(linked), big};
    for (bool bare : {false, true}) {
      if (bare) image.RemoveSections();
      const auto path = linked + (bare ? "-bare" : "-full");
      Write(path, image.bytes);
      const auto rows = Export(tools, path, path + "-out", 3);
      Require(rows.size() == 10, rows.dump());
      const auto leaf = rows.at(0).at("va").get<uint64_t>();
      for (unsigned i = 1; i < rows.size(); ++i) {
        const auto& row = rows.at(i);
        const bool call = i >= 2 && i <= 4;
        const auto& transfer = call ? row.at("call_summary").at("calls").back()
                                    : row.at("entry_region").at("transfers").front();
        const auto& load = transfer.at("target_load");
        const bool initial = i <= 3 || i == 7 || i == 8;
        Require(load.contains("initial_code_slot") == initial && !row.contains("source") &&
                !transfer.contains("target_va") && !transfer.contains("function") &&
                !load.contains("slot_definition") && !load.contains("slot_import"), row.dump());
        if (!initial) continue;
        const auto& slot = load.at("initial_code_slot");
        Require(slot.at("image_range") == rows.at(0).at("id") && !slot.at("value_known") &&
                slot.at("byte_offset") == (i == 2 ? 4 : 0) &&
                slot.at("linked_target_va") == leaf + (i == 2 ? 4 : 0) &&
                slot.at("requires_bias_multiple_of") == 4096, row.dump());
        if (i == 2)
          Require(row.at("entry_region").at("transfers").front().at("target_load").at("initial_code_slot") == slot,
                  row.dump());
        const auto view = i == 1 || i == 8 ? "entry_region" : "reading";
        Require(row.contains(view), path + row.dump());
        const auto body = Read(std::filesystem::path(path + "-out") / row.at(view).at("path").get<string>());
        Require(body.find("initial code address ") != string::npos &&
                body.find("runtime value unknown") != string::npos, body);
      }
    }
  }
}

void ImportedPointerLoads(const Tools& tools, bool big) {
  const string name = big ? "pointer-be" : "pointer-le";
  const string page = "adrp x12,:got:request\n";
  const string load = "ldr x12,[x12,:got_lo12:request]\n";
  Write(name + ".S", ".type request,%function\n.type object,%object\n" +
        floating_guest::Function("jump", page + load + "mov x9,x12\nbr x9") +
        floating_guest::Function("invoke", page + load + "blr x12\nret") +
        floating_guest::Function("resumed", "blr x1\n" + page + load + "mov x9,x12\nblr x9\nret") +
        floating_guest::Function("expired", page + "blr x1\n" + load + "blr x12\nret") +
        floating_guest::Function("data_call", "blr x1\nadrp x9,:got:object\nldr x9,[x9,:got_lo12:object]\nblr x9\nret") +
        floating_guest::Function("nested", "blr x1\nadrp x9,:got:object\nldr x9,[x9,:got_lo12:object]\n"
                                          "ldr x10,[x9,#16]\nblr x10\nret") +
        floating_guest::Function("changed", page + "mov x12,x1\n" + load + "br x12") +
        floating_guest::Function("prefix", page + "cbz x0,1f\nmov x12,x1\n1: " + load + "br x12") +
        floating_guest::Function("joined", page + "cbz x0,1f\nmov x12,x1\n1: " + load + "mov x9,x12\nbr x9") +
        floating_guest::Function("data", "adrp x9,:got:object\nldr x9,[x9,:got_lo12:object]\nmov x12,x9\nbr x12"));
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", name + ".S", "-o", name + ".o"});
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  const Image raw{Read(name), big};
  const auto tags = raw.TagValues(true);
  const auto first = raw.Offset(raw.Get(tags.at(DT_RELA)));
  Require(raw.Get(tags.at(DT_RELASZ)) == 48, name);
  const auto symbols = raw.Offset(raw.Get(tags.at(DT_SYMTAB)));
  const auto code = (raw.Get(symbols + (raw.Get(first + 8) >> 32) * 24 + 4, 1) & 15) == STT_FUNC
      ? first : first + 24;
  const auto other = first + (code == first ? 24 : 0);
  const auto strings = raw.Offset(raw.Get(tags.at(DT_STRTAB)));
  auto definition = symbols;
  while (definition < strings && raw.bytes.compare(strings + raw.Get(definition, 4), 5, "jump", 5))
    definition += 24;
  Require(definition < strings && raw.Get(definition + 8), name);
  const auto ordinal = (definition - symbols) / 24;
  const auto check_definition = [&](Image input, const string& suffix, bool valid) {
    const auto path = name + "-defined" + suffix;
    Write(path, input.bytes);
    const auto rows = Export(tools, path, path + "-out", 3);
    Require(rows.size() == 10 && rows.at(0).at("symbol") == "jump", rows.dump());
    const auto module = Json::parse(Read(path + "-out/manifest.json")).at("module");
    Require(module.contains("pointer_definitions") == valid, module.dump());
    if (valid) {
      const auto& slots = module.at("pointer_definitions");
      Require(slots.size() == 1 && slots.at(0).at("slot_va") == raw.Get(code) &&
              slots.at(0).at("image_entry") == rows.at(0).at("id") &&
              slots.at(0).at("value_known") == false, slots.dump());
    }
    for (const auto& row : rows) {
      const auto symbol = row.at("symbol").get<string>();
      if (symbol != "jump" && symbol != "invoke" && symbol != "resumed" && symbol != "changed") continue;
      const bool linked = valid && symbol != "changed";
      const auto& load = symbol == "resumed" ? row.at("call_summary").at("calls").back().at("target_load")
          : row.at("entry_region").at("transfers").at(0).at("target_load");
      Require(load.contains("slot_definition") == linked && !load.contains("slot_import") &&
              !load.contains("untyped_import") && !row.contains("source"), row.dump());
      if (symbol == "invoke" || symbol == "resumed") {
        const auto& edge = row.at("call_summary").at("calls").back();
        Require(edge.at("implementation") == "unknown" && !edge.contains("function") &&
                !edge.contains("target_va") && !edge.contains("target_slot_import") &&
                !edge.contains("procedure_definition") && !edge.contains("link_symbol") &&
                edge.at("target_load").contains("slot_definition") == linked &&
                (!linked || edge.at("target_load").at("slot_definition") == load.at("slot_definition")), edge.dump());
      }
      const auto body = Read(std::filesystem::path(path + "-out") / row.at("reading").at("path").get<string>());
      Require((body.find("declared slot definition \"jump\"") != string::npos) == linked, body);
      if (!linked) continue;
      const auto& slot = load.at("slot_definition");
      Require(slot.at("image_entry") == rows.at(0).at("id") && slot.at("value_known") == false &&
              slot.at("index") == ordinal && slot.at("definition_va") == raw.Get(definition + 8) &&
              slot.at("slot_va") == raw.Get(code) && slot.at("requires_bias_multiple_of") == 4096, slot.dump());
    }
  };
  enum class ObjectSlot { kData, kWeakUnknown, kAbsent };
  const auto check = [&](Image image, const string& suffix, bool valid, ObjectSlot object = ObjectSlot::kData) {
    const auto path = name + suffix;
    Write(path, image.bytes);
    const auto rows = Export(tools, path, path + "-out", 3);
    Require(rows.size() == 10, rows.dump());
    const auto check_pointer = [&](const Json& operand, const string& text, bool direct) {
      const bool present = direct && object == ObjectSlot::kWeakUnknown;
      Require(operand.contains("untyped_import") == present &&
              (text.find("weak untyped pointer import \"object\"") != string::npos) == present,
              operand.dump() + text);
      if (!present) return;
      const auto& pointer = operand.at("untyped_import");
      Require(pointer.at("weak") == true && pointer.at("untyped") == true &&
              pointer.at("value_known") == false && pointer.at("name") == "object" &&
              pointer.at("table") == "dynamic" && pointer.at("index") == (raw.Get(other + 8) >> 32) &&
              pointer.at("slot_va") == raw.Get(other) && pointer.at("requires_bias_multiple_of") == 4096 &&
              text.find("runtime value unknown") != string::npos, pointer.dump());
    };
    for (const auto& row : rows) {
      if (row.at("symbol") == "nested") {
        const auto& summary = row.at("call_summary");
        const auto& edge = summary.at("calls").at(1);
        const auto& nodes = summary.at("target_base_loads");
        const auto& node = nodes.at(0);
        const auto& address = node.at("linked_address");
        const bool declared = object != ObjectSlot::kAbsent;
        Require(nodes.size() == 1 && node.at("byte_offset") == 8 && !node.at("value_known") &&
                address.at("va") == raw.Get(other) && address.at("requires_bias_multiple_of") == 4096 &&
                node.contains("slot_import") == declared && edge.at("target_base_source").at("byte_offset") == 8 &&
                edge.at("target_load").at("displacement") == 16 && !edge.contains("target_slot_import") &&
                edge.at("implementation") == "unknown" && !edge.contains("link_symbol") &&
                !edge.contains("target_va") && !edge.contains("function") && !row.contains("source"), row.dump());
        const auto text = Read(std::filesystem::path(path + "-out") / row.at("reading").at("path").get<string>());
        Require((text.find("import \"object\"") != string::npos) == declared &&
                text.find("Loaded value unknown") != string::npos, text);
        check_pointer(edge.at("target_load"), text, false);
        if (declared) {
          const auto& slot = node.at("slot_import");
          const bool weak = object == ObjectSlot::kWeakUnknown;
          Require(slot.at("name") == "object" && slot.at("index") == (raw.Get(other + 8) >> 32) &&
                  slot.at("table") == "dynamic" && slot.at("kind") == (weak ? "unknown" : "data") &&
                  slot.at("weak") == weak, node.dump());
        }
        continue;
      }
      if (row.at("symbol") == "resumed" || row.at("symbol") == "expired" ||
          row.at("symbol") == "data_call") {
        const auto& calls = row.at("call_summary").at("calls");
        const auto& edge = calls.at(1);
        const bool declared = row.at("symbol") == "resumed" && valid;
        Require(calls.size() == 2 && !calls.front().contains("target_slot_import") &&
                !row.contains("source") && !edge.contains("entry_transfer") &&
                edge.at("target_load").at("value_known") == false &&
                edge.at("implementation") == "unknown" && !edge.contains("link_symbol") &&
                !edge.contains("target_va") && !edge.contains("function") &&
                edge.contains("target_slot_import") == declared, row.dump());
        const auto body = Read(std::filesystem::path(path + "-out") / row.at("reading").at("path").get<string>());
        Require((body.find("declared slot import \"request\"") != string::npos) == declared, body);
        check_pointer(edge.at("target_load"), body, row.at("symbol") == "data_call");
        if (declared) {
          const auto& slot = edge.at("target_slot_import");
          Require(slot.at("name") == "request" && slot.at("slot_va") == raw.Get(code) &&
                  slot.at("requires_bias_multiple_of") == 4096 && slot.at("index") == (raw.Get(code + 8) >> 32) &&
                  body.find("runtime value unknown") != string::npos, row.dump() + body);
        }
        continue;
      }
      Require(!row.contains("source") && row.contains("entry_region"), row.dump());
      const auto& region = row.at("entry_region");
      const auto& stop = region.at("transfers").at(0);
      const auto& origin = stop.at("target_load");
      const bool linked = row.at("symbol") == "jump" || row.at("symbol") == "invoke";
      if (row.at("symbol") == "invoke") {
        const auto& edge = row.at("call_summary").at("calls").at(0);
        const auto& operand = edge.at("target_load");
        Require(edge.at("entry_transfer") == 0 && edge.at("target_register") == 12 &&
                edge.contains("target_slot_import") == valid &&
                (!valid || edge.at("target_slot_import") == origin.at("slot_import")) &&
                edge.at("implementation") == "unknown" && !edge.contains("link_symbol") &&
                !edge.contains("target_va") && !edge.contains("function") &&
                operand.at("value_known") == false && !operand.contains("slot_import") &&
                !operand.contains("address_base") && operand.at("byte_offset") == origin.at("byte_offset") &&
                operand.at("base_register") == 12 && operand.at("displacement") == origin.at("displacement"),
                row.dump());
      }
      Require(!origin.contains("dispatch_table") && !stop.contains("target_va") &&
              origin.contains("slot_import") == (linked && valid), row.dump());
      Require(origin.contains("address_base") == (linked || row.at("symbol") == "data"), row.dump());
      const auto text = Read(std::filesystem::path(path + "-out") / region.at("path").get<string>());
      Require((text.find("declared slot import") != string::npos) == (linked && valid), text);
      check_pointer(origin, text, row.at("symbol") == "data");
      // Without a distinct local definition this path needs only the entry
      // fragment. No declaration may survive the conflicting base join.
      if (row.at("symbol") == "prefix") {
        Require(!row.contains("reading"), row.dump());
        continue;
      }
      Require(row.contains("reading"), row.dump());
      const auto body = Read(std::filesystem::path(path + "-out") / row.at("reading").at("path").get<string>());
      Require((body.find("declared slot import \"request\"") != string::npos) == (linked && valid), body);
      check_pointer(origin, body, row.at("symbol") == "data");
      if (!linked || !valid) continue;
      const auto& slot = origin.at("slot_import");
      Require(slot.at("name") == "request" && slot.at("slot_va") == raw.Get(code) &&
              slot.at("requires_bias_multiple_of") == 4096 && slot.at("index") == (raw.Get(code + 8) >> 32),
              row.dump());
      Require(text.find("declared slot import \"request\"") != string::npos, text);
    }
  };
  for (bool bare : {false, true}) {
    auto image = raw;
    if (bare) image.RemoveSections();
    const string suffix = bare ? "-bare" : "-full";
    auto local = image;
    local.Set(code + 8, (ordinal << 32) | R_AARCH64_GLOB_DAT);
    check_definition(local, suffix, true);
    local.Set(code + 8, (ordinal << 32) | R_AARCH64_ABS64);
    check_definition(local, suffix + "-absolute", true);
    local.Set(code + 16, 4);
    check_definition(local, suffix + "-addend", false);
    local.Set(code + 16, 0);
    local.Set(other, raw.Get(code) + 4);
    check_definition(local, suffix + "-overlap", false);
    check(image, suffix, true);
    auto absolute = image;
    absolute.Set(code + 8, (raw.Get(code + 8) & ~uint64_t{0xffffffff}) | R_AARCH64_ABS64);
    absolute.Set(other + 8, (raw.Get(other + 8) & ~uint64_t{0xffffffff}) | R_AARCH64_ABS64);
    check(absolute, suffix + "-absolute", true);
    auto shifted = absolute;
    shifted.Set(code + 16, 4);
    check(shifted, suffix + "-absolute-addend", false);
    auto collision = absolute;
    collision.Set(other, collision.Get(code));
    check(collision, suffix + "-absolute-overlap", false, ObjectSlot::kAbsent);
    auto added = image;
    added.Set(code + 16, 8);
    check(added, suffix + "-addend", false);
    auto adjusted = image;
    adjusted.Set(other + 16, 8);
    check(adjusted, suffix + "-object-addend", true, ObjectSlot::kAbsent);
    auto weak = image;
    weak.Set(symbols + (raw.Get(other + 8) >> 32) * 24 + 4, ELF64_ST_INFO(STB_WEAK, STT_NOTYPE), 1);
    check(weak, suffix + "-weak-unknown", true, ObjectSlot::kWeakUnknown);
    auto invalid_pointer = weak;
    invalid_pointer.Set(other + 16, 8);
    check(invalid_pointer, suffix + "-weak-addend", true, ObjectSlot::kAbsent);
    invalid_pointer = weak;
    invalid_pointer.Set(other, weak.Get(code));
    check(invalid_pointer, suffix + "-weak-overlap", false, ObjectSlot::kAbsent);
    auto overlap = image;
    overlap.Set(code, raw.Get(other));
    check(overlap, suffix + "-object-overlap", false, ObjectSlot::kAbsent);
    image.Set(other, image.Get(code));
    check(image, suffix + "-overlap", false, ObjectSlot::kAbsent);
  }
}

void GuardedRegisterStops(const Tools& tools, bool big) {
  const string name = big ? "guard-be" : "guard-le";
  string source;
  std::map<string, std::vector<bool>> expected;
  const auto add = [&](const string& symbol, const string& body, std::vector<bool> proofs) {
    source += floating_guest::Function(symbol, body);
    expected.emplace(symbol, std::move(proofs));
  };
  add("guard_jump", "cbz x9,1f\nbr x9\n1: ret", {true});
  add("guard_call", "cbz x9,1f\nblr x9\n1: ret", {true});
  add("guard_copy", "cbnz w5,1f\nret\n1: mov x9,x5\nbr x9", {true});
  add("guard_original", "mov x8,x9\ncbz x8,1f\nbr x9\n1: ret", {true});
  add("guard_sibling", "mov x8,x9\nmov x7,x9\nmov x9,x0\ncbz x8,1f\nblr x7\n1: ret", {true});
  add("guard_slice", "ubfx x8,x9,#41,#7\ncbz x8,1f\nbr x9\n1: ret", {true});
  add("guard_narrow_input", "mov w8,w9\ntbz x8,#5,1f\nbr x9\n1: ret", {true});
  add("guard_narrow_output", "mov w8,w9\ncbz x9,1f\nbr x8\n1: ret", {false});
  add("guard_mask_input", "and x8,x9,x2\ncmp x8,#0\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_mask_output", "and x8,x9,x2\ncbz x9,1f\nbr x8\n1: ret", {false});
  add("guard_inverted_input", "bic x8,x2,x9\ncbz x8,1f\nbr x9\n1: ret", {false});
  add("guard_bias", "add x8,x9,#1\ncbz x8,1f\nbr x9\n1: ret", {false});
  add("guard_replaced", "mov x8,x9\nmov w9,w1\ncbz x8,1f\nbr x9\n1: ret", {false});
  add("guard_reloaded", "mov x8,x9\nldp x0,x9,[x1]\ncbz x8,1f\nbr x9\n1: ret", {false});
  add("guard_backedge", "mov x8,x9\n1: cbz x2,2f\nmov x8,x1\nb 1b\n2: cbz x8,3f\nbr x9\n3: ret", {false});
  add("guard_product", "mul x8,x9,x2\ncbz x8,1f\nbr x9\n1: ret", {true});
  add("guard_accumulator", "madd x8,x9,x2,x1\ncbz x8,1f\nbr x9\n1: ret", {false});
  add("guard_old_input", "mov x8,x9\nands x8,x8,x3\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_alternatives", "cbz x2,1f\nmov x8,x9\nb 2f\n1: and x8,x9,x1\n2: cbz x8,3f\nbr x9\n3: ret", {true});
  add("guard_alternative_loss", "cbz x2,1f\nmov x8,x9\nb 2f\n1: orr x8,x9,x1\n2: cbz x8,3f\nbr x9\n3: ret", {false});
  add("guard_high", "tbnz x9,#51,1f\nret\n1: br x9", {true});
  add("guard_low", "tbz w9,#2,1f\nbr x9\n1: ret", {true});
  add("guard_cmp", "cmp x9,#0\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_signed", "cmp w9,#3\nb.gt 1f\nret\n1: br x9", {true});
  add("guard_unsigned", "cmp x9,#7\nb.lo 1f\nbr x9\n1: ret", {true});
  add("guard_equal", "cmp x9,#7\nb.ne 1f\nbr x9\n1: ret", {true});
  add("guard_unequal", "cmp x9,#7\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_unknown_rhs", "cmp x9,x1\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_above", "cmp x9,x1\nb.ls 1f\nbr x9\n1: ret", {true});
  add("guard_below", "cmp w1,w9\nb.hs 1f\nblr x9\n1: ret", {true});
  add("guard_nonnegative", "cmp x9,x1\nb.lo 1f\nbr x9\n1: ret", {false});
  add("guard_signed_order", "cmp x9,x1\nb.le 1f\nbr x9\n1: ret", {false});
  add("guard_add_carry", "adds xzr,x1,x9,lsl #3\nb.cc 1f\nbr x9\n1: ret", {true});
  add("guard_add_carry_in", "adcs xzr,x1,x9\nb.cc 1f\nbr x9\n1: ret", {false});
  // Identical zero operands still consume different incoming carry sets
  // under the hypotheses x0 == 0 and x9 == 0.
  add("guard_carry_input", "cmp x0,#1\nadcs xzr,xzr,xzr\nb.eq 1f\nbr x0\n1: ret", {true});
  add("guard_carry_unrelated", "cmp x0,#1\nadcs xzr,xzr,xzr\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_fresh_compare", "cmp x9,#1\ncmp x9,#0\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_fresh_loss", "cmp x9,#0\ncmp x9,#1\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_sub_carry", "cmp x1,#0\nsbcs xzr,x9,xzr\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_sub_borrow", "cmp x1,#1\nsbcs xzr,x9,xzr\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_carry_replace", "cmp x1,#0\nsbcs x9,x9,xzr\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_carry_zero", "cmp x1,#0\nsbcs x9,x9,xzr\nb.ne 1f\nbr x9\n1: ret", {false});
  add("guard_write_flags", "msr nzcv,x9\nb.ne 1f\nbr x9\n1: ret", {true});
  add("guard_write_zero", "msr nzcv,x9\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_read_flags", "cmp x1,#0\nmrs x9,nzcv\nb.ne 1f\nbr x9\n1: ret", {true});
  add("guard_read_loss", "mrs x9,nzcv\ncmp x1,#0\nb.ne 1f\nbr x9\n1: ret", {false});
  add("guard_order_loop", "mov x8,x9\n1: cbz x2,2f\nmov x8,x1\nb 1b\n2: cmp x8,x0\nb.ls 3f\nbr x9\n3: ret", {false});
  add("guard_test", "tst x3,x9\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_inverted", "bics xzr,x3,x9\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_alias", "subs x9,x9,#1\nb.ne 1f\nbr x9\n1: ret", {false});
  add("guard_result", "adds w9,w1,#3\nb.eq 1f\nblr x9\n1: ret", {true});
  add("guard_changed", "cmp x9,#0\nmov x9,x1\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_before_copy", "cmp x9,#0\nmov x8,x9\nmov x9,x1\nb.eq 1f\nbr x8\n1: ret", {true});
  add("guard_reflag", "cmp x9,#0\ncmp x1,#0\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_after", "cmp x9,#0\nb.eq 1f\ncmp x1,#0\nbr x9\n1: ret", {true});
  add("guard_select", "cmp x9,#0\ncsel x0,x1,x2,eq\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_selected", "cbz x9,1f\ncsel x9,x1,x2,eq\nbr x9\n1: ret", {false});
  add("guard_compare", "cbz x9,1f\nccmp x1,x2,#0,ne\nbr x9\n1: ret", {true});
  add("guard_compare_flags", "cmp x9,#0\nccmp x1,x2,#0,ne\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_compare_skip", "cmp x9,#0\nccmp x1,x2,#4,ne\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_compare_taken", "cmp x1,#0\nccmp x9,#0,#4,ne\nb.eq 1f\nblr x9\n1: ret", {true});
  add("guard_compare_add", "cmp x1,#0\nccmn w9,#0,#4,ne\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_compare_copy", "mov w8,w9\ncmp x1,#0\nccmp w8,#0,#4,ne\nb.eq 1f\nbr x9\n1: ret", {true});
  add("guard_compare_loss", "cmp x1,#0\nccmp x9,#0,#0,ne\nb.eq 1f\nbr x9\n1: ret", {false});
  add("guard_select_alias", "cmp x9,#0\ncsinc x9,x9,xzr,ne\nbr x9", {true});
  add("guard_select_zero", "cmp x9,#0\ncsel x9,x9,xzr,ne\nbr x9", {false});
  add("guard_select_invert", "cmp x9,#0\ncsinv x8,x9,xzr,ne\nblr x8\nret", {true});
  add("guard_select_wrap", "cmp x9,#0\ncsinc x8,x9,x2,ne\nbr x8", {false});
  add("guard_select_truncate", "cmp x9,#0\ncsinc w8,w9,wzr,ne\nbr x8", {false});
  add("guard_select_negate", "cmp x9,#0\ncsneg x8,x1,x9,eq\nb.eq 1f\nbr x8\n1: ret", {true});
  add("guard_select_other", "cmp x9,#0\ncsel x8,x1,x9,eq\nb.ne 1f\nbr x8\n1: ret", {false});
  add("guard_select_join", "cbz x2,1f\ncmp x9,#0\nb 2f\n1: cmp x1,#0\n2: csinc x8,x9,xzr,ne\nbr x8", {false});
  add("guard_select_common", "and x8,x9,x2\ncmp x0,#0\ncsneg x8,x8,x9,ne\ncbz x8,1f\nbr x9\n1: ret", {true});
  add("guard_select_narrow", "cmp x0,#0\ncsel w8,w9,wzr,ne\ncbz w8,1f\nbr x9\n1: ret", {true});
  add("guard_select_missing", "cmp x0,#0\ncsel x8,x9,x2,ne\ncbz x8,1f\nbr x9\n1: ret", {false});
  add("guard_select_one", "cmp x0,#0\ncsinc x8,x9,xzr,ne\ncbz x8,1f\nbr x9\n1: ret", {false});
  add("guard_compare_loop", "mov x8,x9\n1: cbz x2,2f\nmov x8,x1\nb 1b\n2: cmp x1,#0\n"
                             "ccmp x8,#0,#4,ne\nb.eq 3f\nbr x9\n3: ret", {false});
  add("guard_phi", "cbz x2,1f\ncmp x9,#0\nb 2f\n1: tst w9,#4\n2: b.eq 3f\nbr x9\n3: ret", {true});
  add("guard_phi_loss", "cbz x2,1f\ncmp x9,#0\nb 2f\n1: cmp x9,#1\n2: b.eq 3f\nbr x9\n3: ret", {false});
  add("guard_flag_loop", "cmp x9,#0\n1: cbz x2,2f\ncmp x1,#0\nb 1b\n2: b.eq 3f\nbr x9\n3: ret", {false});
  add("guard_split", "cbz x9,1f\nbr x9\n1: br x9", {true, false});
  add("guard_empty", "br x9", {});
  add("guard_none", "mov x9,x8\nbr x9", {false});
  add("guard_fixed", "mov x9,#0x8000\nbr x9", {true});
  add("guard_null", "mov x9,#0\nbr x9", {false});
  add("guard_partial", "orr x9,x1,#0x8000000000000000\nblr x9\nret", {true});
  add("guard_truncated", "orr x9,x1,#0x8000000000000000\nmov w9,w9\nbr x9", {false});
  add("guard_common_bit", "mov x9,#12\ncbz x0,1f\nmov x9,#20\n1: br x9", {true});
  add("guard_bit_loss", "mov x9,#12\ncbz x0,1f\nmov x9,#0\n1: br x9", {false});
  add("guard_bit_loop", "mov x9,#12\n1: cbz x0,2f\nmov x9,x1\nb 1b\n2: br x9", {false});
  add("guard_displacement", "add x9,x1,#8\nbr x9", {false});
  add("guard_page_offset", "adrp x9,.\nsub x9,x9,#4\nbr x9", {true});
  add("guard_page_wrap", "adrp x9,.\nsub x9,x9,#4096\nbr x9", {false});
  add("guard_scaled", "lsl x9,x1,#4\nadd x9,x9,#8\nbr x9", {true});
  add("guard_scaled_wrap", "lsl x9,x1,#4\nadd x9,x9,#16\nbr x9", {false});
  add("guard_negative", "mov x8,#24\nmov x7,#4\nmsub x9,x1,x8,x7\nbr x9", {true});
  add("guard_negative_wrap", "mov x8,#24\nmov x7,#8\nmsub x9,x1,x8,x7\nbr x9", {false});
  add("guard_unaligned_base", "add x9,x2,x1,lsl #4\nadd x9,x9,#8\nbr x9", {false});
  add("guard_reload_loss", "mov x9,#12\nldr x9,[x1]\nbr x9", {false});
  add("guard_zero", "cbnz x9,1f\nbr x9\n1: ret", {false});
  add("guard_other", "cbz x8,1f\nbr x9\n1: ret", {false});
  add("guard_narrow", "cbz x9,1f\nmov w9,w9\nbr x9\n1: ret", {false});
  add("guard_reload", "cbz x9,1f\nldp x0,x9,[x1]\nbr x9\n1: ret", {false});
  add("guard_base", "cbz x9,1f\nldr x0,[x9],#8\nbr x9\n1: ret", {false});
  add("guard_vector", "cbz x5,1f\nldr d5,[x1]\nbr x5\n1: ret", {true});
  add("guard_saved_vector", "cbz x9,1f\nldr d9,[x1]\nbr x9\n1: ret", {});
  add("guard_same", "cbz x9,1f\n1: br x9", {false});
  add("guard_join", "cbnz x9,2f\nnop\nb 2f\n2: br x9", {false});
  add("guard_loop", "cbz x9,3f\n1: cbz x2,2f\nmov x9,x1\nb 1b\n2: br x9\n3: ret", {false});
  add("guard_keep", "cbz x9,3f\n1: cbz x2,2f\nmov x1,x9\nb 1b\n2: br x9\n3: ret", {true});
  for (const int count : {200, 201, 400, 800}) {
    string body;
    for (int i = 0; i < count; ++i) body += "cbz x9,1f\n";
    add("guard_chain_" + std::to_string(count), body + "br x9\n1: ret", {true});
    string aliases = "mov x8,x9\n";
    for (int i = 0; i < count; ++i) aliases += "and x8,x8,x1\n";
    add("guard_derived_" + std::to_string(count), aliases + "cbz x8,1f\nbr x9\n1: ret", {true});
    string compares = "cmp x9,#0\n";
    for (int i = 0; i < count; ++i) compares += "ccmp x2,#0,#4,ne\n";
    add("guard_compares_" + std::to_string(count), compares + "b.eq 1f\nbr x9\n1: ret", {true});
  }
  Write(name + ".S", source);
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", name + ".S", "-o", name + ".o"});
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  const auto rows = Export(tools, name, name + "-out", 3);
  Require(rows.size() == expected.size(), name);
  for (const auto& row : rows) {
    const auto symbol = row.at("symbol").get<string>();
    const auto& proofs = expected.at(symbol);
    if (proofs.empty()) {
      Require(row.at("refused") == "unproven_register_target" &&
              !row.contains("source") && !row.contains("entry_region"), row.dump());
      if (symbol == "guard_saved_vector")
        Require(row.at("semantic_verification").at("jump_prefix").at("vector_access_sites") == 1, row.dump());
      continue;
    }
    Require(!row.contains("source") && row.contains("entry_region"), row.dump());
    const auto& region = row.at("entry_region");
    const auto& transfers = region.at("transfers");
    Require(transfers.size() == proofs.size(), row.dump());
    for (std::size_t i = 0; i < proofs.size(); ++i) {
      const auto& stop = transfers.at(i);
      Require(stop.contains("target_nonzero") == proofs[i] &&
              stop.value("target_nonzero", false) == proofs[i] && !stop.contains("target_va"), row.dump());
    }
    const auto text = Read(std::filesystem::path(name + "-out") / region.at("path").get<string>());
    Require((text.find("Target validity unknown.") != string::npos) == proofs.front(), text);
  }
}

void EntryMemoryJumps(const Tools& tools, bool big) {
  const string name = big ? "entry-memory-be" : "entry-memory-le";
  Write(name + ".S",
        floating_guest::Function("indexed", "ldr x10,[x3,x2,lsl #3]\nbr x10") +
        floating_guest::Function("paired", "ldp x10,x11,[x4,#16]\nbr x11") +
        floating_guest::Function("changed", "cbz x1,1f\nmov x3,x0\n1: ldr x10,[x3,x2,lsl #3]\nbr x10") +
        floating_guest::Function("copy_base", "mov x12,x3\nldr x10,[x12,x2,lsl #3]\nbr x10"));
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", name + ".S", "-o", name + ".o"});
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  const auto rows = Export(tools, name, name + "-out", 3);
  Require(rows.size() == 4, rows.dump());
  for (const auto& row : rows) {
    const auto symbol = row.at("symbol").get<string>();
    Require(row.at("refused") == "unproven_register_target" && !row.contains("source") &&
            row.contains("entry_region"), row.dump());
    if (symbol == "changed") {
      Require(!row.contains("reading") || !row.at("reading").contains("entry_bases"), row.dump());
      continue;
    }
    const auto& view = row.at("reading");
    const auto text = Read(std::filesystem::path(name + "-out") / view.at("path").get<string>());
    const auto& bases = view.at("entry_bases");
    const bool pair = symbol == "paired";
    Require(view.at("continuation") == "bounded_paths" && view.at("calls").empty() &&
            view.at("jump_boundaries").at(0).at("target_register") == (pair ? 11 : 10) &&
            bases.size() == 1 && bases[0].at("register") == (pair ? 4 : 3) &&
            bases[0].at("read") && !bases[0].at("write"), row.dump());
    Require(text.find("s.incomplete_before(") != string::npos, text);
    if (pair) {
      Require(bases[0].at("members").size() == 2 && text.find("EntryRecord4") != string::npos, text);
    } else {
      Require(bases[0].at("strides_bytes") == Json::array({8}) &&
              text.find("entry3_elements64[") != string::npos, text);
    }
  }
}

void IndirectResolvers(const Tools& tools, bool big) {
  const string name = big ? "resolver-be" : "resolver-le";
  floating_guest::Assemble(name, floating_guest::Function("known", ".cfi_startproc\nret\n.cfi_endproc") + R"(
.text
.global select_impl
.type select_impl,%gnu_indirect_function
select_impl:
adr x0, .Lbody
ret
.size select_impl, .-select_impl
.Lchoose:
adr x0, .Lother
ret
.Lbody:
add x0,x0,#1
ret
.Lother:
sub x0,x0,#2
ret
.data
.balign 8
.quad .Lchoose, .Lchoose
)", big);
  Write(name + ".map", "ABI_1 { global: select_impl; };\n");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s",
              "--eh-frame-hdr", "-soname", "choose.abi",
              "--version-script=" + name + ".map", name + ".o", "-o", name});
  Image image{Read(name), big};
  const auto tags = image.TagValues(true);
  const auto table = image.Offset(image.Get(tags.at(DT_RELA)));
  const auto symbols = image.Offset(image.Get(tags.at(DT_SYMTAB)));
  const auto versions = image.Offset(image.Get(tags.at(DT_VERSYM)));
  auto symbol = symbols;
  while (symbol < image.Offset(image.Get(tags.at(DT_STRTAB))) &&
         (image.Get(symbol + 4, 1) & 15) != STT_GNU_IFUNC) symbol += 24;
  Require(symbol < image.Offset(image.Get(tags.at(DT_STRTAB))) && image.Get(symbol + 16) == 8, name);
  const auto index = (symbol - symbols) / 24;
  image.Set(EI_OSABI, ELFOSABI_SYSV, 1);
  if (tags.contains(DT_RELACOUNT)) image.Set(tags.at(DT_RELACOUNT), 0);
  for (unsigned offset : {0, 24}) {
    Require(image.Get(table + offset + 8) == R_AARCH64_RELATIVE, name);
    image.Set(table + offset + 8, R_AARCH64_IRELATIVE);
  }
  auto run = [&](const Image& input, const string& suffix) {
    Write(name + suffix, input.bytes);
    return Export(tools, name + suffix, name + suffix + "-out", 0);
  };
  const auto rows = run(image, "-valid");
  Require(rows.size() == 3 && rows[0].at("symbol") == "known", rows.dump());
  for (unsigned id : {1u, 2u})
    Require(rows[id].at("symbol") == "" && rows[id].at("size") == 8 &&
            rows[id].at("evidence") == "resolver_control_flow" &&
            !rows[id].contains("versioned_symbols") && !rows[id].contains("lifecycle_slots"), rows.dump());
  const auto& declaration = rows[1].at("resolver_symbols").at(0);
  Require(declaration.at("index") == index && declaration.at("name") == "select_impl" &&
          declaration.at("version") == "ABI_1" &&
          !declaration.at("weak").get<bool>() && !declaration.at("non_default").get<bool>() &&
          !rows[1].contains("resolver_slots") && !rows[2].contains("resolver_symbols") &&
          rows[2].at("va") == image.Get(table + 16) &&
          rows[2].at("resolver_slots") == Json::array({image.Get(table), image.Get(table + 24)}), rows.dump());
  for (unsigned overlap : {0, 4}) {
    auto bad = image;
    bad.Set(table + 24, image.Get(table) + overlap);
    Require(run(bad, "-overlap-" + std::to_string(overlap)).size() == 2, name);
  }
  auto bad = image;
  bad.Set(table + 16, image.Get(table + 16) + 1);
  bad.Set(table + 40, image.Get(table));
  Require(run(bad, "-invalid").size() == 2, name);
  auto short_symbol = image;
  short_symbol.Set(symbol + 16, 4);
  const auto bounded = run(short_symbol, "-bounded");
  Require(bounded.size() == 2 && bounded.back().contains("resolver_slots"), bounded.dump());
  auto other = image;
  other.Set(EI_OSABI, ELFOSABI_SOLARIS, 1);
  Write(name + "-os", other.bytes);
  const auto error = Json::parse(RunChecked({tools.engine, "i", "--json", name + "-os"}, 1));
  Require(error.at("error") == "unsupported_abi", error.dump());
  auto invalid_version = image;
  invalid_version.Set(versions + index * 2, 0x7fff, 2);
  const auto remaining = run(invalid_version, "-version");
  Require(remaining.size() == 2 && remaining.back().contains("resolver_slots"), remaining.dump());
  auto shared = image;
  shared.Set(EI_OSABI, ELFOSABI_GNU, 1);
  shared.Set(table + 16, image.Get(symbol + 8));
  shared.Set(table + 40, image.Get(symbol + 8));
  const auto same = run(shared, "-shared");
  Require(same.size() == 2 && same.back().at("resolver_symbols") == rows[1].at("resolver_symbols") &&
          same.back().at("resolver_slots") == rows[2].at("resolver_slots"), same.dump());
  auto partial = image;
  partial.Set(partial.Get(partial.Segment(PT_GNU_EH_FRAME) + 8), 0, 1);
  partial.Set(table + 16, rows[0].at("va").get<uint64_t>());
  const auto existing = run(partial, "-partial");
  Require(existing.size() == 1 && existing[0].at("symbol") == "known" &&
          existing[0].at("resolver_slots") == Json::array({image.Get(table)}), existing.dump());
  const auto client = name + "-client";
  floating_guest::Assemble(client, floating_guest::Function("invoke", "b select_impl"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", client + ".o", name, "-o", client});
  auto visibility = image;
  visibility.Set(symbol + 5, STV_HIDDEN, 1);
  Write(name + "-hidden", visibility.bytes);
  visibility.Set(symbol + 5, STV_PROTECTED, 1);
  Write(name + "-protected", visibility.bytes);
  const auto baseline = Export(tools, client, client + "-out", 3);
  const auto report = Json::parse(RunChecked({tools.engine, "d", client, "--json", "-o", client + "-refs",
      "--elf-provider", name + "-valid", "--elf-provider", name + "-protected",
      "--elf-provider", name + "-hidden", "--elf-provider", name + "-version",
      "--elf-provider", name + "-bounded", "--elf-provider", name + "-shared"}, 3));
  const auto& refs = report.at("provider_references");
  const auto manifest = Json::parse(Read(client + "-refs/manifest.json"));
  const auto& resolver_links = manifest.at("provider_links");
  Require(resolver_links.size() == 1 && resolver_links.front().at("sites").size() == 1 &&
          resolver_links.front().at("references").size() == 4, resolver_links.dump());
  for (const auto& ref : resolver_links.front().at("references"))
    Require(ref.at("group") == "resolver_declarations" && ref.at("index") == 0 &&
            refs.at(ref.at("provider_index").get<unsigned>()).at("resolver_declarations").front().at("import_index")
                == resolver_links.front().at("import_index"), ref.dump());
  Require(manifest.at("entries") == baseline && refs.size() == 6 &&
          manifest.at("provider_references") == refs, report.dump());
  const auto& sources = manifest.at("provider_sources");
  Require(sources.at(0).at("roots") == Json::array({1}) &&
          sources.at(0).at("definitions").size() == 1 &&
          sources.at(4).at("roots").empty() && sources.at(4).at("definitions").empty(), sources.dump());
  Require(Source(client + "-refs", sources.at(0).at("definitions").at(0)) ==
          Source(name + "-valid-out", rows[1]), sources.dump());
  for (const auto& item : refs)
    Require(item.at("matches").empty() && item.at("binding_verified") == false, item.dump());
  const auto& link = baseline.at(0).at("call_summary").at("calls").at(0).at("link_symbol");
  Json expected{{"import_index", link.at("index")}, {"definition_index", index},
                {"resolver_va", rows[1].at("va")}, {"resolver_function", 1},
                {"weak", false}, {"non_default", false}};
  for (unsigned i : {0u, 1u, 5u})
    Require(refs.at(i).at("resolver_declarations") == Json::array({expected}), refs.dump());
  for (unsigned i : {2u, 3u})
    Require(refs.at(i).at("resolver_declarations").empty(), refs.dump());
  auto plain = Image{Read(client), big};
  const auto indices = plain.Offset(plain.Get(plain.TagValues(true).at(DT_VERSYM)));
  const auto ordinal = link.at("index").get<uint64_t>();
  for (unsigned raw : {1u, 0u, 0x8001u}) {
    plain.Set(indices + ordinal * 2, raw, 2);
    Write(client + "-plain", plain.bytes);
    const auto candidates = Json::parse(RunChecked({tools.engine, "i", client + "-plain", "--json",
        "--elf-provider", name + "-valid", "--elf-provider", name + "-hidden"})).at("provider_references");
    for (unsigned i : {0u, 1u}) {
      const auto& item = candidates.at(i);
      Require(item.at("matches").empty() && item.at("unversioned_matches").empty() &&
              item.at("resolver_declarations").empty() &&
              item.at("unversioned_resolver_declarations") ==
                  (raw == 1 && !i ? Json::array({expected}) : Json::array()), item.dump());
    }
  }
  Image untyped{Read(client), big};
  const auto table_offset = untyped.Offset(untyped.Get(untyped.TagValues(true).at(DT_SYMTAB)));
  untyped.Set(table_offset + 24 * ordinal + 4, ELF64_ST_INFO(STB_GLOBAL, STT_NOTYPE), 1);
  Write(client + "-untyped", untyped.bytes);
  const auto untyped_refs = Json::parse(RunChecked({tools.engine, "i", client + "-untyped", "--json",
      "--elf-provider", name + "-valid"})).at("provider_references").at(0);
  auto procedure = expected;
  procedure["via_procedure_slot"] = true;
  Require(untyped_refs.at("resolver_declarations") == Json::array({procedure}) &&
          untyped_refs.at("matches").empty(), untyped_refs.dump());
  expected.erase("resolver_function");
  Require(refs.at(4).at("resolver_declarations") == Json::array({expected}), refs.dump());
  auto bare = image;
  bare.RemoveSections();
  const auto sized = run(bare, "-bare-sized");
  Require(sized.size() == 2 && sized.at(1).at("evidence") == "resolver_control_flow" &&
          sized.at(1).at("resolver_symbols") == rows.at(1).at("resolver_symbols") &&
          sized.at(1).at("va") == rows.at(1).at("va") && sized.at(1).at("size") == 8 &&
          Source(name + "-bare-sized-out", sized.at(1)) == Source(name + "-valid-out", rows.at(1)),
          sized.dump());
  auto truncated = bare;
  truncated.Set(symbol + 16, 4);
  Require(run(truncated, "-bare-truncated").size() == 1, name);
  auto interior = bare;
  interior.Set(table + 16, image.Get(symbol + 8) + 4);
  Require(run(interior, "-bare-interior").size() == 1, name);
  auto variant = bare;
  variant.Set(symbol + 5, 0x80, 1);
  Require(run(variant, "-bare-variant").size() == 1, name);
  auto broken = bare;
  broken.Set(broken.Get(broken.Segment(PT_GNU_EH_FRAME) + 8), 0, 1);
  Require(run(broken, "-bare-frame").size() == 1, name);
  // An unsized reference cannot provide an independent upper bound.
  bare.Set(symbol + 16, 0);
  const auto detached = run(bare, "-bare");
  Require(detached.size() == 1 && detached[0].at("symbol") == "known" &&
          !detached[0].contains("resolver_symbols") && !detached[0].contains("resolver_slots"),
          detached.dump());
  auto alias = bare;
  const auto entry = detached[0].at("va").get<uint64_t>();
  alias.Set(symbol + 8, entry);
  alias.Set(symbol + 16, 0);
  alias.Set(table + 16, entry);
  alias.Set(table + 40, entry);
  const auto linked = run(alias, "-bare-alias");
  Require(linked.size() == 1 && linked[0].at("resolver_symbols") == rows[1].at("resolver_symbols") &&
          linked[0].at("resolver_slots") == rows[2].at("resolver_slots") &&
          linked[0].at("symbol") == "known", linked.dump());
  alias.Set(table + 24, image.Get(table) + 4);
  const auto overlap = run(alias, "-bare-overlap");
  Require(!overlap.at(0).contains("resolver_slots") && overlap.at(0).contains("resolver_symbols"),
          overlap.dump());
  alias.Set(symbol + 16, UINT64_MAX);
  const auto oversized = run(alias, "-bare-oversized");
  Require(!oversized.at(0).contains("resolver_symbols"), oversized.dump());
  const auto declarations = Json::parse(RunChecked({tools.engine, "i", client, "--json",
      "--elf-provider", name + "-bare", "--elf-provider", name + "-bare-alias",
      "--elf-provider", name + "-bare-oversized", "--elf-provider", name + "-bare-sized"})).at("provider_references");
  Require(declarations.at(0).at("resolver_declarations") == Json::array({expected}) &&
          declarations.at(0).at("matches").empty(), declarations.dump());
  expected["resolver_function"] = 1;
  Require(declarations.at(3).at("resolver_declarations") == Json::array({expected}) &&
          declarations.at(3).at("matches").empty(), declarations.dump());
  expected["resolver_va"] = entry;
  expected["resolver_function"] = 0;
  Require(declarations.at(1).at("resolver_declarations") == Json::array({expected}) &&
          declarations.at(1).at("matches").empty() &&
          declarations.at(2).at("resolver_declarations").empty(), declarations.dump());
}

void LifecycleArrays(const Tools& tools, bool big) {
  const string name = big ? "arrays-be" : "arrays-le";
  floating_guest::Assemble(name, floating_guest::Function("known", "add x0,x0,#2\nret") + R"(
.text
.Lbegin:
add x0,x0,#5
ret
.Lend:
sub x0,x0,#3
ret
.section .tbss,"awT",%nobits
.balign 8
.skip 128
.section .init_array,"aw",%init_array
.balign 8
.quad .Lbegin, .Lbegin, .Lend, .Lbegin+1, 0
.section .fini_array,"aw",%fini_array
.balign 8
.quad .Lend, .Lbegin, .text
)", big);
  for (bool packed : {false, true}) {
    const auto path = name + (packed ? "-relr" : "-rela");
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", "-z",
                packed ? "pack-relative-relocs" : "nopack-relative-relocs", name + ".o", "-o", path});
    const Image original{Read(path), big};
    const auto tags = original.TagValues(true);
    const auto init = original.Get(tags.at(DT_INIT_ARRAY)), fini = original.Get(tags.at(DT_FINI_ARRAY));
    auto slot = [&](bool opening, unsigned index) {
      return Json{{"array", opening ? "init" : "fini"}, {"index", index},
                  {"slot_va", (opening ? init : fini) + 8 * index},
                  {"encoding", packed ? "relr" : "rela"}};
    };
    auto image = original;
    // Explicit addends own the target even when file bytes disagree.
    if (!packed) image.Set(image.Offset(init), 0);
    Write(path + "-image", image.bytes);
    const auto rows = Export(tools, path + "-image", path + "-out", 0);
    Require(rows.size() == 3 && rows[0].at("symbol") == "known", rows.dump());
    Require(rows[0].at("lifecycle_slots") == Json::array({slot(false, 2)}) &&
            rows[1].at("lifecycle_slots") == Json::array({slot(true, 0), slot(true, 1), slot(false, 1)}) &&
            rows[2].at("lifecycle_slots") == Json::array({slot(true, 2), slot(false, 0)}), rows.dump());
    for (unsigned id : {1u, 2u})
      Require(rows[id].at("evidence") == "array_control_flow" && rows[id].at("size") == 8 &&
              rows[id].contains("source") && !rows[id].contains("dynamic_entry"), rows[id].dump());
    auto bad = original;
    bad.Set(tags.at(DT_INIT_ARRAYSZ), 7);
    Write(path + "-bad", bad.bytes);
    const auto remaining = Export(tools, path + "-bad", path + "-bad-out", 0);
    Require(remaining.size() == 3 && remaining[1].at("lifecycle_slots") == Json::array({slot(false, 1)}) &&
            remaining[2].at("lifecycle_slots") == Json::array({slot(false, 0)}), remaining.dump());
    if (!packed) {
      // A zero-filled TLS template can share the virtual address but
      // has no storage in the load image. Ordinary BSS cannot.
      auto shadow = original;
      auto header = original.Get(40);
      const auto end = header + original.Get(60, 2) * 64;
      for (; header < end; header += 64)
        if (original.Get(header + 4, 4) == SHT_NOBITS && (original.Get(header + 8) & SHF_TLS)) break;
      Require(header < end && original.Get(header + 16) == init, path);
      shadow.Set(header + 8, SHF_WRITE | SHF_ALLOC);
      Write(path + "-shadow", shadow.bytes);
      const auto ambiguous = Export(tools, path + "-shadow", path + "-shadow-out", 0);
      Require(ambiguous.size() == 1 && !ambiguous[0].contains("lifecycle_slots"), ambiguous.dump());
      const auto table = original.Offset(original.Get(tags.at(DT_RELA)));
      Require(original.Get(table) == init && original.Get(table + 24) == init + 8, path);
      auto resolved = original;
      if (tags.contains(DT_RELACOUNT)) resolved.Set(tags.at(DT_RELACOUNT), 0);
      resolved.Set(table + 8, R_AARCH64_IRELATIVE);
      Write(path + "-resolver", resolved.bytes);
      const auto indirect = Export(tools, path + "-resolver", path + "-resolver-out", 0);
      Require(indirect.size() == 3 && indirect[1].at("resolver_slots") == Json::array({init}) &&
              indirect[1].at("lifecycle_slots") == Json::array({slot(true, 1), slot(false, 1)}),
              indirect.dump());
      for (unsigned overlap : {0, 4}) {
        auto conflict = original;
        conflict.Set(table + 24, init + overlap);
        const auto changed = path + "-overlap-" + std::to_string(overlap);
        Write(changed, conflict.bytes);
        const auto result = Export(tools, changed, changed + "-out", 0);
        Require(result.size() == 3 && result[1].at("lifecycle_slots") == Json::array({slot(false, 1)}) &&
                result[2].at("lifecycle_slots") == rows[2].at("lifecycle_slots"), result.dump());
      }
    }
  }
  const auto fixed = name + "-fixed";
  floating_guest::Assemble(fixed, floating_guest::Function("start", "ret") + R"(
.Lprepare:
add x0,x0,#9
ret
.section .preinit_array,"aw",%preinit_array
.balign 8
.quad .Lprepare
)", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-E", "-e", "start", "-s",
              fixed + ".o", name + "-rela", "-o", fixed});
  const Image executable{Read(fixed), big};
  const auto address = executable.Get(executable.TagValues(true).at(DT_PREINIT_ARRAY));
  const auto rows = Export(tools, fixed, fixed + "-out", 0);
  Require(rows.size() == 2 && rows[1].at("va") == executable.Get(executable.Offset(address)) &&
          rows[1].at("lifecycle_slots") == Json::array({{{"array", "preinit"}, {"index", 0},
              {"slot_va", address}, {"encoding", "fixed"}}}), rows.dump());
}

void SymbolicLookup(const Tools& tools, bool big) {
  const string name = big ? "symbolic-be" : "symbolic-le";
  const auto link = [&](const string& path, const string& aliases) {
    floating_guest::Assemble(path, floating_guest::Function("caller", "b target") +
        floating_guest::Function("target", "add x0,x0,#3\nret") + aliases, big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-Bsymbolic",
                "--hash-style=both", path + ".o", "-o", path});
    return Image{Read(path), big};
  };
  const auto base = link(name, "");
  const auto tags = base.TagValues(true);
  const auto legacy = tags.at(DT_SYMBOLIC);
  const auto flags = tags.at(DT_FLAGS);
  const auto check = [&](const string& suffix, Image image, bool symbolic, bool bound) {
    const auto path = name + suffix;
    Write(path, image.bytes);
    const auto rows = Export(tools, path, path + "-out", bound ? 0 : 3);
    const auto manifest = Json::parse(Read(path + "-out/manifest.json"));
    Require(manifest.at("module").value("symbolic_lookup", false) == symbolic, path);
    Require(rows.size() == 2 && rows.at(1).contains("source"), rows.dump());
    const auto& row = rows.at(0);
    const auto& edge = row.at("call_summary").at("calls").at(0);
    Require(edge.at("tail") == true && row.contains("source") == bound &&
            edge.contains("function") == bound, row.dump());
    if (bound)
      Require(edge.at("function") == 1 && !row.contains("conditional_reading"), row.dump());
    else
      Require(row.at("refused") == "preemptible_call_target" &&
              edge.at("implementation") == "preemptible", row.dump());
  };
  check("-both", base, true, true);
  Write(name + ".map", "LONG_VERSION_FOR_LOOKUP_1 { global: target; };\n");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-Bsymbolic",
              "--hash-style=gnu", "--version-script", name + ".map",
              name + ".o", "-o", name + "-versioned"});
  Image versioned{Read(name + "-versioned"), big};
  check("-valid-version", versioned, true, true);
  const auto definitions = versioned.Offset(versioned.Get(versioned.TagValues(true).at(DT_VERDEF)));
  const auto target_version = definitions + versioned.Get(definitions + 16, 4);
  Require(target_version > definitions, "missing target version");
  versioned.Set(target_version + 8, versioned.Get(target_version + 8, 4) ^ 1, 4);
  check("-bad-version", versioned, false, false);
  versioned.RemoveSections();
  check("-bad-version-bare", versioned, false, false);
  auto modern = base;
  modern.Set(legacy - 8, DT_DEBUG);
  modern.RemoveSections();
  check("-modern", modern, true, true);
  auto old = base;
  old.Set(flags, DF_BIND_NOW);
  check("-legacy", old, true, true);
  old.Set(legacy - 8, DT_DEBUG);
  check("-none", old, false, false);
  auto duplicate = base;
  duplicate.Set(legacy - 8, DT_FLAGS);
  check("-duplicate", duplicate, false, false);
  auto malformed = base;
  malformed.Set(legacy, 1);
  check("-invalid", malformed, false, false);
  auto mismatch = base;
  mismatch.Set(tags.at(DT_SYMENT), 8);
  check("-mismatch", mismatch, false, false);
  const auto weak = link(name + "-weak", ".weak alias\n.type alias,%function\n.set alias,target\n");
  check("-alias", weak, true, false);
  const auto weak_tags = weak.TagValues(true);
  const auto symbols = weak.Offset(weak.Get(weak_tags.at(DT_SYMTAB)));
  const auto count = weak.Get(weak.Offset(weak.Get(weak_tags.at(DT_HASH))) + 4, 4);
  const auto strings = weak.Offset(weak.Get(weak_tags.at(DT_STRTAB)));
  auto alias = symbols;
  for (uint64_t i = 1; i < count; ++i) {
    const auto entry = symbols + i * 24;
    if (string(weak.bytes.c_str() + strings + weak.Get(entry, 4)) == "alias") alias = entry;
  }
  Require(alias != symbols, "missing dynamic alias");
  auto unnamed = weak;
  unnamed.Set(alias, 0, 4);
  check("-unnamed", unnamed, true, false);
  unnamed.RemoveSections();
  check("-unnamed-bare", unnamed, true, false);
  auto unsupported = weak;
  unsupported.Set(alias + 4, ELF64_ST_INFO(STB_LOOS, STT_FUNC), 1);
  check("-binding", unsupported, true, false);
  check("-strong", link(name + "-global", ".global alias\n.type alias,%function\n.set alias,target\n"),
        true, true);

  // The section size still bounds the symbols, but empty GNU buckets alone
  // do not corroborate the extent of the loader's lookup table.
  auto gnu = base;
  gnu.Set(tags.at(DT_HASH) - 8, DT_DEBUG);
  check("-gnu", gnu, true, true);
  const auto hash = gnu.Offset(gnu.Get(tags.at(DT_GNU_HASH)));
  const auto buckets = hash + 16 + gnu.Get(hash + 8, 4) * 8;
  for (uint64_t i = 0; i < gnu.Get(hash, 4); ++i) gnu.Set(buckets + 4 * i, 0, 4);
  check("-lower-bound", gnu, false, false);
  link(name + "-mixed", floating_guest::Function("forward", "b external"));
  const auto rows = Export(tools, name + "-mixed", name + "-mixed-out", 3);
  Require(rows.size() == 3 && rows[0].contains("source") && rows[1].contains("source") &&
          !rows[2].contains("source"), rows.dump());
  const auto& edge = rows[2].at("call_summary").at("calls").at(0);
  Require(!edge.contains("function") && edge.at("implementation") == "unknown" &&
          edge.at("link_symbol").at("name") == "external", edge.dump());
}

void ExtentHandoffs(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "extent-be" : "extent-le";
  const auto dir = name + "-out";
  floating_guest::Assemble(name,
      Function("to_prefix", "add x0,x0,#1\nblr x1") + Function("to_leaf", "blr x2") +
      Function("known_leaf", "add x0,x0,#5\nret") +
      Function("to_body", "blr x1") + Function("state", "mov x19,x0\nret") +
      Function("to_gap", "blr x1") + ".Lgap:\nb 1f\n.rept 201\n.inst 0xffffffff\n.endr\n"
      "1: ldr x0,[x2]\nret\n" +
      Function("to_invalid", "blr x1") + ".inst 0xffffffff\n" +
      Function("tail", "b .Lshared") + Function("to_shared", "blr x1") +
      ".Lshared:\nadd x0,x0,#7\nret\n" + Function("to_trap", "blr x1") +
      "udf #17\n" + Function("to_missing", "blr x1") + "add x0,x0,#9\n", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", name + ".o", "-o", name});
  const auto rows = Export(tools, name, dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  std::map<string, Json> entries;
  for (const auto& row : rows) entries.emplace(row.at("symbol"), row);
  Require(entries.size() == 11 && manifest.at("extent_prefixes").size() == 2, manifest.dump());
  const auto& module = manifest.at("loaded_extent_handoffs");
  const auto& coverage = manifest.at("loaded_entry_coverage");
  Require(coverage.at("strict").at("loaded_leaves") == 1 &&
          coverage.at("refused").at("loaded_prefixes") == 8 &&
          coverage.at("refused").at("loaded_dispatch") == 2, coverage.dump());
  Require(module.at("entries") == 6 && module.at("method") == "try_handoff" &&
          module.at("type") == "LoadedExtentHandoffs" && module.at("requires_explicit_resume") &&
          !module.at("automatic") && !module.at("binding_verified") && !module.at("global_dispatch"), module.dump());
  const auto handoff = [&](const string& from, const string& table) -> const Json& {
    const auto& row = entries.at(from);
    const auto& edge = row.at("extent_handoff");
    Require(!row.contains("source") && row.at("refused") == "fallthrough_outside" &&
            edge.at("linked_destination") == row.at("va").get<uint64_t>() + row.at("size").get<uint64_t>() &&
            edge.at("table") == table && !edge.at("automatic") && !edge.at("binding_verified") &&
            edge.at("bias_alignment") == 4, row.dump());
    return edge;
  };
  handoff("to_prefix", "loaded_prefixes");
  handoff("to_leaf", "loaded_leaves");
  handoff("to_body", "loaded_dispatch");
  for (auto key : {"to_missing", "to_invalid", "known_leaf", "state", "tail"})
    Require(!entries.at(key).contains("extent_handoff"), entries.at(key).dump());
  const auto& shared = handoff("to_shared", "called_prefixes");
  const auto& tail = entries.at("tail").at("call_summary").at("calls").at(0);
  const auto& direct = manifest.at("loaded_call_handoffs");
  Require(direct.at("entries") == 1 && tail.at("call_handoff") && !direct.at("automatic"), direct.dump());
  Require(tail.at("tail") && !tail.contains("function") && tail.at("called_prefix") == shared.at("prefix"),
          tail.dump());
  const auto& gap = handoff("to_gap", "extent_prefixes");
  const auto& proof = manifest.at("extent_prefixes").at(gap.at("prefix").get<string>());
  const auto& trap = handoff("to_trap", "extent_prefixes");
  const auto& stopped = manifest.at("extent_prefixes").at(trap.at("prefix").get<string>());
  Require(proof.at("scope") == "leaf_machine_state" && proof.at("fragmented_instructions") == 3 &&
          proof.at("steps") == 3 && proof.at("extent_bytes") == 204*4 &&
          proof.at("ordered_memory_steps") == 1 && proof.at("return_sites") == 1 &&
          proof.at("maximum_bias") == gap.at("maximum_bias") && !proof.at("global_dispatch") &&
          stopped.at("terminal_traps") == 1 && stopped.at("return_sites") == 0, manifest.dump());
  string constants;
  for (const auto& [key, row] : entries)
    constants += "constexpr u64 " + key + "=" + row.at("va").dump() + "ull;\n";
  Write("extent.cc", "using u64=unsigned long long;\n" + constants + "constexpr u64 end_pc=" +
      trap.at("linked_destination").dump() + "ull;\n" + R"cpp(
struct Fault {};
struct RegisterState {
  u64 x0=1,x2=33,x19=0,x30=87;
  bool fault=false;
  template<unsigned Bits> u64 load_)cpp" + (big ? "be" : "le") + R"cpp((u64 at,bool,bool){
    if(Bits!=64||at!=33)throw 1;
    if(fault)throw Fault{};
    return 42;
  }
  [[noreturn]] void synchronous_trap_at(u64 pc,unsigned word){
    if(pc!=end_pc+0x200000||word!=17)throw 2;
    throw Fault{};
  }
};
struct Env {
  unsigned returns=0,queries=0,checks=0,requests=0,redirects=0;
  bool accept=true;
  u64 bias;
  explicit Env(u64 b=0x200000):bias(b){}
  u64 image_load_bias(){++queries;return bias;}
  void return_to(RegisterState&,u64 dest){if(dest!=87)throw 3;++returns;}
  bool confirm_extent_handoff(const RegisterState&,u64 from,u64 to){
    ++checks;
    if(to!=from+(from==bias+to_prefix?8:4))throw 5;
    return accept;
  }
  bool confirm_call_handoff(const RegisterState& s,u64 from,u64 to,bool is_tail){
    if(!is_tail || s.x30!=87 || from!=bias+::tail || to!=bias+to_shared+4 || ++checks!=1)throw 9;
    return true;
  }
  struct Reply {bool resumed;u64 destination;};
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(pc!=bias+to_leaf||target!=33||s.x30!=pc+4)throw 6;
    ++requests;s.x30=87;
    return {true,pc+4};
  }
  void redirect(RegisterState&,u64 pc,u64 dest){
    if(pc!=bias+to_leaf||dest!=bias+known_leaf)throw 7;
    ++redirects;
  }
};
)cpp" + "#include \"" + dir + "/" + module.at("path").get<string>() + "\"\n" +
      "#include \"" + dir + "/" + direct.at("path").get<string>() + "\"\n" + R"cpp(
void gap(RegisterState& s,Env& env){
)cpp" + Read(dir + "/" + proof.at("path").get<string>()) + "\n}\nvoid trap(RegisterState& s,Env& env){\n" +
      Read(dir + "/" + stopped.at("path").get<string>()) + R"cpp(
}
int main(){
  RegisterState s;
  Env env;
  s.fault=true;
  try{gap(s,env);return 1;}catch(Fault){}
  if(s.x0!=1||env.returns)return 2;
  s.fault=false;
  gap(s,env);
  try{trap(s,env);return 3;}catch(Fault){}
  if(s.x0!=42||env.returns!=1)return 4;
  constexpr u64 biases[]{0x200000,0x180000000};
  for(u64 b:biases){
    RegisterState r;
    LoadedCallHandoffs<Env> calls{b};
    RegisterState t;
    if(calls.try_call_handoff(t,b+tail,b+to_shared+4,false) || calls.checks ||
       !calls.try_call_handoff(t,b+tail,b+to_shared+4,true) || calls.returns!=1 ||
       t.x0!=8 || t.x30!=87 || calls.queries!=1)return 18;
    LoadedExtentHandoffs<Env> host{b};
    auto follow=[&](u64 source,u64 dest){return host.try_handoff(r,b+source,b+dest);};
    if(follow(to_prefix+4,to_leaf)||follow(to_prefix,known_leaf)||follow(to_invalid,to_invalid+4)||
       host.try_handoff(r,b-4,b+to_leaf)||host.try_handoff(r,b+to_leaf,b-1)||host.checks)return 5;
    host.accept=false;
    if(follow(to_prefix,to_leaf)||host.checks!=1||host.requests||r.x0!=1||r.x30!=87)return 6;
    host.accept=true;
    if(!follow(to_prefix,to_leaf)||host.requests!=1||host.redirects!=1||host.returns||r.x0!=1)return 7;
    if(!follow(to_leaf,known_leaf)||r.x0!=6||host.returns!=1)return 8;
    if(!follow(to_body,state)||r.x19!=6||host.returns!=2)return 9;
    if(!follow(to_shared,to_shared+4)||r.x0!=13||host.returns!=3)return 10;
    r.fault=true;
    try{(void)follow(to_gap,to_gap+4);return 11;}catch(Fault){}
    if(host.returns!=3||r.x0!=13||host.checks!=6||host.queries!=1)return 13;
    if(b==0x200000){
      try{(void)follow(to_trap,end_pc);return 14;}catch(Fault){}
      if(host.returns!=3||host.checks!=7)return 16;
    }
  }
  constexpr u64 invalid[]{0x200001,~3ull-known_leaf};
  for(u64 b:invalid){
    LoadedExtentHandoffs<Env> host{b};
    if(host.try_handoff(s,b+to_leaf,b+known_leaf)||host.checks||host.returns)return 17;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "extent.cc", "-o", "extent.o"});
  RunChecked({tools.compiler, "extent.o", "-o", "extent"});
  RunChecked({"./extent"});
}

void CalledPrefixReplies(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "prefix-reply-be" : "prefix-reply-le";
  const auto folder = name + "-out";
  const auto caller = [](const string& target) {
    return "str x30,[sp,#-16]!\nbl " + target + "\nldr x30,[sp],#16\nret";
  };
  floating_guest::Assemble(name, Function("direct", caller(".Ldirect")) +
      Function("indirect", caller(".Lindirect")) + Function("missing", caller(".Lmissing")) +
      Function("last_reg", caller(".Llast_reg")) + Function("boundary", caller(".Lboundary")) +
      ".Ldirect:\nbl service\nadd x0,x0,#4\ncbz x2,1f\nbr x3\n1: ret\n"
      ".Lindirect:\nblr x30\nadd x0,x0,#4\nb service\n"
      ".Lmissing:\nbl service\n.Llast_reg:\nblr x30\n.Lboundary:\nbr x4\n", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", name + ".o", "-o", name});
  const auto rows = Export(tools, name, folder, 3);
  const auto catalog = Json::parse(Read(folder + "/manifest.json"));
  Require(rows.size() == 5 && catalog.contains("called_prefixes") &&
          catalog.at("called_prefixes").size() == 4, catalog.dump());
  const auto& handoffs = catalog.at("loaded_call_handoffs");
  Require(handoffs.at("requires_explicit_resume") && handoffs.at("entries")==4, handoffs.dump());
  string code = R"cpp(
using u64=unsigned long long;
using u32=unsigned;
struct RegisterState {u64 x0=1,x2=0,x3=2,x30=41;};
struct Reply {bool resumed;u64 destination;};
struct Env {
  u64 bias,entry,service;
  bool indirect;
  unsigned mode,requests=0,redirects=0,tails=0,returns=0,jumps=0;
  bool terminal=false;
  u64 link=41;
  u64 image_load_bias(){return bias;}
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(++requests!=1||pc!=entry+bias||s.x30!=pc+4||target!=(indirect?link:bias+service))throw 9;
    s.x0=13;s.x2=mode;s.x3=109;s.x30=73;
    if(mode==4)throw 4;
    return {mode!=3,mode==2?pc+8:pc+4};
  }
  void redirect(RegisterState& s,u64 pc,u64 destination){
    if(++redirects!=1||pc!=entry+bias||destination!=pc+(terminal&&mode!=2?4:8)||s.x0!=13)throw 8;
  }
  void tail(RegisterState& s,u64 pc,u64 target){
    if(++tails!=1||pc!=entry+bias+8||target!=bias+service||s.x30!=73)throw 7;
  }
  void return_to(RegisterState&,u64 target){if(++returns!=1||target!=73)throw 6;}
  void before_jump(RegisterState&,u64 pc,u64 target){
    if(++jumps!=1||pc!=entry+bias+12||target!=109)throw 5;
  }
};
)cpp";
  for (const auto& row : rows) {
    const auto& edge = row.at("call_summary").at("calls").at(0);
    Require(!row.contains("source") && !edge.contains("function"), row.dump());
    const auto symbol = row.at("symbol").get<string>();
    if (symbol == "boundary") {
      Require(!edge.contains("called_prefix"), row.dump());
      continue;
    }
    const auto& proof = catalog.at("called_prefixes").at(edge.at("called_prefix").get<string>());
    const auto& call = proof.at("call_requests").at(0);
    Require(proof.at("resume_protocol").at("normal") == "pc_plus_4" &&
            call.at("byte_offset") == 0 && call.at("resume_offset") == 4 && !call.at("tail") &&
            !call.contains("function") && !proof.at("global_dispatch"), proof.dump());
    const bool indirect = symbol == "indirect" || symbol == "last_reg";
    const bool terminal = symbol == "missing" || symbol == "last_reg";
    if (terminal) {
      Require(call.at("resume_scope") == "redirect_only" && proof.at("extent_bytes") == 4 &&
              !proof.contains("tail_requests") && !proof.contains("jump_boundaries"), proof.dump());
      if (indirect) Require(call.at("target_register") == 30 && !call.contains("target_va"), call.dump());
    } else if (indirect) {
      Require(!call.contains("resume_scope"), call.dump());
      Require(call.at("target_register") == 30 && !call.contains("target_va") &&
              proof.at("tail_requests").at(0).at("byte_offset") == 8, proof.dump());
    } else {
      const auto& jump = proof.at("jump_boundaries").at(0);
      Require(jump.at("target_register") == 3 && !jump.contains("target_entry_register") &&
              !jump.contains("target_nonzero"), proof.dump());
    }
    const auto& service = indirect && !terminal ? proof.at("tail_requests").at(0) : call;
    if (!(terminal && indirect)) Require(service.at("link_symbol").at("name") == "service", proof.dump());
    code += "constexpr u64 " + symbol + "_site=" + row.at("va").dump() + "ull+" +
            edge.at("byte_offset").dump() + "ull;\n";
    code += "constexpr u64 " + symbol + "_entry=" + edge.at("target_va").dump() + "ull," +
            symbol + "_service=" + (terminal && indirect ? "0" : service.at("target_va").dump()) + "ull;\n";
    code += "void " + symbol + "(RegisterState& s,Env& env){\n" +
            Read(std::filesystem::path(folder) / proof.at("path").get<string>()) + "\n}\n";
  }
  code += "#include \"" + folder + "/" + handoffs.at("path").get<string>() + "\"\n";
  Write(name + ".cc", code + R"cpp(
struct Bound : Env {
  explicit Bound(Env initial):Env(initial){}
  bool confirm_call_handoff(const RegisterState& s,u64 pc,u64 destination,bool is_tail){
    return !is_tail && destination==bias+entry && s.x30==pc+4 && link==s.x30;
  }
};
int main(){
  for(unsigned i=0;i<40;++i){
    bool reg=i%20>=10,terminal=i>=20;
    unsigned mode=i%5;
    RegisterState s;
    Env env{i%10<5?0ull:0x100000000ull,reg?indirect_entry:direct_entry,
            reg?indirect_service:direct_service,reg,mode};
    bool fault=false;
    if(terminal){
      env.terminal=true;
      env.entry=reg?last_reg_entry:missing_entry;
      env.service=reg?last_reg_service:missing_service;
    }
    LoadedCallHandoffs<Bound> bound{env};
    const auto pc=env.bias+(terminal?(reg?last_reg_site:missing_site):(reg?indirect_site:direct_site));
    RegisterState other;
    bound.link=other.x30=pc+4;
    bool raised=false;
    try{if(!bound.try_call_handoff(other,pc,env.bias+env.entry,false))return 3;}
    catch(int code){if(code!=4)return 4;raised=true;}
    try{(terminal?(reg?last_reg:missing):(reg?indirect:direct))(s,env);}
    catch(int code){if(code!=4)return 1;fault=true;}
    if(raised!=fault||other.x30!=s.x30||other.x0!=s.x0||bound.requests!=env.requests||
       bound.redirects!=env.redirects||bound.tails!=env.tails||bound.returns!=env.returns||
       bound.jumps!=env.jumps)return 5;
    if(fault!=(mode==4)||env.requests!=1||env.redirects!=(mode==2||(terminal&&mode<2))||
       env.tails!=(!terminal&&reg&&mode<2)||env.returns!=(!terminal&&!reg&&mode==0)||
       env.jumps!=(!terminal&&!reg&&mode==1)||s.x0!=(!terminal&&mode<2?17:13)||s.x30!=73)return 2;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({tools.compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void ItaniumDeclarations(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "spellings-be" : "spellings-le";
  const auto folder = name + "-out";
  struct Tail {
    string spelling, target, target_spelling;
  };
  std::map<string, Tail> tails{
      {"_ZZ3runIJidEEvDpT_ENKUlchE_clEch",
       {"run<int, double>(int, double)::{lambda(char, unsigned char)#1}::operator()(char, unsigned char) const",
        "_ZZ4walkvEN3Box4sendEPKi", "walk()::Box::send(int const*)"}},
      {"_Z6chooseI5TokenE4GateIXsrT_4modeEES2_", {"Gate<Token::mode> choose<Token>(Token)",
          "_Z6selectIiE4GateIXsr7FeatureIT_E4modeEES2_", "Gate<Feature<int>::mode> select<int>(int)"}},
      {"_Z4joinIJidEEvPFvDpT_ES3_S1_", {"void join<int, double>(void (*)(int, double), void (*)(int, double), int, double)",
                                        "_Z4sinkIJEEvPFvDpT_ES3_", "void sink<>(void (*)(), void (*)())"}},
      {"_ZNK4Cell4stepMUliE_clEi", {"Cell::step::{lambda(int)#1}::operator()(int) const",
                                     "_Z4emitN4CellUt0_E", "emit(Cell::{unnamed type#2})"}},
      {"_ZN4CellUt_D2Ev", {"Cell::{unnamed type#1}::~{unnamed type#1}()", "_Z4pickUlvE0_",
                           "pick({lambda()#2})"}},
      {"_Z4pickM4Celli", {"pick(int Cell::*)", "_Z4readM4CellKDoFivRE",
                            "read(int (Cell::*)() noexcept const &)"}},
      {"_ZGTtN3Box4copyEv", {"transaction clone for Box::copy()", "_ZNSiD2Ev",
                              "std::basic_istream<char, std::char_traits<char> >::~basic_istream()"}},
      {"_ZNSdC1ERSi", {"std::basic_iostream<char, std::char_traits<char> >::basic_iostream(std::istream&)",
                       "_ZGTn4emitRA4_i", "non-transaction clone for emit(int (&) [4])"}},
      {"_ZN3BoxILN2io4ToneE2EE4readEv", {"Box<(io::Tone)2>::read()",
                                        "_Z4drawIL4Moden1EEvS0_", "void draw<(Mode)-1>(Mode)"}},
      {"_Z4passIJRiOdEEvDpOT_", {"void pass<int&, double&&>(int&, double&&)",
                                "_Z4takeIiJcdEEvT_DpRKT0_", "void take<int, char, double>(int, char const&, double const&)"}},
      {"_Z5routePFivE", {"route(int (*)())", "_Z4sendPFvPKczE", "send(void (*)(char const*, ...))"}},
      {"_ZN2io3BoxC1ERKS0_", {"io::Box::Box(io::Box const&)", "_Z4sendPKcS0_", "send(char const*, char const*)"}},
      {"_ZThn8_NK3BoxclB2v2Ei", {"non-virtual thunk to Box::operator()[abi:v2](int) const",
                                "_Znam", "operator new[](unsigned long)"}},
      {"_ZN3BoxIiE4pushERKS0_", {"Box<int>::push(Box<int> const&)", "_Z4takeSt6vectorIiSaIiEE",
                                "take(std::vector<int, std::allocator<int> >)"}},
      {"_ZN3BoxIiE4readIiEEiv", {"int Box<int>::read<int>()", "_Z2idIiET_S0_", "int id<int>(int)"}},
      {"_ZN3BoxIiEC1IdEET_", {"Box<int>::Box<double>(double)", "_Z1fIiiEvT_T0_S0_S1_",
                             "void f<int, int>(int, int, int, int)"}}};
  auto program = Function("_ZNK3Box4readEi",
      "str x30,[sp,#-16]!\nbl _ZN2io5writeEPKcm\nldr x30,[sp],#16\nret") +
      Function("_Z3badP", "ret") + Function("plain", "b _Z3badP");
  for (const auto& [caller, tail] : tails) program += Function(caller, "b " + tail.target);
  floating_guest::Assemble(name, program, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", name + ".o", "-o", name});
  const auto rows = Export(tools, name, folder, 3);
  Require(rows.size() == 3 + tails.size(), rows.dump());
  bool found = false;
  for (const auto& row : rows) {
    if (auto it = tails.find(row.at("symbol").get<string>()); it != tails.end()) {
      const auto& expected = it->second;
      const auto& edge = row.at("call_summary").at("calls").at(0);
      const auto& link = edge.at("link_symbol");
      Require(row.at("itanium_spelling") == expected.spelling && link.at("name") == expected.target &&
              link.at("itanium_spelling") == expected.target_spelling && edge.at("tail") &&
              !edge.contains("function") && edge.at("implementation") == "unknown" &&
              !row.contains("source"), row.dump());
      const auto body = Read(std::filesystem::path(folder) / row.at("reading").at("path").get<string>());
      Require(body.find(expected.target_spelling) != string::npos && body.find("tail_transfer(") != string::npos, body);
      tails.erase(it);
      continue;
    }
    if (row.at("symbol") != "_ZNK3Box4readEi") {
      Require(!row.contains("itanium_spelling"), row.dump());
      continue;
    }
    found = true;
    const auto& edge = row.at("call_summary").at("calls").at(0);
    const auto& symbol = edge.at("link_symbol");
    Require(row.at("itanium_spelling") == "Box::read(int) const" &&
            symbol.at("name") == "_ZN2io5writeEPKcm" &&
            symbol.at("itanium_spelling") == "io::write(char const*, unsigned long)" &&
            edge.at("implementation") == "unknown" && !edge.contains("function") &&
            !row.contains("source"), row.dump());
    const auto body = Read(std::filesystem::path(folder) / row.at("reading").at("path").get<string>());
    Require(body.find(R"note(declared import "_ZN2io5writeEPKcm" (Itanium "io::write(char const*, unsigned long)") (runtime implementation unknown))note")
                != string::npos && body.find("normal_return_of(image_address(") != string::npos, body);
  }
  Require(found && tails.empty(), rows.dump());
}

void AdjacentDestinations(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "adjacent-be" : "adjacent-le";
  const auto folder = name + "-out";
  floating_guest::Assemble(name, Function("first", "b .Lfirst") + Function("second", "b .Lsecond") +
      Function("last", "b .Llast") + Function("owner",
      "mov x0,#55\n.Lfirst:\nadd x0,x0,#7\n.Lsecond:\ncbz x2,.Llast\nblr x3\n"
      "add x0,x0,#9\n.Llast:\nadd x0,x0,#11\nret"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", name + ".o", "-o", name});
  const auto rows = Export(tools, name, folder, 3);
  const auto manifest = Json::parse(Read(folder + "/manifest.json"));
  Require(rows.size() == 4 && manifest.at("called_prefixes").size() == 3, manifest.dump());
  string code;
  for (unsigned i = 0; i < 3; ++i) {
    const auto& edge = rows.at(i).at("call_summary").at("calls").at(0);
    const auto& proof = manifest.at("called_prefixes").at(edge.at("called_prefix").get<string>());
    Require(edge.at("call_handoff") && !edge.contains("function") &&
            !proof.at("binding_verified") && !proof.at("global_dispatch"), edge.dump());
    if (i < 2) {
      Require(proof.at("resume_offset") == (i ? 12 : 4) &&
              proof.at("resume_offset") == proof.at("extent_bytes") &&
              proof.at("requires").dump().find("\"fallthrough\"") != string::npos &&
              proof.dump().find("redirect_on_extent_end") == string::npos, proof.dump());
    } else Require(!proof.contains("resume_offset"), proof.dump());
    code += "constexpr auto caller" + std::to_string(i) + "=" + rows.at(i).at("va").dump() +
            "ull, entry" + std::to_string(i) + "=" + edge.at("target_va").dump() + "ull;\n";
  }
  code += R"cpp(
using u64=unsigned long long;
using u32=unsigned;
struct RegisterState {u64 x0=1,x2=1,x3=91,x30=99;};
struct Env {
  explicit Env(u64 b):bias(b){}
  u64 bias,landing=0;
  unsigned mode=0,calls=0,taken=0,redirects=0,falls=0;
  u64 image_load_bias(){return bias;}
  bool confirm_call_handoff(const RegisterState&,u64,u64,bool){return true;}
  void return_to(RegisterState&,u64){throw 1;}
  void fallthrough(RegisterState&,u64 pc){++falls;landing=pc;}
  void taken_edge(RegisterState&,u64 pc,long long displacement){
    if(pc!=bias+entry1||displacement!=12)throw 2;
    ++taken;
  }
  struct Reply {bool resumed;u64 destination;};
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(pc!=bias+entry1+4||s.x30!=pc+4||target!=91)throw 3;
    ++calls;s.x0=35;
    return {mode!=2,mode==1?bias+entry2:pc+4};
  }
  void redirect(RegisterState&,u64 pc,u64 to){
    if(pc!=bias+entry1+4||to!=bias+entry2)throw 4;
    ++redirects;
  }
};
)cpp";
  code += "#include \"" + folder + "/" + manifest.at("loaded_call_handoffs").at("path").get<string>() + "\"\n";
  Write(name + ".cc", code + R"cpp(
int main(){
  for(unsigned i=0;i<8;++i){
    const u64 b=i<4?0:0x100000000ull;
    RegisterState s;
    LoadedCallHandoffs<Env> host{b};
    if(!host.try_call_handoff(s,b+caller0,b+entry0,true)||s.x0!=8||s.x30!=99||
       host.falls!=1||host.landing!=b+entry1||host.calls)return 5;
    host.mode=i%4;s.x2=host.mode!=3;
    if(!host.try_call_handoff(s,b+caller1,b+entry1,true))return 6;
    if(host.calls!=s.x2||host.taken!=!s.x2||host.redirects!=(host.mode==1))return 7;
    if(host.mode==0){
      if(host.falls!=2||s.x0!=44||host.landing!=b+entry2)return 8;
    }else if(host.falls!=1||s.x0!=(s.x2?35:8))return 9;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({tools.compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void InteriorDestinations(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "inside-be" : "inside-le";
  const auto folder = name + "-out";
  floating_guest::Assemble(name, Function("caller", "b .Linside") +
      Function("owner", "mov x0,#42\n.Linside:\nadd x0,x0,#7\nret"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", name + ".o", "-o", name});
  const auto rows = Export(tools, name, folder, 3);
  const auto manifest = Json::parse(Read(folder + "/manifest.json"));
  Require(rows.size() == 2 && manifest.contains("called_prefixes"), manifest.dump());
  const auto& caller = rows.at(0);
  const auto& owner = rows.at(1);
  const auto& edge = caller.at("call_summary").at("calls").at(0);
  const auto& proof = manifest.at("called_prefixes").at(edge.at("called_prefix").get<string>());
  const auto& landing = proof.at("interior_landing");
  Require(!edge.contains("function") && edge.at("call_handoff") &&
          proof.at("linked_entry") == owner.at("va").get<unsigned long long>() + 4 &&
          landing.at("function") == "function_1" && landing.at("byte_offset") == 4 &&
          landing.at("scope") == "physical_only" && proof.at("extent_bytes") == 8 &&
          !proof.at("global_dispatch") && !proof.at("binding_verified"), proof.dump());
  string code = "constexpr auto caller=" + caller.at("va").dump() +
                "ull, entry=" + edge.at("target_va").dump() + "ull;\n";
  code += R"cpp(
using u64=unsigned long long;
using u32=unsigned;
struct RegisterState {u64 x0=1,x30=99;};
struct Env {
  explicit Env(u64 b):bias(b){}
  u64 bias,returned=0;
  bool allowed=false;
  u64 image_load_bias(){return bias;}
  bool confirm_call_handoff(const RegisterState&,u64,u64,bool){return allowed;}
  void return_to(RegisterState&,u64 pc){returned=pc;}
};
)cpp";
  code += "#include \"" + folder + "/" + manifest.at("loaded_call_handoffs").at("path").get<string>() + "\"\n";
  Write(name + ".cc", code + R"cpp(
int main(){
  for(unsigned i=0;i<2;++i){
    RegisterState s;
    const u64 bias=i?0x100000000ull:0;
    LoadedCallHandoffs<Env> host{bias};
    const auto pc=bias+caller,to=bias+entry;
    if(host.try_call_handoff(s,pc,to,true))return 1;
    host.allowed=true;
    if(host.try_call_handoff(s,pc+4,to,true)||host.try_call_handoff(s,pc,to-4,true)||
       host.try_call_handoff(s,pc,to,false)||host.returned||s.x0!=1)return 2;
    if(!host.try_call_handoff(s,pc,to,true)||host.returned!=99||s.x0!=8||s.x30!=99)return 3;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({tools.compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void CalledInstructionStops(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "called-stops-be" : "called-stops-le";
  const auto folder = name + "-out";
  floating_guest::Assemble(name, Function("conditional", "b .Ltest") +
      Function("sparse", "b .Lsparse") + Function("bad_gap", "b .Lbad") +
      Function("first", "b .Lfirst") + Function("unknown", "b .Lunknown") +
      ".Ltest:\ncbz x2,.Lfirst\nadd x0,x0,#7\n.inst 0xd503233f\nadd x0,x0,#8\nret\n"
      ".Lfirst:\n.inst 0xd503233f\nret\n.Lunknown:\nadd x0,x0,#2\n.inst 0xffffffff\nret\n"
      ".Lbad:\ncbz x2,.Lbad_end\n.inst 0xffffffff\n.Lbad_end:\n.inst 0xd503233f\nret\n"
      ".Lsparse:\ncbz x2,.Lfar\nadd x0,x0,#3\n.inst 0xd503233f\n"
      ".rept 201\n.inst 0xffffffff\n.endr\n.Lfar:\nadd x0,x0,#9\n.inst 0xd503233f\nret\n", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", name + ".o", "-o", name});
  const auto rows = Export(tools, name, folder, 3);
  const auto manifest = Json::parse(Read(folder + "/manifest.json"));
  Require(rows.size() == 5 && manifest.at("called_prefixes").size() == 2, manifest.dump());
  const auto& table = manifest.at("loaded_call_handoffs");
  Require(table.at("entries") == 2, table.dump());
  string code;
  for (const auto& row : rows) {
    const auto& edge = row.at("call_summary").at("calls").at(0);
    Require(!row.contains("source") && !edge.contains("function"), row.dump());
    if (row.at("symbol") == "sparse") {
      const auto& proof = manifest.at("called_prefixes").at(edge.at("called_prefix").get<string>());
      const auto& stops = proof.at("instruction_boundaries");
      Require(proof.at("extent_bytes") == 206 * 4 && proof.at("executable_sites") == 3 &&
              proof.at("steps") == 5 && proof.at("fragmented_instructions") == 3 &&
              !proof.at("global_dispatch") && !proof.at("binding_verified") &&
              stops.size() == 2 && stops[0].at("byte_offset") == 8 &&
              stops[1].at("byte_offset") == 205 * 4 && stops[1].at("reason") == "requires_pauth", proof.dump());
      code += "constexpr auto sparse_caller=" + row.at("va").dump() +
              "ull, sparse_entry=" + edge.at("target_va").dump() + "ull;\n";
      continue;
    }
    if (row.at("symbol") != "conditional") {
      Require(!edge.contains("called_prefix") && !edge.contains("call_handoff"), edge.dump());
      continue;
    }
    const auto& proof = manifest.at("called_prefixes").at(edge.at("called_prefix").get<string>());
    const auto& stops = proof.at("instruction_boundaries");
    Require(proof.at("extent_bytes") == 12 && proof.at("executable_sites") == 2 &&
            proof.at("instruction_exits") == 1 && proof.at("taken_exits") == 1 &&
            stops.size() == 2 && stops[0].at("byte_offset") == 0 && stops[0].at("taken_displacement") == 20 &&
            stops[1].at("byte_offset") == 8 && stops[1].at("reason") == "requires_pauth" &&
            !stops[1].contains("taken_displacement"), proof.dump());
    code += "constexpr auto caller=" + row.at("va").dump() + "ull, entry=" + edge.at("target_va").dump() + "ull;\n";
  }
  code += R"cpp(
using u64=unsigned long long;
using u32=unsigned;
struct RegisterState {u64 x0=1,x2=0;};
struct Env {
  explicit Env(u64 base):bias(base){}
  u64 bias;
  unsigned stops=0;
  u64 image_load_bias(){return bias;}
  bool confirm_call_handoff(const RegisterState&,u64 pc,u64 destination,bool tail){
    return tail && ((pc==bias+caller && destination==bias+entry) ||
                    (pc==bias+sparse_caller && destination==bias+sparse_entry));
  }
  void before_instruction(RegisterState& s,u64 pc){
    if(pc==bias+entry+8){
      if(!s.x2||s.x0!=8)throw 1;
    }else if(pc!=bias+sparse_entry+(s.x2?8:820)||s.x0!=(s.x2?4:10))throw 4;
    ++stops;
  }
  void taken_edge(RegisterState& s,u64 pc,long long displacement){
    if(s.x2||pc!=bias+entry||displacement!=20||s.x0!=1)throw 2;
    ++stops;
  }
};
)cpp";
  code += "#include \"" + folder + "/" + table.at("path").get<string>() + "\"\n";
  Write(name + ".cc", code + R"cpp(
int main(){
  for(unsigned i=0;i<4;++i){
    RegisterState s{1,i%2};
    const u64 bias=i<2?0:0x100000000ull;
    LoadedCallHandoffs<Env> host{bias};
    if(!host.try_call_handoff(s,bias+caller,bias+entry,true)||host.stops!=1)return 3;
    s.x0=1;
    if(!host.try_call_handoff(s,bias+sparse_caller,bias+sparse_entry,true)||host.stops!=2)return 5;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({tools.compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void ProfileDestinations(const Tools& tools, bool big, bool sparse = false, bool delayed = false) {
  using floating_guest::Function;
  const string name = string(big ? "profile-target-be" : "profile-target-le") + (sparse ? "-sparse" : "") +
                      (delayed ? "-delayed" : "");
  const auto folder = name + "-out";
  const string gap = sparse ? "b 1f\n.rept 201\n.inst 0xffffffff\n.endr\n1:\n" : "";
  const unsigned resume = 12 + (sparse ? 202 * 4 : 0);
  floating_guest::Assemble(name, Function("caller", "b .Ltarget") + Function("limit", "blr x4") +
      ".Ltarget:\n" + (delayed ? "add x0,x0,#1\n.inst 0xd503245f\n" : ".inst 0xd503245f\nadd x0,x0,#1\n") +
      gap + "blr x3\nret\n", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", name + ".o", "-o", name});
  const auto rows = Export(tools, name, folder, 3);
  const auto manifest = Json::parse(Read(folder + "/manifest.json"));
  Require(rows.size() == 2 && manifest.contains("loaded_call_handoffs") == delayed &&
          manifest.contains("loaded_extent_handoffs") == delayed && manifest.contains("profile_called_prefixes"),
          manifest.dump());
  const auto& edge = rows[0].at("call_summary").at("calls").at(0);
  const auto& end = rows[1].at("profile_extent_handoff");
  Require(edge.contains("called_prefix") == delayed && edge.contains("call_handoff") == delayed &&
          rows[1].contains("extent_handoff") == delayed && edge.at("profile_called_prefix") == end.at("prefix"),
          rows.dump());
  const auto& proof = manifest.at("profile_called_prefixes").at(edge.at("profile_called_prefix").get<string>());
  const auto& calls = manifest.at("loaded_profile_call_handoffs").at("arm64+bti");
  const auto& ends = manifest.at("loaded_profile_extent_handoffs").at("arm64+bti");
  Require(proof.at("target_profile") == "arm64+bti" && proof.at("steps") == (sparse ? 5 : 4) &&
          (!sparse || proof.at("fragmented_instructions") == 5) &&
          !proof.at("binding_verified") && proof.at("call_requests")[0].at("resume_offset") == resume &&
          calls.at("entries") == 1 && ends.at("entries") == 1, proof.dump());
  const auto base = Export(tools, name, name + "-base", 3, "arm64");
  Require(!base[0].at("call_summary").at("calls")[0].contains("profile_called_prefix") &&
          !base[1].contains("profile_extent_handoff"), base.dump());
  string primary;
  if (delayed) {
    const auto& original = manifest.at("called_prefixes").at(edge.at("called_prefix").get<string>());
    const auto file = original.at("path").get<string>();
    Require(original.at("instruction_boundaries")[0].at("byte_offset") == 4 &&
            original.at("instruction_boundaries")[0].at("reason") == "requires_bti" &&
            file != proof.at("path").get<string>() && Read(folder + "/" + file) == Read(name + "-base/" + file),
            original.dump());
    primary = "#include \"" + folder + "/" + manifest.at("loaded_call_handoffs").at("path").get<string>() +
              "\"\nusing Primary=LoadedCallHandoffs<Host>;\n";
  }
  Write(name + ".cc", "#include <string_view>\nusing u64=unsigned long long;\nusing u32=unsigned;\n"
      "constexpr u64 caller=" + rows[0].at("va").dump() + "ull, limit=" + rows[1].at("va").dump() +
      "ull, gate=" + (delayed ? "4" : "0") + "ull, link_offset=" + std::to_string(resume) +
      "ull, entry=" + edge.at("target_va").dump() + R"cpp(ull;
struct RegisterState {
  u64 x0=6,x3=91,x30=72,landing=0;
  void branch_target_identification_at(u64 pc,unsigned option){
    if(option!=1 || landing)throw 1;
    landing=pc;
  }
};
struct Host {
  u64 bias,returned=0;
  bool enabled=false,confirmed=false,divert=false;
  unsigned redirects=0,stops=0;
  explicit Host(u64 base):bias(base){}
  void before_instruction(RegisterState& s,u64 pc){
    if(s.x0!=7||s.landing||pc!=bias+entry+gate)throw 4;
    ++stops;
  }
  u64 image_load_bias() const {return bias;}
  bool supports_target_profile(std::string_view p) const {return enabled && p=="arm64+bti";}
  bool confirm_call_handoff(const RegisterState&,u64,u64,bool){return confirmed;}
  bool confirm_extent_handoff(const RegisterState&,u64,u64){return confirmed;}
  struct Reply {bool resumed;u64 destination;};
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(pc!=bias+entry+link_offset-4 || target!=91 || s.x0!=7 || s.x30!=pc+4)throw 2;
    return {true,divert?bias+entry+12:pc+4};
  }
  void redirect(RegisterState&,u64 pc,u64 to){
    if(!divert||pc!=bias+entry+link_offset-4||to!=bias+entry+12)throw 3;
    ++redirects;
  }
  void return_to(RegisterState&,u64 pc){returned=pc;}
};
)cpp" + primary + "#include \"" + folder + "/" + calls.at("path").get<string>() + "\"\n#include \"" +
      folder + "/" + ends.at("path").get<string>() + "\"\nusing Calls=" + calls.at("type").get<string>() +
      "<Host>;\nusing Ends=" + ends.at("type").get<string>() + R"cpp(<Host>;
int main(){
  for(u64 bias:{0ull,0x10000ull}){
    Calls call(bias);
    Ends end(bias);
    RegisterState s;
    auto invoke=[&]{return call.try_call_handoff(s,bias+caller,bias+entry,true);};
    auto resume=[&]{return end.try_handoff(s,bias+limit,bias+entry);};
    call.confirmed=end.confirmed=true;
    if(invoke()||resume()||s.landing||s.x0!=6)return 1;
    call.enabled=end.enabled=true;
    call.confirmed=end.confirmed=false;
    if(invoke()||resume()||s.landing||s.x0!=6)return 2;
    call.confirmed=end.confirmed=true;
    if(call.try_call_handoff(s,bias+caller,bias+entry,false)||end.try_handoff(s,bias+limit,bias+entry+4))return 3;
    if(!invoke()||s.landing!=bias+entry+gate||call.returned!=bias+entry+link_offset)return 4;
    s={};
    if(!resume()||s.landing!=bias+entry+gate||end.returned!=bias+entry+link_offset)return 5;
)cpp" + (delayed ? R"cpp(
    Primary selected(bias);
    selected.confirmed=true;
    s={};
    if(!selected.try_call_handoff(s,bias+caller,bias+entry,true)||selected.stops!=1||s.landing)return 7;
)cpp" : "") + R"cpp(
    if(link_offset!=12){
      call.divert=true;
      call.returned=0;
      s={};
      if(!invoke()||call.returned||call.redirects!=1)return 6;
    }
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({tools.compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void CombinedProfileDestinations(const Tools& tools, bool big, bool broken) {
  using floating_guest::Function;
  const string name = string(big ? "combined-be" : "combined-le") + (broken ? "-broken" : "");
  const auto folder = name + "-out";
  // BTI and CLRBHB are reachable. The skipped PACIASP must not be requested.
  floating_guest::Assemble(name, Function("caller", "b .Ltarget") + Function("limit", "blr x4") +
      ".Ltarget:\nadd x0,x0,#1\n.inst 0xd503245f\nb 1f\n.inst 0xd503233f\n"
      "1: .inst 0xd50322df\n" + (broken ? ".inst 0xffffffff\n" : "add x0,x0,#3\nret\n"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", name + ".o", "-o", name});
  const auto rows = Export(tools, name, folder, 3);
  const auto manifest = Json::parse(Read(folder + "/manifest.json"));
  const auto& edge = rows.at(0).at("call_summary").at("calls").at(0);
  const auto& profiles = manifest.at("profile_called_prefixes");
  const auto& first = profiles.at(edge.at("profile_called_prefix").get<string>());
  Require(edge.at("profile_call_handoff") == "arm64+bti" &&
          rows.at(1).at("profile_extent_handoff").at("target_profile") == "arm64+bti" &&
          first.at("instruction_boundaries").at(0).at("byte_offset") == 16 &&
          first.at("instruction_boundaries").at(0).at("reason") == "requires_clrbhb" &&
          profiles.size() == (broken ? 1 : 2), profiles.dump());
  if (broken) {
    Require(!first.contains("additional_profiles") && !edge.contains("additional_profile_call_handoffs") &&
            !rows.at(1).contains("additional_profile_extent_handoffs"), rows.dump());
    return;
  }
  const string profile = "arm64+bti+clrbhb";
  const auto key = first.at("additional_profiles").at(profile).get<string>();
  const auto& combined = profiles.at(key);
  Require(edge.at("additional_profile_call_handoffs").at(profile) == key &&
          rows.at(1).at("additional_profile_extent_handoffs").at(profile).at("prefix") == key &&
          combined.at("target_profile") == profile && combined.at("path") != first.at("path") &&
          !combined.contains("instruction_boundaries") && !combined.at("binding_verified") &&
          !combined.at("global_dispatch") && combined.at("system_hints") == 1 &&
          combined.at("return_sites") == 1, combined.dump());
  const auto& calls = manifest.at("loaded_profile_call_handoffs").at(profile);
  const auto& ends = manifest.at("loaded_profile_extent_handoffs").at(profile);
  Write(name + ".cc", "#include <string_view>\nusing u64=unsigned long long;\nusing u32=unsigned;\n"
      "constexpr u64 caller=" + rows.at(0).at("va").dump() + "ull, limit=" + rows.at(1).at("va").dump() +
      "ull, entry=" + edge.at("target_va").dump() + R"cpp(ull;
struct RegisterState {
  u64 x0=5,x30=81,landing=0;
  unsigned clears=0;
  void branch_target_identification_at(u64 pc,unsigned kind){
    if(kind!=1||x0!=6||landing||clears)throw 1;
    landing=pc;
  }
  void clear_branch_history(){if(!landing||x0!=6||clears++)throw 2;}
};
struct Host {
  u64 bias,returned=0;
  bool enabled=false;
  explicit Host(u64 base):bias(base){}
  u64 image_load_bias()const{return bias;}
  bool supports_target_profile(std::string_view p)const{
    return p=="arm64+bti"||(enabled&&p=="arm64+bti+clrbhb");
  }
  bool confirm_call_handoff(const RegisterState&,u64,u64,bool){return true;}
  bool confirm_extent_handoff(const RegisterState&,u64,u64){return true;}
  void return_to(RegisterState&,u64 pc){returned=pc;}
};
)cpp" + "#include \"" + folder + "/" + calls.at("path").get<string>() + "\"\n#include \"" +
      folder + "/" + ends.at("path").get<string>() + "\"\nusing Calls=" + calls.at("type").get<string>() +
      "<Host>;\nusing Ends=" + ends.at("type").get<string>() + R"cpp(<Host>;
int main(){
  for(u64 bias:{0ull,0x20000ull}){
    Calls call(bias);
    Ends end(bias);
    RegisterState s;
    auto invoke=[&]{return call.try_call_handoff(s,bias+caller,bias+entry,true);};
    auto resume=[&]{return end.try_handoff(s,bias+limit,bias+entry);};
    if(invoke()||resume()||s.x0!=5||s.landing||s.clears)return 1;
    call.enabled=end.enabled=true;
    if(!invoke()||s.x0!=9||s.landing!=bias+entry+4||s.clears!=1||call.returned!=81)return 2;
    s={};
    if(!resume()||s.x0!=9||s.landing!=bias+entry+4||s.clears!=1||end.returned!=81)return 3;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({tools.compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void CalledRanges(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "direct-ranges-be" : "direct-ranges-le";
  const auto invoke = [](const string& target) {
    return "str x30,[sp,#-16]!\nbl " + target + "\nldr x30,[sp],#16\nret";
  };
  auto link = [&](const string& suffix, const string& program, int status, bool strip = true) {
    const auto path = name + suffix;
    floating_guest::Assemble(path, program, big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", strip ? "-s" : "-Bsymbolic",
                path + ".o", "-o", path});
    return Export(tools, path, path + "-out", status);
  };
  // One backward and two forward calls. Neither padding nor any bytes
  // after a return contribute to the inferred extent.
  const auto rows = link("", ".text\n.Lbefore:\nadd x0,x0,#7\nret\nnop\n" +
      Function("forward", invoke(".Lafter")) + Function("again", invoke(".Lafter")) +
      Function("backward", invoke(".Lbefore")) +
      ".Lafter:\ncbz x0,1f\nsub x0,x0,#2\n1: ret\n.inst 0xffffffff\n", 0);
  Require(rows.size() == 5 && rows[3].at("size") == 8 && rows[4].at("size") == 12, rows.dump());
  for (unsigned i = 0; i < 5; ++i) {
    Require(rows[i].contains("source"), rows[i].dump());
    if (i < 3)
      Require(rows[i].at("call_summary").at("calls").at(0).at("function") == (i == 2 ? 3 : 4),
              rows[i].dump());
    else
      Require(rows[i].at("evidence") == "direct_call" && rows[i].at("symbol") == "", rows[i].dump());
  }
  const auto host = name + "-host";
  Write(host + ".cc", "using u64=unsigned long long;\nstruct RegisterState { u64 x0; };\n" +
      Source(name + "-out", rows[3]) + "\n" + Source(name + "-out", rows[4]) + R"(
int main() {
  const u64 values[]{0,1,2,3,~0ull};
  for (auto input : values) {
    RegisterState a{input}, b{input};
    function_3(a);
    function_4(b);
    if (a.x0 != input + 7 || b.x0 != (input ? input - 2 : 0)) return 1;
  }
}
)");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", host + ".cc", "-o", host + ".o"});
  RunChecked({tools.compiler, host + ".o", "-o", host});
  RunChecked({"./" + host});
  const auto rejected = link("-rejected",
      Function("dead", "ret\nbl .Lunused") + Function("jump", "b .Lunused") +
      Function("indirect", invoke(".Lunknown")) + Function("lost", invoke(".Lmissing")) +
      Function("bad", invoke(".Lbad")) + Function("interior", invoke("dead+4")) +
      ".Lunused:\nret\n.Lmissing:\nb .Lbad\n.Lbad:\n.inst 0xffffffff\n.Lunknown:\nbr x9\n", 3);
  Require(rejected.size() == 6 && rejected[0].contains("source"), rejected.dump());
  for (unsigned i = 1; i < rejected.size(); ++i)
    Require(!rejected[i].contains("source"), rejected[i].dump());
  const auto data = link("-data", Function("request", invoke(".Ldata")) +
      ".Ldata:\n.word 0xd65f03c0\n", 3, false);
  Require(data.size() == 1 && !data[0].contains("source"), data.dump());
  const auto prefixes = link("-prefix", Function("first", invoke(".Lpick")) +
      Function("second", invoke(".Lpick")) + Function("cross", invoke(".Lcross")) +
      Function("cut", invoke(".Lcut")) + Function("outside", invoke(".Loutside")) +
      ".Lpick:\nldr x12,[x1,#8]\ncbnz x12,1f\nret\n1: br x12\n.inst 0xffffffff\n"
      ".Lcross:\nmov x5,x1\n.Lcut:\nbr x5\n.Loutside:\ncbnz x3,2f\nbr x3\n2: .inst 0xffffffff\n", 3);
  const auto folder = name + "-prefix-out";
  const auto catalog = Json::parse(Read(folder + "/manifest.json"));
  Require(prefixes.size() == 5 && catalog.contains("called_prefixes") &&
          catalog.at("called_prefixes").size() == 1, catalog.dump());
  const auto& record = *catalog.at("called_prefixes").begin();
  const auto& transfers = catalog.at("loaded_call_handoffs");
  Require(transfers.at("entries")==2 && transfers.at("destinations")==1 &&
          !transfers.at("binding_verified") && !transfers.at("global_dispatch"), transfers.dump());
  string coordinates;
  for (const auto& row : prefixes) {
    const auto& call = row.at("call_summary").at("calls").at(0);
    Require(!row.contains("source") && !call.contains("function") &&
            call.at("implementation") == "unknown", row.dump());
    if (row.at("symbol") == "first" || row.at("symbol") == "second") {
      Require(call.at("call_handoff") == true, call.dump());
      coordinates += "constexpr u64 " + row.at("symbol").get<string>() + "=" +
          row.at("va").dump() + "ull+" + call.at("byte_offset").dump() + "ull;\n";
      Require(call.at("called_prefix") == catalog.at("called_prefixes").begin().key() &&
              call.at("target_va") == record.at("linked_entry"), call.dump());
    } else Require(!call.contains("called_prefix"), call.dump());
  }
  const auto& jump = record.at("jump_boundaries").at(0);
  Require(record.at("extent_bytes") == 16 && record.at("ordered_memory_steps") == 1 &&
          record.at("global_dispatch") == false && record.at("binding_verified") == false &&
          record.at("address_model") == "rebased" && jump.at("byte_offset") == 12 &&
          jump.at("target_register") == 12 && jump.at("target_nonzero") == true, record.dump());
  const auto fragment = Read(std::filesystem::path(folder) / record.at("path").get<string>());
  const string host_prefix = name + "-prefix-host";
  Write(host_prefix + ".cc", "using u64=unsigned long long;using u32=unsigned;\n" + coordinates +
      "constexpr u64 start=" + record.at("linked_entry").dump() + "ull;\n" + R"cpp(
struct RegisterState {
  u64 x1=40,x12=17,x30=39,value=0;
  unsigned loads=0;
  template<unsigned Bits> u64 load_)cpp" + (big ? "be" : "le") + R"cpp((u64 addr,bool stack,bool tag) {
    static_assert(Bits==64);
    if (++loads!=1 || addr!=48 || stack || !tag) throw 8;
    if (value==2) throw 1;
    return value;
  }
};
struct Env {
  u64 bias;
  unsigned sites=0,jumps=0,returns=0;
  u64 image_load_bias(){return bias;}
  void observe_memory_site(u64 pc,unsigned count){if(++sites!=1 || pc!=start+bias || count!=1) throw 7;}
  void before_jump(RegisterState& s,u64 pc,u64 target){
    if(++jumps!=1 || pc!=start+bias+12 || target!=s.value)throw 6;
  }
  void return_to(RegisterState&,u64 target){if(++returns!=1 || target!=39)throw 5;}
  unsigned checks=0;
  bool confirm_call_handoff(const RegisterState&,u64 pc,u64 dest,bool tail){
    if(tail || dest!=bias+start || (pc!=bias+first && pc!=bias+second))throw 10;
    return ++checks>1;
  }
};
struct Bound : Env {explicit Bound(u64 b):Env{b}{}};
)cpp" + "#include \"" + folder + "/" + transfers.at("path").get<string>() + "\"\n" + R"cpp(
void run(RegisterState& s, Env& env){
)cpp" + fragment + R"cpp(
}
int main(){
  for(unsigned i=0;i<6;++i){
    RegisterState s;
    s.value=i%3;
    Env env{i<3?0ull:0x100000000ull};
    bool fault=false;
    try{run(s,env);}catch(int code){if(code!=1)return 1;fault=true;}
    if(fault!=(s.value==2)||s.loads!=1||env.sites!=1||s.x12!=(fault?17:s.value)||
       env.returns!=(s.value==0)||env.jumps!=(s.value==1))return 2;
    auto b=env.bias;
    LoadedCallHandoffs<Bound> host{b};
    RegisterState r;
    r.value=s.value;
    auto follow=[&](u64 pc,u64 dest,bool tail=false){return host.try_call_handoff(r,b+pc,b+dest,tail);};
    if(follow(first,start+4)||follow(first+4,start)||follow(first,start,true)||host.checks||
       follow(first,start)||host.checks!=1||r.loads||r.x12!=17)return 3;
    bool failed=false;
    try{if(!follow(i%2?first:second,start))return 4;}catch(int code){if(code!=1)return 5;failed=true;}
    if(failed!=fault||host.checks!=2||r.loads!=1||host.sites!=1||r.x12!=s.x12||
       host.returns!=env.returns||host.jumps!=env.jumps)return 6;
  }
  LoadedCallHandoffs<Bound> misaligned{1};
  RegisterState r;
  if(misaligned.try_call_handoff(r,first+1,start+1,false)||misaligned.checks||r.loads)return 7;
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", host_prefix + ".cc", "-o", host_prefix + ".o"});
  RunChecked({tools.compiler, host_prefix + ".o", "-o", host_prefix});
  RunChecked({"./" + host_prefix});
  const auto tail = link("-handoff", Function("delegate", invoke(".Lhandoff")) +
      ".weak external_service\n.Lhandoff:\ntbz w2,#5,1f\nb external_service\n1: ret\n", 3);
  const auto tail_folder = name + "-handoff-out";
  const auto handoffs = Json::parse(Read(tail_folder + "/manifest.json"));
  Require(tail.size() == 1 && !tail[0].contains("source") && handoffs.contains("called_prefixes"),
          handoffs.dump());
  const auto& direct = tail[0].at("call_summary").at("calls").at(0);
  const auto& handoff = handoffs.at("called_prefixes").at(direct.at("called_prefix").get<string>());
  const auto& request = handoff.at("tail_requests").at(0);
  Require(!direct.contains("function") && handoff.at("extent_bytes") == 12 &&
          handoff.at("global_dispatch") == false && handoff.at("return_sites") == 1 &&
          request.at("byte_offset") == 4 && request.at("tail") && !request.contains("function") &&
          request.at("link_symbol").at("name") == "external_service" && request.at("link_symbol").at("weak") &&
          handoffs.at("procedure_prefixes").at("entries").contains(request.at("procedure_prefix").get<string>()),
          handoff.dump());
  const auto fragment_text = Read(tail_folder + "/" + handoff.at("path").get<string>());
  Require(fragment_text.find("+4 tail declared import \"external_service\" (runtime implementation unknown), weak symbol")
              != string::npos, fragment_text);
  const auto tail_host = name + "-tail-host";
  Write(tail_host + ".cc", "using u64=unsigned long long;using u32=unsigned;\n"
      "constexpr u64 entry=" + direct.at("target_va").dump() + "ull, target=" +
      request.at("target_va").dump() + R"cpp(ull;
struct RegisterState {u64 x2=0,x30=17;};
struct Env {
  u64 bias;
  unsigned tails=0,returns=0;
  u64 image_load_bias(){return bias;}
  void tail(RegisterState&,u64 pc,u64 address){
    if(++tails!=1 || pc!=entry+bias+4 || address!=target+bias)throw 2;
  }
  void return_to(RegisterState&,u64 address){if(++returns!=1 || address!=17)throw 3;}
};
void run(RegisterState& s,Env& env){
)cpp" + Read(std::filesystem::path(tail_folder) / handoff.at("path").get<string>()) + R"cpp(
}
int main(){
  for(unsigned i=0;i<4;++i){
    Env env{i<2?0ull:0x100000000ull};
    RegisterState s;
    s.x2=(i&1)*32;
    run(s,env);
    if(env.tails!=(i&1)||env.returns!=(1-(i&1))||s.x30!=17)return 1;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", tail_host + ".cc", "-o", tail_host + ".o"});
  RunChecked({tools.compiler, tail_host + ".o", "-o", tail_host});
  RunChecked({"./" + tail_host});
  const auto split = link("-split", Function("invoke", invoke(".Lsplit")) +
      ".Lsplit:\nb 1f\n.inst 0xffffffff\n1: add x0,x0,#3\nret\n", 0);
  Require(split.size() == 2 && split[1].at("size") == 16 &&
          split[1].at("reachable_instructions") == 3 && split[1].contains("source"), split.dump());
  const auto boundary = link("-boundary", Function("final_call", "bl .Lend") +
      ".Lend:\nmov x0,#42\nret\n", 3);
  Require(boundary.size() == 2 && boundary[0].at("refused") == "fallthrough_outside" &&
          boundary[1].at("evidence") == "direct_call" && boundary[1].contains("source"), boundary.dump());
  const auto variant = link("-variant", Function("caller", invoke("special")) +
      ".hidden special\n.variant_pcs special\nspecial:\nret\n", 3, false);
  Require(variant.size() == 1 && !variant[0].contains("source"), variant.dump());
  const auto chain = link("-chain", Function("outer", invoke(".Lmiddle")) +
      ".Lleaf:\nadd x0,x0,#9\nret\n.Lmiddle:\n" + invoke(".Lnext") +
      "\n.Lnext:\n" + invoke(".Lleaf") + "\n", 0);
  Require(chain.size() == 4 && chain[0].at("symbol") == "outer", chain.dump());
  for (unsigned i = 0; i < chain.size(); ++i) {
    const auto& row = chain[i];
    Require(row.contains("source") && (i == 0 || row.at("evidence") == "direct_call"), row.dump());
    if (i < 3)
      Require(row.at("call_summary").at("calls").at(0).at("function") == i + 1, row.dump());
  }
  // A failed parent's other child must not become an independent root.
  // A cycle of ordinary calls cannot keep itself alive after withdrawal.
  const string orphan =
      ".Lparent:\nbl .Lcycle\nbl .Lbroken\nbl .Lshared\nret\n"
      ".Lcycle:\nbl .Lpeer\nret\n.Lpeer:\nbl .Lcycle\nret\n"
      ".Lbroken:\n.inst 0xffffffff\n.Lshared:\nadd x0,x0,#6\nret\n";
  const auto withdrawn = link("-orphan", Function("root", invoke(".Lparent")) + orphan, 3);
  Require(withdrawn.size() == 1 && !withdrawn[0].contains("source"), withdrawn.dump());
  const auto kept = link("-shared", Function("root", invoke(".Lparent")) +
      Function("second", invoke(".Lother")) + orphan + ".Lother:\n" + invoke(".Lshared") + "\n", 3);
  Require(kept.size() == 4 && !kept[0].contains("source") && kept[1].contains("source") &&
          kept[2].contains("source") && kept[3].contains("source") && kept[3].at("size") == 8,
          kept.dump());
  // A call into a previously traversed interior cannot split its owner.
  const auto interior = link("-inside", Function("outer", invoke(".Lowner")) +
      ".Lowner:\nbl .Linside\n.Linside:\nret\n", 3);
  Require(interior.size() == 1 && !interior[0].contains("source"), interior.dump());
  const string indirect = "str x30,[sp,#-16]!\nadr x10,.Ltarget\nmov x9,x10\nblr x9\nldr x30,[sp],#16\nret";
  const auto via_register = link("-register", Function("outer", indirect) +
      ".Ltarget:\nadd x0,x0,#4\nret\n", 0);
  Require(via_register.size() == 2 && via_register[1].at("evidence") == "register_call" &&
          via_register[0].at("call_summary").at("calls")[0].at("target_evidence") == "register_dataflow" &&
          via_register[1].contains("source"), via_register.dump());
  const auto computed = [&](const string& tag, const string& body, bool accepted) {
    const auto result = link("-computed-" + tag, Function("outer",
        "str x30,[sp,#-16]!\n" + body + "\nblr x9\nldr x30,[sp],#16\nret") +
        ".Ltarget:\nadd x0,x0,#4\nret\n", accepted ? 0 : 3);
    if (accepted) {
      Require(result.size() == 2 && result[1].at("evidence") == "register_call" &&
              result[0].contains("source") && result[1].contains("source"), tag + result.dump());
    } else {
      Require(result.size() == 1 && result[0].at("refused") == "unproven_register_target",
              tag + result.dump());
    }
  };
  computed("scaled", "adr x9,.Ltarget-8\nmov x10,#2\nadd x9,x9,x10,lsl #2", true);
  computed("neutral-xor", "adr x9,.Ltarget\nmov x10,#1\neor x9,x9,x10,lsr #1", true);
  computed("neutral-right", "adr x10,.Ltarget\nmov x9,#-1\nand x9,x9,x10", true);
  computed("neutral-invert", "adr x9,.Ltarget\nmov x10,#-2\norn x9,x9,x10,asr #1", true);
  computed("neutral-shift", "adr x9,.Ltarget\nmov x10,#64\nror x9,x9,x10", true);
  computed("neutral-divide", "adr x9,.Ltarget\nmov x10,#1\nsdiv x9,x9,x10", true);
  computed("neutral-extract", "adr x9,.Ltarget\nextr x9,x1,x9,#0", true);
  computed("neutral-local", "adr x10,1f\nmov x9,#0\neor x9,x9,x10\nbr x9\n1: adr x9,.Ltarget", true);
  computed("altered-mask", "adr x9,.Ltarget\nmov x10,#-1\nand x9,x9,x10,lsr #1", false);
  computed("shifted-address", "adr x10,.Ltarget\nmov x9,#0\norr x9,x9,x10,lsl #1", false);
  computed("truncated-address", "adr x9,.Ltarget\nmov w10,#1\nudiv w9,w9,w10", false);
  computed("unknown-divisor", "adr x9,.Ltarget\nudiv x9,x9,x0", false);
  computed("revoked-neutral", "mov x10,#0\n1: adr x9,.Ltarget\neor x9,x9,x10\n"
                              "mov x10,#4\ncbnz x0,1b", false);
  computed("select-increment", "cmp x0,#1\nmov x10,#1\ncsinc x10,x10,xzr,eq\n"
                               "adr x9,.Ltarget-4\nadd x9,x9,x10,lsl #2", true);
  computed("select-invert", "cmp x0,#1\nmov x10,#-1\ncsinv w10,w10,wzr,ne\n"
                            "adr x9,.Ltarget+4\nadd x9,x9,w10,sxtw #2", true);
  computed("select-negate", "cmp x0,#1\nmov x10,#4\nmov x11,#-4\ncsneg x10,x10,x11,ne\n"
                            "adr x9,.Ltarget-4\nadd x9,x9,x10", true);
  computed("select-always", "cmp x0,#1\nadr x9,.Ltarget\ncsel x9,x9,x1,al", true);
  computed("edge-merge", "adr x10,.Ltarget\ncmp x0,#1\nb.eq 1f\ncsel x9,x10,x0,ne\n"
                         "b 2f\n1: csel x9,x0,x10,ne\n2:", true);
  computed("edge-bypass", "adr x10,.Ltarget\ncmp x0,#1\nb.eq 1f\nb 2f\n1: nop\n"
                          "2: csel x9,x10,x0,ne", false);
  computed("select-proved", "cmp x0,x0\nadr x9,.Ltarget\ncsel x9,x9,x1,eq", true);
  computed("shifted-local", "mov w11,#7\ncmp w11,w0,lsr #29\nadr x9,1f\ncsel x9,x9,x1,cs\n"
                            "br x9\n1: adr x9,.Ltarget", true);
  computed("shifted-ambiguous", "mov w11,#6\ncmp w11,w0,lsr #29\nadr x9,1f\ncsel x9,x9,x1,cs\n"
                                "br x9\n1: adr x9,.Ltarget", false);
  computed("extended-signed", "mov x11,#-128\ncmp x11,w0,sxtb\nadr x9,.Ltarget\ncsel x9,x9,x1,le", true);
  computed("extended-unsigned", "mov x11,#128\ncmp x11,w0,uxtb\nadr x9,.Ltarget\ncsel x9,x9,x1,le", false);
  computed("select-inactive", "tst x0,x1\nadr x9,.Ltarget-1\ncsinc x9,x2,x9,vs", true);
  computed("select-biased", "adr x9,.Ltarget\ncmp x9,#0\ncsel x9,x9,x1,ne", false);
  const string pair = "adr x10,.Ltarget\nadr x11,.Ltarget+4\n";
  computed("relative-negative", pair + "cmp x10,x11\ncsel x9,x10,x1,mi", true);
  computed("relative-word", pair + "cmp w11,w10\ncsel x9,x10,x1,ne", true);
  computed("relative-equal", pair + "sub x11,x11,#4\ncmp x10,x11\ncsel x9,x10,x1,eq", true);
  computed("relative-conditional", pair + "cmp x1,#0\nccmp x10,x11,#8,eq\ncsel x9,x10,x1,mi", true);
  computed("relative-fallback", pair + "cmp x1,#0\nccmp x10,x11,#0,eq\ncsel x9,x10,x1,mi", false);
  computed("relative-borrow", pair + "cmp x1,x2\nsbcs xzr,x11,x10\ncsel x9,x10,x1,ne", true);
  computed("relative-carry", pair + "cmp x11,x10\ncsel x9,x10,x1,cs", false);
  computed("relative-overflow", pair + "cmp x11,x10\ncsel x9,x10,x1,vc", false);
  computed("relative-scaled", pair + "cmp x10,x11,lsl #1\ncsel x9,x10,x1,mi", false);
  computed("relative-revoke", pair + "1: cmp x10,x11\ncsel x9,x10,x1,mi\nmov x11,x10\ncbnz x2,1b", false);
  computed("select-flags-revoke", "adr x10,.Ltarget\ncmp x0,x0\n1: csel x9,x10,x1,eq\n"
                                   "cmp x0,x1\ncbnz x2,1b", false);
  computed("select-mixed", "cmp x0,#1\nadr x9,.Ltarget\ncsel x9,x9,xzr,eq", false);
  computed("select-raw", "cmp x0,#1\nmov x9,#1\ncsinc x9,x9,xzr,eq", false);
  computed("select-narrow", "cmp x0,#1\nadr x9,.Ltarget\ncsel w9,w9,w9,eq", false);
  computed("select-conflict", "cmp x0,#1\nmov x10,#2\ncsinc x10,x10,xzr,eq\n"
                              "adr x9,.Ltarget-8\nadd x9,x9,x10,lsl #2", false);
  computed("select-revoke", "mov x10,#1\n1: cmp x0,#1\ncsinc x11,x10,xzr,eq\n"
                            "adr x9,.Ltarget-4\nadd x9,x9,x11,lsl #2\nmov x10,#2\ncbnz x0,1b", false);
  computed("reverse", "adr x9,.Ltarget+4\nmov x10,#-4\nadd x9,x10,x9", true);
  computed("joined", "mov x10,#8\ncbz x0,1f\nmov x10,#4\nlsl x10,x10,#1\n"
                     "1: adr x9,.Ltarget+8\nsub x9,x9,x10", true);
  computed("difference", "adr x9,.Ltarget+8\nadr x10,.Ltarget\nsub x11,x9,x10\nsub x9,x9,x11", true);
  computed("product-offset", "adr x9,.Ltarget+12\nmov x10,#3\nmov x11,#4\nmsub x9,x10,x11,x9", true);
  computed("product-signed", "adr x9,.Ltarget+8\nmov w10,#-2\nmov w11,#4\nsmaddl x9,w10,w11,x9", true);
  computed("product-unit", "adr x10,.Ltarget-4\nmov x9,#1\nmov x11,#4\nmadd x9,x9,x10,x11", true);
  computed("product-negative", "adr x10,.Ltarget\nmov x9,#-1\nmsub x9,x10,x9,xzr", true);
  computed("product-cancel", "adr x9,.Ltarget-4\nadr x10,.Ltarget\nmov x11,#1\n"
                            "msub x10,x9,x11,x10\nadd x9,x9,x10", true);
  computed("product-local", "adr x9,1f-4\nmov x10,#2\nmadd x9,x10,x10,x9\nbr x9\n1: adr x9,.Ltarget", true);
  computed("product-dead", "adr x9,.Ltarget\nmov x10,#0x100000000\numaddl x9,w0,w10,x9", true);
  computed("product-local-dead", "adr x9,1f\nmov x10,#0\nmsub x9,x10,x0,x9\nbr x9\n1: adr x9,.Ltarget", true);
  computed("product-live", "adr x9,.Ltarget\nmov x10,#0x100000000\nmadd x9,x0,x10,x9", false);
  computed("product-unknown-sum", "adr x9,.Ltarget\nmov x10,#0\nmadd x9,x9,x10,x0", false);
  computed("product-revoke", "mov x10,#1\n1: adr x9,.Ltarget\nmul x9,x9,x10\nmov x10,#2\ncbnz x0,1b", false);
  computed("product-index", "adr x9,.Ltarget\nmadd x9,x0,x1,x9", false);
  computed("product-truncated", "adr x9,.Ltarget\nmov x10,#1\numull x9,w9,w10", false);
  computed("product-word", "adr x9,.Ltarget\nmov x10,#1\nmul w9,w9,w10", false);
  computed("product-square", "adr x9,.Ltarget\nmul x9,x9,x9", false);
  computed("product-doubled", "adr x9,.Ltarget\nmov x10,#1\nmadd x9,x9,x10,x9", false);
  computed("product-raw", "adr x9,.Ltarget\nmov x10,#1\nmsub x9,x9,x10,x9", false);
  computed("cancel", "sub x10,x0,x0\nadr x9,.Ltarget\nadd x9,x9,x10", true);
  computed("cancel-flags", "subs x10,x0,x0\nadr x9,.Ltarget\nadd x9,x9,x10", true);
  computed("complement", "eon w10,w1,w1\nadr x9,.Ltarget+1\nadd x9,x9,w10,sxtw", true);
  computed("cancel-base", "adr x10,.Ltarget\neor x11,x10,x10\nadd x9,x10,x11", true);
  computed("masked", "mov x10,#1\nand x10,x0,x10,lsr #1\nadr x9,.Ltarget\nadd x9,x9,x10", true);
  computed("zero-product", "mov x10,#4\nmov x9,#0\nmadd x10,x0,x9,x10\nadr x9,.Ltarget-4\nadd x9,x9,x10", true);
  computed("narrow-product", "mov x10,#0x100000000\numull x11,w10,w1\nadr x9,.Ltarget\nadd x9,x9,x11", true);
  computed("divide-zero", "mov x10,#0\nudiv x10,x0,x10\nadr x9,.Ltarget\nadd x9,x9,x10", true);
  computed("cancel-shift", "sub x10,x0,x0,lsl #1\nadr x9,.Ltarget\nadd x9,x9,x10", false);
  computed("cancel-extend", "sub x10,x0,w0,sxtw\nadr x9,.Ltarget\nadd x9,x9,x10", false);
  computed("live-mask", "mov x10,#2\nand x10,x0,x10,lsr #1\nadr x9,.Ltarget\nadd x9,x9,x10", false);
  computed("live-sum", "mov x10,#0\nmadd x10,x0,x10,x1\nadr x9,.Ltarget\nadd x9,x9,x10", false);
  computed("wide-product", "mov x10,#0x100000000\nmul x11,x10,x1\nadr x9,.Ltarget\nadd x9,x9,x11", false);
  computed("lost-zero", "mov x10,#0\n1: mul x11,x10,x1\nadr x9,.Ltarget\nadd x9,x9,x11\n"
                        "mov x10,#1\ncbnz x2,1b", false);
  computed("jump", "adr x9,1f-4\nmov x10,#4\nadd x9,x9,x10\nbr x9\n1: adr x9,.Ltarget", true);
  computed("raw", "mov x9,#4", false);
  computed("two-bases", "adr x9,.Ltarget\nadr x10,.Ltarget\nadd x9,x9,x10", false);
  computed("negative-base", "adr x9,.Ltarget\nmov x10,#4\nsub x9,x10,x9", false);
  computed("unknown-index", "adr x9,.Ltarget\nadd x9,x9,x0", false);
  computed("only-difference", "adr x9,.Ltarget+4\nadr x10,.Ltarget\nsub x9,x9,x10", false);
  computed("truncated", "adr x9,.Ltarget\nmov x10,#0\nadd x9,x10,w9,uxtw", false);
  computed("scaled-base", "adr x9,.Ltarget\nmov x10,#0\nadd x9,x10,x9,lsl #1", false);
  computed("backedge", "mov x10,#4\n1: adr x9,.Ltarget-4\nadd x9,x9,x10\nmov x10,#8\ncbnz x0,1b", false);
  const auto both = link("-both", Function("outer", indirect) + Function("peer", invoke(".Ltarget")) +
      ".Ltarget:\nret\n", 0);
  Require(both.size() == 3 && both[2].at("evidence") == "direct_call", both.dump());
  const auto replay = [&](const string& suffix, const string& middle) {
    const auto derived = link(suffix, Function("outer", invoke(".Lmiddle")) +
        ".Lmiddle:\n" + middle + "\n.Ltarget:\nadd x0,x0,#1\nret\n", 0);
    Require(derived.size() == 3 && derived[1].at("evidence") == "direct_call" &&
            derived[2].at("evidence") == "register_call", derived.dump());
    const string order = big ? "be" : "le";
    const auto nested = name + suffix + "-nested-host";
    string program = R"(#include <cstdlib>
using u32=unsigned;
using u64=unsigned long long;
struct RegisterState {
  u64 x0=123,x9=0,x10=0,x30=42,sp=32,base=0,slots[2]{};
  bool n=false,z=false,c=false,v=false;
  u64 function_address(unsigned id) const {
    constexpr u64 entries[]={)" + derived[0].at("va").dump() + "ull," +
      derived[1].at("va").dump() + "ull," + derived[2].at("va").dump() + R"(ull};
    if(id>=3)std::abort();
    return base+entries[id];
  }
  template<unsigned bits> void store_)" + order + R"((u64 at,u64 value,bool stack,bool tag){
    if(bits!=64 || at>=32 || at%16 || !stack || !tag)std::abort();
    slots[at/16]=value;
  }
  template<unsigned bits> u64 load_)" + order + R"((u64 at,bool stack,bool tag){
    if(bits!=64 || at>=32 || at%16 || !stack || !tag)std::abort();
    return slots[at/16];
  }
};
void sub_flags(RegisterState& s,u64 a,u64 b) {
  const u64 value=a-b;
  s.n=value>>63;
  s.z=value==0;
  s.c=a>=b;
  s.v=((a^b)&(a^value))>>63;
}
)";
    for (unsigned i = 3; i--;) program += Source(name + suffix + "-out", derived[i]) + "\n";
    Write(nested + ".cc", program + R"(
int main(){
  const u64 biases[]{0x200000,0x180000000};
  const u64 inputs[]{123,0x200000,0x180000000};
  for(auto bias:biases)for(u64 input:inputs){
    RegisterState s;
    s.x0=input;
    s.base=bias;
    function_0(s);
    if(s.x0!=input+1 || s.sp!=32 || s.x30!=42 || s.x9!=s.function_address(2) ||
       s.x10!=s.x9 || s.slots[0]!=s.function_address(0)+8 || s.slots[1]!=42)return 1;
  }
}
)");
    RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", nested + ".cc", "-o", nested + ".o"});
    RunChecked({tools.compiler, nested + ".o", "-o", nested});
    RunChecked({"./" + nested});
  };
  replay("-derived", indirect);
  replay("-product", "str x30,[sp,#-16]!\nadr x9,.Ltarget-16\nmov x10,#4\n"
                     "umaddl x9,w10,w10,x9\nmov x10,x9\nblr x9\nldr x30,[sp],#16\nret");
  replay("-absorbed", "str x30,[sp,#-16]!\nmov x10,#4\nmov x9,#0\nmadd x10,x0,x9,x10\n"
                      "adr x9,.Ltarget-4\nadd x9,x9,x10\nmov x10,x9\nblr x9\nldr x30,[sp],#16\nret");
  replay("-edge", "str x30,[sp,#-16]!\nadr x10,.Ltarget\ncmp x0,#512,lsl #12\n"
                  "b.eq 1f\ncsel x9,x10,x0,ne\nb 2f\n1: csel x9,x0,x10,ne\n"
                  "2: blr x9\nldr x30,[sp],#16\nret");
  replay("-flags", "str x30,[sp,#-16]!\ncmp x0,x0\nadr x10,.Ltarget-1\ncsinc x9,x0,x10,ne\n"
                   "mov x10,x9\nblr x9\nldr x30,[sp],#16\nret");
  replay("-selected", "str x30,[sp,#-16]!\ncmp x0,#512,lsl #12\nmov x9,#1\ncsinc x9,x9,xzr,eq\n"
                      "adr x10,.Ltarget-4\nadd x9,x10,x9,lsl #2\nmov x10,x9\nblr x9\nldr x30,[sp],#16\nret");
  replay("-extended", "str x30,[sp,#-16]!\nadr x10,.Ltarget+8\nmov w9,#255\n"
                      "add x9,x10,w9,sxtb #3\nmov x10,x9\nblr x9\nldr x30,[sp],#16\nret");
  const auto ambiguous = link("-diverge",
      Function("outer", "adr x9,.Lone\ncbz x0,1f\nadr x9,.Ltwo\n1: blr x9\nret") +
      ".Lone:\nret\n.Ltwo:\nret\n", 3);
  Require(ambiguous.size() == 1 && !ambiguous[0].contains("source"), ambiguous.dump());
  const auto partial = link("-partial",
      Function("outer", "adr x9,.Lone\nblr x9\nblr x9\nret") + ".Lone:\nret\n", 3);
  Require(partial.size() == 1 && !partial[0].contains("source"), partial.dump());
  const auto surviving = link("-survivor", Function("root", invoke(".Lparent")) +
      Function("second", invoke(".Lsecond")) + ".Lparent:\nbl .Ltarget\nbl .Lbad\nret\n.Lbad:\n"
      ".inst 0xffffffff\n.Lsecond:\n" + indirect + "\n.Ltarget:\nret\n", 3);
  Require(surviving.size() == 4 && !surviving[0].contains("source") && surviving[1].contains("source") &&
          surviving[3].at("evidence") == "register_call", surviving.dump());
  if (big) return;
  for (unsigned count : {200u, 201u, 402u, 804u}) {
    string nested = Function("outer", invoke(".Ln0"));
    for (unsigned i = 0; i < count; ++i)
      nested += ".Ln" + std::to_string(i) + ":\n" +
                (i + 1 == count ? "ret" : invoke(".Ln" + std::to_string(i + 1))) + "\n";
    const auto deep = link("-deep-" + std::to_string(count), nested, 0);
    Require(deep.size() == count + 1, "lost nested call");
    for (unsigned i = 0; i < count; ++i)
      Require(deep[i].at("call_summary").at("calls").at(0).at("function") == i + 1 &&
              deep[i + 1].contains("source"), deep[i].dump());
    string calls, bodies;
    for (unsigned i = 0; i < count; ++i) {
      const auto id = std::to_string(i);
      calls += "bl .Lok" + id + "\nbl .Lbad" + id + "\n";
      bodies += ".Lok" + id + ":\nret\n.Lbad" + id + ":\n";
      bodies += i + 1 == count ? ".inst 0xffffffff\n" : "b .Lbad" + std::to_string(i + 1) + "\n";
    }
    const auto group = link("-batch-" + std::to_string(count), Function("root", calls + "ret") + bodies, 3);
    Require(group.size() == count + 1 && !group[0].contains("source"), "wrong candidate count");
    for (unsigned i = 1; i <= count; ++i)
      Require(group[i].at("size") == 4 && group[i].at("evidence") == "direct_call" &&
              group[i].contains("source") && group[i].at("va") ==
                  group[1].at("va").get<uint64_t>() + (i - 1) * 8, group[i].dump());
  }
}

void DynamicHooks(const Tools& tools, bool big) {
  LifecycleArrays(tools, big);
  IndirectResolvers(tools, big);
  const string name = big ? "hooks-be" : "hooks-le";
  floating_guest::Assemble(name,
      ".text\n.global setup,finish\n.hidden setup,finish\n"
      "setup:\nadd x0,x0,#2\nb worker\n.inst 0xffffffff\n"
      "finish:\nsub x0,x0,#7\nret\n.inst 0xffffffff\n"
      ".protected worker\n" + floating_guest::Function("worker", "add x0,x0,#5\nret"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", "-soname", "hooks",
              "-init", "setup", "-fini", "finish", name + ".o", "-o", name});
  const Image original{Read(name), big};
  const auto tags = original.TagValues(true);
  const auto start = original.Get(tags.at(DT_INIT)), end = original.Get(tags.at(DT_FINI));
  const auto rows = Export(tools, name, name + "-out", 0);
  Require(rows.size() == 3 && rows[0].at("symbol") == "worker", rows.dump());
  for (const auto& row : rows) {
    if (row.at("symbol") == "worker") continue;
    const bool init = row.at("va") == start;
    Require((init || row.at("va") == end) && row.at("symbol") == "" && row.at("size") == 8 &&
            row.at("evidence") == "dynamic_control_flow" && row.contains("source") &&
            row.at("dynamic_entry") == (init ? "init" : "fini"), row.dump());
    if (init) Require(row.at("call_summary").at("calls").at(0).at("function") == 0, row.dump());
  }
  auto change = [&](const string& suffix, uint64_t at, uint64_t value) {
    auto image = original;
    image.Set(at, value);
    Write(name + suffix, image.bytes);
    return Export(tools, name + suffix, name + suffix + "-out", 0);
  };
  const auto shared = change("-same", tags.at(DT_INIT), end);
  Require(shared.size() == 2 && shared[1].at("dynamic_entry") == "init_fini", shared.dump());
  const auto worker = rows[0].at("va").get<uint64_t>();
  // The caller has a bounded continuation even when the linked callee
  // has no function declaration. Do not assign that callee an extent.
  const auto open = name + "-open";
  floating_guest::Assemble(open, ".section .init,\"ax\",%progbits\n"
      ".global setup\n.hidden setup\nsetup:\nstr x30,[sp,#-16]!\nbl .Lhelper\n"
      "ldr x30,[sp],#16\nret\n.text\n.Lhelper:\nadd x0,x0,#1\nret\n" +
      floating_guest::Function("anchor", "ret"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s",
              "-init", "setup", open + ".o", "-o", open});
  const auto partial = Export(tools, open, open + "-out", 3);
  Require(partial.size() == 2 && partial[0].at("symbol") == "anchor" &&
          partial[1].at("dynamic_entry") == "init" && partial[1].at("size") == 16 &&
          partial[1].at("refused") == "unresolved_call_target" && !partial[1].contains("source") &&
          !partial[1].at("reading").at("executable").get<bool>() &&
          !partial[1].at("call_summary").at("calls").at(0).contains("function"), partial.dump());
  const Image request{Read(open), big};
  const auto call = request.Get(request.TagValues(true).at(DT_INIT)) + 4;
  const auto site = request.Offset(call);
  const auto data = request.Get(request.Segment(PT_DYNAMIC) + 16);
  Require((data - call) % 4 == 0 && (data - call) / 4 < (1u << 25), open);
  // A64 instructions are little endian even in the big-endian ELF.
  Image words{request.bytes, false};
  const auto instruction = words.Get(site, 4);
  Require((instruction >> 26) == 0x25, open);
  for (auto [suffix, replacement] : {
           std::pair{"-data-call", 0x94000000ull | ((data - call) / 4)},
           {"-unbound-tail", instruction & 0x7fffffffull}}) {
    const auto path = open + suffix;
    words.Set(site, replacement, 4);
    Write(path, words.bytes);
    const auto rejected = Export(tools, path, path + "-out", 0);
    Require(rejected.size() == 1 && rejected[0].at("symbol") == "anchor", rejected.dump());
  }
  const auto owned = change("-owned", tags.at(DT_INIT), worker);
  Require(owned.size() == 2 && owned[0].at("dynamic_entry") == "init" &&
          owned[0].at("symbol") == "worker", owned.dump());
  for (auto [suffix, at, value] : {
           std::tuple{"-interior", tags.at(DT_INIT), worker + 4},
           {"-unaligned", tags.at(DT_INIT), start + 1},
           {"-data", tags.at(DT_INIT), original.Get(original.Segment(PT_DYNAMIC) + 16)},
           {"-duplicate", tags.at(DT_SONAME) - 8, uint64_t{DT_INIT}}}) {
    const auto result = change(suffix, at, value);
    Require(result.size() == 2 && !result[0].contains("dynamic_entry") &&
            result[1].at("dynamic_entry") == "fini", result.dump());
  }
}

void UnsizedProcedures(const Tools& tools, bool big) {
  DynamicHooks(tools, big);
  const string name = big ? "unsized-be" : "unsized-le";
  const auto entry = [](const string& symbol, const string& body) {
    return ".text\n.global " + symbol + "\n.type " + symbol + ",%function\n" + symbol + ":\n" + body + "\n";
  };
  const auto profile = name + "-profile";
  floating_guest::Assemble(profile, entry("scratch", "b 1f\n.inst 0xffffffff\n1: add x18,x0,#7\nmov x0,x18\nret"),
                           big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", profile + ".o", "-o", profile});
  const auto folder = profile + "-out";
  const auto leaves = Export(tools, profile, folder, 3);
  Require(leaves.size() == 1, leaves.dump());
  const auto& scratch = leaves.at(0);
  const auto& verification = scratch.at("semantic_verification");
  Require(scratch.at("refused") == "platform_register_modified" && !scratch.contains("source") &&
          scratch.at("reachable_instructions") == 4 && !verification.at("strict").get<bool>() &&
          verification.contains("profile_leaf"), scratch.dump());
  const auto& proof = verification.at("profile_leaf");
  Require(proof.at("target_profile") == "arm64+x18-scratch" &&
          proof.at("requires_caller_saved_platform_register") == 18 &&
          !proof.at("global_dispatch").get<bool>(), proof.dump());
  Write(profile + ".cc", "using u64=unsigned long long;\nstruct RegisterState { u64 x0,x18; };\n" +
      Read(std::filesystem::path(folder) / proof.at("path").get<string>()) + R"(
int main() {
  const u64 inputs[] = {0, 4, 1ull << 63, ~0ull};
  for (auto input : inputs) {
    RegisterState s{input, 0};
    function_0(s);
    if (s.x0 != input + 7 || s.x18 != s.x0) return 1;
  }
}
)");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", profile + ".cc", "-o", profile + "-host.o"});
  RunChecked({tools.compiler, profile + "-host.o", "-o", profile + "-host"});
  RunChecked({"./" + profile + "-host"});
  const auto caller = floating_guest::Function("caller", "bl leaf\nb scattered");
  const auto leaf = entry("leaf", "add x0,x0,#7\nret\n.inst 0") +
                    ".weak synonym\n.set synonym,leaf\n";
  const auto scattered = entry("scattered", "b 1f\n.inst 0\n1: sub x0,x0,#5\nret");
  const auto rejected = entry("no_exit", "nop") + entry("bad_encoding", ".inst 0xffffffff") +
                        entry("variant", ".variant_pcs variant\nret") +
                        entry("data_word", ".word 0xd65f03c0") +
                        entry("fallthrough", "add x0,x0,#1");
  const auto sized = floating_guest::Function("sized", "nop\n" + entry("inside", "ret"));
  const auto clobber = entry("clobber", "b 1f\n.inst 0xffffffff\n.inst 0xffffffff\n1: mov x19,x0\nret");
  floating_guest::Assemble(name, caller + leaf + scattered + rejected + sized + clobber, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "--hash-style=both", "-shared",
              name + ".o", "-o", name});
  auto check = [&](const string& path) {
    const auto rows = Export(tools, path, path + "-out", 3);
    Require(rows.size() == 5 && rows[0].at("symbol") == "caller" &&
            rows[1].at("symbol") == "sized" && rows[1].contains("source") &&
            rows[0].at("refused") == "unresolved_call_target", rows.dump());
    const auto& calls = rows[0].at("call_summary").at("calls");
    const auto& refused = rows[4];
    Require(refused.at("symbol") == "clobber" && refused.at("size") == 20 &&
            refused.at("refused") == "preserved_register_modified" && !refused.contains("source") &&
            refused.at("reachable_instructions") == 3 && refused.contains("reading"), refused.dump());
    const auto text = Read(std::filesystem::path(path + "-out") / refused.at("reading").at("path").get<string>());
    Require(text.find("s.x19") != string::npos && text.find("return_to(") != string::npos, text);
    Require(calls.size() == 2 && rows[2].at("size") == 8 && rows[3].at("size") == 16 &&
            rows[2].at("aliases").size() == 1, rows.dump());
    for (unsigned i = 0; i < 2; ++i) {
      const auto& row = rows[i + 2];
      Require(row.at("evidence") == "symbol_control_flow" && row.contains("source") &&
              row.at("instructions") == (i ? 3 : 2), row.dump());
      const auto& edge = calls[i];
      const auto& definition = edge.at("procedure_definition");
      Require(!edge.contains("function") && edge.at("implementation") == "unknown" &&
              definition.at("name") == (i ? "scattered" : "leaf") &&
              definition.at("image_entry") == row.at("id") && definition.at("definition_va") == row.at("va"),
              edge.dump());
    }
    const auto host = path + "-host";
    Write(host + ".cc", "using u64=unsigned long long;\nstruct RegisterState { u64 x0; };\n" +
        Source(path + "-out", rows[2]) + "\n" + Source(path + "-out", rows[3]) + R"(
int main() {
  const u64 inputs[] = {0, 4, 5, 123, 1ull << 63, ~0ull};
  for (const auto input : inputs) {
    RegisterState a{input}, b{input};
    function_2(a);
    function_3(b);
    if (a.x0 != input + 7 || b.x0 != input - 5) return 1;
  }
}
)");
    RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-c", host + ".cc", "-o", host + ".o"});
    RunChecked({tools.compiler, host + ".o", "-o", host});
    RunChecked({"./" + host});
  };
  check(name);
  // Independently bounded entries can justify each other's transfer
  // destinations. A branch to an interior word cannot supply an entry.
  const auto linked = name + "-dependencies";
  const auto dependencies =
      entry("forwarder", "add x0,x0,#3\nb relay") +
      entry("relay", "b bounded") +
      entry("independent", "ret") +
      entry("invoke", "stp x29,x30,[sp,#-16]!\nbl independent\nldp x29,x30,[sp],#16\nret") +
      entry("public_jump", "b public_entry") +
      entry("lost_parent", "b lost_child") +
      entry("lost_child", "b invalid_root") +
      entry("cycle_head", "bl cycle_tail\nb invalid_root") +
      entry("cycle_tail", "b cycle_head") +
      entry("invalid_root", ".inst 0xffffffff") +
      entry("interior", "b bounded+4") +
      entry("interior_call", "bl bounded+4\nret") +
      entry("unresolved", "br x11") +
      floating_guest::Function("bounded", "add x0,x0,#5\nret") +
      floating_guest::Function("public_entry", "ret") +
      ".protected bounded,independent,relay,lost_child,invalid_root\n";
  floating_guest::Assemble(linked, dependencies, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-Bsymbolic-functions",
              linked + ".o", "-o", linked});
  const auto chain = Export(tools, linked, linked + "-out", 3);
  Require(chain.size() == 7 && chain[0].at("symbol") == "bounded" &&
          chain[1].at("symbol") == "public_entry" && chain[2].at("symbol") == "independent",
          chain.dump());
  for (auto [id, symbol, target, bytes] : {
           std::tuple{3, "forwarder", 4, 8}, {4, "relay", 0, 4}, {5, "invoke", 2, 16}}) {
    const auto& row = chain.at(id);
    Require(row.at("symbol") == symbol && row.at("size") == bytes && row.contains("source") &&
            row.at("evidence") == "symbol_control_flow" &&
            row.at("call_summary").at("calls").at(0).at("function") == target, row.dump());
  }
  Require(chain[6].at("symbol") == "public_jump" && !chain[6].contains("source") &&
          chain[6].at("refused") == "preemptible_call_target", chain[6].dump());
  const auto host = linked + "-host";
  Write(host + ".cc", "using u64=unsigned long long;\nstruct RegisterState { u64 x0; };\n" +
      Source(linked + "-out", chain[0]) + "\n" + Source(linked + "-out", chain[4]) + "\n" +
      Source(linked + "-out", chain[3]) + R"(
int main() {
  const u64 inputs[] = {0, 1, 1ull << 63, ~0ull};
  for (auto input : inputs) {
    RegisterState s{input};
    function_3(s);
    if (s.x0 != input + 8) return 1;
  }
}
)");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-c", host + ".cc", "-o", host + ".o"});
  RunChecked({tools.compiler, host + ".o", "-o", host});
  RunChecked({"./" + host});
  // Independently described unwind ranges still own their original slots.
  const auto framed = floating_guest::Function("frame_owner", ".cfi_startproc\nret\n.cfi_endproc");
  floating_guest::Assemble(name + "-frames", framed + leaf, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "--hash-style=both", "-shared",
              "--eh-frame-hdr", name + "-frames.o", "-o", name + "-frames"});
  const auto valid = Export(tools, name + "-frames", name + "-frames-out", 0);
  Require(valid.size() == 2 && valid[0].at("symbol") == "frame_owner" &&
          valid[1].at("evidence") == "symbol_control_flow", valid.dump());
  Image broken{Read(name + "-frames"), big};
  broken.Set(broken.Get(broken.Segment(PT_GNU_EH_FRAME) + 8), 0, 1);
  Write(name + "-broken", broken.bytes);
  const auto partial = Export(tools, name + "-broken", name + "-broken-out", 0);
  Require(partial.size() == 1 && partial[0].at("symbol") == "frame_owner", partial.dump());

  // The same linked instruction can retain an explicit fixup. Its bytes
  // cannot prove a range until that write is independently discharged.
  floating_guest::Assemble(name + "-fix", floating_guest::Function("fixed", "ret") +
      entry("adjust", "add x0,x0,:lo12:.Lanchor\nret\n.Lanchor:"), big);
  for (bool retain : {false, true}) {
    const auto path = name + (retain ? "-relocs" : "-linked");
    std::vector<string> link{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                             name + "-fix.o", "-o", path};
    if (retain) link.push_back("--emit-relocs");
    RunChecked(link);
    const auto rows = Export(tools, path, path + "-out", 0);
    Require(rows.size() == (retain ? 1 : 2) && rows[0].at("symbol") == "fixed" &&
            (retain || rows[1].at("symbol") == "adjust"), rows.dump());
  }
  if (big) return;
  for (unsigned count : {200u, 201u, 402u, 804u}) {
    const auto path = name + "-group-" + std::to_string(count);
    string code;
    for (unsigned i = 0; i < count; ++i)
      code += entry("leaf_" + std::to_string(i), "ret\n.inst 0xffffffff");
    // A single invalid root withdraws a chain in reverse dependency
    // order without changing any independent declaration.
    for (unsigned i = 0; i < count; ++i)
      code += entry("parent_" + std::to_string(i), "b parent_" + std::to_string(i + 1)) +
              ".protected parent_" + std::to_string(i + 1) + "\n";
    code += entry("parent_" + std::to_string(count), ".inst 0xffffffff");
    floating_guest::Assemble(path, code);
    RunChecked({"aarch64-linux-gnu-ld", "-shared", path + ".o", "-o", path});
    const auto rows = Export(tools, path, path + "-out", 0);
    Require(rows.size() == count, path);
    for (unsigned i = 0; i < count; ++i)
      Require(rows[i].at("symbol") == "leaf_" + std::to_string(i) && rows[i].at("size") == 4 &&
              rows[i].at("evidence") == "symbol_control_flow" && rows[i].contains("source"), rows[i].dump());
  }
}

void ExecuteProcedure(const Tools& tools, const string& directory, const Json& edge, bool big, bool auth) {
  const auto manifest = Json::parse(Read(directory + "/manifest.json"));
  const auto& module = manifest.at("procedure_prefixes");
  const auto name = edge.at("procedure_prefix").get<string>();
  const auto& entry = module.at("entries").at(name);
  const auto& slot = edge.at(edge.contains("link_symbol") ? "link_symbol" : "procedure_definition").at("slot_va");
  Require(module.at("dispatch") == "try_procedure_prefix" &&
          !module.at("binding_verified").get<bool>() && !module.at("global_dispatch").get<bool>() &&
          entry.at("linked_entry") == edge.at("target_va") && entry.at("slot_va") == slot &&
          entry.at("ordered_memory_steps") == 1 && entry.at("target_register") == 17 &&
          entry.at("bias_alignment") == 4096 && entry.at("maximum_bias").get<uint64_t>() <= UINT64_MAX - 7 - slot.get<uint64_t>() &&
          entry.value("pointer_operations", 0) == int(auth) && entry.at("address_model") == "rebased" &&
          entry.at("extent_bytes") == (auth ? 20 : 16) && entry.at("jump_offset") == (auth ? 16 : 12),
          entry.dump());
  const string code = "using u64=unsigned long long;using u32=unsigned;\n"
      "constexpr u64 start=" + edge.at("target_va").dump() + "ull,slot=" + slot.dump() + "ull;\n"
      "constexpr bool auth=" + std::to_string(auth) + ";\n" + R"cpp(
struct RegisterState {
  u64 x16=1,x17=2,x30=3,bias=0,value=0;
  unsigned loads=0,checks=0,mode=0;
  template<unsigned Bits> u64 load_)cpp" + (big ? "be" : "le") + R"cpp((u64 addr,bool stack,bool tag) {
    static_assert(Bits==64);
    if (stack || !tag || ++loads!=1 || addr!=bias+slot || x16!=(addr&~4095ull)) throw 9;
    if(mode==1) throw 1;
    return value;
  }
  u64 pointer_operation_at(u64 pc,u32 word,u64 input,u64 modifier,bool extra,u64 second) {
    if(!auth || ++checks!=1 || pc!=bias+start+12 || word!=0xd503219f || input!=value ||
       modifier!=bias+slot || extra || second) throw 9;
    if(mode==2) throw 2;
    return value+16;
  }
};
struct Env {
  u64 bias;
  unsigned jumps=0,queries=0,sites=0;
  u64 image_load_bias() {if(++queries!=1) throw 9; return bias;}
  void observe_memory_site(u64 pc,unsigned count) {
    if(++sites!=1 || pc!=bias+start+4 || count!=1) throw 9;
  }
  void before_jump(RegisterState& s,u64 pc,u64 target) {
    if(++jumps!=1 || pc!=bias+start+(auth?16:12) || target!=s.x17 ||
       target!=s.value+(auth?16:0) || s.x16!=bias+slot) throw 9;
  }
};
)cpp" + "#include \"" + directory + "/" + module.at("path").get<string>() + "\"\n" + R"cpp(
int main(){
  for(unsigned i=0;i<5;++i) {
    RegisterState s;
    const u64 high=~0xfffull-(start&~4095ull);
    Env env{i==0?1ull:i==1?high:0x100000000ull};
    const u64 pc=i==2?start:i==3?env.bias+start+4:i==4?env.bias-1:env.bias+start;
    if(try_procedure_prefix(s,env,pc) || env.queries!=1 || env.sites || env.jumps ||
       s.loads || s.checks || s.x16!=1 || s.x17!=2 || s.x30!=3)return 6;
  }
  for(unsigned direct=0;direct<2;++direct) for(unsigned i=0;i<4;++i) {
    RegisterState s;
    Env env{0x100000000ull*i};
    s.bias=env.bias; s.value=0x12340+4*i;
    s.mode=i==1?1:(i==2&&auth?2:0);
    try {
      if(direct) )cpp" + name + R"cpp((s,env);
      else if(!try_procedure_prefix(s,env,s.bias+start))return 7;
      if(s.mode || env.jumps!=1 || s.checks!=auth)return 1;
    }catch(int reason){
      if(reason!=int(s.mode) || env.jumps)return 2;
      if(reason==1 && (s.x17!=2 || s.checks || s.x16!=((s.bias+slot)&~4095ull)))return 3;
      if(reason==2 && (s.x17!=s.value || s.x16!=s.bias+slot || s.checks!=1))return 4;
    }
    if(s.x30!=3 || s.loads!=1 || env.sites!=1 || env.queries!=1)return 5;
  }
}
)cpp";
  Write("procedure.cc", code);
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "procedure.cc", "-o", "procedure.o"});
  RunChecked({tools.compiler, "procedure.o", "-o", "procedure"});
  RunChecked({"./procedure"});
}

void PreparedText(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "text-be" : "text-le";
  floating_guest::Assemble(name,
      Function("page_text", "adrp x8,.Ltext\nadd x0,x8,:lo12:.Ltext\nb first_import") +
      Function("direct_text", "adr x0,.Ltext\nb first_import") +
      Function("unicode_page", "adrp x8,.Lunicode\nadd x0,x8,:lo12:.Lunicode\nb first_import") +
      Function("unicode_tail", "adr x0,.Lunicode+10\nb first_import") +
      Function("unicode_middle", "adr x0,.Lunicode+4\nb first_import") +
      Function("unicode_bidi", "adr x0,.Lbidi\nb first_import") +
      Function("mutable_text", "adr x0,.Lmutable\nb first_import") +
      Function("control_byte", "adr x0,.Lcontrol\nb first_import") +
      Function("inline_limit", "adr x0,.Llong+1\nb first_import") +
      Function("over_limit", "adr x0,.Llong\nb first_import") +
      Function("escaped_text", "adr x0,.Lescaped\nb first_import") +
      Function("escaped_long", "adr x0,.Lescaped_long\nb first_import") +
      Function("bad_end", "adr x0,.Lbad\nb first_import") +
      Function("empty_text", "adr x0,.Llong+81\nb first_import") +
      Function("dynamic_text", "adr x8,.Ltext\nadd x0,x8,x9\nb first_import") +
      Function("opaque_text", "adr x3,.Ltext\nblr x9\nblr x10\nret") +
      Function("opaque_page", "adrp x8,.Ltext\nadd x3,x8,:lo12:.Ltext\nblr x9\nret") +
      Function("opaque_stack", "add x3,sp,#24\nsub sp,sp,#32\nblr x9\nadd sp,sp,#32\nret") +
      Function("opaque_copy", "sub x8,sp,#16\nmov x3,x8\nmov x8,x1\nblr x9\nret") +
      Function("opaque_kill", "adr x3,.Ltext\nmov x3,#1\nblr x9\nret") +
      Function("opaque_dynamic", "adr x8,.Ltext\nadd x3,x8,x5\nblr x9\nret") +
      Function("opaque_target", "add x3,sp,#16\nblr x3\nret") +
      ".section .rodata\n.Ltext: .byte 97,34,92,98,0\n.Lcontrol: .byte 97,1,98,0\n"
      ".Llong: .fill 81,1,65\n.byte 0\n"
      ".Lescaped_long: .fill 201,1,66\n.Lescaped: .byte 9,99,13,10,0\n"
      ".Lbad: .fill 201,1,67\n.byte 127,0\n"
      ".Lunicode: .byte 65,194,162,228,184,173,240,159,140,141,90,10,0\n"
      ".Lbidi: .byte 65,226,128,174,66,0\n"
      ".data\n.Lmutable: .asciz \"mutable\"\n", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "--no-relax", name + ".o", "-o", name});
  const auto rows = Export(tools, name, name + "-out", 3);
  Require(rows.size() == 22, rows.dump());
  for (const auto& row : rows) {
    const auto& reading = row.at("reading");
    const auto body = Read(std::filesystem::path(name + "-out") / reading.at("path").get<string>());
    const auto symbol = row.at("symbol").get<string>();
    const auto& call = reading.at("calls").front();
    if (symbol.starts_with("opaque_")) {
      Require(!row.contains("source") && !call.contains("input_origins") &&
              !row.at("call_summary").at("calls").front().contains("pre_transfer_values"), row.dump());
      if (symbol == "opaque_kill" || symbol == "opaque_dynamic" || symbol == "opaque_target") {
        Require(!call.contains("pre_transfer_values"), body);
        continue;
      }
      Require(call.contains("pre_transfer_values") && call.at("pre_transfer_values").size() == 1, body);
      const auto& slot = call.at("pre_transfer_values").front();
      Require(slot.at("register") == 3 && slot.at("definition_bits") == 64 &&
              !slot.contains("callee_base") && body.find("pre-transfer state only: reg[3]:64=") != string::npos, body);
      if (symbol == "opaque_stack" || symbol == "opaque_copy") {
        const bool copy = symbol == "opaque_copy";
        Require(slot.at("expression") == (copy ? "at(+0, s.sp - 16ull)" : "at(+0, s.sp + 24ull)") &&
                slot.at("definition_offset") == (copy ? 4 : 0) &&
                slot.at("stack_displacement") == (copy ? -16 : 24) &&
                slot.contains("stack_pointer_offset") == copy, body);
        continue;
      }
      if (symbol == "opaque_text")
        Require(reading.at("calls").size() == 2 &&
                !reading.at("calls").back().contains("pre_transfer_values"), body);
    }
    const auto& value = call.at("pre_transfer_values").front();
    const bool unicode = row.at("symbol") == "unicode_page";
    const bool tail = row.at("symbol") == "unicode_tail";
    const bool page = symbol == "page_text" || symbol == "opaque_page" || unicode;
    const bool limit = row.at("symbol") == "inline_limit";
    const bool longer = row.at("symbol") == "over_limit";
    const bool multiline = row.at("symbol") == "escaped_long";
    const bool escaped = multiline || row.at("symbol") == "escaped_text";
    const bool observed = page || limit || longer || escaped || tail || symbol == "direct_text" || symbol == "opaque_text";
    Require(row.contains("refused") && !row.contains("source") &&
            !row.at("call_summary").at("calls").front().contains("pre_transfer_values") &&
            value.contains("initial_ascii") == (observed && !unicode) &&
            value.contains("initial_utf8") == unicode &&
            (body.find("initial ASCII") != string::npos) == (observed && !unicode) &&
            (body.find("initial UTF-8") != string::npos) == unicode, value.dump() + body);
    if (!observed) continue;
    const auto& note = value.at(unicode ? "initial_utf8" : "initial_ascii");
    const string expected = unicode ? "A¢中🌍Z\n" : tail ? "Z\n" :
                            escaped ? string(multiline ? 201 : 0, 'B') + "\tc\r\n" :
                            limit || longer ? string(longer ? 81 : 80, 'A') : "a\"\\b";
    Require(note.at("text") == expected && body.find('\r') == string::npos &&
            note.at("requires_bias_multiple_of") == (page ? 4096 : 1) &&
            note.at("linked_va") != 0 && body.find(note.at("text").dump()) != string::npos &&
            value.at("expression").get<string>().find("ASCII") == string::npos, value.dump() + body);
  }
}

void DeclaredRequestValues(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "prepared-be" : "prepared-le";
  const auto computed = [](const string& target) {
    return Function("combine", "eor w3,w8,w9\nmov x8,#1\nbl " + target + "\nbl " + target + "\nret") +
           Function("pair_values", "nop\nldp x5,x1,[x9,#16]\nstr x8,[x9,#24]\nmov x9,x8\nbl " +
                    target + "\nb " + target) +
           Function("pair_replace", "ldp w3,w4,[sp,#8]\nmov w3,#9\nb " + target) +
           Function("pair_partial", "cbz x8,1f\nldp x4,x5,[x9]\n1: b " + target) +
           Function("pair_one", "ldp x10,x2,[x9]\nb " + target) +
           Function("pair_signed", "nop\nldpsw x4,x2,[x9,#8]!\nb " + target) +
           Function("pair_pre", "ldp xzr,x2,[x9,#16]!\nb " + target) +
           Function("pair_post", "ldp xzr,x2,[x9],#16\nb " + target) +
           Function("pair_merge", "ldp x10,x2,[x9]\ncbz x8,1f\nnop\n1: b " + target) +
           Function("pair_conflict", "ldp x10,x2,[x9]\ncbz x8,1f\nldp x10,x2,[x9]\n1: b " + target) +
           Function("scalar_pre", "nop\nldrsw x2,[x9,#12]!\nstr w8,[x9]\nmov x9,x8\nbl " + target + "\nb " + target) +
           Function("scalar_post", "mov x1,x9\nldrb w2,[x1],#5\nb " + target) +
           Function("scalar_stack", "nop\nldr x2,[sp],#16\nb " + target) +
           Function("scalar_index", "nop\nldr x2,[x9,x10]\nmov x10,x8\nb " + target) +
           Function("scalar_partial", "cbz x8,1f\nldr x2,[x9],#8\n1: b " + target) +
           Function("scalar_acquire", "ldar x2,[x9]\nb " + target) +
           Function("prepared_page", "nop\nadrp x9,0\nadd x9,x9,#72\nsub x4,x9,#8\nmov x9,#1\nb " + target) +
           Function("prepared_copy", "nop\nadr x9,.-16\nadd x10,x9,#4\nmov x3,x10\nb " + target) +
           Function("prepared_literal", "mov w9,#-1\nadd w2,w9,#5\nb " + target) +
           Function("prepared_mixed", "adr x9,.+8\ncbz x7,1f\nmov x9,x8\n1: add x3,x9,#4\nb " + target) +
           Function("prepared_index", "adr x9,.+8\nadd x9,x9,x8\nadd x3,x9,#4\nb " + target) +
           Function("prepared_kill", "adr x9,.+8\nbl " + target + "\nadd x3,x9,#4\nb " + target) +
           Function("scale", "add x4,x9,x10,lsl #3\nmov x9,#7\nb " + target) +
           Function("product", "mul x2,x9,x10\nb " + target) +
           Function("carry", "adc x2,x8,x9\nb " + target) +
           Function("bypass", "cbz x8,1f\nmul x2,x9,x10\n1: b " + target);
  };
  floating_guest::Assemble(name,
      Function("request", "mov w3,#43\nbl service\nbl service\nret") +
      Function("replace", "mov x1,#2\nmov x1,x20\nb service") +
      Function("stack", "add x2,sp,#32\nsub sp,sp,#16\nbl service\nret") +
      Function("partial", "cbz x6,1f\nmov x0,#3\n1: bl service\nret") +
      Function("outside", "mov x9,#5\nb service") +
      computed("service") +
      Function("service", "add x0,x0,#5\nret"), big);
  floating_guest::Assemble(name + "-imports",
      Function("single", "mov w0,#37\nbl first_import\nbl second_import\nret") +
      Function("replace", "mov x1,#2\nmov x1,x20\nb second_import") +
      Function("frame", "add x2,sp,#32\nsub sp,sp,#16\nbl first_import\nret") +
      Function("partial", "cbz x6,1f\nmov x0,#3\n1: bl first_import\nret") +
      Function("outside", "mov x9,#5\nb first_import") + computed("first_import"), big);
  enum class Link { kImport, kStub, kEntry };
  for (auto link : {Link::kImport, Link::kStub, Link::kEntry}) {
    const bool imported = link == Link::kImport;
    const bool through_stub = link == Link::kStub;
    const string path = name + (imported ? "-imports" : through_stub ? "-plt" : "-entry");
    std::vector<string> args{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                             (imported ? path : name) + ".o", "-o", path};
    if (link == Link::kEntry) args.push_back("-Bsymbolic-functions");
    RunChecked(args);
    const auto rows = Export(tools, path, path + "-out", 3);
    Require(rows.size() == (imported ? 31 : 32) && (imported || rows.back().contains("scalar_projection")), rows.dump());
    unsigned function_index = 0;
    for (const auto& row : rows) {
      const auto index = function_index++;
      const auto symbol = row.at("symbol").get<string>();
      if (symbol == "service") continue;
      const auto& reading = row.at("reading");
      const auto& sites = reading.at("calls");
      const auto& first = sites.front();
      const auto& edge = row.at("call_summary").at("calls").front();
      Require(edge.contains("procedure_prefix") == (imported || through_stub), edge.dump());
      if (symbol == "single" || (symbol == "request" && through_stub)) {
        const auto& second = row.at("call_summary").at("calls").at(1);
        Require((edge.at("procedure_prefix") == second.at("procedure_prefix")) == through_stub, row.dump());
        ExecuteProcedure(tools, path + "-out", edge, big, false);
        if (imported) ExecuteProcedure(tools, path + "-out", second, big, false);
      }
      Require(row.contains("refused") && !row.contains("source") && !edge.contains("function") &&
              edge.contains("link_symbol") == imported &&
              edge.contains("procedure_definition") == through_stub &&
              edge.at("implementation") == (link == Link::kEntry ? "preemptible" : "unknown") &&
              !edge.contains("pre_transfer_values") && !first.contains("entry_interface") &&
              !first.contains("input_origins"), row.dump());
      const auto body = Read(std::filesystem::path(path + "-out") / reading.at("path").get<string>());
      if (imported || through_stub) {
        const auto& declaration = edge.at(imported ? "link_symbol" : "procedure_definition");
        const auto operand = "image_address(" + edge.at("target_va").dump() +
            "ull)[plt_" + (imported ? "import=" : "definition=") + declaration.at("name").dump() +
            ", slot_va=" + declaration.at("slot_va").dump() + ", jump=reg[17]@+12]";
        Require(body.find(operand) != string::npos, body);
      } else {
        Require(body.find("[plt_") == string::npos, body);
      }
      if (symbol == "prepared_kill") {
        Require(sites.size() == 2 && !first.contains("pre_transfer_values") &&
                sites.back().at("pre_transfer_values").front().at("expression") == "at(+8, s.x9 + 4ull)", body);
        continue;
      }
      if (symbol == "pair_signed") {
        Require(first.contains("pre_transfer_values"), body);
        const auto& inputs = first.at("pre_transfer_values");
        Require(inputs.size() == 2 && inputs[0].at("register") == 2 && inputs[1].at("register") == 4 &&
                inputs[0].at("definition_bits") == 64 && inputs[1].at("definition_bits") == 64 &&
                inputs[0].at("expression") == "at(+4, read_s32(s.x9 + 12ull))" &&
                inputs[1].at("expression") == "at(+4, read_s32(s.x9 + 8ull))", body);
        continue;
      }
      if (symbol == "pair_values" || symbol == "pair_replace" || symbol == "pair_one" ||
          symbol == "pair_pre" || symbol == "pair_post" || symbol == "pair_merge") {
        Require(first.contains("pre_transfer_values"), symbol + ": " + body);
        const auto& inputs = first.at("pre_transfer_values");
        if (symbol == "pair_values") {
          Require(inputs.size() == 2 && inputs[0].at("register") == 1 && inputs[1].at("register") == 5 &&
                  inputs[0].at("expression") == "at(+4, read_u64(s.x9 + 24ull))" &&
                  inputs[1].at("expression") == "at(+4, read_u64(s.x9 + 16ull))" &&
                  sites.size() == 2 && !sites.back().contains("pre_transfer_values"), body);
        } else if (symbol == "pair_replace") {
          Require(inputs.size() == 2 && inputs[0].at("expression") == "9u" &&
                  inputs[1].at("register") == 4 && inputs[1].at("definition_bits") == 32 &&
                  inputs[1].at("expression") == "at(+0, read_u32(s.sp + 12ull))", body);
        } else {
          const auto address = symbol == "pair_pre" ? "at(+0, read_u64(s.x9 + 24ull))" :
                                                      "at(+0, read_u64(s.x9 + 8ull))";
          Require(inputs.size() == 1 && inputs[0].at("register") == 2 &&
                  inputs[0].at("expression") == address, body);
        }
        continue;
      }
      if (symbol == "scalar_pre" || symbol == "scalar_post" || symbol == "scalar_stack" || symbol == "scalar_index") {
        Require(first.contains("pre_transfer_values"), symbol + ": " + body);
        const auto& inputs = first.at("pre_transfer_values");
        const string expression = symbol == "scalar_pre" ? "at(+4, read_s32(s.x9 + 12ull))" :
                                  symbol == "scalar_post" ? "at(+4, read_u8(s.x1))" :
                                  symbol == "scalar_stack" ? "at(+4, read_u64(s.sp))" :
                                  "at(+4, read_u64(abcd::native::AddressArray<1, "
                                  "abcd::native::GuestField<64>>{s.x9}[s.x10]))";
        if (symbol == "scalar_index") {
          const auto load = body.find("GuestField<64>>{s.x9}[s.x10].load_");
          const auto overwrite = body.find("s.x10 = s.x8;");
          Require(load < overwrite && overwrite < body.find(expression) &&
                  body.find(".load_", load) == body.rfind(".load_"), body);
        }
        Require(inputs.size() == 1 && inputs[0].at("register") == 2 &&
                inputs[0].at("definition_bits") == (symbol == "scalar_post" ? 32 : 64) &&
                inputs[0].at("definition_offset") == 4 && inputs[0].at("expression") == expression &&
                body.find(expression) != string::npos, body);
        if (symbol == "scalar_pre")
          Require(sites.size() == 2 && !sites.back().contains("pre_transfer_values"), body);
        continue;
      }
      if (symbol == "scalar_partial" || symbol == "scalar_acquire" ||
          symbol == "partial" || symbol == "outside" || symbol == "bypass" ||
          symbol == "pair_partial" || symbol == "pair_conflict") {
        Require(!first.contains("pre_transfer_values") && body.find("pre-transfer state only") == string::npos, body);
        continue;
      }
      Require(first.contains("pre_transfer_values") && first.at("pre_transfer_values").size() == 1, body);
      const auto& value = first.at("pre_transfer_values").front();
      Require(!value.contains("callee_base") && !value.contains("stack_record"), value.dump());
      if (symbol == "prepared_page" || symbol == "prepared_copy" || symbol == "prepared_literal") {
        const string pc = "(s.function_address(" + std::to_string(index) + ") + 4ull)";
        const string expected = symbol == "prepared_page" ? "(" + pc + " & 18446744073709547520ull) + 64ull" :
                                symbol == "prepared_copy" ? pc + " - 12ull" : "4u";
        Require(!value.contains("evaluation") && value.at("expression") == expected &&
                value.at("definition_offset") == (symbol == "prepared_literal" ? 4 : 12) &&
                value.at("definition_bits") == (symbol == "prepared_literal" ? 32 : 64) &&
                body.find(expected) != string::npos, body);
      } else if (symbol == "prepared_index" || symbol == "prepared_mixed") {
        Require(value.at("expression").get<string>().find("function_address") == string::npos &&
                value.at("definition_offset") == (symbol == "prepared_index" ? 8 : 12), body);
      } else if (symbol == "combine" || symbol == "scale" || symbol == "product") {
        const unsigned reg = symbol == "combine" ? 3 : symbol == "scale" ? 4 : 2;
        const unsigned bits = symbol == "combine" ? 32 : 64;
        const string expression = symbol == "combine" ? "at(+0, u32(u32(s.x8) ^ u32(s.x9)))" :
                                  symbol == "scale" ? "at(+0, s.x9 + (s.x10 << 3))" :
                                                      "at(+0, s.x9 * s.x10)";
        Require(value.at("register") == reg && value.at("definition_bits") == bits &&
                value.at("definition_offset") == 0 && value.at("evaluation") == "definition" &&
                value.at("expression") == expression && body.find(expression) != string::npos, body);
        if (symbol == "combine")
          Require(sites.size() == 2 && !sites.back().contains("pre_transfer_values"), body);
      } else if (symbol == "carry") {
        // Only the captured value is available. Never reconstruct the
        // carry input from the flag state at the transfer.
        Require(value.at("register") == 2 && value.at("expression") == "value1" &&
                !value.contains("evaluation") && body.find("const u64 value1 = s.x8 + s.x9 + s.c;") != string::npos,
                body);
      } else if (symbol == "single") {
        Require(value.at("register") == 0 && value.at("definition_bits") == 32 &&
                value.at("expression") == "37u" && sites.size() == 2 &&
                !sites.back().contains("pre_transfer_values") &&
                body.find("pre-transfer state only: reg[0]:32=37u") != string::npos, body);
      } else if (symbol == "request") {
        Require(value.at("register") == 3 && value.at("definition_bits") == 32 &&
                value.at("expression") == "43u" && sites.size() == 2 &&
                !sites.back().contains("pre_transfer_values") &&
                body.find("pre-transfer state only: reg[3]:32=43u") != string::npos, body);
      } else if (symbol == "replace") {
        Require(edge.at("tail") && value.at("register") == 1 && value.at("definition_offset") == 4 &&
                value.at("expression") == "at(+4, s.x20)", body);
      } else {
        Require(symbol == (imported ? "frame" : "stack") && value.at("register") == 2 && value.at("definition_offset") == 0 &&
                value.at("stack_displacement") == 32 && value.at("expression") == "at(+0, s.sp + 32ull)", body);
      }
    }
  }
}

void StateOnlyLeaves(const Tools& tools, bool big) {
  const string name = big ? "state-only-be" : "state-only-le";
  const auto dir = name + "-out";
  floating_guest::Assemble(name, floating_guest::Function("transfer", "mov x19,x0\nret"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  const auto rows = Export(tools, name, dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const auto& relay = manifest.at("loaded_state_leaf_relay");
  Require(!manifest.contains("loaded_leaf_relay") && !relay.at("includes_strict_leaves") &&
          !relay.contains("procedure_type") && !rows.at(0).contains("source"), manifest.dump());
  Write("state-only.cc", "using u64=unsigned long long;\nconstexpr u64 entry=4096+" +
      rows.at(0).at("va").dump() + R"cpp(ull;
struct RegisterState { u64 x0=42,x19=0,x30=123; };
struct Host {
  unsigned hits=0,misses=0,returns=0;
  u64 image_load_bias() const {return 4096;}
  bool enter_loaded_leaf(RegisterState& s,u64,u64 target,bool tail){
    if(!tail || target!=entry || ++hits!=1 || s.x19)throw 1;
    return true;
  }
  void tail(RegisterState& s,u64,u64 target){
    if(target!=entry+4 || ++misses!=1 || s.x19)throw 2;
  }
  void return_to(RegisterState& s,u64 address){
    if(s.x19!=42 || address!=123 || ++returns!=1)throw 3;
  }
};
)cpp" + "#include \"" + dir + "/" + relay.at("path").get<string>() + "\"\n" + R"cpp(
int main(){
  LoadedStateLeafRelay<Host> env;
  RegisterState s;
  env.tail(s,0,entry+4);
  env.tail(s,0,entry);
  return env.hits!=1 || env.misses!=1 || env.returns!=1;
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "state-only.cc", "-o", "state-only.o"});
  RunChecked({tools.compiler, "state-only.o", "-o", "state-only"});
  RunChecked({"./state-only"});
}

void MixedRelays(const Tools& tools, bool big) {
  using floating_guest::Function;
  for (bool procedures : {false, true}) {
    const string name = string(big ? "mixed-be" : "mixed-le") + (procedures ? "-plt" : "-direct");
    const auto dir = name + "-out";
    floating_guest::Assemble(name, Function("hop", "b .Lservice") +
        Function("service", ".Lservice: add x0,x0,#1\nret") +
        Function("dirty", ".Ldirty: mov x19,x0\nret") +
        Function("forward", procedures ? "b service" : "b .Ldirty"), big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
    const auto rows = Export(tools, name, dir, 3);
    const auto manifest = Json::parse(Read(dir + "/manifest.json"));
    Require(manifest.contains("loaded_mixed_chain"), name);
    const auto& chain = manifest.at("loaded_mixed_chain");
    Require(chain.at("type") == "LoadedMixedChain" && chain.contains("procedure_type") == procedures &&
            !chain.at("binding_verified") && !chain.at("abi_verified"), chain.dump());
    string stub = "0", slot = "0";
    if (procedures) {
      const auto& edge = rows.at(3).at("call_summary").at("calls").at(0);
      stub = edge.at("target_va").dump();
      slot = edge.at("procedure_definition").at("slot_va").dump();
    }
    Write("mixed.cc", "#include <initializer_list>\nusing u64=unsigned long long;\nconstexpr u64 hop=" +
        rows.at(0).at("va").dump() + "ull, service=" + rows.at(1).at("va").dump() +
        "ull, dirty=" + rows.at(2).at("va").dump() + "ull, forward=" + rows.at(3).at("va").dump() +
        "ull, stub=" + stub + "ull, slot=" + slot + R"cpp(ull;
struct RegisterState {
  u64 bias,dest,x0=5,x3=dest,x16=0,x17=0,x19=0,x30=71,reads=0;
  template<unsigned Bits> u64 load_)cpp" + (big ? "be" : "le") + R"cpp((u64 address,bool,bool) {
    if(Bits!=64 || address!=bias+slot || ++reads!=1)throw 1;
    return dest;
  }
};
struct Reply {bool resumed; u64 destination;};
struct Host {
  u64 bias, queries=0, enters=0, misses=0, resumes=0;
  bool decline=false;
  explicit Host(u64 b):bias(b){}
  u64 image_load_bias(){if(++queries!=1)throw 2;return bias;}
  bool enter_loaded_body(RegisterState&,u64 pc,u64 target,bool tail){
    if(tail!=(enters!=0) || (tail && pc!=bias+hop && pc!=bias+forward))throw 3;
    ++enters;
    return !decline || target!=bias+service;
  }
  bool enter_procedure_body(RegisterState& s,u64 pc,u64 entry,u64 branch,u64 target,bool tail){
    if(entry!=bias+stub || branch!=entry+12 || target!=s.dest || s.x17!=target)throw 4;
    return enter_loaded_body(s,pc,target,tail);
  }
  Reply call_with_resume(RegisterState&,u64,u64){throw 5;}
  Reply procedure_call_with_resume(RegisterState&,u64,u64,u64,u64){throw 6;}
  void tail(RegisterState& s,u64 pc,u64 target){
    if(target!=s.dest || (pc!=bias+hop && pc!=bias+forward))throw 7;
    ++misses;
  }
  void procedure_tail(RegisterState& s,u64 pc,u64,u64,u64 target){tail(s,pc,target);}
  Reply resume_loaded_body(RegisterState&,u64 pc,u64 address){
    if(pc!=42 || address!=71 || ++resumes!=1)throw 8;
    return {true,address};
  }
  Reply resume_procedure_body(RegisterState& s,u64 pc,u64 address){return resume_loaded_body(s,pc,address);}
};
#include ")cpp" + dir + "/" + chain.at("path").get<string>() + "\"\nusing Chain=" +
        chain.at(procedures ? "procedure_type" : "type").get<string>() + R"cpp(<Host>;
int main(){
  for(u64 bias:{0ull,0x100000000ull})for(unsigned mode=0;mode<7;++mode){
    if(!stub && mode>=3 && mode!=4)continue;
    RegisterState s{bias,bias+(mode==3?service+4:mode==4?dirty:mode==6?hop:service)};
    Chain host{bias};
    host.decline=mode==2 || mode==5;
    auto result=host.call_with_resume(s,42,bias+(mode==0?service:mode==1 || mode==2?hop:mode==6?stub:forward));
    bool miss=host.decline || mode==3;
    if(result.resumed==miss || host.resumes!=!miss || host.misses!=miss ||
       host.enters!=(mode==0 || mode==3?1:2) || s.reads!=(stub && mode>=3) ||
       s.x0!=(miss || mode==4?5:6) || s.x19!=(mode==4?5:0))return 10+mode;
  }
}
)cpp");
    RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "mixed.cc", "-o", "mixed.o"});
    RunChecked({tools.compiler, "mixed.o", "-o", "mixed"});
    RunChecked({"./mixed"});
  }
}

void BodyRelays(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "relay-bodies-be" : "relay-bodies-le";
  const auto dir = name + "-out";
  floating_guest::Assemble(name, Function("caller", "bl service\nb service") +
      Function("service", ".Lservice: add x0,x0,#1\nblr x3\nadd x0,x0,#2\nret") +
      Function("forward", "b service") + Function("unresolved", "br x3") +
      Function("hop", "b .Lservice"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  const auto rows = Export(tools, name, dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  Require(manifest.contains("loaded_body_relay") && manifest.contains("procedure_body_relay") &&
          !manifest.contains("loaded_leaves") && !manifest.contains("loaded_state_leaves"), name);
  const auto& module = manifest.at("procedure_body_relay");
  Require(module.contains("tail_chain") && module.at("tail_chain").at("type") == "ProcedureBodyChain" &&
          manifest.at("loaded_body_relay").at("tail_chain").at("type") == "LoadedBodyChain", module.dump());
  Require(module.at("lookup") == "loaded_dispatch" && module.at("nested_requests") == "host" &&
          !module.at("binding_verified") && !module.at("global_dispatch") &&
          manifest.at("loaded_body_relay").at("type") == "LoadedBodyRelay", module.dump());
  const auto& edge = rows.at(0).at("call_summary").at("calls").at(0);
  Write("body.cc", "#include <initializer_list>\nusing u64=unsigned long long;\nconstexpr u64 caller=" + rows.at(0).at("va").dump() +
      "ull, service=" + rows.at(1).at("va").dump() + "ull, forward=" + rows.at(2).at("va").dump() +
      "ull, unresolved=" + rows.at(3).at("va").dump() + "ull, hop=" + rows.at(4).at("va").dump() +
      "ull, stub=" + edge.at("target_va").dump() + "ull, slot=" +
      edge.at("procedure_definition").at("slot_va").dump() + R"cpp(ull;
struct Fault {};
struct RegisterState {
  u64 bias,mode,x0=1,x3=bias+service,x16=0,x17=0,x30=77;
  unsigned loads=0,limit=0;
  template<unsigned Bits> u64 load_)cpp" + (big ? "be" : "le") + R"cpp((u64 address,bool,bool) {
    if(Bits!=64 || address!=bias+slot || ++loads>limit+1)throw 1;
    if(limit){
      if(loads<=limit)return bias+forward;
      if(mode==7)throw Fault{};
      return bias+(mode==4?unresolved:hop);
    }
    if(mode==7)throw Fault{};
    return bias+(mode==4?service+4:mode==5?forward:mode==8?unresolved:service);
  }
};
struct Reply {bool resumed; u64 destination;};
struct Host {
  u64 bias;
  unsigned queries=0,enters=0,nested=0,resumes=0,returns=0,misses=0,redirects=0;
  explicit Host(u64 b):bias(b){}
  u64 image_load_bias(){if(++queries!=1)throw 2;return bias;}
  bool enter_loaded_body(RegisterState& s,u64 pc,u64 target,bool tail){
    if(pc!=caller+bias || target!=bias+(s.mode==5?forward:service) ||
       s.x30!=(tail?77:pc+4) || ++enters!=1)throw 3;
    return s.mode!=3;
  }
  bool enter_procedure_body(RegisterState& s,u64 pc,u64 entry,u64 branch,u64 target,bool tail){
    if(entry!=bias+stub || branch!=entry+12 || s.x16!=bias+slot || s.x17!=target)throw 4;
    return enter_loaded_body(s,pc,target,tail);
  }
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(pc==bias+caller){++misses;return {false,0};}
    if(pc!=bias+service+4 || s.x30!=pc+4 || target!=bias+service || ++nested!=1 || s.x0!=2)throw 5;
    if(s.mode==6)throw Fault{};
    s.x30=123;
    return {s.mode!=1,pc+(s.mode==2?12:4)};
  }
  void tail(RegisterState&,u64 pc,u64 target){
    if(pc==bias+caller){++misses;return;}
    if(pc!=bias+forward || target!=bias+stub || ++nested!=1)throw 6;
  }
  Reply procedure_call_with_resume(RegisterState& s,u64 pc,u64,u64,u64 target){
    return call_with_resume(s,pc,target);
  }
  void procedure_tail(RegisterState& s,u64 pc,u64,u64,u64 target){tail(s,pc,target);}
  void redirect(RegisterState&,u64 pc,u64 target){
    if(pc!=bias+service+4 || target!=pc+12 || ++redirects!=1)throw 7;
  }
  void return_to(RegisterState& s,u64 target){if(s.x0!=4 || target!=123 || ++returns!=1)throw 8;}
  Reply resume_loaded_body(RegisterState& s,u64 pc,u64 target){
    if(s.x0!=4 || target!=123 || pc!=bias+caller || ++resumes!=1)throw 9;
    return {true,456};
  }
  Reply resume_procedure_body(RegisterState& s,u64 pc,u64 target){return resume_loaded_body(s,pc,target);}
};
)cpp" + "#include \"" + dir + "/" + module.at("path").get<string>() + "\"\n" + R"cpp(
template<class Relay> int check(bool procedure) {
  constexpr u64 biases[]{0x200000,0x180000000};
  for(auto bias:biases)for(unsigned mode=0;mode<9;++mode)for(bool tail:{false,true}){
    if(!procedure && mode==7)continue;
    Relay env{bias};
    RegisterState s{bias,mode};
    const u64 pc=bias+caller, target=bias+(procedure?stub:mode==4?service+4:mode==5?forward:mode==8?unresolved:service);
    bool fault=false;
    try {
      if(tail) env.tail(s,pc,target);
      else {
        s.x30=pc+4;
        auto reply=env.call_with_resume(s,pc,target);
        if(reply.resumed!=(mode==0) || reply.destination!=(mode==0?456:0))return 1;
      }
    } catch(Fault&){fault=true;}
    if(env.queries!=1 || fault!=(mode==6 || mode==7) || s.loads!=procedure ||
       env.enters!=(mode!=4 && mode<7) || env.nested!=(mode!=3 && mode!=4 && mode<7) ||
       env.resumes!=(mode==0 && !tail) || env.returns!=(mode==0 && tail) ||
       env.misses!=(mode==3 || mode==4 || mode==8) || env.redirects!=(mode==2))return 2;
  }
  return 0;
}
struct ChainHost : Host {
  using Host::Host;
  unsigned requests=0,stubs=0;
  void observe_procedure_request(const RegisterState& s,u64 pc,u64 target,bool tail){
    if(target!=bias+stub && target!=bias+service)throw 12;
    if(s.loads!=requests || (requests && !tail) ||
       pc!=bias+(requests==0?caller:target==bias+stub?forward:hop))throw 13;
    ++requests;
  }
  bool enter_procedure_body(RegisterState& s,u64 pc,u64 entry,u64 branch,u64 target,bool tail){
    if(entry!=bias+stub || branch!=entry+12 || s.x16!=bias+slot || s.x17!=target ||
       pc!=bias+(stubs?forward:caller) || (stubs && !tail) || ++stubs!=s.loads)throw 14;
    return !(s.mode==3 && stubs>s.limit);
  }
  bool enter_loaded_body(RegisterState& s,u64 pc,u64 target,bool tail){
    if(++enters>2 || (target==bias+hop ? pc!=bias+caller : target!=bias+service || !tail || pc!=bias+hop))
      throw 15;
    return target!=bias+service || s.mode!=8;
  }
  void procedure_tail(RegisterState& s,u64 pc,u64 entry,u64 branch,u64 target){
    if(pc!=bias+forward || entry!=bias+stub || branch!=entry+12 || s.x17!=target ||
       target!=bias+(s.mode==4?unresolved:hop) || ++misses!=1)throw 16;
  }
  void tail(RegisterState&,u64 pc,u64 target){
    if(pc!=bias+hop || target!=bias+service || ++misses!=1)throw 17;
  }
};
template<class Chain> int chain(unsigned limit){
  constexpr u64 bias=0x180000000;
  for(unsigned mode=0;mode<=8;++mode)for(bool tail:{false,true}){
    if(!limit && (mode==3 || mode==4 || mode==7))continue;
    Chain env{bias};
    RegisterState s{bias,mode};
    s.limit=limit;
    const u64 pc=bias+caller, target=bias+(limit?stub:hop);
    bool fault=false;
    const bool success=mode==0 || mode==5;
    try{
      if(tail)env.tail(s,pc,target);
      else{
        s.x30=pc+4;
        const auto reply=env.call_with_resume(s,pc,target);
        if(reply.resumed!=success || reply.destination!=(success?456:0))return 1;
      }
    }catch(Fault&){fault=true;}
    const bool reached=mode!=3 && mode!=4 && mode!=7;
    if(fault!=(mode==6 || mode==7) || env.queries!=1 || env.nested!=(reached && mode!=8) ||
       env.resumes!=(success && !tail) || env.returns!=(success && tail) ||
       env.misses!=(mode==3 || mode==4 || mode==8) || env.redirects!=(mode==2) ||
       env.enters!=(limit?unsigned(reached):2u))return 2;
    if(limit && (s.loads!=limit+1 || env.requests!=s.loads+reached ||
                 env.stubs!=s.loads-(mode==4 || mode==7)))return 3;
  }
  return 0;
}
int main(){
  if(auto error=check<LoadedBodyRelay<Host>>(false))return error;
  if(auto error=check<ProcedureBodyRelay<Host>>(true))return 10+error;
  if(auto error=chain<LoadedBodyChain<ChainHost>>(0))return 20+error;
  for(unsigned limit:{1u,200u,201u,402u,804u,100000u})
    if(auto error=chain<ProcedureBodyChain<ChainHost>>(limit))return 30+error;
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "body.cc", "-o", "body.o"});
  RunChecked({tools.compiler, "body.o", "-o", "body"});
  RunChecked({"./body"});
}

void ProcedureLeaves(const Tools& tools, bool big) {
  MixedRelays(tools, big);
  BodyRelays(tools, big);
  using floating_guest::Function;
  const string name = big ? "relay-leaves-be" : "relay-leaves-le";
  const auto dir = name + "-out";
  floating_guest::Assemble(name, Function("caller", "bl service\nb service") +
      Function("service", "add x0,x0,#3\nret") + Function("alternate", "add x0,x0,#7\nret") +
      Function("terminal", "svc #9\nudf #17") +
      Function("computed", "blr x16\nret") +
      Function("saved", "mov x19,x0\nadd x0,x0,#9\nret") +
      Function("chain", "blr x16\nb service"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  const auto rows = Export(tools, name, dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const auto& module = manifest.at("procedure_leaf_relay");
  const auto& calls = rows.at(0).at("call_summary").at("calls");
  Require(rows.size() == 7 && rows.at(5).at("semantic_verification").contains("state_leaf") && calls.size() == 2 && calls.back().at("tail") &&
          !calls.front().contains("function") && !rows.front().contains("source") &&
          manifest.at("loaded_leaves").at("entries") == 3 &&
          module.at("type") == "ProcedureLeafRelay" && !module.at("binding_verified") &&
          !module.at("global_dispatch"), manifest.dump());
  const auto& relay = manifest.at("loaded_leaf_relay");
  Require(relay.at("type") == "LoadedLeafRelay" && !relay.at("binding_verified") &&
          !relay.at("global_dispatch") && !rows.at(4).contains("source"), relay.dump());
  const auto& state = manifest.at("loaded_state_leaf_relay");
  Require(manifest.at("loaded_state_leaves").at("entries") == 1 && !state.at("abi_verified") &&
          state.at("type") == "LoadedStateLeafRelay" && !state.at("binding_verified"), state.dump());
  const auto& edge = calls.front();
  Write("local-relay.cc", "using u64=unsigned long long;\nconstexpr u64 caller=" +
      rows.at(0).at("va").dump() + "ull, computed=" + rows.at(4).at("va").dump() +
      "ull, saved=" + rows.at(5).at("va").dump() + "ull, chain=" + rows.at(6).at("va").dump() +
      "ull, service=" + rows.at(1).at("va").dump() +
      "ull, alternate=" + rows.at(2).at("va").dump() + "ull, terminal=" + rows.at(3).at("va").dump() +
      "ull, stub=" + edge.at("target_va").dump() + "ull, slot=" +
      edge.at("procedure_definition").at("slot_va").dump() + R"cpp(ull;
struct StateFault {};
struct RegisterState {
  u64 bias, x0=1, x16=0, x17=0, x19=0, x30=0;
  unsigned mode, reads=0;
  explicit RegisterState(u64 b,unsigned m):bias(b),mode(m){}
  template<unsigned Bits> u64 load_)cpp" + (big ? "be" : "le") + R"cpp((u64 at,bool,bool) {
    static_assert(Bits==64);
    if(at!=bias+slot || ++reads>2)throw 1;
    if(mode==12)return bias+saved;
    if(mode==1)return bias+service+4;
    if(mode==2)return bias-4;
    if(mode>=6 && mode<=8)return bias+terminal;
    if(mode==9 && reads==2)throw StateFault{};
    return bias+(reads==1?alternate:service);
  }
  [[noreturn]] void synchronous_trap_at(u64 pc,unsigned word){
    if(pc!=bias+terminal+4 || word!=17)throw 2;
    throw StateFault{};
  }
};
struct Reply {bool resumed;u64 destination;};
struct Host {
  u64 bias;
  unsigned queries=0,enters=0,returns=0,resumes=0,fallback=0,redirects=0,sites=0;
  explicit Host(u64 b):bias(b){}
  u64 image_load_bias(){if(++queries!=1)throw 3;return bias;}
  void observe_memory_site(u64 pc,unsigned count){
    if(pc!=bias+stub+4 || count!=1)throw 4;
    ++sites;
  }
  bool enter_procedure_leaf(RegisterState& s,u64 pc,u64 entry,u64 branch,u64 target,bool tail){
    if(pc!=bias+caller+4*tail || entry!=bias+stub || branch!=entry+12 || s.x17!=target ||
       s.x16!=bias+slot || s.reads!=++enters || tail!=(enters==2))throw 5;
    if(s.mode==4)throw StateFault{};
    return s.mode!=3 && !(s.mode==10 && tail);
  }
  Reply resume_procedure_leaf(RegisterState& s,u64 pc,u64 target){
    if(++resumes!=1 || s.x0!=8 || pc!=bias+caller || target!=pc+4)throw 6;
    s.x30=123;
    return {true,s.mode==5?pc+12:target};
  }
  Reply supervisor_with_resume(RegisterState& s,u64 pc,unsigned n){
    if(n!=9 || pc!=bias+terminal)throw 7;
    s.x0=44;
    return {s.mode!=6,pc+(s.mode==7?12:4)};
  }
  void redirect(RegisterState& s,u64 pc,u64 dest){
    if(pc!=bias+(s.mode==5?caller:terminal) || dest!=pc+12)throw 8;
    ++redirects;
  }
  void return_to(RegisterState& s,u64 dest){
    if(s.x0!=11 || dest!=123)throw 9;
    ++returns;
  }
  Reply procedure_call_with_resume(RegisterState& s,u64,u64,u64,u64 target){
    if(s.x0!=1 || target!=s.x17 || ++fallback!=1)throw 10;
    return {false,0};
  }
  void procedure_tail(RegisterState& s,u64,u64,u64,u64 target){
    if(s.mode!=10 || s.x0!=8 || target!=bias+service || ++fallback!=1)throw 11;
  }
  Reply call_with_resume(RegisterState&,u64,u64){throw 12;}
  void tail(RegisterState&,u64,u64){throw 13;}
};
struct Local : Host {
  using Host::Host;
  bool enter_loaded_leaf(RegisterState& s,u64 pc,u64 target,bool tail){
    if(pc!=bias+computed || target!=s.x16 || s.x30!=(tail?77:pc+4))throw 14;
    ++enters;
    return s.mode!=2;
  }
  Reply resume_loaded_leaf(RegisterState& s,u64 pc,u64 target){
    if(target!=pc+4 || pc!=bias+computed || s.x0!=8)throw 15;
    ++resumes;
    s.x30=123;
    return {true,s.mode==3?pc+12:target};
  }
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(pc!=bias+computed || target!=s.x16 || s.x0!=1 || s.x30!=pc+4)throw 16;
    ++fallback;
    return {false,0};
  }
  void tail(RegisterState& s,u64 pc,u64 target){
    if(pc!=bias+computed || target!=s.x16 || s.x0!=1 || s.x30!=77)throw 17;
    ++fallback;
  }
  void return_to(RegisterState& s,u64 target){
    if(!((s.x0==8 && target==123)||(s.x0==4 && target==77)))throw 18;
    ++returns;
  }
  void redirect(RegisterState&,u64 pc,u64 target){
    if(pc!=bias+computed || target!=pc+12)throw 19;
    ++redirects;
  }
};
struct Combined : Host {
  using Host::Host;
  bool enter_loaded_leaf(RegisterState& s,u64 pc,u64 target,bool tail){
    if(tail || pc!=bias+chain || s.x30!=pc+4 || target!=bias+saved || ++enters!=1)throw 20;
    return s.mode!=11;
  }
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(pc!=bias+chain || s.x30!=pc+4 || target!=bias+saved || s.x0!=1 || s.x19 || ++fallback!=1)throw 21;
    return {false,0};
  }
  Reply resume_loaded_leaf(RegisterState& s,u64 pc,u64 target){
    if(target!=pc+4 || pc!=bias+chain || s.x19!=1 || s.x0!=10 || ++resumes!=1)throw 22;
    s.x30=77;
    return {true,target};
  }
  bool enter_procedure_leaf(RegisterState& s,u64 pc,u64 entry,u64 branch,u64 target,bool tail){
    if(!tail || pc!=bias+chain+4 || entry!=bias+stub || branch!=entry+12 || s.reads!=1 ||
       s.x17!=target || target!=bias+(s.mode==12?saved:alternate) || ++enters!=2)throw 23;
    return true;
  }
  void return_to(RegisterState& s,u64 target){
    if(target!=77 || s.x0!=(s.mode==12?19:17) || s.x19!=(s.mode==12?10:1) || ++returns!=1)throw 24;
  }
};
)cpp" + "#include \"" + dir + "/" + state.at("path").get<string>() + "\"\n" +
      "#include \"" + dir + "/loaded-dispatch.inc\"\n" + R"cpp(
int main(){
  constexpr u64 biases[]{0x200000,0x180000000};
  for(auto bias:biases){
    LoadedInstance<LoadedLeafRelay<Combined>> strict{bias};
    RegisterState original{bias,0};
    original.x16=bias+saved;
    if(!strict.try_entry(original,bias+chain) || strict.enters || strict.fallback!=1 || original.reads)return 5;
    for(unsigned mode=11;mode<=13;++mode){
      LoadedInstance<ProcedureStateLeafRelay<LoadedStateLeafRelay<Combined>>> env{bias};
      RegisterState s{bias,mode};
      s.x16=bias+saved;
      if(!env.try_entry(s,bias+chain) || env.queries!=1 || env.enters!=(mode==11?1:2) ||
         env.resumes!=(mode!=11) || env.returns!=(mode!=11) || env.fallback!=(mode==11) ||
         s.reads!=(mode!=11) || env.sites!=s.reads)return 6;
    }
  }
  for(auto bias:biases)for(unsigned mode=0;mode<5;++mode){
    LoadedInstance<LoadedLeafRelay<Local>> env{bias};
    RegisterState s{bias,mode==4?6u:mode};
    s.x16=bias+(mode==1?service+4:mode==4?terminal:alternate);
    if(!env.try_entry(s,bias+computed) || env.queries!=1 || env.enters!=(mode!=1) ||
       env.resumes!=(mode==0||mode==3) || env.fallback!=(mode==1||mode==2) ||
       env.returns!=(mode==0) || env.redirects!=(mode==3) ||
       s.x0!=(mode==0||mode==3?8:mode==4?44:1))return 3;
  }
  for(auto bias:biases)for(unsigned mode=0;mode<3;++mode){
    LoadedLeafRelay<Local> env{bias};
    RegisterState s{bias,mode};
    s.x30=77;s.x16=bias+service+(mode==1?4:0);
    env.tail(s,bias+computed,s.x16);
    if(env.enters!=(mode!=1)||env.fallback!=(mode!=0)||env.returns!=(mode==0)||
       env.resumes||s.x30!=77)return 4;
  }
  for(auto bias:biases)for(unsigned mode=0;mode<11;++mode){
    LoadedInstance<ProcedureLeafRelay<Host>> env{bias};
    RegisterState s{bias,mode};
    bool fault=false;
    try{if(!env.try_entry(s,bias+caller))return 1;}catch(StateFault){fault=true;}
    if(fault!=(mode==4||mode==8||mode==9) || env.queries!=1 ||
       s.reads!=(mode==0||mode>=9?2:1) || env.sites!=s.reads ||
       env.enters!=(mode==0||mode==10?2:mode==1||mode==2?0:1) || env.returns!=(mode==0) ||
       env.resumes!=(mode==0||mode==5||mode>=9) || env.fallback!=((mode>=1&&mode<=3)||mode==10) ||
       env.redirects!=(mode==5||mode==7) ||
       s.x0!=(mode==0?11:mode==5||mode>=9?8:mode>=6?44:1))return 2;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "local-relay.cc", "-o", "local-relay.o"});
  RunChecked({tools.compiler, "local-relay.o", "-o", "local-relay"});
  RunChecked({"./local-relay"});
}

void ProcedureCaller(const Tools& tools, bool big) {
  const string name = big ? "relay-be" : "relay-le";
  const auto provider = name + "-provider";
  using floating_guest::Function;
  floating_guest::Assemble(provider,
      Function("service", "add x0,x0,#7\nmov x9,x30\nblr x1\nmov x30,x9\nret") +
      Function("alternate", "add x0,x0,#11\nmov x9,x30\nblr x1\nmov x30,x9\nret") +
      Function("leaf", "add x0,x0,#1\nret") +
      Function("change_saved", "mov x19,x0\nadd x0,x0,#5\nret") +
      Function("request_end", "blr x1") +
      ".text\n.global split_saved\n.type split_saved,%function\nsplit_saved:\n"
      "b 1f\n.rept 201\n.inst 0xffffffff\n.endr\n1: mov x19,x0\nret\n", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", provider + ".o", "-o", provider});
  const auto destinations = Export(tools, provider, provider + "-out", 3);
  const auto catalog = Json::parse(Read(provider + "-out/manifest.json"));
  const auto& dispatch = catalog.at("loaded_dispatch");
  const auto& prefixes = catalog.at("loaded_prefixes");
  const auto& leaves = catalog.at("loaded_leaves");
  Require(leaves.at("entries") == 1 && leaves.at("method") == "try_leaf" &&
          !leaves.at("global_dispatch").get<bool>() && !leaves.at("binding_verified").get<bool>() &&
          destinations.at(2).at("semantic_verification").contains("loaded_leaf"), leaves.dump());
  Require(prefixes.at("entries") == 1 && prefixes.at("requires_explicit_resume") &&
          prefixes.at("hit") == "until_first_abrupt_completion_or_handoff" &&
          !prefixes.at("handlers_verified").get<bool>() && !prefixes.at("global_dispatch").get<bool>() &&
          !prefixes.at("binding_verified").get<bool>() &&
          destinations.at(4).at("semantic_verification").contains("range_prefix"), prefixes.dump());
  Require(dispatch.at("entries") == 4 && dispatch.at("requires_explicit_resume") &&
          dispatch.at("open_adapters") == 2 && dispatch.at("state_leaves") == 2 &&
          destinations.at(5).at("reachable_instructions") == 3 && destinations.at(5).at("size") == 204*4 &&
          destinations.at(5).at("semantic_verification").contains("state_leaf") &&
          destinations.at(3).at("semantic_verification").contains("state_leaf") &&
          !dispatch.at("binding_verified").get<bool>() && !dispatch.at("global_dispatch").get<bool>() &&
          !catalog.contains("open_dispatch") && destinations.at(2).contains("source"), dispatch.dump());
  floating_guest::Assemble(name, floating_guest::Function("caller", "bl service\nbl service\nb service"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  const auto directory = name + "-out";
  const auto rows = Export(tools, name, directory, 3);
  const auto& caller = rows.at(0);
  const auto& calls = caller.at("call_summary").at("calls");
  const auto& edge = calls.front();
  const auto manifest = Json::parse(Read(directory + "/manifest.json"));
  const auto& module = manifest.at("procedure_prefixes");
  Require(module.at("relay").at("type") == "ProcedureRelay" && calls.size() == 3 &&
          calls.back().at("tail") && module.at("entries").size() == 1, caller.dump());
  const auto include = [&](const Json& part) {
    return "#include \"" + directory + "/" + part.at("path").get<string>() + "\"\n";
  };
  Write("relay.cc", "using u64=unsigned long long;\nconstexpr u64 base=0x100000000ull, start=base+" +
      caller.at("va").dump() + "ull, stub=base+" + edge.at("target_va").dump() + "ull, slot=base+" +
      edge.at("link_symbol").at("slot_va").dump() + "ull;\n" +
      "constexpr u64 other=0x200000000ull, service=" + destinations.at(0).at("va").dump() +
      "ull, alternate=" + destinations.at(1).at("va").dump() +
      "ull, leaf=" + destinations.at(2).at("va").dump() +
      "ull, saved=" + destinations.at(3).at("va").dump() +
      "ull, request=" + destinations.at(4).at("va").dump() +
      "ull, split=" + destinations.at(5).at("va").dump() + "ull;\n" + R"cpp(
struct RegisterState {
  u64 x0=0,x1=56,x9=0,x16=0,x17=0,x19=0,x30=0;
  unsigned reads=0,mode=0;
  template<unsigned Bits> u64 load_)cpp" + (big ? "be" : "le") + R"cpp((u64 address,bool,bool) {
    static_assert(Bits==64);
    if(address!=slot || x16!=(slot&~4095ull))throw 1;
    if(++reads==2 && mode==3)throw 7;
    if(mode==4)return other+(reads==2?alternate:service);
    if(mode==5)return other+saved;
    return 0x8000+reads*4;
  }
};
struct Reply {bool resumed; u64 destination;};
)cpp" + "#include \"" + provider + "-out/" + dispatch.at("path").get<string>() + "\"\n" +
      "#include \"" + provider + "-out/" + leaves.at("path").get<string>() + "\"\n" +
      "#include \"" + provider + "-out/" + prefixes.at("path").get<string>() + "\"\n" + R"cpp(
struct Provider {
  u64 bias,returned=0;
  unsigned queries=0,visits=0;
  explicit Provider(u64 value):bias(value){}
  u64 image_load_bias(){if(++queries!=1)throw 8;return bias;}
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(pc!=bias+(visits==1?alternate:service)+8 || s.x30!=pc+4 || target!=56)throw 9;
    ++visits;
    return {true,pc+4};
  }
  void redirect(RegisterState&,u64,u64){throw 10;}
  void return_to(RegisterState&,u64 address){returned=address;}
};
struct Boundary : Provider {
  using Provider::Provider;
  unsigned redirects=0;
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(++visits!=1 || pc!=bias+request || target!=56 || s.x30!=pc+4)throw 13;
    s.x30=82;
    return {true,pc+4};
  }
  void redirect(RegisterState& s,u64 pc,u64 target){
    if(++redirects!=1 || pc!=bias+request || target!=bias+split || s.x30!=82)throw 14;
  }
};
struct Host {
  LoadedInstance<Provider> provider{other};
  unsigned queries=0,requests=0,sites=0,calls=0,tails=0,redirects=0,misses=0;
  u64 image_load_bias(){if(++queries!=1)throw 1;return base;}
  void observe_procedure_request(const RegisterState& s,u64 pc,u64 target,bool tail){
    if(target!=stub)return;
    if(pc!=start+requests*4 || tail!=(requests==2) || s.reads!=requests ||
       s.x30!=(tail?99:pc+4))throw 2;
    ++requests;
  }
  void observe_memory_site(u64 pc,unsigned count){
    if(pc!=stub+4 || count!=1 || ++sites!=requests)throw 3;
  }
  void verify(RegisterState& s,u64 pc,u64 entry,u64 branch,u64 dest){
    const u64 expected=s.mode==5?other+saved:s.mode==4?other+(requests==2?alternate:service):0x8000+requests*4;
    if(pc!=start+calls*4 || entry!=stub || branch!=stub+12 || dest!=expected ||
       s.x16!=slot || s.x17!=dest || s.reads!=requests || sites!=requests)throw 4;
  }
  Reply procedure_call_with_resume(RegisterState& s,u64 pc,u64 entry,u64 branch,u64 dest){
    verify(s,pc,entry,branch,dest);
    if(s.mode==4 || s.mode==5){
      ++calls;
      if(!provider.try_entry(s,dest) || provider.returned!=pc+4)throw 11;
      s.x30=99;
      return {true,provider.returned};
    }
    ++calls;s.x30=99;
    return {s.mode!=1,s.mode==2?dest:pc+4};
  }
  void procedure_tail(RegisterState& s,u64 pc,u64 entry,u64 branch,u64 dest){
    verify(s,pc,entry,branch,dest);
    if(s.x30!=99 || ++tails!=1)throw 5;
    if((s.mode==4 || s.mode==5) && (!provider.try_entry(s,dest) || provider.returned!=99))throw 12;
  }
  Reply call_with_resume(RegisterState&,u64,u64){++misses;return {false,0};}
  void tail(RegisterState&,u64,u64){++misses;}
  void redirect(RegisterState&,u64 pc,u64 dest){
    if(pc!=start || dest!=0x8004 || ++redirects!=1)throw 6;
  }
};
)cpp" + include(module) + "namespace caller_image {\n" + include(manifest.at("loaded_dispatch")) +
      "}\nvoid run(RegisterState& s, ProcedureRelay<Host>& env){\n" +
      include(caller.at("open_adapter")) + R"cpp(}
int main(){
  constexpr u64 biases[]{other,other+1,~3ull-service};
  {
    LoadedLeaves<LoadedPrefixes<LoadedInstance<Boundary>>> env{other};
    RegisterState s;
    s.x0=45;s.x30=73;
    unsigned attempts=0;
    auto decline=[&]{++attempts;return false;};
    if(env.try_entry_if(s,other+request,decline)||env.try_prefix_if(s,other+split,decline)||
       attempts||env.try_entry_if(s,other+split,decline)||env.try_prefix_if(s,other+request,decline)||
       attempts!=2||s.x0!=45||s.x30!=73||s.x19||env.visits||env.returned)return 24;
    if(env.try_entry(s,other+request) || env.try_prefix(s,other+service) ||
       env.try_prefix(s,other+split) || env.try_prefix(s,other-1) ||
       env.visits || env.redirects || env.returned || s.x19 || s.x30!=73)return 12;
    if(!env.try_prefix(s,other+request) || env.redirects!=1 || env.visits!=1 ||
       env.returned || s.x19 || s.x30!=82 || env.queries!=1)return 13;
    if(!env.try_entry(s,other+split) || s.x19!=45 || env.returned!=82)return 14;
    if(env.try_leaf(s,other+service) || env.try_leaf(s,other+request) || env.try_leaf(s,other+saved) ||
       env.try_leaf(s,other+leaf+4) || s.x0!=45 || env.queries!=1)return 15;
    s.x30=116;
    if(!env.try_leaf(s,other+leaf) || s.x0!=46 || env.returned!=116 || env.queries!=1)return 16;
  }
  {
    LoadedInstance<Provider> provider{other};
    RegisterState s;
    s.x0=45;s.x30=73;
    for(unsigned word=1;word<204;++word)
      if(provider.try_entry(s,other+split+4*word) || s.x19 || provider.returned)return 9;
    if(!provider.try_entry(s,other+split) || s.x19!=45 || provider.returned!=73)return 10;
    LoadedInstance<Provider> overflow{~3ull-split-4*3};
    s.x19=0;
    if(overflow.try_entry(s,overflow.bias+split) || s.x19 || overflow.returned)return 11;
  }
  for(u64 bias : biases){
    LoadedInstance<Provider> provider{bias};
    RegisterState s;
    if(provider.try_entry(s,bias+(bias==other?service+4:service)) ||
       provider.try_entry(s,bias-1) || provider.try_entry(s,bias+leaf) ||
       provider.visits || provider.queries!=1 || s.x0 || s.x30)return 6;
  }
  {
    caller_image::LoadedInstance<ProcedureRelay<Host>> env;
    RegisterState s;
    s.mode=4;
    if(!env.try_entry(s,start) || s.x0!=25 || s.x30!=99 || env.queries!=1 ||
       env.provider.queries!=1 || env.provider.visits!=3 || env.calls!=2 || env.tails!=1)return 7;
  }
  {
    caller_image::LoadedInstance<ProcedureRelay<Host>> env;
    RegisterState s;
    s.mode=5;
    if(!env.try_entry(s,start) || s.x0!=15 || s.x19!=10 || s.x30!=99 ||
       env.provider.visits || env.calls!=2 || env.tails!=1 || env.provider.returned!=99)return 8;
  }
  for(unsigned mode=0;mode<4;++mode){
    RegisterState s;
    ProcedureRelay<Host> env;
    s.mode=mode;
    try{run(s,env);if(mode==3)return 1;}
    catch(int reason){
      if(mode!=3 || reason!=7 || s.x16!=(slot&~4095ull) || s.x17!=0x8004 || s.x30!=start+8)return 2;
    }
    if(env.queries!=1 || env.misses || env.calls!=(mode==0?2:1) || env.tails!=(mode==0) ||
       env.redirects!=(mode==2) || env.requests!=(mode==0?3:mode==3?2:1) ||
       s.reads!=env.requests || env.sites!=env.requests)return 3;
    if(env.call_with_resume(s,start,stub+4).resumed)return 4;
    env.tail(s,start,stub+4);
    if(env.misses!=2 || env.queries!=1 || s.reads!=env.requests)return 5;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "relay.cc", "-o", "relay.o"});
  RunChecked({tools.compiler, "relay.o", "-o", "relay"});
  RunChecked({"./relay"});
}

void StrictTrapLeaves(const Tools& tools, bool big) {
  const string name = big ? "trap-be" : "trap-le";
  floating_guest::Assemble(name, floating_guest::Function("stop",
      "cbz x0,1f\nadd x0,x0,#2\nbrk #7\n1: svc #9\nudf #17"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  const auto dir = name + "-out";
  const auto row = Export(tools, name, dir, 0).at(0);
  const auto& leaf = row.at("semantic_verification").at("loaded_leaf");
  const auto& required = leaf.at("requires");
  Require(row.contains("source") && leaf.at("return_sites")==0 && leaf.at("terminal_traps")==2 &&
          leaf.at("supervisor_sites")==1 && std::ranges::count(required,"return_to")==0 &&
          std::ranges::count(required,"same_terminal_trap_at_runtime_pc")==1, row.dump());
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const auto path = manifest.at("loaded_leaves").at("path").get<string>();
  Write("traps.cc", "using u64=unsigned long long;\nconstexpr u64 entry=" + row.at("va").dump() + R"cpp(ull;
struct Trap {u64 pc;unsigned word;};
struct RegisterState {
  u64 x0;
  [[noreturn]] void synchronous_trap_at(u64 pc,unsigned word){throw Trap{pc,word};}
};
struct Host {
  u64 bias,redirected=0;
  unsigned mode,requests=0;
  Host(u64 base,unsigned m):bias(base),mode(m){}
  u64 image_load_bias(){return bias;}
  struct Reply {bool resumed;u64 destination;};
  Reply supervisor_with_resume(RegisterState& s,u64 pc,unsigned n){
    if(++requests!=1 || pc!=bias+entry+12 || n!=9 || s.x0)throw 1;
    s.x0=42;
    return {mode!=2,mode==3?123:pc+4};
  }
  void redirect(RegisterState&,u64 pc,u64 dest){
    if(pc!=bias+entry+12 || mode!=3)throw 2;
    redirected=dest;
  }
};
)cpp" + "#include \"" + dir + "/" + path + "\"\n" + R"cpp(
int main(){
  constexpr u64 bases[]{0,0x100000000ull};
  for(auto base:bases)for(unsigned mode=0;mode<4;++mode){
    LoadedLeaves<Host> env{base,mode};
    RegisterState s{mode?0u:5u};
    try{
      if(!env.try_leaf(s,base+entry) || mode<2 || env.redirected!=(mode==3?123:0))return 1;
    }catch(Trap t){
      if(mode>1 || t.pc!=base+entry+(mode?16:8) || t.word!=(mode?17u:0xd42000e0u))return 2;
    }
    if(env.requests!=bool(mode) || s.x0!=(mode?42:7))return 3;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "traps.cc", "-o", "traps.o"});
  RunChecked({tools.compiler, "traps.o", "-o", "traps"});
  RunChecked({"./traps"});
}

void StrictMachineCallers(const Tools& tools, bool big) {
  using floating_guest::Function;
  const string name = big ? "bound-be" : "bound-le";
  const string order = big ? "be" : "le";
  floating_guest::Assemble(name, Function("invoke",
      "str x30,[sp,#-16]!\nbl inner\nldr x30,[sp],#16\nadd x0,x0,#3\nret") +
      Function("forward", "b inner") + ".hidden inner\n" + Function("inner", "add x0,x0,#1\nret"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  const auto dir = name + "-out";
  const auto rows = Export(tools, name, dir, 0);
  for (unsigned i = 0; i < 2; ++i) {
    const auto& row = rows.at(i);
    Require(row.contains("source") && row.contains("open_adapter") &&
            row.at("semantic_verification").at("strict") &&
            row.at("semantic_verification").at("call_boundary").at("modular_relation").contains("binding"),
            row.dump());
  }
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const auto& table = manifest.at("loaded_dispatch");
  const auto& strict = manifest.at("loaded_entry_coverage").at("strict");
  Require(strict.at("loaded_dispatch") == 2 && strict.at("loaded_leaves") == 1 &&
          strict.at("none") == 0 && manifest.at("written") == 3, strict.dump());
  Require(table.at("entries")==2 && table.at("requires_explicit_resume") &&
          !rows.at(2).contains("open_adapter"), table.dump());
  Write("bound.cc", "using u64=unsigned long long;\nconstexpr u64 invoke=" + rows.at(0).at("va").dump() +
      "ull, forward=" + rows.at(1).at("va").dump() + "ull, inner=" + rows.at(2).at("va").dump() + R"cpp(ull;
struct RegisterState {
  u64 x0=4,x30=77,sp=64,slot=0;
  template<unsigned Bits> void store_)cpp" + order + R"cpp((u64 a,u64 v,bool stack,bool tag){
    if(Bits!=64 || a!=48 || v!=77 || !stack || !tag)throw 1;
    slot=v;
  }
  template<unsigned Bits> u64 load_)cpp" + order + R"cpp((u64 a,bool stack,bool tag){
    if(Bits!=64 || a!=48 || !stack || !tag)throw 2;
    return slot;
  }
};
struct Host {
  u64 bias,exit=0;
  unsigned mode,calls=0;
  Host(u64 base,unsigned m):bias(base),mode(m){}
  u64 image_load_bias(){return bias;}
  struct Reply {bool resumed;u64 destination;};
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(++calls!=1 || pc!=bias+invoke+4 || target!=bias+inner || s.x30!=pc+4 ||
       s.sp!=48 || s.slot!=77 || s.x0!=4)throw 3;
    s.x0=90;s.slot=88;
    return {mode!=1,mode==2?123:pc+4};
  }
  void redirect(RegisterState&,u64 pc,u64 dest){
    if(pc!=bias+invoke+4 || dest!=123 || mode!=2)throw 4;
    exit=dest;
  }
  void return_to(RegisterState&,u64 dest){if(mode!=0)throw 5;exit=dest;}
  void tail(RegisterState& s,u64 pc,u64 target){
    if(pc!=bias+forward || target!=bias+inner || s.x30!=77)throw 6;
    exit=target;
  }
};
)cpp" + "#include \"" + dir + "/" + table.at("path").get<string>() + "\"\n" + R"cpp(
int main(){
  constexpr u64 bases[]{0,0x300000000ull};
  for(auto base:bases){
    LoadedInstance<Host> env{base,0};
    RegisterState s;
    if(env.try_entry(s,base+inner) || env.try_entry(s,base+invoke+4) ||
       !env.try_entry(s,base+forward) || env.exit!=base+inner || env.calls || s.x0!=4)return 1;
    for(unsigned mode=0;mode<3;++mode){
      LoadedInstance<Host> caller{base,mode};
      RegisterState state;
      if(!caller.try_entry(state,base+invoke) || caller.calls!=1)return 2;
      if(mode==0){
        if(state.sp!=64 || state.x30!=88 || state.x0!=93 || caller.exit!=88)return 3;
      }else if(state.sp!=48 || state.x0!=90 || caller.exit!=(mode==2?123:0))return 4;
    }
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "bound.cc", "-o", "bound.o"});
  RunChecked({tools.compiler, "bound.o", "-o", "bound"});
  RunChecked({"./bound"});
}

void StrictMachineLeaves(const Tools& tools, bool big) {
  const string name = big ? "strict-be" : "strict-le";
  floating_guest::Assemble(name, floating_guest::Function("read_value",
      "adr x9,.\nldr x8,[x0]\nadd x0,x8,#1\nret") +
      ".text\n.global split\n.type split,%function\nsplit:\n"
      "b 1f\n.rept 201\n.inst 0xffffffff\n.endr\n1: add x0,x0,#3\nret\n", big);
  const auto dir = name + "-out";
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name});
  const auto rows = Export(tools, name, dir, 0);
  const auto& row = rows.at(0);
  const auto& proof = row.at("semantic_verification").at("loaded_leaf");
  const auto& binding = proof.at("binding");
  const auto address = row.at("va").get<uint64_t>();
  Require(row.contains("source") && row.at("semantic_verification").at("strict") &&
          proof.at("steps")==4 && proof.at("ordered_memory_steps")==1 && proof.at("return_sites")==1 &&
          binding.at("linked_entry")==address && binding.at("extent_bytes")==16 &&
          binding.at("bias_alignment")==4 && binding.at("maximum_bias")==UINT64_MAX-address-16, row.dump());
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  Require(!manifest.contains("loaded_dispatch") && !manifest.contains("loaded_prefixes"), name);
  const auto path = manifest.at("loaded_leaves").at("path").get<string>();
  const auto& split = rows.at(1);
  const auto& sparse = split.at("semantic_verification").at("loaded_leaf");
  Require(split.contains("source") && sparse.at("steps")==3 &&
          sparse.at("binding").at("extent_bytes")==204*4, split.dump());
  Write("machine.cc", "using u64=unsigned long long;\nconstexpr u64 split=" + split.at("va").dump() +
      "ull, entry=" + row.at("va").dump() + R"cpp(ull;
struct RegisterState {
  u64 x0=24,x8=5,x9=6,x30=77;
  bool fault=false;
  template<unsigned Bits> u64 load_)cpp" + (big ? "be" : "le") + R"cpp((u64 addr,bool stack,bool tag){
    static_assert(Bits==64);
    if(addr!=24 || stack || !tag)throw 1;
    if(fault)throw 2;
    return 0x1234000000000000ull;
  }
};
struct Host {
  u64 bias;
  unsigned queries=0,sites=0,returns=0;
  explicit Host(u64 value):bias(value){}
  u64 image_load_bias(){if(++queries!=1)throw 3;return bias;}
  void observe_memory_site(u64 pc,unsigned count){
    if(++sites!=1 || pc!=bias+entry+4 || count!=1)throw 4;
  }
  void return_to(RegisterState& s,u64 target){
    if(++returns!=1 || target!=77 || target!=s.x30)throw 5;
  }
};
)cpp" + "#include \"" + dir + "/" + path + "\"\n" + R"cpp(
int main(){
  constexpr u64 bases[]{0,0x200000000ull,(~0ull-entry-16)&~3ull};
  for(auto base:bases)for(unsigned fault=0;fault<2;++fault){
    LoadedLeaves<Host> env{base};
    RegisterState s;
    s.fault=fault;
    try {
      if(!env.try_leaf(s,base+entry) || fault || s.x8!=0x1234000000000000ull || s.x0!=s.x8+1)return 1;
    }catch(int reason){
      if(!fault || reason!=2 || s.x8!=5 || s.x0!=24)return 2;
    }
    if(s.x9!=base+entry || env.returns!=1-fault || env.sites!=1 || env.queries!=1)return 3;
  }
  constexpr u64 invalid[]{1,~3ull-entry};
  constexpr u64 valid[]{0,0x200000000ull};
  for(auto base:valid){
    LoadedLeaves<Host> env{base};
    RegisterState s;
    if(env.try_leaf(s,base+split+4) || env.try_leaf(s,base+split+202*4) || s.x0!=24)return 5;
    if(!env.try_leaf(s,base+split) || s.x0!=27 || env.returns!=1 || env.queries!=1)return 6;
  }
  for(auto base:invalid){
    LoadedLeaves<Host> env{base};
    RegisterState s;
    if(env.try_leaf(s,base+entry) || env.returns || env.sites || s.x9!=6)return 4;
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "machine.cc", "-o", "machine.o"});
  RunChecked({tools.compiler, "machine.o", "-o", "machine"});
  RunChecked({"./machine"});
}

void FixedProcedureLookup(const Tools& tools) {
  using floating_guest::Function;
  for (unsigned count : {200, 201, 400, 800}) {
    const string name = "fixed-" + std::to_string(count);
    string providers, callers;
    for (unsigned i = 0; i < count; ++i) {
      const string suffix = std::to_string(i);
      providers += Function("service" + suffix, "ret");
      callers += Function("caller" + suffix, "b service" + suffix);
    }
    floating_guest::Assemble(name + "-lib", providers, false);
    floating_guest::Assemble(name, callers, false);
    RunChecked({"aarch64-linux-gnu-ld", "-shared", name + "-lib.o", "-o", name + ".so"});
    RunChecked({"aarch64-linux-gnu-ld", "-E", "-e", "caller0", name + ".o", name + ".so", "-o", name});
    const auto directory = name + "-out";
    const auto rows = Export(tools, name, directory, 3);
    const auto manifest = Json::parse(Read(directory + "/manifest.json"));
    const auto& module = manifest.at("procedure_prefixes");
    Require(!manifest.contains("loaded_dispatch"), name);
    Require(rows.size() == count && module.at("entries").size() == count, name);
    string cases;
    for (const auto& row : rows) {
      const auto& edge = row.at("call_summary").at("calls").front();
      const auto& entry = module.at("entries").at(edge.at("procedure_prefix").get<string>());
      Require(entry.at("address_model") == "fixed" && !entry.contains("maximum_bias"), entry.dump());
      cases += "{" + edge.at("target_va").dump() + "ull," + edge.at("link_symbol").at("slot_va").dump() + "ull},\n";
    }
    if (count != 800) continue;
    Write("fixed.cc", string{R"cpp(
using u64=unsigned long long;
struct RegisterState {
  u64 x16=0,x17=0,addr=0;
  template<unsigned Bits> u64 load_le(u64 address,bool,bool) {addr=address;return 73;}
};
struct Env {
  u64 pc=0;
  void before_jump(RegisterState&,u64 site,u64 target) {if(target!=73)throw 1;pc=site;}
  void tail(RegisterState&,u64,u64) {throw 2;}
  void procedure_tail(RegisterState& s,u64 caller,u64 entry,u64 site,u64 target) {
    if(caller!=42 || site!=entry+12)throw 3;
    before_jump(s,site,target);
  }
};
)cpp"} + "#include \"" + directory + "/" + module.at("path").get<string>() + "\"\n" +
      "struct Case {u64 start,slot;}; constexpr Case cases[]={\n" + cases + R"cpp(};
int main(){
  for(auto [start,slot]:cases){
    RegisterState s;
    Env env;
    if(try_procedure_prefix(s,env,start+4) || env.pc || s.addr)return 1;
    if(!try_procedure_prefix(s,env,start) || env.pc!=start+12 || s.addr!=slot || s.x16!=slot)return 2;
    ProcedureRelay<Env> relay;
    s.addr=0;
    relay.tail(s,42,start);
    if(relay.pc!=start+12 || s.addr!=slot)return 3;
  }
}
)cpp");
    RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "fixed.cc", "-o", "fixed.o"});
    RunChecked({tools.compiler, "fixed.o", "-o", "fixed"});
    RunChecked({"./fixed"});
  }
}

void DefinedProcedures(const Tools& tools, bool big) {
  const string name = big ? "defined-be" : "defined-le";
  {
    const string path = name + "-handlers";
    Write(path + ".S", floating_guest::Function("earlier", "add w0,w1,#2\nret") +
        floating_guest::Function("dispatch", ".cfi_startproc\n.cfi_personality 0x1b,__gxx_personality_v0\n"
            ".cfi_lsda 0x1b,.Ltable\nbl earlier\nret\nbl later\nret\n.cfi_endproc") +
        floating_guest::Function("later", "add x0,x2,#3\nret") +
        floating_guest::Function("__gxx_personality_v0", "ret") + ".hidden __gxx_personality_v0\n"
        ".section .gcc_except_table,\"a\",%progbits\n.Ltable: .byte 255,255,1,4,0,4,8,0\n");
    RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
                "-c", path + ".S", "-o", path + ".o"});
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", path + ".o", "-o", path});
    const auto rows = Export(tools, path, path + "-out", 3);
    const auto& view = rows.at(1).at("reading");
    const auto& landing = view.at("exception_boundary").at("landing_paths").at("calls").at(0);
    Require(view.at("calls").at(0).at("image_interface").at("entry") == rows.at(0).at("id") &&
            landing.at("image_interface").at("entry") == rows.at(2).at("id") &&
            !landing.contains("entry_interface") && !landing.contains("function"), rows.dump());
    const auto body = Read(path + "-out/" + view.at("path").get<string>());
    const auto section = body.find("landing_paths(landing, s)");
    Require(section != string::npos && body.find("image implementation only (reg[1]:32)") < section &&
            body.find("image implementation only (reg[2]:64)", section) != string::npos, body);
  }
  Write(name + ".S", floating_guest::Function("caller", "bl service\nb service") +
      floating_guest::Function("service", "add x0,x0,#3\nret") +
      ".weak alternate\n.set alternate,service\n.data\n.balign 8\n.quad caller\n");
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", name + ".S", "-o", name + ".o"});
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "--hash-style=both", "-shared",
              name + ".o", "-o", name});
  Image image{Read(name), big};
  auto relocation = image.Offset(image.Get(image.TagValues(true).at(DT_JMPREL)));
  auto check = [&](const string& suffix, bool valid, string symbol_name = "service",
                   string version = {}, bool non_default = false, bool linked = true) {
    const string path = name + suffix;
    Write(path, image.bytes);
    const auto rows = Export(tools, path, path + "-out", 3);
    Require(rows.size() == 2 && rows[0].at("symbol") == "caller" &&
            rows[0].at("refused") == "unresolved_call_target", rows.dump());
    Require(rows[0].at("call_blocker") == Json{{"call_index", 0},
            {"binding", valid ? "image_definition" : "transfer_only"}}, rows[0].dump());
    const auto& calls = rows[0].at("call_summary").at("calls");
    Require(calls.size() == 2, calls.dump());
    for (const auto& edge : calls) {
      Require(!edge.contains("function") && !edge.contains("entry_symbol") &&
              !edge.contains("link_symbol") && edge.at("implementation") == "unknown" &&
              edge.contains("procedure_definition") == valid && edge.contains("procedure_prefix") == valid, edge.dump());
      if (!valid) continue;
      const auto& declaration = edge.at("procedure_definition");
      Require(declaration.at("weak") == (symbol_name == "alternate") &&
              declaration.contains("image_entry") == linked &&
              declaration.contains("version") == !version.empty() &&
              declaration.value("non_default", false) == non_default, edge.dump());
      if (linked) {
        Require(declaration.at("image_entry") == rows[1].at("id") &&
                rows[1].contains("scalar_projection") && !edge.contains("entry_interface"), rows.dump());
      }
      if (!version.empty()) Require(declaration.at("version") == version, edge.dump());
      Require(edge.at("transfer_owner") == "internal" && declaration.at("name") == symbol_name &&
              declaration.at("index") == (image.Get(relocation + 8) >> 32) &&
              declaration.at("slot_va") == image.Get(relocation) &&
              declaration.at("definition_va") == rows[1].at("va") &&
              edge.at("target_va") != rows[1].at("va"), edge.dump());
    }
    const auto body = Read(std::filesystem::path(path + "-out") / rows[0].at("reading").at("path").get<string>());
    const string note = "PLT definition \"" + symbol_name + "\" (runtime implementation unknown)";
    const auto& observations = rows[0].at("reading").at("calls");
    Require(observations.size() == 2, rows.dump());
    for (const auto& observation : observations) {
      Require(!observation.contains("entry_interface") &&
              observation.contains("image_interface") == (valid && linked), rows.dump());
      if (valid && linked) {
        const auto& candidate = observation.at("image_interface");
        Require(candidate.at("entry") == rows[1].at("id") &&
                candidate.at("projection") == "scalar_projection" &&
                candidate.at("binding_verified") == false, rows.dump());
      }
    }
    const string shape = "image implementation only (reg[0]:64) -> reg[0]:64";
    Require((body.find(shape) != string::npos) == (valid && linked) &&
            (!valid || !linked || body.find(shape) != body.rfind(shape)), body);
    Require((body.find("image entry function_1") != string::npos) == (valid && linked) &&
            (body.find("weak definition") != string::npos) == (symbol_name == "alternate") &&
            (body.find("non-default") != string::npos) == non_default &&
            (version.empty() ? body.find("version \"") == string::npos :
                               body.find("version \"" + version + "\"") != string::npos), body);
    Require((valid ? body.find(note) != string::npos && body.find(note) != body.rfind(note)
                   : body.find("PLT definition") == string::npos) &&
            body.find("declared import") == string::npos, body);
  };
  check("-full", true);
  {
    auto indirect = image;
    const auto table = image.TagValues(true);
    const auto symbol = image.Offset(image.Get(table.at(DT_SYMTAB))) + 24 * (image.Get(relocation + 8) >> 32);
    const auto resolver = image.Get(symbol + 8);
    const auto slot = image.Get(relocation);
    indirect.Set(relocation + 8, R_AARCH64_IRELATIVE);
    indirect.Set(relocation + 16, resolver);
    auto verify = [&](const Image& input, const string& variant, bool valid) {
      const auto path = name + "-resolver-" + variant;
      Write(path, input.bytes);
      const auto rows = Export(tools, path, path + "-out", 3);
      Require(rows.at(0).at("call_blocker") == Json{{"call_index", 0},
              {"binding", valid ? "resolver_result" : "transfer_only"}}, rows.at(0).dump());
      const auto& calls = rows.at(0).at("call_summary").at("calls");
      Require(calls.size() == 2 && !rows.at(0).contains("source"), rows.dump());
      for (const auto& edge : calls) {
        Require(edge.contains("procedure_resolver") == valid && edge.contains("procedure_prefix") == valid &&
                !edge.contains("function") && !edge.contains("procedure_definition") &&
                !edge.contains("link_symbol") && edge.at("implementation") == "unknown", edge.dump());
        if (valid)
          Require(edge.at("procedure_resolver").at("resolver_va") == resolver &&
                  edge.at("procedure_resolver").at("slot_va") == slot && edge.at("target_va") != resolver &&
                  edge.at("transfer_owner") == "internal", edge.dump());
      }
      const auto body = Read(std::filesystem::path(path + "-out") / rows.at(0).at("reading").at("path").get<string>());
      Require((body.find("receives result of resolver") != string::npos) == valid, body);
      const auto operand = "[plt_resolver_va=" + std::to_string(resolver) + ", slot_va=" +
                           std::to_string(slot) + ", jump=reg[17]@+12]";
      Require((body.find(operand) != string::npos) == valid &&
              (!valid || body.find(operand) != body.rfind(operand)), body);
    };
    verify(indirect, "full", true);
    auto conflict = indirect;
    conflict.Set(image.Offset(image.Get(table.at(DT_RELA))), slot);
    verify(conflict, "overlap", false);
    auto invalid = indirect;
    invalid.Set(relocation + 16, resolver + 1);
    verify(invalid, "unaligned", false);
    indirect.RemoveSections();
    verify(indirect, "bare", true);
    conflict.RemoveSections();
    verify(conflict, "bare-overlap", false);
    invalid.RemoveSections();
    verify(invalid, "bare-unaligned", false);
  }
  image.RemoveSections();
  check("-bare", true);
  image.Set(relocation + 16, 4);
  check("-addend", false);
  image.Set(relocation + 16, 0);
  const auto tags = image.TagValues(true);
  const auto data = image.Offset(image.Get(tags.at(DT_RELA)));
  const auto original = image.Get(data);
  image.Set(data, image.Get(relocation));
  check("-overlap", false);
  image.Set(data, original);
  auto select_alias = [&](const auto& table) -> uint64_t {
    const auto symbols = image.Offset(image.Get(table.at(DT_SYMTAB)));
    const auto strings = image.Offset(image.Get(table.at(DT_STRTAB)));
    const auto count = image.Get(image.Offset(image.Get(table.at(DT_HASH))) + 4, 4);
    for (uint64_t i = 1; i < count; ++i) {
      if (string(image.bytes.c_str() + strings + image.Get(symbols + 24 * i, 4)) != "alternate") continue;
      Require(i != (image.Get(relocation + 8) >> 32), "distinct alias");
      image.Set(relocation + 8, i << 32 | R_AARCH64_JUMP_SLOT);
      return i;
    }
    throw std::runtime_error("missing weak alias");
  };
  const auto alias = select_alias(tags);
  check("-weak", true, "alternate");
  // A conflicting extent keeps the declaration but cannot supply an entry.
  const auto size = image.Offset(image.Get(tags.at(DT_SYMTAB))) + alias * 24 + 16;
  const auto extent = image.Get(size);
  image.Set(size, 4);
  check("-conflict", true, "alternate", {}, false, false);
  image.Set(size, extent);
  check("-restored", true, "alternate");

  Write(name + ".map", "PRIMARY { global: service; }; SECONDARY { global: alternate; } PRIMARY;\n");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "--hash-style=both", "-shared",
              "--version-script", name + ".map", name + ".o", "-o", name + ".so"});
  image.bytes = Read(name + ".so");
  const auto version_tags = image.TagValues(true);
  relocation = image.Offset(image.Get(version_tags.at(DT_JMPREL)));
  check("-primary", true, "service", "PRIMARY");
  const auto version = image.Offset(image.Get(version_tags.at(DT_VERSYM))) + 2 * select_alias(version_tags);
  check("-version", true, "alternate", "SECONDARY");
  image.RemoveSections();
  image.Set(version, image.Get(version, 2) | 0x8000, 2);
  check("-hidden", true, "alternate", "SECONDARY", true);
  image.Set(version, 0x8001, 2);
  check("-unnamed", true, "alternate", {}, true);
  image.Set(version, 0x7fff, 2);
  check("-invalid", true, "alternate");
}

void SectionlessImports(const Tools& tools, bool big) {
  const string name = big ? "imports-be" : "imports-le";
  Write(name + ".S", floating_guest::Function("caller", "bl external_a\nb external_b") +
      ".data\n.balign 8\n.quad external_data\n");
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", name + ".S", "-o", name + ".o"});
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "--hash-style=both", "-shared",
              name + ".o", "-o", name});
  const auto reference = Export(tools, name, name + "-out", 3);
  Require(reference.size() == 1, reference.dump());
  const auto& caller = reference.front();
  const auto& calls = caller.at("call_summary").at("calls");
  Require(calls.size() == 2 && calls[0].at("link_symbol").at("name") == "external_a" &&
          calls[1].at("link_symbol").at("name") == "external_b", calls.dump());
  auto view = [](const string& path, const Json& row) {
    return Read(std::filesystem::path(path) / row.at("reading").at("path").get<string>());
  };
  Image image{Read(name), big};
  image.RemoveSections();
  auto check = [&](const string& suffix, bool collision) {
    const string path = name + suffix;
    Write(path, image.bytes);
    const auto rows = Export(tools, path, path + "-out", 3);
    Require(rows.size() == 1 && rows.front().at("refused") == caller.at("refused"), rows.dump());
    const auto& edges = rows.front().at("call_summary").at("calls");
    Require(edges.size() == 2 && edges[1] == calls[1], edges.dump());
    Require(edges[0].at("implementation") == "unknown" && !edges[0].contains("function"),
            edges.dump());
    const auto body = view(path + "-out", rows.front());
    if (collision) {
      Require(!edges[0].contains("link_symbol") && body.find("external_a") == string::npos &&
              body.find("external_b") != string::npos, body);
    } else {
      Require(edges[0] == calls[0] && body == view(name + "-out", caller), body);
    }
  };
  check("-bare", false);
  const auto tags = image.TagValues(true);
  const auto data = image.Offset(image.Get(tags.at(DT_RELA)));
  const auto original = image.Get(data);
  image.Set(data, calls[0].at("link_symbol").at("slot_va").get<uint64_t>());
  check("-overlap", true);
  image.Set(data, original);
  check("-restored", false);
}

void VersionedSymbols(const Tools& tools, bool big) {
  const string stem = big ? "versions-be" : "versions-le";
  const string dependency = "example.abi";
  auto assemble = [&](const string& name, const string& body) {
    Write(name + ".S", body);
    RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
                "-c", name + ".S", "-o", name + ".o"});
  };
  assemble(stem + "-provider", floating_guest::Function("older", "ret") +
           floating_guest::Function("newer", "ret") +
           ".symver older,shared_value@FIRST\n.symver newer,shared_value@@SECOND\n");
  Write(stem + ".map", "FIRST {}; SECOND {} FIRST;\n");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-soname", dependency,
              "--hash-style=both", "-z", "relro", "--version-script", stem + ".map",
              stem + "-provider.o", "-o", stem + ".so"});
  Image provider{Read(stem + ".so"), big};
  const auto declarations = provider.TagValues(true);
  const auto base_def = provider.Offset(provider.Get(declarations.at(DT_VERDEF)));
  const auto first_def = base_def + provider.Get(base_def + 16, 4);
  const auto last_def = first_def + provider.Get(first_def + 16, 4);
  const auto last_aux = last_def + provider.Get(last_def + 12, 4);
  Require(provider.Get(last_def + 6, 2) == 2, "missing parent version");
  for (bool bare : {false, true}) {
    auto base = provider;
    if (bare) base.RemoveSections();
    auto check = [&](const string& label, const Image& input, bool valid) {
      const auto path = stem + (bare ? "-defs-bare-" : "-defs-") + label;
      Write(path, input.bytes);
      const auto rows = Export(tools, path, path + "-out", 0);
      const auto manifest = Json::parse(Read(path + "-out/manifest.json"));
      const auto& module = manifest.at("module");
      Require(rows.size() == 2 && module.value("diagnostics", Json::object())
                  .value("incomplete_versions", false) == !valid, manifest.dump());
      for (const auto& row : rows) {
        Require(row.contains("source") && row.contains("versioned_symbols") == valid, row.dump());
        if (!valid) continue;
        const auto& names = row.at("versioned_symbols");
        Require(names.size() == 1, row.dump());
        const auto& symbol = names.at(0);
        const bool earlier = row.at("va") == rows.at(0).at("va");
        Require(symbol.at("name") == "shared_value" && symbol.at("index") > 0 &&
                symbol.at("version") == (earlier ? "FIRST" : "SECOND") &&
                symbol.at("non_default") == earlier && !symbol.at("weak").get<bool>(), row.dump());
      }
    };
    check("original", base, true);
    // A hidden global version index denotes a non-default name with
    // no named version. It must never inherit the file's base name.
    const auto indices = base.Offset(base.Get(declarations.at(DT_VERSYM)));
    const auto symbols = base.Offset(base.Get(declarations.at(DT_SYMTAB)));
    const auto original_rows = Json::parse(Read(stem + (bare ? "-defs-bare-" : "-defs-") +
                                                "original-out/manifest.json"));
    const auto ordinal = original_rows.at("entries").at(0).at("versioned_symbols").at(0)
                             .at("index").get<uint64_t>();
    Require((base.Get(symbols + 24 * ordinal + 4, 1) & 15) == STT_FUNC, "function symbol");
    auto unnamed = base;
    unnamed.Set(indices + ordinal * 2, 0x8001, 2);
    const auto unnamed_path = stem + (bare ? "-bare-unnamed" : "-unnamed");
    Write(unnamed_path, unnamed.bytes);
    const auto unnamed_rows = Export(tools, unnamed_path, unnamed_path + "-out", 0);
    const auto& special = unnamed_rows.at(0).at("versioned_symbols").at(0);
    Require(special.at("non_default") == true && special.at("name") == "shared_value" &&
            !special.contains("version") && special.at("index") == ordinal, special.dump());
    unnamed.Set(indices + ordinal * 2, 0x7fff, 2);
    check("unknown-index", unnamed, false);
    // Two definition headers may point at the same complete name chain.
    // Reuse the first public version's name for the base declaration.
    auto shared = base;
    const auto shared_aux = first_def + base.Get(first_def + 12, 4);
    shared.Set(base_def + 12, shared_aux - base_def, 4);
    shared.Set(base_def + 8, base.Get(first_def + 8, 4), 4);
    check("shared", shared, true);
    auto stale = shared;
    stale.Set(first_def + 8, base.Get(first_def + 8, 4) ^ 1, 4);
    check("shared-mismatched-hash", stale, false);
    shared.Set(base_def + 6, 2, 2);
    check("inconsistent", shared, false);
    shared = base;
    shared.Set(base_def + 12, first_def - base_def, 4);
    check("header-alias", shared, false);
    shared.Set(base_def + 12, shared_aux - base_def - 4, 4);
    check("partial-alias", shared, false);
    auto broken = base;
    broken.Set(last_def + 8, base.Get(last_def + 8, 4) ^ 1, 4);
    check("definition-hash", broken, false);
    broken = base;
    broken.Set(last_aux, base.Get(shared_aux, 4), 4);
    check("definition-renamed", broken, false);
    broken = base;
    broken.Set(last_def + 4, base.Get(first_def + 4, 2), 2);
    check("duplicate", broken, false);
    broken = base;
    broken.Set(last_aux + 4, 0, 4);
    check("parent", broken, false);
    broken = base;
    broken.Set(last_aux, base.Get(declarations.at(DT_STRSZ)), 4);
    check("name", broken, false);
    broken = base;
    broken.Set(first_def + 16, 20, 4);
    check("cross", broken, false);
    broken = base;
    broken.Set(declarations.at(DT_VERDEFNUM), UINT64_MAX);
    check("count", broken, false);
    check("again", base, true);
  }
  if (!big) {
    for (unsigned count : {200u, 201u, 400u, 800u}) {
      const auto path = stem + "-group-" + std::to_string(count);
      string code = floating_guest::Function("original", "ret");
      for (unsigned i = 0; i < count; ++i) {
        const auto id = std::to_string(i);
        code += ".weak alias" + id + "\n.set alias" + id + ",original\n.symver alias" +
                id + ",export" + id + (i % 2 ? "@FIRST\n" : "@@SECOND\n");
      }
      assemble(path, code);
      RunChecked({"aarch64-linux-gnu-ld", "-shared", "--version-script", stem + ".map",
                  path + ".o", "-o", path});
      const auto rows = Export(tools, path, path + "-out", 0);
      Require(rows.size() == 1, "aliases split a body");
      const auto& group = rows.at(0).at("versioned_symbols");
      Require(group.size() == count, "lost versioned aliases");
      std::vector<bool> seen(count);
      uint64_t previous = 0;
      for (const auto& symbol : group) {
        const auto name = symbol.at("name").get<string>();
        const auto ordinal = std::stoul(name.substr(6));
        Require(ordinal < count && !seen[ordinal] && name.starts_with("export") &&
                symbol.at("weak") == true && symbol.at("index") > previous &&
                symbol.at("version") == (ordinal % 2 ? "FIRST" : "SECOND") &&
                symbol.at("non_default") == bool(ordinal % 2), symbol.dump());
        seen[ordinal] = true;
        previous = symbol.at("index").get<uint64_t>();
      }
    }
  }
  assemble(stem, ".symver previous,shared_value@FIRST\n" +
                 floating_guest::Function("entry", "bl previous\nb shared_value"));
  Write(stem + "-client.map", "PUBLIC { global: entry; };\n");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "--hash-style=both",
              "--version-script", stem + "-client.map", stem + ".o", stem + ".so", "-o", stem + "-both"});
  Image mixed{Read(stem + "-both"), big};
  const auto mixed_tags = mixed.TagValues(true);
  const auto definitions = mixed.Offset(mixed.Get(mixed_tags.at(DT_VERDEF)));
  const auto definition = definitions + mixed.Get(definitions + 16, 4);
  const auto requirements = mixed.Offset(mixed.Get(mixed_tags.at(DT_VERNEED)));
  const auto requirement = requirements + mixed.Get(requirements + 8, 4);
  for (bool bare : {false, true}) {
    for (bool collision : {false, true}) {
      auto image = mixed;
      if (bare) image.RemoveSections();
      if (collision) image.Set(requirement + 6, image.Get(definition + 4, 2), 2);
      const auto path = stem + (bare ? "-mixed-bare" : "-mixed") + (collision ? "-collision" : "-ok");
      Write(path, image.bytes);
      const auto rows = Export(tools, path, path + "-out", 3);
      const auto& entry = rows.at(0);
      Require(entry.at("refused") == "unresolved_call_target" &&
              entry.contains("versioned_symbols") == !collision, entry.dump());
      if (!collision)
        Require(entry.at("versioned_symbols").at(0).at("version") == "PUBLIC", entry.dump());
      for (const auto& call : entry.at("call_summary").at("calls"))
        Require(call.at("link_symbol").contains("required_version") == !collision, call.dump());
    }
  }
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "--hash-style=both",
              stem + ".o", stem + ".so", "-o", stem});
  Image original{Read(stem), big};
  const auto tags = original.TagValues(true);
  const auto needs = original.Offset(original.Get(tags.at(DT_VERNEED)));
  const auto first = needs + original.Get(needs + 8, 4);
  const auto second = first + original.Get(first + 12, 4);
  Require(original.Get(needs + 2, 2) == 2 && second > first, "expected two versions");
  for (bool bare : {false, true}) {
    auto base = original;
    if (bare) base.RemoveSections();
    auto check = [&](const string& suffix, const Image& image, bool valid, bool weak = false) {
      const auto path = stem + (bare ? "-bare-" : "-full-") + suffix;
      Write(path, image.bytes);
      const auto out = path + "-out";
      const auto rows = Export(tools, path, out, 3);
      const auto manifest = Json::parse(Read(std::filesystem::path(out) / "manifest.json"));
      const auto& module = manifest.at("module");
      Require(!module.at("incomplete").get<bool>() &&
              (module.contains("diagnostics") &&
               module.at("diagnostics").value("incomplete_versions", false)) == !valid, module.dump());
      const auto& row = rows.at(0);
      Require(row.at("refused") == "unresolved_call_target", row.dump());
      const auto& calls = row.at("call_summary").at("calls");
      const auto body = Read(std::filesystem::path(out) / row.at("reading").at("path").get<string>());
      for (unsigned i = 0; i != 2; ++i) {
        const auto& edge = calls.at(i);
        const auto& link = edge.at("link_symbol");
        const string version = i ? "SECOND" : "FIRST";
        Require(edge.at("implementation") == "unknown" && link.at("name") == "shared_value" &&
                link.contains("required_version") == valid, edge.dump());
        Require((body.find("version \"" + version + "\" requested from \"example.abi\"") != string::npos)
                    == valid, body);
        if (valid) {
          const auto& requirement = link.at("required_version");
          Require(requirement == Json{{"name", version}, {"dependency", dependency}, {"weak", weak}},
                  requirement.dump());
          bool matched = false;
          for (const auto& symbol : module.at("undefined_symbols"))
            if (symbol.at("index") == link.at("index"))
              matched = symbol.at("required_version") == requirement;
          Require(matched, module.dump());
        }
      }
    };
    check("ok", base, true);
    auto optional = base;
    for (auto aux : {first, second}) {
      optional.Set(aux + 4, 2, 2);
      optional.Set(aux + 6, 0x8000 | base.Get(aux + 6, 2), 2);
    }
    check("weak", optional, true, true);
    auto broken = base;
    broken.Set(second, base.Get(second, 4) ^ 1, 4);
    check("requirement-hash", broken, false);
    broken = optional;
    broken.Set(first + 8, base.Get(second + 8, 4), 4);
    check("weak-renamed", broken, false);
    broken = base;
    broken.Set(second + 6, base.Get(first + 6, 2), 2);
    check("duplicate", broken, false);
    broken = base;
    broken.Set(first + 12, 0, 4);
    check("truncated", broken, false);
    broken = base;
    broken.Set(second + 8, base.Get(tags.at(DT_STRSZ)), 4);
    check("name", broken, false);
    broken = base;
    broken.Set(tags.at(DT_VERSYM), UINT64_MAX - 1);
    check("overflow", broken, false);
    check("again", base, true);
  }
  // Match the exact versioned aliases without importing the provider's
  // function numbering into the caller's transfer or recovery proof.
  const auto definitions_out = Json::parse(Read(stem + "-defs-original-out/manifest.json"));
  const auto caller = Json::parse(Read(stem + "-full-ok-out/manifest.json"));
  const auto& endpoints = definitions_out.at("entries");
  const auto& calls = caller.at("entries").at(0).at("call_summary").at("calls");
  auto hidden = provider;
  const auto symbols = provider.Offset(provider.Get(declarations.at(DT_SYMTAB)));
  const auto first_symbol = endpoints.at(0).at("versioned_symbols").at(0).at("index").get<uint64_t>();
  hidden.Set(symbols + 24 * first_symbol + 5, STV_HIDDEN, 1);
  Write(stem + "-hidden", hidden.bytes);
  // A shared object can also have an interpreter. Insert it before the loads.
  auto dual = provider;
  const auto ph = dual.Get(32);
  const auto spare = dual.Segment(PT_GNU_RELRO);
  dual.bytes.replace(ph + 56, spare - ph, provider.bytes, ph, spare - ph);
  const auto text = dual.Get(declarations.at(DT_STRTAB)) + dual.Get(declarations.at(DT_SONAME));
  dual.Set(ph, PT_INTERP, 4);
  dual.Set(ph + 4, PF_R, 4);
  dual.Set(ph + 8, dual.Offset(text));
  dual.Set(ph + 16, text);
  dual.Set(ph + 24, text);
  dual.Set(ph + 32, dependency.size() + 1);
  dual.Set(ph + 40, dependency.size() + 1);
  dual.Set(ph + 48, 1);
  Write(stem + "-dual", dual.bytes);
  dual.Set(declarations.at(DT_HASH) - 8, DT_FLAGS_1);
  dual.Set(declarations.at(DT_HASH), DF_1_PIE);
  Write(stem + "-pie", dual.bytes);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-soname", "other.abi",
              "--version-script", stem + ".map", stem + "-provider.o", "-o", stem + "-other"});
  const auto output = stem + "-references";
  const auto run = cli_fixture::RunSeparate({tools.engine, "d", stem, "--json", "-o", output,
      "--elf-provider", stem + ".so", "--elf-provider=" + stem + "-defs-bare-original",
      "--elf-provider", stem + "-hidden", "--elf-provider", stem + "-other",
      "--elf-provider", stem + "-defs-definition-hash",
      "--elf-provider", stem + "-dual", "--elf-provider", stem + "-pie"});
  Require(run.status == 3, run.error + run.output);
  const auto manifest = Json::parse(Read(output + "/manifest.json"));
  const auto& refs = manifest.at("provider_references");
  Require(refs.size() == 7 && refs == Json::parse(run.output).at("provider_references") &&
          manifest.at("entries") == caller.at("entries") && !caller.contains("provider_references"),
          manifest.dump());
  const auto& sources = manifest.at("provider_sources");
  Require(sources.size() == refs.size() && sources.at(0).at("roots") == Json::array({0, 1}) &&
          sources.at(2).at("roots") == Json::array({1}) && sources.at(3).at("definitions").empty() &&
          !std::filesystem::exists(output + "/provider_3"), sources.dump());
  for (unsigned i : {0u, 1u}) {
    const auto& definition = sources.at(i).at("definitions").at(0);
    Require(sources.at(i).at("provider_index") == i && definition.at("function") == 0 &&
            definition.at("va") == endpoints.at(0).at("va") &&
            definition.at("source") == "provider_" + std::to_string(i) + "/function_0.pseudo.c" &&
            Source(output, definition) == Source(stem + "-defs-original-out", endpoints.at(0)), sources.dump());
  }
  for (unsigned i = 0; i < refs.size(); ++i) {
    const auto& item = refs.at(i);
    Require(item.at("provider_index") == i && item.at("binding_verified") == false &&
            item.at("other_named_functions").empty() && item.at("other_named_resolvers").empty() &&
            item.at("sha256").get<string>().size() == 64, item.dump());
  }
  const auto& matches = refs.at(0).at("matches");
  Require(matches.size() == 2 && matches == refs.at(1).at("matches") &&
          refs.at(0).at("sha256") != refs.at(1).at("sha256") &&
          refs.at(2).at("matches") == Json::array({matches.at(1)}) &&
          refs.at(3).at("matches").empty() && refs.at(4).at("matches").empty() &&
          refs.at(5).at("matches") == matches && refs.at(6).at("matches").empty(), refs.dump());
  const auto& version_links = manifest.at("provider_links");
  Require(version_links.size() == 2 && !caller.contains("provider_links"), version_links.dump());
  for (const auto& group : version_links) {
    const auto& sites = group.at("sites");
    const auto& references = group.at("references");
    const auto index = group.at("import_index") == matches.at(0).at("import_index") ? 0u : 1u;
    Require(sites.size() == 1 && sites.front().at("function") == 0 &&
            sites.front().at("byte_offset") == calls.at(index).at("byte_offset") &&
            references.size() == 3 + index, group.dump());
    for (const auto& ref : references) {
      const auto& provider_ref = refs.at(ref.at("provider_index").get<unsigned>());
      Require(ref.at("group") == "matches" &&
              provider_ref.at("matches").at(ref.at("index").get<unsigned>()) == matches.at(index),
              group.dump());
    }
  }
  for (unsigned i = 0; i < 2; ++i) {
    const auto& endpoint = endpoints.at(i);
    const auto& link = calls.at(i).at("link_symbol");
    const auto& match = matches.at(i);
    Require(match.at("import_index") == link.at("index") && match.at("provider_function") == i &&
            match.at("provider_va") == endpoint.at("va") && match.at("non_default") == !i &&
            match.at("definition_index") == endpoint.at("versioned_symbols").at(0).at("index"),
            match.dump());
  }
  const auto inspect = cli_fixture::RunSeparate({tools.engine, "i", stem + "-bare-ok", "--json",
                                                 "--elf-provider", stem + ".so"});
  Require(inspect.status == 0 && Json::parse(inspect.output).at("provider_references").at(0) == refs.at(0),
          inspect.error + inspect.output);
  const auto missing = cli_fixture::RunSeparate({tools.engine, "d", stem, "--json", "-o", stem + "-absent",
                                                 "--elf-provider", stem + "-missing"});
  Require(missing.status == 1 && !std::filesystem::exists(stem + "-absent") &&
          Json::parse(missing.output).at("error") == "provider_open_failed", missing.output);

  // An unversioned reference can name a default definition in any direct
  // dependency. Two libraries and an alias must retain distinct identities.
  const auto plain = stem + "-plain";
  assemble(plain, floating_guest::Function("primary", "ret") +
                 ".weak shared_value\n.type shared_value,%function\n.set shared_value,primary\n");
  for (const auto& library : {dependency, string("another.abi")})
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-soname", library,
                plain + ".o", "-o", plain + library});
  const auto client = plain + "-client";
  const string pointer = "adrp x10,.Lpointer\nldr x9,[x10,:lo12:.Lpointer]\n";
  {
    using floating_guest::Function;
    const auto image = plain + "-choices";
    const string choose = pointer + "cmp x0,#0\ncsel x9,x9,x1,eq\n";
    assemble(image, Function("choice", choose + "cbz x2,1f\nbr x9\n1: br x9") +
             Function("derived", choose + "eor x9,x9,x3\nbr x9") +
             Function("inside", "bl .Lchoose\nret") + ".Lchoose:\n" + choose + "br x9\n"
             ".data\n.balign 8\n.Lpointer: .quad shared_value\n");
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", "--no-as-needed",
                image + ".o", plain + dependency, plain + "another.abi", "-o", image});
    const auto original = Export(tools, image, image + "-alone", 3);
    RunChecked({tools.engine, "d", image, "-o", image + "-refs",
                "--elf-provider", plain + dependency, "--elf-provider", plain + "another.abi"}, 3);
    const auto joined = Json::parse(Read(image + "-refs/manifest.json"));
    const auto& groups = joined.at("provider_links");
    Require(joined.at("entries") == original && groups.size() == 1, joined.dump());
    const auto& group = groups.front();
    Require(!group.at("binding_verified") && group.at("references").size() == 2 &&
            group.at("sites").empty() && !group.contains("prefix_sites") &&
            group.at("source_candidates").size() == 2, group.dump());
    unsigned functions = 0;
    for (const auto& source : group.at("source_candidates")) {
      const bool function = source.contains("function");
      functions += function;
      const auto& region = function ? original.at(source.at("function").get<size_t>()).at("entry_region")
          : joined.at("called_prefixes").at(source.at("prefix").get<string>());
      const auto& slot = region.at("target_sources").at(source.at("target_source").get<size_t>()).at("slot_import");
      Require((function ? region.at("transfers").size() == 2 : source.at("group") == "called_prefixes") &&
              !source.contains("byte_offset") && slot.at("slot_va") == source.at("slot_va") &&
              source.at("requires_bias_multiple_of") == 4096 && slot.at("index") == group.at("import_index"),
              source.dump());
    }
    Require(functions == 1, group.dump());
  }
  {
    using floating_guest::Function;
    const auto image = plain + "-fragments";
    assemble(image, Function("one", "bl .Lshared\nret") + Function("two", "b .Lshared") +
             Function("lookup", "bl .Llookup\nret") + Function("changed", "bl .Lchanged\nret") +
             Function("resume", "blr x2") + "bl shared_value\nret\n"
             ".Lshared:\nadd x0,x0,#1\nb shared_value\n"
             ".Llookup:\n" + pointer + "br x9\n.Lchanged:\n" + pointer + "mov x9,x2\nbr x9\n"
             ".data\n.balign 8\n.Lpointer: .quad shared_value\n");
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s", "--no-as-needed",
                image + ".o", plain + dependency, plain + "another.abi", "-o", image});
    const auto original = Export(tools, image, image + "-alone", 3);
    const auto alone = Json::parse(Read(image + "-alone/manifest.json"));
    RunChecked({tools.engine, "d", image, "-o", image + "-refs",
                "--elf-provider", plain + dependency, "--elf-provider", plain + "another.abi"}, 3);
    const auto joined = Json::parse(Read(image + "-refs/manifest.json"));
    const auto& groups = joined.at("provider_links");
    Require(!alone.contains("provider_links") && joined.at("entries") == original &&
            joined.at("called_prefixes") == alone.at("called_prefixes") &&
            joined.at("extent_prefixes") == alone.at("extent_prefixes") &&
            groups.size() == 1 && groups.front().at("references").size() == 2 &&
            groups.front().at("sites").empty() && !groups.front().at("binding_verified"), groups.dump());
    const auto& group = groups.front();
    unsigned calls = 0, tails = 0, jumps = 0;
    for (const auto& site : group.at("prefix_sites")) {
      const auto& prefix = joined.at(site.at("group").get<string>()).at(site.at("prefix").get<string>());
      Require(!site.contains("function") && !prefix.at("binding_verified"), site.dump());
      if (site.at("kind") == "jump") {
        ++jumps;
        const auto& slot = prefix.at("jump_boundaries").front().at("target_load").at("slot_import");
        Require(site.at("group") == "called_prefixes" && site.at("byte_offset") == 8 &&
                site.at("evidence") == "pointer_load" && site.at("requires_bias_multiple_of") == 4096 &&
                slot.at("slot_va") == site.at("slot_va") && slot.at("index") == group.at("import_index"), site.dump());
      } else {
        const bool tail = site.at("kind") == "tail";
        ++(tail ? tails : calls);
        const auto& edge = prefix.at(tail ? "tail_requests" : "call_requests").front();
        const auto text = Read(image + "-refs/" + prefix.at("path").get<string>());
        Require(!edge.at("link_symbol").at("weak") && text.find("weak symbol") == string::npos &&
                text.find(tail ? "+4 tail declared import \"shared_value\"" : "+0 call declared import \"shared_value\"")
                    != string::npos, text);
        Require(site.at("group") == (tail ? "called_prefixes" : "extent_prefixes") &&
                site.at("byte_offset") == (tail ? 4 : 0) && site.at("evidence") == "procedure_linkage_table" &&
                edge.at("link_symbol").at("slot_va") == site.at("slot_va") &&
                edge.at("link_symbol").at("index") == group.at("import_index"), site.dump());
      }
    }
    Require(calls == 1 && tails == 1 && jumps == 1, group.dump());
  }
  assemble(client, floating_guest::Function("invoke", "b shared_value") +
                   floating_guest::Function("indirect", pointer + "blr x9\nret") +
                   floating_guest::Function("jump_pointer", pointer + "br x9") +
                   floating_guest::Function("after_call", "blr x1\n" + pointer + "blr x9\nret") +
                   floating_guest::Function("overwritten", pointer + "mov x9,x2\nbr x9") +
                   ".data\n.balign 8\n.Lpointer: .quad shared_value\n");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "--no-as-needed",
              client + ".o", plain + dependency, plain + "another.abi", "-o", client});
  const auto baseline = Export(tools, client, client + "-out", 3);
  const auto& link = baseline.at(0).at("call_summary").at("calls").at(0).at("link_symbol");
  auto library = Image{Read(plain + dependency), big};
  library.RemoveSections();
  Write(plain + "-bare", library.bytes);
  const auto default_index = matches.at(1).at("definition_index").get<uint64_t>();
  auto local = provider;
  local.Set(provider.Offset(provider.Get(declarations.at(DT_VERSYM))) + 2 * default_index, 0, 2);
  Write(plain + "-local", local.bytes);
  const auto report = Json::parse(RunChecked({tools.engine, "d", client, "--json", "-o", client + "-refs",
      "--elf-provider", plain + dependency, "--elf-provider", plain + "-bare",
      "--elf-provider", plain + "another.abi", "--elf-provider", stem + ".so",
      "--elf-provider", stem + "-other", "--elf-provider", plain + "-local",
      "--elf-provider", stem + "-defs-definition-hash"}, 3));
  const auto& candidates = report.at("provider_references");
  const auto plain_manifest = Json::parse(Read(client + "-refs/manifest.json"));
  const auto& links = plain_manifest.at("provider_links");
  Require(links.size() == 1 && links.front().at("binding_verified") == false &&
          links.front().at("import_index") == link.at("index") &&
          links.front().at("references").size() == 5 && !report.contains("provider_links"), links.dump());
  const auto& sites = links.front().at("sites");
  Require(sites.size() == 4 && sites[0].at("kind") == "tail" &&
          sites[0].at("evidence") == "procedure_linkage_table" && sites[0].at("slot_va") == link.at("slot_va") &&
          sites[1].at("kind") == "call" && sites[2].at("kind") == "jump" && sites[3].at("kind") == "call",
          sites.dump());
  for (unsigned i = 1; i < 4; ++i) {
    const auto& site = sites.at(i);
    Require(site.at("function") == i && site.at("byte_offset") == (i == 3 ? 12 : 8) &&
            site.at("evidence") == "pointer_load" && site.at("requires_bias_multiple_of") == 4096 &&
            site.at("slot_va") == sites[1].at("slot_va") && site.at("slot_va") != link.at("slot_va") &&
            !baseline.at(i).contains("source"), sites.dump());
  }
  for (unsigned i = 0; i < 5; ++i) {
    const auto& ref = links.front().at("references").at(i);
    Require(ref.at("provider_index") == i && ref.at("index") == 0 &&
            ref.at("group") == (i == 4 ? "other_named_functions" : "unversioned_matches"), ref.dump());
  }
  Require(candidates.size() == 7 && plain_manifest.at("entries") == baseline &&
          plain_manifest.at("provider_references") == candidates, report.dump());
  for (unsigned i = 0; i < candidates.size(); ++i) {
    const auto& item = candidates.at(i);
    const auto& list = item.at("unversioned_matches");
    Require(item.at("matches").empty() && !item.at("binding_verified").get<bool>() &&
            item.at("other_named_functions").size() == (i == 4 ? 1u : 0u) &&
            list.size() == (i < 4 ? 1u : 0u), item.dump());
    if (list.empty()) continue;
    const auto& entry = list.at(0);
    Require(entry.at("import_index") == link.at("index") && entry.at("non_default") == false &&
            entry.at("weak") == (i < 3) && entry.at("provider_function") == (i == 3 ? 1 : 0),
            item.dump());
    if (i == 3) Require(entry.at("definition_index") == default_index, item.dump());
  }
  Require(candidates.at(0).at("unversioned_matches") == candidates.at(1).at("unversioned_matches"),
          candidates.dump());

  // Equal ordinals in different snapshots have disjoint definitions.
  // A failed provider must neither borrow a prior body nor hide a later one.
  const auto chain = plain + "-chain";
  const auto blocked = plain + "-blocked";
  assemble(chain, floating_guest::Function("shared_value", "b helper") + ".hidden helper\n" +
                  floating_guest::Function("helper", "add x0,x0,#13\nret") +
                  floating_guest::Function("unrelated", "ret"));
  assemble(blocked, floating_guest::Function("shared_value", "b unknown_target"));
  const auto truncated = plain + "-truncated";
  assemble(truncated, floating_guest::Function("shared_value", "str x30,[sp,#-16]!\nbl unknown_target"));
  const auto split = plain + "-split";
  const auto indexed = plain + "-indexed";
  const auto saved = plain + "-saved";
  assemble(saved, floating_guest::Function("shared_value", "mov x19,x0\nret"));
  assemble(split, floating_guest::Function("shared_value", "cbz x2,1f\nbr x9\n1: br x11"));
  assemble(indexed, floating_guest::Function("shared_value", "ldr x12,[x0,x1,lsl #3]\nbr x12"));
  const auto verified = plain + "-verified";
  const auto tentative = plain + "-tentative";
  const auto unknown = plain + "-unknown";
  for (const auto& path : {verified, tentative, unknown}) {
    const string personality = path == unknown ? "unknown_personality" : "__gxx_personality_v0";
    const string frame = path == tentative ? ".cfi_b_key_frame\n" : "";
    assemble(path, floating_guest::Function("shared_value", ".cfi_startproc\n" + frame + ".cfi_personality 0x1b," +
        personality + "\n.cfi_lsda 0x1b,.Ltable\nblr x5\nblr x6\nret\nblr x7\nret\n.cfi_endproc") +
        floating_guest::Function(personality, "ret") + ".hidden " + personality +
        "\n.section .gcc_except_table,\"a\",%progbits\n.Ltable: .byte 255,255,1,4,0,4,12,0\n");
  }
  for (const auto& path : {chain, blocked, truncated, split, indexed, saved, verified, tentative, unknown})
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-soname", dependency,
                path + ".o", "-o", path});
  const auto standalone = Export(tools, chain, chain + "-out", 0, "arm64");
  const auto directory = chain + "-export";
  const auto summary = Json::parse(RunChecked({tools.engine, "d", client, "--json", "-o", directory,
      "--target-profile", "arm64", "--elf-provider", chain, "--elf-provider", blocked,
      "--elf-provider", plain + dependency, "--elf-provider", truncated, "--elf-provider", split,
      "--elf-provider", indexed, "--elf-provider", saved, "--elf-provider", verified,
      "--elf-provider", tentative, "--elf-provider", unknown}, 3));
  const auto exported = Json::parse(Read(directory + "/manifest.json"));
  const auto& libraries = exported.at("provider_sources");
  Require(summary.at("written") == 0 && libraries.at(0).at("profile_origin") == "explicit" &&
          libraries.at(0).at("roots") == Json::array({0}) &&
          libraries.at(1).at("unavailable") == Json::array({0}) &&
          libraries.at(1).at("definitions").empty() && !std::filesystem::exists(directory + "/provider_1/function_0.pseudo.c") &&
          libraries.at(2).at("definitions").size() == 1, libraries.dump());
  Require(libraries.at(0).at("readings").empty(), libraries.dump());
  const auto& rejected = libraries.at(9).at("readings").at(0);
  const auto& rejected_boundary = rejected.at("exception_boundary");
  Require(rejected_boundary.at("handlers") == "not_projected" &&
          !rejected_boundary.contains("verified_layout") && !rejected_boundary.contains("candidate_layout") &&
          !rejected_boundary.contains("selection") && !rejected.at("calls").at(0).contains("table_exception_route") &&
          !rejected.at("calls").at(0).contains("candidate_exception_route"), rejected.dump());
  for (unsigned i : {7u, 8u}) {
    const bool known = i == 7;
    const auto& path = known ? verified : tentative;
    const auto original = Export(tools, path, path + "-out", 3, "arm64");
    const auto& reference = original.at(0).at("reading");
    const auto& view = libraries.at(i).at("readings").at(0);
    const auto& boundary = view.at("exception_boundary");
    const auto key = known ? "table_exception_route" : "candidate_exception_route";
    const auto region = known ? "landing_paths" : "candidate_handlers";
    const auto& calls = view.at("calls");
    Require(boundary.contains("verified_layout") == known && boundary.contains("candidate_layout") != known &&
            boundary.contains("selection") == known && !view.at("executable") &&
            calls.at(0).at(key).at("landing_offset") == 12 && calls.at(1).at(key).at("coverage") == "gap" &&
            boundary.at(region).at("calls").at(0).at(key).at("coverage") == "gap" &&
            !boundary.at(region).at("executable"), view.dump());
    const auto text = Read(directory + "/" + view.at("path").get<string>());
    Require(text.find(string(region) + "(landing, s)") != string::npos, text);
    if (known) {
      const auto file = boundary.at("selection").at("path").get<string>();
      Require(file.starts_with("provider_7/") && Read(directory + "/" + file) ==
              Read(path + "-out/" + reference.at("exception_boundary").at("selection").at("path").get<string>()),
              boundary.dump());
    }
  }
  Require(!libraries.at(0).contains("loaded_dispatch") && !libraries.at(2).contains("loaded_prefixes") &&
          !libraries.at(0).contains("machine_entries"), libraries.dump());
  string machine = "using u64=unsigned long long;\nstruct RegisterState {u64 x0=17,x2=0,x9=9,x11=11,x19=0,x30=31;};\n";
  for (unsigned i : {1u, 3u, 4u, 5u, 6u}) {
    const auto& library = libraries.at(i);
    const auto& entry = library.at("machine_entries").at(0);
    const bool prefix = i >= 3 && i <= 5;
    const auto& table = library.at(prefix ? "loaded_prefixes" : "loaded_dispatch");
    const auto folder = "provider_" + std::to_string(i) + "/";
    Require(entry.at("function") == 0 && !entry.at("strict") && !entry.at("binding_verified") &&
            library.at("unavailable") == Json::array({0}) && table.at("entries") == 1 &&
            !table.at("binding_verified") && !table.at("global_dispatch") &&
            table.at("path").get<string>().starts_with(folder), library.dump());
    const auto& proof = i == 1 ? entry.at("open_adapter") : entry.at("semantic_verification").at(
        i == 3 ? "range_prefix" : i == 6 ? "state_leaf" : "jump_prefix");
    Require(proof.at("path").get<string>().starts_with(folder) &&
            !Read(directory + "/" + proof.at("path").get<string>()).empty(), entry.dump());
    if (i == 3 || i == 5) continue;
    machine += "namespace lib" + std::to_string(i) + " {\nconstexpr u64 entry=" + entry.at("va").dump() +
               "ull;\n#include \"" + directory + "/" + table.at("path").get<string>() + "\"\n}\n";
  }
  machine += "constexpr u64 target=" + libraries.at(1).at("readings").at(0).at("calls").at(0).at("target_va").dump() +
      R"cpp(ull;
struct Host {
  u64 bias;
  unsigned queries=0,events=0;
  explicit Host(u64 b):bias(b){}
  u64 image_load_bias(){if(++queries!=1)throw 1;return bias;}
  void tail(RegisterState& s,u64 pc,u64 dest){
    if(pc!=bias+lib1::entry||dest!=bias+target||s.x30!=31||++events!=1)throw 2;
  }
  void before_jump(RegisterState& s,u64 pc,u64 dest){
    if(pc!=bias+lib4::entry+(s.x2?4:8)||dest!=(s.x2?9:11)||++events!=1)throw 3;
  }
  void return_to(RegisterState& s,u64 dest){
    if(dest!=31||s.x19!=17||++events!=1)throw 4;
  }
};
int main(){
  for(unsigned i=0;i<2;++i){
    RegisterState s;
    s.x2=i;
    lib1::LoadedInstance<Host> first{0x200000};
    lib4::LoadedPrefixes<Host> second{0x300000};
    lib6::LoadedInstance<Host> third{0x400000};
    if(first.try_entry(s,second.bias+lib4::entry)||second.try_prefix(s,first.bias+lib1::entry)||
       third.try_entry(s,third.bias+lib6::entry+4)||s.x19||first.events||second.events||third.events)return 1;
    if(!first.try_entry(s,first.bias+lib1::entry)||!second.try_prefix(s,second.bias+lib4::entry)||
       !third.try_entry(s,third.bias+lib6::entry)||first.events!=1||second.events!=1||third.events!=1)return 2;
  }
}
)cpp";
  Write(chain + "-machine.cc", machine);
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", chain + "-machine.cc", "-o", chain + "-machine.o"});
  RunChecked({tools.compiler, chain + "-machine.o", "-o", chain + "-machine"});
  RunChecked({"./" + chain + "-machine"});
  for (unsigned i : {1u, 3u}) {
    const auto& library = libraries.at(i);
    const auto& view = library.at("readings").at(0);
    const auto path = "provider_" + std::to_string(i) + "/function_0.reading.txt";
    Require(library.at("unavailable") == Json::array({0}) && library.at("definitions").empty() &&
            view.at("function") == 0 && view.at("path") == path && view.at("strict") == false &&
            view.at("executable") == false && view.at("effects") == "unknown" && view.contains("refused") &&
            view.at("calls").at(0).at("link_symbol").at("name") == "unknown_target" &&
            view.at("calls").at(0).at("tail") == (i == 1) &&
            Read(directory + "/" + path).find("Reading only") != std::string::npos, library.dump());
    if (i == 3)
      Require(view.at("incomplete_before") == 8 && view.at("continuation") == "bounded_paths", view.dump());
  }
  const auto& fragment = libraries.at(4);
  Require(fragment.at("definitions").empty() && fragment.at("unavailable") == Json::array({0}) &&
          fragment.at("readings").size() == 1, fragment.dump());
  const auto& region = fragment.at("readings").at(0);
  Require(region.value("scope", "") == "entry_region" && region.at("calls").empty() &&
          region.at("instructions") == 1 && region.at("continuation") == "bounded_paths" &&
          region.at("executable") == false && region.at("strict") == false, region.dump());
  const auto& jumps = region.at("jump_boundaries");
  Require(jumps.size() == 2 && jumps.at(0).at("byte_offset") == 4 && jumps.at(1).at("byte_offset") == 8 &&
          jumps.at(0).at("target_register") == 9 && jumps.at(1).at("target_register") == 11 &&
          !jumps.at(0).contains("target_va") && !jumps.at(1).contains("target_va"), jumps.dump());
  const auto split_rows = Export(tools, split, split + "-out", 3, "arm64");
  const auto original_region = Read(split + "-out/" + split_rows.at(0).at("entry_region").at("path").get<string>());
  const auto body = Read(directory + "/" + region.at("path").get<string>());
  Require(body.ends_with(original_region.substr(original_region.find('\n') + 1)), body);
  // When a richer projection exists, preserve its array access and publish only that projection.
  const auto& projected = libraries.at(5).at("readings");
  Require(projected.size() == 1 && !projected.at(0).contains("scope") &&
          projected.at(0).at("jump_boundaries").at(0).at("target_register") == 12 &&
          Read(directory + "/" + projected.at(0).at("path").get<string>()).find("entry0_elements64[") !=
              string::npos, projected.dump());
  const auto& bodies = libraries.at(0).at("definitions");
  Require(bodies.size() == 2 && bodies.at(0).at("targets") == Json::array({1}) &&
          bodies.at(1).at("targets").empty(), bodies.dump());
  for (unsigned i : {0u, 1u})
    Require(Source(directory, bodies.at(i)) == Source(chain + "-out", standalone.at(i)), bodies.dump());
  const auto host = chain + "-host";
  Write(host + ".cc", "using u64=unsigned long long;\nstruct RegisterState { u64 x0; };\n" +
        Source(directory, bodies.at(1)) + "\n" + Source(directory, bodies.at(0)) +
        "\nint main(){ RegisterState s{31}; function_0(s); return s.x0!=44; }\n");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", host + ".cc", "-o", host + ".o"});
  RunChecked({tools.compiler, host + ".o", "-o", host});
  RunChecked({"./" + host});

  // A verified procedure slot can support a candidate for an untyped
  // declaration. The independent data reference cannot stand in for it.
  Image untyped{Read(client), big};
  const auto slot_tags = untyped.TagValues(true);
  const auto ordinal = link.at("index").get<uint64_t>();
  const auto info = untyped.Offset(untyped.Get(slot_tags.at(DT_SYMTAB))) + 24 * ordinal + 4;
  const auto jump = untyped.Offset(untyped.Get(slot_tags.at(DT_JMPREL)));
  const auto data = untyped.Offset(untyped.Get(slot_tags.at(DT_RELA)));
  Require(untyped.Get(jump + 8) == ((ordinal << 32) | R_AARCH64_JUMP_SLOT) &&
          untyped.Get(data + 8) == ((ordinal << 32) | R_AARCH64_ABS64), client);
  untyped.Set(info, ELF64_ST_INFO(STB_GLOBAL, STT_NOTYPE), 1);
  for (bool procedure : {false, true}) {
    auto input = untyped;
    if (!procedure) input.Set(jump + 16, 4);
    const auto path = client + (procedure ? "-with-procedure" : "-without-procedure");
    Write(path, input.bytes);
    const auto dir = path + "-out";
    RunChecked({tools.engine, "d", path, "-o", dir, "--elf-provider", plain + dependency}, 3);
    const auto output = Json::parse(Read(dir + "/manifest.json"));
    const auto& entry = output.at("entries").at(1);
    const auto& call = entry.at("call_summary").at("calls").front();
    const auto& pointer_import = call.at("target_load").at("untyped_import");
    Require(pointer_import.at("index") == ordinal && pointer_import.at("weak") == false &&
            pointer_import.at("slot_va") == input.Get(data) && !call.contains("target_slot_import") &&
            !call.contains("link_symbol") && call.at("implementation") == "unknown" &&
            pointer_import == entry.at("entry_region").at("transfers").front().at("target_load").at("untyped_import"),
            entry.dump());
    const auto& groups = output.at("provider_links");
    Require(groups.size() == unsigned(procedure), groups.dump());
    if (procedure)
      Require(groups.front().at("sites").size() == 4 &&
              groups.front().at("sites").at(1).at("slot_va") == input.Get(data) &&
              output.at("provider_references").front().at("unversioned_matches").front().at("via_procedure_slot"),
              groups.dump());
  }
  auto expected = candidates.at(0).at("unversioned_matches").at(0);
  Require(!expected.contains("via_procedure_slot"), expected.dump());
  expected["via_procedure_slot"] = true;
  auto check_slot = [&](const Image& input, bool accepted) {
    Write(client + "-slot", input.bytes);
    const auto result = Json::parse(RunChecked({tools.engine, "i", client + "-slot", "--json",
        "--elf-provider", plain + dependency, "--elf-provider", stem + "-other"}));
    const auto& item = result.at("provider_references").at(0);
    Require(item.at("unversioned_matches") == (accepted ? Json::array({expected}) : Json::array()) &&
            item.at("other_named_functions").empty() && item.at("binding_verified") == false, result.dump());
    const auto& other = result.at("provider_references").at(1);
    auto outside = candidates.at(4).at("other_named_functions").at(0);
    outside["via_procedure_slot"] = true;
    Require(outside.at("non_default") == false && outside.at("import_index") == ordinal &&
            other.at("unversioned_matches").empty() && other.at("binding_verified") == false &&
            other.at("other_named_functions") == (accepted ? Json::array({outside}) : Json::array()),
            result.dump());
    if (accepted)
      Require(result.at("module").at("undefined_symbols").at(0).at("kind") == "unknown", result.dump());
  };
  for (bool bare : {false, true}) {
    auto base = untyped;
    if (bare) base.RemoveSections();
    check_slot(base, true);
    auto changed = base;
    changed.Set(jump + 16, 4);
    check_slot(changed, false);
    changed = base;
    changed.Set(data, base.Get(jump));
    check_slot(changed, false);
    for (unsigned type : {STT_OBJECT, STT_LOOS}) {
      changed = base;
      changed.Set(info, ELF64_ST_INFO(STB_GLOBAL, type), 1);
      check_slot(changed, false);
    }
    check_slot(base, true);
  }
}

void PackedImages(const Tools& tools, bool big) {
  const string name = big ? "packed-be" : "packed-le";
  // Keep one ordinary RELA record alongside 130 consecutive and one sparse relative pointer.
  Write(name + ".S", floating_guest::Function("identity", "add x0,x0,#7\nret") + R"(
.data
.balign 8
.rept 130
.quad .text
.endr
.space 1024
.quad .text
.quad external_data
)");
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", name + ".S", "-o", name + ".o"});
  const auto link = [&](const string& path, const string& mode) {
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-z", mode, name + ".o", "-o", path});
    const auto rows = Export(tools, path, path + "-out", 0);
    Require(rows.size() == 1 && rows.at(0).at("symbol") == "identity", path + ": " + rows.dump());
    return Source(path + "-out", rows.at(0));
  };
  const auto packed = link(name, "pack-relative-relocs");
  Require(packed == link(name + "-plain", "nopack-relative-relocs"), name + ": RELR and RELA sources differ");
  const Image raw{Read(name), big};
  auto bare = raw;
  bare.RemoveSections();
  Write(name + "-bare", bare.bytes);
  const auto rows = Export(tools, name + "-bare", name + "-bare-out", 0);
  Require(rows.size() == 1 && Source(name + "-bare-out", rows.at(0)) == packed, name + ": sectionless mismatch");

  // ELF64 RELR tags are not declared by older host elf.h versions.
  constexpr unsigned relr_size = 35, relr_table = 36, relr_stride = 37;
  const auto tags = raw.TagValues(false);
  const auto table = raw.Offset(raw.Get(tags.at(relr_table)));
  const auto first = raw.Get(table);
  const auto rela = raw.Offset(raw.Get(tags.at(DT_RELA)));
  Require(raw.Get(tags.at(relr_size)) == 40 && raw.Get(table + 8) == UINT64_MAX,
          name + ": unexpected RELR size or first bitmap");
  Require(raw.Get(rela) == first + 2072, name + ": unexpected RELA location");

  // An empty bitmap still advances 63 slots. The next high bit selects slot 126.
  constexpr uint64_t high_bit = (uint64_t{1} << 63) | 1;
  auto padded = raw;
  padded.Set(table + 8, 1);
  padded.Set(table + 16, high_bit);
  Write(name + "-empty", padded.bytes);
  const auto empty = Export(tools, name + "-empty", name + "-empty-out", 0);
  Require(Source(name + "-empty-out", empty.at(0)) == packed, name + ": empty bitmap changed source");

  const auto reject = [&](Image image, const Mutation& change) {
    image.Set(change.offset, change.value);
    const auto path = name + "-" + change.label;
    Write(path, image.bytes);
    const auto refused = Export(tools, path, path + "-out", 3);
    Require(refused.size() == 1 && refused.at(0).at("refused") == "dynamic_binding_unverified",
            path + ": " + refused.dump());
    if (change.check_bare) {
      image.RemoveSections();
      Write(path + "-bare", image.bytes);
      const auto stripped = Export(tools, path + "-bare", path + "-bare-out", 3);
      Require(stripped == refused, path + ": sectionless refusal differs: " + stripped.dump());
    }
  };
  const Mutation changes[]{
      {"bitmap_first", table, 3},
      {"duplicate", table + 8, first},
      {"partial_overlap", table + 8, first + 6},
      {"backward", table + 32, first + 8},
      {"overflow", table, UINT64_MAX - 1},
      {"dynamic", table, raw.Get(raw.Segment(PT_DYNAMIC) + 16), true},
      {"bad_size", tags.at(relr_size), 32},
      {"bad_stride", tags.at(relr_stride), 16, true},
      {"missing", tags.at(relr_stride) - 8, 24},
      {"wrong_table", tags.at(relr_table), raw.Get(tags.at(relr_table)) + 8},
      {"rela_conflict", table + 32, first + 2072},
      {"rela_partial", table + 32, first + 2066},
      {"bitmap_conflict", rela, first + 63 * 8, true},
      {"past_end", table + 32, first + 2080},
  };
  for (const auto& change : changes) reject(raw, change);
  auto overrun = raw;
  overrun.Set(table + 32, high_bit);
  reject(overrun, {"bitmap_overrun", table + 24, first + 2064, true});
  reject(padded, {"empty_advance", table + 32, first + 1400});
}

string Program(bool register_call, bool public_target) {
  string program = R"(.text
.global _start
_start:
    bl outer
    adr x3,outer
    sub sp,sp,#32
    stp x0,x1,[sp]
    stp x2,x3,[sp,#16]
    mov x0,#1
    mov x1,sp
    mov x2,#32
    mov x8,#64
    svc #0
    mov x0,#0
    mov x8,#93
    svc #0
.global outer
.protected outer
.type outer,%function
outer:
    str x30,[sp,#-16]!
    adr x0,inner
    adrp x1,inner
)";
  program += register_call ? "    adr x9,1f\n    br x9\n    .quad 0xffffffffffffffff\n1:  adr x0,inner\n    blr x0\n"
                           : "    bl inner\n";
  program += "    ldr x30,[sp],#16\n    ret\n.size outer,.-outer\n";
  if (public_target) program += ".global inner\n";
  program += R"(.type inner,%function
inner:
    mov x2,x30
    ret
.size inner,.-inner
.data
.balign 8
.quad inner
)";
  return program;
}

string Recovered(const string& folder, const Json& rows) {
  return Source(folder, rows.at(0)) + "\n" + Source(folder, rows.at(1));
}

void CompareExecution(const Tools& tools, const string& recovered, uint64_t outer, uint64_t inner,
                      bool register_call) {
  const string host = R"(#include <cstdlib>
#include <cstdio>
using u64=unsigned long long;
struct RegisterState {
  u64 x0=0,x1=0,x2=0,x9=0,x30=42,sp=16,slot=0,anchor=0;
  u64 function_address(unsigned id) const {if(id)std::abort();return anchor;}
  template<unsigned bits> void store_le(u64 a,u64 v,bool stack,bool tag){
    if(bits!=64 || a || !stack || !tag) std::abort();
    slot=v;
  }
  template<unsigned bits> u64 load_le(u64 a,bool stack,bool tag){
    if(bits!=64 || a || !stack || !tag) std::abort();
    return slot;
  }
};
)" + recovered + R"(
int main(int argc,char** argv){
  RegisterState s;
  s.anchor=std::strtoull(argv[1],nullptr,10);
  function_0(s);
  if(s.sp!=16 || s.x30!=42)return 1;
  u64 data[]={s.x0,s.x1,s.x2,s.anchor};
  return std::fwrite(data,8,4,stdout)!=4;
}
)";
  Write("pie.cc", host);
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-c", "pie.cc", "-o", "pie-host.o"});
  RunChecked({tools.compiler, "pie-host.o", "-o", "pie-host"});
  const Image guest{floating_guest::Capture({"qemu-aarch64", "pie"}, 32), false};
  const auto anchor = guest.Get(24);
  const std::array<uint64_t, 3> bases{anchor, outer + 0x200000, outer + 0x180000000};
  for (const auto base : bases) {
    const auto argument = std::to_string(base);
    const Image result{floating_guest::Capture({"./pie-host", argument}, 32), false};
    const auto context = string(register_call ? "BLR" : "BL") + " at " + argument;
    if (base == anchor) Require(result.bytes == guest.bytes, context + ": QEMU snapshot mismatch");
    const auto address = base + inner - outer;
    Require(result.Get(0) == address && result.Get(8) == (address & ~uint64_t{4095}) &&
                result.Get(16) == base + (register_call ? 36 : 16) && result.Get(24) == base,
            context + ": incorrect rebased address, page, link or anchor");
  }
}

void CheckLoader(const Tools& tools, uint64_t outer) {
  // Preserve the section metadata while corrupting only the loader's view.
  const Image raw{Read("pie"), false};
  const auto dynamic = raw.Segment(PT_DYNAMIC);
  const auto tags = raw.TagValues(true);
  const auto table = raw.Get(tags.at(DT_RELA));
  const auto relocation = raw.Offset(table);
  const Mutation changes[]{
      {"bad_dynamic", dynamic + 16, raw.Get(dynamic + 16) + 16},
      {"dynamic_write", relocation, raw.Get(dynamic + 16)},
      {"bad_table", tags.at(DT_RELA), table + 8},
      {"bad_entry", tags.at(DT_RELAENT), 16},
      {"text_tag", tags.at(DT_RELA) - 8, DT_TEXTREL},
      {"text_write", relocation, outer},
      {"unknown_write", relocation + 8, 0xdead},
  };
  for (const auto& change : changes) {
    auto image = raw;
    image.Set(change.offset, change.value);
    const string name = change.label;
    Write(name, image.bytes);
    const auto rows = Export(tools, name, name + "-out", 3);
    Require(rows.size() == 2, name + ": " + rows.dump());
    for (const auto& row : rows) {
      const auto& reason = row.at("refused");
      Require(reason == "dynamic_binding_unverified" || reason == "unresolved_relocation",
              name + ": " + row.dump());
    }
  }
}

void DynamicImages(const Tools& tools, bool register_call) {
  cli_fixture::Workspace workspace;
  const auto program = Program(register_call, false);
  floating_guest::Assemble("rebased", program);
  RunChecked({"aarch64-linux-gnu-ld", "-pie", "--no-dynamic-linker", "--no-relax", "rebased.o", "-o", "pie"});
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "--no-relax", "rebased.o", "-o", "shared"});
  const auto check = [&](const string& name) {
    const auto rows = Export(tools, name, name + "-out", 0);
    Require(rows.size() == 2 && rows.at(0).at("symbol") == "outer" && rows.at(1).at("symbol") == "inner",
            name + ": " + rows.dump());
    const auto& edge = rows.at(0).at("call_summary").at("calls").at(0);
    Require(edge.at("address_domain") == "image" && edge.at("target_va") == rows.at(1).at("va") &&
            edge.at("target_source") == (register_call ? "indirect" : "direct") &&
            edge.at("target_evidence") == (register_call ? "register_dataflow" : "encoded_displacement") &&
            edge.at("function") == 1 && edge.at("entry_symbol") == "inner" &&
            !edge.contains("link_symbol"), edge.dump());
    const auto source = Recovered(name + "-out", rows);
    Require(source.find("s.function_address(0)") != string::npos && source.find("function_1(s);") != string::npos,
            name + ": " + source);
    return rows;
  };
  const auto pie = check("pie");
  const auto shared = check("shared");
  const auto outer = pie.at(0).at("va").get<uint64_t>();
  const auto inner = pie.at(1).at("va").get<uint64_t>();

  // Discover from outer while retaining the original _start for the execution oracle.
  RunChecked({"aarch64-linux-gnu-ld", "-pie", "--no-dynamic-linker", "--no-relax",
              "-e", "outer", "-s", "rebased.o", "-o", "pie-entry"});
  const auto rows = Export(tools, "pie-entry", "pie-entry-out", 0);
  Require(rows.size() == 2 && rows.at(0).at("va") == outer && rows.at(0).at("evidence") == "entry" &&
              rows.at(1).at("va") == inner &&
              rows.at(1).at("evidence") == (register_call ? "register_call" : "direct_call"),
          "pie-entry: " + rows.dump());
  const auto discovered = Recovered("pie-entry-out", rows);
  Require(discovered == Recovered("pie-out", pie), "stripped PIE sources differ: " + discovered);
  CompareExecution(tools, discovered, outer, inner, register_call);
  CheckLoader(tools, outer);

  // The linker resolved the call locally, but inner still has default visibility.
  floating_guest::Assemble("public", Program(register_call, true));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "-Bsymbolic", "public.o", "-o", "symbolic"});
  const auto bound = check("symbolic");
  CompareExecution(tools, Recovered("symbolic-out", bound), outer, inner, register_call);
  // Direct encodings alone provide no local-first lookup declaration.
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "-Bsymbolic-functions", "public.o", "-o", "public"});
  const auto results = Export(tools, "public", "public-out", 3);
  Require(results.at(0).at("refused") == "preemptible_call_target" && results.at(1).contains("source"),
          "public: " + results.dump());
  const auto& public_edge = results.at(0).at("call_summary").at("calls").at(0);
  Require(results.at(0).at("call_blocker") == Json{{"call_index", 0}, {"binding", "preemptible"}},
          results.at(0).dump());
  const auto local_reading = [](const string& folder, const Json& row) {
    Require(row.contains("conditional_reading") && !row.contains("source") &&
            !row.contains("checked_return"), row.dump());
    const auto& view = row.at("conditional_reading");
    Require(view.at("requires_local_definitions") == true && view.at("executable") == false &&
            view.at("fragment") == false && !view.contains("requires_caller_saved_platform_register"),
            view.dump());
    const auto text = Read(std::filesystem::path(folder) / view.at("path").get<string>());
    Require(text.find("preemptible") != string::npos, text);
    return text;
  };
  const auto assumed = local_reading("public-out", results.at(0));
  const auto& local_call = results.at(0).at("semantic_verification").at("local_call");
  Require(local_call.at("requires_local_definitions") == true && local_call.at("global_dispatch") == false &&
          local_call.at("targets") == Json::array({1}) && local_call.at("entry") == "function_0" &&
          !results.at(0).at("semantic_verification").contains("profile_call"), local_call.dump());
  CompareExecution(tools, "#include \"public-out/" + local_call.at("path").get<string>() + "\"\n",
                   outer, inner, register_call);
  Require(assumed.ends_with(Read(std::filesystem::path("shared-out") /
                                shared.at(0).at("source").get<string>())), assumed);
  Require(!public_edge.contains("function") &&
          public_edge.at("implementation") == "preemptible" &&
          public_edge.at("target_va") == results.at(1).at("va") &&
          public_edge.at("target_source") == (register_call ? "indirect" : "direct"),
          public_edge.dump());

  // An unproven PLT call must not invalidate the unrelated outer and inner functions.
  const auto importer = floating_guest::Function("importer", "str x30,[sp,#-16]!\nbl imported\nldr x30,[sp],#16\nret");
  floating_guest::Assemble("mixed", program + importer);
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "mixed.o", "-o", "mixed"});
  const auto mixed = Export(tools, "mixed", "mixed-out", 3);
  std::map<string, Json> entries;
  for (const auto& row : mixed) entries[row.at("symbol").get<string>()] = row;
  Require(entries.at("outer").contains("source") && entries.at("inner").contains("source") &&
              entries.at("importer").at("refused") == "unresolved_call_target" &&
              !entries.at("importer").contains("conditional_reading"),
          "mixed: " + mixed.dump());
  const auto& imported = entries.at("importer").at("call_summary").at("calls").at(0);
  Require(imported.at("target_source") == "direct" && imported.at("transfer_owner") == "internal" &&
          imported.at("link_symbol").at("linkage") == "external" &&
          imported.at("implementation") == "unknown" && !imported.contains("function"), imported.dump());
  const auto reading = [](const string& out, const Json& row) {
    return Read(std::filesystem::path(out) / row.at("reading").at("path").get<string>());
  };
  // Isolate the register call from the separate register jump and data
  // island in the discovery fixture above.
  string public_body;
  if (register_call) {
    floating_guest::Assemble("via", floating_guest::Function("route",
        "str x30,[sp,#-16]!\nadr x9,inner\nblr x9\nldr x30,[sp],#16\nret") +
        floating_guest::Function("inner", "ret"));
    RunChecked({"aarch64-linux-gnu-ld", "-shared", "-Bsymbolic-functions", "via.o", "-o", "via"});
    const auto via = Export(tools, "via", "via-out", 3);
    const auto& edge = via.at(0).at("call_summary").at("calls").at(0);
    Require(edge.at("target_register") == 9 && !edge.contains("function") &&
            edge.at("implementation") == "preemptible", edge.dump());
    public_body = reading("via-out", via.at(0));
    Require(public_body.find("normal_return_of(s.x9,") != string::npos, public_body);
  } else {
    public_body = reading("public-out", results.at(0));
    Require(public_body.find("normal_return_of(image_address(") != string::npos, public_body);
  }
  Require(public_body.find("preemptible entry \"inner\" (runtime implementation unknown)") !=
              string::npos && public_body.find("declared import") == string::npos &&
              public_body.find("normal_return_of(") != string::npos, public_body);
  if (!register_call) {
    // One caller discovers the failure through the hidden wrapper. The
    // other sees its cached rejection. Both keep the primary diagnosis.
    const string chain_program =
        floating_guest::Function("cold", "b middle") +
        floating_guest::Function("middle", "b visible") + ".hidden middle\n" +
        floating_guest::Function("warm", "b middle") +
        floating_guest::Function("visible", "mov x0,#7\nret") +
        floating_guest::Function("broken", "b invalid") +
        floating_guest::Function("invalid", "mov x19,x0\nret") +
        floating_guest::Function("combined", "b platform") +
        floating_guest::Function("platform", "mov x18,x0\nret");
    floating_guest::Assemble("chain", chain_program);
    floating_guest::Assemble("protected-chain", chain_program + ".protected visible\n");
    RunChecked({"aarch64-linux-gnu-ld", "-shared", "-Bsymbolic-functions", "chain.o", "-o", "chain"});
    RunChecked({"aarch64-linux-gnu-ld", "-shared", "-Bsymbolic-functions", "protected-chain.o", "-o", "protected-chain"});
    const auto chain = Export(tools, "chain", "chain-out", 3);
    const auto local = Export(tools, "protected-chain", "protected-out", 3);
    Require(chain.size() == 8, chain.dump());
    const auto manifest = Json::parse(Read("chain-out/manifest.json"));
    const auto& module = manifest.at("local_dependencies");
    Require(module.at("requires_local_definitions") == true && module.at("global_dispatch") == false &&
            module.at("definitions").size() == 4 && !manifest.contains("profile_dependencies"), module.dump());
    const auto definitions = Read(std::filesystem::path("chain-out") / module.at("path").get<string>());
    for (auto id : {0, 1, 2, 3}) {
      Require(definitions.find(Source("protected-out", local.at(id))) != string::npos, module.dump());
      if (id == 3) continue;
      const auto& proof = chain.at(id).at("semantic_verification").at("local_call");
      Require(proof.at("targets") == Json::array({id == 1 ? 3 : 1}) &&
              proof.at("path") == module.at("path") && proof.at("requires_local_definitions") == true, proof.dump());
    }
    for (auto id : {0, 2}) {
      const auto& row = chain.at(id);
      Require(row.at("refused") == "unproven_callee" &&
              row.at("call_summary").at("calls").at(0).at("function") == 1 &&
              local_reading("chain-out", row).ends_with(Read(std::filesystem::path("protected-out") /
                  local.at(id).at("source").get<string>())), row.dump());
    }
    Require(chain.at(1).at("refused") == "preemptible_call_target" &&
            chain.at(1).contains("conditional_reading"), chain.at(1).dump());
    for (auto id : {4, 6})
      Require(chain.at(id).at("refused") == "preemptible_call_target" &&
              !chain.at(id).contains("conditional_reading"), chain.at(id).dump());
    const string save = "str x30,[sp,#-16]!\n";
    const string restore = "ldr x30,[sp],#16\nret";
    const string writes =
        floating_guest::Function("via_writer", save + "bl writer\n" + restore) +
        floating_guest::Function("writer", "str x1,[x0]\nstr x2,[x0,#8]\nret") +
        floating_guest::Function("via_leaf", save + "bl leaf\nstr x2,[x3]\n" + restore) +
        floating_guest::Function("vector_save", "stp d9,d10,[sp,#-16]!\n" + save +
            "bl leaf\nstr x2,[x3]\nldr x30,[sp],#16\nldp d9,d10,[sp],#16\nret") +
        floating_guest::Function("damaged", save + "bl leaf\nstr x2,[sp]\n" + restore) +
        floating_guest::Function("leaf", "ret") +
        floating_guest::Function("warm_writer", save + "bl writer\n" + restore);
    const auto link_writes = [&](const string& name, const string& visibility) {
      floating_guest::Assemble(name, writes + visibility);
      RunChecked({"aarch64-linux-gnu-ld", "-shared", "-Bsymbolic-functions", name + ".o", "-o", name});
      return Export(tools, name, name + "-out", 3);
    };
    const auto public_writes = link_writes("public-writes", "");
    const auto bound_writes = link_writes("bound-writes", ".protected writer,leaf\n");
    for (auto id : {0, 2, 3, 6}) {
      const auto& row = public_writes.at(id);
      const auto text = local_reading("public-writes-out", row);
      const auto& guard = row.at("conditional_reading").at("requires_checked_return");
      const auto& checked = bound_writes.at(id).at("checked_return");
      const auto& replay = row.at("semantic_verification").at("local_checked_call");
      Require(replay.at("requires_local_definitions") == true && replay.at("requires_checked_return") == guard &&
              replay.at("on_false") == "stop_with_actual_state" && replay.at("entry") == checked.at("entry") &&
              replay.at("global_dispatch") == false && replay.at("targets") == Json::array({id == 0 || id == 6 ? 1 : 5}) &&
              Read(std::filesystem::path("public-writes-out") / replay.at("path").get<string>()).ends_with(
                  Read(std::filesystem::path("bound-writes-out") / checked.at("path").get<string>())), replay.dump());
      const auto& edge = row.at("call_summary").at("calls").at(0);
      Require(row.at("refused") == "preemptible_call_target" && !edge.contains("function") &&
              edge.at("implementation") == "preemptible" && guard.at("stack_pointer") == true &&
              guard.at("registers") == Json::array({30}) &&
              guard.value("vector_low64", Json::array()) == (id == 3 ? Json::array({9, 10}) : Json::array()) &&
              !bound_writes.at(id).contains("conditional_reading") &&
              text.ends_with(Read(std::filesystem::path("bound-writes-out") / checked.at("path").get<string>())),
              row.dump());
    }
    Require(public_writes.at(4).at("refused") == "preemptible_call_target" &&
            !public_writes.at(4).contains("conditional_reading") &&
            !bound_writes.at(4).contains("checked_return"), public_writes.at(4).dump());
    floating_guest::Assemble("handoff", floating_guest::Function("start", "b destination") +
                                        floating_guest::Function("destination", "ret"));
    RunChecked({"aarch64-linux-gnu-ld", "-shared", "-Bsymbolic-functions", "handoff.o", "-o", "handoff"});
    Image linked{Read("handoff"), false};
    linked.RemoveSections();
    const auto strings = linked.Offset(linked.Get(linked.TagValues(true).at(DT_STRTAB)));
    const auto pos = linked.bytes.find("destination", strings);
    Require(pos != string::npos, "missing dynamic name");
    linked.bytes.replace(pos, 11, "ab\"cd\nefghi");
    Write("escaped", linked.bytes);
    const auto rows = Export(tools, "escaped", "escaped-out", 3);
    const auto& jump = rows.at(0).at("call_summary").at("calls").at(0);
    const auto tail = reading("escaped-out", rows.at(0));
    Require(local_reading("escaped-out", rows.at(0)).find("function_1(") != string::npos,
            rows.at(0).dump());
    Require(jump.at("tail") == true && !jump.contains("function") &&
            jump.at("implementation") == "preemptible" &&
            tail.find("tail_transfer(") != string::npos &&
            tail.find(R"(preemptible entry "ab\"cd\nefghi")") != string::npos &&
            tail.find("cd\nefghi") == string::npos, tail);
  }
  const string declaration = "declared import \"imported\" (runtime implementation unknown)";
  const auto body = reading("mixed-out", entries.at("importer"));
  Require(imported.at("link_symbol").at("name") == "imported" &&
          !imported.contains("entry_symbol") && body.find(declaration) != string::npos &&
          body.find("preemptible entry") == string::npos &&
          body.find("normal_return_of(image_address(") != string::npos, body);
  Image damaged{Read("mixed"), false};
  const auto entry_offset = damaged.Offset(imported.at("target_va").get<uint64_t>());
  const auto relocation = damaged.Offset(damaged.Get(damaged.TagValues(true).at(DT_JMPREL)));
  Require(imported.at("link_symbol").at("slot_va") == damaged.Get(relocation) &&
          imported.at("link_symbol").at("index") == (damaged.Get(relocation + 8) >> 32),
          imported.dump());
  const auto reject = [&](const string& name, Image image, uint64_t at, uint64_t value, unsigned width) {
    image.Set(at, value, width);
    Write(name, image.bytes);
    const auto wrong = Export(tools, name, name + "-out", 3);
    for (const auto& row : wrong) {
      if (row.at("symbol") != "importer") continue;
      Require(!row.at("call_summary").at("calls").at(0).contains("link_symbol") &&
              reading(name + "-out", row).find("declared import") == string::npos, row.dump());
      return;
    }
    throw std::runtime_error(name + ": missing importer");
  };
  reject("wrong-branch", damaged, entry_offset + 12, 0xd61f0200, 4);  // BR X16
  reject("wrong-offset", damaged, entry_offset + 8, 0x91000610, 4);  // ADD X16, X16, #1
  reject("wrong-addend", damaged, relocation + 16, 8, 8);

  if (register_call) return;
  // The same verified jump slot can reference declarations with very
  // different types. The stub alone never establishes a function type.
  const auto symbols = damaged.Offset(damaged.Get(damaged.TagValues(true).at(DT_SYMTAB)));
  const auto info = symbols + (damaged.Get(relocation + 8) >> 32) * 24 + 4;
  for (const unsigned type : {STT_FUNC, STT_NOTYPE, STT_LOOS, STT_OBJECT}) {
    for (const bool bare : {false, true}) {
      auto image = damaged;
      image.Set(info, ELF64_ST_INFO(STB_GLOBAL, type), 1);
      if (bare) image.RemoveSections();
      const auto name = "slot-type-" + std::to_string(type) + (bare ? "-bare" : "");
      Write(name, image.bytes);
      const auto rows = Export(tools, name, name + "-out", 3);
      const auto caller = std::ranges::find_if(rows, [](const auto& row) { return row.at("symbol") == "importer"; });
      Require(caller != rows.end(), rows.dump());
      const auto& edge = caller->at("call_summary").at("calls").at(0);
      const auto text = reading(name + "-out", *caller);
      Require(edge.at("implementation") == "unknown" && !edge.contains("function") &&
              !caller->contains("source"), edge.dump());
      if (type == STT_OBJECT) {
        Require(!edge.contains("link_symbol") && text.find(declaration) == string::npos, edge.dump());
        continue;
      }
      const auto& link = edge.at("link_symbol");
      const auto note = type == STT_FUNC ? "function symbol" :
                        type == STT_NOTYPE ? "untyped symbol" : "unknown symbol type";
      Require(link.at("kind") == (type == STT_FUNC ? "function" : "unknown") &&
              link.value("untyped", false) == (type == STT_NOTYPE) &&
              text.find(declaration + ", " + note) != string::npos, edge.dump() + text);
    }
  }
  // The first call has no preceding definitions. Its position still matters.
  floating_guest::Assemble("sequence", floating_guest::Function(
      "sequence", "bl first_import\nbl second_import\nb first_import"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "sequence.o", "-o", "sequence"});
  const auto sequence = Export(tools, "sequence", "sequence-out", 3);
  Require(sequence.size() == 1, sequence.dump());
  const auto& calls = sequence.at(0).at("call_summary").at("calls");
  const auto text = reading("sequence-out", sequence.at(0));
  Require(calls.size() == 3, calls.dump());
  std::size_t cursor = 0;
  for (unsigned i = 0; i < 3; ++i) {
    const auto& edge = calls.at(i);
    const string name = i == 1 ? "second_import" : "first_import";
    const auto start = text.find(i == 2 ? "tail_transfer(" : "normal_return_of(", cursor);
    Require(start != string::npos && edge.at("byte_offset") == 4 * i && edge.at("tail") == (i == 2) &&
            edge.at("link_symbol").at("name") == name && edge.at("implementation") == "unknown", text);
    cursor = text.find('\n', start);
    const auto operand = "[plt_import=\"" + name + "\", slot_va=" +
                         edge.at("link_symbol").at("slot_va").dump() + ", jump=reg[17]@+12]";
    Require(text.find(operand, start) < text.find(", s, site=", start) &&
            text.find("declared import \"" + name + "\"", start) < cursor, text);
  }
  using floating_guest::Function;
  // A rebased PC is an image-scoped value, never a literal function index.
  floating_guest::Assemble("addresses",
      Function("forward_address", "mov w1,#37\nadr x0,.+16\nbl first_import\nbl second_import\nret") +
      Function("backward_address", "nop\nadr x2,.-4\nb first_import") +
      Function("page_address", "mov x1,#7\nadrp x0,.\nb second_import") +
      Function("address_kill", "adr x0,.+16\nmov w0,#7\nb first_import") +
      Function("address_join", "cbz x6,1f\nadr x0,.+8\nb 2f\n1: adr x0,.-8\n2: b first_import"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "--no-relax", "addresses.o", "-o", "addresses"});
  const auto addresses = Export(tools, "addresses", "addresses-out", 3);
  Require(addresses.size() == 5, addresses.dump());
  for (unsigned index = 0; index < addresses.size(); ++index) {
    const auto& row = addresses.at(index);
    const auto name = row.at("symbol").get<string>();
    const auto body = reading("addresses-out", row);
    const auto& events = row.at("reading").at("calls");
    const auto& event = events.front();
    Require(!row.contains("source") && !event.contains("input_origins") &&
            !row.at("call_summary").at("calls").front().contains("pre_transfer_values"), body);
    if (name == "address_join") {
      Require(!event.contains("pre_transfer_values"), body);
      continue;
    }
    Require(event.contains("pre_transfer_values"), name + ": " + body);
    const auto& inputs = event.at("pre_transfer_values");
    const auto& value = inputs.front();
    if (name == "address_kill") {
      Require(value.at("expression") == "7u" && value.at("definition_offset") == 4, body);
      continue;
    }
    const string pc = "(s.function_address(" + std::to_string(index) + ") + 4ull)";
    const string expression = name == "page_address" ? "(" + pc + " & 18446744073709547520ull)" :
        pc + (name == "forward_address" ? " + 16ull" : " - 4ull");
    Require(value.at("register") == (name == "backward_address" ? 2 : 0) &&
            value.at("definition_offset") == 4 && value.at("definition_bits") == 64 &&
            value.at("expression") == expression && body.find(expression) != string::npos, body);
    if (name != "backward_address")
      Require(inputs.size() == 2 && inputs.back().at("register") == 1 &&
              inputs.back().at("expression") == (name == "page_address" ? "7ull" : "37u"), body);
    if (name == "forward_address")
      Require(events.size() == 2 && !events.back().contains("pre_transfer_values"), body);
  }
  // Unknown jumps terminate only the reading path. Neither the stop nor
  // any code behind it supplies a callee or a continuation proof.
  floating_guest::Assemble("prefixes",
      Function("stopped", "mov w0,#37\nbl first_import\nmov x9,x0\nbr x9\nbl second_import") +
      Function("fork", "cbz x2,1f\nmov x0,#11\nbl first_import\nbr x4\n"
                       "1: mov x0,#17\nbl second_import\nbr x5") +
      Function("resume", "mov x0,#23\nbl first_import\ncbz x1,1f\nbr x6\n1: bl second_import\nret"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "prefixes.o", "-o", "prefixes"});
  const auto prefixes = Export(tools, "prefixes", "prefixes-out", 3);
  Require(prefixes.size() == 3, prefixes.dump());
  for (const auto& row : prefixes) {
    const auto name = row.at("symbol").get<string>();
    const auto& view = row.at("reading");
    const auto& events = view.at("calls");
    const auto& stops = view.at("jump_boundaries");
    const auto body = reading("prefixes-out", row);
    Require(row.at("recovery_level") == "partial" && !row.contains("source") &&
            !row.contains("open_adapter") && row.at("call_summary").at("open_control") == true &&
            !row.at("semantic_verification").contains("call_boundary") &&
            stops.size() == (name == "fork" ? 2 : 1) &&
            events.size() == (name == "stopped" ? 1 : 2) &&
            body.find("// Incomplete.") < body.find("normal_return_of("), row.dump());
    for (const auto& stop : stops)
      Require(body.find("incomplete_before(" + stop.at("byte_offset").dump() + ")") != string::npos, body);
    const auto slot = [&](unsigned i, const string& literal) {
      Require(events.at(i).contains("pre_transfer_values"), name + ": " + body);
      const auto& input = events.at(i).at("pre_transfer_values").front();
      Require(input.at("register") == 0 && input.at("expression") == literal &&
              !events.at(i).contains("entry_interface"), body);
    };
    if (name == "stopped") {
      slot(0, "37u");
      Require(body.find("second_import") == string::npos && body.find("s.x9 = ") <
              body.find("incomplete_before(12)") && body.find("unresolved jump via s.x9") != string::npos, body);
    } else if (name == "fork") {
      slot(0, "11ull");
      slot(1, "17ull");
    } else {
      slot(0, "23ull");
      Require(!events.back().contains("pre_transfer_values"), body);
    }
  }
  // A symbol string must not inject source lines or abort the export.
  Image unusual = damaged;
  const auto dynamic = unusual.TagValues(true);
  const auto symbol = unusual.Offset(unusual.Get(dynamic.at(DT_SYMTAB))) +
                      24 * (unusual.Get(relocation + 8) >> 32);
  const auto name_at = unusual.Offset(unusual.Get(dynamic.at(DT_STRTAB))) + unusual.Get(symbol, 4);
  Require(unusual.bytes.substr(name_at, 8) == "imported", "dynamic name");
  unusual.bytes.replace(name_at, 8, "x\n\"\\\xff" "abc");
  Write("unusual", unusual.bytes);
  const auto escaped = Export(tools, "unusual", "unusual-out", 3);
  unsigned escaped_count = 0;
  for (const auto& row : escaped) {
    if (row.at("symbol") != "importer") continue;
    const auto escaped_text = reading("unusual-out", row);
    Require(escaped_text.find(R"(declared import "x\n\"\\\ufffdabc")") != string::npos &&
            escaped_text.find(R"([plt_import="x\n\"\\\ufffdabc", slot_va=)") != string::npos, escaped_text);
    ++escaped_count;
  }
  Require(escaped_count == 1, escaped.dump());
  // The tag describes the jump slot only. It must not enable PAUTH for
  // unrelated function bodies or prove a concrete external implementation.
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "-z", "pac-plt", "mixed.o", "-o", "signed"});
  Image linked{Read("signed"), false};
  const auto tags = linked.TagValues(true);
  Require(tags.contains(0x70000003), "missing signed PLT declaration");
  const auto check_signed = [&](const string& name, const string& profile, bool matched) {
    const auto rows = Export(tools, "signed", name, 3, profile);
    unsigned seen = 0;
    for (const auto& row : rows) {
      if (row.at("symbol") != "importer") {
        Require(row.contains("source"), row.dump());
        continue;
      }
      const auto& edge = row.at("call_summary").at("calls").at(0);
      Require(row.at("refused") == "unresolved_call_target" && !edge.contains("function") &&
              edge.at("target_source") == "direct" && edge.at("implementation") == "unknown" &&
              edge.contains("link_symbol") == matched && edge.contains("procedure_prefix") == matched, row.dump());
      if (matched) ExecuteProcedure(tools, name, edge, false, true);
      const auto text = reading(name, row);
      Require((text.find(declaration) != string::npos) == matched &&
              (text.find("[plt_import=\"imported\"") != string::npos) == matched &&
              (text.find(", jump=reg[17]@+16, pointer_ops=1]") != string::npos) == matched, text);
      if (matched) {
        const auto& symbol = edge.at("link_symbol");
        const auto slot = linked.Offset(linked.Get(tags.at(DT_JMPREL)));
        Require(symbol.at("slot_va") == linked.Get(slot) && symbol.at("linkage") == "external" &&
                symbol.at("signed_slot") == true, edge.dump());
      }
      ++seen;
    }
    Require(seen == 1, name);
  };
  check_signed("signed-default", "", true);
  check_signed("signed-disabled", "arm64", false);
  check_signed("signed-enabled", "arm64+pauth", true);
}

}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_call_dynamic_images_test abcd host_cxx");
  namespace fs = std::filesystem;
  const fs::path compiler = argv[2];
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(), {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "qemu-aarch64",
                           tools.compiler.c_str(), tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  for (bool register_call : {false, true}) DynamicImages(tools, register_call);
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) {
    SectionlessImports(tools, big);
    DefinedProcedures(tools, big);
    PreparedText(tools, big);
    DeclaredRequestValues(tools, big);
    ProcedureCaller(tools, big);
    StateOnlyLeaves(tools, big);
    ProcedureLeaves(tools, big);
    StrictMachineLeaves(tools, big);
    StrictMachineCallers(tools, big);
    StrictTrapLeaves(tools, big);
    if (!big) FixedProcedureLookup(tools);
    CalledPrefixReplies(tools, big);
    ItaniumDeclarations(tools, big);
    AdjacentDestinations(tools, big);
    InteriorDestinations(tools, big);
    CalledInstructionStops(tools, big);
    ProfileDestinations(tools, big);
    ProfileDestinations(tools, big, true);
    ProfileDestinations(tools, big, false, true);
    ProfileDestinations(tools, big, true, true);
    CombinedProfileDestinations(tools, big, false);
    CombinedProfileDestinations(tools, big, true);
    ExtentHandoffs(tools, big);
    CalledRanges(tools, big);
    SymbolicLookup(tools, big);
    UnsizedProcedures(tools, big);
    GuardedRegisterStops(tools, big);
    EntryMemoryJumps(tools, big);
    ImportedPointerLoads(tools, big);
    VersionedSymbols(tools, big);
    PackedImages(tools, big);
    IndexedJumps(tools, big);
    SymbolicTableSlots(tools, big);
    InitialPointerLoads(tools, big);
    ObjectPointerLoads(tools, big);
    InitialDataLoads(tools, big);
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <variant>

#include "abcd/artifact/frontend.h"
#include "cli_fixture.h"

namespace {
namespace artifact = abcd::artifact;
namespace fs = std::filesystem;
using cli_fixture::Require;
using std::string;

constexpr char assembly[] = R"asm(
.text
.macro begin name
.global \name
.type \name,%function
\name:
.endm
.macro finish name
.size \name,.-\name
.endm

.macro save
  sub sp,sp,#16
  str x19,[sp]
  str x30,[sp,#8]
  mov x19,x1
.endm
.macro restore
  ldr x19,[sp]
  add x0,x0,x19
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
.endm

begin nested_checked
  sub sp,sp,#16
  str x30,[sp,#8]
  bl conditional_write
  add x0,x0,#7
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
finish nested_checked

begin nested_indirect
  sub sp,sp,#16
  str x30,[sp,#8]
  adr x30,conditional_write
  blr x30
  add x0,x0,#7
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
finish nested_indirect

begin mixed_checked
  sub sp,sp,#16
  str x30,[sp,#8]
  bl conditional_write
  adr x30,plus_seven
  blr x30
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
finish mixed_checked

begin plus_seven
  add x0,x0,#7
  ret
finish plus_seven

begin outer_checked
  sub sp,sp,#16
  str x30,[sp,#8]
  bl nested_checked
  bl nested_checked
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
finish outer_checked

begin conditional_write
  save
  cbz x2,1f
  strb w1,[x0]
1:
  restore
finish conditional_write

begin reload_argument
  sub sp,sp,#32
  str x30,[sp,#24]
  str x3,[sp,#8]
  strb w1,[x0]
  ldr x3,[sp,#8]
  ldrb w0,[x3]
  ldr x30,[sp,#24]
  add sp,sp,#32
  ret
finish reload_argument

begin reload_call
  sub sp,sp,#32
  str x30,[sp,#24]
  str x0,[sp,#8]
  strb w1,[x0]
  ldr x0,[sp,#8]
  bl read_byte
  ldr x30,[sp,#24]
  add sp,sp,#32
  ret
finish reload_call

begin reload_after_writer
  sub sp,sp,#32
  str x30,[sp,#24]
  str x3,[sp,#8]
  bl writer
  ldr x0,[sp,#8]
  bl read_byte
  ldr x30,[sp,#24]
  add sp,sp,#32
  ret
finish reload_after_writer

begin read_byte
  ldrb w0,[x0,#4]
  ret
finish read_byte

begin call_writer
  save
  bl writer
  restore
finish call_writer

begin frame_writer
  sub sp,sp,#16
  str x30,[sp,#8]
  strb w2,[sp,#7]
  add x0,sp,#7
  bl writer
  ldrb w0,[sp,#7]
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
finish frame_writer

begin register_writer
  sub sp,sp,#16
  str x30,[sp,#8]
  strb w2,[sp,#7]
  add x0,sp,#7
  adr x30,writer
  blr x30
  ldrb w0,[sp,#7]
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
finish register_writer

begin joined_writer
  sub sp,sp,#16
  str x30,[sp,#8]
  strb w2,[sp,#7]
  strb w2,[sp,#6]
  add x0,sp,#7
  cbz x3,1f
  add x0,sp,#6
1:
  adr x30,writer
  blr x30
  ldrb w0,[sp,#7]
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
finish joined_writer

begin separated_writer
  sub sp,sp,#32
  str x30,[sp,#8]
  strb w2,[sp,#7]
  strb w2,[sp,#16]
  add x0,sp,#7
  cbz x3,1f
  add x0,sp,#16
1:
  bl writer
  ldrb w0,[sp,#7]
  ldr x30,[sp,#8]
  add sp,sp,#32
  ret
finish separated_writer

begin multiple_writer
  sub sp,sp,#32
  str x30,[sp,#8]
  strb w2,[sp,#7]
  strb w2,[sp,#16]
  add x0,sp,#7
  cbz x3,1f
  add x0,sp,#1
  tbnz x3,#2,1f
  add x0,sp,#16
  tbz x3,#1,1f
  add x0,sp,#23
1:
  bl writer
  ldrb w0,[sp,#7]
  ldr x30,[sp,#8]
  add sp,sp,#32
  ret
finish multiple_writer

.macro call_save name, child, indirect
begin \name
  sub sp,sp,#16
  str x30,[sp,#8]
  add x0,sp,#8
  .if \indirect
    adr x9,\child
    blr x9
  .else
    bl \child
  .endif
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
finish \name
.endm
call_save direct_save,conditional_write,0
call_save indirect_save,conditional_write,1
call_save writer_save,writer,1

begin translated_writer
  sub sp,sp,#16
  str x30,[sp,#8]
  strb w2,[sp,#7]
  add x0,sp,#3
  bl shifted
  ldrb w0,[sp,#7]
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
finish translated_writer

begin sparse_frame
  sub sp,sp,#32
  str x30,[sp,#8]
  mov x0,sp
  bl sparse_leaf
  ldr x30,[sp,#8]
  add sp,sp,#32
  ret
finish sparse_frame

begin sparse_leaf
  strb w1,[x0,#16]
  strb w2,[x0,#7]
  add x0,x1,x2
  ret
finish sparse_leaf

begin alias_frame
  sub sp,sp,#32
  str x30,[sp,#8]
  mov x0,sp
  add x3,sp,#6
  bl alias_leaf
  ldr x30,[sp,#8]
  add sp,sp,#32
  ret
finish alias_frame

begin alias_leaf
  strb w1,[x3,#1]
  strb w2,[x0,#7]
  add x0,x1,x2
  ret
finish alias_leaf

begin shifted
  add x0,x0,#4
  b writer
finish shifted

begin writer
  ldrb w8,[x0]
  add w8,w8,w1
  strb w8,[x0]
  add x0,x8,x1
  ret
finish writer

begin vector_save
  sub sp,sp,#16
  str d8,[sp]
  strb w1,[x0]
  ldr d8,[sp]
  add sp,sp,#16
  ret
finish vector_save

begin known_overlap
  save
  strb w1,[sp,#3]
  restore
finish known_overlap

begin ordered_write
  save
  stlrb w1,[x0]
  restore
finish ordered_write

begin tail_writer
  b writer
finish tail_writer

begin checked_tail
  str d12,[sp,#-16]!
  str w1,[x0]
  ldr d12,[sp],#16
  b closed_target
finish checked_tail

begin closed_target
  add x0,x0,#3
  ret
finish closed_target

begin nonprivate_tail
  str x30,[sp,#-16]!
  str w1,[x0]
  ldr x30,[sp],#16
  b writer
finish nonprivate_tail

begin recursive_call
  save
  cbz x2,2f
  bl recursive_call
2:
  strb w1,[x0]
  restore
finish recursive_call
)asm";

// Use the existing memory oracle for both executions, but model instruction
// order and register commits independently of the generated source.
constexpr char driver[] = R"cpp(
void reference_writer(RegisterState& s, u64 link) {
  s.x30 = link;
  s.x8 = s.load_le<8>(s.x0, false, true);
  s.x8 = u32(s.x8 + s.x1);
  s.store_le<8>(s.x0, s.x8, false, true);
  s.x0 = s.x8 + s.x1;
}

bool reference(RegisterState& s, bool call) {
  const auto sp = s.sp, saved = s.x19, link = s.x30;
  s.sp -= 16;
  s.store_le<64>(s.sp, s.x19, true, false);
  s.store_le<64>(s.sp + 8, s.x30, true, false);
  s.x19 = s.x1;
  if (call) {
    reference_writer(s, return_pc);
  } else if (s.x2) {
    s.store_le<8>(s.x0, s.x1, false, true);
  }
  s.x19 = s.load_le<64>(s.sp, true, false);
  s.x0 += s.x19;
  s.x30 = s.load_le<64>(s.sp + 8, true, false);
  s.sp += 16;
  return s.sp == sp && s.x19 == saved && s.x30 == link;
}

template<class Run>
int outcome(RegisterState& s, Run run) {
  try {
    return run(s) ? 1 : 0;
  } catch (int error) {
    if (error != 1) throw;
    return -1;
  }
}

bool same(const RegisterState& a, const RegisterState& b) {
  return a.accesses == b.accesses && a.last_stack == b.last_stack &&
         a.last_tag_check == b.last_tag_check && a.memory == b.memory &&
         a.sp == b.sp && a.x30 == b.x30 && a.x19 == b.x19 && a.x8 == b.x8 &&
         a.x0 == b.x0 && a.x1 == b.x1 && a.x2 == b.x2 && a.x3 == b.x3 &&
         a.n == b.n && a.z == b.z && a.c == b.c && a.v == b.v;
}

int main() {
  for (auto run : {run_nested, run_indirect, run_mixed}) for (u64 address : {16ull, 96ull, 104ull, 120ull}) {
    for (int fault = -1; fault < 7; ++fault) {
      RegisterState initial;
      initial.x0 = address;
      initial.x1 = 0x55;
      initial.x2 = 1;
      initial.x19 = 0x1234;
      initial.x30 = 0x12345678;
      initial.fault = fault;
      auto expected = initial, actual = initial;
      const auto want = outcome(expected, [run](RegisterState& s) {
        const auto saved = s.x30;
        s.sp -= 16;
        s.store_le<64>(s.sp + 8, saved, true, false);
        s.x30 = run == run_mixed ? mixed_link : run == run_indirect ? indirect_link : nested_link;
        if (!reference(s, false)) return false;
        if (run == run_mixed) s.x30 = mixed_link + 8;
        s.x0 += 7;
        s.x30 = s.load_le<64>(s.sp + 8, true, false);
        s.sp += 16;
        return s.x30 == saved;
      });
      if (outcome(actual, run) != want || !same(expected, actual)) return 42;
    }
  }
  for (bool alias : {false, true}) {
    for (int fault = -1; fault < 4; ++fault) {
      RegisterState initial;
      initial.fault = fault;
      initial.x1 = 203;
      initial.x2 = 45;
      auto expected = initial, actual = initial;
      const auto want = outcome(expected, [alias](RegisterState& s) {
        s.sp -= 32;
        s.store_le<64>(s.sp + 8, s.x30, true, false);
        s.x0 = s.sp;
        if (alias) s.x3 = s.sp + 6;
        s.x30 = alias ? alias_return_pc : sparse_return_pc;
        s.store_le<8>(alias ? s.x3 + 1 : s.x0 + 16, s.x1, false, true);
        s.store_le<8>(s.x0 + 7, s.x2, false, true);
        s.x0 = s.x1 + s.x2;
        s.x30 = s.load_le<64>(s.sp + 8, true, false);
        s.sp += 32;
        return true;
      });
      const auto got = outcome(actual, [alias](RegisterState& s) {
        if (alias) run_alias(s);
        else run_sparse(s);
        return true;
      });
      if (want != (fault < 0 ? 1 : -1) || want != got || !same(expected, actual)) {
        std::fprintf(stderr, "sparse writer mismatch at fault %d alias %d\n", fault, alias);
        return 6;
      }
    }
  }
  for (auto [run, branch] : {std::pair{run_translated, 0}, std::pair{run_local, 0},
                             std::pair{run_register, 0}, std::pair{run_joined, 0},
                             std::pair{run_joined, 1}, std::pair{run_separated, 0},
                             std::pair{run_separated, 1}, std::pair{run_multiple, 0},
                             std::pair{run_multiple, 1}, std::pair{run_multiple, 2},
                             std::pair{run_multiple, 4}}) {
    const bool choice = run == run_joined || run == run_separated || run == run_multiple;
    for (int fault = -1; fault < (choice ? 7 : 6); ++fault) {
      RegisterState initial;
      initial.x3 = branch;
      initial.fault = fault;
      initial.x2 = 245;
      auto expected = initial, actual = initial;
      const auto want = outcome(expected, [run, choice](RegisterState& s) {
        const auto frame = run == run_separated || run == run_multiple ? 32 : 16;
        const auto alternative = frame == 32 ? 16 : 6;
        s.sp -= frame;
        s.store_le<64>(s.sp + 8, s.x30, true, false);
        s.store_le<8>(s.sp + 7, s.x2, true, false);
        if (choice) s.store_le<8>(s.sp + alternative, s.x2, true, false);
        s.x0 = s.sp + (choice && s.x3 ? alternative : 7);
        if (run == run_multiple && (s.x3 & 2)) s.x0 = s.sp + 23;
        if (run == run_multiple && (s.x3 & 4)) s.x0 = s.sp + 1;
        reference_writer(s, run == run_multiple ? multiple_return_pc :
                            run == run_separated ? separated_return_pc :
                            run == run_joined ? joined_return_pc :
                            run == run_register ? register_return_pc :
                            run == run_translated ? translated_return_pc : local_return_pc);
        s.x0 = s.load_le<8>(s.sp + 7, true, false);
        s.x30 = s.load_le<64>(s.sp + 8, true, false);
        s.sp += frame;
        return true;
      });
      const auto got = outcome(actual, [run](RegisterState& s) {
        run(s);
        return true;
      });
      if (want != (fault < 0 ? 1 : -1) || want != got || !same(expected, actual)) {
        std::fprintf(stderr, "frame writer mismatch at fault %d\n", fault);
        return 5;
      }
    }
  }
  // The return checks all pass even though the store changes the pointer
  // spill. Substituting the old X3 here would read the wrong byte.
  for (int fault = -1; fault < 6; ++fault) {
    RegisterState initial;
    initial.x0 = initial.sp - 24;
    initial.x1 = 17;
    initial.x3 = 16;
    initial.memory[16] = 41;
    initial.memory[17] = 42;
    initial.fault = fault;
    auto expected = initial, actual = initial;
    const auto want = outcome(expected, [](auto& s) {
      s.sp -= 32;
      s.template store_le<64>(s.sp + 24, s.x30, true, false);
      s.template store_le<64>(s.sp + 8, s.x3, true, false);
      s.template store_le<8>(s.x0, s.x1, false, true);
      s.x3 = s.template load_le<64>(s.sp + 8, true, false);
      s.x0 = s.template load_le<8>(s.x3, false, true);
      s.x30 = s.template load_le<64>(s.sp + 24, true, false);
      s.sp += 32;
      return true;
    });
    if (outcome(actual, run_reload) != want || !same(expected, actual) ||
        (fault < 0 && actual.x0 != 42)) return 2;
  }
  // The same store may or may not redirect a subsequent call argument.
  // Both paths restore the link register. Inspect the faulting call's
  // actual argument and PC as well as its eventual result.
  for (bool alias : {false, true}) {
    for (int fault = -1; fault < 6; ++fault) {
      RegisterState initial;
      initial.x0 = alias ? initial.sp - 24 : 16;
      initial.x1 = 17;
      initial.memory[20] = 41;
      initial.memory[21] = 42;
      initial.fault = fault;
      auto expected = initial, actual = initial;
      const auto want = outcome(expected, [](RegisterState& s) {
        s.sp -= 32;
        s.store_le<64>(s.sp + 24, s.x30, true, false);
        s.store_le<64>(s.sp + 8, s.x0, true, false);
        s.store_le<8>(s.x0, s.x1, false, true);
        s.x0 = s.load_le<64>(s.sp + 8, true, false);
        s.x30 = read_return_pc;
        s.x0 = s.load_le<8>(s.x0 + 4, false, true);
        s.x30 = s.load_le<64>(s.sp + 24, true, false);
        s.sp += 32;
        return true;
      });
      if (want != (fault < 0 ? 1 : -1) || outcome(actual, run_reload_call) != want ||
          !same(expected, actual) || (fault < 0 && actual.x0 != (alias ? 42u : 41u))) return 3;
    }
  }
  // Both calls complete before checking the restored link. A changed
  // pointer spill redirects the reader without invalidating the return.
  const auto entry_sp = RegisterState{}.sp;
  for (u64 destination : {32ull, entry_sp - 24, entry_sp - 8}) {
    for (u64 increment : {0ull, 1ull}) {
      RegisterState initial;
      initial.x0 = destination;
      initial.x1 = increment;
      initial.x3 = 16;
      initial.memory[20] = 41;
      initial.memory[21] = 42;
      initial.memory[32] = 73;
      const bool redirected = destination == initial.sp - 24 && increment;
      const bool corrupt = destination == initial.sp - 8 && increment;
      for (int fault = -1; fault < 7; ++fault) {
        auto expected = initial, actual = initial;
        expected.fault = actual.fault = fault;
        const auto want = outcome(expected, [](RegisterState& s) {
          const auto sp = s.sp, link = s.x30;
          s.sp -= 32;
          s.store_le<64>(s.sp + 24, link, true, false);
          s.store_le<64>(s.sp + 8, s.x3, true, false);
          reference_writer(s, spill_writer_pc);
          s.x0 = s.load_le<64>(s.sp + 8, true, false);
          s.x30 = spill_reader_pc;
          s.x0 = s.load_le<8>(s.x0 + 4, false, true);
          s.x30 = s.load_le<64>(s.sp + 24, true, false);
          s.sp += 32;
          return s.sp == sp && s.x30 == link;
        });
        const auto got = outcome(actual, run_reload_after_writer);
        if (want != (fault >= 0 ? -1 : corrupt ? 0 : 1) || got != want ||
            !same(expected, actual) || (fault < 0 && actual.x0 != (redirected ? 42u : 41u))) {
          std::fprintf(stderr, "writer destination=%llu increment=%llu fault=%d want=%d got=%d\n",
                       destination, increment, fault, want, got);
          return 4;
        }
      }
    }
  }
  for (bool call : {false, true}) {
    for (bool write : {false, true}) {
      if (call && !write) continue;
      const int accesses = call ? 6 : write ? 5 : 4;
      // A byte inside either save can change or retain the original value.
      for (u64 address : {16ull, 115ull, 126ull}) {
        for (bool change : {false, true}) {
          RegisterState initial;
          initial.x19 = 0x123456789abcdef0ull;
          initial.x30 = 0x0043218765432100ull;
          initial.x8 = ~0ull;
          initial.x0 = address;
          initial.x2 = write;
          initial.memory[16] = 0x7f;
          const u64 old = address == 115 ? (initial.x19 >> 24) & 255 :
                          address == 126 ? (initial.x30 >> 48) & 255 : initial.memory[16];
          initial.x1 = 0x1234567800000000ull | ((call ? 0 : old) + change);
          for (int fault = -1; fault < accesses; ++fault) {
            auto expected = initial, actual = initial;
            expected.fault = actual.fault = fault;
            const int want = outcome(expected, [=](auto& s) { return reference(s, call); });
            const int got = outcome(actual, call ? run_writer : run_conditional);
            const bool corrupt = write && change && address != 16;
            if (want != (fault >= 0 ? -1 : corrupt ? 0 : 1) || got != want ||
                !same(expected, actual)) {
              std::fprintf(stderr, "call=%d write=%d address=%llu change=%d fault=%d want=%d got=%d\n",
                           call, write, address, change, fault, want, got);
              return 1;
            }
          }
        }
      }
    }
  }
}
)cpp";

using Bodies = std::map<string, string>;

void Recover(const string& image, std::ostream& out, Bodies& bodies, bool strict_first) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "missing ELF frontend");
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    std::map<string, std::size_t> slots;
    for (const auto& fn : backend.Functions())
      slots.emplace(string(fn.name), slots.size());
    const auto tail = slots.at("checked_tail");
    auto closed_tail = [&] {
      const auto checked = backend.RecoverChecked(tail);
      Require(checked && checked->checks_closed_tail && checked->dependencies.empty() &&
              checked->checked_registers == (1u << 30) && checked->checked_vector_low64 == (1u << 12),
              "closed tail requires the link and the affected vector save");
      return checked->body.text;
    };
    if (strict_first)
      Require(std::holds_alternative<artifact::Source>(backend.Recover(slots.at("closed_target"))),
              "closed target rejected");
    const auto first_tail = closed_tail();
    Require(std::holds_alternative<artifact::Failure>(backend.Recover(tail)) &&
            closed_tail() == first_tail, "checked tail reused an invalid contract");
    if (strict_first) bodies.emplace("checked_tail", first_tail);
    else Require(bodies.at("checked_tail") == first_tail, "checked tail depends on cache order");
    // Produce the child without a strict lookup. Checked recovery must
    // compose immediately, even when its strict cache slot is still empty.
    const auto compose = [&](const string& parent, const string& child) {
      const auto id = slots.at(parent);
      const std::vector<std::size_t> dependencies{slots.at(child)};
      const auto result = backend.RecoverChecked(id, dependencies);
      Require(result && result->dependencies == dependencies, parent + ": lost checked child");
      return result->body.text;
    };
    const auto chain = [&] {
      Require(backend.RecoverChecked(slots.at("conditional_write")).has_value(), "missing leaf");
      const std::vector<std::size_t> available{slots.at("conditional_write")};
      for (const auto* name : {"direct_save", "indirect_save"})
        Require(!backend.RecoverChecked(slots.at(name), available),
                string(name) + ": frame argument escaped checked caller validation");
      Bodies result;
      for (const auto* name : {"nested_checked", "nested_indirect", "mixed_checked"})
        result.emplace(name, compose(name, "conditional_write"));
      result.emplace("outer_checked", compose("outer_checked", "nested_checked"));
      return result;
    };
    Bodies cold;
    if (!strict_first) cold = chain();
    const auto caller = slots.at("call_writer");
    const auto writer = slots.at("writer");
    const auto nonprivate = slots.at("nonprivate_tail");
    if (strict_first) Require(std::holds_alternative<artifact::Source>(backend.Recover(writer)),
                              "writer must have an independent return contract");
    const auto transferred = backend.RecoverChecked(nonprivate);
    Require(transferred && transferred->checks_closed_tail && transferred->dependencies.empty() &&
            transferred->checked_registers == (1u << 30) &&
            std::holds_alternative<artifact::Failure>(backend.Recover(nonprivate)),
            "tail writer needs a local guard without publishing a strict guarantee");
    if (strict_first) bodies.emplace("nonprivate_tail", transferred->body.text);
    else Require(bodies.at("nonprivate_tail") == transferred->body.text, "writer tail cache mismatch");
    const auto local = slots.at("frame_writer");
    const auto translated = slots.at("translated_writer");
    auto local_body = [&] {
      const auto result = backend.Recover(local);
      const auto* body = std::get_if<artifact::Source>(&result);
      Require(body != nullptr, "local writer rejected");
      return body->text;
    };
    if (strict_first) bodies.emplace("frame_writer", local_body());
    const auto wrapper = backend.Recover(translated);
    Require(std::holds_alternative<artifact::Source>(wrapper), "translated writer rejected");
    const auto& translated_text = std::get<artifact::Source>(wrapper).text;
    if (strict_first) bodies.emplace("translated_writer", translated_text);
    else Require(bodies.at("translated_writer") == translated_text, "translated writer cache mismatch");
    auto check = [&](const string& name, const string& entry) {
      const auto id = slots.at(name);
      auto strict = [&] {
        auto result = backend.Recover(id);
        const auto* failure = std::get_if<artifact::Failure>(&result);
        Require(failure != nullptr, name + ": checked proof escaped into strict recovery");
        if (id == caller || name == "reload_after_writer") {
          Require(failure->reason == "unproven_callee" && failure->offset == (id == caller ? 16u : 12u),
                  name + ": expected strict rejection at BL");
        } else if (name == "reload_call") {
          Require(failure->reason == "link_register_modified" && failure->offset == 20,
                  name + ": expected strict rejection at reader call");
        } else if (name == "reload_argument") {
          Require(failure->reason == "link_register_modified" && failure->offset == 24,
                  name + ": expected strict rejection at link restore");
        } else {
          Require(failure->stage == artifact::Stage::kCallingConvention &&
                      failure->reason == "preserved_register_modified" && failure->offset == 24,
                  name + ": expected strict rejection at X19 restore");
        }
      };
      if (strict_first) strict();
      const auto checked = backend.RecoverChecked(id);
      const auto mask = (name.starts_with("reload_") ? 0u : (1u << 19)) | (1u << 30);
      Require(checked && checked->checked_registers == mask, name + ": wrong saved register mask");
      const auto& text = checked->body.text;
      if (name == "reload_call" || name == "reload_after_writer") {
        const auto& uses = checked->body.local_address_uses;
        Require(uses.size() == 1 && uses.front().definition == 16 && uses.front().offset == 20 &&
                    uses.front().target == slots.at("read_byte") &&
                    text.find("const u64 loaded_address5 = s.load_le<64>") != string::npos,
                "lost or misattributed post-store address\n" + text);
        const auto& arguments = checked->body.address_arguments;
        if (name == "reload_call") {
          Require(arguments.empty(), "post-store pointer escaped to entry arguments");
        } else {
          Require(arguments.size() == 1 && arguments.front().offset == 12 &&
                      arguments.front().argument == 0 && arguments.front().base == 0 &&
                      arguments.front().read && arguments.front().write,
                  "only the writer may consume a proven entry address\n" + text);
          const auto* layout = std::get_if<artifact::ParameterLayout>(&uses.front().layout);
          Require(layout && layout->base == 0 && layout->members &&
                      *layout->members == artifact::AddressMembers{{4, 8, true, false, {.zero_to_32 = true}}},
                  "reader layout must belong to the reloaded value");
        }
      }
      const auto suffix = std::to_string(id);
      const auto symbol = "checked_function_" + suffix;
      Require(text.find("bool " + symbol + "(RegisterState& s)") != string::npos &&
                  text.find("void function_" + suffix + "(") == string::npos &&
                  text.find("effect_" + suffix + "(") == string::npos,
              name + ": wrong checked entry or leaked unchecked adapter\n" + text);
      strict();
      const auto warm = backend.RecoverChecked(id);
      Require(warm && warm->checked_registers == mask && warm->body.text == text,
              name + ": checked recovery changed after strict lookup");
      if (strict_first) {
        bodies.emplace(name, text);
      } else {
        Require(bodies.at(name) == text, name + ": cache order changed the translation");
        out << text << "\nconstexpr auto " << entry << " = " << symbol << ";\n";
      }
    };
    check("call_writer", "run_writer");
    check("conditional_write", "run_conditional");
    check("reload_argument", "run_reload");
    check("reload_call", "run_reload_call");
    check("reload_after_writer", "run_reload_after_writer");
    if (!strict_first) {
      const auto plus = backend.Recover(slots.at("plus_seven"));
      out << std::get<artifact::Source>(plus).text << '\n';
    }
    for (const auto& [symbol, name] : std::map<string, string>{{"nested_checked", "nested"},
             {"nested_indirect", "indirect"}, {"mixed_checked", "mixed"}}) {
      const auto nested = slots.at(symbol);
      const std::vector<std::size_t> children{slots.at("conditional_write")};
      Require(std::holds_alternative<artifact::Failure>(backend.Recover(nested)) &&
              !backend.RecoverChecked(nested), "missing adapter must block the continuation");
      auto adapter = backend.RecoverChecked(nested, children);
      Require(adapter && adapter->dependencies == children, "missing nested return check");
      Require(std::holds_alternative<artifact::Failure>(backend.Recover(nested)) &&
              !backend.RecoverChecked(nested), "guard escaped into strict or independent recovery");
      if (!strict_first) {
        const auto pc = std::get<artifact::VirtualAddress>(backend.Functions()[nested].start).value;
        out << adapter->body.text << "\nconstexpr auto run_" << name << " = checked_function_" << nested
            << ";\nconstexpr u64 " << name << "_link = " << pc + (name == "indirect" ? 16 : 12) << "ull;\n";
      }
    }
    const auto vector_id = slots.at("vector_save");
    const auto vector = backend.RecoverChecked(vector_id);
    Require(vector && vector->checked_registers == (1u << 30) &&
            vector->checked_vector_low64 == (1u << 8) &&
            std::holds_alternative<artifact::Failure>(backend.Recover(vector_id)),
            "conditional low-lane preservation must not become a strict proof");
    const auto ordered_id = slots.at("ordered_write");
    const auto ordered = backend.RecoverChecked(ordered_id);
    Require(ordered && ordered->checked_registers == ((1u << 19) | (1u << 30)) &&
            ordered->body.text.find("store_release_le<8>") != string::npos &&
            std::holds_alternative<artifact::Failure>(backend.Recover(ordered_id)),
            "release store must preserve ordering and require a checked return");
    for (const auto name : {"known_overlap", "tail_writer",
                            "recursive_call"})
      Require(!backend.RecoverChecked(slots.at(name)), string(name) + ": unsafe checked recovery");

    const auto outer = slots.at("outer_checked");
    Require(std::holds_alternative<artifact::Failure>(backend.Recover(outer)) &&
            !backend.RecoverChecked(outer), "composed adapter escaped into independent recovery");
    const auto warm = chain();
    if (!strict_first) Require(cold == warm, "checked bodies depend on strict cache order");

    const auto unsafe = slots.at("writer_save");
    Require(std::holds_alternative<artifact::Failure>(backend.Recover(unsafe)) &&
            !backend.RecoverChecked(unsafe), "indirect store into live save");
    const auto joined = slots.at("joined_writer");
    const auto joined_result = backend.Recover(joined);
    Require(std::holds_alternative<artifact::Source>(joined_result), "safe joined writer rejected");
    const auto separated = slots.at("separated_writer");
    const auto separated_result = backend.Recover(separated);
    Require(std::holds_alternative<artifact::Source>(separated_result), "save between disjoint writes rejected");
    const auto multiple = slots.at("multiple_writer");
    const auto multiple_result = backend.Recover(multiple);
    Require(std::holds_alternative<artifact::Source>(multiple_result), "save between interior writes rejected");
    const auto via = slots.at("register_writer");
    const auto via_result = backend.Recover(via);
    Require(std::holds_alternative<artifact::Source>(via_result), "safe indirect frame writer rejected");
    const auto leaf = backend.Recover(writer);
    const auto* source = std::get_if<artifact::Source>(&leaf);
    Require(source && source->stateful.result_bits == 64, "missing independently proven writer");
    Require(local_body() == bodies.at("frame_writer"), "frame writer changed after summary reuse");
    if (!strict_first) {
      for (const string prefix : {"sparse", "alias"}) {
        const auto frame = slots.at(prefix + "_frame");
        const auto pc = std::get<artifact::VirtualAddress>(backend.Functions()[frame].start).value;
        const auto parent = backend.Recover(frame);
        Require(std::holds_alternative<artifact::Source>(parent), prefix + " writer rejected");
        out << std::get<artifact::Source>(backend.Recover(slots.at(prefix + "_leaf"))).text
            << std::get<artifact::Source>(parent).text << "\nconstexpr auto run_" << prefix
            << " = function_" << frame << ";\nconstexpr u64 " << prefix << "_return_pc = "
            << pc + (prefix == "alias" ? 20 : 16) << "ull;\n";
      }
      const auto start = std::get<artifact::VirtualAddress>(backend.Functions()[caller].start).value;
      out << source->text << "\nconstexpr u64 return_pc = " << start + 20 << "ull;\n";
      const auto translated_start =
          std::get<artifact::VirtualAddress>(backend.Functions()[translated].start).value;
      out << std::get<artifact::Source>(backend.Recover(slots.at("shifted"))).text
          << translated_text << "\nconstexpr auto run_translated = function_" << translated
          << ";\nconstexpr u64 translated_return_pc = " << translated_start + 20 << "ull;\n";
      const auto joined_start = std::get<artifact::VirtualAddress>(backend.Functions()[joined].start).value;
      const auto separated_start = std::get<artifact::VirtualAddress>(backend.Functions()[separated].start).value;
      const auto multiple_start = std::get<artifact::VirtualAddress>(backend.Functions()[multiple].start).value;
      out << std::get<artifact::Source>(multiple_result).text << "\nconstexpr auto run_multiple = function_" << multiple
          << ";\nconstexpr u64 multiple_return_pc = " << multiple_start + 48 << "ull;\n";
      out << std::get<artifact::Source>(separated_result).text << "\nconstexpr auto run_separated = function_" << separated
          << ";\nconstexpr u64 separated_return_pc = " << separated_start + 32 << "ull;\n";
      out << std::get<artifact::Source>(joined_result).text << "\nconstexpr auto run_joined = function_" << joined
          << ";\nconstexpr u64 joined_return_pc = " << joined_start + 36 << "ull;\n";
      const auto via_start = std::get<artifact::VirtualAddress>(backend.Functions()[via].start).value;
      out << std::get<artifact::Source>(via_result).text << "\nconstexpr auto run_register = function_" << via
          << ";\nconstexpr u64 register_return_pc = " << via_start + 24 << "ull;\n";
      const auto local_start = std::get<artifact::VirtualAddress>(backend.Functions()[local].start).value;
      out << bodies.at("frame_writer") << "\nconstexpr auto run_local = function_" << local
          << ";\nconstexpr u64 local_return_pc = " << local_start + 20 << "ull;\n";
      const auto reader = backend.Recover(slots.at("read_byte"));
      const auto read_start = std::get<artifact::VirtualAddress>(
          backend.Functions()[slots.at("reload_call")].start).value;
      out << std::get<artifact::Source>(reader).text
          << "\nconstexpr u64 read_return_pc = " << read_start + 24 << "ull;\n";
      const auto spill_start = std::get<artifact::VirtualAddress>(
          backend.Functions()[slots.at("reload_after_writer")].start).value;
      out << "constexpr u64 spill_writer_pc = " << spill_start + 16 << "ull;\n"
          << "constexpr u64 spill_reader_pc = " << spill_start + 24 << "ull;\n";
    }
    return 0;
  });
  Require(std::holds_alternative<int>(status) && std::get<int>(status) == 0, "ELF visit failed");
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: checked_return_test host_cxx include_dir memory_state.inc");
  for (const auto* tool : {"ccache", "clang", "aarch64-linux-gnu-ld"})
    if (!cli_fixture::Available(tool)) return 77;
  const fs::path host(argv[1]);
  const auto compiler = host.has_parent_path() ? fs::absolute(host).string() : host.string();
  const auto include = fs::absolute(argv[2]).string();
  const auto state = fs::absolute(argv[3]);
  cli_fixture::Workspace workspace;
  std::ofstream("checked.S") << assembly;
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           "-c", "checked.S", "-o", "checked.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000",
                           "-e", "conditional_write", "-o", "sample", "checked.o"});
  const auto image = cli_fixture::Read("sample");
  std::ofstream out;
  out.exceptions(std::ios::badbit | std::ios::failbit);
  out.open("driver.cc");
  out << cli_fixture::Read(state) << '\n';
  Bodies bodies;
  Recover(image, out, bodies, true);
  Recover(image, out, bodies, false);
  out << driver;
  out.close();
  cli_fixture::RunChecked({"ccache", compiler, "-std=c++20", "-I", include,
                           "-c", "driver.cc", "-o", "driver.o"});
  cli_fixture::RunChecked({compiler, "driver.o", "-o", "driver"});
  cli_fixture::RunChecked({"./driver"});
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

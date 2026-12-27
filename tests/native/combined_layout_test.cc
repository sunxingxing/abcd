// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <barrier>
#include <cstdint>
#include <fstream>
#include <future>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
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
using Members = artifact::AddressMembers;
using Slots = std::map<string, std::size_t>;

struct RegisterUse {
  string target;
  bool touches_x19;
  bool reader;
  bool conditional;
};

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
  bool check_reload = false;
  std::optional<std::size_t> inconsistent_stack_at{};
  bool calls_only = false;
  std::vector<artifact::AddressArgument> expected_arguments{};
  std::optional<RegisterUse> register_use{};
};

Example AcrossCall(const string& symbol, const string& target, bool touches_x19,
                   bool conditional = false, bool reader = false) {
  // Both registers are consumed before the call too. Losing a definition
  // afterwards must not suppress its original publication.
  const string guard = conditional ? "cbz x2,1f\n" : "";
  Example test{symbol, "stp x19,x20,[sp,#-32]!\nstr x30,[sp,#16]\n"
                       "add x19,x0,#8\nadd x20,x1,#16\neor x3,x19,x20\n" +
                       guard + "bl " + target + "\n1: add x0,x19,x20\n"
                       "ldr x30,[sp,#16]\nldp x19,x20,[sp],#32\nret",
               {}, {}, {}, 0};
  test.register_use = RegisterUse{target, touches_x19, reader, conditional};
  return test;
}

struct CallSite {
  std::size_t offset;
  std::int64_t displacement;
  const char* target;
};

// Even rejected layouts must retain every independently proven argument.
Example Calls(const string& name, const string& body, std::initializer_list<CallSite> sites,
              const Members& members, std::int64_t anchor = 0,
              std::vector<artifact::AddressField> local = {}) {
  Example test{name, body, members, local, {}, sites.size(), 0, anchor};
  test.calls_only = local.empty();
  for (const auto& site : sites) {
    test.expected_arguments.push_back({site.offset, 3, 0, site.displacement, {}, true, false, false});
    if (!members.empty()) test.targets.emplace_back(site.target);
  }
  return test;
}

std::vector<Example> Examples() {
  const Members pair{{0, 32, true, false}, {8, 64, true, false}};
  const artifact::AddressField word{0, 32, 0, 1, 0};
  const artifact::AddressIndex term{1, 32, false, 16};
  const Members words{{0, 32, true, false}, {8, 32, true, false}};
  // X19 keeps the entry base across ordinary calls without relying on X0
  // or X3 surviving. The prologue occupies the first eight bytes.
  auto sequential = [](const string& calls) {
    return "stp x19,x30,[sp,#-16]!\nmov x19,x0\n" + calls + "\nldp x19,x30,[sp],#16\nret";
  };
  // The local load is independent of the spill proof. Losing the pointer
  // must retract the call edge, not the caller's own word at offset zero.
  auto frame = [&](string name, const string& transfers, unsigned call_word) {
    Example test{name, "stp x29,x30,[sp,#-48]!\nldr w8,[x0]\n" + transfers +
                       "\nadd x3,x3,#8\nbl wide\nldp x29,x30,[sp],#48\nret",
                 {{0, 32, true, false}}, {}, {}, 0};
    test.check_reload = true;
    if (call_word) {
      test.members = pair;
      test.local = {word};
      test.targets = {"wide"};
      test.arguments = 1;
      test.argument = artifact::AddressArgument{4u * call_word, 3, 0, 8, {}, true, false, false};
    }
    return test;
  };
  // Unlike the raw pointer spills above, both arms store an already
  // derived address. The join has one physical load, not a register Phi.
  auto member_join = [&](const string& name, const string& other, bool proven) {
    Example test{name, "stp x29,x30,[sp,#-48]!\nldr w8,[x0]\ncbz x2,1f\n"
                       "add x9,x0,#8\nstr x9,[sp,#32]\nb 2f\n1: " + other +
                       "\n2: ldr x3,[sp,#32]\nbl wide\nldp x29,x30,[sp],#48\nret",
                 {{0, 32, true, false}}, {}, {}, 0};
    test.check_reload = true;
    if (proven) {
      test.members = pair;
      test.local = {word};
      test.targets = {"wide"};
      test.arguments = 1;
      test.argument = artifact::AddressArgument{36, 3, 0, 8, {}, true, false, false};
    }
    return test;
  };
  // A possibly external store invalidates saved-register proofs. Use a
  // balanced tail transfer so no saved link needs to survive the store.
  Example unknown_store{"unknown_store",
      "sub sp,sp,#16\nldr w8,[x0]\nstr x0,[sp,#8]\ncbz x2,1f\n"
      "eor x10,x4,x5\nstr w1,[x10]\n1: ldr x3,[sp,#8]\n"
      "add x3,x3,#8\nadd sp,sp,#16\nb wide", {{0, 32, true, false}}, {}, {}, 0};
  unknown_store.check_reload = true;
  // Save LR after the unknown write. A later private call cannot revive
  // the pointer invalidated on the fallthrough edge.
  Example unknown_before_call{"unknown_before_call",
      "sub sp,sp,#16\nldr w8,[x0]\nstr x0,[sp,#8]\ncbz x2,1f\n"
      "eor x10,x4,x5\nstr w1,[x10]\n1: str x30,[sp]\nbl increment\n"
      "ldr x3,[sp,#8]\nadd x3,x3,#8\nbl wide\nldr x30,[sp]\nadd sp,sp,#16\nret",
      {{0, 32, true, false}}, {}, {}, 0};
  unknown_before_call.check_reload = true;
  Example unbalanced{"unbalanced",
      "sub sp,sp,#16\nstr x0,[sp,#8]\ncbz x2,1f\nsub sp,sp,#16\n"
      "1: ldr x3,[sp,#8]\nadd sp,sp,#16\nb wide", {}, {}, {}, 0};
  unbalanced.inconsistent_stack_at = 16;
  return {
      // The caller is recovered before its dependencies, then checked again
      // with published summaries. A restored register was still written.
      AcrossCall("keep_reader", "wide", false, false, true),
      AcrossCall("keep_effect", "framed_increment", false),
      AcrossCall("keep_conditional", "framed_increment", false, true),
      AcrossCall("drop_restored", "touch_saved", true),
      AcrossCall("drop_restore_only", "restore_saved", true),
      AcrossCall("drop_conditional", "maybe_touch_saved", true),
      AcrossCall("drop_nested", "nested_touch", true),
      AcrossCall("drop_tail", "relay_touch", true),
      AcrossCall("drop_one_arm", "touch_saved", true, true),
      // Independent snapshots of the same entry in sibling scopes must
      // resolve to the parameter, never to a declaration in the other arm.
      {"sibling_copies", "str x30,[sp,#-16]!\ncbz x2,1f\n"
                         "mov x8,x0\nmov x9,x8\nadd x0,x9,#1\nb 2f\n"
                         "1: mov x10,x0\nmov x11,x10\nadd x0,x11,#2\n"
                         "2: bl framed_increment\nldr x30,[sp],#16\nret", {}, {}, {}, 0},
      // One arm mutates X8. Its joined storage cannot be used as an
      // immutable name for the snapshot that reaches the call.
      {"mutable_copy", "str x30,[sp,#-16]!\nmov x8,x0\ncbz x2,1f\nadd x8,x8,#1\n"
                       "1: mov x9,x8\nmov x0,x9\nbl framed_increment\n"
                       "ldr x30,[sp],#16\nret", {}, {}, {}, 0},
      {"relay_touch", "b touch_saved", {}, {}, {}, 0},
      {"nested_touch", "str x30,[sp,#-16]!\nbl touch_saved\nldr x30,[sp],#16\nret",
       {}, {}, {}, 0},
      {"touch_saved", "str x19,[sp,#-16]!\nmov x19,x0\nadd x0,x19,#1\n"
                      "ldr x19,[sp],#16\nret", {}, {}, {}, 0},
      {"restore_saved", "str x19,[sp,#-16]!\nadd x0,x0,#1\n"
                        "ldr x19,[sp],#16\nret", {}, {}, {}, 0},
      {"maybe_touch_saved", "cbz x1,1f\nstr x19,[sp,#-16]!\nmov x19,x0\n"
                            "ldr x19,[sp],#16\n1: add x0,x0,#1\nret", {}, {}, {}, 0},
      // Pure callers retain a relative member list, not the child's combined flag.
      {"outer", "add x0,x0,#16\nb relay", pair, {}, {"relay"}, 1, 0, 16},
      {"relay", "b ordinary", pair, {}, {"ordinary"}},
      {"ordinary", "str x30,[sp,#-16]!\nldr w8,[x0]\nadd x3,x0,#8\nbl wide\n"
                   "ldr x30,[sp],#16\nret", pair, {word}, {"wide"}},
      {"repeated", "ldr w8,[x0]\nldr w9,[x0]\nadd x3,x0,#8\nb wide",
       pair, {{0, 32, 0, 2, 0}}, {"wide"}},
      {"local_update", "ldr w8,[x0]\nstr w1,[x0]\nadd x3,x0,#8\nb wide",
       {{0, 32, true, true}, {8, 64, true, false}}, {{0, 32, 0, 1, 1}}, {"wide"}},
      // The local halfword update survives promotion. Only its own load
      // contributes a site, even when the child reads the same bytes signed.
      {"promoted_update", "ldrh w8,[x0]\nadd w8,w8,#1\nstrh w8,[x0]\nadd x3,x0,#8\nb wide",
       {{0, 16, true, true, {.zero_to_32 = true, .update = true}}, {8, 64, true, false}},
       {{0, 16, 0, 1, 1}}, {"wide"}},
      {"translated_update", "ldrh w8,[x0,#8]\nadd w8,w8,#1\nstrh w8,[x0,#8]\n"
                            "ldr w9,[x0]\nadd x3,x0,#8\nb signed_half",
       {{0, 32, true, false}, {8, 16, true, true,
           {.sign_to_64 = true, .zero_to_32 = true, .update = true}}},
       {word, {0, 16, 8, 1, 1}}, {"signed_half"}},
      {"local_signed_half", "ldrsh x8,[x0]\nmov x3,x0\nb unsigned_half",
       {{0, 16, true, false, {.sign_to_64 = true, .zero_to_32 = true}}}, {}, {"unsigned_half"}},
      {"local_unsigned_half", "ldrh w8,[x0,#8]\nadd x3,x0,#8\nb signed_half",
       {{8, 16, true, false, {.sign_to_64 = true, .zero_to_32 = true}}}, {}, {"signed_half"}},
      {"prior_half", "ldrh w8,[x0,#-8]\nsub x3,x0,#8\nb signed_half",
       {{-8, 16, true, false, {.sign_to_64 = true, .zero_to_32 = true}}}, {}, {"signed_half"}},
      {"prior_split_half", "ldrh w8,[x0,#-8]\nsub x3,x0,#10\nb shifted_half",
       {{-8, 16, true, false, {.sign_to_64 = true, .zero_to_32 = true}}}, {}, {"shifted_half"}},
      {"copied_half", "ldrh w8,[x0,#8]\nadd x9,x0,#8\nmov x3,x9\nb signed_half",
       {{8, 16, true, false, {.sign_to_64 = true, .zero_to_32 = true}}}, {}, {"signed_half"}},
      {"split_half", "ldrh w8,[x0,#8]\nadd x3,x0,#6\nb shifted_half",
       {{8, 16, true, false, {.sign_to_64 = true, .zero_to_32 = true}}}, {}, {"shifted_half"}},
      {"shifted_half", "ldrsh x0,[x3,#2]\nret", {{2, 16, true, false, {.sign_to_64 = true}}}, {}, {}, 0, 3},
      {"same_signed_half", "ldrsh x8,[x0]\nmov x3,x0\nb signed_half",
       {{0, 16, true, false, {.sign_to_64 = true}}}, {}, {"signed_half"}},
      Calls("mixed_half", "cbz x4,1f\nadd x3,x0,#8\nb signed_half\n"
            "1: add x3,x0,#8\nb unsigned_half", {{8, 8, "signed_half"}, {16, 8, "unsigned_half"}},
            {{0, 16, true, false, {.sign_to_64 = true, .zero_to_32 = true}}}, 8),
      // The third call enriches only the second interval after normalization.
      Calls("mixed_runs", sequential("add x3,x19,#8\nbl unsigned_half\nmov x3,x19\nbl wide\n"
                                     "add x3,x19,#8\nbl signed_half"),
            {{12, 8, "unsigned_half"}, {20, 0, "wide"}, {28, 8, "signed_half"}},
            {{0, 64, true, false}, {8, 16, true, false, {.sign_to_64 = true, .zero_to_32 = true}}}),
      {"revoked_half", "ldrh w8,[x0,#2]\nadd w8,w8,#1\nstrh w8,[x0,#2]\nmov x3,x0\nb wide",
       {}, {}, {}},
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

      // At a common anchor the two arms are possible uses, not two local reads.
      Calls("branch_siblings", "cbz x4,1f\nadd x3,x0,#8\nb narrow\n"
            "1: add x3,x0,#8\nb offset_read", {{8, 8, "narrow"}, {16, 8, "offset_read"}},
            words, 8),
      Calls("branch_local", "ldr w8,[x0]\nldr w9,[x0]\ncbz x4,1f\nadd x3,x0,#8\nb narrow\n"
            "1: add x3,x0,#8\nb offset_read", {{16, 8, "narrow"}, {24, 8, "offset_read"}},
            {{0, 32, true, false}, {8, 32, true, false}, {16, 32, true, false}},
            0, {{0, 32, 0, 2, 0}}),
      Calls("branch_separate", "cbz x4,1f\nadd x3,x0,#8\nb narrow\n"
            "1: add x3,x0,#16\nb narrow", {{8, 8, "narrow"}, {16, 16, "narrow"}}, {}),
      Calls("same_anchor_calls", sequential("add x3,x19,#8\nbl narrow\n"
            "add x3,x19,#8\nbl offset_read\nadd x3,x19,#8\nbl narrow"),
            {{12, 8, "narrow"}, {20, 8, "offset_read"}, {28, 8, "narrow"}}, words, 8),
      Calls("split_anchors", sequential("mov x3,x19\nbl narrow\nadd x3,x19,#8\nbl wide"),
            {{12, 0, "narrow"}, {20, 8, "wide"}}, pair),
      Calls("reverse_anchors", sequential("add x3,x19,#8\nbl wide\nmov x3,x19\nbl narrow"),
            {{12, 8, "wide"}, {20, 0, "narrow"}}, pair),
      Calls("local_and_calls", sequential("ldr w8,[x0]\nadd x3,x19,#8\nbl wide\n"
            "add x3,x19,#16\nbl narrow"), {{16, 8, "wide"}, {24, 16, "narrow"}},
            {{0, 32, true, false}, {8, 64, true, false}, {16, 32, true, false}}, 0, {word}),
      // Both calls agree with each other. Only the second conflicts with
      // the local word at zero, so validation must include the whole union.
      {"local_call_conflict", sequential("ldr w8,[x0]\nadd x3,x19,#8\nbl narrow\n"
                             "mov x3,x19\nbl wide"), {}, {}, {}, 2},
      Calls("third_overlap", sequential("mov x3,x19\nbl narrow\nadd x3,x19,#8\nbl wide\n"
            "add x3,x19,#12\nbl narrow"),
            {{12, 0, "narrow"}, {20, 8, "wide"}, {28, 12, "narrow"}}, {}),
      // A later divergent site invalidates the same-block proof even when
      // its anchor and members duplicate one of the first two calls.
      Calls("third_block", sequential("mov x3,x19\nbl narrow\nadd x3,x19,#8\nbl wide\n"
            "cbz x0,1f\nmov x3,x19\nbl narrow\n1: nop"),
            {{12, 0, "narrow"}, {20, 8, "wide"}, {32, 0, "narrow"}}, {}),
      Calls("negative_relay", "sub x3,x0,#4\nb narrow", {{4, -4, "narrow"}},
            {{0, 32, true, false}}, -4),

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
      // A closed private callee may replace X0 but not the caller's spill.
      frame("alias_call", "str x0,[sp,#32]\nbl increment\nadd x10,sp,#24\nldr x3,[x10,#8]", 7),
      Calls("spill_between_readers",
            "str x30,[sp,#-32]!\nstr x0,[sp,#16]\nmov x3,x0\nbl narrow\n"
            "ldr x3,[sp,#16]\nadd x3,x3,#8\nbl wide\nldr x30,[sp],#32\nret",
            {{12, 0, "narrow"}, {24, 8, "wide"}}, pair),

      // Different stores may carry the same entry value. A predecessor
      // without a store must contribute its incoming slot, even if unknown.
      frame("slot_same", "cbz x2,1f\nstr x0,[sp,#32]\nb 2f\n"
                         "1: mov x9,x0\nstr x9,[sp,#32]\n2: ldr x3,[sp,#32]", 9),
      frame("slot_changed", "cbz x2,1f\nstr x0,[sp,#32]\nb 2f\n"
                            "1: str x4,[sp,#32]\n2: ldr x3,[sp,#32]", 0),
      frame("slot_missing", "cbz x2,1f\nstr x0,[sp,#32]\n1: ldr x3,[sp,#32]", 0),
      frame("slot_disjoint", "str x0,[sp,#32]\ncbz x2,1f\nstr w1,[sp,#28]\n"
                             "1: ldr x3,[sp,#32]", 7),
      frame("slot_partial", "str x0,[sp,#32]\ncbz x2,1f\nstr w1,[sp,#36]\n"
                            "1: ldr x3,[sp,#32]", 0),
      frame("slot_repaired", "str x0,[sp,#32]\ncbz x2,1f\nstr w1,[sp,#36]\n"
                             "str x0,[sp,#32]\n1: ldr x3,[sp,#32]", 8),
      frame("slot_call", "str x0,[sp,#32]\ncbz x2,1f\nbl increment\n1: ldr x3,[sp,#32]", 7),
      frame("slot_private_frame", "str x0,[sp,#32]\ncbz x2,1f\nbl framed_increment\n"
                                  "1: ldr x3,[sp,#32]", 7),
      // Unlike a private callee, this writer actually overwrites half the
      // pointer in its caller's frame on one path through the join.
      frame("slot_call_writer", "str x0,[sp,#32]\ncbz x2,1f\nadd x3,sp,#36\nbl writer\n"
                                "1: ldr x3,[sp,#32]", 0),
      frame("slot_call_partial", "str x0,[sp,#32]\ncbz x2,1f\nstr w1,[sp,#32]\nbl increment\n"
                                 "1: ldr x3,[sp,#32]", 0),
      // Retire only the inner allocation, keeping the saved FP and LR alive.
      frame("slot_epoch", "sub sp,sp,#16\nstr x0,[sp,#8]\ncbz x2,1f\nadd sp,sp,#16\n"
                          "sub sp,sp,#16\n1: ldr x3,[sp,#8]\nadd sp,sp,#16", 0),
      unbalanced,
      unknown_store,
      unknown_before_call,

      // X29 is defined before the split and used both inside an arm and
      // at the join. X10 can instead have two equivalent reaching definitions.
      frame("fp_store", "add x29,sp,#16\ncbz x2,1f\nstr x0,[x29,#16]\nb 2f\n"
                        "1: str x0,[sp,#32]\n2: ldr x3,[sp,#32]", 9),
      frame("fp_reload", "add x29,sp,#16\nstr x0,[sp,#32]\ncbz x2,1f\n"
                         "str w1,[x29,#12]\n1: ldr x3,[x29,#16]", 8),
      frame("fp_overlap", "add x29,sp,#16\nstr x0,[sp,#32]\ncbz x2,1f\n"
                          "str w1,[x29,#20]\n1: ldr x3,[x29,#16]", 0),
      // The kept copy names the entry Phi even after the physical frame
      // register is reassigned. A narrow copy cannot carry that identity.
      frame("fp_copy", "add x29,sp,#16\nstr x0,[sp,#32]\ncbz x2,1f\nnop\n"
                       "1: mov x10,x29\nmov x11,x10\nadd x29,sp,#8\nldr x3,[x11,#16]", 11),
      frame("fp_narrow", "add x29,sp,#16\nstr x0,[sp,#32]\ncbz x2,1f\n"
                         "nop\n1: mov w10,w29\nldr x3,[x10,#16]", 0),
      frame("fp_copied_epoch", "add x29,sp,#16\nstr x0,[sp,#32]\ncbz x2,1f\n"
                              "nop\n1: mov x10,x29\nsub sp,sp,#16\nstr x0,[sp,#32]\n"
                              "ldr x3,[x10,#16]\nadd sp,sp,#16", 0),
      frame("slot_alias_phi", "str x0,[sp,#32]\ncbz x2,1f\nadd x10,sp,#24\nb 2f\n"
                              "1: add x10,sp,#24\n2: ldr x3,[x10,#8]", 9),
      frame("slot_alias_conflict", "str x4,[sp,#24]\nstr x0,[sp,#32]\ncbz x2,1f\n"
                                   "add x10,sp,#24\nb 2f\n1: add x10,sp,#16\n"
                                   "2: ldr x3,[x10,#8]", 0),

      member_join("member_same", "add x10,x0,#8\nstr x10,[sp,#32]", true),
      member_join("member_origin", "add x10,x4,#8\nstr x10,[sp,#32]", false),
      member_join("member_narrow", "add x10,x0,#8\nstr w10,[sp,#32]", false),
      member_join("member_slot", "add x10,x0,#8\nstr x10,[sp,#24]", false),

      // An unwritten backedge and a reload stored back to its own slot
      // both require closing a cycle, not accepting the first predecessor.
      frame("slot_loop", "add x10,sp,#24\nstr x0,[x10,#8]\n1: sub x2,x2,#1\n"
                         "cbnz x2,1b\nldr x3,[sp,#32]", 8),
      frame("slot_loop_reload", "add x29,sp,#16\nstr x0,[sp,#32]\n1: ldr x3,[x29,#16]\n"
                                "str x3,[sp,#32]\nsub x2,x2,#1\ncbnz x2,1b", 9),
      // X3 agrees with its preheader value on the first iteration. Only
      // revisiting the slot reveals that the next load can produce X4.
      frame("slot_loop_changed", "str x0,[sp,#32]\nmov x3,x0\n1: ldr x3,[sp,#32]\n"
                                 "str x4,[sp,#32]\ncmp x3,x0\nb.eq 1b", 0),
      frame("slot_loop_partial", "str x0,[sp,#32]\n1: ldr x3,[sp,#32]\n"
                                 "str w1,[sp,#32]\nsub x2,x2,#1\ncbnz x2,1b", 0),
      {"increment", "add x0,x0,#1\nret", {}, {}, {}, 0},
      {"framed_increment", "str x30,[sp,#-16]!\nadd x0,x0,#1\nldr x30,[sp],#16\nret",
       {}, {}, {}, 0},

      // Post-indexing defines the call operand only on successful completion.
      {"post_index", "ldr w8,[x3],#8\nb wide", pair, {{3, 32, 0, 1, 0}}, {"wide"}, 1, 3, 0, {},
       artifact::AddressArgument{4, 3, 3, 8, {}, true, false, false}},
      {"post_overwrite", "ldr w8,[x3],#8\nmov x3,#32\nb wide",
       {{0, 32, true, false}}, {}, {}, 0, 3},
      {"post_phi", "ldr w8,[x3],#8\ncbz x1,1f\nadd x3,x3,#8\n1: b wide",
       {{0, 32, true, false}}, {}, {}, 0, 3},
      {"wide", "ldr x0,[x3]\nret", {{0, 64, true, false}}, {}, {}, 0, 3},
      {"signed_half", "ldrsh x0,[x3]\nret", {{0, 16, true, false, {.sign_to_64 = true}}}, {}, {}, 0, 3},
      {"unsigned_half", "ldrh w0,[x3]\nret", {{0, 16, true, false, {.zero_to_32 = true}}}, {}, {}, 0, 3},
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
  // Only the reaching operand of ADD differs. The store precedes the
  // transfer and there is no live stack save for it to alias.
  out << R"(
.type byte_increment,%function
byte_increment:
  ldrb w8,[x3]
  add w8,w8,#1
  strb w8,[x3]
  b byte_signed
.size byte_increment,.-byte_increment
.type byte_replace,%function
byte_replace:
  ldrb w8,[x3]
  add w8,w1,#1
  strb w8,[x3]
  b byte_signed
.size byte_replace,.-byte_replace
.type byte_advance,%function
byte_advance:
  ldrb w8,[x3,#8]
  add w8,w8,#1
  strb w8,[x3,#8]
  add x3,x3,#8
  b byte_signed
.size byte_advance,.-byte_advance
.type byte_prior,%function
byte_prior:
  ldurb w8,[x3,#-8]
  add w8,w8,#1
  sturb w8,[x3,#-8]
  sub x3,x3,#8
  b byte_signed
.size byte_prior,.-byte_prior
.type byte_signed,%function
byte_signed:
  ldrsb x0,[x3]
  ret
.size byte_signed,.-byte_signed
)";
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
  const string load = test.argument
      ? (big ? "record3.field_0.load_be(s)" : "record3.field_0.load_le(s)")
      : (big ? "s.load_be<32>" : "s.load_le<32>");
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

void CheckMemberJoin(const Example& test, const artifact::Source& source, const Slots& slots,
                     bool big) {
  string text = source.text;
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
  if (!test.argument) {
    Require(text.find("member_8_address") == string::npos,
            test.symbol + ": named an unproved branch or reload\n" + source.text);
    return;
  }
  const string load = big ? "s.load_be<64>" : "s.load_le<64>";
  const string store = big ? "s.store_be<64>" : "s.store_le<64>";
  const auto& frame = source.frame_slots;
  Require(frame.size() == 1 && frame.front().offset == -16 && frame.front().bits == 64 &&
              frame.front().loads == 1 && frame.front().stores == 2,
          "joined pointer lost its physical slot");
  const auto reload = text.find("constu64member_8_address9=" + load + "(stack_16_address,");
  Require(reload != string::npos && text.find(load) == text.rfind(load),
          "expected a single physical member reload\n" + source.text);
  // Either arm may come first in the structured layout.
  auto arm = [&](const string& name, const string& reg) {
    const auto definition = text.find("constu64" + name + "=address0+8ull;");
    const auto publish = text.find(reg + "=" + name + ";");
    const auto save = text.find(store + "(stack_16_address," + name + ",");
    Require(definition < publish && publish < save && save < reload,
            "missing reaching store of " + name + "\n" + source.text);
  };
  arm("member_8_address4", "s.x9");
  arm("member_8_address7", "s.x10");
  const auto publish = text.find("s.x3=member_8_address9;");
  const auto link = text.find("s.x30=", reload);
  const auto call = text.find("read_" + std::to_string(slots.at("wide")) + "(s,member_8_address9)");
  Require(reload < publish && publish < link && link < call && call != string::npos,
          "call bypassed the joined reload or link publication\n" + source.text);
}

void Check(const Example& test, const artifact::Source& source, const Slots& slots, bool big) {
  const auto& name = test.symbol;
  if (test.register_use) {
    const auto& use = *test.register_use;
    string text = source.text;
    std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
    const string helper = (use.reader ? "read_" : "effect_") + std::to_string(slots.at(use.target));
    const auto invoke = text.find(helper + "(s,");
    const auto link = text.find("s.x30=");
    // A touched arm may pin the entire X19 Phi web to architectural
    // storage. The bypass still has to publish its value before the split.
    const bool pinned = use.conditional && use.touches_x19;
    const auto first = text.find("s.x19=");
    const auto second = text.find("s.x20=value4;");
    const bool named = text.find("constu64value3=") < first && text.find("s.x19=value3;") == first;
    Require((pinned || named) && first < link &&
                text.find("constu64value4=") < second && second < link &&
                link < invoke && invoke != string::npos,
            name + ": missing pre-call register publication\n" + source.text);
    const auto sum = text.find(use.touches_x19 ? "s.x19+value4" : "value3+value4", invoke);
    const auto restore = text.find(big ? "s.load_be<64>(" : "s.load_le<64>(", invoke);
    Require(sum < restore && restore != string::npos,
            name + ": wrong reaching definitions after call\n" + source.text);
  }
  const bool forwarded = name == "outer" || name == "relay" || test.calls_only;
  const bool combined = !test.targets.empty() && !forwarded;
  Require(source.address_arguments.size() == test.arguments, name + ": missing argument proof");
  if (!test.expected_arguments.empty())
    Require(source.address_arguments == test.expected_arguments, name + ": changed call coordinates");
  if (test.calls_only)
    Require(!source.addresses.Registers(), name + ": remote access attributed locally");
  if (test.argument)
    Require(source.address_arguments.at(0) == *test.argument, name + ": wrong argument expression");
  if (name.starts_with("post_")) CheckPostIndex(test, source, slots, big);
  if (name.starts_with("member_")) CheckMemberJoin(test, source, slots, big);
  if (name == "sibling_copies" || name == "mutable_copy") {
    Require(source.stateful.result_bits == 64 && source.stateful.inputs == 5 &&
                source.stateful.wide_inputs == 5 && !source.stateful_references,
            name + ": expected read-only X0 and X2 inputs");
    const auto& text = source.text;
    const auto link = text.find("s.x30 = ");
    const string helper = "effect_" + std::to_string(slots.at("framed_increment")) + "(s, ";
    const auto call = text.find(helper);
    Require(link < call && call != string::npos, name + ": missing effect call\n" + text);
    auto before_call = [&](const string& statement) {
      const auto pos = text.find(statement);
      Require(pos < link && pos == text.rfind(statement), name + ": expected once before call: " +
              statement + "\n" + text);
      return pos;
    };
    if (name == "sibling_copies") {
      const auto first = before_call("s.x8 = input0;");
      const auto second = before_call("s.x10 = input0;");
      Require(first < before_call("s.x9 = input0;") && second < before_call("s.x11 = input0;") &&
                  text.find("input0 + 1ull") < link && text.find("input0 + 2ull") < link,
              name + ": crossed sibling scope or lost a copy\n" + text);
      for (auto id : {3, 4, 7, 8})
        Require(text.find("value" + std::to_string(id)) == string::npos,
                name + ": redundant branch-local snapshot\n" + text);
    } else {
      const auto snapshot = before_call("const u64 value5 = value2;");
      const auto publish = before_call("s.x9 = value5;");
      const auto init = before_call("u64 value2 = input0;");
      const auto change = before_call("value2 = value2 + 1ull;");
      Require(init < change && change < snapshot && snapshot < publish &&
                  text.find("const u64 value2") == string::npos && text.find("u64 value2;") == string::npos &&
                  publish < before_call("s.x0 = value5;") &&
                  text.find(helper + "value5);") == call && text.find("value6") == string::npos,
              name + ": mutable Phi escaped as the call snapshot\n" + text);
    }
  }
  if (name == "split_anchors") {
    Require(source.stateful.result_bits == 64 && source.stateful.inputs == 1 &&
                source.stateful.wide_inputs == 1 && !source.stateful_references &&
                source.stateful_roles.addresses == 1,
            name + ": expected a read-only address parameter");
    const auto publish = source.text.find("s.x19 = address0;");
    const auto argument = source.text.find("s.x3 = address0;");
    const auto first = source.text.find("read_" + std::to_string(slots.at("narrow")) + "(s, address0)");
    const auto address = source.text.find("address0 + 8ull", first);
    const auto second = source.text.find("read_" + std::to_string(slots.at("wide")) + "(s,");
    Require(publish == source.text.rfind("s.x19 = address0;") &&
                argument == source.text.rfind("s.x3 = address0;") &&
                source.text.find("value2") == string::npos && source.text.find("value3") == string::npos &&
                publish < argument && argument < first && first < address &&
                address < second && second != string::npos,
            name + ": second address lost its preserved base\n" + source.text);
  }
  if (name == "spill_between_readers") {
    const auto first = source.text.find("read_" + std::to_string(slots.at("narrow")) + "(s,");
    const auto reload = source.text.find(big ? "s.load_be<64>(" : "s.load_le<64>(");
    const auto second = source.text.find("read_" + std::to_string(slots.at("wide")) + "(s,");
    Require(first < reload && reload < second && second != string::npos,
            name + ": lost physical reload between readers\n" + source.text);
  }
  if (test.check_reload) {
    const auto load = source.text.find(big ? "s.load_be<64>" : "s.load_le<64>");
    const auto call = source.text.find("read_" + std::to_string(slots.at("wide")) + "(s,");
    Require(load < call && call != string::npos, name + ": missing reload before call\n" + source.text);
  }
  Require(source.address_steps.size() == test.targets.size(), name + ": incorrect step count");
  for (std::size_t i = 0; i < test.targets.size(); ++i) {
    const auto& step = source.address_steps[i];
    Require(step.argument_index == (name == "independent" ? 1 : i) &&
                step.target == slots.at(test.targets[i]) &&
                source.address_arguments.at(step.argument_index).base == test.base,
            name + ": wrong argument or target");
  }
  if ((test.arguments && !forwarded) || name.starts_with("post_") ||
      test.check_reload) {
    const unsigned reads = (1u << test.base) | (name == "independent" ? 1u : 0u);
    const unsigned writes = name == "local_update" || name == "promoted_update" ||
                            name == "translated_update" || name == "revoked_half" ? 1u : 0u;
    Require(source.addresses.reads == reads && source.addresses.writes == writes,
            name + ": local access lost or remote store attributed locally");
  }
  Require(source.address_fields.size() == test.local.size(), name + ": wrong local field count");
  // A promoted field already belongs to a record. A revoked layout or a
  // store performed only by the callee cannot justify a local scalar view.
  if (name == "local_update" || name == "promoted_update" || name == "translated_update" ||
      name == "revoked_half" || name == "same_range" || name == "same_signed_half" ||
      name == "mixed_half" || name == "mixed_runs")
    Require(!source.scalar_fields && source.text.find(" field0{") == string::npos,
            name + ": invented a standalone field\n" + source.text);
  if (name == "same_anchor_calls" || name == "branch_separate") {
    const auto reader = "read_" + std::to_string(slots.at("narrow")) + "(";
    const auto prototype = reader + "RegisterState&";
    const auto call = reader + "s,";
    const auto& text = source.text;
    Require(text.find(prototype) == text.rfind(prototype) &&
                text.find(prototype) < text.find(call) && text.find(call) < text.rfind(call) &&
                text.rfind(call) != string::npos,
            name + ": expected one declaration dominating two separate calls\n" + text);
  }
  if (name == "prior_half" || name == "prior_split_half") {
    const bool direct = name == "prior_half";
    Require(source.scalar_fields == 1 &&
                source.text.find("GuestField<16> field0{address0 - 8ull};") != string::npos &&
                (source.text.find("= field0.address;") != string::npos) == direct &&
                (direct || source.text.find("FieldBase<-10, 2, 16>") != string::npos),
            name + ": incorrect field before the input pointer\n" + source.text);
  }
  if (name == "local_unsigned_half" || name == "copied_half") {
    const auto& text = source.text;
    Require(text.find("= field0.address;") != string::npos &&
                text.find("address0 + 8ull") == text.rfind("address0 + 8ull"),
            name + ": computed the field address again\n" + text);
  } else if (name == "split_half") {
    Require(source.text.find("FieldBase<6, 2, 16>") != string::npos &&
                source.text.find("field0.address") == string::npos,
            name + ": substituted the callee's final address for its input\n" + source.text);
  }
  if (name == "local_signed_half" || name == "local_unsigned_half") {
    const bool sign = name == "local_signed_half";
    const string order = big ? "be" : "le";
    const string address = sign ? "address0" : "address0 + 8ull";
    const string read = sign ? "field0.load_signed_" + order + "<64>(s)"
                             : "field0.load_" + order + "(s)";
    Require(source.scalar_fields == 1 && source.field_extensions.empty() &&
                source.field_updates.empty() &&
                source.text.find("GuestField<16> field0{" + address + "};") != string::npos &&
                source.text.find(read) != string::npos && source.text.find(read) == source.text.rfind(read),
            name + ": lost local extension or repeated a remote read\n" + source.text);
  } else if (name == "promoted_update" || name == "translated_update") {
    Require(source.field_extensions.size() == 1 && source.field_extensions[0].offset == 0 &&
                source.field_extensions[0].bits == 16 && source.field_extensions[0].result_bits == 32 &&
                !source.field_extensions[0].sign && source.field_updates.size() == 1 &&
                source.field_updates[0].load_offset == 0 && source.field_updates[0].store_offset == 8,
            name + ": changed the local extension or update after composition");
  } else if (name == "mixed_half" || name == "mixed_runs" || name == "revoked_half" ||
             name == "same_range") {
    Require(source.field_extensions.empty() && source.field_updates.empty(),
            name + ": invented a local site or retained a revoked field");
  }
  for (std::size_t i = 0; i < test.local.size(); ++i) {
    const auto& field = source.address_fields[i];
    const auto& expected = test.local[i];
    Require(field.base == expected.base && field.bits == expected.bits &&
                field.displacement == expected.displacement && field.index == expected.index &&
                field.loads == expected.loads && field.stores == expected.stores,
            name + ": local field includes nonlocal evidence");
    const auto access = "record" + std::to_string(field.base) + ".field_" +
                        std::to_string(field.displacement);
    const auto offset = std::to_string(expected.displacement);
    const string initializer = !expected.index.width ? "" :
        expected.displacement ? "{address + " + offset + "ull}" : "{address}";
    const auto width = "abcd::native::GuestField<" + std::to_string(expected.bits) + "> field_" +
                       offset + initializer + ";";
    Require(source.text.find(width) != string::npos, name + ": wrong local field " + access);
    if (expected.loads)
      Require(source.text.find(access + (big ? ".load_be(s)" : ".load_le(s)")) != string::npos,
              name + ": missing local read " + access);
    if (expected.stores)
      Require(source.text.find(access + (big ? ".store_be(s, " : ".store_le(s, ")) != string::npos,
              name + ": missing local store " + access);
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

std::vector<string> ByteUses(const artifact::Backend& backend, const Slots& slots, bool big) {
  const auto target = slots.at("byte_signed");
  std::vector<string> definitions;
  for (const string name : {"byte_increment", "byte_replace", "byte_signed"}) {
    auto recovered = backend.Recover(slots.at(name));
    if (const auto* error = std::get_if<artifact::Failure>(&recovered))
      throw std::runtime_error(name + ": " + string(error->reason));
    auto& source = std::get<artifact::Source>(recovered);
    const bool caller = name != "byte_signed";
    const Members expected{{0, 8, true, caller,
        {.sign_to_64 = true, .zero_to_32 = caller, .update = name == "byte_increment"}}};
    Require(source.parameter_layouts.size() == 1, name + ": expected one byte layout");
    const auto& layout = source.parameter_layouts.front();
    Require(layout.base == 3 && !layout.displacement && layout.index == artifact::AddressIndex{} &&
                layout.through_call == caller && layout.combined == caller &&
                layout.members && *layout.members == expected,
            name + ": wrong byte interpretation or update dependency");
    Require(source.addresses.reads == 8 && source.addresses.writes == (caller ? 8u : 0u) &&
                !source.addresses.indexed && source.address_fields.empty() &&
                source.field_extensions.empty() && source.field_updates.empty() &&
                source.scalar_fields == (caller ? 8u : 0u),
            name + ": changed local access roles or invented a physical field");
    const auto& text = source.text;
    if (caller) {
      const string order = big ? "be" : "le";
      const string declaration = "const abcd::native::GuestField<8> field3{address3};";
      const auto field = text.find(declaration);
      const auto load = text.find("field3.load_" + order + "(s)");
      const auto store = text.find("field3.store_" + order + "(s, ");
      const auto invoke = text.find("read_" + std::to_string(target) + "(s, ");
      Require(text.find("#include \"abcd/native/guest_field.h\"") < field &&
                  field == text.rfind(declaration) && field < load && load < store &&
                  store < invoke && invoke != string::npos && text.find("field3.load_signed_") == string::npos,
              name + ": expected an unsigned read and store before the signed reader\n" + text);
      Require(source.address_arguments == std::vector<artifact::AddressArgument>{
                  {12, 3, 3, 0, {}, true, false, false}} &&
                  source.address_steps == std::vector<artifact::AddressStep>{{0, target}} &&
                  source.forwarded_addresses.reads == 8 && !source.forwarded_addresses.writes,
              name + ": expected the same read-only tail argument");
    } else {
      Require(text.find("GuestField<") == string::npos, name + ": read-only leaf gained a field");
    }
    definitions.push_back(std::move(source.text));
  }
  for (const string name : {"byte_advance", "byte_prior"}) {
    auto recovered = backend.Recover(slots.at(name));
    if (const auto* error = std::get_if<artifact::Failure>(&recovered))
      throw std::runtime_error(name + ": " + string(error->reason));
    auto& text = std::get<artifact::Source>(recovered).text;
    Require(text.find("= field3.address;") != string::npos, "missing forwarded byte field\n" + text);
    definitions.push_back(std::move(text));
  }
  return definitions;
}

// Compile the actual recovered definitions together. The callback state
// distinguishes the first unsigned read from the signed read after the store.
void ExecuteByteUses(const Slots& slots, const std::vector<string>& definitions, bool big,
                     const string& include) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("byte_uses.cc");
  const auto order = big ? "be" : "le";
  out << R"(
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState {
  u64 x0 = 91, x1 = 0x10000007full, x3 = 0x1234, x8 = 99, x30 = 42;
  unsigned byte, fault, expected_sum, count = 0;
  u64 initial_base = 0x1234;
  void access(u64 address, bool store, bool stack, bool tagged) {
    ++count;
    if (address != 0x1234 || stack || !tagged || count > 3 || store != (count == 2) ||
        x3 != (count == 3 ? 0x1234 : initial_base) ||
        x0 != 91 || x30 != 42 || x8 != (count == 1 ? 99 : expected_sum)) throw 9u;
    if (fault == count) throw count;
  }
  template<unsigned Bits> u64 load_)" << order << R"((u64 address, bool stack, bool tagged) {
    static_assert(Bits == 8);
    access(address, false, stack, tagged);
    return byte;
  }
  template<unsigned Bits> void store_)" << order << R"((u64 address, u64 value, bool stack, bool tagged) {
    static_assert(Bits == 8);
    access(address, true, stack, tagged);
    byte = value & 255;
  }
};
)";
  for (const auto& definition : definitions) out << definition << '\n';
  out << R"(
bool check(void (*run)(RegisterState&), bool update, int offset = 0) {
  for (unsigned initial = 0; initial < 256; ++initial) {
    for (unsigned fault = 0; fault <= 3; ++fault) {
      RegisterState s;
      s.initial_base = s.x3 = 0x1234 - offset;
      const unsigned sum = update ? initial + 1 : 128;
      s.byte = initial;
      s.fault = fault;
      s.expected_sum = sum;
      unsigned caught = 0;
      try { run(s); } catch (unsigned site) { caught = site; }
      const unsigned stored = sum & 255;
      const u64 result = stored < 128 ? stored : u64(stored) - 256;
      if (caught != fault || s.count != (fault ? fault : 3) ||
          s.byte != (fault == 1 || fault == 2 ? initial : stored) ||
          s.x8 != (fault == 1 ? 99 : sum) || s.x0 != (fault ? 91 : result) ||
          s.x1 != 0x10000007full || s.x3 != (fault == 1 || fault == 2 ? s.initial_base : 0x1234) ||
          s.x30 != 42) return false;
    }
  }
  return true;
}
int main() {
  return !check(function_)" << slots.at("byte_increment") << ", true) || !check(function_"
      << slots.at("byte_replace") << ", false) || !check(function_"
      << slots.at("byte_advance") << ", true, 8) || !check(function_"
      << slots.at("byte_prior") << ", true, -8);\n}\n";
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "-std=c++20", "-I", include,
                           "-c", "byte_uses.cc", "-o", "byte_uses.o"});
  cli_fixture::RunChecked({"clang", "--driver-mode=g++", "byte_uses.o", "-o", "byte_uses"});
  cli_fixture::RunChecked({"./byte_uses"});
}

void Inspect(const string& image, const std::vector<Example>& examples, bool big, bool concurrent,
             const string& include) {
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
        if (test.inconsistent_stack_at) {
          const auto* error = std::get_if<artifact::Failure>(&result);
          Require(error && error->stage == artifact::Stage::kCallingConvention &&
                      error->reason == "inconsistent_stack_join" &&
                      error->offset == *test.inconsistent_stack_at,
                  test.symbol + ": expected ABI rejection at the stack join");
          continue;
        }
        if (const auto* error = std::get_if<artifact::Failure>(&result))
          throw std::runtime_error(test.symbol + ": " + string(error->reason));
        const auto& source = std::get<artifact::Source>(result);
        Check(test, source, slots, big);
        if (test.symbol == "outer") outer = source.parameter_layouts.front().members;
        if (test.symbol == "relay")
          Require(outer == source.parameter_layouts.front().members, "copied forwarded members");
        texts.push_back(source.text);
      }
      return std::pair{std::move(texts), ByteUses(backend, slots, big)};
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
      ExecuteByteUses(slots, cold.second, big, include);
    }
    return 0;
  });
  if (const auto* error = std::get_if<artifact::Failure>(&status))
    throw std::runtime_error("ELF rejected: " + string(error->reason));
  Require(std::get<int>(status) == 0, "ELF visit failed");
}
}  // namespace

int main(int argc, char** argv) try {
  for (const auto* tool : {"ccache", "clang", "aarch64-linux-gnu-ld"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  Require(argc == 2, "expected include directory");
  const string include = argv[1];
  cli_fixture::Workspace workspace;
  const auto examples = Examples();
  for (bool big : {false, true}) {
    const auto image = Assemble(examples, big);
    Inspect(image, examples, big, false, include);
    Inspect(image, examples, big, true, include);
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

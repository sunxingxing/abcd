// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <barrier>
#include <cstdint>
#include <fstream>
#include <future>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "abcd/artifact/argument_types.h"
#include "abcd/artifact/frontend.h"
#include "cli_fixture.h"

namespace {
namespace artifact = abcd::artifact;
using cli_fixture::Require;
using std::string;

using Members = artifact::AddressMembers;
using Layouts = std::vector<artifact::ParameterLayout>;

struct FieldEvidence {
  struct Extension {
    std::size_t offset;
    unsigned bits, result_bits;
    bool sign;
  };
  std::vector<artifact::AddressField> fields;
  std::vector<Extension> extensions;
  std::vector<std::pair<std::size_t, std::size_t>> updates;
};

struct Example {
  string symbol, body;
  Layouts expected;
  std::vector<artifact::AddressArgument> arguments{};
  std::shared_ptr<const Members> elements{};
  std::uint64_t stride = 16;
  std::int64_t displacement = 0;
  std::shared_ptr<const Members> prefix{};
  bool forward_word_indices = false;
  artifact::AddressField local{};
  FieldEvidence evidence{};
  std::optional<std::size_t> rejected_call{};
  artifact::Stage rejection_stage = artifact::Stage::kControl;
};

string Ordinary(const string& prepare, const string& callee) {
  return "str x30,[sp,#-16]!\n" + prepare + "\nbl " + callee + "\nldr x30,[sp],#16\nret";
}

// Keep the entry pointer in a preserved register across the first BL.
string TwoReads(const string& first, const string& second) {
  return "stp x19,x30,[sp,#-16]!\nmov x19,x1\n" + first + "\nbl read_word\n" +
         second + "\nbl read_wide\nldp x19,x30,[sp],#16\nret";
}

// Keep every call on one straight path. The pointee fields are disjoint
// or identical even when the enclosing windows cross.
string ForestCalls(std::initializer_list<std::pair<unsigned, string>> calls) {
  string body = "stp x19,x30,[sp,#-16]!\nmov x19,x1\n";
  for (const auto& [offset, target] : calls)
    body += "add x3,x19,#" + std::to_string(offset) + "\nbl " + target + "\n";
  return body + "ldp x19,x30,[sp],#16\nret";
}

std::shared_ptr<const Members> Words(std::initializer_list<unsigned> offsets) {
  Members members;
  for (auto offset : offsets) members.push_back({offset, 32, true, false});
  return std::make_shared<const Members>(std::move(members));
}

void AddFieldCases(std::vector<Example>& examples) {
  // All coordinates below are independent of instruction order. The two
  // evidence streams, in contrast, use byte offsets into the function.
  auto add = [&](string name, string body, FieldEvidence evidence,
                 std::initializer_list<artifact::MemberUses> uses) {
    Example example{std::move(name), std::move(body) + "\nret", {}};
    if (uses.size()) {
      Require(uses.size() == evidence.fields.size(), "missing expected member uses");
      auto use = uses.begin();
      Members members;
      for (const auto& field : evidence.fields)
        members.push_back({field.displacement, field.bits, field.loads != 0, field.stores != 0,
                           *use++});
      example.expected.push_back({3, 0, {}, std::make_shared<const Members>(std::move(members)), false});
    }
    example.evidence = std::move(evidence);
    examples.push_back(std::move(example));
  };
  constexpr artifact::MemberUses mixed{.sign_to_32 = true, .sign_to_64 = true, .zero_to_32 = true};
  constexpr artifact::MemberUses zero{.zero_to_32 = true};
  add("field_extensions",
      "ldrsw x8,[x3,#8]\nldrh w9,[x3,#2]\nldrb w10,[x3]\nldrsb x11,[x3]\n"
      "ldrsh w12,[x3,#2]\nldrsb w13,[x3]\nldrsh x0,[x3,#2]",
      {{{3, 8, 0, 3, 0}, {3, 16, 2, 3, 0}, {3, 32, 8, 1, 0}},
       {{0, 32, 64, true}, {4, 16, 32, false}, {8, 8, 32, false}, {12, 8, 64, true},
        {16, 16, 32, true}, {20, 8, 32, true}, {24, 16, 64, true}}, {}},
      {mixed, mixed, {.sign_to_64 = true}});
  add("field_same_width",
      "ldr x8,[x3,#8]\nadd x9,x8,#7\nstr x9,[x3,#8]\n"
      "ldr w10,[x3]\nsub w0,w1,w10\nstr w0,[x3]",
      {{{3, 32, 0, 1, 1}, {3, 64, 8, 1, 1}}, {}, {{0, 8}, {12, 20}}},
      {{.update = true}, {.update = true}});
  add("field_narrow_updates",
      "ldrsh x8,[x3,#2]\neor x9,x8,x1\nstrh w9,[x3,#2]\n"
      "ldrb w8,[x3]\nsub w8,w8,#1\nstrb w8,[x3]\n"
      "ldrb w8,[x3]\nadd w0,w8,w2\nstrb w0,[x3]",
      {{{3, 8, 0, 2, 2}, {3, 16, 2, 1, 1}},
       {{0, 16, 64, true}, {12, 8, 32, false}, {24, 8, 32, false}},
       {{0, 8}, {12, 20}, {24, 32}}},
      {{.zero_to_32 = true, .update = true}, {.sign_to_64 = true, .update = true}});

  // Preserve both field observations even when the low stored byte
  // cannot depend on the load, or a barrier separates the two sites.
  const FieldEvidence byte{{{3, 8, 0, 1, 1}, {3, 32, 8, 1, 0}}, {{0, 8, 32, false}}, {}};
  for (const auto& [name, transform] : std::initializer_list<std::pair<string, string>>{
           {"overwrite", "mov w8,#42"}, {"shift", "lsl w8,w8,#8"},
           {"cancel", "eor w8,w8,w8"}, {"subtract_self", "sub w8,w8,w8"},
           {"cancel_copy", "mov w9,w8\nsub w8,w9,w8"},
           {"other_block", "cbz x2,1f\nnop\n1: add w8,w8,#1"}}) {
    add("field_" + name, "ldrb w8,[x3]\n" + transform + "\nstrb w8,[x3]\nldr w0,[x3,#8]",
        byte, {zero, {}});
  }
  add("field_sibling",
      "ldrb w8,[x3]\nmov w9,w8\nldr w0,[x3,#8]\nadd w8,w0,w9\neor w8,w8,w1\nstrb w8,[x3]",
      {byte.fields, byte.extensions, {{0, 20}}}, {{.zero_to_32 = true, .update = true}, {}});
  add("field_other_address", "ldr w8,[x3]\nadd w0,w8,#1\nstr w0,[x3,#8]",
      {{{3, 32, 0, 1, 0}, {3, 32, 8, 0, 1}}, {}, {}}, {{}, {}});
  add("field_alias", "ldrb w8,[x3]\nadd w8,w8,#1\nstrb w2,[x4]\nstrb w8,[x3]\nldr w0,[x3,#8]",
      byte, {zero, {}});
  examples.back().expected.push_back({4, 0, {}, std::make_shared<const Members>(
      Members{{0, 8, false, true}}), false});
  // Restore the private frame before writing through an unknown pointer.
  // The base and data both survive the call, but its effects are a barrier.
  add("field_call",
      "stp x19,x20,[sp,#-32]!\nstr x30,[sp,#16]\nmov x19,x3\nldrb w20,[x19]\n"
      "add w20,w20,#1\nbl field_helper\nmov x9,x19\nmov w8,w20\n"
      "ldr x30,[sp,#16]\nldp x19,x20,[sp],#32\nstrb w8,[x9]\nldr w0,[x9,#8]",
      {byte.fields, {{12, 8, 32, false}}, {}}, {zero, {}});
  examples.push_back({"field_helper", "add x0,x0,#1\nret", {}});
  add("field_overlap",
      "ldrsh w8,[x3]\nadd w8,w8,#1\nstrh w8,[x3]\nldrb w9,[x3,#1]\n"
      "ldrh w10,[x3,#4]\nldr w0,[x3,#8]",
      {{{3, 16, 4, 1, 0}, {3, 32, 8, 1, 0}}, {{16, 16, 32, false}}, {}}, {});
}

void AddWriterCases(std::vector<Example>& examples) {
  const auto members = std::make_shared<const Members>(Members{
      {6, 16, true, true, {.sign_to_32 = true, .update = true}}, {8, 64, true, false}});
  const string body = "ldrsh w8,[x3,#6]\nadd w0,w8,#1\nstrh w0,[x3,#6]\nldr x9,[x3,#8]\nret";
  auto reject = [&](string name, string instructions, std::size_t offset,
                    artifact::Stage stage = artifact::Stage::kControl) {
    Example caller{std::move(name), std::move(instructions), {}};
    caller.rejected_call = offset;
    caller.rejection_stage = stage;
    examples.push_back(std::move(caller));
  };
  // Forward order discovers the entire chain through a forbidden BL.
  // Reverse order publishes the leaf and both wrappers before any BL.
  reject("call_writer_chain", Ordinary("mov x3,x1", "writer_outer"), 8);
  reject("call_writer_leaf", Ordinary("mov x3,x1", "writer_leaf"), 8);
  // The wrapper forwards a stateful write at [X3+6,X3+8). The local
  // destination [SP+14,SP+16) is disjoint from the saved link at [SP,SP+8).
  examples.push_back({"call_writer_frame", "str x30,[sp,#-32]!\nadd x3,sp,#8\nbl writer_middle\n"
                                           "ldr x30,[sp],#32\nret", {}});
  reject("call_writer_overlap", "str x30,[sp,#-32]!\nadd x3,sp,#1\nbl writer_middle\n"
                                "ldr x30,[sp],#32\nret", 8, artifact::Stage::kCallingConvention);
  reject("call_writer_escape", "str x30,[sp,#-32]!\nadd x3,sp,#25\nbl writer_middle\n"
                               "ldr x30,[sp],#32\nret", 8, artifact::Stage::kCallingConvention);
  reject("indirect_writer", "adr x10,writer_leaf\nbr x10", 4);
  examples.push_back({"writer_outer", "b writer_middle", {{3, 0, {}, members, true}}});
  examples.push_back({"writer_middle", "b writer_leaf", {{3, 0, {}, members, true}}});
  examples.push_back({"stack_outer", "b stack_middle", {{3, 0, {}, members, true}}});
  examples.push_back({"stack_middle", "str x1,[sp,#-16]!\nldr x1,[sp],#16\nb stack_leaf",
                      {{3, 0, {}, members, true}}});
  examples.push_back({"stack_leaf", "stp x1,x2,[sp,#-16]!\nldp x1,x2,[sp],#16\n" + body,
                      {{3, 0, {}, members, false}}});
  const auto incoming = std::make_shared<const Members>(Members{{0, 32, true, true, {.update = true}}});
  examples.push_back({"incoming_stack_tail", "b incoming_stack_writer", {{3, 0, {}, incoming, true}}});
  reject("incoming_stack_call", Ordinary("mov x3,x1", "incoming_stack_writer"), 8);
  reject("call_elements_read_write", Ordinary("mov x1,x3", "elements_read_write"), 8);
  const FieldEvidence evidence{{{3, 16, 6, 1, 1}, {3, 64, 8, 1, 0}},
                               {{0, 16, 32, true}}, {{0, 8}}};
  Example leaf{"writer_leaf", body, {{3, 0, {}, members, false}}};
  leaf.evidence = evidence;
  examples.push_back(std::move(leaf));

  // An otherwise identical leaf with an exception table still has local evidence.
  // A route without a landing pad does not authorize the tail proof.
  reject("tail_writer_table", "b writer_table", 0);
  Example protected_leaf{"writer_table",
      ".cfi_startproc\n.cfi_personality 0x1b,__gxx_personality_v0\n"
      ".cfi_lsda 0x1b,.Lwriter_table\n" + body + "\n.cfi_endproc\n"
      ".pushsection .gcc_except_table,\"a\",%progbits\n.Lwriter_table:\n"
      ".byte 255,255,1,4,0,16,0,0\n.popsection", {{3, 0, {}, members, false}}};
  protected_leaf.evidence = evidence;
  examples.push_back(std::move(protected_leaf));
  examples.push_back({"__gxx_personality_v0", "ret", {}});
  const auto pair = std::make_shared<const Members>(Members{
      {0, 32, true, true, {.update = true}}, {4, 32, false, true}});
  examples.push_back({"tail_writer_pair", "b writer_pair", {{3, 0, {}, pair, true}}});
  // The second word alone touches the saved link or escapes the frame.
  auto pair_call = [](unsigned offset, string target = "tail_writer_pair") {
    return "sub sp,sp,#32\nstr x30,[sp,#16]\nadd x3,sp,#" + std::to_string(offset) +
           "\nbl " + target + "\nldr x30,[sp,#16]\nadd sp,sp,#32\nret";
  };
  examples.push_back({"pair_before_link", pair_call(8), {}});
  examples.push_back({"pair_after_link", pair_call(24), {}});
  reject("pair_hits_link", pair_call(12), 12, artifact::Stage::kCallingConvention);
  reject("pair_crosses_end", pair_call(28), 12, artifact::Stage::kCallingConvention);
  reject("pair_external", Ordinary("mov x3,x1", "writer_pair"), 8);
  // The same entry pointer is written locally at +16 and by the tail at +0.
  // Keeping either mask alone would lose one of the two disjoint ranges.
  auto mixed_call = [](unsigned link, string target = "mixed_writer") {
    return "sub sp,sp,#32\nstr x30,[sp,#" + std::to_string(link) +
           "]\nmov x3,sp\nbl " + target + "\nldr x30,[sp,#" + std::to_string(link) +
           "]\nadd sp,sp,#32\nret";
  };
  // Both sites supply slot 3 to the same callee, with different origins.
  // The saved link can lie in the hole but never in either possible store.
  examples.push_back({"choice_gap", mixed_call(8, "choose_pair"), {}});
  reject("choice_first_hit", mixed_call(0, "choose_pair"), 12, artifact::Stage::kCallingConvention);
  reject("choice_second_hit", mixed_call(16, "choose_pair"), 12, artifact::Stage::kCallingConvention);
  reject("choice_unknown", mixed_call(8, "choose_index"), 12);
  examples.push_back({"raw_field", "ldrh w8,[x3,#6]\nadd w8,w8,#1\nstrh w8,[x3,#6]\nb raw_pair",
                      {{3, 0, {}, std::make_shared<const Members>(
                          Members{{6, 16, true, true, {.zero_to_32 = true, .update = true}}}), false}}});
  for (const string target : {"raw_pair", "raw_chain", "split_single"}) {
    examples.push_back({target + "_gap", mixed_call(8, target), {}});
    reject(target + "_first", mixed_call(0, target), 12, artifact::Stage::kCallingConvention);
    reject(target + "_second", mixed_call(16, target), 12, artifact::Stage::kCallingConvention);
    reject(target + "_external", Ordinary("mov x3,x1", target), 8);
  }
  examples.push_back({"optional_gap", mixed_call(8, "optional_pair"), {}});
  reject("optional_hit", mixed_call(0, "optional_pair"), 12, artifact::Stage::kCallingConvention);
  examples.push_back({"local_gap", mixed_call(8, "local_then_read"), {}});
  reject("local_hit", mixed_call(0, "local_then_read"), 12, artifact::Stage::kCallingConvention);
  examples.push_back({"mixed_gap", mixed_call(8), {}});
  reject("mixed_local_hit", mixed_call(16), 12, artifact::Stage::kCallingConvention);
  reject("mixed_tail_hit", mixed_call(0), 12, artifact::Stage::kCallingConvention);
  const auto mixed = std::make_shared<const Members>(Members{
      {0, 32, true, true, {.update = true}}, {4, 32, false, true}, {16, 64, false, true}});
  examples.push_back({"mixed_writer", "str x1,[x3,#16]\nb writer_pair",
                      {{3, 0, {}, mixed, true, true}}});
  examples.back().local = {3, 64, 16, 0, 1};
  examples.push_back({"tail_pair_update", "b pair_update", {}});
  examples.push_back({"pair_update_safe", pair_call(8, "tail_pair_update"), {}});
  reject("pair_update_hit", pair_call(12, "tail_pair_update"), 12, artifact::Stage::kCallingConvention);
  reject("pair_update_escape", pair_call(28, "tail_pair_update"), 12, artifact::Stage::kCallingConvention);
  reject("pair_update_external", Ordinary("mov x3,x1", "pair_update"), 8);
  examples.push_back({"tail_writer_release", "b writer_release", {}});
  reject("call_writer_release", Ordinary("mov x3,x1", "writer_release"), 8);
  const auto cursor = std::make_shared<const Members>(Members{{0, 32, true, true, {.update = true}}});
  examples.push_back({"tail_writer_writeback", "b writer_writeback", {{3, 0, {}, cursor, true}}});
  examples.push_back({"tail_writer_preindex", "b writer_preindex", {}});
  examples.push_back({"preindex_safe", pair_call(8, "tail_writer_preindex"), {}});
  reject("preindex_hit", pair_call(12, "tail_writer_preindex"), 12, artifact::Stage::kCallingConvention);
  reject("preindex_external", Ordinary("mov x3,x1", "writer_preindex"), 8);
  // The four-byte post-index store accesses the old address. Only the
  // updated cursor reaches the link in the first call and leaves it in the second.
  examples.push_back({"cursor_after", "sub sp,sp,#32\nstr x30,[sp,#8]\nadd x3,sp,#4\n"
                                      "bl tail_writer_writeback\nldr x30,[sp,#8]\nadd sp,sp,#32\nret", {}});
  reject("cursor_before", "sub sp,sp,#32\nstr x30,[sp,#8]\nadd x3,sp,#12\n"
                          "bl tail_writer_writeback\nldr x30,[sp,#8]\nadd sp,sp,#32\nret",
         12, artifact::Stage::kCallingConvention);
  // A second store through an unknown index must revoke the whole
  // footprint, even though the first store uses the same base register.
  reject("cursor_unknown", "sub sp,sp,#32\nstr x30,[sp,#8]\nmov x3,sp\n"
                           "bl cursor_index\nldr x30,[sp,#8]\nadd sp,sp,#32\nret", 12);
}

std::vector<Example> Examples() {
  const auto record = std::make_shared<const Members>(
      Members{{0, 64, true, false}, {8, 16, true, false, {.zero_to_32 = true}}});
  const auto byte = std::make_shared<const Members>(
      Members{{5, 8, true, false, {.sign_to_64 = true}}});
  const auto half = std::make_shared<const Members>(
      Members{{6, 16, false, true}});
  const auto updated = std::make_shared<const Members>(
      Members{{2, 16, true, true, {.zero_to_32 = true}}, {8, 32, true, false}});
  const auto relative = std::make_shared<const Members>(
      Members{{0, 32, true, false}, {8, 64, true, false}});
  const auto merged = std::make_shared<const Members>(
      Members{{0, 32, true, false}, {4, 32, true, false}, {8, 64, true, false}});
  const auto normalized = std::make_shared<const Members>(
      Members{{8, 32, true, false}, {24, 64, true, false}});
  const auto word_gap = std::make_shared<const Members>(
      Members{{16, 32, true, false}, {20, 32, true, false}, {24, 64, true, false}});
  const auto half_gap = std::make_shared<const Members>(
      Members{{16, 32, true, false}, {22, 16, true, false, {.zero_to_32 = true}},
              {24, 64, true, false}});
  const auto windows = std::make_shared<const Members>(
      Members{{16, 32, true, false}, {20, 32, true, false}, {24, 64, true, false},
              {48, 32, true, false}, {56, 64, true, false}});
  const auto word = std::make_shared<const Members>(Members{{0, 32, true, false}});
  const artifact::AddressIndex scaled{2, 32, false, 16};
  const artifact::AddressIndex forward{2, 64, false, 16};
  const artifact::AddressIndex other{4, 64, false, 16};
  const artifact::AddressIndex backward{4, 64, false, std::uint64_t{0} - 16};
  const artifact::AddressIndex signed_word{4, 32, true, 16};
  const artifact::AddressIndex unsigned_word{4, 32, false, 16};
  auto argument = [](std::size_t site, artifact::AddressIndex index,
                     std::int64_t offset = 0, bool write = false) {
    return artifact::AddressArgument{site, 3, 1, offset, index, !write, write, false};
  };
  // Preserve X1 and the second subscript across a real call boundary.
  auto sequence = [](const string& body) {
    return "stp x19,x20,[sp,#-32]!\nstr x30,[sp,#16]\nmov x19,x1\nmov x20,x4\n" +
           body + "\nldr x30,[sp,#16]\nldp x19,x20,[sp],#32\nret";
  };
  // The indexed bit describes the callee. The actual pointer passed here
  // is an unchanged entry value, with no concrete subscript of its own.
  auto inherited = [](std::size_t site, unsigned base = 1, unsigned slot = 1) {
    return artifact::AddressArgument{site, slot, base, 0, {}, true, false, true};
  };
  auto shifted = [](std::size_t site, unsigned base, unsigned slot, std::int64_t offset) {
    return artifact::AddressArgument{site, slot, base, offset, {}, true, false, true};
  };
  const auto header = std::make_shared<const Members>(Members{{12, 32, true, false}});
  const auto extended = std::make_shared<const Members>(
      Members{{0, 64, true, false}, {20, 32, true, false}});
  const auto translated = std::make_shared<const Members>(
      Members{{12, 64, true, false}, {32, 32, true, false}});
  const auto child_fields = std::make_shared<const Members>(Members{
      {8, 64, true, false}, {16, 16, true, false, {.zero_to_32 = true}}});
  const auto combined_fields = std::make_shared<const Members>(Members{
      {0, 32, true, false}, {8, 64, true, false}, {16, 16, true, false, {.zero_to_32 = true}}});
  const auto siblings = std::make_shared<const Members>(Members{
      {8, 64, true, false}, {16, 16, true, false, {.zero_to_32 = true}},
      {20, 32, true, false}, {28, 32, true, false}});
  std::vector<Example> examples{
      // Recover the outermost caller first, before any leaf is cached.
      {"elements_outer", "mov x5,x7\nb elements_middle", {}, {inherited(4, 7, 5)}, relative},
      {"elements_middle", Ordinary("mov x1,x5", "elements_tail"), {},
       {inherited(8, 5)}, relative},
      {"elements_tail", "b element_reads", {}, {inherited(0)}, relative},
      {"children_bridge", "mov x5,x7\nb children_shift", {}, {inherited(4, 7, 5)}, child_fields, 32, 16},
      {"children_shift", "add x1,x5,#16\nb children_tail", {}, {shifted(4, 5, 1, 16)}, child_fields, 32, 16},
      {"children_tail", "b element_children", {}, {inherited(0)}, child_fields, 32},
      {"children_subset", "cbz x0,1f\nb element_siblings\n1: b element_children", {},
       {inherited(4), inherited(8)}, siblings, 32},
      {"children_subset_reverse", "cbz x0,1f\nb element_children\n1: b element_siblings", {},
       {inherited(4), inherited(8)}, siblings, 32},
      {"children_union", "cbz x0,1f\nb element_children\n1: b element_stride32", {},
       {inherited(4), inherited(8)}, combined_fields, 32},
      {"children_reverse", "cbz x0,1f\nb element_stride32\n1: b element_children", {},
       {inherited(4), inherited(8)}, combined_fields, 32},
      {"children_join", "cbz x0,1f\nb element_children\n1: b element_prefixed", {},
       {inherited(4), inherited(8)}, combined_fields, 32},
      {"children_join_reverse", "cbz x0,1f\nb element_prefixed\n1: b element_children", {},
       {inherited(4), inherited(8)}, combined_fields, 32},
      // The element type is valid inside element_update, but its mixed
      // external effects prove neither private writes nor a single store.
      {"elements_read_write", "b element_update", {}},
      {"elements_same_index", "mov x4,x2\nb element_reads", {}, {inherited(4)}, relative},
      {"elements_low_copy", "mov w4,w6\nb element_reads", {}, {inherited(4)}, relative},
      {"elements_full_copy", "mov x4,x6\nb element_reads", {}, {inherited(4)}, relative},
      {"elements_unknown_index", "add x2,x2,#1\nb element_reads", {}, {inherited(4)}, relative},
      {"elements_truncated", "mov w1,w5\nb element_reads", {}},
      {"elements_accumulated", Ordinary("add x5,x6,#12", "elements_shifted"), {},
       {shifted(8, 6, 5, 12)}, relative, 16, 28},
      {"elements_shifted", "add x1,x5,#16\nb element_reads", {},
       {shifted(4, 5, 1, 16)}, relative, 16, 16},
      {"elements_negative", "sub x1,x5,#8\nb element_reads", {}, {shifted(4, 5, 1, -8)}},
      {"elements_underflow", "sub x5,x6,#24\nb elements_shifted", {}, {shifted(4, 6, 5, -24)}},
      // Translate fixed fields exactly once per hop. The half-open field
      // [12,16) ends at element zero and is physically loaded twice.
      {"prefix_indirect", "ldr w8,[x5,#12]\nadd x1,x5,#16\nb element_remapped", {},
       {shifted(8, 5, 1, 16)}, record, 16, 16, header, true, {5, 32, 12, 1, 0}},
      {"prefix_mixed", "ldr w8,[x5,#12]\nadd x1,x5,#16\nb mixed_words", {},
       {shifted(8, 5, 1, 16)}, relative, 16, 16, header, true, {5, 32, 12, 1, 0}},
      {"prefix_mixed_signed", "ldr w8,[x5,#12]\nadd x1,x5,#16\nb mixed_signed", {},
       {shifted(8, 5, 1, 16)}, {}, 16, 0, {}, false, {5, 32, 12, 1, 0}},
      {"prefix_translated", "add x6,x7,#12\nb prefix_extended", {},
       {shifted(4, 7, 6, 12)}, relative, 16, 36, translated, true},
      {"prefix_extended", "ldr x8,[x6]\nadd x5,x6,#8\nb prefix_header", {},
       {shifted(8, 6, 5, 8)}, relative, 16, 24, extended, true, {6, 64, 0, 1, 0}},
      {"prefix_header", "ldr w8,[x5,#12]\nldr w9,[x5,#12]\nadd x1,x5,#16\nb element_words", {},
       {shifted(12, 5, 1, 16)}, relative, 16, 16, header, true, {5, 32, 12, 2, 0}},
      {"prefix_repeat", "ldr w8,[x5,#12]\nb prefix_header", {},
       {inherited(4, 5, 5)}, relative, 16, 16, header, true, {5, 32, 12, 1, 0}},
      {"prefix_overlap", "ldrh w8,[x6,#22]\nadd x5,x6,#8\nb prefix_header", {},
       {shifted(8, 6, 5, 8)}, {}, 16, 0, {}, false, {6, 16, 22, 1, 0}},
      {"prefix_crossing", "ldur x8,[x5,#12]\nadd x1,x5,#16\nb element_words", {},
       {shifted(8, 5, 1, 16)}, {}, 16, 0, {}, false, {5, 64, 12, 1, 0}},
      {"prefix_signed", "ldr w8,[x5]\nadd x1,x5,#16\nb element_signed", {},
       {shifted(8, 5, 1, 16)}, {}, 16, 0, {}, false, {5, 32, 0, 1, 0}},
      {"prefix_backward", "ldr w8,[x5]\nadd x1,x5,#16\nb element_backward", {},
       {shifted(8, 5, 1, 16)}, {}, 16, 0, {}, false, {5, 32, 0, 1, 0}},
      {"prefix_wide", "ldr w8,[x5]\nadd x1,x5,#16\nb element_reload", {},
       {shifted(8, 5, 1, 16)}, {}, 16, 0, {}, false, {5, 32, 0, 1, 0}},
      // Equal anchors and identical members cannot rescue a prefix when
      // another path permits negative subscripts.
      {"prefix_unsafe_join", "cbz x0,1f\nb prefix_header\n1: add x1,x5,#16\nb element_signed",
       {}, {inherited(4, 5, 5), shifted(12, 5, 1, 16)}},
      {"prefix_same_anchor", "cbz x0,1f\nb prefix_header\n1: add x1,x5,#16\nb element_words",
       {}, {inherited(4, 5, 5), shifted(12, 5, 1, 16)}, relative, 16, 16, header, true},
      {"prefix_late_anchor", "cbz x0,1f\nb prefix_header\n1: cbz x6,2f\n"
                             "add x1,x5,#16\nb element_words\n2: add x1,x5,#32\nb element_words",
       {}, {inherited(4, 5, 5), shifted(16, 5, 1, 16), shifted(24, 5, 1, 32)}},
      {"elements_dynamic", "add x1,x5,x6,lsl #4\nb element_reads", {},
       {{4, 1, 5, 0, {6, 64, false, 16}, true, false, true}}},
      {"elements_local", "ldr w8,[x1]\nb element_reads", {}, {inherited(4)}},
      {"elements_mixed", "cbz x0,1f\nb element_reads\n1: mov x3,x1\nb read_word", {},
       {inherited(4), argument(12, {})}},
      {"elements_mixed_reverse", "cbz x0,1f\nmov x3,x1\nb read_word\n1: b element_reads", {},
       {argument(8, {}), inherited(12)}},
      {"mixed_words", "cbz x0,1f\nb element_words\n1: add x3,x1,w2,uxtw #4\nb read_word", {},
       {inherited(4), argument(12, scaled)}, relative, 16, 0, {}, true},
      {"mixed_signed", "cbz x0,1f\nb element_signed\n1: add x3,x1,w2,uxtw #4\nb read_word", {},
       {inherited(4), argument(12, scaled)}, relative},
      {"mixed_summary", "cbz x0,1f\nb element_reads\n1: add x3,x1,x6,lsl #4\nb read_word", {},
       {inherited(4), argument(12, {6, 64, false, 16})}, relative},
      {"mixed_reverse", "cbz x0,1f\nadd x3,x1,x6,lsl #4\nb read_word\n1: b element_reads", {},
       {argument(8, {6, 64, false, 16}), inherited(12)}, relative},
      {"mixed_stride", "cbz x0,1f\nb element_reads\n1: add x3,x1,x6,lsl #5\nb read_word", {},
       {inherited(4), argument(12, {6, 64, false, 32})}},
      {"mixed_overlap", "cbz x0,1f\nadd x3,x1,x6,lsl #4\nb read_record\n1: b element_reads", {},
       {argument(8, {6, 64, false, 16}), inherited(12)}},
      {"elements_union", "cbz x0,1f\nb element_reads\n1: b element_offsets", {},
       {inherited(4), inherited(8)}, merged},
      {"elements_union_tail", "b elements_union", {}, {inherited(0)}, merged},
      // The first two sites have a valid union. A third incompatible
      // observation must retract it without removing any actual argument.
      {"elements_overlap", "cbz x0,1f\nb element_reads\n1: cbz x5,2f\nb element_offsets\n"
                           "2: b element_records", {},
       {inherited(4), inherited(12), inherited(16)}},
      {"elements_stride", "cbz x0,1f\nb element_reads\n1: cbz x5,2f\nb element_offsets\n"
                          "2: b element_stride32", {},
       {inherited(4), inherited(12), inherited(16)}},
      {"elements_late_shift", "cbz x0,1f\nb element_reads\n1: cbz x5,2f\nb element_offsets\n"
                              "2: add x1,x1,#16\nb element_reads", {},
       {inherited(4), inherited(12), {20, 1, 1, 16, {}, true, false, true}}},
      {"elements_revoked", "b elements_overlap", {}, {inherited(0)}},

      // Callers precede callees. The first solve must compose a negative
      // displacement through a rename, a BL and another tail transfer.
      {"outer", "mov x5,x7\nb ordinary", {{7, -16, {}, record, true}}},
      {"ordinary", Ordinary("sub x2,x5,#32", "shifted"), {{5, -16, {}, record, true}}},
      {"shifted", "add x3,x2,#16\nb read_record", {{2, 16, {}, record, true}}},

      // common_reads observes [8,12) and [16,24) relative to X1. Only
      // these callers know a field in the gap. Neither can alter its ABI.
      {"window_outer", "add x5,x7,#4\nb window_word", {{7, 4, {}, word_gap, true}}},
      {"window_chain", "ldr w8,[x5,#20]\nadd x4,x5,#4\nb window_middle",
       {{5, 0, {}, word_gap, true, true}}, {}, {}, 16, 0, {}, false, {5, 32, 20, 1, 0}},
      {"window_middle", "add x1,x4,#4\nb common_reads", {{4, 12, {}, relative, true}}},
      {"window_word", "ldr w8,[x5,#20]\nadd x1,x5,#8\nb common_reads",
       {{5, 0, {}, word_gap, true, true}}, {}, {}, 16, 0, {}, false, {5, 32, 20, 1, 0}},
      {"window_half", "ldrh w8,[x5,#22]\nadd x1,x5,#8\nb common_reads",
       {{5, 0, {}, half_gap, true, true}}, {}, {}, 16, 0, {}, false, {5, 16, 22, 1, 0}},
      {"window_twice", "ldr w8,[x1,#20]\n" +
                       sequence("add x1,x19,#8\nbl common_reads\nadd x1,x19,#40\nbl common_reads"),
       {{1, 0, {}, windows, true, true}}, {}, {}, 16, 0, {}, false, {1, 32, 20, 1, 0}},
      // [4,12) is a separate root. The three other windows all end at
      // 32, and their parents must be numbered after sorting, not by site.
      {"forest_nested", ForestCalls({{24, "span4"}, {16, "span12"}, {4, "span4"}, {20, "span8"}}),
       {{1, 0, {}, Words({4, 8, 16, 20, 24, 28}), true}}},
      {"forest_repeat", ForestCalls({{8, "span8"}, {20, "span4"}, {8, "span8"}}),
       {{1, 0, {}, Words({8, 16, 20, 24}), true}}},
      // [8,16) and [12,20) cross inside [4,20). A further [16,24)
      // must retract that outer proof even though its start is rejected.
      {"forest_inner_cross", ForestCalls({{8, "span4"}, {4, "span12"}, {12, "span4"}}),
       {{1, 0, {}, Words({4, 8, 12, 16}), true}}},
      {"forest_extended_cross", ForestCalls({{16, "span4"}, {8, "span4"}, {4, "span12"}, {12, "span4"}}),
       {{1, 0, {}, Words({4, 8, 12, 16, 20}), true}}},
      {"forest_cross", ForestCalls({{8, "span8"}, {12, "span8"}}),
       {{1, 0, {}, Words({8, 12, 16, 20}), true}}},
      {"forest_same_start", ForestCalls({{8, "span4"}, {12, "span4"}, {8, "span8"}}),
       {{1, 0, {}, Words({8, 12, 16}), true}}},
      {"forest_shift", "add x3,x1,#8\nb span8", {{1, 8, {}, Words({0, 8}), true}}},
      {"forest_zero", "mov x3,x1\nb span8", {{1, 0, {}, Words({0, 8}), true}}},
      // The first observed field belongs to common_reads at delta + 8.
      // The proposed start either bisects a field or captures a preceding one.
      {"forest_cut", "ldr x8,[x5,#8]\nadd x1,x5,#12\nb common_reads",
       {{5, 0, {}, std::make_shared<const Members>(
           Members{{8, 64, true, false}, {20, 32, true, false}, {28, 64, true, false}}), true, true}},
       {}, {}, 16, 0, {}, false, {5, 64, 8, 1, 0}},
      {"forest_gap", "ldr w8,[x5,#12]\nadd x1,x5,#8\nb common_reads",
       {{5, 0, {}, std::make_shared<const Members>(
           Members{{12, 32, true, false}, {16, 32, true, false}, {24, 64, true, false}}), true, true}},
       {}, {}, 16, 0, {}, false, {5, 32, 12, 1, 0}},
      {"forest_sparse", "ldr w8,[x1,#8]\nldr w9,[x1,#12]\nadd x3,x1,#8\nb span8",
       {{1, 0, {}, Words({8, 12, 16}), true, true}}},
      {"forest_address", "ldr w8,[x1]\nadd x3,x1,#8\nb span8",
       {{1, 0, {}, Words({0, 8, 16}), true, true}}, {}, {}, 16, 0, {}, false, {1, 32, 0, 1, 0}},
      {"forest_reload", "sub sp,sp,#16\nstr x1,[sp,#8]\nldr w8,[x1,#8]\nldr x9,[sp,#8]\n"
                        "add x3,x9,#8\nadd sp,sp,#16\nb span8",
       {{1, 0, {}, Words({8, 16}), true, true}}, {}, {}, 16, 0, {}, false, {1, 32, 8, 1, 0}},
      // The two arms share a layout and a spill slot, but a different
      // successful load supplies each ADD. Neither definition dominates both.
      {"forest_arms", "sub sp,sp,#16\nstr x1,[sp,#8]\nldr w8,[x1,#8]\ncbz x0,1f\n"
                      "ldr x9,[sp,#8]\nadd x3,x9,#8\nadd sp,sp,#16\nb span8\n"
                      "1: ldr x10,[sp,#8]\nadd x3,x10,#8\nadd sp,sp,#16\nb span8",
       {{1, 0, {}, Words({8, 16}), true, true}}, {}, {}, 16, 0, {}, false, {1, 32, 8, 1, 0}},
      // A reload of the complete address cannot apply the displacement again.
      {"forest_prepared", "sub sp,sp,#16\nldr w8,[x1,#8]\nadd x9,x1,#8\nstr x9,[sp,#8]\n"
                          "ldr x3,[sp,#8]\nadd sp,sp,#16\nb span8",
       {{1, 0, {}, Words({8, 16}), true, true}}, {}, {}, 16, 0, {}, false, {1, 32, 8, 1, 0}},
      {"forest_split", "ldr w8,[x1,#8]\nadd x9,x1,#4\nadd x3,x9,#4\nb span8",
       {{1, 0, {}, Words({8, 16}), true, true}}, {}, {}, 16, 0, {}, false, {1, 32, 8, 1, 0}},
      {"span4", "ldr w8,[x3]\nldr w0,[x3,#4]\nret", {{3, 0, {}, Words({0, 4}), false}}},
      {"span8", "ldr w8,[x3]\nldr w0,[x3,#8]\nret", {{3, 0, {}, Words({0, 8}), false}}},
      {"span12", "ldr w8,[x3]\nldr w0,[x3,#12]\nret", {{3, 0, {}, Words({0, 12}), false}}},
      // Slot 1 supplies a by-value address to read_word, but is itself
      // an in/out parameter because a conditional write reaches the add.
      {"window_reference", "b reference_slot", {{1, 0, {}, word, true}, {5, 0, {}, byte, true}}},
      {"reference_slot", "cbz x0,2f\nmov x3,x1\ncbz x2,1f\nmov x1,x4\n"
                         "1: add x8,x1,#1\nb read_word\n2: mov x3,x5\nb read_byte",
       {{1, 0, {}, word, true}, {5, 0, {}, byte, true}}},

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
      // Only the element shape is shared. Keep both concrete expressions
      // even for a repeated field or an observation on an alternative path.
      {"element_reads", sequence("add x3,x19,x2,lsl #4\nbl read_word\n"
                                 "sub x3,x19,x20,lsl #4\nbl read_wide"),
       {}, {argument(20, forward), argument(28, backward)}, relative},
      {"element_stride32", sequence("add x3,x19,x2,lsl #5\nbl read_word\n"
                                    "sub x3,x19,x20,lsl #5\nbl read_wide"),
       {}, {argument(20, {2, 64, false, 32}),
            argument(28, {4, 64, false, std::uint64_t{0} - 32})}, relative, 32},
      {"element_records", "cbz x0,1f\nadd x3,x1,x2,lsl #4\nb read_record\n"
                          "1: add x3,x1,x4,lsl #4\nb read_record",
       {}, {argument(8, forward), argument(16, other)}, record},
      // Two distinct elements, one member path. Neither operand can be
      // borrowed from the other call, even if both indices compare equal.
      {"element_children", sequence("add x8,x19,x2,lsl #5\nadd x3,x8,#8\nbl read_record\n"
                                    "add x8,x19,x20,lsl #5\nadd x3,x8,#8\nbl read_record"),
       {}, {argument(24, {2, 64, false, 32}, 8), argument(36, {4, 64, false, 32}, 8)},
       child_fields, 32},
      {"element_siblings", sequence("add x8,x19,x2,lsl #5\nadd x3,x8,#20\nbl span8\n"
                                    "add x8,x19,x20,lsl #5\nadd x3,x8,#8\nbl read_record"),
       {}, {argument(24, {2, 64, false, 32}, 20), argument(36, {4, 64, false, 32}, 8)},
       siblings, 32},
      {"element_prefixed", sequence("add x3,x19,x2,lsl #5\nbl read_word\n"
                                    "add x8,x19,x20,lsl #5\nadd x3,x8,#8\nbl read_record"),
       {}, {argument(20, {2, 64, false, 32}), argument(32, {4, 64, false, 32}, 8)},
       combined_fields, 32},
      // The observations fit a common stride but [8,20) and [12,24)
      // cross. Keep the flat type and reject both child projections.
      {"element_cross", sequence("add x8,x19,x2,lsl #5\nadd x3,x8,#8\nbl span8\n"
                                 "add x8,x19,x20,lsl #5\nadd x3,x8,#12\nbl span8"),
       {}, {argument(24, {2, 64, false, 32}, 8), argument(36, {4, 64, false, 32}, 12)},
       Words({8, 12, 16, 20}), 32},
      {"element_reload", "str x30,[sp,#-32]!\nstr x1,[sp,#8]\nstr x4,[sp,#16]\n"
                         "add x3,x1,x2,lsl #4\nbl read_word\nldr x8,[sp,#8]\n"
                         "ldr x9,[sp,#16]\nadd x3,x8,x9,lsl #4\nbl read_wide\n"
                         "ldr x30,[sp],#32\nret",
       {}, {argument(16, forward), argument(32, other)}, relative},
      {"element_offsets", sequence("add x8,x19,x2,lsl #4\nadd x3,x8,#4\nbl read_word\n"
                                   "add x3,x19,x20,lsl #4\nbl read_wide"),
       {}, {argument(24, forward, 4), argument(32, other)},
       std::make_shared<const Members>(Members{{4, 32, true, false}, {8, 64, true, false}})},
      {"element_arms", "cbz x0,1f\nadd x3,x1,x2,lsl #4\nb read_word\n"
                       "1: add x3,x1,w4,sxtw #4\nb read_wide",
       {}, {argument(8, forward), argument(16, signed_word)}, relative},
      {"element_words", "cbz x0,1f\nadd x3,x1,w2,uxtw #4\nb read_word\n"
                        "1: add x3,x1,w4,uxtw #4\nb read_wide",
       {}, {argument(8, scaled), argument(16, unsigned_word)}, relative, 16, 0, {}, true},
      // Both consume W20. Only a narrow definition already guarantees
      // that the upper half is clear when the renderer widens its value.
      {"element_wide_copy", sequence("add x3,x19,w2,uxtw #4\nbl read_word\n"
                                     "add x3,x19,w20,uxtw #4\nbl read_wide"),
       {}, {argument(20, scaled), argument(28, unsigned_word)}, relative, 16, 0, {}, true},
      {"element_word_copy", "stp x19,x20,[sp,#-32]!\nstr x30,[sp,#16]\nmov x19,x1\nmov w20,w4\n"
                            "add x3,x19,w2,uxtw #4\nbl read_word\nadd x3,x19,w20,uxtw #4\n"
                            "bl read_wide\nldr x30,[sp,#16]\nldp x19,x20,[sp],#32\nret",
       {}, {argument(20, scaled), argument(28, unsigned_word)}, relative, 16, 0, {}, true},
      {"element_signed", "cbz x0,1f\nadd x3,x1,w2,uxtw #4\nb read_word\n"
                         "1: add x3,x1,w4,sxtw #4\nb read_wide",
       {}, {argument(8, scaled), argument(16, signed_word)}, relative},
      {"element_backward", "cbz x0,1f\nadd x3,x1,w2,uxtw #4\nb read_word\n"
                           "1: sub x3,x1,w4,uxtw #4\nb read_wide",
       {}, {argument(8, scaled), argument(16, {4, 32, false, backward.coefficient})}, relative},
      {"element_update", "cbz x5,1f\nadd x3,x1,w2,uxtw #4\nb read_half\n"
                         "1: add x3,x1,w4,sxtw #4\nb write_half",
       {}, {argument(8, scaled), argument(16, signed_word, 0, true)},
       std::make_shared<const Members>(Members{{6, 16, true, true, {.zero_to_32 = true}}})},
      {"element_split", "cbz x0,1f\nadd x3,x1,x2,lsl #4\nadd x3,x3,#4\nb read_word\n"
                        "1: add x3,x1,x4,lsl #4\nb read_wide",
       {}, {argument(12, forward, 4), argument(20, other)}},
      {"element_local", "ldr w8,[x1]\ncbz x0,1f\nadd x3,x1,x2,lsl #4\nb read_word\n"
                        "1: add x3,x1,x4,lsl #4\nb read_wide",
       {}, {argument(12, forward), argument(20, other)}},
      // Only the first arm computes an element here. The second arm
      // forwards the original array base and the callee selects X4.
      {"element_inherited", "cbz x0,1f\nadd x3,x1,w2,uxtw #4\nb read_record\n"
                            "1: mov x3,x1\nmov x2,x4\nb indexed_leaf",
       {}, {argument(8, scaled), {20, 3, 1, 0, {}, true, false, true}}, record, 16, 0, {}, true},
      {"element_callees", "mov x3,x1\ncbz x0,1f\nb indexed_leaf\n"
                           "1: mov w2,w4\nb indexed_leaf",
       {}, {{8, 3, 1, 0, {}, true, false, true}, {16, 3, 1, 0, {}, true, false, true}},
       record, 16, 0, {}, true},
      {"element_remapped", "mov w4,w5\nb element_callees",
       {}, {{4, 1, 1, 0, {}, true, false, true}}, record, 16, 0, {}, true},
      {"element_shifted_origin", "cbz x0,1f\nadd x3,x1,w2,uxtw #4\nb read_record\n"
                                 "1: add x3,x1,#4\nmov x2,x4\nb indexed_leaf",
       {}, {argument(8, scaled), {20, 3, 1, 4, {}, true, false, true}}},
      {"element_unknown_term", "cbz x0,1f\nadd x3,x1,w2,uxtw #4\nb read_record\n"
                               "1: mov x3,x1\nadd x2,x4,#1\nb indexed_leaf",
       {}, {argument(8, scaled), {20, 3, 1, 0, {}, true, false, true}}},
      {"element_stride", sequence("add x3,x19,x2,lsl #4\nbl read_word\n"
                                  "add x3,x19,x20,lsl #5\nbl read_wide"),
       {}, {argument(20, forward), argument(28, {4, 64, false, 32})}},
      {"element_overrun", sequence("add x3,x19,x2,lsl #4\nbl read_word\n"
                                   "add x3,x19,x20,lsl #4\nadd x3,x3,#1\nbl read_wide"),
       {}, {argument(20, forward), argument(32, other, 1)}},
      {"element_late_overlap", sequence("add x3,x19,x2,lsl #4\nbl read_word\n"
                                       "add x3,x19,x20,lsl #4\nbl read_wide\n"
                                       "add x3,x19,x20,lsl #4\nadd x3,x3,#2\nbl read_word"),
       {}, {argument(20, forward), argument(28, other), argument(40, other, 2)}},
      {"read_word", "ldr w0,[x3]\nret",
       {{3, 0, {}, std::make_shared<const Members>(Members{{0, 32, true, false}}), false}}},
      {"read_wide", "ldr x0,[x3,#8]\nret",
       {{3, 0, {}, std::make_shared<const Members>(Members{{8, 64, true, false}}), false}}},

      // The same interval can be read or written on mutually exclusive exits.
      {"access_half", "cbz x1,1f\nb read_half\n1: b write_half",
       {{3, 0, {}, std::make_shared<const Members>(
           Members{{6, 16, true, true, {.zero_to_32 = true}}}), true}}},
      {"read_half", "ldrh w0,[x3,#6]\nret",
       {{3, 0, {}, std::make_shared<const Members>(
           Members{{6, 16, true, false, {.zero_to_32 = true}}}), false}}},

      // One physical interval can have distinct uses without becoming a record.
      {"repeated_half", "ldrh w8,[x3]\nldrsh w9,[x3]\nldrsh x0,[x3]\nret",
       {{3, 0, {}, std::make_shared<const Members>(Members{
           {0, 16, true, false, {.sign_to_32 = true, .sign_to_64 = true, .zero_to_32 = true}}}), false}}},
      {"updated_half", "ldrh w8,[x3,#6]\nadd w0,w8,#1\nstrh w0,[x3,#6]\nret",
       {{3, 0, {}, std::make_shared<const Members>(
           Members{{6, 16, true, true, {.zero_to_32 = true, .update = true}}}), false}}},
      {"replaced_half", "ldrh w0,[x3,#6]\nstrh w1,[x3,#6]\nret",
       {{3, 0, {}, std::make_shared<const Members>(
           Members{{6, 16, true, true, {.zero_to_32 = true}}}), false}}},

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
  AddFieldCases(examples);
  AddWriterCases(examples);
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
  for (const auto& test : examples) {
    const auto& name = test.symbol;
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << test.body << "\n.size " << name << ",.-" << name << '\n';
  }
  // Each target computes the same result. Only the final transfer differs.
  for (const auto& [name, store] : std::initializer_list<std::pair<string, string>>{
           {"writer_pair", "stp w0,w8,[x3]"}, {"pair_update", "stp w0,w8,[x3],#8"},
           {"writer_release", "stlr w0,[x3]"},
           {"writer_preindex", "str w0,[x3,#4]!"},
           {"writer_writeback", "str w0,[x3],#4"}}) {
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << "ldr w8,[x3]\nadd w0,w8,#1\n" << store << "\nret\n.size " << name << ",.-" << name << '\n';
  }
  out << ".type raw_pair,%function\nraw_pair:\n"
         "str x1,[x3]\nstr x2,[x3,#16]\nret\n.size raw_pair,.-raw_pair\n"
         ".type raw_chain,%function\nraw_chain:\nb raw_pair\n.size raw_chain,.-raw_chain\n"
         ".type split_single,%function\nsplit_single:\n"
         "cbz x2,1f\nb write_half\n1: add x3,x3,#16\nb write_tail\n"
         ".size split_single,.-split_single\n"
         ".type optional_pair,%function\noptional_pair:\n"
         "cbz x2,1f\nb writer_pair\n1: b read_pair\n"
         ".size optional_pair,.-optional_pair\n"
         ".type local_then_read,%function\nlocal_then_read:\n"
         "str x1,[x3]\nb read_pair\n"
         ".size local_then_read,.-local_then_read\n"
         ".type read_pair,%function\nread_pair:\n"
         "ldr w8,[x3]\nadd w0,w8,#1\nret\n"
         ".size read_pair,.-read_pair\n"
         ".type choose_pair,%function\nchoose_pair:\n"
         "cbz x2,1f\nb writer_pair\n1: add x3,x3,#16\nb writer_pair\n"
         ".size choose_pair,.-choose_pair\n"
         ".type choose_index,%function\nchoose_index:\n"
         "cbz x2,1f\nb writer_pair\n1: b cursor_index\n"
         ".size choose_index,.-choose_index\n";
  out << ".type cursor_index,%function\ncursor_index:\n"
         "str w1,[x3],#8\nstr w1,[x3,x2]\nmov x0,x1\nret\n"
         ".size cursor_index,.-cursor_index\n";
  out << ".type incoming_stack_writer,%function\nincoming_stack_writer:\n"
         "str x1,[sp,#-16]!\nldr x1,[sp],#16\nldr x9,[sp]\n"
         "ldr w8,[x3]\nadd w0,w8,#1\nstr w0,[x3]\nret\n"
         ".size incoming_stack_writer,.-incoming_stack_writer\n";
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           "-c", "layouts.S", "-o", "layouts.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "outer",
                           "-o", "sample", "layouts.o"});
}

void CheckElements(const Example& example, const artifact::Source& source,
                   const std::map<string, std::size_t>& slots) {
  const auto& name = example.symbol;
  Require(source.element_layouts.size() == (example.elements ? 1u : 0u),
          name + ": unexpected element layout count");
  if (example.arguments.empty() && name != "elements_truncated") return;
  Require(source.address_arguments == example.arguments,
          name + ": changed the original call expressions or access directions");
  Require(source.parameter_layouts.empty() && source.address_steps.empty(),
          name + ": inferred a single element position");
  if (!example.elements || example.arguments.front().indexed)
    Require(!source.address_arrays, name + ": invented an entry array");
  if (name == "elements_truncated")
    Require(!source.forwarded_addresses.Registers(), name + ": truncated pointer survived");
  if (!example.elements) {
    Require(!source.uses_local_address_array, name + ": local array without a proven stride");
    return;
  }
  const auto& shape = source.element_layouts.front();
  const auto& first_argument = example.arguments.front();
  Require(shape.base == first_argument.base && shape.stride == example.stride &&
              shape.displacement == example.displacement &&
              shape.forward_word_indices == example.forward_word_indices &&
              shape.members && *shape.members == *example.elements,
          name + ": wrong element coordinates or member directions");
  Require(example.prefix ? shape.prefix && *shape.prefix == *example.prefix : !shape.prefix,
          name + ": shifted, missing or fabricated prefix");
  if (name == "element_inherited" || name == "element_callees" || name == "element_remapped") {
    const auto expected = (1u << 2) | (1u << (name == "element_remapped" ? 5 : 4));
    Require(shape.index_uses.word == expected && !shape.index_uses.wide &&
                shape.forward_word_indices, name + ": lost an index or range proof");
    if (name == "element_inherited") {
      Require(source.text.find("[index2]") != string::npos &&
                  source.text.find("[index4]") == string::npos,
              name + ": moved a callee selection into its caller\n" + source.text);
      return;
    }
  }
  if (name == "mixed_words" || name == "mixed_signed") {
    Require(shape.index_uses.word == ((1u << 2) | (1u << 4)) && !shape.index_uses.wide &&
                source.text.find("[index2]") != string::npos,
            name + ": lost a word selection\n" + source.text);
    return;
  }
  if (name == "mixed_summary" || name == "mixed_reverse") {
    Require(shape.index_uses.wide == ((1u << 2) | (1u << 4) | (1u << 6)) &&
                !shape.index_uses.word && source.text.find("[index6]") != string::npos &&
                source.text.find("[index2]") == string::npos &&
                source.text.find("[index4]") == string::npos,
            name + ": changed the owner of an element selection\n" + source.text);
    return;
  }
  if (first_argument.indexed) {
    // Only an unchanged pointer contributes to the identity-forwarding
    // mask. A translated argument still carries the callee's indexed role.
    const auto identity = std::ranges::any_of(example.arguments, [](const auto& argument) {
      return !argument.displacement && !argument.index.width;
    });
    const auto bit = identity ? 1u << shape.base : 0u;
    const auto& forwarded = source.forwarded_addresses;
    Require(forwarded.reads == bit && forwarded.indexed == bit && !forwarded.writes,
            name + ": lost the inherited indexed role or invented a write");
    bool array_origin = false;
    bool container = false;
    for (const auto& argument : example.arguments) {
      if (!argument.displacement) continue;
      if (argument.displacement == example.displacement) {
        array_origin = true;
        const auto type = "const abcd::native::AddressArray<" + std::to_string(example.stride) + "> entries";
        Require(source.text.find(type) != string::npos && source.text.find(".base") != string::npos,
                name + ": missing typed array origin\n" + source.text);
        continue;
      }
      container = true;
      const auto type = "const abcd::native::RecordArray<" + std::to_string(example.stride) +
                        ", u64, " + std::to_string(example.displacement - argument.displacement) + "> container";
      Require(source.text.find(type) != string::npos &&
                  source.text.find(" + " + std::to_string(argument.displacement) + "ull}};") != string::npos &&
                  source.text.find(".address") != string::npos,
              name + ": wrong local hop or residual displacement\n" + source.text);
    }
    Require(source.uses_local_address_array == (array_origin || container) &&
                (source.text.find("RecordArray<") != string::npos) == container &&
                (source.text.find("AddressArray<") != string::npos) == array_origin &&
                source.text.find('[') == string::npos,
            name + ": invented an element or misclassified a container\n" + source.text);
    return;
  }
  // The store and multi-load targets do not require the single-load
  // helper syntax below. Check their complete access metadata above.
  if (name == "element_update" || name == "element_records" || name == "element_children" ||
      name == "element_prefixed" || name == "element_cross" || name == "element_siblings") return;
  string text = source.text;
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
  const bool reload = name == "element_reload";
  const string type = "abcd::native::AddressArray<" + std::to_string(example.stride) + ">";
  const string array = reload ? type : "array1";
  const string access = reload ? type + "{address1}" : array;
  const auto first = text.find(access + "[");
  const auto second = text.rfind(reload ? type : "array1[");
  Require(source.uses_local_address_array == reload && source.address_arrays == (reload ? 0u : 2u) &&
              first < second && second != string::npos &&
              text.find("#include\"abcd/native/address_array.h\"") != string::npos &&
              (reload ? text.find("array1{") == string::npos :
                        text.find("const" + type + "array1{address1};") < first &&
                        text.find(type) == text.rfind(type)),
          name + ": incorrect array base sharing\n" + source.text);
  auto call = [&](const string& leaf, const string& operand) {
    return text.find("read_" + std::to_string(slots.at(leaf)) + "(s," + operand + ")");
  };
  if (name == "element_wide_copy" || name == "element_word_copy") {
    const auto start = text.find("element7_address=" + array);
    const auto end = text.find(';', start);
    const auto use = call("read_wide", "element7_address");
    Require(start < end && end < use && use != string::npos &&
                (name != "element_word_copy" || text.find("[u64(", start) > end) &&
                (text.find("&4294967295ull", start) < end) == (name == "element_wide_copy"),
            name + ": wrong extension for the stored index width\n" + source.text);
    return;
  }
  if (name == "element_words" || name == "element_signed" || name == "element_backward") {
    if (name == "element_words")
      Require(text.find("element2_address=" + array + "[index2];") != string::npos &&
                  text.find("element4_address=" + array + "[index4];") != string::npos,
              name + ": expected the original unsigned word on each arm\n" + source.text);
    const auto word = call("read_word", "element2_address");
    const auto wide = call("read_wide", "element4_address");
    Require(word != string::npos && wide != string::npos &&
                text.find("element2_address=" + array) < word &&
                text.find("element4_address=" + array) < wide,
            name + ": lost an actual word subscript or its call operand\n" + source.text);
    return;
  }
  if (name == "element_arms") {
    // The layout engine may invert the guard, but each target must keep
    // its original index, including the signed W extension on the wide arm.
    Require(source.stateful.result_bits == 64 && source.adapter_commits_result &&
                text.find("returnread_" + std::to_string(slots.at("read_word")) + "(") != string::npos &&
                text.find("returnread_" + std::to_string(slots.at("read_wide")) + "(") != string::npos,
            name + ": both reader exits must forward their result to the adapter\n" + source.text);
    const auto word = text.find("element2_address=" + access + "[index2];");
    const auto wide = text.find("element4_address=" + access + "[u64(int(");
    const auto sign = text.find("index4", wide);
    Require(word < call("read_word", "element2_address") &&
                call("read_word", "element2_address") != string::npos &&
                wide < sign && sign < text.find(';', wide) &&
                sign < call("read_wide", "element4_address") &&
                call("read_wide", "element4_address") != string::npos,
            name + ": switched or misextended an arm's subscript\n" + source.text);
    return;
  }
  const bool offset = name == "element_offsets";
  const string element = reload ? "element4_address" : "element5_address";
  const string argument = offset ? "element_field6.address" : element;
  const auto word = call("read_word", argument);
  Require(text.find(element + "=" + access + "[index2];") < word &&
              first < word && word < second,
          name + ": wrong first element or call order\n" + source.text);
  if (offset)
    Require(text.find("constabcd::native::ElementField<4,32>element_field6{" + element + "};") < word,
            name + ": lost the actual member displacement\n" + source.text);
  const string next = offset || reload ? "element8_address" : "element7_address";
  const auto wide = call("read_wide", next);
  Require(second < wide && wide != string::npos, name + ": missing second element argument");
  if (reload) {
    const auto base = text.find("stack_24_value6=s.load_le<64>(", word);
    const auto index = text.find("stack_16_value7=s.load_le<64>(", word);
    Require(base < index && index < second &&
                text.find(next + "=" + array + "{stack_24_value6}[stack_16_value7];") < wide,
            name + ": bypassed the real stack reloads\n" + source.text);
  } else {
    const auto term = offset ? "index4" : "0ull-(index4)";
    Require(text.find(next + "=" + access + "[" + term + "];") < wide,
            name + ": wrong second index or direction\n" + source.text);
  }
}

void CheckFieldEvidence(const Example& example, const artifact::Source& source) {
  const auto& expected = example.evidence;
  const auto& name = example.symbol;
  Require(source.address_fields.size() == expected.fields.size() &&
              source.field_extensions.size() == expected.extensions.size() &&
              source.field_updates.size() == expected.updates.size(),
          name + ": unexpected field, extension or update count\n" + source.text);
  for (std::size_t i = 0; i < expected.fields.size(); ++i) {
    const auto& a = source.address_fields[i];
    const auto& b = expected.fields[i];
    Require(a.base == b.base && a.displacement == b.displacement && a.bits == b.bits &&
                a.loads == b.loads && a.stores == b.stores && a.index == b.index,
            name + ": changed physical field accesses");
  }
  for (std::size_t i = 0; i < expected.extensions.size(); ++i) {
    const auto& a = source.field_extensions[i];
    const auto& b = expected.extensions[i];
    Require(a.offset == b.offset && a.bits == b.bits && a.result_bits == b.result_bits &&
                a.sign == b.sign, name + ": incorrect per-load extension at " + std::to_string(b.offset));
  }
  for (std::size_t i = 0; i < expected.updates.size(); ++i) {
    const auto& update = source.field_updates[i];
    const auto [load, store] = expected.updates[i];
    Require(update.load_offset == load && update.store_offset == store,
            name + ": wrong read-modify-write sites");
  }
  if (name == "field_extensions") {
    std::size_t start = 0;
    for (const auto* method : {"field_8.load_signed_le<64>(s)", "field_2.load_le(s)",
                               "field_0.load_le(s)", "field_0.load_signed_le<64>(s)",
                               "field_2.load_signed_le<32>(s)", "field_0.load_signed_le<32>(s)",
                               "field_2.load_signed_le<64>(s)"}) {
      const auto at = source.text.find(string("record3.") + method, start);
      Require(at != string::npos, name + ": missing or reordered load\n" + source.text);
      start = at + 1;
    }
  }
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
  if (name == "repeated_half" || name == "updated_half" || name == "replaced_half" ||
      name == "read_byte" || name == "read_half" || name == "access_half" ||
      name == "element_update" || name == "byte_outer" || name == "byte_middle" ||
      name == "shifted" || name == "ordinary" || name == "outer" || name == "scaled") {
    Require(source.address_fields.empty() && source.field_extensions.empty() &&
                source.field_updates.empty(), name + ": invented a record or site");
    if (name == "repeated_half") {
      const auto declaration = source.text.find("GuestField<16> field3{address3};");
      const auto zero = source.text.find("field3.load_le(s)");
      const auto word = source.text.find("field3.load_signed_le<32>(s)");
      const auto wide = source.text.find("field3.load_signed_le<64>(s)");
      Require(source.scalar_fields == 8 && declaration < zero && zero < word && word < wide &&
                  wide != string::npos, name + ": wrong load extensions\n" + source.text);
    } else if (name == "updated_half" || name == "replaced_half") {
      const auto declaration = source.text.find("GuestField<16> field3{address3 + 6ull};");
      const auto read = source.text.find("field3.load_le(s)");
      const auto write = source.text.find("field3.store_le(s, ");
      Require(source.scalar_fields == 8 && declaration < read && read < write && write != string::npos,
              name + ": wrong scalar field\n" + source.text);
    } else {
      Require(!source.scalar_fields && source.text.find("GuestField<") == string::npos,
              name + ": single access or forwarded member invented a local field");
    }
  }
  if (name == "raw_field") {
    Require(source.scalar_fields == 8 && source.address_arguments.empty() &&
                source.text.find("GuestField<16> field3{address3 + 6ull};") != string::npos,
            "a raw write footprint must not replace the local field or name a callee parameter");
  }
  if (name == "conflict" || name == "same_anchor" || name == "two_bases")
    Require(source.address_arguments.size() == 2, name + ": lost one of the two call sites");
  if (name == "elements_outer" || name == "elements_middle" || name == "elements_tail" ||
      name == "elements_same_index" || name == "elements_unknown_index" ||
      name == "elements_low_copy" || name == "elements_full_copy") {
    const auto& uses = source.element_layouts.at(0).index_uses;
    unsigned expected = (1u << 2) | (1u << 4);
    if (name == "elements_unknown_index") expected = 1u << 4;
    if (name == "elements_same_index" || name == "elements_low_copy") expected = 1u << 2;
    if (name == "elements_full_copy") expected = (1u << 2) | (1u << 6);
    Require(!uses.word && uses.wide == expected && !source.stateful_roles.indices &&
                source.stateful_roles.forwarded_indices == expected &&
                (source.text.find("const u64 index2") != string::npos) == bool(expected & 4) &&
                (source.text.find("const u64 index4") != string::npos) == bool(expected & 16) &&
                (source.text.find("const u64 index6") != string::npos) == bool(expected & 64),
            name + ": incorrect wide index propagation\n" + source.text);
  }
  if (name == "read_record" || name == "update_fields" || name == "indexed_leaf")
    Require(source.address_fields.size() == 2, name + ": missing local fields");
  if (name == "indexed_leaf" || name == "read_record") {
    string text = source.text;
    std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
    const auto first = text.find("record3.field_0.load_le(s)");
    const auto last = text.find("record3.field_8.load_le(s)");
    Require(first < last && last != string::npos, name + ": wrong field reads\n" + source.text);
    if (name == "indexed_leaf") {
      const auto type = text.find("structInputElement3{u64address;"
                                  "abcd::native::GuestField<64>field_0{address};"
                                  "abcd::native::GuestField<16>field_8{address+8ull};};");
      const auto array = text.find("constabcd::native::AddressArray<16,InputElement3>array3{address3};");
      const auto record = text.find("constautorecord3=array3[index2];");
      Require(type < array && array < record && record < text.find("=record3.address;") &&
                  text.find("=record3.address;") < first && text.find("array3[") == text.rfind("array3[") &&
                  text.find("element3_address") == string::npos,
              name + ": expected a single typed element selection\n" + source.text);
    } else {
      Require(text.find("record3{{address3},{address3+8ull}};") < first &&
                  text.find("InputElement") == string::npos,
              name + ": unindexed fields changed representation\n" + source.text);
    }
  }
  if (!example.evidence.fields.empty()) {
    CheckFieldEvidence(example, source);
  } else if (name == "forest_sparse") {
    Require(source.addresses.reads == 2 && !source.addresses.writes &&
                source.indexed_accesses.empty() && source.address_fields.size() == 2,
            name + ": expected exactly two local fields");
    for (const auto& field : source.address_fields)
      Require(field.base == 1 && field.bits == 32 && field.loads == 1 && !field.stores &&
                  !field.index.width, name + ": changed local field evidence");
    Require(source.address_fields[0].displacement == 8 && source.address_fields[1].displacement == 12,
            name + ": replaced a local field with a callee observation");
  } else if (example.local.loads || example.local.stores) {
    const auto& expected = example.local;
    const auto mask = 1u << expected.base;
    Require(source.addresses.reads == (expected.loads ? mask : 0) &&
                source.addresses.writes == (expected.stores ? mask : 0) &&
                source.indexed_accesses.empty() && source.address_fields.size() <= 1,
            name + ": imported a downstream access into the local record");
    if (example.prefix || !layouts.empty() || !source.address_fields.empty()) {
      Require(source.address_fields.size() == 1, name + ": missing local prefix field");
      const auto& field = source.address_fields.front();
      Require(field.base == expected.base && field.displacement == expected.displacement &&
                  field.bits == expected.bits && field.loads == expected.loads &&
                  field.stores == expected.stores && field.index == expected.index,
              name + ": incorrect local field range or physical access counts");
    }
  } else if (name == "element_local" || name == "elements_local") {
    Require(source.addresses.reads == 2 && !source.addresses.writes &&
                source.address_fields.empty() && source.indexed_accesses.empty(),
            name + ": lost local access or imported remote fields");
  } else if (layouts.empty() || layouts.front().through_call)
    Require(!source.addresses.Registers() && source.address_fields.empty() &&
                source.indexed_accesses.empty(),
            name + ": callee layout incorrectly attributed to local memory accesses");
}

void CheckProjections(const string& name, const artifact::Source& source,
                      const std::map<string, std::size_t>& slots) {
  const auto& arguments = source.address_arguments;
  const auto& projections = source.argument_layouts;
  if (source.element_layouts.empty() && source.parameter_layouts.empty()) {
    Require(projections.empty(), name + ": projection survived a rejected layout");
    return;
  }
  if (name == "window_reference") {
    // Both slots belong to the same call. Skipping the first projection
    // must not renumber the second one's index into address_arguments.
    const auto target = slots.at("reference_slot");
    Require(source.stateful_calls.size() == 1 && source.stateful_calls[0].references == 2 &&
                source.stateful_calls[0].target == target && arguments.size() == 2 &&
                arguments[0].argument == 1 && arguments[1].argument == 5 &&
                source.address_steps == std::vector<artifact::AddressStep>{{0, target}, {1, target}} &&
                projections.size() == 1,
            name + ": reference filtering changed steps or removed a value argument");
    const auto& value = projections.front();
    Require(value.argument_index == 1 && value.target == target && !value.displacement &&
                !value.first_member && value.member_count == 1 && value.observed_members == 1 &&
                !value.elements,
            name + ": projected the reference instead of the by-value slot");
    return;
  }
  if (name == "reference_slot")
    Require(source.stateful_references == 2, name + ": expected a real reference to X1");
  Require(projections.size() == arguments.size(), name + ": missing or extra argument projection");
  for (std::size_t i = 0; i < projections.size(); ++i) {
    const auto& projection = projections[i];
    const auto& argument = arguments[i];
    const auto& layouts = source.parameter_layouts;
    const auto& elements = source.element_layouts;
    const auto layout = std::ranges::find(layouts, argument.base, &artifact::ParameterLayout::base);
    const auto element = std::ranges::find(elements, argument.base, &artifact::ElementLayout::base);
    Require((layout != layouts.end()) != (element != elements.end()),
            name + ": ambiguous parent for argument");
    const auto& members = layout != layouts.end() ? layout->members : element->members;
    Require(projection.argument_index == i && members && projection.observed_members &&
                projection.observed_members <= projection.member_count &&
                projection.first_member < members->size() &&
                projection.member_count <= members->size() - projection.first_member,
            name + ": invalid parent member slice");
    if (layout != layouts.end()) {
      const auto step = std::ranges::find(source.address_steps, i, &artifact::AddressStep::argument_index);
      Require(step != source.address_steps.end() && step->target == projection.target,
              name + ": projection and address step disagree");
    }
  }
  // Expectations are per physical edge, independent of the layout cached
  // for the target. In particular the target's anchor is not the argument delta.
  auto edge = [&](std::size_t index, const string& target, std::int64_t anchor,
                  std::size_t first, std::size_t count, std::size_t observed, bool elements = false) {
    const auto& actual = projections.at(index);
    Require(actual.target == slots.at(target) && actual.displacement == anchor &&
                actual.first_member == first && actual.member_count == count &&
                actual.observed_members == observed && actual.elements == elements,
            name + ": wrong argument layout for " + target + " at " + std::to_string(index));
  };
  if (name == "element_inherited" || name == "element_callees") {
    edge(0, name == "element_inherited" ? "read_record" : "indexed_leaf", 0, 0, 2, 2);
    edge(1, "indexed_leaf", 0, 0, 2, 2);
  } else if (name == "element_remapped") {
    edge(0, "element_callees", 0, 0, 2, 2, true);
  } else if (name == "window_word" || name == "window_half") {
    edge(0, "common_reads", 8, 0, 3, 2);
  } else if (name == "window_twice") {
    Require(arguments.size() == 2 && arguments[0].offset == 24 && arguments[1].offset == 32 &&
                arguments[0].displacement == 8 && arguments[1].displacement == 40,
            name + ": lost distinct actual arguments");
    edge(0, "common_reads", 8, 0, 3, 2);
    edge(1, "common_reads", 8, 3, 2, 2);
  } else if (name == "window_outer") {
    edge(0, "window_word", 0, 0, 3, 3);
  } else if (name == "reference_slot") {
    edge(0, "read_word", 0, 0, 1, 1);
    edge(1, "read_byte", 0, 0, 1, 1);
  } else if (name == "common_reads" || name == "element_reads") {
    edge(0, "read_word", 0, 0, 1, 1);
    edge(1, "read_wide", 0, 1, 1, 1);
  } else if (name == "outer") {
    edge(0, "ordinary", -16, 0, 2, 2);
  } else if (name == "ordinary") {
    edge(0, "shifted", 16, 0, 2, 2);
  } else if (name == "shifted") {
    edge(0, "read_record", 0, 0, 2, 2);
  } else if (name == "mixed_summary" || name == "mixed_reverse") {
    const auto array = name == "mixed_summary" ? 0u : 1u;
    edge(array, "element_reads", 0, 0, 2, 2, true);
    edge(1 - array, "read_word", 0, 0, 1, 1);
  } else if (name == "elements_union") {
    edge(0, "element_reads", 0, 0, 3, 2, true);
    edge(1, "element_offsets", 0, 1, 2, 2, true);
  } else if (name == "elements_union_tail") {
    edge(0, "elements_union", 0, 0, 3, 3, true);
  } else if (name == "prefix_translated") {
    edge(0, "prefix_extended", 24, 0, 2, 2, true);
  } else if (name == "prefix_extended") {
    edge(0, "prefix_header", 16, 0, 2, 2, true);
  } else if (name == "prefix_header") {
    edge(0, "element_words", 0, 0, 2, 2, true);
  } else if (name == "access_half") {
    edge(0, "read_half", 0, 0, 1, 1);
    edge(1, "write_half", 0, 0, 1, 1);
  }
}

void CheckForest(const string& name, const artifact::Source& source) {
  using Forest = std::vector<artifact::SubobjectLayout>;
  using Instances = std::vector<artifact::SubobjectInstance>;
  const auto& instances = source.subobject_instances;
  const auto header = source.text.find("#include \"abcd/native/guest_subobject.h\"");
  std::size_t declarations = 0;
  for (auto at = source.text.find("GuestSubobject<"); at != string::npos;
       at = source.text.find("GuestSubobject<", at + 1))
    ++declarations;
  Require(declarations == instances.size(), name + ": declaration count differs from metadata");
  if (instances.empty()) {
    Require(header == string::npos && source.text.find("GuestSubobject<") == string::npos,
            name + ": unexpected instance dependency");
  } else {
    Require(!source.subobjects.empty() && header < source.text.find("GuestSubobject<") &&
                header == source.text.rfind("#include \"abcd/native/guest_subobject.h\""),
            name + ": missing layout or guest subobject header");
    for (const auto* earlier : {"abcd/native/address_array.h", "abcd/native/guest_field.h"}) {
      const auto position = source.text.find(earlier);
      Require(position == string::npos || position < header, name + ": wrong view header order");
    }
  }
  if (name == "element_siblings") {
    Require(source.subobjects == Forest{{1, 8, 0, 2, {}, false, true}, {1, 20, 2, 2, {}, false, true}} &&
                instances == Instances{{20, 1, false}, {32, 0, false}},
            name + ": lost independent definitions or confused site and field order");
    return;
  }
  if (name == "element_prefixed") {
    Require(source.subobjects == Forest{{1, 8, 1, 2, {}, false, true}} &&
                instances == Instances{{28, 0, false}},
            name + ": leading field changed the child boundary");
    return;
  }
  if (name == "element_children") {
    Require(source.parameter_layouts.empty() && source.address_steps.empty() &&
                source.subobjects == Forest{{1, 8, 0, 2, {}, false, true}} &&
                instances == Instances{{20, 0, false}, {32, 0, false}} &&
                source.text.find("GuestSubobject<8> child6{element5_address};") != string::npos &&
                source.text.find("GuestSubobject<8> child9{element8_address};") != string::npos,
            name + ": conflated independent child addresses\n" + source.text);
    return;
  }
  if (source.parameter_layouts.empty()) {
    Require(source.subobjects.empty() && instances.empty(), name + ": unproven child layout");
    return;
  }
  if (!name.starts_with("forest_")) {
    if (std::ranges::none_of(source.argument_layouts, [](const auto& projection) {
          return projection.observed_members >= 2;
        }))
      Require(source.subobjects.empty(), name + ": single-field argument acquired a child");
    return;
  }
  const auto& projections = source.argument_layouts;
  const auto sites = [&](std::size_t count) {
    Require(projections.size() == count && source.address_steps.size() == count,
            name + ": lost a call when deciding subobject ownership");
    for (const auto& projection : projections)
      Require(projection.observed_members == 2 && !projection.elements,
              name + ": expected a two-member receiving layout");
  };
  Forest expected;
  Instances definitions;
  if (name == "forest_nested") {
    sites(4);
    expected = {{1, 4, 0, 2}, {1, 16, 2, 4}, {1, 20, 3, 3, 1}, {1, 24, 4, 2, 2}};
    definitions = {{8, 3, false}, {16, 1, false}, {24, 0, false}, {32, 2, false}};
  } else if (name == "forest_repeat") {
    sites(3);
    expected = {{1, 8, 0, 2}, {1, 20, 2, 2}};
    definitions = {{8, 0, false}, {16, 1, false}, {24, 0, false}};
  } else if (name == "forest_arms") {
    sites(2);
    expected = {{1, 8, 0, 2}};
    definitions = {{20, 0, true}, {36, 0, true}};
  } else if (name == "forest_inner_cross") {
    sites(3);
    expected = {{1, 4, 0, 4}};
    definitions = {{16, 0, false}};
  } else if (name == "forest_extended_cross") {
    sites(4);
  } else if (name == "forest_cross") {
    sites(2);
  } else if (name == "forest_same_start") {
    sites(3);
  } else {
    sites(1);
    if (name == "forest_sparse") expected = {{1, 8, 0, 3, {}, true}};
    if (name == "forest_address") expected = {{1, 8, 1, 2, {}, true}};
    if (name == "forest_reload" || name == "forest_prepared" || name == "forest_split")
      expected = {{1, 8, 0, 2}};
    if (name == "forest_reload") definitions = {{16, 0, true}};
    if (name == "forest_shift") {
      expected = {{1, 8, 0, 2}};
      definitions = {{0, 0, false}};
    }
  }
  Require(source.subobjects == expected, name + ": wrong subobject forest\n" + source.text);
  Require(instances == definitions, name + ": wrong definition offsets or views\n" + source.text);
  string text = source.text;
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
  // View indices are global, but each template argument is relative to
  // its parent. Declaration order follows the actual code, not tree order.
  for (const auto& instance : definitions) {
    const auto id = instance.offset / 4 + 1;
    const string child = "child" + std::to_string(id);
    string path;
    for (auto index = instance.view;;) {
      const auto& node = expected.at(index);
      const auto parent = node.parent ? expected.at(*node.parent).displacement : 0;
      path = std::to_string(node.displacement - parent) + (path.empty() ? "" : "," + path);
      if (!node.parent) break;
      index = *node.parent;
    }
    const string base = instance.reloaded ? "stack_8_value" + std::to_string(id - 1) : "address1";
    const string declaration = "constabcd::native::GuestSubobject<" + path + ">" + child +
                               "{" + base + "};";
    const auto at = text.find(declaration);
    const auto publish = text.find("s.x3=" + child + ".address;");
    const auto consume = text.find(child + ".address)");
    Require(at < publish && publish < consume && consume != string::npos &&
                text.find(declaration, at + 1) == string::npos,
            name + ": lost a definition, state write or call operand\n" + source.text);
    if (instance.reloaded) {
      // Both arms reload the same slot, but each consumes its own value.
      const auto load = text.find(base + (definitions.size() > 1 ? "=stack_8.load_le(s);"
                                          : "=s.load_le<64>(stack_8_address,true,false);"));
      Require(load < at && text.find('}', load) >= at &&
                  text.find('}', at + declaration.size()) > consume,
              name + ": escaped the reload's scope\n" + source.text);
    }
  }
  if (name == "forest_sparse") {
    const auto declaration = text.find("struct{u64address;abcd::native::GuestField<32>field_0;}"
                                       "child_8;abcd::native::GuestField<32>field_12;");
    const auto child = text.find("record1.child_8.field_0.load_le(s)");
    const auto gap = text.find("record1.field_12.load_le(s)");
    const auto address = text.find("member_8_address3=record1.child_8.address;");
    const string write = "s.x3=member_8_address3;";
    const auto publish = text.find(write);
    Require(declaration < child && child < gap && gap < address && address < publish &&
                publish != string::npos && text.find("member_8_address3)", publish + write.size()) != string::npos &&
                text.find("child_8.field_4") == string::npos &&
                text.find("child_8.field_8") == string::npos,
            name + ": moved a gap access into the child or lost address publication\n" + source.text);
  } else if (name == "forest_address") {
    Require(text.find("struct{u64address;}child_8;") != string::npos &&
                text.find("record1.field_0.load_le(s)") < text.find("record1.child_8.address") &&
                text.find("record1.child_8.address") != string::npos,
            name + ": address-only view invented local loads\n" + source.text);
  } else {
    Require(text.find("child_") == string::npos, name + ": rendered an unproven child");
    if (name == "forest_prepared") {
      const auto reload = text.find("member_8_address5=s.load_le<64>(");
      const auto publish = text.find("s.x3=member_8_address5;");
      Require(reload < publish && publish != string::npos &&
                  text.find("member_8_address5)", publish) != string::npos,
              name + ": reapplied the offset to a complete address\n" + source.text);
    }
  }
}

void CheckProjectionBounds() {
  using Types = artifact::ArgumentTypes;
  using Limit = std::numeric_limits<std::int64_t>;
  artifact::Source source{};
  source.address_arguments.push_back({0, 1, 0, 0, {}, true, false, false});
  source.parameter_layouts.push_back({0, 0, {}, std::make_shared<const Members>(
      Members{{Limit::min(), 8, true, false}, {Limit::max() - 1, 8, true, false}}), true});
  source.argument_layouts.push_back({0, 2, 0, 0, 2, 2, false, Limit::min()});
  auto view = Types::Project(source, 0);
  Require(view && view->At(1) == Types::Field{Limit::max() - 1, 8} &&
              !view->Follow(2, source, 0), "lost wide distance or accepted the wrong base");
  auto& edge = source.argument_layouts.front();
  edge.first_displacement = 0;
  Require(!Types::Project(source, 0), "translated offset overflowed");
  edge.first_displacement = Limit::min();
  edge.member_count = std::numeric_limits<std::size_t>::max();
  Require(!Types::Project(source, 0), "accepted an oversized member interval");
}

void Inspect(const string& image, const std::vector<Example>& examples, bool concurrent,
             bool reverse_first = false) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  std::shared_ptr<const Members> retained;
  std::shared_ptr<const Members> retained_elements;
  std::shared_ptr<const artifact::ElementSubobjects> retained_children;
  std::shared_ptr<const Members> retained_union;
  std::shared_ptr<const Members> retained_prefix;
  using Types = artifact::ArgumentTypes;
  std::optional<Types> context;
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
    std::map<string, std::size_t> slots;
    for (const auto& function : backend.Functions())
      Require(slots.emplace(string(function.name), slots.size()).second, "duplicate function");
    const auto& table = backend.Functions()[slots.at("writer_table")].exceptions;
    Require(table && table->verified && !table->routes.empty() &&
                !backend.Functions()[slots.at("writer_leaf")].exceptions,
            "writer exception-table control was not recognized");
    auto recover = [&](const Example& example) {
      auto result = backend.Recover(slots.at(example.symbol));
      if (example.rejected_call) {
        const auto* refusal = std::get_if<artifact::Failure>(&result);
        Require(refusal && refusal->reason == "unproven_callee" &&
                    refusal->offset == *example.rejected_call && refusal->stage == example.rejection_stage,
                example.symbol + ": expected rejection at the caller transfer, got " +
                    (refusal ? string(refusal->reason) + " at " + std::to_string(refusal->offset) +
                               " stage " + std::to_string(static_cast<int>(refusal->stage)) : "source"));
        return string(refusal->reason);
      }
      if (const auto* failure = std::get_if<artifact::Failure>(&result))
        throw std::runtime_error(example.symbol + ": " + string(failure->reason));
      auto& source = std::get<artifact::Source>(result);
      Check(example, source);
      CheckElements(example, source, slots);
      const auto& name = example.symbol;
      CheckProjections(name, source, slots);
      CheckForest(name, source);
      using Steps = std::vector<artifact::AddressStep>;
      if (name == "elements_read_write") {
        Require(source.stateful_calls.empty() && !source.store_bits && !source.stateful.result_bits &&
                source.text.find("return function_" + std::to_string(slots.at("element_update")) +
                                 "(s);") != string::npos,
                "mixed read/write paths must transfer state without inferring a write layout");
      } else if (name == "tail_pair_update" || name == "tail_writer_preindex" || name == "tail_writer_release") {
        const auto target = slots.at(name.substr(5));
        Require(source.stateful_calls.empty() && !source.store_bits && !source.stateful.result_bits &&
                    source.text.find("return function_" + std::to_string(target) + "(s);") != string::npos,
                name + ": tail must retain the complete state transfer");
      } else if (name == "raw_pair_gap" || name == "raw_chain_gap" || name == "split_single_gap") {
        const auto target = slots.at(name.substr(0, name.size() - 4));
        Require(source.stateful_calls.empty() && !source.store_bits && !source.stateful.result_bits &&
                    source.text.find("function_" + std::to_string(target) + "(s);") != string::npos,
                name + ": frame proof changed the state adapter");
      } else if (name == "optional_gap" || name == "local_gap") {
        Require(source.stateful_calls.size() == 1 && !source.stateful_calls.front().tail &&
                    source.stateful_calls.front().target ==
                        slots.at(name == "optional_gap" ? "optional_pair" : "local_then_read") &&
                    source.stateful_calls.front().offset == 12 && !source.store_bits,
                name + ": lost writer edge or inferred a definite write");
      } else if (name == "choice_gap") {
        Require(source.stateful_calls.size() == 1 && !source.stateful_calls.front().tail &&
                    source.stateful_calls.front().target == slots.at("choose_pair") &&
                    source.stateful_calls.front().offset == 12 && !source.store_bits,
                "branch writes must not become definite initialization");
        auto result = backend.Recover(slots.at("choose_pair"));
        const auto& choice = std::get<artifact::Source>(result);
        Require(choice.stateful_calls.size() == 2 && choice.stateful_calls[0].tail &&
                    choice.stateful_calls[1].tail &&
                    choice.address_arguments == std::vector<artifact::AddressArgument>{
                        {4, 3, 3, 0, {}, true, true, false}, {12, 3, 3, 16, {}, true, true, false}},
                "lost site-specific tail argument");
      } else if (name == "pair_before_link" || name == "pair_after_link") {
        Require(source.stateful_calls.size() == 1 && !source.stateful_calls.front().tail &&
                    source.stateful_calls.front().target == slots.at("tail_writer_pair") &&
                    source.stateful_calls.front().offset == 12 && !source.store_bits,
                name + ": lost pair call or inferred a definite scalar write");
      } else if (name == "call_writer_frame") {
        Require(source.stateful_calls.size() == 1 && !source.stateful_calls.front().tail &&
                    source.stateful_calls.front().offset == 8 &&
                    source.stateful_calls.front().target == slots.at("writer_middle") &&
                    source.stateful_calls.front().signature.inputs == 8 &&
                    source.address_arguments.empty() && !source.store_bits && !source.load_result,
                name + ": frame write must keep the original stateful call");
      } else if (name == "writer_outer" || name == "writer_middle" || name == "tail_writer_pair") {
        const auto target = slots.at(name == "tail_writer_pair" ? "writer_pair" :
                                     name == "writer_outer" ? "writer_middle" : "writer_leaf");
        Require(source.address_steps == Steps{{0, target}} &&
                    source.address_arguments == std::vector<artifact::AddressArgument>{
                        {0, 3, 3, 0, {}, true, true, false}} &&
                    source.forwarded_addresses.reads == 8 && source.forwarded_addresses.writes == 8 &&
                    source.field_extensions.empty() && source.field_updates.empty() &&
                    !source.store_bits && !source.load_result,
                name + ": lost writer roles or imported local memory operations");
        Require(source.stateful_calls.size() == 1 && source.stateful.inputs == 8 &&
                    source.stateful.wide_inputs == 8 && source.stateful.result_bits == 32 &&
                    source.stateful.result_register == 0 && !source.stateful_references &&
                    source.stateful_roles.addresses == 8 && !source.adapter_commits_result,
                name + ": incomplete stateful tail interface");
        const auto& call = source.stateful_calls.front();
        Require(call.offset == 0 && call.target == target && call.tail && !call.references &&
                    !call.adapter_commits_result && call.signature.inputs == 8 &&
                    call.signature.wide_inputs == 8 && call.signature.result_register == 0 &&
                    call.signature.result_bits == 32,
                name + ": incorrect writer call signature or publication");
      } else if (name == "relay_reads") {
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
    auto sweep = [&](bool reverse) {
      std::vector<string> texts(examples.size());
      for (std::size_t i = 0; i < examples.size(); ++i) {
        const auto index = reverse ? examples.size() - 1 - i : i;
        texts[index] = recover(examples[index]);
      }
      return texts;
    };
    if (concurrent) {
      // Race two readers on the same fresh backend, including its first
      // call-index construction. Neither thread owns a separate frontend.
      std::barrier start(2);
      auto reader = [&] {
        start.arrive_and_wait();
        return sweep(false);
      };
      auto other = std::async(std::launch::async, reader);
      const auto texts = reader();
      Require(other.get() == texts, "concurrent recovery changed source");
    } else {
      const auto cold = sweep(reverse_first);
      Require(sweep(!reverse_first) == cold, "cached recovery changed source");
    }
    const auto first = std::get<artifact::Source>(backend.Recover(slots.at("level0")));
    const auto last = std::get<artifact::Source>(backend.Recover(slots.at("level256")));
    retained = first.parameter_layouts.at(0).members;
    Require(retained == last.parameter_layouts.at(0).members, "copied members along the call chain");
    const auto indexed = std::get<artifact::Source>(backend.Recover(slots.at("element_reads")));
    retained_elements = indexed.element_layouts.at(0).members;
    const auto outer = std::get<artifact::Source>(backend.Recover(slots.at("elements_outer")));
    const auto tail = std::get<artifact::Source>(backend.Recover(slots.at("elements_tail")));
    Require(outer.element_layouts.at(0).members == tail.element_layouts.at(0).members,
            "copied element members along the call chain");
    const auto relay = std::get<artifact::Source>(backend.Recover(slots.at("elements_union_tail")));
    retained_union = relay.element_layouts.at(0).members;
    const auto container = std::get<artifact::Source>(backend.Recover(slots.at("prefix_translated")));
    retained_prefix = container.element_layouts.at(0).prefix;
    auto source = [&](const char* name) {
      return std::get<artifact::Source>(backend.Recover(slots.at(name)));
    };
    retained_children = source("children_bridge").element_layouts.at(0).subobjects;
    Require(retained_children &&
                source("children_tail").element_layouts.at(0).subobjects == retained_children &&
                source("children_shift").element_layouts.at(0).subobjects == retained_children,
            "forwarding copied or lost the element forest");
    Require(!source("children_union").element_layouts.at(0).subobjects &&
                !source("children_reverse").element_layouts.at(0).subobjects,
            "a heterogeneous union retained unproven child indices");
    for (const auto* name : {"children_subset", "children_subset_reverse"}) {
      const auto joined = source(name);
      const auto& children = joined.element_layouts.at(0).subobjects;
      Require(children && *children == artifact::ElementSubobjects{{8, 0, 2}} &&
                  joined.subobjects.empty() && joined.subobject_instances.empty(),
              string(name) + ": missing common child or imported a private sibling");
    }
    for (const auto* name : {"children_join", "children_join_reverse"}) {
      const auto joined = source(name);
      const auto& children = joined.element_layouts.at(0).subobjects;
      Require(children && *children == artifact::ElementSubobjects{{8, 1, 2}} &&
                  joined.subobjects.empty() && joined.subobject_instances.empty(),
              string(name) + ": common child lost or anchored at the leading field");
    }
    auto chain = Types::Project(source("window_chain"), 0);
    const auto middle = source("window_middle");
    const auto shared = source("common_reads");
    Require(chain && !chain->Follow(slots.at("common_reads"), shared, 0) &&
              !chain->Follow(slots.at("window_middle"), middle, 1),
            "accepted a different target or nonexistent argument");
    context = chain->Follow(slots.at("window_middle"), middle, 0);
    Require(context && context->Size() == 3 && middle.argument_layouts.at(0).member_count == 2 &&
                shared.parameter_layouts.at(0).members->size() == 2,
            "lost a grandparent field or mutated a shared callee");
    const auto wide = context->Follow(slots.at("common_reads"), shared, 1);
    Require(wide && wide->Size() == 1 && wide->At(0) == Types::Field{8, 64},
            "narrowing a sparse context did not select the actual field");
    auto half = Types::Project(source("window_half"), 0);
    auto other = Types::Project(source("window_twice"), 1);
    Require(half && half->At(1) == Types::Field{6, 16} && other && other->Size() == 2 &&
                other->At(1) == Types::Field{8, 64}, "call contexts crossed sites");
    const auto elements = Types::Project(source("elements_union"), 0);
    const auto read = elements ? elements->Follow(slots.at("element_reads"), indexed, 1) : std::nullopt;
    Require(read && read->Size() == 1 && read->At(0) == Types::Field{8, 64},
            "element type did not narrow to the concrete read");
    return 0;
  });
  if (const auto* failure = std::get_if<artifact::Failure>(&status))
    throw std::runtime_error("ELF rejected: " + string(failure->reason));
  Require(std::get<int>(status) == 0, "ELF visit failed");
  Require(context && context->At(0) == Types::Field{0, 32} && context->At(1) == Types::Field{4, 32} &&
              context->At(2) == Types::Field{8, 64} && !context->At(3),
          "argument types did not survive destruction of the backend");
  Require(retained && *retained == Members{{5, 8, true, false, {.sign_to_64 = true}}},
          "members must outlive the backend and the call index");
  Require(retained_children && *retained_children == artifact::ElementSubobjects{{8, 0, 2}},
          "invalid element forest after backend destruction");
  Require(retained_elements &&
              *retained_elements == Members{{0, 32, true, false}, {8, 64, true, false}},
          "element members must outlive the backend and the call index");
  Require(retained_union && *retained_union == Members{{0, 32, true, false},
                                                       {4, 32, true, false},
                                                       {8, 64, true, false}},
          "forwarded union must outlive its cached callees");
  Require(retained_prefix &&
              *retained_prefix == Members{{12, 64, true, false}, {32, 32, true, false}},
          "translated prefix must outlive its cached callees");
}
}  // namespace

int main() try {
  CheckProjectionBounds();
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
  Inspect(image, examples, false, true);
  Inspect(image, examples, true);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

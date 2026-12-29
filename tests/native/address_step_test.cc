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
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "abcd/artifact/frontend.h"
#include "abcd/native/address_array.h"
#include "cli_fixture.h"

namespace {
static_assert(abcd::native::FieldBase<-8, 12, 32>{4}.address == UINT64_MAX - 3);
static_assert(abcd::native::FieldBase<16, -8, 64>{UINT64_MAX}.address == 15);
static_assert(abcd::native::FieldBase<16, -8, 64>::field_offset == -8);
namespace artifact = abcd::artifact;
using cli_fixture::Require;
using std::string;
using Slots = std::map<string, std::size_t>;

struct Step {
  std::size_t argument_index;
  string target;
  std::int64_t anchor;
};

struct Example {
  string symbol, body;
  std::vector<artifact::AddressArgument> arguments;
  std::vector<Step> steps;
};

string Call(const string& prepare, const string& target) {
  return "str x30,[sp,#-16]!\n" + prepare + "\nbl " + target + "\nldr x30,[sp],#16\nret";
}

std::vector<Example> Examples() {
  const artifact::AddressIndex scaled{1, 32, false, 16};
  const artifact::AddressIndex signed_word{1, 32, true, 16};
  const artifact::AddressIndex record_index{2, 64, false, 64};
  return {
      // The first two wrappers inherit a layout at +24. Only the second
      // computes an address, and its own instruction adds just 16 bytes.
      {"forward", "b outer", {{0, 0, 0, 0, {}, true, false, false}}, {{0, "outer", 24}}},
      {"outer", Call("add x0,x0,#16", "middle"),
       {{8, 0, 0, 16, {}, true, false, false}}, {{0, "middle", 24}}},
      {"middle", Call("add x3,x0,#8", "leaf"),
       {{8, 3, 0, 8, {}, true, false, false}}, {{0, "leaf", 8}}},
      // The BL consumes a stateful signature. Only the B passes a derived
      // address to the reader. The two edges have distinct argument roles.
      {"call_scaled", Call("", "tail_scaled"),
       {{4, 0, 0, 0, {}, true, false, true}}, {{0, "tail_scaled", 0}}},
      {"call_signed", Call("", "tail_signed"),
       {{4, 0, 0, 0, {}, true, false, true}}, {{0, "tail_signed", 0}}},
      {"tail_scaled", "add x3,x0,w1,uxtw #4\nb leaf",
       {{4, 3, 0, 0, scaled, true, false, false}}, {{0, "leaf", 0}}},
      {"tail_signed", "add x3,x0,w1,sxtw #4\nb word_leaf",
       {{4, 3, 0, 0, signed_word, true, false, false}}, {{0, "word_leaf", 0}}},
      {"word_leaf", "ldr w0,[x3,#4]\nret", {}, {}},
      // Different interpretations of one byte must coexist in the caller
      // without modifying either leaf, even when recovered in reverse order.
      {"byte_choices", "cbz x2,1f\nmov x3,x0\nb signed_byte\n1: mov x3,x0\nb unsigned_byte",
       {{8, 3, 0, 0, {}, true, false, false}, {16, 3, 0, 0, {}, true, false, false}},
       {{0, "signed_byte", 0}, {1, "unsigned_byte", 0}}},
      {"signed_byte", "ldrsb w0,[x3,#4]\nret", {}, {}},
      {"unsigned_byte", "ldrb w0,[x3,#4]\nret", {}, {}},
      {"bare_word", "b word_leaf", {{0, 3, 3, 0, {}, true, false, false}}, {{0, "word_leaf", 0}}},
      // The two normal results have a common ABI, but the index extensions
      // disagree. Neither path proves a shared element layout.
      {"tail_conflict", "cbz x2,1f\nadd x3,x0,w1,uxtw #4\nb leaf\n"
                        "1: add x3,x0,w1,sxtw #4\nb leaf",
       {{8, 3, 0, 0, scaled, true, false, false},
        {16, 3, 0, 0, signed_word, true, false, false}}, {}},
      {"tail_scratch", "add x3,x9,w1,uxtw #4\nb leaf", {}, {}},
      {"tail_writer", "add x3,x0,w2,uxtw #4\nb writer",
       {{4, 3, 0, 0, {2, 32, false, 16}, false, true, false}}, {{0, "writer", 0}}},
      {"forward_index", "b indexed",
       {{0, 0, 0, 0, {}, true, false, true}}, {{0, "indexed", 8}}},
      {"indexed", Call("add x8,x0,w1,uxtw #4\nadd x3,x8,#8", "leaf"),
       {{12, 3, 0, 8, scaled, true, false, false}}, {{0, "leaf", 8}}},
      {"copied_index", "add x8,x0,w1,uxtw #4\nmov x9,x8\nmov x10,x9\nadd x3,x10,#8\n"
                       "cbz x2,1f\nmov x1,#9\nb 2f\n1: mov x1,#7\n2: b leaf",
       {{32, 3, 0, 8, scaled, true, false, false}}, {{0, "leaf", 8}}},
      {"truncated_index", "add x8,x0,w1,uxtw #4\nmov w9,w8\nadd x3,x9,#8\nb leaf", {}, {}},
      {"ambiguous_index", "cbz x2,1f\nadd x8,x0,w1,uxtw #4\nb 2f\n"
                          "1: add x8,x0,w1,sxtw #4\n2: mov x9,x8\nadd x3,x9,#8\nb leaf", {}, {}},
      {"indexed_byte", Call("add x8,x0,w1,sxtw #4\nadd x3,x8,#15", "byte_at_start"),
       {{12, 3, 0, 15, signed_word, true, false, false}}, {{0, "byte_at_start", 15}}},
      {"byte_at_start", "ldrb w0,[x3]\nret", {}, {}},
      {"indexed_half", Call("add x8,x0,w1,uxtw #4\nadd x3,x8,#14", "half_at_start"),
       {{12, 3, 0, 14, scaled, true, false, false}}, {{0, "half_at_start", 14}}},
      {"half_at_start", "ldrh w0,[x3]\nret", {}, {}},
      {"indexed_container", Call("add x8,x0,w1,uxtw #4\nadd x3,x8,#8", "word_leaf"),
       {{12, 3, 0, 8, scaled, true, false, false}}, {{0, "word_leaf", 8}}},
      {"full_width", Call("add x8,x0,x1,sxtx #4\nadd x3,x8,#8", "leaf"),
       {{12, 3, 0, 8, {1, 64, false, 16}, true, false, false}}, {{0, "leaf", 8}}},
      {"spilled", "sub sp,sp,#32\nstr x30,[sp,#16]\nstr x0,[sp,#8]\nstr w1,[sp,#4]\n"
                  "ldr x8,[sp,#8]\nldr w9,[sp,#4]\nadd x8,x8,x9,lsl #4\nadd x3,x8,#8\n"
                  "bl leaf\nldr x30,[sp,#16]\nadd sp,sp,#32\nret",
       {{32, 3, 0, 8, scaled, true, false, false}}, {{0, "leaf", 8}}},
      // Both child addresses consume one actual element. The second variant
      // must use the loaded base even when its static origin is still X0.
      {"indexed_record", "add x8,x0,x2,lsl #6\nldr w9,[x8]\nldr x10,[x8,#8]\n"
                         "ldr w11,[x8,#24]\nldr x12,[x8,#32]\nadd x1,x8,#8\nadd x0,x8,#24\nb children",
       {{28, 0, 0, 24, record_index, true, false, false},
        {28, 1, 0, 8, record_index, true, false, false}},
       {{0, "children", 0}, {1, "children", 0}}},
      {"indexed_children", "add x8,x0,x2,lsl #6\nadd x1,x8,#8\nadd x0,x8,#24\nb children",
       {{12, 0, 0, 24, record_index, true, false, false},
        {12, 1, 0, 8, record_index, true, false, false}},
       {{0, "children", 0}, {1, "children", 0}}},
      {"reloaded_children", "sub sp,sp,#16\nstr x0,[sp,#8]\nldr x9,[sp,#8]\n"
                            "add x8,x9,x2,lsl #6\nadd x1,x8,#8\nadd x0,x8,#24\n"
                            "add sp,sp,#16\nb children",
       {{28, 0, 0, 24, record_index, true, false, false},
        {28, 1, 0, 8, record_index, true, false, false}},
       {{0, "children", 0}, {1, "children", 0}}},
      {"spilled_children", "sub sp,sp,#16\nadd x9,x0,x2,lsl #6\nstr x9,[sp,#8]\n"
                           "ldr x8,[sp,#8]\nadd x1,x8,#8\nadd x0,x8,#24\n"
                           "add sp,sp,#16\nb children",
       {{28, 0, 0, 24, record_index, true, false, false},
        {28, 1, 0, 8, record_index, true, false, false}},
       {{0, "children", 0}, {1, "children", 0}}},
      {"children", "ldr x2,[x1]\nldr x3,[x1,#32]\nldr w4,[x0]\nldr x5,[x0,#8]\n"
                   "add x0,x4,x5\nret", {}, {}},
      // Only the middle store reaches the reload. All three compute the
      // same expression and touch the same bytes in the same SP epoch.
      {"replaced_member", Call("add x8,x0,#8\nstr x8,[sp,#8]\n"
                               "add x9,x0,#8\nstr x9,[sp,#8]\nldr x3,[sp,#8]\n"
                               "add x10,x0,#8\nstr x10,[sp,#8]", "leaf"),
       {{32, 3, 0, 8, {}, true, false, false}}, {{0, "leaf", 8}}},
      {"copied_member", Call("add x8,x0,#8\nstr x8,[sp,#8]\nldr x9,[sp,#8]\nmov x3,x9", "leaf"),
       {{20, 3, 0, 8, {}, true, false, false}}, {{0, "leaf", 8}}},
      {"member_loop", Call("add x8,x0,#8\nstr x8,[sp,#8]\n1: sub x2,x2,#1\n"
                           "cbnz x2,1b\nldr x3,[sp,#8]", "leaf"),
       {{24, 3, 0, 8, {}, true, false, false}}, {{0, "leaf", 8}}},
      {"member_chain", Call("add x8,x0,#8\nstr x8,[sp,#8]\nldr x9,[sp,#8]\n"
                            "str x9,[sp,#8]\nldr x3,[sp,#8]", "leaf"),
       {{24, 3, 0, 8, {}, true, false, false}}, {{0, "leaf", 8}}},
      {"member_loop_loss", Call("add x8,x0,#8\nstr x8,[sp,#8]\n1: ldr x3,[sp,#8]\n"
                                "str x4,[sp,#8]\nsub x2,x2,#1\ncbnz x2,1b", "leaf"), {}, {}},
      {"narrow_copy", Call("add x8,x0,#8\nstr x8,[sp,#8]\nldr x9,[sp,#8]\nmov w3,w9", "leaf"),
       {}, {}},
      {"narrow_slot", Call("add x8,x0,#8\nstr w8,[sp,#8]\nldr w3,[sp,#8]", "leaf"), {}, {}},
      {"spilled_element", Call("add x8,x0,w1,uxtw #4\nstr x8,[sp,#8]\nldr x3,[sp,#8]", "leaf"),
       {{16, 3, 0, 0, scaled, true, false, false}}, {{0, "leaf", 0}}},
      {"spilled_field", Call("add x8,x0,w1,uxtw #4\nstr x8,[sp,#8]\nldr x9,[sp,#8]\n"
                             "add x3,x9,#8", "leaf"),
       {{20, 3, 0, 8, scaled, true, false, false}}, {{0, "leaf", 8}}},
      {"spilled_field_copy", Call("add x8,x0,w1,uxtw #4\nstr x8,[sp,#8]\nldr x9,[sp,#8]\n"
                                  "mov x10,x9\nadd x3,x10,#8", "leaf"),
       {{24, 3, 0, 8, scaled, true, false, false}}, {{0, "leaf", 8}}},
      {"spilled_field_partial", Call("add x8,x0,w1,uxtw #4\nstr x8,[sp,#8]\nstr w2,[sp,#8]\n"
                                     "ldr x9,[sp,#8]\nadd x3,x9,#8", "leaf"), {}, {}},
      {"spilled_field_conflict", Call("add x8,x0,w1,uxtw #4\nstr x8,[sp,#8]\ncbz x2,1f\n"
                                      "str x2,[sp,#8]\n1: ldr x9,[sp,#8]\nadd x3,x9,#8", "leaf"), {}, {}},
      {"spilled_short", Call("add x8,x0,w1,uxtw #2\nstr x8,[sp,#8]\nldr x3,[sp,#8]", "leaf"),
       {{16, 3, 0, 0, {1, 32, false, 4}, true, false, false}}, {}},
      // Equal addresses at a join do not make the shared definition immutable.
      {"same_phi", "cbz x2,1f\nadd x3,x0,#8\nb 2f\n1: add x3,x0,#8\n2: b leaf",
       {{16, 3, 0, 8, {}, true, false, false}}, {{0, "leaf", 8}}},
      {"split_offset", Call("add x8,x0,#4\nadd x3,x8,#4", "leaf"),
       {{12, 3, 0, 8, {}, true, false, false}}, {{0, "leaf", 8}}},
      {"negative", Call("sub x3,x0,#8", "leaf"),
       {{8, 3, 0, -8, {}, true, false, false}}, {{0, "leaf", -8}}},
      {"negative_split", Call("sub x8,x0,#4\nsub x3,x8,#4", "leaf"),
       {{12, 3, 0, -8, {}, true, false, false}}, {{0, "leaf", -8}}},
      {"negative_reload", Call("sub x8,x0,#8\nstr x8,[sp,#8]\nldr x3,[sp,#8]", "leaf"),
       {{16, 3, 0, -8, {}, true, false, false}}, {{0, "leaf", -8}}},
      {"before_member", Call("add x0,x0,#16", "negative"),
       {{8, 0, 0, 16, {}, true, false, false}}, {{0, "negative", 8}}},
      {"two_sites", "cbz x2,1f\nadd x3,x0,#8\nb leaf\n1: add x3,x0,#8\nb other_leaf",
       {{8, 3, 0, 8, {}, true, false, false}, {16, 3, 0, 8, {}, true, false, false}},
       {{0, "leaf", 8}, {1, "other_leaf", 8}}},
      {"conflict", "cbz x2,1f\nadd x3,x0,#8\nb leaf\n1: add x3,x0,#16\nb leaf",
       {{8, 3, 0, 8, {}, true, false, false}, {16, 3, 0, 16, {}, true, false, false}}, {}},
      {"short_stride", "add x3,x0,w1,uxtw #2\nb leaf",
       {{4, 3, 0, 0, {1, 32, false, 4}, true, false, false}}, {}},
      {"narrowed", "mov w3,w0\nb leaf", {}, {}},
      {"write_tail", "b writer", {{0, 3, 3, 0, {}, false, true, false}}, {{0, "writer", 0}}},
      {"writer", "str x1,[x3]\nret", {}, {}},
      {"leaf", "ldr x0,[x3]\nret", {}, {}},
      {"other_leaf", "ldr x0,[x3]\nret", {}, {}},
  };
}

string Assemble(const std::vector<Example>& examples, bool big) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("steps.S");
  out << ".text\n";
  for (const auto& example : examples) {
    const auto& name = example.symbol;
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << example.body << "\n.size " << name << ",.-" << name << '\n';
  }
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           big ? "-mbig-endian" : "-mlittle-endian",
                           "-c", "steps.S", "-o", "steps.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static",
                           "-Ttext=0x400000", "-e", "forward", "-o", "sample", "steps.o"});
  return cli_fixture::Read("sample");
}

void CheckRendering(const string& name, const artifact::Source& source, const Slots& slots, bool big) {
  string text = source.text;
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
  auto ordered = [&](std::initializer_list<string> fragments) {
    std::size_t cursor = 0;
    for (const auto& fragment : fragments) {
      const auto at = text.find(fragment, cursor);
      Require(at != string::npos, name + ": missing or misplaced " + fragment + "\n" + source.text);
      cursor = at + fragment.size();
    }
  };
  const auto read = "read_" + std::to_string(slots.at("leaf")) + "(s,";
  const auto effect = "effect_" + std::to_string(slots.at("middle")) + "(s,";
  if (name == "indexed_record") {
    // The caller never reads byte 40, even though the outer callee does.
    Require(source.address_fields.size() == 4 && source.subobject_instances.empty() &&
                source.subobjects == std::vector<artifact::SubobjectLayout>{
                    {0, 8, 1, 4, {}, true}, {0, 24, 2, 2, 0, true}},
            name + ": wrong indexed child ownership\n" + source.text);
    const string load = big ? ".load_be(s)" : ".load_le(s)";
    ordered({"structInputElement0{u64address;", "GuestField<32>field_0{address};",
             "struct{u64address;", "GuestField<64>field_0{address};",
             "struct{u64address;", "GuestField<32>field_0{address};",
             "GuestField<64>field_8{address+8ull};", "}child_16{address+16ull};",
             "}child_8{address+8ull};", "constabcd::native::AddressArray<64,InputElement0>array0{address0};",
             "constautorecord0=array0[index2];", "=record0.address;",
             "record0.field_0" + load, "record0.child_8.field_0" + load,
             "record0.child_8.child_16.field_0" + load, "record0.child_8.child_16.field_8" + load,
             "member_8_address6=record0.child_8.address;", "s.x1=member_8_address6;",
             "member_24_address7=record0.child_8.child_16.address;", "s.x0=member_24_address7;",
             "effect_" + std::to_string(slots.at("children")) +
                 "(s,member_24_address7,member_8_address6)"});
    Require(text.find("array0[") == text.rfind("array0[") &&
                text.find("element0_address") == string::npos && text.find("field_32") == string::npos,
            name + ": duplicate index or imported callee field\n" + source.text);
    return;
  }
  if (name == "indexed_children" || name == "reloaded_children" || name == "spilled_children") {
    const bool reload = name != "indexed_children";
    const bool spilled = name == "spilled_children";
    const string element = reload ? "element4_address" : "element1_address";
    const string outer = reload ? "child5" : "child2";
    const string inner = reload ? "child6" : "child3";
    Require(source.subobjects == std::vector<artifact::SubobjectLayout>{
                {0, 8, 0, 4, {}, false}, {0, 24, 1, 2, 0, false}} &&
                source.subobject_instances == std::vector<artifact::SubobjectInstance>{
                    {reload ? 16u : 4u, 0, reload}, {reload ? 20u : 8u, 1, reload}} &&
                source.address_fields.empty() && source.uses_local_address_array == (reload && !spilled) &&
                text.find("InputElement") == string::npos,
            name + ": incorrect indexed address instances");
    ordered({"#include\"abcd/native/address_array.h\"", "#include\"abcd/native/guest_subobject.h\"",
             "constu64" + element + "=",
             spilled ? (big ? "s.load_be<64>(stack_8_address," : "s.load_le<64>(stack_8_address,")
                 : reload ? "abcd::native::AddressArray<64>{stack_8_value3}[index2];" : "array0[index2];",
             "s.x8=" + element + ";",
             "constabcd::native::GuestSubobject<8>" + outer + "{" + element + "};",
             "s.x1=" + outer + ".address;",
             "constabcd::native::GuestSubobject<8,16>" + inner + "{" + element + "};",
             "s.x0=" + inner + ".address;",
             "effect_" + std::to_string(slots.at("children")) + "(s," + inner + ".address," +
                 outer + ".address)"});
    if (spilled) {
      ordered({"element2_address=array0[index2];", "s.x9=element2_address;",
               "stack_8_address,element2_address,", "constu64" + element + "="});
      Require(text.find("array0[index2]") == text.rfind("array0[index2]"), name + ": repeated element");
    } else if (reload) {
      ordered({big ? "stack_8_value3=s.load_be<64>(" : "stack_8_value3=s.load_le<64>(",
               "constu64" + element + "="});
      Require(text.find("array0[index2]") == string::npos, name + ": skipped the reload");
    }
    return;
  }
  Require(source.subobject_instances.empty() && text.find("guest_subobject.h") == string::npos &&
              text.find("GuestSubobject<") == string::npos,
          name + ": invented a child for an unproved or single-field address");
  if (name == "call_scaled" || name == "call_signed" ||
      name == "tail_scaled" || name == "tail_signed") {
    const bool outer = name.starts_with("call_");
    const bool sign = name.ends_with("_signed");
    const auto bits = sign ? 32u : 64u;
    auto signature = [&](const artifact::ScalarInterface& actual) {
      return actual.inputs == 3 && actual.wide_inputs == 1 && actual.result_bits == bits &&
             actual.result_register == 0;
    };
    Require(signature(source.stateful) && !source.stateful_references &&
                source.adapter_commits_result == !outer && !source.scalar.result_bits && !source.load_result &&
                source.stateful_roles.addresses == 1 && source.stateful_roles.indices == 2 &&
                !source.addresses.Registers() && source.indexed_accesses.empty(),
            name + ": wrong stateful reader boundary");
    const auto& shape = source.parameter_layouts.at(0);
    const artifact::AddressIndex term{1, 32, sign, 16};
    const artifact::AddressMembers members{{sign ? 4 : 0, bits, true, false}};
    Require(source.parameter_layouts.size() == 1 && shape.index == term && shape.members &&
                *shape.members == members && !shape.combined, name + ": lost indexed member");
    if (outer) {
      const auto target = slots.at(sign ? "tail_signed" : "tail_scaled");
      const auto& site = source.stateful_calls.at(0);
      Require(source.stateful_calls.size() == 1 && site.target == target && site.offset == 4 &&
                  !site.tail && !site.references && site.adapter_commits_result &&
                  signature(site.signature) && source.forwarded_addresses.reads == 1 &&
                  source.forwarded_addresses.indexed == 1, name + ": wrong BL summary");
      ordered({"s.x30=", "result=effect_" + std::to_string(target) + "(s,address0,index1);",
               "s.x0=result;", big ? "s.load_be<64>" : "s.load_le<64>", "returnresult;"});
    } else {
      Require(source.stateful_calls.empty() && !source.forwarded_addresses.Registers() &&
                  text.find("s.x30=") == string::npos, name + ": invented tail effect");
      const auto target = slots.at(sign ? "word_leaf" : "leaf");
      ordered({"AddressArray<16>array0{address0}", "constu64element1_address=array0[", "index1",
               "s.x3=element1_address;", "returnread_" + std::to_string(target) + "(s,element1_address);",
               "s.x0=effect_" + std::to_string(slots.at(name)) + "(s,s.x0,u32(s.x1));"});
    }
  } else if (name == "middle") {
    ordered({"constu64member_8_address2=", "+8ull;", "s.x3=member_8_address2;", "s.x30=",
             read + "member_8_address2)"});
  } else if (name == "before_member") {
    ordered({"FieldBase<16,-8,64>field_base2{address0};", "s.x0=field_base2.address;",
             "effect_" + std::to_string(slots.at("negative")) + "(s,field_base2.address)"});
  } else if (name == "negative_reload") {
    const string load = big ? "s.load_be<64>" : "s.load_le<64>";
    ordered({"constu64prior_address2=", "-8ull;", "constu64prior_address4=" + load,
             "s.x3=prior_address4;", read + "prior_address4)"});
    Require(text.find("FieldBase<") == string::npos, "reloaded pointer bypassed physical memory");
  } else if (name == "negative") {
    ordered({"FieldBase<-8,0,64>field_base2{address0};", "s.x3=field_base2.address;",
             read + "field_base2.address)"});
  } else if (name == "outer") {
    ordered({"constabcd::native::FieldBase<16,8,64>field_base2{address0};",
             "s.x0=field_base2.address;", "s.x30=", effect + "field_base2.address)"});
    Require(text.find("member_24_") == string::npos, "composed displacement used locally");
  } else if (name == "indexed_byte" || name == "indexed_half") {
    const bool byte = name == "indexed_byte";
    const string helper = "read_" + std::to_string(slots.at(byte ? "byte_at_start" : "half_at_start"));
    ordered({"constu64element2_address=", byte ? "ElementField<15,8>" : "ElementField<14,16>",
             "element_field3{element2_address};", "s.x3=element_field3.address;",
             helper + "(s,element_field3.address)"});
  } else if (name == "indexed_container") {
    Require(text.find("ElementField<") == string::npos, "callee adds four more bytes to the argument");
    ordered({"constabcd::native::FieldBase<8,4,32>field_base3{element2_address};", "s.x3=field_base3.address;",
             "read_" + std::to_string(slots.at("word_leaf")) + "(s,field_base3.address)"});
  } else if (name == "copied_index") {
    ordered({"constu64element1_address=array0[index1];", "s.x8=element1_address;",
             "s.x9=element1_address;", "s.x10=element1_address;",
             "ElementField<8,64>element_field4{element1_address};",
             "s.x3=element_field4.address;", "if(", read + "element_field4.address)"});
    Require(text.find("array0[index1]") == text.rfind("array0[index1]"), name + ": repeated selection");
  } else if (name == "indexed" || name == "full_width") {
    ordered({"AddressArray<16>array0{address0}", "constu64element2_address=array0[index1];",
             "s.x8=element2_address;",
             "constabcd::native::ElementField<8,64>element_field3{element2_address};", "s.x3=element_field3.address;",
             "s.x30=", read + "element_field3.address)"});
  } else if (name == "spilled") {
    const string load = big ? "s.load_be<" : "s.load_le<";
    ordered({"stack_24_value5=" + load + "64>", "stack_28_value6=", load + "32>",
             "constu64element7_address=abcd::native::AddressArray<16>{stack_24_value5}[stack_28_value6];",
             "s.x8=element7_address;",
             "constabcd::native::ElementField<8,64>element_field8{element7_address};", "s.x3=element_field8.address;",
             "s.x30=", read + "element_field8.address)", load + "64>"});
    const auto element = text.find("constu64element7_address=");
    const auto definition = text.substr(element, text.find(';', element) - element);
    Require(text.find("#include\"abcd/native/address_array.h\"") != string::npos &&
                text.find(load + "32>") == text.rfind(load + "32>") &&
                definition.find("stack_24_value5") != string::npos &&
                definition.find("stack_28_value6") != string::npos &&
                text.find("array0[index1]") == string::npos,
            "entry operands bypassed stack reloads\n" + source.text);
  } else if (name == "spilled_field" || name == "spilled_field_copy") {
    const string store = big ? "s.store_be<64>" : "s.store_le<64>";
    const string load = big ? "s.load_be<64>" : "s.load_le<64>";
    const string field = name == "spilled_field" ? "element_field5" : "element_field6";
    ordered({"constu64element2_address=array0[index1];", store + "(stack_8_address,element2_address,",
             "constu64element4_address=" + load + "(stack_8_address,", "s.x9=element4_address;",
             "ElementField<8,64>" + field + "{element4_address};", "s.x3=" + field + ".address;",
             read + field + ".address)"});
    Require(text.find("array0[index1]") == text.rfind("array0[index1]"), name + ": repeated index");
  } else if (name == "member_loop" || name == "member_chain") {
    const auto count = name == "member_loop" ? 1u : 2u;
    const string store = count == 2 ? (big ? "stack_8.store_be(s," : "stack_8.store_le(s,")
                                    : (big ? "s.store_be<64>(stack_8_address," : "s.store_le<64>(stack_8_address,");
    const string load = count == 2 ? (big ? "stack_8.load_be(s)" : "stack_8.load_le(s)")
                                   : (big ? "s.load_be<64>(stack_8_address," : "s.load_le<64>(stack_8_address,");
    const string end = count == 2 ? ");" : ",";
    Require(source.frame_slots.size() == 1 && source.frame_slots.front().loads == count &&
                source.frame_slots.front().stores == count, name + ": incorrect load or store count");
    ordered({"constu64member_8_address2=", "+8ull;", store + "member_8_address2" + end,
             "constu64member_8_address6=" + load, "s.x3=member_8_address6;",
             "s.x30=", read + "member_8_address6)"});
    if (count == 2)
      ordered({store + "member_8_address2" + end, "constu64member_8_address4=" + load,
               store + "member_8_address4" + end, "constu64member_8_address6=" + load});
  } else if (name == "replaced_member" || name == "copied_member" || name == "spilled_element") {
    const string store = big ? "s.store_be<64>(stack_8_address," : "s.store_le<64>(stack_8_address,";
    const string load = big ? "s.load_be<64>(stack_8_address," : "s.load_le<64>(stack_8_address,";
    const auto& frame = source.frame_slots;
    Require(frame.size() == 1 && frame.front().offset == -8 && frame.front().bits == 64 &&
                frame.front().loads == 1 && frame.front().stores == (name == "replaced_member" ? 3u : 1u),
            name + ": incorrect physical slot counts");
    Require(text.find(load) != string::npos && text.find(load) == text.rfind(load),
            name + ": expected one physical reload\n" + source.text);
    if (name == "replaced_member") {
      ordered({store, "constu64member_8_address4=", "+8ull;", "s.x9=member_8_address4;",
               store + "member_8_address4,", "constu64member_8_address6=" + load,
               "s.x3=member_8_address6;", store, "s.x30=", read + "member_8_address6)"});
      Require(text.find("member_8_address2") == string::npos &&
                  text.find("member_8_address7") == string::npos,
              "marked a killed or later store\n" + source.text);
    } else if (name == "copied_member") {
      ordered({"constu64member_8_address2=", "+8ull;", store + "member_8_address2,",
               "constu64member_8_address4=" + load, "s.x9=member_8_address4;"});
      const bool separate = text.find("constu64member_8_address5=") != string::npos;
      const string argument = separate ? "member_8_address5" : "member_8_address4";
      const string copy = separate ? "constu64member_8_address5=member_8_address4;" : "";
      ordered({"s.x9=member_8_address4;", copy, "s.x3=" + argument + ";", "s.x30=",
               read + argument + ")"});
    } else {
      ordered({"constu64element2_address=", "array0[index1]", "s.x8=element2_address;",
               store + "element2_address,", "constu64element4_address=" + load,
               "s.x3=element4_address;", "s.x30=", read + "element4_address)"});
      Require(text.find("array0[index1]") == text.rfind("array0[index1]"),
              "recomputed the element instead of using its reload\n" + source.text);
    }
  } else if (name != "two_sites") {
    Require(text.find("FieldBase<") == string::npos, name + ": unproved field base\n" + source.text);
    Require(text.find("member_") == string::npos && text.find("constu64element") == string::npos,
            name + ": named an unproved definition\n" + source.text);
  }
}

void Check(const Example& example, const artifact::Source& source, const Slots& slots, bool big) {
  const auto& name = example.symbol;
  Require(source.address_arguments == example.arguments, name + ": unexpected call arguments");
  Require(source.address_steps.size() == example.steps.size(), name + ": wrong step count");
  for (const auto& expected : example.steps) {
    const auto step = std::ranges::find(source.address_steps, expected.argument_index,
                                        &artifact::AddressStep::argument_index);
    Require(step != source.address_steps.end() && step->target == slots.at(expected.target),
            name + ": missing direct target");
    const auto& argument = source.address_arguments.at(step->argument_index);
    const auto& layouts = source.parameter_layouts;
    const auto shape = std::ranges::find(layouts, argument.base, &artifact::ParameterLayout::base);
    Require(shape != layouts.end() && shape->through_call && shape->displacement == expected.anchor,
            name + ": incorrect composed layout");
  }
  if (name == "byte_choices" || name == "signed_byte" || name == "unsigned_byte") {
    const bool caller = name == "byte_choices";
    const artifact::AddressMembers members{
        {4, 8, true, false, {.sign_to_32 = name != "unsigned_byte", .zero_to_32 = name != "signed_byte"}}};
    Require(source.parameter_layouts.size() == 1, name + ": missing byte layout");
    const auto& shape = source.parameter_layouts.front();
    Require(shape.base == (caller ? 0u : 3u) && shape.displacement == 0 &&
                shape.through_call == caller && !shape.combined && shape.members &&
                *shape.members == members && source.address_fields.empty() &&
                source.field_extensions.empty() && source.field_updates.empty(),
            name + ": leaked or lost single-byte interpretation");
  }
  if (name == "bare_word") {
    Require(source.load_result == 0 && source.load_bits == 32 && !source.stateful.result_bits &&
                source.stateful_calls.empty() &&
                source.text.find("return read_" + std::to_string(slots.at("word_leaf")) +
                                 "(s, address3);") != string::npos, "lost bare reader");
  } else if (name == "tail_conflict") {
    Require(source.stateful.inputs == 7 && source.stateful.wide_inputs == 5 &&
                source.stateful.result_bits == 64 && source.stateful_calls.empty() &&
                !source.load_result && source.adapter_commits_result,
            "conflicting layouts must not erase the proven machine interface");
  } else if (name == "tail_scratch" || name == "tail_writer") {
    Require(!source.stateful.result_bits && !source.load_result && !source.store_bits &&
                source.stateful_calls.empty(), name + ": invented a callable signature");
  }
  if (name == "forward_index" || name == "spilled_element") {
    const artifact::AddressIndex inherited{1, 32, false, 16};
    Require(source.parameter_layouts.front().index == inherited, "lost downstream stride");
  }
  if (example.steps.empty() && !example.arguments.empty())
    Require(source.parameter_layouts.empty(), name + ": conflicting layout survived");
  CheckRendering(name, source, slots, big);
}

using Sources = std::map<string, string>;
Sources Inspect(const string& image, const std::vector<Example>& examples, bool big, bool parallel) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  Sources sources;
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
    const auto order = big ? artifact::ByteOrder::kBig : artifact::ByteOrder::kLittle;
    Require(backend.Describe().order == order, "wrong ELF byte order");
    Slots slots;
    for (const auto& function : backend.Functions())
      Require(slots.emplace(string(function.name), slots.size()).second, "duplicate function");
    auto sweep = [&](bool reverse) {
      Sources texts;
      for (std::size_t i = 0; i < examples.size(); ++i) {
        const auto& example = examples[reverse ? examples.size() - 1 - i : i];
        auto result = backend.Recover(slots.at(example.symbol));
        if (const auto* failure = std::get_if<artifact::Failure>(&result))
          throw std::runtime_error(example.symbol + ": " + string(failure->reason));
        auto& source = std::get<artifact::Source>(result);
        Check(example, source, slots, big);
        texts.emplace(example.symbol, std::move(source.text));
      }
      return texts;
    };
    if (parallel) {
      std::barrier start(2);
      auto reader = [&] {
        start.arrive_and_wait();
        return sweep(false);
      };
      auto other = std::async(std::launch::async, reader);
      sources = reader();
      Require(other.get() == sources, "concurrent recovery changed source");
    } else {
      sources = sweep(false);
      Require(sweep(true) == sources, "warm recovery changed source");
    }
    return 0;
  });
  if (const auto* failure = std::get_if<artifact::Failure>(&status))
    throw std::runtime_error("ELF rejected: " + string(failure->reason));
  Require(std::get<int>(status) == 0 && sources.size() == examples.size(), "incomplete ELF visit");
  return sources;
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
    const auto first = Inspect(image, examples, big, false);
    Require(Inspect(image, examples, big, true) == first, "thread-dependent source");
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

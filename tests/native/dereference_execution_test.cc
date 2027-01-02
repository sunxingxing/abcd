// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "quality/contract.h"
#include "abcd/artifact/return_uses.h"

#include <array>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;
using std::to_string;

// Link the writable window at a known guest address. Pointers can then be
// compared as actual register and memory values, including after a reload.
constexpr std::uint64_t base = 0x40000;
constexpr std::array<std::uint64_t, 10> registers{
    0xabcdef0123456701, 0xfedcba988123fe81, 0x76543210ffffffff, base,
    0xfedcba9800000001, base + 96, 66, 77, 88, 3};
constexpr std::array<std::uint64_t, 16> memory{
    base + 64, base + 80, 2, 3, 4, 5, 6, 7, base + 96, 0x8192839485968798,
    0x9182938495869788, 0x0123456789abcdef, 0xfedcba9887654321,
    0x1122334455667788, 0x90abcdef11223344, 0xaabbccddeeff0011};
constexpr auto register_bytes = (registers.size() + 1) * 8;  // X0-X9 and X30.
constexpr auto record_bytes = register_bytes + memory.size() * 8;
// Only framed probes reserve [112,128). Both possible pointees end before it.
constexpr auto entry_sp = base + memory.size() * 8;
constexpr auto spill_slot = entry_sp - 16;
static_assert(spill_slot % 16 == 0 && base + 96 + 16 <= spill_slot);

struct Step {
  const char* access;
  const char* before = "";
  bool stack = false;
};

// A leaf occupies a contiguous interval in the execution trace. The
// linked caller branches to it, while a fault prefix can stop inside it.
struct Call {
  std::size_t step;
  unsigned offset;
  unsigned definition;
  Json sites;
  Json layouts;
  bool writer = false;
  Json independent = Json::array();
  Json index = Json::object();
  std::size_t accesses = 1;
  bool returns_address = false;
  bool single_field = false;
};

struct ScalarArray {
  unsigned bits;
  unsigned evaluations;
  unsigned definition = 0;  // Byte offset of the pointer load.
};

struct Probe {
  string name;
  std::vector<Step> steps;
  std::vector<string> ordered{};
  std::vector<string> forbidden{};
  bool frame = false;
  Json reloaded = Json::array();
  std::vector<std::uint64_t> inputs4{registers[4]};
  std::optional<Call> call{};
  std::optional<ScalarArray> scalar_array{};
  // Repeat the suffix with X9 as countdown. Fault prefixes use the
  // independently unrolled dynamic trace, not a branch into omitted code.
  std::optional<std::size_t> loop_begin{};
  std::size_t TraceCount() const {
    return steps.size() + (loop_begin ? (registers[9] - 1) * (steps.size() - *loop_begin) : 0);
  }
  std::size_t StaticIndex(std::size_t step) const {
    if (step < steps.size()) return step;
    return *loop_begin + (step - *loop_begin) % (steps.size() - *loop_begin);
  }
};

std::vector<Probe> Probes(bool big) {
  const string order = big ? "be" : "le";
  const string reload = " = stack_16.load_" + order + "(s);";
  const Step spill{"str x6,[sp]", "", true};
  const Step first{"ldr x7,[sp]", "", true};
  const Step second{"ldr x8,[sp]", "", true};
  const Json fields = Json::array({
      {{"displacement", 0}, {"bits", 64}, {"read", true}, {"write", false}},
      {{"displacement", 8}, {"bits", 32}, {"read", true}, {"write", false},
       {"uses", {{"sign_to_64", true}}}}});
  const Json shared = Json::array({
      {{"store", 8}, {"displacement", -16}, {"definitions", {12, 24}}, {"members", fields}}});
  auto shared_array = shared;
  shared_array.at(0)["stride_bytes"] = 16;
  return {
      {"strided_leading",
       {{"ldr x6,[x3,#8]"}, {"ldrsh x0,[x7]", "add x7,x6,w4,uxtw #4"},
        {"strh w1,[x7]", "add w4,w4,#1"}},
       {"AddressArray<16, abcd::native::GuestField<16>> elements1{loaded_address1};",
        "item2 = elements1[", "item2.load_signed_" + order + "<64>(s)", "s.x4 = ",
        "item2.store_" + order + "(s,"}, {"GuestArray<"}},
      {"strided_interior",
       {{"ldr x6,[x3,#8]"}, {"ldrsh x0,[x7,#6]", "sub x7,x6,w4,uxtw #4"},
        {"strh w1,[x7,#6]"}},
       {"AddressArray<16, Element1> elements1", "item2 = elements1[",
        "item2.field_6.load_signed_" + order + "<64>(s)", "item2.field_6.store_" + order + "(s,"},
       {"GuestArray<"}},
      {"fixed_cell",
       {{"ldr x6,[x3,#8]"}, {"ldrsh x0,[x6,#2]"}, {"strh w1,[x6,#2]"}, {"ldrh w5,[x6,#2]"}},
       {"const u64 loaded_address1 =", "GuestField<16> cell1{loaded_address1 + 2ull};",
        "cell1.load_signed_" + order + "<64>(s)", "cell1.store_" + order, "cell1.load_" + order + "(s)"},
       {"pointee1.field_", "GuestArray<"}},
      {"fields",
       {{"ldr x6,[x3,#8]"}, {"ldrsb x0,[x6]"}, {"ldrsh w4,[x6,#2]"},
        {"str w1,[x6,#8]"}, {"ldr w5,[x6,#8]"}, {"str x0,[x6,#16]"}},
       {"const u64 loaded_address1 =", "pointee1.field_0.load_signed_" + order + "<64>(s)",
        "pointee1.field_2.load_signed_" + order + "<32>(s)", "pointee1.field_8.store_" + order,
        "pointee1.field_8.load_" + order, "pointee1.field_16.store_" + order}},
      // The upper word is garbage. SXTW turns the first index into -1;
      // the intervening W write makes it +1 for both later requests.
      {.name = "signed_indices",
       .steps = {{"ldr x6,[x3,#8]"}, {"ldrsh x0,[x6,w2,sxtw #1]"},
                 {"strh w1,[x6,w2,sxtw #1]", "add w2,w2,#2"}, {"ldrsh w4,[x6,w2,sxtw #1]"}},
       .ordered = {"elements1[", "].load_signed_" + order + "<64>(s)", "s.x2 = ",
                   "elements1[", "].store_" + order + "(s, ",
                   "elements1[", "].load_signed_" + order + "<32>(s)"},
       .scalar_array = ScalarArray{16, 3}},
      {.name = "unsigned_indices",
       .steps = {{"ldr x6,[x3,#8]"}, {"ldr w0,[x6,w4,uxtw #2]"},
                 {"str w1,[x6,w4,uxtw #2]", "add w4,w4,#1"}, {"ldrsw x4,[x6,w4,uxtw #2]"}},
       .ordered = {"elements1[", "].load_" + order + "(s)", "s.x4 = ",
                   "elements1[", "].store_" + order + "(s, ",
                   "elements1[", "].load_signed_" + order + "<64>(s)"},
       .scalar_array = ScalarArray{32, 3}},
      // Byte indices 3 and 4 select offsets 83 and 84. The last load
      // replaces its own index and must zero-extend the stored byte.
      {.name = "byte_indices",
       .steps = {{"ldr x6,[x3,#8]"}, {"ldrsb w0,[x6,x9]"},
                 {"strb w1,[x6,x9]", "add x9,x9,#1"}, {"ldrb w9,[x6,x9]"}},
       .ordered = {"elements1[", "].load_signed_" + order + "<32>(s)", "s.x9 = ",
                   "elements1[", "].store_" + order + "(s, ", "elements1[", "].load_" + order + "(s)"},
       .scalar_array = ScalarArray{8, 3}},
      // Signed -1 and unsigned +1 select aligned doublewords at 72 and 88.
      // Only the index uses W4. The full X4 is stored and read back into X6.
      {.name = "wide_indices",
       .steps = {{"ldr x6,[x3,#8]"}, {"ldr x0,[x6,w2,sxtw #3]"},
                 {"str x4,[x6,w4,uxtw #3]"}, {"ldr x6,[x6,w4,uxtw #3]"}},
       .ordered = {"elements1[", "].load_" + order + "(s)", "elements1[", "].store_" + order + "(s, ",
                   "elements1[", "].load_" + order + "(s)"},
       .scalar_array = ScalarArray{64, 3}},
      // Capture 80 + (-1)*2 before changing W2 to +1. Each access still
      // uses the original halfword at 78, even when the last load kills X7.
      {.name = "saved_halfword_address",
       .steps = {{"ldr x6,[x3,#8]"},
                 {"ldrsh x0,[x7]", "add x7,x6,w2,sxtw #1\nadd w2,w2,#2"},
                 {"strh w1,[x7]"}, {"ldrsh w7,[x7]"}},
       .ordered = {"const auto item2 = elements1[", "s.x7 = item2.address;",
                   "s.x2 = ", "item2.load_signed_" + order + "<64>(s)",
                   "item2.store_" + order + "(s, ",
                   "item2.load_signed_" + order + "<32>(s)"},
       .scalar_array = ScalarArray{16, 1}},
      // The second pointer is itself a field of the first. A full copy
      // preserves its identity even when the final load replaces X7.
      {"chain",
       {{"ldr x6,[x3]"}, {"ldr x7,[x6]"}, {"ldrsb w0,[x6,#8]"},
        {"ldrsh x8,[x9,#4]", "mov x9,x7"}, {"str x8,[x7,#8]"}, {"ldr x7,[x7,#8]"}},
       {"const u64 loaded_address1 =", "const u64 loaded_address2 =", "pointee1.field_0.load_" + order,
        "pointee1.field_8.load_signed_" + order, "pointee2.field_4.load_signed_" + order,
        "pointee2.field_8.store_" + order, "pointee2.field_8.load_" + order}},
      // Replace the pointer in memory. The second definition must not
      // inherit a view or an address from the first load of the same slot.
      {"replace",
       {{"ldr x6,[x3,#8]"}, {"ldr w0,[x6]"}, {"str x5,[x3,#8]"}, {"ldr x6,[x3,#8]"},
        {"str w0,[x6]"}, {"ldr x8,[x6,#8]"}},
       {"const u64 loaded_address1 =", "const u64 loaded_address4 =", "pointee4.field_0.store_" + order,
        "pointee4.field_8.load_" + order}, {"pointee1."}},
      {"overlap",
       {{"ldr x6,[x3,#8]"}, {"ldr x0,[x6]"}, {"strh w1,[x6,#2]"}, {"ldr x4,[x6]"}},
       {"const u64 loaded_address1 =", "s.load_" + order + "<64>(loaded_address1",
        "s.store_" + order + "<16>(loaded_address1"}, {"pointee", "elements"}},
      {"mixed",
       {{"ldr x6,[x3,#8]"}, {"ldursh x0,[x6,#-2]"}, {"strb w1,[x6,x9]"}, {"ldr w4,[x6,#8]"}},
       {"const u64 loaded_address1 =", "s.load_" + order + "<16>(loaded_address1",
        "s.store_" + order + "<8>("}, {"pointee", "elements"}},
      // The small guest address survives numerically. A W copy is still
      // insufficient evidence for a full-width pointer definition.
      {"truncated",
       {{"ldr x6,[x3,#8]"}, {"ldr w0,[x7]", "mov w7,w6"}, {"str w1,[x7,#8]"}},
       {}, {"loaded_address", "pointee", "elements"}},

      // W4 is +1 despite X4's high bits. Capture element [96,112)
      // before changing W4. The final load replaces its own address register.
      {"add_unsigned_element",
       {{"ldr x6,[x3,#8]"}, {"ldr x0,[x7]", "add x7,x6,w4,uxtw #4\nadd w4,w4,#1"},
        {"str w4,[x7,#8]"}, {"ldr w7,[x7,#8]"}},
       {"AddressArray<16, Element1>", "item2.field_0.load_" + order, "item2.field_8.store_" + order,
        "item2.field_8.load_" + order}},
      // Overwrite the pointer itself. The next memory operation must see
      // the computed base at 64 even if it faults before storing anything.
      {"sub_unsigned_element",
       {{"ldr x6,[x3,#8]"}, {"str x1,[x6,#8]", "sub x6,x6,w4,uxtw #4"}, {"ldr x0,[x6]"}},
       {"AddressArray<16, Element1>", "item2.field_8.store_" + order, "item2.field_0.load_" + order}},
      // SXTW reads -1. An unrelated load separates the ADD from both
      // field uses and replaces the original base while X7 stays live.
      {"add_signed_element",
       {{"ldr x6,[x3,#8]"}, {"ldr x6,[x3,#16]", "add x7,x6,w2,sxtw #4"},
        {"ldrsh x0,[x7,#8]"}, {"str x6,[x7]"}},
       {"AddressArray<16, Element1>", "item2.field_8.load_signed_" + order + "<64>(s)",
        "item2.field_0.store_" + order}},
      // 80 - (-1 * 16) = 96. The store must use the new X2 as data
      // while retaining the original address computed with W2 = -1.
      {"sub_signed_element",
       {{"ldr x6,[x3,#8]"}, {"ldr x0,[x7]", "sub x7,x6,w2,sxtw #4"},
        {"str x2,[x7,#8]", "add w2,w2,#2"}, {"ldr x8,[x7,#8]"}},
       {"AddressArray<16, Element1>", "item2.field_0.load_" + order, "item2.field_8.store_" + order,
        "item2.field_8.load_" + order}},
      // X9 is 3. Both eight-byte fields fit exactly in the final element
      // [112,128), including the store at the end of the window.
      {"add_shifted_element",
       {{"ldr x6,[x3]"}, {"ldr x0,[x7]", "add x7,x6,x9,lsl #4"}, {"str x0,[x7,#8]"}},
       {"AddressArray<16, Element1>", "item2.field_0.load_" + order, "item2.field_8.store_" + order}},
      // A zero-register offset must reuse X7. Reapplying it as the
      // subscript of X6 would incorrectly load element zero.
      {.name = "indexed_zero_offset",
       .steps = {{"ldr x6,[x3]"}, {"ldr x0,[x7,xzr]", "add x7,x6,x9,lsl #3"}},
       .ordered = {"const auto item2 = elements1[", "item2.load_" + order + "(s)"},
       .scalar_array = ScalarArray{64, 1}},
      {"sub_shifted_element",
       {{"ldr x6,[x3,#8]"}, {"ldr x0,[x7,#8]", "sub x7,x6,x9,lsl #4\nsub x9,x9,#1"},
        {"str x9,[x7]"}},
       {"AddressArray<16, Element1>", "item2.field_8.load_" + order, "item2.field_0.store_" + order}},

      // W2 changes from -1 to +1. Interleave accesses to the two
      // records at [64,80) and [96,112) while both addresses are live.
      {"independent_elements",
       {{"ldr x6,[x3,#8]"}, {"ldr x0,[x7]", "add x7,x6,w2,sxtw #4"},
        {"str x1,[x8,#8]", "add w2,w2,#2\nadd x8,x6,w2,sxtw #4"},
        {"ldr x4,[x7,#8]"}, {"str x4,[x7]"}, {"ldr x9,[x8,#8]"}},
       {"AddressArray<16, Element1>", "const auto item2 = elements1[", "s.x7 = item2.address;",
        "item2.field_0.load_" + order + "(s)", "s.x2 = ", "const auto item5 = elements1[",
        "s.x8 = item5.address;", "item5.field_8.store_" + order + "(s, ",
        "item2.field_8.load_" + order + "(s)", "item2.field_0.store_" + order + "(s, ",
        "item5.field_8.load_" + order + "(s)"}},

      // [104,120) needs more than one eight-byte stride. The independent
      // word array rooted at 64 still has a valid indexed read at 76.
      {.name = "short_stride",
       .steps = {{"ldr x6,[x3,#8]"}, {"ldr x0,[x7]", "add x7,x6,x9,lsl #3"}, {"str x1,[x7,#8]"},
                 {"ldr x8,[x3]"}, {"ldr w5,[x8,x9,lsl #2]"}},
       .ordered = {"elements5[", "].load_" + order + "(s)"},
       .forbidden = {"AddressArray<8>", "AddressArray<8,", "GuestArray<64>", "elements1["},
       .scalar_array = ScalarArray{32, 1, 16}},
      // Both transfers are aligned and in bounds, but +16 is the start
      // of the next element. Reject only the spurious stride-16 view.
      {"next_element",
       {{"ldr x6,[x3,#8]"}, {"ldr x0,[x7]", "add x7,x6,w4,uxtw #4"}, {"str x1,[x7,#16]"}},
       {}, {"AddressArray<16>", "AddressArray<16,", "GuestArray<", "elements1["}},

      // One reaching store, two distinct loads. Clobber the first base
      // before reloading so the second view must use its own definition.
      {"shared_spill",
       {{"ldr x6,[x3,#8]"}, spill, first, {"ldr x0,[x7]"},
        {"ldr x8,[sp]", "mov x7,xzr", true}, {"ldrsw x1,[x8,#8]"}},
       {"const u64 loaded_address4" + reload, "const StoredRecord3 pointee4{loaded_address4};",
        "pointee4.field_0.load_" + order + "(s)", "const u64 loaded_address7" + reload,
        "const StoredRecord3 pointee7{loaded_address7};", "pointee7.field_8.load_signed_" + order + "<64>(s)"},
       {}, true, shared},
      {.name = "loop_shared_spill",
       .steps = {{"ldr x6,[x3,#8]"}, spill, first, {"ldr x0,[x7]"},
                 {"ldr x8,[sp]", "mov x7,xzr", true}, {"ldrsw x1,[x8,#8]"},
                 {"str x9,[sp,#8]", "", true}},
       .ordered = {"const StoredRecord3 pointee4{loaded_address4};",
                   "pointee4.field_0.load_" + order + "(s)",
                   "const StoredRecord3 pointee7{loaded_address7};",
                   "pointee7.field_8.load_signed_" + order + "<64>(s)"},
       .frame = true, .reloaded = shared, .loop_begin = 2},
      // W4 selects +1, W2 selects -1. Only the element type is shared.
      // Each reload and both actual address calculations stay in the loop.
      {.name = "loop_reloaded_elements",
       .steps = {{"ldr x6,[x3,#8]"}, spill, first,
                 {"ldr x0,[x7]", "add x7,x7,w4,uxtw #4"}, second,
                 {"ldrsw x1,[x8,#8]", "add x8,x8,w2,sxtw #4"},
                 {"str x9,[sp,#8]", "", true}},
       .ordered = {"AddressArray<16, StoredRecord3> elements4{loaded_address4};",
                   "item5 = elements4[", "item5.field_0.load_" + order + "(s)",
                   "AddressArray<16, StoredRecord3> elements7{loaded_address7};",
                   "item8 = elements7[", "item8.field_8.load_signed_" + order + "<64>(s)"},
       .frame = true, .reloaded = shared_array, .loop_begin = 2},
      {"different_spill_strides",
       {{"ldr x6,[x3,#8]"}, spill, first,
        {"ldr x0,[x7]", "add x7,x7,w4,uxtw #4"}, second,
        {"ldrsw x1,[x8,#8]", "sub x8,x8,x4,lsl #5"}},
       {"AddressArray<16,", "AddressArray<32,"}, {"StoredRecord"}, true, Json::array(), {1}},
      {"different_spill_writers",
       {{"ldr x6,[x3,#8]"}, spill, first,
        {"ldr x0,[x7]", "add x7,x7,w4,uxtw #4"}, spill, second,
        {"ldrsw x1,[x8,#8]", "add x8,x8,w2,sxtw #4"}},
       {"elements4[", "elements8["}, {"StoredRecord"}, true},
      // Run identical code with X4 either pointing at the saved pointer
      // or disjoint from it. The second field is at 104 or 88 respectively.
      {"external_spill_write",
       {{"ldr x6,[x3,#8]"}, spill, first, {"ldr x0,[x7]"}, {"str x5,[x4]"}, second,
        {"ldr x1,[x8,#8]"}},
       {"const u64 loaded_address4" + reload, "s.load_" + order + "<64>(loaded_address4,",
        "s.store_" + order + "<64>(", "const u64 stack_16_after_store6_read7" + reload,
        "s.load_" + order + "<64>(stack_16_after_store6_read7 + 8ull,"},
       {"StoredRecord"}, true, Json::array(), {spill_slot, base + 32}},
      // Even a store through the first pointer can alias the spill.
      // The completed write must survive faults at either later load.
      {"field_before_reload",
       {{"ldr x6,[x3,#8]"}, spill, first, {"ldr x0,[x7]"}, {"str x1,[x7]"}, second,
        {"ldr x1,[x8,#8]"}},
       {"const u64 loaded_address4" + reload, "GuestField<64> cell4{loaded_address4};",
        "cell4.load_" + order + "(s)", "cell4.store_" + order + "(s,", "const u64 stack_16_after_store6_read7" + reload,
        "s.load_" + order + "<64>(stack_16_after_store6_read7 + 8ull,"},
       {"StoredRecord"}, true},
  };
}

std::vector<Probe> CallProbes() {
  const Step pointer{"ldr x3,[x3,#8]"};
  const Step read{"ldrsw x0,[x3,#8]"};
  const Step save{"str x30,[sp]", "", true};
  const Step restore{"ldr x30,[sp]", "", true};
  const Json word{{"displacement", 0}, {"bits", 32}, {"read", true}, {"write", false}};
  const Json signed_word{{"displacement", 8}, {"bits", 32}, {"read", true}, {"write", false},
                         {"uses", {{"sign_to_64", true}}}};
  const Json byte_store{{"displacement", 0}, {"bits", 8}, {"read", false}, {"write", true}};
  auto sites = [](unsigned definition, unsigned offset, Json member) {
    member["definition"] = definition;
    member["offset"] = offset;
    return Json::array({member});
  };
  auto layout = [](unsigned definition, const Json& field, const Json& remote) {
    return Json::array({{{"definitions", Json::array({definition})}, {"arguments", Json::array({0})},
                         {"members", Json::array({field, remote})}}});
  };
  auto spilled = layout(16, word, signed_word);
  spilled[0]["store"] = 12;
  spilled[0]["definitions"] = {16, 24};
  const Json half_store{{"displacement", 8}, {"bits", 16}, {"read", false}, {"write", true}};
  const Json wide{{"displacement", 8}, {"bits", 64}, {"read", true}, {"write", false}};
  auto overlapping = sites(0, 4, word);
  overlapping.push_back(sites(0, 8, wide).at(0));
  const Json independent = Json::array({
      {{"definition", 0}, {"stride_bytes", 0}, {"members", Json::array({word, wide})}}});
  const Step root{"ldr x6,[x3,#8]"};
  auto index = [](unsigned offset, unsigned reg, unsigned bits, bool sign, bool subtract,
                  unsigned stride) -> Json {
    return {{"index_offset", offset}, {"index_register", reg}, {"index_bits", bits},
            {"index_role", "physical"}, {"sign_extend", sign}, {"subtract", subtract},
            {"stride_bytes", stride}};
  };
  auto local = [&](unsigned definition, unsigned offset, const Json& member, const Json& term) {
    auto result = sites(definition, offset, member);
    result.at(0).update(term);
    return result;
  };
  auto array = [](unsigned definition, unsigned stride, const Json& members) {
    return Json::array({{{"definition", definition}, {"stride_bytes", stride}, {"members", members}}});
  };
  const auto positive = index(4, 4, 32, false, false, 16);
  const auto negative = index(12, 2, 32, true, false, 16);
  const auto short_stride = index(4, 2, 32, true, true, 8);
  const Json fields = Json::array({word, signed_word});
  auto selections = array(16, 16, Json::array({word}));
  selections.push_back(array(28, 16, Json::array({signed_word})).at(0));
  const Json pointer_slot = {{"displacement", 0}, {"bits", 64}, {"read", true},
                             {"write", false}, {"uses", {{"address", true}}}};
  const Json single = Json::array({
      {{"displacement", 0}, {"bits", 64}, {"read", true}, {"write", false}}});
  return {
      // The first fault is in the leaf, the next two can observe its
      // committed result. Only the caller knows that the result is a base.
      {.name = "returned_record",
       .steps = {save, {"ldr x0,[x3,#8]"}, {"ldr w2,[x0]"}, {"ldrsw x0,[x0,#8]"}, restore},
       .frame = true,
       .call = Call{.step = 1, .offset = 8, .definition = 8, .sites = Json::array(),
                    .layouts = array(8, 0, fields), .returns_address = true}},
      // The same producer body in a separate function returns the base
      // of an array. Only this caller evaluates the element index.
      {.name = "returned_array",
       .steps = {save, {"ldr x0,[x3,#8]"}, {"ldr w2,[x6]", "add x6,x0,w4,uxtw #4"},
                 {"ldrsw x0,[x6,#8]"}, restore},
       .frame = true,
       .call = Call{.step = 1, .offset = 8, .definition = 8, .sites = Json::array(),
                    .layouts = array(8, 16, fields), .index = index(12, 4, 32, false, false, 16),
                    .returns_address = true}},
      // Both fields are read by the leaf. The caller must never perform
      // either access while constructing its typed view.
      {.name = "callee_record", .steps = {pointer, {"ldr w2,[x3]"}, read},
       .call = Call{.step = 1, .offset = 4, .definition = 0, .sites = Json::array(),
                    .layouts = layout(0, word, signed_word), .accesses = 2}},
      // buffer -> +64 -> +96. Each pointer read has a separate fault
      // boundary; the callee fields describe only the second result.
      {.name = "nested_callee_record",
       .steps = {save, {"ldr x6,[x3]"}, {"ldr x3,[x6]"}, {"ldr w2,[x3]"}, read, restore},
       .frame = true,
       .call = Call{.step = 3, .offset = 16, .definition = 12,
                    .sites = sites(8, 12, pointer_slot), .layouts = layout(12, word, signed_word),
                    .independent = array(8, 0, Json::array({pointer_slot})), .accesses = 2}},
      {.name = "tail_field", .steps = {pointer, {"ldr w2,[x3]"}, read},
       .call = Call{2, 8, 0, sites(0, 4, word), layout(0, word, signed_word)}},
      // The full-width copy remains observable even if the leaf faults.
      {.name = "copy_field",
       .steps = {save, {"ldr x6,[x3,#8]"}, {"ldr w2,[x6]"}, {read.access, "mov x3,x6"}, restore},
       .frame = true, .call = Call{3, 20, 8, sites(8, 12, word), layout(8, word, signed_word)}},
      // A byte write commits before the signed remote read. No link
      // slot is live across this potentially aliasing external write.
      {.name = "store_then_tail", .steps = {pointer, {"strb w1,[x3]"}, read},
       .call = Call{2, 8, 0, sites(0, 4, byte_store), layout(0, byte_store, signed_word)}},
      {.name = "tail_store", .steps = {pointer, {"ldr w2,[x3]"}, {"strh w1,[x3,#8]"}},
       .call = Call{2, 8, 0, sites(0, 4, word), layout(0, word, half_store), true}},
      // Two physical reloads: only the first supplies the local read,
      // only the second is passed. The link occupies the other half.
      {.name = "spill_element_call",
       .steps = {save, root, {"str x6,[sp,#8]", "", true}, {"ldr x7,[sp,#8]", "", true},
                 {"ldr w0,[x7]", "add x7,x7,w4,uxtw #4"}, {"ldr x6,[sp,#8]", "", true},
                 {read.access, "add x3,x6,w2,sxtw #4"}, restore},
       .ordered = {"AddressArray<16, StoredRecord4> elements5{loaded_address5};",
                   "item6 = elements5[", "item6.field_0.load_",
                   "AddressArray<16, StoredRecord4> elements8{loaded_address8};",
                   "item9 = elements8["},
       .frame = true,
       .reloaded = Json::array({{{"store", 12}, {"displacement", -8}, {"stride_bytes", 16},
                                 {"definitions", {16, 28}}, {"arguments", {0}}, {"members", fields}}}),
       .call = Call{6, 36, 28, local(16, 24, word, index(20, 4, 32, false, false, 16)),
                    Json::array(), false, selections, index(32, 2, 32, true, false, 16)}},
      {.name = "spill_call",
       .steps = {save, {"ldr x6,[x3,#8]"}, {"str x6,[sp,#8]", "", true}, {"ldr x7,[sp,#8]", "", true},
                 {"ldr w2,[x7]"}, {"ldr x3,[sp,#8]", "", true}, read, restore},
       .frame = true, .call = Call{6, 28, 24, sites(16, 20, word), spilled}},
      // The leaf reads [8,12), which conflicts with [8,16). The two
      // independent local fields must keep their existing layout.
      {.name = "overlapping_call", .steps = {pointer, {"ldr w2,[x3]"}, {"ldr x8,[x3,#8]"}, read},
       .forbidden = {"CallRecord"}, .call = Call{3, 12, 0, overlapping, Json::array(), false, independent}},
      // The first object is at 80, the second at 64. Both observations
      // survive, but neither forms a record with the other.
      {.name = "replaced_call", .steps = {{"ldr x6,[x3,#8]"}, {"ldr w2,[x6]"}, {"ldr x3,[x3]"}, read},
       .forbidden = {"CallRecord"}, .call = Call{.step = 3, .offset = 12, .definition = 8,
           .sites = sites(0, 4, word), .layouts = Json::array(), .single_field = true}},

      // 80 + 16 = 96. Changing W4 after the local access must not
      // redirect the leaf from 104 to 120. X4 has a nonzero high word.
      {.name = "element_tail",
       .steps = {root, {"ldr w2,[x3]", "add x3,x6,w4,uxtw #4"}, {read.access, "add w4,w4,#1"}},
       .call = Call{2, 16, 0, local(0, 8, word, positive), Json::array(), false,
                    array(0, 16, fields), positive}},
      // W2 changes from -1 to +1 before either field is consumed. Both
      // loads use the element at 64, below the saved link at 112.
      {.name = "element_call",
       .steps = {save, root, {"ldr w7,[x3]", "add x3,x6,w2,sxtw #4\nadd w2,w2,#2"}, read, restore},
       .frame = true,
       .call = Call{3, 24, 8, local(8, 20, word, negative), Json::array(), false,
                    array(8, 16, fields), negative}},
      // Only the leaf observes a field. Capture 80 - 3*8 = 56 before X9 changes.
      {.name = "single_element_tail",
       .steps = {root, {"ldr x0,[x3]", "sub x3,x6,x9,lsl #3\nsub x9,x9,#1"}},
       .call = Call{1, 12, 0, Json::array(), Json::array(), false,
                    array(0, 8, single), index(4, 9, 64, false, true, 8)}},
      // Only the callee reads a field. In both cases it must receive the
      // selected element origin, including when the field is at +8.
      {.name = "strided_argument",
       .steps = {root, {"ldr x0,[x3]", "add x3,x6,w4,uxtw #4"}},
       .call = Call{1, 8, 0, Json::array(), Json::array(), false, array(0, 16, single), positive}},
      {.name = "interior_argument",
       .steps = {root, {read.access, "add x3,x6,w4,uxtw #4"}},
       .call = Call{1, 8, 0, Json::array(), Json::array(), false,
                    array(0, 16, Json::array({signed_word})), positive}},
      // [8,16) and [8,12) overlap inside the same 16-byte element.
      {.name = "element_overlap",
       .steps = {root, {"ldr x7,[x3,#8]", "add x3,x6,w4,uxtw #4"}, read},
       .call = Call{2, 12, 0, local(0, 8, wide, positive), Json::array(), false, Json::array(), positive}},
      // 80 - (-1)*8 = 88. The leaf's field at 96 starts in the next element.
      {.name = "element_overrun",
       .steps = {root, {"ldr w7,[x3]", "sub x3,x6,w2,sxtw #3"}, read},
       .call = Call{2, 12, 0, local(0, 8, word, short_stride), Json::array(), false,
                    Json::array(), short_stride}},
      // Both fields fit their own strides, but the same loaded pointer
      // is indexed at two different scales. Actual accesses are at 88 and 40.
      {.name = "element_mixed_strides",
       .steps = {root, {"ldr w2,[x7]", "add x7,x6,w4,uxtw #3"},
                 {read.access, "sub x3,x6,x9,lsl #4"}},
       .call = Call{2, 16, 0, local(0, 8, word, index(4, 4, 32, false, false, 8)),
                    Json::array(), false, Json::array(), index(12, 9, 64, false, true, 16)}},
  };
}

void Assemble(const string& name, bool big) {
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-Wa,-march=armv8-a", "-c", name + ".S", "-o", name + ".o"});
}

void Emit(std::ostream& out, const Probe& probe, std::size_t completed) {
  if (probe.frame) out << "sub sp,sp,#16\n";
  const bool complete = completed == probe.TraceCount();
  const auto limit = complete ? probe.steps.size() : completed + 1;
  for (std::size_t i = 0; i < limit; ++i) {
    const auto index = probe.StaticIndex(i);
    if (index == probe.loop_begin) {
      if (complete) out << "1:\n";
      else if (i != index) out << "sub x9,x9,#1\n";
    }
    const auto& step = probe.steps[index];
    out << step.before << '\n';
    if (probe.call && probe.call->step == i) {
      if (complete) {
        out << ".if (. - " << probe.name << ") != " << probe.call->offset
            << "\n.error \"unexpected call offset\"\n.endif\n";
        out << (probe.frame ? "bl " : "b ") << probe.name << "_leaf\n";
        i += probe.call->accesses - 1;
        continue;
      }
      // BL commits the actual next PC before the leaf accesses memory.
      if (probe.frame) out << "ldr x30,=" << probe.name << "+" << probe.call->offset + 4 << '\n';
    }
    if (i == completed) return;
    out << step.access << '\n';
  }
  if (probe.loop_begin) out << "sub x9,x9,#1\ncbnz x9,1b\n";
  if (probe.frame) out << "add sp,sp,#16\n";
}

void CheckScalarArray(const ScalarArray& expected, const Json& row, const string& text) {
  const auto& layouts = row.at("pointee_layouts");
  Require(layouts.size() == 1, row.dump());
  const auto& layout = layouts.at(0);
  const auto& members = layout.at("members");
  Require(layout.at("definition") == expected.definition &&
          layout.at("stride_bytes") == expected.bits / 8 && members.size() == 1 &&
          members.at(0).at("displacement") == 0 && members.at(0).at("bits") == expected.bits,
          row.dump());

  const auto root = to_string(expected.definition / 4 + 1);
  const auto origin = "loaded_address" + root;
  const auto elements = "elements" + root;
  const auto load = text.find("const u64 " + origin + " =");
  const auto declaration = text.find("const abcd::native::GuestArray<" + to_string(expected.bits) +
                                     "> " + elements + "{" + origin + "};");
  Require(load < declaration && declaration != string::npos, text);
  // A direct access evaluates its own index. A saved address only evaluates
  // it once, even across changes to the index and repeated guest accesses.
  const auto subscript = elements + "[";
  auto position = text.find(subscript);
  Require(declaration < position && position != string::npos, text);
  for (unsigned i = 0; i < expected.evaluations; ++i) {
    Require(position != string::npos, text);
    position = text.find(subscript, position + subscript.size());
  }
  Require(position == string::npos, text);
}

// The same physical calculation can feed several fields and a call.
// Require exactly one subscript per definition, in instruction order.
void CheckRecordArray(const Json& row, const Json& layout, const string& text) {
  const auto definition = layout.at("definition").get<unsigned>();
  const auto root = to_string(definition / 4 + 1);
  const auto stride = to_string(layout.at("stride_bytes").get<unsigned>());
  bool returned = false;
  if (row.contains("returned_addresses"))
    for (const auto& site : row.at("returned_addresses"))
      returned |= site.at("definition") == definition;
  const auto origin = (returned ? "returned_address" : "loaded_address") + root;
  const auto type = "Element" + root;
  const auto elements = "elements" + root;
  const auto load = text.find("const u64 " + origin + " =");
  const auto record = text.find("struct " + type + " {");
  const auto array = text.find("const abcd::native::AddressArray<" + stride + ", " + type + "> " +
                               elements + "{" + origin + "};");
  Require(load < array && record < array && array != string::npos, text);
  Require(record == text.rfind("struct " + type + " {"), text);

  std::set<unsigned> offsets;
  for (const auto* key : {"local_dereferences", "local_address_uses"}) {
    if (!row.contains(key)) continue;
    for (const auto& site : row.at(key))
      if (site.at("definition") == definition && site.contains("index_offset"))
        offsets.insert(site.at("index_offset").get<unsigned>());
  }
  Require(!offsets.empty(), row.dump());
  const auto subscript = elements + "[";
  auto position = text.find(subscript);
  Require(array < position, text);
  for (const auto offset : offsets) {
    const auto prefix = "const auto item" + to_string(offset / 4 + 1) + " = ";
    Require(position != string::npos && position >= prefix.size() &&
            text.compare(position - prefix.size(), prefix.size(), prefix) == 0, text);
    position = text.find(subscript, position + subscript.size());
  }
  Require(position == string::npos, text);
}

// A pointer can come from a raw or named frame slot, an argument field or a nested field.
// In each case its definition must perform the actual load before the view.
std::size_t PointerLoad(const string& code, const string& id, const string& order, std::size_t pos = 0) {
  const auto lhs = "constu64loaded_address" + id + "=";
  const auto at = code.find(lhs, pos);
  if (at == string::npos) return at;
  const auto start = at + lhs.size();
  const auto end = code.find(';', start);
  const auto rhs = code.substr(start, end - start);
  if (rhs.starts_with("s.load_" + order + "<64>(")) return at;
  const auto suffix = ".load_" + order + "(s)";
  if (!rhs.ends_with(suffix)) return string::npos;
  const auto name = rhs.substr(0, rhs.size() - suffix.size());
  if (code.find("GuestFrameSlot<64>" + name + "{") < at) return at;
  return code.find("GuestAddressField" + name + "{") < at ? at : string::npos;
}

void CheckElementCall(const Call& call, const string& code, const string& helper,
                      const string& order, const string& text) {
  const auto root = to_string(call.definition / 4 + 1);
  const string elements = "elements" + root;
  const auto load = PointerLoad(code, root, order);
  Require(load != string::npos && code.find("CallRecord") == string::npos, text);
  if (call.independent.empty()) {
    // A rejected layout still has a real computed argument and two
    // independent site descriptions, checked against the manifest.
    Require(code.find("AddressArray<") == string::npos && code.find("GuestArray<") == string::npos &&
            code.find(helper, load) != string::npos, text);
    return;
  }
  const auto& layout = call.independent.at(0);
  const auto stride = layout.at("stride_bytes").get<unsigned>();
  const auto& members = layout.at("members");
  const auto bits = members.at(0).at("bits").get<unsigned>();
  const bool leading = members.size() == 1 && members.at(0).at("displacement") == 0;
  const auto element = leading ? "abcd::native::GuestField<" + to_string(bits) + ">" : "Element" + root;
  const auto type = leading && bits == stride * 8 ? "GuestArray<" + to_string(bits) + ">"
                         : "AddressArray<" + to_string(stride) + "," + element + ">";
  const auto array = code.find(type + elements + "{loaded_address" + root + "};", load);
  const auto subscript = code.find(elements + "[", array);
  Require(array < subscript && subscript != string::npos && subscript == code.rfind(elements + "["), text);
  const auto item = "item" + to_string(call.index.at("index_offset").get<unsigned>() / 4 + 1);
  const auto declaration = code.find("constauto" + item + "=" + elements + "[", array);
  const auto invoke = code.find(helper + item + ".address)", subscript);
  Require(declaration < subscript && subscript < invoke && invoke != string::npos, text);
  if (call.sites.empty()) {
    // Pass the selected address without loading a value in the caller.
    Require(code.find(item + ".load_") == string::npos && code.find(item + ".field_") == string::npos, text);
    return;
  }
  const auto field = code.find(item + ".field_0.load_" + order + "(s)", subscript);
  Require(subscript < field && field < invoke, text);
}

void CheckCall(const Probe& probe, const Json& row, std::size_t target, const string& text,
               const string& order) {
  const auto& call = *probe.call;
  if (call.returns_address) {
    const auto expected = Json::array({{{"definition", call.definition}, {"target", target},
                                        {"result_register", 0}}});
    Require(row.at("returned_addresses") == expected && row.at("pointee_layouts") == call.layouts &&
            !row.contains("local_address_uses") && row.at("local_dereferences").size() == 2, row.dump());
    const auto& sites = row.at("local_dereferences");
    const bool array = !call.index.empty();
    for (unsigned i = 0; i < 2; ++i) {
      Require(sites.at(i).at("definition") == call.definition &&
              sites.at(i).at("offset") == call.offset + 4 * (i + 1 + array), row.dump());
      for (const auto& [key, value] : call.index.items())
        Require(sites.at(i).at(key) == value, row.dump());
    }
    const auto result = text.find("const u64 returned_address3 = read_" + to_string(target) + "(");
    const string record = array ? "item4" : "pointee3";
    const auto first = text.find(record + ".field_0.load_" + order, result);
    const auto last = text.find(record + ".field_8.load_signed_" + order, first);
    Require(text.find("s.x30 = ") < result && result < first && first < last &&
            last != string::npos && text.find("loaded_address3") == string::npos, text);
    return;
  }
  Require(!row.contains("returned_addresses"), row.dump());
  Json argument{{"definition", call.definition}, {"offset", call.offset}, {"target", target},
                {"argument_register", 3}, {"elements", false}};
  argument.update(call.index);
  Require(row.value("local_dereferences", Json::array()) == call.sites &&
          row.at("local_address_uses") == Json::array({argument}) &&
          row.value("call_pointee_layouts", Json::array()) == call.layouts &&
          row.value("pointee_layouts", Json::array()) == call.independent &&
          !row.contains("address_arguments"), row.dump());
  string code = text;
  std::erase_if(code, [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; });
  const auto argument_id = to_string(call.definition / 4 + 1);
  // The two-read leaves expose their intermediate W2 write as well as X0.
  const auto helper = (call.accesses > 1 ? "effect_" : call.writer ? "write_" : "read_") +
                      to_string(target) + "(s,";
  if (!call.index.empty()) {
    if (!probe.reloaded.empty()) {
      const auto item = "item" + to_string(call.index.at("index_offset").get<unsigned>() / 4 + 1);
      const auto read = code.find(".field_0.load_" + order + "(s)");
      const auto invoke = code.find(helper + item + ".address)");
      Require(read < invoke && invoke != string::npos &&
              code.find(item + ".field_") == string::npos, text);
      return;
    }
    CheckElementCall(call, code, helper, order, text);
    return;
  }
  if (call.layouts.empty()) {
    if (call.single_field) {
      const auto name = "pointee" + argument_id;
      const auto view = code.find("PointeeField<8,32>" + name + "{loaded_address" + argument_id + "};");
      Require(view != string::npos && code.find(helper + name + ".address)", view) != string::npos &&
              code.find("pointee1") == string::npos, text);
      return;
    }
    Require(code.find(helper + "loaded_address" + argument_id + ")") != string::npos, text);
    return;
  }
  const auto& definitions = call.layouts.at(0).at("definitions");
  const auto type = "CallRecord" + to_string(definitions.at(0).get<unsigned>() / 4 + 1);
  Require(code.find("struct" + type + "{") != string::npos, text);
  std::size_t pos = 0;
  for (const auto& definition : definitions) {
    const auto id = to_string(definition.get<unsigned>() / 4 + 1);
    const auto load = PointerLoad(code, id, order, pos);
    const auto view = code.find("const" + type + "pointee" + id + "{loaded_address" + id + "};", load);
    Require(load < view && view != string::npos, text);
    pos = view;
    for (const auto& site : call.sites) {
      if (definition != site.at("definition")) continue;
      const auto field = "pointee" + id + ".field_" + to_string(site.at("displacement").get<unsigned>());
      const bool write = site.at("write").get<bool>();
      pos = code.find(field + (write ? ".store_" : ".load_") + order + (write ? "(s," : "(s)"), pos);
      Require(pos != string::npos, text);
    }
  }
  const string invoke = helper + "pointee" + argument_id + ".address" + (call.writer ? "," : ")");
  Require(code.find(invoke, pos) != string::npos, text);
}

// Check the actual CLI append against the backend for this linked image.
// The same source is then compiled and executed by Host.
void CheckReturnViews(const std::vector<Probe>& probes, std::vector<string>& sources) {
  using namespace abcd::artifact;
  const auto image = Read("linked");
  const Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = SelectFrontend(bytes);
  Require(frontend != nullptr, "missing ELF frontend");
  const auto status = frontend->Visit(bytes, [&](const Backend& backend) {
    ReturnUseIndex index;
    std::size_t expected = 0;
    for (std::size_t i = 0; i < probes.size(); ++i) {
      if (!probes[i].call || !probes[i].call->returns_address) continue;
      const auto result = backend.Recover(i);
      Require(std::holds_alternative<Source>(result), probes[i].name);
      index.Observe(i, std::get<Source>(result));
      ++expected;
    }
    auto summaries = std::move(index).Finish();
    Require(summaries.size() == expected, "missing return summaries");
    for (auto& summary : summaries) {
      const auto view = backend.RenderReturnView(summary);
      auto& text = sources.at(summary.target);
      Require(!view.empty() && text.find(view) != string::npos, text);
      const auto id = to_string(summary.target);
      const auto invoke = "function_" + id + "(s)";
      const auto record = "ReturnView" + id;
      const auto header = "ReturnHeader" + id;
      const auto array = "ReturnArray" + id;
      const auto slices = "ReturnSlices" + id;
      auto check = [&](const string& code, const string& type) {
        const auto wrapper = code.find("[[nodiscard]] " + type + " function_" + id + "_view(");
        const auto call = code.find(invoke);
        Require(code.find("struct " + record + " {") < wrapper && wrapper < call &&
                call == code.rfind(invoke) && code.find("return {s.x0};", call) != string::npos &&
                code.find("operator[]") == string::npos, code);
      };
      if (summary.layout == ReturnLayout::kArray) {
        const auto alias = "using " + array + " = abcd::native::RecordArray<16, " + record;
        check(view, array);
        Require(view.find(alias + ">;") != string::npos && view.find(header) == string::npos, view);

        // Render additional interpretations of the same real producer.
        // Their types are isolated, but they share the function and headers.
        auto shifted = summary;
        shifted.displacement = 24;
        const auto offset = backend.RenderReturnView(shifted);
        check(offset, array);
        Require(offset.find(alias + ", 24>;") != string::npos && offset.find(header) == string::npos, offset);
        text += "\nnamespace shifted {\n" + offset + "\n}\n";

        auto displaced = shifted;
        displaced.prefix = {{0, 64, true, false}, {22, 16, true, false}};
        const auto extra = backend.RenderReturnView(displaced);
        check(extra, array);
        const auto with_header = alias + ", 24, " + header + ">;";
        const auto prefix = extra.find("struct " + header + " {");
        Require(extra.find("struct " + record + " {") < prefix && prefix < extra.find(with_header) &&
                extra.find(with_header) != string::npos, extra);
        text += "\nnamespace displaced {\n" + extra + "\n}\n";

        // The slices deliberately overlap. Their stride is independent
        // of both the prefix extent and the element stride.
        auto layered = displaced;
        layered.slice_strides = {8};
        const auto nested = backend.RenderReturnView(layered);
        check(nested, slices);
        const auto outer = "using " + slices + " = abcd::native::AddressArray<";
        const auto selection = nested.find(outer + "8, " + array + ">;");
        Require(nested.find(with_header) < selection && selection != string::npos, nested);
        text += "\nnamespace sliced {\n" + nested + "\n}\n";

        auto wide = summary;
        wide.stride = (1ull << 63) + 16;
        wide.slice_strides = {(1ull << 63) + 8};
        const auto large = backend.RenderReturnView(wide);
        check(large, slices);
        Require(large.find("RecordArray<" + to_string(wide.stride) + "ull, " + record + ">;") != string::npos &&
                large.find(outer + to_string(wide.slice_strides.front()) + "ull, " + array + ">;") != string::npos, large);
        text += "\nnamespace large_stride {\n" + large + "\n}\n";
      } else {
        check(view, record);
      }
      ++summary.unclassified;
      Require(!backend.RenderReturnView(summary).empty(), "unclassified consumer suppressed view");
      for (auto rejected : {ReturnLayout::kIncomplete, ReturnLayout::kIncompatible}) {
        summary.layout = rejected;
        Require(backend.RenderReturnView(summary).empty(), "invalid return layout rendered");
      }
    }
    return 0;
  });
  Require(std::holds_alternative<int>(status) && std::get<int>(status) == 0, "return view visit failed");
}

std::vector<string> Export(const string& cli, const std::vector<Probe>& probes, bool big) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("probes.S");
  out << ".text\n";
  std::size_t leaves = 0;
  for (const auto& probe : probes) {
    const auto& name = probe.name;
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n";
    Emit(out, probe, probe.TraceCount());
    if (!probe.call || probe.frame) out << "ret\n";
    out << ".size " << name << ",.-" << name << '\n';
  }
  for (const auto& probe : probes) {
    if (!probe.call) continue;
    const auto name = probe.name + "_leaf";
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n";
    for (std::size_t i = 0; i < probe.call->accesses; ++i) {
      const auto& step = probe.steps.at(probe.call->step + i);
      if (i) out << step.before << '\n';
      out << step.access << '\n';
    }
    out << "ret\n.size " << name << ",.-" << name << '\n';
    ++leaves;
  }
  out.close();
  Assemble("probes", big);
  if (leaves)
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=0x30000",
                "-e", probes.front().name, "-o", "linked", "probes.o"});
  const auto report = Json::parse(RunChecked({cli, "d", "--json", leaves ? "linked" : "probes.o", "-o", "out",
                                             "--require-complete"}));
  const auto rows = Json::parse(Read("out/manifest.json")).at("entries");
  Require(report.at("byte_order") == (big ? "big" : "little") && report.at("written") == rows.size() &&
          rows.size() == probes.size() + leaves, report.dump());
  std::vector<string> sources;
  std::size_t target = probes.size();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    const auto& text = sources.emplace_back(Read(fs::path("out") / row.at("source").get<string>()));
    if (i >= probes.size()) {
      if (row.contains("return_address_uses")) {
        const auto& uses = row.at("return_address_uses");
        Require(text.find("#include \"abcd/native/guest_field.h\"") != string::npos, text);
        if (uses.at("layout") == "array")
          Require(text.find("#include \"abcd/native/address_array.h\"") != string::npos, text);
      }
      continue;
    }
    const auto& probe = probes[i];
    Require(row.at("symbol") == probe.name && row.at("id") == "function_" + to_string(i), row.dump());
    Require(row.value("reloaded_pointee_layouts", Json::array()) == probe.reloaded, row.dump());
    if (probe.call) {
      Require(rows.at(target).at("symbol") == probe.name + "_leaf", rows.at(target).dump());
      if (probe.call->returns_address) {
        const auto& uses = rows.at(target).at("return_address_uses");
        const auto& layout = probe.call->layouts.at(0);
        Require(uses.at("layout") == (probe.call->index.empty() ? "fixed" : "array") &&
                uses.at("stride_bytes") == layout.at("stride_bytes") &&
                uses.at("members") == layout.at("members"), uses.dump());
      }
      CheckCall(probe, row, target, text, big ? "be" : "le");
      ++target;
    }
    for (const auto& layout : probe.reloaded) {
      const auto store = layout.at("store").get<std::size_t>();
      Require(text.find("struct StoredRecord" + to_string(store / 4 + 1) + " ") != string::npos, text);
      for (const auto& definition : layout.at("definitions")) {
        bool used = false;
        for (const auto& site : row.at("local_dereferences"))
          if (site.at("definition") == definition) used = true;
        for (const auto& arg : layout.value("arguments", Json::array()))
          if (row.at("local_address_uses").at(arg.get<std::size_t>()).at("definition") == definition)
            used = true;
        Require(used, row.dump());
      }
    }
    if (probe.scalar_array) CheckScalarArray(*probe.scalar_array, row, text);
    if (row.contains("pointee_layouts")) {
      for (const auto& layout : row.at("pointee_layouts"))
        if (layout.at("stride_bytes") != 0 && layout.at("members").size() > 1)
          CheckRecordArray(row, layout, text);
    }
    // The batch must not mask a missing dependency with a previous source.
    if (text.find("GuestField<") != string::npos || text.find("GuestArray<") != string::npos ||
        text.find("GuestFrameSlot<") != string::npos)
      Require(text.find("#include \"abcd/native/guest_field.h\"") != string::npos, text);
    if (text.find("AddressArray<") != string::npos)
      Require(text.find("#include \"abcd/native/address_array.h\"") != string::npos, text);
    std::size_t pos = 0;
    for (const auto& fragment : probe.ordered) {
      pos = text.find(fragment, pos);
      Require(pos != string::npos, probe.name + " missing " + fragment + "\n" + text);
      pos += fragment.size();
    }
    for (const auto& fragment : probe.forbidden)
      Require(text.find(fragment) == string::npos, probe.name + " unexpected " + fragment + "\n" + text);
  }
  if (leaves) CheckReturnViews(probes, sources);
  return sources;
}

// Link probes.o first at the same text address as the exported calls.
// For a fault on access k, run the prefix ending just before k on QEMU.
// None of these transfers has writeback or partial destination updates.
string Guest(const std::vector<Probe>& probes, bool big) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("guest.S");
  out << ".text\n.global _start\n_start:\n"
         "ldr x19,=buffer\nldr x20,=records\nmov x21,sp\nldr x22,=seed\n"
         "mov x16,#" << base << "\ncmp x19,x16\nb.ne failed\n";
  std::size_t bytes = 0;
  for (const auto& probe : probes) {
    for (auto input4 : probe.inputs4) {
      for (std::size_t completed = 0; completed <= probe.TraceCount(); ++completed) {
        out << "bl reset\nldr x4,=" << input4 << '\n';
        if (probe.frame) out << "add sp,x19,#" << entry_sp - base << '\n';
        const bool success = completed == probe.TraceCount();
        if (success) {
          out << "bl " << probe.name << "\n1: adr x16,1b\ncmp x30,x16\nb.ne failed\n";
          // Verify the guest return address before normalizing both its
          // restored value and saved bytes to the host's incoming X30.
          if (probe.call && probe.frame)
            out << "ldr x17,[x19,#" << spill_slot - base << "]\ncmp x17,x30\nb.ne failed\n"
                << "mov x17,#30\nstr x17,[x19,#" << spill_slot - base << "]\n";
          out << "mov x30,#30\n";
        } else {
          out << "mov x30,#30\n";
          Emit(out, probe, completed);
        }
        // Fault prefixes still own the frame. Check SP before restoring
        // the harness stack, leaving the spill bytes in the snapshot.
        if (probe.frame)
          out << "add x16,x19,#" << (success ? entry_sp : spill_slot) - base
              << "\ncmp sp,x16\nb.ne failed\nmov sp,x21\n";
        out << "mov x15,x30\nbl snapshot\n";
        bytes += record_bytes;
      }
    }
  }
  out << "mov x0,#1\nldr x1,=records\nldr x2,=" << bytes << R"(
mov x8,#64
svc #0
cmp x0,x2
b.ne failed
mov x0,#0
b exit
failed:
mov x0,#1
exit:
mov x8,#93
svc #0
reset:
)";
  for (std::size_t i = 0; i < registers.size(); ++i)
    if (i != 4) out << "ldr x" << i << ",=" << registers[i] << '\n';
  for (std::size_t i = 0; i < memory.size() * 8; i += 16)
    out << "ldp x16,x17,[x22,#" << i << "]\nstp x16,x17,[x19,#" << i << "]\n";
  out << "ret\nsnapshot:\ncmp sp,x21\nb.ne failed\n";
  for (std::size_t i = 0; i < registers.size(); i += 2)
    out << "stp x" << i << ",x" << i + 1 << ",[x20,#" << i * 8 << "]\n";
  out << "str x15,[x20,#" << registers.size() * 8 << "]\n";
  for (std::size_t i = 0; i < memory.size() * 8; i += 16)
    out << "ldp x16,x17,[x19,#" << i << "]\nstp x16,x17,[x20,#" << register_bytes + i << "]\n";
  out << "add x20,x20,#" << record_bytes << "\nret\n.ltorg\n.data\n.balign 16\nbuffer:\n.skip "
      << memory.size() * 8 << "\nseed:\n";
  for (auto word : memory) out << ".quad " << word << '\n';
  out << "records:\n.skip " << bytes << '\n';
  out.close();
  Assemble("guest", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=0x30000",
              "-Tdata=0x40000", "-e", "_start", "-o", "app", "probes.o", "guest.o"});
  auto output = RunChecked({big ? "qemu-aarch64_be" : "qemu-aarch64", "app"});
  Require(output.size() == bytes, "incomplete QEMU snapshots");
  return output;
}

string Host(const std::vector<Probe>& probes, const std::vector<string>& sources,
            const fs::path& native, const string& compiler, bool big) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("host.cc");
  out << "#define ABCD_TEST_MEMORY_BYTES " << base + memory.size() * 8 << '\n'
      << quality::HostRuntime(native / "memory_state.inc") << '\n';
  for (const auto& text : sources) out << text << '\n';
  out << "constexpr u64 base = " << base << ";\nconstexpr bool big = " << big << ";\n"
         "constexpr u64 memory_words[] = {";
  for (auto word : memory) out << word << "ull,";
  out << R"cpp(};
void encode(unsigned char* p, u64 value) {
  for (unsigned i = 0; i < 8; ++i)
    p[big ? 7 - i : i] = static_cast<unsigned char>(value >> (8 * i));
}
template<class View, class Inspect>
bool check_view(View (*run)(RegisterState&), Inspect inspect) {
  // The producer must read exactly once from X3+8. The returned address
  // itself need not be mapped. Even subscripting must not dereference it.
  for (u64 address : {base + 80, 0xfedcba9800000010ull}) {
    for (int fault : {-1, 0}) {
      RegisterState s;
      s.x3 = base;
      const auto old = s.x0;
      encode(s.memory.data() + base + 8, address);
      s.fault = fault;
      try {
        const auto view = run(s);
        if (fault == 0 || s.x0 != address || !inspect(view, address)) return false;
      } catch (int code) {
        if (fault != 0 || code != 1 || s.x0 != old) return false;
      }
      if (s.accesses != 1 || !s.last_tag_check || s.last_stack || s.x3 != base ||
          s.x30 != 30 || s.sp != 128 || s.n || s.z || s.c || s.v) return false;
    }
  }
  return true;
}
template<class Record>
bool check_fields(const Record& record, u64 address) {
  static_assert(std::is_same_v<decltype(record.field_0), abcd::native::GuestField<32>>);
  static_assert(std::is_same_v<decltype(record.field_8), abcd::native::GuestField<32>>);
  return record.address == address && record.field_0.address == address && record.field_8.address == address + 8;
}
template<class Record, class Array, u64 Offset, u64 Stride = 16>
bool check_array(const Array& array, u64 address) {
  static_assert(std::is_same_v<decltype(array[std::uint64_t{}]), Record>);
  static_assert(!requires { array.elements; });
  if (array.address != address) return false;
  for (u64 i : {0ull, 1ull, 2ull, 0x100000001ull, 0ull - 2, (1ull << 60) + 3})
    if (!check_fields(array[i], address + Offset + i * Stride)) return false;
  return true;
}
template<class Record, class Array>
bool check_displaced(const Array& array, u64 address) {
  static_assert(std::is_same_v<decltype(array.field_0), abcd::native::GuestField<64>>);
  static_assert(std::is_same_v<decltype(array.field_22), abcd::native::GuestField<16>>);
  return array.field_0.address == address && array.field_22.address == address + 22 &&
         check_array<Record, Array, 24>(array, address);
}
template<class Array, class Slices, u64 Outer, auto Inspect>
bool check_slices(const Slices& slices, u64 address) {
  static_assert(std::is_same_v<Slices, abcd::native::AddressArray<Outer, Array>>);
  static_assert(std::is_same_v<decltype(slices[std::uint64_t{}]), Array>);
  static_assert(!requires { slices.slices; });
  if (slices.base != address) return false;
  // With stride 8 the final index selects -8 modulo 2^64 for either
  // aligned base, wrapping the prefix and element zero.
  for (u64 i : {0ull, 1ull, 0ull - 1, 0x100000002ull, (1ull << 61) + 5, 0ull - address / 8 - 1})
    if (!Inspect(slices[i], address + i * Outer)) return false;
  return true;
}
bool capture(Procedure run, int count, const char* symbol, const char* accesses,
             bool frame, u64 input4) {
  for (int completed = 0; completed <= count; ++completed) {
    RegisterState s;
)cpp";
  for (std::size_t i = 0; i < registers.size(); ++i)
    if (i != 4) out << "    s.x" << i << " = " << registers[i] << "ull;\n";
  out << R"cpp(
    s.x4 = input4;
    const u64 entry_sp = frame ? base + sizeof(memory_words) : 128;
    if (frame) s.sp = entry_sp;
    for (unsigned i = 0; i < sizeof(memory_words) / 8; ++i)
      encode(s.memory.data() + base + 8 * i, memory_words[i]);
    const bool inject = completed < count;
    s.fault = inject ? completed : -1;
    bool faulted = false;
    try {
      run(s);
    } catch (int code) {
      if (code != 1) throw;
      faulted = true;
    }
    const bool stack = accesses[inject ? completed : count - 1] == 'S';
    const auto expected_sp = inject && frame ? entry_sp - 16 : entry_sp;
    if (faulted != inject || s.accesses != unsigned(completed + inject) ||
        s.last_stack != stack || s.last_tag_check == stack || s.sp != expected_sp ||
        s.x19 != 19 || s.x20 != 20 || s.x29 != 29 || s.n || s.z || s.c || s.v) {
      std::fprintf(stderr, "%s X4=%llu after %d accesses: fault=%d requests=%u stack=%d tag=%d SP=%llu\n",
                   symbol, input4, completed, faulted, s.accesses, s.last_stack, s.last_tag_check, s.sp);
      return false;
    }
    for (u64 value : {s.x0, s.x1, s.x2, s.x3, s.x4, s.x5, s.x6, s.x7, s.x8, s.x9, s.x30}) {
      unsigned char bytes[8];
      encode(bytes, value);
      if (std::fwrite(bytes, 1, 8, stdout) != 8) return false;
    }
    if (std::fwrite(s.memory.data() + base, 1, sizeof(memory_words), stdout) != sizeof(memory_words))
      return false;
  }
  return true;
}
int main() {
)cpp";
  std::size_t target = probes.size();
  for (const auto& probe : probes) {
    if (!probe.call) continue;
    const auto id = to_string(target++);
    if (!probe.call->returns_address) continue;
    const auto record = "ReturnView" + id;
    const auto run = "function_" + id + "_view";
    if (probe.call->index.empty()) {
      out << "  if (!check_view<" << record << ">(" << run << ", check_fields<" << record
          << ">)) return 2;\n";
    } else {
      const auto array = "ReturnArray" + id;
      const auto slices = "ReturnSlices" + id;
      out << "  if (!check_view<" << array << ">(" << run << ", check_array<" << record
          << ", " << array << ", 0>)) return 3;\n";
      out << "  if (!check_view<shifted::" << array << ">(shifted::" << run
          << ", check_array<shifted::" << record << ", shifted::" << array << ", 24>)) return 4;\n";
      out << "  if (!check_view<displaced::" << array << ">(displaced::" << run
          << ", check_displaced<displaced::" << record << ", displaced::" << array << ">)) return 5;\n";
      out << "  if (!check_view<sliced::" << slices << ">(sliced::" << run
          << ", check_slices<sliced::" << array << ", sliced::" << slices
          << ", 8, check_displaced<sliced::" << record << ", sliced::" << array << ">>)) return 6;\n";
      out << "  if (!check_view<large_stride::" << slices << ">(large_stride::" << run
          << ", check_slices<large_stride::" << array << ", large_stride::" << slices
          << ", (1ull << 63) + 8, check_array<large_stride::" << record << ", large_stride::" << array
          << ", 0, (1ull << 63) + 16>>)) return 7;\n";
    }
  }
  for (std::size_t i = 0; i < probes.size(); ++i) {
    const auto& probe = probes[i];
    string accesses;
    for (std::size_t step = 0; step < probe.TraceCount(); ++step)
      accesses += probe.steps[probe.StaticIndex(step)].stack ? 'S' : 'M';
    for (auto input4 : probe.inputs4)
      out << "  if (!capture(function_" << i << ", " << accesses.size() << ", \""
          << probe.name << "\", \"" << accesses << "\", " << probe.frame
          << ", " << input4 << "ull)) return 1;\n";
  }
  out << "  return std::fflush(stdout) != 0;\n}\n";
  out.close();
  const auto include = native.parent_path().parent_path() / "include";
  RunChecked({"ccache", compiler, "-std=c++20", "-O2", "-I", include.string(),
              "-c", "host.cc", "-o", "host.o"});
  RunChecked({compiler, "host.o", "-o", "host"});
  return RunChecked({"./host"});
}

void Compare(const string& cli, const fs::path& native, const string& compiler, bool big,
             const std::vector<Probe>& probes) {
  cli_fixture::Workspace workspace;
  const auto sources = Export(cli, probes, big);
  const auto expected = Guest(probes, big);
  const auto actual = Host(probes, sources, native, compiler, big);
  const string order = big ? "BE" : "LE";
  Require(actual.size() == expected.size(), order + " incomplete host snapshots");
  std::size_t pos = 0;
  std::size_t returns = 0;
  for (const auto& probe : probes) {
    for (auto input4 : probe.inputs4) {
      ++returns;
      for (std::size_t completed = 0; completed <= probe.TraceCount(); ++completed) {
        for (std::size_t i = 0; i < record_bytes; ++i, ++pos) {
          if (actual[pos] == expected[pos]) continue;
          const auto location = i < registers.size() * 8 ? "X" + to_string(i / 8)
                                : i < register_bytes ? "X30" : "buffer+" + to_string(i - register_bytes);
          const auto point = completed == probe.TraceCount() ? "return" :
              probe.steps[probe.StaticIndex(completed)].access;
          Require(false, order + " " + probe.name + " X4=" + to_string(input4) + " at " + point +
                         " " + location + " expected byte " + to_string(std::uint8_t(expected[pos])) +
                         " got " + to_string(std::uint8_t(actual[pos])));
        }
      }
    }
  }
  std::cout << order << ": " << returns << " returns and "
            << pos / record_bytes - returns << " fault prefixes\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_dereference_execution_test abcd host_cxx");
  const auto native = fs::canonical(__FILE__).parent_path();
  const auto cli = fs::absolute(argv[1]).string();
  const fs::path host(argv[2]);
  const auto compiler = host.has_parent_path() ? fs::absolute(host).string() : host.string();
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           "qemu-aarch64", "qemu-aarch64_be", cli.c_str(), compiler.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  for (bool big : {false, true}) {
    Compare(cli, native, compiler, big, Probes(big));
    Compare(cli, native, compiler, big, CallProbes());
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

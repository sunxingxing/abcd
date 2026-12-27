// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "abcd/abi/aapcs64.h"
#include "abcd/arm64/decode.h"
#include "abcd/native/recover.h"

namespace {
using namespace abcd;
using artifact::AddressIndex;
using artifact::AddressMember;
using artifact::AddressMembers;
using artifact::Source;
using std::string;

void Check(bool ok, std::source_location where = std::source_location::current()) {
  if (!ok) throw std::runtime_error("dereference check at line " + std::to_string(where.line()));
}

constexpr unsigned ret = 0xd65f03c0;
constexpr unsigned pointer = 0xf9400403;  // LDR X3,[X0,#8]
constexpr unsigned read_word = 0xb9400060;  // LDR W0,[X3]
constexpr unsigned read_double = 0xf9400060;  // LDR X0,[X3]
constexpr unsigned write_double = 0xf9000061;  // STR X1,[X3]

Source Recover(std::initializer_list<std::uint32_t> words) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (unsigned shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint8_t>(word >> shift));
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto result = native::Recover<abi::Aapcs64>(bytes, target);
  if (const auto* failure = std::get_if<artifact::Failure>(&result))
    throw std::runtime_error("rejected at " + std::to_string(failure->offset) + ": " +
                             string(failure->reason));
  auto source = std::get<Source>(std::move(result));
  Check(source.local_address_uses.empty() && source.address_arguments.empty());
  return source;
}

void Site(const Source& source, unsigned definition, unsigned offset, AddressMember member,
          AddressIndex index = {}, std::source_location where = std::source_location::current()) {
  const auto& sites = source.local_dereferences;
  const auto it = std::ranges::find(sites, offset, &artifact::LocalDereference::offset);
  Check(it != sites.end() && it->definition == definition && it->member == member &&
            it->index == index, where);
  const auto name = "loaded_address" + std::to_string(definition / 4 + 1);
  const auto declaration = source.text.find(name);
  Check(declaration != string::npos &&
            source.text.find(name, declaration + name.size()) != string::npos, where);
}

void Layout(const Source& source, unsigned definition, unsigned stride, const AddressMembers& members,
            std::source_location where = std::source_location::current()) {
  Check(source.pointee_layouts.size() == 1, where);
  const auto& layout = source.pointee_layouts.front();
  Check(layout.definition == definition && layout.stride == stride && layout.members == members, where);
}

void NoLayout(const Source& source, unsigned count,
              std::source_location where = std::source_location::current()) {
  Check(source.local_dereferences.size() == count && source.pointee_layouts.empty(), where);
  Check(source.text.find("GuestArray<") == string::npos, where);
  Check(source.text.find("pointee") == string::npos && source.text.find("elements") == string::npos,
        where);
  if (!count) Check(source.text.find("loaded_address") == string::npos, where);
}

void CheckNested() {
  // The second load consumes the first X3 before redefining it. Its
  // pointee's byte and halfword do not belong to either pointer slot.
  const auto s = Recover({pointer, 0xf9400063,  // LDR X3,[X3]
                          0x79c01068,          // LDRSH W8,[X3,#8]
                          0x39400069,          // LDRB W9,[X3]
                          0x11000508,          // ADD W8,W8,#1
                          0x79001068,          // STRH W8,[X3,#8]
                          0x39800460, ret});   // LDRSB X0,[X3,#1]
  Check(s.local_dereferences.size() == 5);
  Site(s, 0, 4, {0, 64, true, false, {.address = true}});
  Site(s, 4, 8, {8, 16, true, false, {.sign_to_32 = true}});
  Site(s, 4, 12, {0, 8, true, false, {.zero_to_32 = true}});
  Site(s, 4, 20, {8, 16, false, true});
  Site(s, 4, 24, {1, 8, true, false, {.sign_to_64 = true}});
  Check(s.pointee_layouts.size() == 2 && s.pointee_layouts[0].definition == 0 &&
        s.pointee_layouts[0].ScalarCell() &&
        s.pointee_layouts[0].members == AddressMembers{{0, 64, true, false, {.address = true}}});
  const auto link = s.text.find("loaded_address2 = cell1.load_le(s);");
  Check(s.text.find("GuestAddressField cell1{loaded_address1};") < link && link != string::npos);
  const auto& target = s.pointee_layouts[1];
  Check(target.definition == 4 && !target.stride &&
        target.members == AddressMembers{{0, 8, true, false, {.zero_to_32 = true}},
                   {1, 8, true, false, {.sign_to_64 = true}},
                   {8, 16, true, true, {.sign_to_32 = true}}});
  Check(s.parameter_layouts.size() == 1 && s.address_fields.empty());
  const auto& root = s.parameter_layouts.front();
  Check(root.base == 0 && root.members &&
        *root.members == AddressMembers{{8, 64, true, false, {.address = true}}});
  const auto first = s.text.find("pointee2.field_8.load_signed_le<32>(s)");
  const auto second = s.text.find("pointee2.field_0.load_le(s)");
  const auto store = s.text.find("pointee2.field_8.store_le(s, ");
  const auto last = s.text.find("pointee2.field_1.load_signed_le<64>(s)");
  Check(s.text.find("loaded_address2") < first && first < second && second < store &&
        store < last && last != string::npos);
}

void CheckDefinitions() {
  // Two loads of [X0,#8] are separate roots even though both define X3.
  // MOV X5,X3 is a copy, not a third root.
  const auto s = Recover({pointer, 0xaa0303e5, 0xb94000a8,  // MOV X5,X3; LDR W8,[X5]
                          pointer, 0xf9400460, ret});      // LDR X0,[X3,#8]
  NoLayout(s, 2);
  Site(s, 0, 8, {0, 32, true, false});
  Site(s, 12, 16, {8, 64, true, false});
  Check(s.text.find("loaded_address2") == string::npos);

  // Exercise the join planner as well as the straight-line planner.
  const auto guarded = Recover({pointer, 0xb4000042, write_double, read_double, ret});
  Layout(guarded, 0, 0, {{0, 64, true, true}});
  const auto store = guarded.text.find("cell1.store_le(s, ");
  const auto read = guarded.text.find("cell1.load_le(s)");
  Check(guarded.text.find("GuestField<64> cell1{loaded_address1};") < store &&
        store < read && read != string::npos);
  NoLayout(Recover({pointer, read_double, read_double, ret}), 2);
  NoLayout(Recover({pointer, write_double, write_double, ret}), 2);
  NoLayout(Recover({pointer, write_double, pointer, read_double, ret}), 2);
  Site(guarded, 0, 8, {0, 64, false, true});
  Site(guarded, 0, 12, {0, 64, true, false});
  // CBZ X2 selects two distinct physical producers of a shared Phi.
  NoLayout(Recover({0xb4000062, pointer, 0x14000002, 0xf9400803, read_word, ret}), 0);
}

void CheckIndices() {
  // SXTW applies only to the index. X4 is also the full-width store data.
  const auto array = Recover({pointer, 0xf864d868, 0xf824d864, ret});
  Check(array.local_dereferences.size() == 2);
  Site(array, 0, 4, {0, 64, true, false}, {4, 32, true, 8});
  Site(array, 0, 8, {0, 64, false, true}, {4, 32, true, 8});
  Layout(array, 0, 8, {{0, 64, true, true}});
  Check(array.text.find("GuestArray<64>") != string::npos);
  Check(array.text.find("].load_le(s)") < array.text.find("].store_le(s, "));
  Check(array.text.find("].store_le(s, ") != string::npos);
  const auto first = array.text.find("elements1[");
  Check(first != string::npos && first != array.text.rfind("elements1["));

  // The physical index is W4 even though MOV W4,W1 supplied its bits.
  const auto word = Recover({pointer, 0x2a0103e4, 0xb8645860, ret});  // LDR W0,[X3,W4,UXTW #2]
  Check(word.local_dereferences.size() == 1);
  Site(word, 0, 8, {0, 32, true, false}, {4, 32, false, 4});
  Layout(word, 0, 4, {{0, 32, true, false}});

  const auto unscaled = Recover({pointer, 0xf8646860, ret});  // LDR X0,[X3,X4]
  NoLayout(unscaled, 1);
  Site(unscaled, 0, 4, {0, 64, true, false}, {4, 64, false, 1});

  const auto mixed = Recover({pointer, 0xf8647868, read_double, ret});
  NoLayout(mixed, 2);
  Site(mixed, 0, 4, {0, 64, true, false}, {4, 64, false, 8});
  Site(mixed, 0, 8, {0, 64, true, false});
}

void CheckFrame() {
  constexpr unsigned allocate = 0xd10043ff, release = 0x910043ff;
  constexpr unsigned spill = 0xf90003e0, reload = 0xf94003e3;  // STR X0,[SP]; LDR X3,[SP]
  const auto intact = Recover({allocate, spill, reload, read_word, release, ret});
  NoLayout(intact, 0);
  Check(intact.parameter_layouts.size() == 1);
  const auto& entry = intact.parameter_layouts.front();
  Check(entry.base == 0 && entry.members && *entry.members == AddressMembers{{0, 32, true, false}});

  // A partial overwrite kills the entry identity, but the actual X3
  // reload still defines a usable pointer. The slot itself is not a field.
  const auto changed = Recover({allocate, spill, 0x390007e1, reload, read_word, release, ret});
  NoLayout(changed, 1);
  Site(changed, 12, 16, {0, 32, true, false});
  Check(changed.parameter_layouts.empty() && changed.address_fields.empty());
  Check(changed.text.find("s.load_le<32>(loaded_address4,") != string::npos);

  // Two reloads from the same clobbered slot still own distinct sites.
  // Together their uses would look like a record, separately they do not.
  const auto repeated = Recover({allocate, spill, 0x390007e1, reload, 0xf9400068,
                                 reload, 0xf9400460, release, ret});
  NoLayout(repeated, 2);
  Site(repeated, 12, 16, {0, 64, true, false});
  Site(repeated, 20, 24, {8, 64, true, false});

  // The first load feeds only a stack store. Its identity must not leak
  // through the spill into the second, independently faulting definition.
  const auto indirect = Recover({allocate, pointer, 0xf90003e3, reload, read_word, release, ret});
  NoLayout(indirect, 1);
  Site(indirect, 12, 16, {0, 32, true, false});
  Check(indirect.parameter_layouts.size() == 1 && indirect.parameter_layouts[0].members &&
        *indirect.parameter_layouts[0].members == AddressMembers{{8, 64, true, false}});
}

void CheckBoundaries() {
  // Discard only the layout when observed intervals overlap or begin
  // before the pointer. The independent instructions still have evidence.
  const auto overlap = Recover({pointer, 0xf9400068, 0xb9400460, ret});
  NoLayout(overlap, 2);
  Site(overlap, 0, 4, {0, 64, true, false});
  Site(overlap, 0, 8, {4, 32, true, false});
  const auto negative = Recover({pointer, 0xf85f8068, read_double, ret});  // LDUR X8,[X3,#-8]
  NoLayout(negative, 2);
  Site(negative, 0, 4, {-8, 64, true, false});
  Site(negative, 0, 8, {0, 64, true, false});

  NoLayout(Recover({0xb9400003, read_word, ret}), 0);  // LDR W3,[X0]
  NoLayout(Recover({0xb9800003, read_word, ret}), 0);  // LDRSW X3,[X0]
  NoLayout(Recover({pointer, 0x2a0303e3, read_word, ret}), 0);  // MOV W3,W3
  NoLayout(Recover({0xf8408403, read_word, ret}), 0);  // LDR X3,[X0],#8
  NoLayout(Recover({pointer, 0xf8408468, read_word, ret}), 0);  // LDR X8,[X3],#8
  NoLayout(Recover({pointer, 0xa9400861, ret}), 0);  // LDP X1,X2,[X3]
  NoLayout(Recover({pointer, 0xc8dffc60, ret}), 0);  // LDAR X0,[X3]
  NoLayout(Recover({pointer, 0xf9000023, ret}), 0);  // STR X3,[X1] uses X3 only as data.
}
}  // namespace

int main() try {
  CheckNested();
  CheckDefinitions();
  CheckIndices();
  CheckFrame();
  CheckBoundaries();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

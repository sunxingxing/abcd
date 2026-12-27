// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <optional>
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
using artifact::LocalDereference;
using artifact::Source;

void Check(bool ok, std::source_location where = std::source_location::current()) {
  if (!ok) throw std::runtime_error("element dereference check at line " + std::to_string(where.line()));
}

constexpr unsigned ret = 0xd65f03c0;
constexpr unsigned pointer = 0xf9400403;  // LDR X3,[X0,#8]
constexpr unsigned forward = 0x8b245065;  // ADD X5,X3,W4,UXTW #4
constexpr unsigned backward = 0xcb24d065;  // SUB X5,X3,W4,SXTW #4
constexpr unsigned scaled = 0x8b040c65;  // ADD X5,X3,X4,LSL #3
constexpr unsigned word = 0xb94000a8;  // LDR W8,[X5]
constexpr unsigned wide = 0xf94004a0;  // LDR X0,[X5,#8]
constexpr unsigned element = 0xf94000a0;  // LDR X0,[X5]
constexpr unsigned store = 0xf90004a1;  // STR X1,[X5,#8]
constexpr AddressIndex unsigned_word{4, 32, false, 16};
constexpr AddressIndex negative_signed_word{4, 32, true, 0 - std::uint64_t{16}};
constexpr AddressIndex doubleword{4, 64, false, 8};
constexpr AddressMember code{0, 32, true, false};
constexpr AddressMember total{8, 64, true, false};
constexpr AddressMember write_total{8, 64, false, true};
constexpr AddressMember value{0, 64, true, false};

Source Recover(std::initializer_list<std::uint32_t> words) {
  std::vector<std::uint8_t> bytes;
  for (auto instruction : words)
    for (unsigned shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint8_t>(instruction >> shift));
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto result = native::Recover<abi::Aapcs64>(bytes, target);
  if (const auto* failure = std::get_if<artifact::Failure>(&result))
    throw std::runtime_error("rejected at " + std::to_string(failure->offset) + ": " +
                             std::string(failure->reason));
  auto source = std::get<Source>(std::move(result));
  Check(source.local_address_uses.empty() && source.address_arguments.empty());
  return source;
}

void Sites(const Source& source, std::initializer_list<LocalDereference> expected,
           std::source_location where = std::source_location::current()) {
  Check(source.local_dereferences.size() == expected.size(), where);
  std::size_t i = 0;
  for (const auto& item : expected) {
    const auto& actual = source.local_dereferences[i++];
    Check(actual.definition == item.definition && actual.offset == item.offset &&
              actual.member == item.member && actual.index == item.index &&
              actual.index_offset == item.index_offset, where);
  }
}

void Layout(const Source& source, std::size_t definition, std::uint64_t stride,
            const AddressMembers& members, std::source_location where = std::source_location::current()) {
  Check(source.pointee_layouts.size() == 1, where);
  const auto& layout = source.pointee_layouts.front();
  Check(layout.definition == definition && layout.stride == stride && layout.members == members, where);
}

void ObservationsOnly(const Source& source, std::initializer_list<LocalDereference> expected,
                      std::source_location where = std::source_location::current()) {
  Sites(source, expected, where);
  Check(source.pointee_layouts.empty(), where);
  if (expected.size() == 0) {
    // A rejected index must not leak an address use into the root field.
    Check(source.parameter_layouts.size() == 1, where);
    const auto& root = source.parameter_layouts.front();
    Check(root.base == 0 && root.members && *root.members == AddressMembers{total}, where);
  }
}

void CheckAddressLifetime() {
  // Both sides of the ADD are copied. W4 supplies the index at byte 12,
  // then changes before either use. X9 still holds the earlier address.
  const auto copied = Recover({0x2a0203e4, pointer,  // MOV W4,W2
                               0xaa0303e6,          // MOV X6,X3
                               0x8b2450c5,          // ADD X5,X6,W4,UXTW #4
                               0xaa0503e9,          // MOV X9,X5
                               0x11000484,          // ADD W4,W4,#1
                               0xf9000521,          // STR X1,[X9,#8]
                               word,                // LDR W8,[X5]
                               0xf9400520, ret});   // LDR X0,[X9,#8]
  Sites(copied, {{4, 24, write_total, unsigned_word, 12},
                 {4, 28, code, unsigned_word, 12},
                 {4, 32, total, unsigned_word, 12}});
  Layout(copied, 4, 16, {code, {8, 64, true, true}});
  Check(copied.parameter_layouts.size() == 1 && copied.indexed_accesses.empty() &&
        copied.address_fields.empty());
  const auto& root = copied.parameter_layouts.front();
  Check(root.base == 0 && root.index == AddressIndex{} && root.members &&
        *root.members == AddressMembers{{8, 64, true, false, {.address = true}}});

  // The guarded store and the joined load use one immutable SUB result.
  // Only the coefficient is negative. The layout has a positive size.
  const auto guarded = Recover({pointer, backward, 0xb4000042, store, word, ret});  // CBZ X2,+8
  Sites(guarded, {{0, 12, write_total, negative_signed_word, 4},
                  {0, 16, code, negative_signed_word, 4}});
  Layout(guarded, 0, 16, {code, write_total});
}

void CheckIndexSites() {
  const auto packet = Recover({pointer, forward, word, wide, ret});
  Sites(packet, {{0, 8, code, unsigned_word, 4}, {0, 12, total, unsigned_word, 4}});
  Layout(packet, 0, 16, {code, total});

  const auto single = Recover({pointer, scaled, element, ret});
  Sites(single, {{0, 8, value, doubleword, 4}});
  Layout(single, 0, 8, {value});

  // Same physical index and scale, but here the memory instruction itself
  // consumes X4. There is no separate arithmetic instruction to reference.
  const auto direct = Recover({pointer, 0xf8647860, ret});  // LDR X0,[X3,X4,LSL #3]
  Sites(direct, {{0, 4, value, doubleword, std::nullopt}});
  Layout(direct, 0, 8, {value});

  // X4 changes between address computations. Caching the first ADD by
  // register or pointer identity would silently collapse the second site.
  const auto repeated = Recover({pointer, scaled, 0xf94000a8,  // LDR X8,[X5]
                                 0x91000484, scaled, element, ret});  // ADD X4,X4,#1
  Sites(repeated, {{0, 8, value, doubleword, 4}, {0, 20, value, doubleword, 16}});
  Layout(repeated, 0, 8, {value});

  // The element is itself a pointer. The last load gets a new root and
  // must not inherit the preceding index or its instruction offset.
  const auto nested = Recover({pointer, scaled, 0xf94000a3, 0xb9400060, ret});
  Sites(nested, {{0, 8, {0, 64, true, false, {.address = true}}, doubleword, 4},
                 {8, 12, code, {}, std::nullopt}});
  Layout(nested, 0, 8, {{0, 64, true, false, {.address = true}}});
  Check(nested.text.find("AddressArray<8, abcd::native::GuestAddressField>") != std::string::npos);
}

void CheckIntervals() {
  // The first pair fits exactly. A later field crossing the end revokes
  // the whole layout even though every individual address is still known.
  ObservationsOnly(Recover({pointer, forward, word, wide, 0xb94010a2, ret}),  // LDR W2,[X5,#16]
                   {{0, 8, code, unsigned_word, 4}, {0, 12, total, unsigned_word, 4},
                    {0, 16, {16, 32, true, false}, unsigned_word, 4}});
  ObservationsOnly(Recover({pointer, forward, word, 0xf840c0a0, ret}),  // LDUR X0,[X5,#12]
                   {{0, 8, code, unsigned_word, 4},
                    {0, 12, {12, 64, true, false}, unsigned_word, 4}});
  ObservationsOnly(Recover({pointer, forward, 0xf94000a8, 0xb94004a0, ret}),
                   {{0, 8, value, unsigned_word, 4},
                    {0, 12, {4, 32, true, false}, unsigned_word, 4}});
  ObservationsOnly(Recover({pointer, forward, 0xb85fc0a8, wide, ret}),  // LDUR W8,[X5,#-4]
                   {{0, 8, {-4, 32, true, false}, unsigned_word, 4},
                    {0, 12, total, unsigned_word, 4}});
  // A leading word is not the full element. Preserve both quantities.
  const auto leading = Recover({pointer, forward, word, ret});
  Sites(leading, {{0, 8, code, unsigned_word, 4}});
  Layout(leading, 0, 16, {code});
  Check(!leading.pointee_layouts.front().ScalarElementBits() &&
        leading.text.find("GuestArray<") == std::string::npos &&
        leading.text.find("item2.load_le(s)") != std::string::npos);
  const auto interior = Recover({pointer, backward, wide, store, ret});
  Layout(interior, 0, 16, {{8, 64, true, true}});
  Check(!interior.pointee_layouts.front().LeadingFieldBits() &&
        interior.text.find("item2.field_8.load_le(s)") != std::string::npos &&
        interior.text.find("item2.field_8.store_le(s,") != std::string::npos);
  ObservationsOnly(Recover({pointer, forward, word, scaled, element, ret}),
                   {{0, 8, code, unsigned_word, 4}, {0, 16, value, doubleword, 12}});
}

void CheckRejectedOrigins() {
  ObservationsOnly(Recover({pointer, 0x0b040c65, element, ret}), {});  // ADD W5,W3,W4,LSL #3
  ObservationsOnly(Recover({pointer, 0xab040c65, element, ret}), {});  // ADDS X5,X3,X4,LSL #3
  ObservationsOnly(Recover({pointer, 0xeb24d065, element, ret}), {});  // SUBS X5,X3,W4,SXTW #4
  ObservationsOnly(Recover({pointer, 0x8b440c65, element, ret}), {});  // ADD X5,X3,X4,LSR #3
  // Adding extended zero is a full-width copy, not a dynamic index.
  ObservationsOnly(Recover({pointer, 0x8b3f5065, element, ret}),
                   {{0, 8, value, {}, std::nullopt}});  // ADD X5,X3,WZR,UXTW #4
  ObservationsOnly(Recover({pointer, 0x2a0303e3, forward, word, ret}), {});  // MOV W3,W3
  ObservationsOnly(Recover({pointer, scaled, 0x2a0503e5, element, ret}), {});  // MOV W5,W5
  ObservationsOnly(Recover({pointer, scaled, 0x8b020ca5, element, ret}), {});  // ADD X5,X5,X2,LSL #3
  ObservationsOnly(Recover({pointer, scaled, 0xf86278a0, ret}), {});  // LDR X0,[X5,X2,LSL #3]
}
}  // namespace

int main() try {
  CheckAddressLifetime();
  CheckIndexSites();
  CheckIntervals();
  CheckRejectedOrigins();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

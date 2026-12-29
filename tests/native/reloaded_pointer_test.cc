// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cctype>
#include <cstddef>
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
#include "abcd/native/guest_field.h"
#include "abcd/native/recover.h"

namespace {
using namespace abcd;
using artifact::AddressMember;
using artifact::AddressMembers;
using artifact::LocalDereference;
using artifact::Source;
using std::string;

void Check(bool ok, std::source_location where = std::source_location::current()) {
  if (!ok) throw std::runtime_error("reloaded pointer check at line " + std::to_string(where.line()));
}

struct FrameState {
  std::uint64_t sp = 64, bits = 0;
  unsigned reads = 0;
  template <unsigned Width>
  void store_be(std::uint64_t address, std::uint64_t value, bool stack, bool tagged) {
    Check(Width == 16 && address == 48 && stack && !tagged);
    bits = value;
  }
  template <unsigned Width>
  std::uint64_t load_be(std::uint64_t address, bool stack, bool tagged) {
    Check(Width == 16 && address == 48 && stack && !tagged);
    if (++reads == 3) throw std::out_of_range("guest fault");
    return bits;
  }
};

void CheckFrameCell() {
  FrameState state;
  const native::GuestFrameSlot<16> slot{state.sp - 16};
  state.sp -= 32;
  slot.store_be(state, 0x8001u);
  Check(slot.load_signed_be<32>(state) == 0xffff8001u);
  state.bits = 17;  // An intervening write through an alias.
  Check(slot.load_be(state) == 17);
  try {
    (void)slot.load_be(state);
    Check(false);
  } catch (const std::out_of_range&) {
    Check(state.reads == 3);
  }
}

constexpr unsigned allocate = 0xd10043ff, release = 0x910043ff, ret = 0xd65f03c0;
constexpr unsigned pointer = 0xf9400404;  // LDR X4,[X0,#8]
constexpr unsigned save = 0xf90003e4;     // STR X4,[SP]
constexpr unsigned save_next = 0xf90007e4;
constexpr unsigned reload = 0xf94003e3;  // LDR X3,[SP]
constexpr unsigned reload_next = 0xf94007e3;
constexpr unsigned read_code = 0xb9400068;   // LDR W8,[X3]
constexpr unsigned read_total = 0xf9400469;  // LDR X9,[X3,#8]
constexpr unsigned skip = 0xb4000042;        // CBZ X2,+8
constexpr AddressMember code{0, 32, true, false};
constexpr AddressMember total{8, 64, true, false};

Source Recover(std::initializer_list<std::uint32_t> words,
               std::initializer_list<LocalDereference> sites,
               std::source_location where = std::source_location::current()) {
  std::vector<std::uint8_t> bytes;
  for (auto instruction : words)
    for (unsigned shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint8_t>(instruction >> shift));
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  auto result = native::Recover<abi::Aapcs64>(bytes, target);
  if (const auto* failure = std::get_if<artifact::Failure>(&result))
    throw std::runtime_error("rejected at " + std::to_string(failure->offset) + ": " +
                             string(failure->reason) + " on line " + std::to_string(where.line()));
  auto source = std::get<Source>(std::move(result));
  Check(source.local_address_uses.empty() && source.address_arguments.empty() &&
        source.local_dereferences.size() == sites.size(), where);
  std::size_t i = 0;
  for (const auto& site : sites) {
    const auto& actual = source.local_dereferences[i++];
    Check(actual.definition == site.definition && actual.offset == site.offset &&
          actual.member == site.member && actual.index == site.index &&
          actual.index_offset == site.index_offset, where);
  }
  std::erase_if(source.text, [](unsigned char c) { return std::isspace(c); });
  return source;
}

void Layout(const Source& source, std::size_t index, std::size_t store, std::int64_t displacement,
            const std::vector<std::size_t>& definitions, const AddressMembers& members,
            std::source_location where = std::source_location::current()) {
  Check(source.pointee_layouts.empty() && index < source.reloaded_pointee_layouts.size(), where);
  const auto& layout = source.reloaded_pointee_layouts[index];
  Check(layout.store == store && layout.displacement == displacement &&
        layout.definitions == definitions && layout.members == members, where);
  const auto type = "StoredRecord" + std::to_string(store / 4 + 1);
  const auto& text = source.text;
  const auto declaration = "struct" + type + "{";
  const auto declared = text.find(declaration);
  Check(declared != string::npos && declared == text.rfind(declaration), where);
  for (auto definition : definitions) {
    const auto id = std::to_string(definition / 4 + 1);
    const auto load = "constu64loaded_address" + id + "=stack_" +
                      std::to_string(-displacement) + ".load_le(s)";
    const auto instance = "const" + type + "pointee" + id + "{loaded_address" + id + "};";
    const auto loaded = text.find(load);
    const auto bound = text.find(instance);
    Check(loaded < bound && declared < bound && bound != string::npos &&
          loaded == text.rfind(load) && bound == text.rfind(instance), where);
    const auto use = text.find("pointee" + id + ".field_");
    Check(bound < use && use != string::npos, where);
  }
}

void NoSharing(const Source& source, std::source_location where = std::source_location::current()) {
  Check(source.reloaded_pointee_layouts.empty() && source.text.find("StoredRecord") == string::npos, where);
}

void CheckPhysicalReads() {
  // Only the second reload supports a cell. Both loads precede the write,
  // so the shared record must own both declarations.
  const auto shared = Recover({allocate, pointer, save, reload, read_code,
                               reload, read_total, 0xf9000469, release, ret},
                              {{12, 16, code}, {20, 24, total}, {20, 28, {8, 64, false, true}}});
  Check(shared.pointee_layouts.empty() && shared.reloaded_pointee_layouts.size() == 1 &&
        shared.text.find("cell6") == string::npos);
  Layout(shared, 0, 8, -16, {12, 20}, {code, {8, 64, true, true}});
  // Removing that provisional cell moves the array slot. Its explicit
  // ADD X5,X3,X2,LSL #3 must still materialize the correct element.
  const auto mixed = Recover({allocate, pointer, save, reload, read_code, reload, read_total,
                              0xf9000469, 0xf9400403, 0x8b020c65, 0xf94000a0, release, ret},
                             {{12, 16, code}, {20, 24, total}, {20, 28, {8, 64, false, true}},
                              {32, 40, {0, 64, true, false}, {2, 64, false, 8}, 36}});
  Check(mixed.reloaded_pointee_layouts.size() == 1 && mixed.pointee_layouts.size() == 1 &&
        mixed.pointee_layouts.front().definition == 32 &&
        mixed.text.find("item10=elements9[") != string::npos &&
        mixed.text.find("item10.load_le(s)") != string::npos);
  const auto source = Recover({allocate, pointer, save, reload, read_code, reload, read_total, release, ret},
                              {{12, 16, code}, {20, 24, total}});
  Check(source.reloaded_pointee_layouts.size() == 1);
  Layout(source, 0, 8, -16, {12, 20}, {code, total});
  Check(source.frame_slots.size() == 1);
  const auto& slot = source.frame_slots.front();
  Check(slot.offset == -16 && slot.bits == 64 && slot.loads == 2 && slot.stores == 1);
  // The original X4 only feeds the spill. Its entry member must not
  // inherit either field or the address use of a later load.
  Check(source.parameter_layouts.size() == 1 && source.address_fields.empty());
  const auto& entry = source.parameter_layouts.front();
  Check(entry.base == 0 && entry.members && *entry.members == AddressMembers{total});
  const auto& text = source.text;
  const auto saved = text.find("stack_16.store_le(s,");
  const auto loaded = text.find("loaded_address4=stack_16.load_le(s)");
  const auto first = text.find("pointee4.field_0.load_le(s)");
  const auto second = text.find("loaded_address6=stack_16.load_le(s)");
  const auto last = text.find("pointee6.field_8.load_le(s)");
  Check(saved < loaded && loaded < first && first < second && second < last && last != string::npos);

  // Two uses of one definition count once. A final store through the
  // loaded pointer may alias the frame, but cannot undo earlier reloads.
  constexpr AddressMember sign{0, 16, true, false, {.sign_to_32 = true}};
  constexpr AddressMember zero{0, 16, true, false, {.zero_to_32 = true}};
  constexpr AddressMember write{8, 64, false, true};
  const auto merged = Recover({allocate, pointer, save_next, reload_next,
                               0x79c00068, 0x79400069,  // LDRSH W8,[X3]; LDRH W9,[X3]
                               reload_next, 0xf9000461, release, ret},  // STR X1,[X3,#8]
                              {{12, 16, sign}, {12, 20, zero}, {24, 28, write}});
  Check(merged.reloaded_pointee_layouts.size() == 1);
  Layout(merged, 0, 8, -8, {12, 24},
         {{0, 16, true, false, {.sign_to_32 = true, .zero_to_32 = true}}, write});
  Check(merged.text.find("pointee4.field_0.load_signed_le<32>(s)") != string::npos &&
        merged.text.find("pointee4.field_0.load_le(s)") != string::npos &&
        merged.text.find("pointee7.field_8.store_le(s,") != string::npos);
}

void CheckSharedElements() {
  constexpr unsigned forward = 0x8b021065;   // ADD X5,X3,X2,LSL #4
  constexpr unsigned backward = 0xcb011065;  // SUB X5,X3,X1,LSL #4
  constexpr unsigned field = 0xb94000a8;     // LDR W8,[X5]
  constexpr unsigned tail = 0xf94004a9;      // LDR X9,[X5,#8]
  constexpr artifact::AddressIndex plus{2, 64, false, 16};
  constexpr artifact::AddressIndex minus{1, 64, false, std::uint64_t{0} - 16};
  const auto shared = Recover({allocate, pointer, save, reload, forward, field,
                               reload, backward, tail, release, ret},
                              {{12, 20, code, plus, 16}, {24, 32, total, minus, 28}});
  Check(shared.reloaded_pointee_layouts.size() == 1 && shared.pointee_layouts.size() == 2);
  const auto& layout = shared.reloaded_pointee_layouts.front();
  Check(layout.stride == 16 && layout.store == 8 && layout.displacement == -16 &&
        layout.definitions == std::vector<std::size_t>{12, 24} &&
        layout.members == AddressMembers{code, total});
  Check(shared.text.find("item5=elements4[") != string::npos &&
        shared.text.find("item8=elements7[0ull-") != string::npos);
  // A later incompatible observation must retract the whole shared type.
  NoSharing(Recover({allocate, pointer, save, reload, forward, field, reload, backward, tail,
                     reload, forward, 0xf94000a8, release, ret},
                    {{12, 20, code, plus, 16}, {24, 32, total, minus, 28},
                     {36, 44, {0, 64, true, false}, plus, 40}}));
}

void CheckStoreIdentity() {
  // The stores carry the same X4. Their first consumers arrive in reverse
  // order, so sorting by slot or first use would reverse the two layouts.
  const auto split = Recover({allocate, pointer, save_next, save, reload, read_code,
                              reload_next, read_total, reload, read_total, reload_next, read_code,
                              release, ret},
                             {{16, 20, code}, {24, 28, total}, {32, 36, total}, {40, 44, code}});
  Check(split.reloaded_pointee_layouts.size() == 2);
  Layout(split, 0, 8, -8, {24, 40}, {code, total});
  Layout(split, 1, 12, -16, {16, 32}, {code, total});

  // A second store of the same value into the same slot starts a new lifetime.
  NoSharing(Recover({allocate, pointer, save, reload, read_code, save, reload, read_total, release, ret},
                    {{12, 16, code}, {24, 28, total}}));
  // An actual entry pointer restored from the frame retains its existing projection.
  const auto entry = Recover({allocate, 0xf90003e0, reload, read_code, reload, read_total, release, ret}, {});
  NoSharing(entry);
  Check(entry.parameter_layouts.size() == 1 && entry.parameter_layouts[0].members &&
        *entry.parameter_layouts[0].members == AddressMembers{code, total});
}

void CheckControlFlow() {
  // The conditional store is disjoint, and both incoming edges carry
  // exactly the same earlier store at byte 8.
  const auto same = Recover({allocate, pointer, save, reload, read_code, skip,
                             save_next, reload, read_total, release, ret},
                            {{12, 16, code}, {28, 32, total}});
  Check(same.reloaded_pointee_layouts.size() == 1);
  Layout(same, 0, 8, -16, {12, 28}, {code, total});

  // Two diamonds reuse the first slot Phi. A second demand must see
  // its completed result, not a stale visiting mark or a different store.
  const auto nested = Recover({allocate, pointer, save, skip, save_next,
                               reload, read_code, 0xb4000041, save_next,
                               reload, read_total, release, ret},
                              {{20, 24, code}, {36, 40, total}});
  Check(nested.reloaded_pointee_layouts.size() == 1);
  Layout(nested, 0, 8, -16, {20, 36}, {code, total});

  // Each predecessor writes the very same X4 to the same bytes. Both
  // reloads share a Phi but no unique physical store reaches that Phi.
  NoSharing(Recover({allocate, pointer, 0xb4000062, save, 0x14000002, save,
                     reload, read_code, reload, read_total, release, ret},
                    {{24, 28, code}, {32, 36, total}}));
  NoSharing(Recover({allocate, pointer, skip, save, reload, read_code, reload, read_total, release, ret},
                    {{16, 20, code}, {24, 28, total}}));

  // The entry contribution alone looks unique. A later iteration can
  // reach the same reload from the store at the end of the loop body.
  NoSharing(Recover({allocate, pointer, save, reload, read_code, reload, read_total, save,
                     0xd1000442, 0xb5ffff42, release, ret},  // SUB X2,X2,#1; CBNZ X2,-24
                    {{12, 16, code}, {20, 24, total}}));
  // Only the neighboring slot changes. Both reloads keep the same
  // external definition through every iteration of the slot Phi.
  const auto loop = Recover({allocate, pointer, save, reload, read_code, reload, read_total,
                             save_next, 0xd1000442, 0xb5ffff42, release, ret},
                            {{12, 16, code}, {20, 24, total}});
  Check(loop.reloaded_pointee_layouts.size() == 1);
  Layout(loop, 0, 8, -16, {12, 20}, {code, total});
}

void CheckBarriers() {
  for (const auto barrier : {
           0xf9000041u,  // STR X1,[X2]: unknown external destination
           0xb90007e1u,  // STR W1,[SP,#4]: partial overlap
           0x390007e1u,  // STRB W1,[SP,#1]
       })
    NoSharing(Recover({allocate, pointer, save, reload, read_code, barrier,
                       reload, read_total, release, ret},
                      {{12, 16, code}, {24, 28, total}}));
  NoSharing(Recover({allocate, pointer, save, reload, read_code, 0x910003ea, 0xb9000541,
                     reload, read_total, release, ret},  // ADD X10,SP,#0; STR W1,[X10,#4]
                    {{12, 16, code}, {28, 32, total}}));
  NoSharing(Recover({allocate, pointer, save, reload, read_code, release, allocate,
                     reload, read_total, release, ret},
                    {{12, 16, code}, {28, 32, total}}));
  // Both loads see the same partial write. Neither can attribute all
  // eight bytes to it or fall through to the earlier complete store.
  NoSharing(Recover({allocate, pointer, save, 0xb90003e1, reload, read_code,
                     reload, read_total, release, ret},  // STR W1,[SP]
                    {{16, 20, code}, {24, 28, total}}));
  // Neither a narrow reload nor an extension is a full pointer reload.
  for (const auto narrow : {0xb94003e3u, 0xb98003e3u})  // LDR W3 / LDRSW X3,[SP]
    NoSharing(Recover({allocate, pointer, save, reload, read_code, narrow, read_total, release, ret},
                      {{12, 16, code}}));
}

void CheckMemberBoundaries() {
  const auto reject = [](unsigned read, AddressMember member) {
    NoSharing(Recover({allocate, pointer, save, reload, read_code, reload, read, release, ret},
                      {{12, 16, code}, {20, 24, member}}));
  };
  reject(0xb9400069, code);                  // LDR W9,[X3] repeats the only field.
  reject(0xf9400069, {0, 64, true, false});  // LDR X9,[X3] conflicts in width.
  reject(0xb8402069, {2, 32, true, false});  // LDUR W9,[X3,#2] overlaps.
  reject(0xf85f8069, {-8, 64, true, false});  // LDUR X9,[X3,#-8] precedes the base.
  // A third reload conflicts after two compatible fields.
  NoSharing(Recover({allocate, pointer, save, reload, read_code, reload, read_total,
                     reload, 0xb9400869, release, ret},  // LDR W9,[X3,#8]
                    {{12, 16, code}, {20, 24, total}, {28, 32, {8, 32, true, false}}}));
  const auto indexed = Recover({allocate, pointer, save, reload, read_code, reload,
                                0xf8647869, release, ret},  // LDR X9,[X3,X4,LSL #3]
                               {{12, 16, code}, {20, 24, {0, 64, true, false}, {4, 64, false, 8}}});
  NoSharing(indexed);
  Check(indexed.pointee_layouts.size() == 1 && indexed.pointee_layouts[0].definition == 20 &&
        indexed.pointee_layouts[0].stride == 8);
  // Neither definition owns an independent layout. Ignoring the dynamic
  // term would incorrectly form two apparently disjoint fixed members.
  const auto mixed = Recover({allocate, pointer, save, reload, read_total, reload,
                              0xf8626869, release, ret},  // LDR X9,[X3,X2]
                             {{12, 16, total}, {20, 24, {0, 64, true, false}, {2, 64, false, 1}}});
  NoSharing(mixed);
  Check(mixed.pointee_layouts.empty());
  const auto existing = Recover({allocate, pointer, save, reload, read_code, read_total,
                                 reload, read_total, release, ret},
                                {{12, 16, code}, {12, 20, total}, {24, 28, total}});
  NoSharing(existing);
  Check(existing.pointee_layouts.size() == 1 && existing.pointee_layouts[0].definition == 12 &&
        existing.pointee_layouts[0].members == AddressMembers{code, total});
}
}  // namespace

int main() try {
  CheckFrameCell();
  CheckPhysicalReads();
  CheckSharedElements();
  CheckStoreIdentity();
  CheckControlFlow();
  CheckBarriers();
  CheckMemberBoundaries();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

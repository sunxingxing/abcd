// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstdint>
#include <initializer_list>
#include <iostream>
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
using artifact::AddressMembers;
using artifact::Source;
using std::string;

void Check(bool ok, int line) {
  if (!ok) throw std::runtime_error("local address check failed at line " + std::to_string(line));
}
#define CHECK(condition) Check((condition), __LINE__)

using Code = std::vector<std::uint8_t>;
Code Words(std::initializer_list<std::uint32_t> words) {
  Code bytes;
  for (auto word : words)
    for (unsigned shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint8_t>(word >> shift));
  return bytes;
}

// Function indices double as fixed image slots, 64 instructions apart.
constexpr unsigned spacing = 64;
constexpr unsigned word_reader = 1, record_reader = 2, reference = 3, byte_reader = 4;
constexpr unsigned Branch(unsigned site, unsigned target, bool link = false, unsigned from = 0) {
  const auto delta = (target - from) * spacing - site;
  return (link ? 0x94000000u : 0x14000000u) | (delta & 0x03ffffffu);
}
constexpr unsigned ret = 0xd65f03c0, allocate = 0xd10043ff, release = 0x910043ff;
constexpr unsigned save_link = 0xf90007fe, restore_link = 0xf94007fe;  // [SP,#8]
constexpr unsigned reload = 0xf94003e3;  // LDR X3,[SP]
const AddressMembers word{{0, 32, true, false}};
const AddressMembers record{{0, 64, true, false}, {8, 16, true, false, {.zero_to_32 = true}}};

Source Recover(const native::CallIndex& index, unsigned id) {
  auto result = index.Recover(id);
  if (const auto* failure = std::get_if<artifact::Failure>(&result))
    throw std::runtime_error("function " + std::to_string(id) + " at " +
                             std::to_string(failure->offset) + ": " + string(failure->reason));
  return std::get<Source>(std::move(result));
}

std::vector<artifact::Function> Functions(std::initializer_list<const Code*> bodies) {
  std::vector<artifact::Function> functions;
  for (const auto* code : bodies) {
    functions.push_back({artifact::VirtualAddress{functions.size() * spacing * 4},
                         artifact::Evidence::kDefinedFunction, {}, *code, {}});
  }
  return functions;
}
template<class Verify>
void Exercise(const Code& caller, Verify verify) {
  const auto word_code = Words({0xb9400060, ret});  // LDR W0,[X3]
  const auto record_code = Words({
      0xf9400068, 0x79401060, 0x8b000100, ret});  // LDR X8,[X3]; LDRH W0,[X3,#8]; ADD X0,X8,X0
  // X1 supplies an address before a conditional overwrite. Its later
  // arithmetic use requires a genuine in/out reference to the original slot.
  const auto by_reference = Words({
      0xb40000c0, 0xaa0103e3, 0xb4000042, 0xaa0403e1,  // CBZ X0,6f; MOV X3,X1; CBZ X2,4f; MOV X1,X4
      0x91000428, Branch(5, word_reader, false, reference),  // ADD X8,X1,#1; B word_reader
      0xaa0503e3, Branch(7, byte_reader, false, reference)});  // MOV X3,X5; B byte_reader
  const auto byte_code = Words({0x39801460, ret});  // LDRSB X0,[X3,#5]
  // An unrelated caller uses the same target with a proven entry slot.
  constexpr unsigned sibling = 5;
  const auto entry = Words({0xaa0103e3, Branch(1, word_reader, false, sibling)});
  const auto functions = Functions({&caller, &word_code, &record_code, &by_reference, &byte_code, &entry});
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  const native::CallIndex index(functions, native::AddressModel::kFixed, target,
                                native::detail::Solve<abi::Aapcs64>);
  const auto cold = Recover(index, 0);
  verify(cold);
  // Recover the callees separately. Local projection must never modify
  // their immutable tables, or create local use sites in the leaves.
  for (auto id : {word_reader, record_reader}) {
    const auto leaf = Recover(index, id);
    CHECK(leaf.local_address_uses.empty() && leaf.parameter_layouts.size() == 1);
    const auto& shape = leaf.parameter_layouts.front();
    CHECK(shape.base == 3 && shape.members && *shape.members == (id == word_reader ? word : record));
  }
  const auto other = Recover(index, sibling);
  CHECK(other.local_address_uses.empty() && other.address_arguments.size() == 1);
  CHECK(other.address_arguments.front().base == 1 && other.address_arguments.front().argument == 3);
  const auto warm = Recover(index, 0);
  verify(warm);
  CHECK(cold.text == warm.text && cold.address_arguments == warm.address_arguments);
}

void Use(const Source& source, unsigned row, unsigned definition, unsigned offset, unsigned target) {
  const auto& use = source.local_address_uses.at(row);
  CHECK(use.definition == definition && use.offset == offset && use.target == target);
  const auto* shape = std::get_if<artifact::ParameterLayout>(&use.layout);
  CHECK(shape && shape->base == 3 && !shape->displacement && !shape->index.width);
  CHECK(shape->members && *shape->members == (target == word_reader ? word : record));
  const auto name = "loaded_address" + std::to_string(definition / 4 + 1);
  const auto declaration = "const u64 " + name + " = ";
  const auto start = source.text.find(declaration);
  CHECK(start != string::npos && source.text.find(name, start + declaration.size()) != string::npos);
  for (const auto& argument : source.address_arguments)
    CHECK(argument.offset != offset || argument.argument != shape->base);
}

void Absent(const Source& source) {
  CHECK(source.local_address_uses.empty());
  CHECK(source.text.find("loaded_address") == string::npos);
  for (const auto& field : source.address_fields) CHECK(!field.uses.address);
  for (const auto& shape : source.parameter_layouts) {
    CHECK(shape.members != nullptr);
    for (const auto& member : *shape.members) CHECK(!member.uses.address);
  }
}

void CheckLoads() {
  // A local pointer field is read from X0. The callee's two pointee
  // fields are not accesses through that same entry base.
  Exercise(Words({0xf9400403, Branch(1, record_reader)}), [](const Source& s) {
    CHECK(s.local_address_uses.size() == 1 && s.address_arguments.empty());
    Use(s, 0, 0, 4, record_reader);
    CHECK(s.local_dereferences.empty() && s.call_pointee_layouts.size() == 1);
    CHECK(s.text.find("read_2(s, pointee1.address)") != string::npos ||
          s.text.find("effect_2(s, pointee1.address)") != string::npos);
    CHECK(s.parameter_layouts.size() == 1);
    for (const auto& shape : s.parameter_layouts) {
      const AddressMembers field{{8, 64, true, false, {.address = true}}};
      CHECK(shape.base == 0 && !shape.through_call && shape.members && *shape.members == field);
    }
  });
  // STR X0,[SP]; STRB W1,[X2] may change those bytes. The subsequent
  // reload still supplies a pointer, but cannot be projected back to X0.
  Exercise(Words({allocate, 0xf90003e0, 0x39000041, reload, release, Branch(5, word_reader)}),
           [](const Source& s) {
    CHECK(s.local_address_uses.size() == 1 && s.address_arguments.empty());
    Use(s, 0, 12, 20, word_reader);
    const auto view = s.text.find("PointeeField<0, 32> pointee4{loaded_address4};");
    const auto call = s.text.find("read_1(s, pointee4.address)");
    CHECK(view < call && call != string::npos);
    CHECK(s.address_steps.empty());
    const AddressMembers byte_store{{0, 8, false, true}};
    CHECK(s.parameter_layouts.size() == 1 && s.parameter_layouts.front().base == 2 &&
          s.parameter_layouts.front().members && *s.parameter_layouts.front().members == byte_store);
  });
  // With the spill intact, the same physical load already has an entry proof.
  Exercise(Words({allocate, 0xf90003e0, reload, release, Branch(4, word_reader)}),
           [](const Source& s) {
    Absent(s);
    CHECK(s.address_arguments.size() == 1);
    const auto& arg = s.address_arguments.front();
    CHECK(arg.offset == 16 && arg.argument == 3 && arg.base == 0);
  });
}

void CheckSeparateUses() {
  // A repeated range has a parameter member, but no synthetic record.
  Exercise(Words({0xf9400008, 0xf9400003, Branch(2, word_reader)}), [](const Source& s) {
    CHECK(s.local_address_uses.size() == 1 && s.address_fields.empty());
    Use(s, 0, 4, 8, word_reader);
    const AddressMembers pointer{{0, 64, true, false, {.address = true}}};
    CHECK(s.parameter_layouts.size() == 1 && s.parameter_layouts.front().members &&
          *s.parameter_layouts.front().members == pointer);
  });

  // X19 is not touched by the first callee. Both MOV X3,X19 copies
  // consume the same LDR, but the two pointee layouts disagree at byte 0.
  Exercise(Words({allocate, save_link, 0xf90003f3, 0xf9400013,  // STR X19,[SP]; LDR X19,[X0]
                  0xaa1303e3, Branch(5, word_reader, true),
                  0xaa1303e3, Branch(7, record_reader, true),
                  0xf94003f3, restore_link, release, ret}),
           [](const Source& s) {
    CHECK(s.local_address_uses.size() == 2 && s.address_arguments.empty());
    Use(s, 0, 12, 20, word_reader);
    const AddressMembers pointer{{0, 64, true, false, {.address = true}}};
    CHECK(s.parameter_layouts.size() == 1 && s.parameter_layouts.front().members &&
          *s.parameter_layouts.front().members == pointer);
    Use(s, 1, 12, 28, record_reader);
    CHECK(s.text.find("const u64 loaded_address4 = ") == s.text.rfind("const u64 loaded_address4 = "));
  });

  // Reload the very same slot for each call. The stack value is not an
  // entry parameter, and the two physical reads have independent faults.
  Exercise(Words({allocate, save_link, 0xf9400008, 0xf90003e8,  // LDR X8,[X0]; STR X8,[SP]
                  reload, Branch(5, word_reader, true), reload, Branch(7, word_reader, true),
                  restore_link, release, ret}),
           [](const Source& s) {
    CHECK(s.local_address_uses.size() == 2 && s.address_arguments.empty());
    Use(s, 0, 16, 20, word_reader);
    // Passing a stack reload does not qualify the earlier non-stack load.
    const AddressMembers plain{{0, 64, true, false}};
    CHECK(s.parameter_layouts.size() == 1 && s.parameter_layouts.front().members &&
          *s.parameter_layouts.front().members == plain);
    Use(s, 1, 24, 28, word_reader);
    const auto first = s.text.find("read_1(s, pointee5.address)");
    const auto second = s.text.find("const u64 loaded_address7 = ");
    const auto last = s.text.find("read_1(s, pointee7.address)");
    CHECK(s.text.find("PointeeField<0, 32> pointee5{loaded_address5};") < first);
    CHECK(s.text.find("PointeeField<0, 32> pointee7{loaded_address7};", second) < last);
    CHECK(first < second && second < last && last != string::npos);
  });
}

void CheckAddressPropagation() {
  // X8 and X3 read the same field. Only the latter is passed to the reader.
  const auto loads = Words({0xf9400009, 0xf9400408, 0xf9400403, Branch(3, word_reader)});
  const auto reader = Words({0xb9400060, ret});  // LDR W0,[X3]
  const auto forward = Words({0xaa0203e0, Branch(1, 0, false, 2)});  // MOV X0,X2
  const auto overlap = Words({0xb9400c49, 0xaa0203e0, Branch(2, 0, false, 3)});  // LDR W9,[X2,#12]
  const auto functions = Functions({&loads, &reader, &forward, &overlap});
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  const native::CallIndex index(functions, native::AddressModel::kFixed, target,
                                native::detail::Solve<abi::Aapcs64>);
  const AddressMembers fields{{0, 64, true, false}, {8, 64, true, false, {.address = true}}};
  const auto inherited = Recover(index, 2);
  CHECK(inherited.parameter_layouts.size() == 1 && inherited.local_address_uses.empty());
  const auto& shape = inherited.parameter_layouts.front();
  CHECK(shape.base == 2 && shape.through_call && shape.members && *shape.members == fields);
  CHECK(inherited.address_fields.empty() && inherited.field_extensions.empty() &&
        inherited.field_updates.empty());

  // The narrow local access cuts across the pointer. Reject the whole
  // composite layout while retaining the argument and sibling evidence.
  const auto rejected = Recover(index, 3);
  CHECK(rejected.address_arguments.size() == 1 && rejected.address_arguments.front().base == 2);
  CHECK(rejected.parameter_layouts.empty() && rejected.address_steps.empty());
  CHECK(rejected.address_fields.empty() && rejected.local_address_uses.empty());

  const auto local = Recover(index, 0);
  CHECK(local.local_address_uses.size() == 1 && local.address_arguments.empty());
  Use(local, 0, 8, 12, word_reader);
  CHECK(local.text.find("loaded_address2") == string::npos);
  CHECK(local.parameter_layouts.size() == 1 && local.parameter_layouts.front().members &&
        *local.parameter_layouts.front().members == fields);
  CHECK(local.address_fields.size() == 2 && local.field_extensions.empty() && local.field_updates.empty());
  const auto& first = local.address_fields[0];
  const auto& second = local.address_fields[1];
  CHECK(first.base == 0 && first.displacement == 0 && first.bits == 64 &&
        first.loads == 1 && !first.uses.address);
  CHECK(second.base == 0 && second.displacement == 8 && second.bits == 64 &&
        second.loads == 2 && second.uses.address);
  CHECK(local.text.find("GuestField<64> field_0;") != string::npos);
  CHECK(local.text.find("GuestAddressField field_8;") != string::npos);
  const auto warm = Recover(index, 2);
  CHECK(warm.parameter_layouts.size() == 1 && warm.parameter_layouts.front().members == shape.members);
  CHECK(*shape.members == fields);
}

void CheckBoundaries() {
  // Neither destination width alone nor a subsequent full-width read
  // makes a narrow load or W copy into a complete pointer snapshot.
  for (const auto load : {0xb9400003u, 0xb9800003u})  // LDR W3,[X0]; LDRSW X3,[X0]
    Exercise(Words({load, Branch(1, word_reader)}), Absent);
  Exercise(Words({0xf9400008, 0x2a0803e3, Branch(2, word_reader)}), Absent);  // MOV W3,W8
  Exercise(Words({0xf8408403, Branch(1, word_reader)}), Absent);  // LDR X3,[X0],#8

  // A shared mutable name is not evidence for either physical load.
  Exercise(Words({0xb4000061, 0xf9400003, 0x14000002, 0xf9400403, Branch(4, word_reader)}),
           [](const Source& s) {
    Absent(s);
    CHECK(s.address_arguments.empty());
    CHECK(s.text.find("read_1(s, ") != string::npos);
  });

  // The reference slot is not a by-value snapshot, even though its
  // initial contents are a full pointer and the callee has a layout.
  Exercise(Words({0xf94000c1, Branch(1, reference)}), [](const Source& s) {
    Absent(s);
    CHECK(s.stateful_calls.size() == 1 && s.stateful_calls.front().references == (1u << 1));
    CHECK(s.stateful_calls.front().target == reference);
  });
}
}  // namespace

int main() try {
  CheckLoads();
  CheckSeparateUses();
  CheckAddressPropagation();
  CheckBoundaries();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

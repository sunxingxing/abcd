// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cctype>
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
using artifact::AddressMember;
using artifact::AddressMembers;
using artifact::Source;
using std::string;
using Code = std::vector<std::uint8_t>;

void Check(bool ok, std::source_location where = std::source_location::current()) {
  if (!ok) throw std::runtime_error("call pointee check at line " + std::to_string(where.line()));
}

Code Words(std::initializer_list<std::uint32_t> words) {
  Code bytes;
  for (auto instruction : words)
    for (unsigned shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<std::uint8_t>(instruction >> shift));
  return bytes;
}

// Each body occupies a separate slot of 64 instruction words.
constexpr unsigned spacing = 64;
constexpr unsigned word_reader = 1, total_reader = 2, wide_reader = 3, signed_reader = 4;
constexpr unsigned shifted_reader = 5, indexed_reader = 6, pair_reader = 7;
constexpr unsigned record_reader = 8;
constexpr unsigned advance_pointer = 9;
constexpr unsigned result_reader = 10;
constexpr unsigned Branch(unsigned site, unsigned target, bool link = false, unsigned from = 0) {
  const auto delta = (target - from) * spacing - site;
  return (link ? 0x94000000u : 0x14000000u) | (delta & 0x03ffffffu);
}

constexpr unsigned ret = 0xd65f03c0, allocate = 0xd10043ff, release = 0x910043ff;
constexpr unsigned save_link = 0xf90007fe, restore_link = 0xf94007fe;
constexpr unsigned load = 0xf9400003;        // LDR X3,[X0]
constexpr unsigned read_code = 0xb9400068;   // LDR W8,[X3]
constexpr unsigned read_total = 0xf9400469;  // LDR X9,[X3,#8]
constexpr unsigned read_byte = 0x39401068;   // LDRB W8,[X3,#4]
constexpr unsigned indirect = 0xf9400008;    // LDR X8,[X0]
constexpr unsigned spill = 0xf90003e8;       // STR X8,[SP]
constexpr unsigned reload = 0xf94003e3;      // LDR X3,[SP]
constexpr AddressMember code{0, 32, true, false};
constexpr AddressMember total{8, 64, true, false};
constexpr AddressMember wide{0, 64, true, false};
constexpr AddressMember byte{4, 8, true, false, {.zero_to_32 = true}};
constexpr AddressMember signed_byte{4, 8, true, false, {.sign_to_64 = true}};

Source Recover(const native::CallIndex& index, unsigned id) {
  auto result = index.Recover(id);
  if (const auto* failure = std::get_if<artifact::Failure>(&result))
    throw std::runtime_error("function " + std::to_string(id) + " at " +
                             std::to_string(failure->offset) + ": " + string(failure->reason));
  auto source = std::get<Source>(std::move(result));
  arm64::DefineFunction(source, id);
  std::erase_if(source.text, [](unsigned char c) { return std::isspace(c); });
  return source;
}

template<class Verify>
void Exercise(const Code& caller, Verify verify) {
  const Code bodies[]{
      caller,
      Words({0xb9400060, ret}),  // LDR W0,[X3]
      Words({0xf9400420, ret}),  // LDR X0,[X1,#8]
      Words({0xf9400060, ret}),  // LDR X0,[X3]
      Words({0x39801060, ret}),  // LDRSB X0,[X3,#4]
      Words({0x91002023, Branch(1, word_reader, false, shifted_reader)}),  // ADD X3,X1,#8
      Words({0xb8625860, ret}),  // LDR W0,[X3,W2,UXTW #2]
      Words({0xb9400028, 0xf9400460, 0x8b080000, ret}),  // W8=[X1]; X0=[X3+8]; X0+=X8
      Words({read_code, 0xf9400460, 0x8b080000, ret}),  // Both fields come from X3.
      Words({0x91004000, ret}),  // ADD X0,X0,#16
      Words({0xb9400000, ret}),  // LDR W0,[X0]
  };
  std::vector<artifact::Function> functions;
  for (const auto& body : bodies)
    functions.push_back({artifact::VirtualAddress{functions.size() * spacing * 4},
                         artifact::Evidence::kDefinedFunction, {}, body, {}});
  const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};
  const native::CallIndex index(functions, native::AddressModel::kFixed, target,
                                native::detail::Solve<abi::Aapcs64>);
  const auto cold = Recover(index, 0);
  verify(cold);
  // Merging a caller's fields must not extend the shared leaf summary.
  const auto leaf = Recover(index, word_reader);
  Check(leaf.call_pointee_layouts.empty() && leaf.parameter_layouts.size() == 1);
  const auto& shape = leaf.parameter_layouts.front();
  Check(shape.base == 3 && shape.members && *shape.members == AddressMembers{code});
  const auto warm = Recover(index, 0);
  verify(warm);
  Check(warm.text == cold.text && *shape.members == AddressMembers{code});
}

void Direct(const Source& source, std::size_t row, std::size_t definition, std::size_t offset,
            AddressMember member, std::source_location where = std::source_location::current()) {
  const auto& site = source.local_dereferences.at(row);
  Check(site.definition == definition && site.offset == offset && site.member == member &&
        site.index == artifact::AddressIndex{} && !site.index_offset, where);
}

void Argument(const Source& source, std::size_t row, std::size_t definition, std::size_t offset,
              unsigned target, unsigned slot, AddressMember member, std::int64_t displacement = 0,
              artifact::AddressIndex index = {}, artifact::AddressIndex caller_index = {},
              std::optional<std::size_t> index_offset = {},
              std::source_location where = std::source_location::current()) {
  const auto& use = source.local_address_uses.at(row);
  Check(use.definition == definition && use.offset == offset && use.target == target, where);
  Check(use.index == caller_index && use.index_offset == index_offset, where);
  const auto* shape = std::get_if<artifact::ParameterLayout>(&use.layout);
  Check(shape && shape->base == slot && shape->displacement == displacement &&
        shape->index == index && shape->members && *shape->members == AddressMembers{member}, where);
  for (const auto& entry : source.address_arguments)
    Check(entry.offset != offset || entry.argument != slot, where);
}

void Shared(const Source& source, std::size_t row, const std::vector<std::size_t>& definitions,
            const std::vector<std::size_t>& arguments, const AddressMembers& members,
            std::optional<std::size_t> store = {}, const string& origin = "loaded_address",
            std::source_location where = std::source_location::current()) {
  const auto& layout = source.call_pointee_layouts.at(row);
  Check(layout.definitions == definitions && layout.arguments == arguments &&
        layout.store == store && layout.members && *layout.members == members, where);
  const auto type = "CallRecord" + std::to_string(definitions.front() / 4 + 1);
  const auto& text = source.text;
  const auto declaration = "struct" + type + "{";
  const auto declared = text.find(declaration);
  Check(declared != string::npos && declared == text.rfind(declaration), where);
  for (auto definition : definitions) {
    const auto id = std::to_string(definition / 4 + 1);
    const auto load_name = "constu64" + origin + id + "=";
    const auto instance = "const" + type + "pointee" + id + "{" + origin + id + "};";
    const auto loaded = text.find(load_name);
    const auto bound = text.find(instance);
    Check(loaded < bound && declared < bound && bound != string::npos &&
          loaded == text.rfind(load_name) && bound == text.rfind(instance), where);
  }
}

void Absent(const Source& source, std::source_location where = std::source_location::current()) {
  Check(source.call_pointee_layouts.empty() && source.text.find("CallRecord") == string::npos, where);
}

void CheckOperandWidths() {
  // The result is 64 bits in every variant. Only an actual X1 read
  // requires the caller to supply the high word of that argument.
  constexpr unsigned read = 0xf9400408;  // LDR X8,[X0,#8]
  constexpr unsigned extended = 0x8b214100;  // ADD X0,X8,W1,UXTW
  constexpr unsigned signed_extended = 0x8b21c100;
  constexpr unsigned full = 0x8b010100;  // ADD X0,X8,X1
  for (auto operation : {extended, signed_extended, full}) {
    Exercise(Words({read, operation, ret}), [=](const Source& source) {
      const auto& parameters = source.memory_parameters;
      Check(source.load_result && parameters.base == 0 && (parameters.scalar_inputs & 2));
      Check(bool(parameters.wide_inputs & 2) == (operation == full));
      Check(source.text.find(operation == full ? "constu64input1" : "constu32input1") != string::npos);
      if (operation == extended)
        Check(source.text.find("value1+u64(input1)") != string::npos);
    });
  }
  Exercise(Words({read, extended | 8, full, ret}), [](const Source& source) {
    Check(source.load_result && (source.memory_parameters.wide_inputs & 2));
  });
}

void CheckForwarding() {
  // Callee X1 advances by eight before forwarding to X3. Its member is
  // relative to that anchor, but the merged record starts at the load.
  Exercise(Words({load, read_code, 0xaa0303e1, Branch(3, shifted_reader)}), [](const Source& s) {
    Check(s.local_dereferences.size() == 1 && s.local_address_uses.size() == 1 &&
          s.pointee_layouts.empty() && s.reloaded_pointee_layouts.empty());
    Direct(s, 0, 0, 4, code);
    Argument(s, 0, 0, 12, shifted_reader, 1, code, 8);
    Check(s.call_pointee_layouts.size() == 1);
    Shared(s, 0, {0}, {0}, {code, {8, 32, true, false}});
    const auto read = s.text.find("pointee1.field_0.load_le(s)");
    const auto copy = s.text.find("s.x1=", read);
    const auto call = s.text.find("effect_5(s,pointee1.address)");
    Check(read < copy && copy < call && call != string::npos);
    const AddressMembers root{{0, 64, true, false, {.address = true}}};
    Check(s.scalar_fields == 1 &&
          s.text.find("constabcd::native::GuestAddressFieldfield0{address0};") != string::npos &&
          s.text.find("loaded_address1=field0.load_le(s);") < read);
    Check(s.parameter_layouts.size() == 1 && s.parameter_layouts[0].members &&
          *s.parameter_layouts[0].members == root && s.address_fields.empty());
  });

  // Argument order (X1 then X3) is the reverse of the two definitions.
  Exercise(Words({load, 0xf9400401, read_code, 0xf9400429, Branch(4, pair_reader)}),
           [](const Source& s) {
    Check(s.local_dereferences.size() == 2 && s.local_address_uses.size() == 2 &&
          s.call_pointee_layouts.size() == 2 && s.pointee_layouts.empty());
    Direct(s, 0, 0, 8, code);
    Direct(s, 1, 4, 12, total);
    Argument(s, 0, 4, 16, pair_reader, 1, code);
    Argument(s, 1, 0, 16, pair_reader, 3, total);
    Shared(s, 0, {0}, {1}, {code, total});
    Shared(s, 1, {4}, {0}, {code, total});
    Check(s.text.find("loaded_address1=record0.field_0.load_le(s)") != string::npos &&
          s.text.find("loaded_address2=record0.field_8.load_le(s)") != string::npos);
    Check(s.text.find("effect_7(s,pointee2.address,pointee1.address)") != string::npos);
  });
}

void CheckMultipleCalls() {
  // Keep the pointer in X19 across two readers. Different slots do not
  // change its identity. A third, conflicting use must revoke the union.
  constexpr unsigned save = 0xf90003f3, restore = 0xf94003f3;
  constexpr unsigned keep = 0xf9400013, first = 0xaa1303e3, second = 0xaa1303e1;
  auto verify = [](const Source& s) {
    Check(s.local_dereferences.size() == 1 && s.pointee_layouts.empty());
    Direct(s, 0, 12, 16, byte);
    Argument(s, 0, 12, 24, word_reader, 3, code);
    Argument(s, 1, 12, 32, total_reader, 1, total);
  };
  Exercise(Words({allocate, save_link, save, keep, 0x39401268, first, Branch(6, word_reader, true),
                  second, Branch(8, total_reader, true), restore, restore_link, release, ret}),
           [&](const Source& s) {
    verify(s);
    Check(s.local_address_uses.size() == 2 && s.call_pointee_layouts.size() == 1);
    Shared(s, 0, {12}, {0, 1}, {code, byte, total});
    const auto local = s.text.find("pointee4.field_4.load_le(s)");
    const auto call = s.text.find("read_1(s,pointee4.address)");
    const auto next = s.text.find("read_2(s,pointee4.address)");
    Check(local < call && call < next && next != string::npos);
  });
  Exercise(Words({allocate, save_link, save, keep, 0x39401268, first, Branch(6, word_reader, true),
                  second, Branch(8, total_reader, true), first, Branch(10, wide_reader, true),
                  restore, restore_link, release, ret}), [&](const Source& s) {
    verify(s);
    Check(s.local_address_uses.size() == 3);
    Argument(s, 2, 12, 40, wide_reader, 3, wide);
    Absent(s);
  });
  // Two calls can describe the record without a direct observation.
  Exercise(Words({allocate, save_link, save, keep, first, Branch(5, word_reader, true),
                  second, Branch(7, total_reader, true), restore, restore_link, release, ret}),
           [](const Source& s) {
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 2);
    Argument(s, 0, 12, 20, word_reader, 3, code);
    Argument(s, 1, 12, 28, total_reader, 1, total);
    Check(s.pointee_layouts.empty() && s.call_pointee_layouts.size() == 1);
    Shared(s, 0, {12}, {0, 1}, {code, total});
    const auto call = s.text.find("read_1(s,pointee4.address)");
    const auto next = s.text.find("read_2(s,pointee4.address)");
    Check(call < next && next != string::npos);
  });
  // A late partial overlap must also invalidate a calls-only record.
  Exercise(Words({allocate, save_link, save, keep, first, Branch(5, word_reader, true),
                  second, Branch(7, total_reader, true), first, Branch(9, wide_reader, true),
                  restore, restore_link, release, ret}), [](const Source& s) {
    Absent(s);
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 3);
    Argument(s, 0, 12, 20, word_reader, 3, code);
    Argument(s, 1, 12, 28, total_reader, 1, total);
    Argument(s, 2, 12, 36, wide_reader, 3, wide);
  });
}

void CheckCallOnlyRecords() {
  // One argument already carries a complete two-field layout.
  Exercise(Words({load, Branch(1, record_reader)}), [](const Source& s) {
    Check(s.local_dereferences.empty() && s.pointee_layouts.empty() &&
          s.local_address_uses.size() == 1 && s.address_arguments.empty());
    const auto& use = s.local_address_uses.front();
    Check(use.definition == 0 && use.offset == 4 && use.target == record_reader &&
          use.index == artifact::AddressIndex{} && !use.index_offset);
    const auto* shape = std::get_if<artifact::ParameterLayout>(&use.layout);
    Check(shape && shape->base == 3 && !shape->displacement && shape->index == artifact::AddressIndex{} &&
          shape->members && *shape->members == AddressMembers{code, total});
    Check(s.call_pointee_layouts.size() == 1);
    Shared(s, 0, {0}, {0}, {code, total});
    Check(s.text.find("read_8(s,pointee1.address)") != string::npos ||
          s.text.find("effect_8(s,pointee1.address)") != string::npos);
  });

  // Two slots at the same call are distinct observations of one load.
  Exercise(Words({load, 0xaa0303e1, Branch(2, pair_reader)}), [](const Source& s) {
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 2 &&
          s.call_pointee_layouts.size() == 1 && s.pointee_layouts.empty());
    Argument(s, 0, 0, 8, pair_reader, 1, code);
    Argument(s, 1, 0, 8, pair_reader, 3, total);
    Shared(s, 0, {0}, {0, 1}, {code, total});
    Check(s.text.find("effect_7(s,pointee1.address,pointee1.address)") != string::npos);
  });

  // Reversing the reload order must not reverse the argument slots.
  constexpr unsigned reload_first = 0xf94003e1;  // LDR X1,[SP]
  Exercise(Words({allocate, indirect, spill, reload, reload_first, release, Branch(6, pair_reader)}),
           [](const Source& s) {
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 2 &&
          s.call_pointee_layouts.size() == 1 && s.reloaded_pointee_layouts.empty());
    Argument(s, 0, 16, 24, pair_reader, 1, code);
    Argument(s, 1, 12, 24, pair_reader, 3, total);
    Shared(s, 0, {12, 16}, {0, 1}, {code, total}, 8);
    Check(s.text.find("effect_7(s,pointee5.address,pointee4.address)") != string::npos);
  });
  // Select elements after two physical reloads. The argument order
  // reverses the reload order and each operand has its own subscript.
  constexpr unsigned select_first = 0x8b041021;  // ADD X1,X1,X4,LSL #4
  constexpr unsigned select_third = 0x8b051063;  // ADD X3,X3,X5,LSL #4
  Exercise(Words({allocate, indirect, spill, reload, select_third, reload_first, select_first,
                  release, Branch(8, pair_reader)}), [](const Source& s) {
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 2 &&
          s.pointee_layouts.size() == 2 && s.reloaded_pointee_layouts.size() == 1);
    Argument(s, 0, 20, 32, pair_reader, 1, code, 0, {}, {4, 64, false, 16}, 24);
    Argument(s, 1, 12, 32, pair_reader, 3, total, 0, {}, {5, 64, false, 16}, 16);
    const auto& view = s.reloaded_pointee_layouts.front();
    Check(view.store == 8 && view.stride == 16 && view.members == AddressMembers{code, total} &&
          view.definitions == std::vector<std::size_t>{12, 20} &&
          view.arguments == std::vector<std::size_t>{0, 1});
    Check(s.text.find("effect_7(s,item7.address,item5.address)") != string::npos);
  });
  Exercise(Words({allocate, indirect, spill, reload, select_third, reload_first,
                  0x8b041421, release, Branch(8, pair_reader)}), [](const Source& s) {
    Check(s.pointee_layouts.size() == 2 && s.reloaded_pointee_layouts.empty());
  });
  // Both selected views stand on their own, but the callee reads eight
  // bytes over the caller's four-byte field. Preserve both local views.
  Exercise(Words({allocate, indirect, spill, reload, select_third, read_code, reload, select_third,
                  release, Branch(9, wide_reader)}), [](const Source& s) {
    Check(s.reloaded_pointee_layouts.empty() && s.pointee_layouts.size() == 2 &&
          s.pointee_layouts[0].members == AddressMembers{code} &&
          s.pointee_layouts[1].members == AddressMembers{wide});
    Check(s.text.find("read_3(s,item8.address)") != string::npos);
  });
  // The same bytes written again are a different reaching definition.
  Exercise(Words({allocate, indirect, spill, reload, spill, reload_first, release, Branch(7, pair_reader)}),
           [](const Source& s) {
    Absent(s);
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 2);
    Argument(s, 0, 20, 28, pair_reader, 1, code);
    Argument(s, 1, 12, 28, pair_reader, 3, total);
  });

  // X1 is the root, X3 selects an element. Their fields do not share coordinates.
  Exercise(Words({load, 0xaa0303e1, 0x8b041063, Branch(3, pair_reader)}), [](const Source& s) {
    Absent(s);
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 2 &&
          s.pointee_layouts.empty());
    Argument(s, 0, 0, 12, pair_reader, 1, code);
    Argument(s, 1, 0, 12, pair_reader, 3, total, 0, {}, {4, 64, false, 16}, 8);
  });
  Exercise(Words({load, Branch(1, word_reader)}), [](const Source& s) {
    Absent(s);
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 1);
    Argument(s, 0, 0, 4, word_reader, 3, code);
    const auto view = s.text.find("PointeeField<0,32>pointee1{loaded_address1};");
    const auto call = s.text.find("read_1(s,pointee1.address)");
    Check(view < call && call != string::npos);
  });
}

void CheckExistingLayouts() {
  // The callee's signed byte use enriches the shared view only.
  Exercise(Words({load, read_byte, read_total, Branch(3, signed_reader)}), [](const Source& s) {
    Check(s.local_dereferences.size() == 2 && s.local_address_uses.size() == 1);
    Direct(s, 0, 0, 4, byte);
    Direct(s, 1, 0, 8, total);
    Argument(s, 0, 0, 12, signed_reader, 3, signed_byte);
    Check(s.pointee_layouts.size() == 1 &&
          s.pointee_layouts[0].members == AddressMembers{byte, total});
    Check(s.call_pointee_layouts.size() == 1);
    Shared(s, 0, {0}, {0}, {{4, 8, true, false, {.sign_to_64 = true, .zero_to_32 = true}}, total});
    Check(s.text.find("read_4(s,pointee1.address)") != string::npos);
  });
  // A wide read covering the local byte is a partial overlap. Keep the
  // local record and the real argument even though no shared type fits.
  Exercise(Words({load, read_byte, read_total, Branch(3, wide_reader)}), [](const Source& s) {
    Absent(s);
    Check(s.local_dereferences.size() == 2 && s.local_address_uses.size() == 1 &&
          s.pointee_layouts.size() == 1 && s.pointee_layouts[0].members == AddressMembers{byte, total});
    Argument(s, 0, 0, 12, wide_reader, 3, wide);
    Check(s.text.find("pointee1.field_4.load_le(s)") != string::npos &&
          s.text.find("read_3(s,loaded_address1)") != string::npos);
    Check(s.text.find("PointeeField<") == string::npos);
  });
}

void CheckReloads() {
  // Two independent reloads: the first supplies only a direct read, the
  // second only the call. The physical spill is their sole common proof.
  Exercise(Words({allocate, indirect, spill, reload, read_total, reload, release, Branch(7, word_reader)}),
           [](const Source& s) {
    Check(s.local_dereferences.size() == 1 && s.local_address_uses.size() == 1 &&
          s.pointee_layouts.empty() && s.reloaded_pointee_layouts.empty());
    Direct(s, 0, 12, 16, total);
    Argument(s, 0, 20, 28, word_reader, 3, code);
    Check(s.call_pointee_layouts.size() == 1);
    Shared(s, 0, {12, 20}, {0}, {code, total}, 8);
    const auto first = s.text.find("loaded_address4=stack_16.load_le(s)");
    const auto read = s.text.find("pointee4.field_8.load_le(s)");
    const auto second = s.text.find("loaded_address6=stack_16.load_le(s)");
    const auto call = s.text.find("read_1(s,pointee6.address)");
    Check(first < read && read < second && second < call && call != string::npos);
  });
  for (const auto barrier : {spill, 0xf9000041u, 0xb90007e1u}) {
    // Same value stored again, unknown destination, or partial overwrite.
    Exercise(Words({allocate, indirect, spill, reload, read_total, barrier, reload, release,
                    Branch(8, word_reader)}), [](const Source& s) {
      Absent(s);
      Check(s.local_dereferences.size() == 1 && s.local_address_uses.size() == 1);
      Direct(s, 0, 12, 16, total);
      Argument(s, 0, 24, 32, word_reader, 3, code);
    });
  }

  // A record already justified by two direct reloads keeps its own instances.
  Exercise(Words({allocate, indirect, spill, reload, read_total, reload, read_code,
                  release, Branch(8, signed_reader)}), [](const Source& s) {
    Absent(s);
    Check(s.local_dereferences.size() == 2 && s.local_address_uses.size() == 1 &&
          s.reloaded_pointee_layouts.size() == 1);
    Argument(s, 0, 20, 32, signed_reader, 3, signed_byte);
    const auto& layout = s.reloaded_pointee_layouts.front();
    Check(layout.store == 8 && layout.displacement == -16 &&
          layout.definitions == std::vector<std::size_t>{12, 20} &&
          layout.members == AddressMembers{code, total});
    Check(s.text.find("constStoredRecord3pointee6{loaded_address6};") != string::npos);
  });
}

void ElementRead(const Source& source, std::size_t offset, AddressMember member,
                 artifact::AddressIndex index,
                 std::source_location where = std::source_location::current()) {
  Check(source.local_dereferences.size() == 1 && source.local_address_uses.size() == 1, where);
  const auto& read = source.local_dereferences.front();
  Check(read.definition == 0 && read.index_offset == 4 && read.offset == offset &&
        read.index == index && read.member == member, where);
}

std::size_t RecordArray(const Source& source, unsigned id, const string& origin,
                        std::source_location where = std::source_location::current()) {
  const auto& text = source.text;
  const auto suffix = std::to_string(id);
  const auto type = "Element" + suffix;
  const auto record = "struct" + type + "{";
  const auto declaration = "constabcd::native::AddressArray<16," + type + ">elements" +
                           suffix + "{" + origin + "};";
  const auto start = text.find(record);
  const auto first = text.find("GuestField<32>field_0{", start);
  const auto last = text.find("GuestField<64>field_8{", first);
  const auto array = text.find(declaration);
  Check(start < first && first < last && last < array && array != string::npos &&
        start == text.rfind(record) && array == text.rfind(declaration) &&
        text.find("GuestArray<") == string::npos, where);
  return array;
}

void NoElementView(const Source& source,
                   std::source_location where = std::source_location::current()) {
  Absent(source, where);
  Check(source.pointee_layouts.empty() && source.text.find("structElement") == string::npos &&
        source.text.find("elements1[") == string::npos &&
        source.text.find("constautoitem") == string::npos, where);
}

void CheckElementCalls() {
  constexpr unsigned advance = 0x8b041063;  // ADD X3,X3,X4,LSL #4
  constexpr unsigned retreat = 0xcb24d063;  // SUB X3,X3,W4,SXTW #4
  constexpr artifact::AddressIndex forward{4, 64, false, 16};
  constexpr artifact::AddressIndex backward{4, 32, true, 0 - std::uint64_t{16}};
  for (auto operation : {advance, retreat}) {
    // X4 changes before both uses. The call must consume the same saved
    // element address as the field read, including for a negative stride.
    Exercise(Words({load, operation, 0x91000484, read_total, Branch(4, word_reader)}),
             [=](const Source& s) {
      const auto index = operation == advance ? forward : backward;
      ElementRead(s, 12, total, index);
      Argument(s, 0, 0, 16, word_reader, 3, code, 0, {}, index, 4);
      Absent(s);
      Check(s.pointee_layouts.size() == 1);
      const auto& layout = s.pointee_layouts.front();
      Check(layout.definition == 0 && layout.stride == 16 &&
            layout.members == AddressMembers{code, total});
      const auto array = RecordArray(s, 1, "loaded_address1");
      const auto item = s.text.find("constautoitem2=elements1[");
      const auto change = s.text.find("s.x4=");
      const auto field = s.text.find("item2.field_8.load_le(s)");
      const auto call = s.text.find("read_1(s,item2.address)");
      Check(array < item && item < change && change < field && field < call && call != string::npos);
      Check(s.text.find("elements1[") == s.text.rfind("elements1["));
    });
  }

  // Two independent subscripts of X8 share only the type. Both selected
  // addresses must still reach their own ABI slots at this one call.
  Exercise(Words({indirect, 0x8b041101, 0x8b051103, Branch(3, pair_reader)}), [](const Source& s) {
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 2);
    Argument(s, 0, 0, 12, pair_reader, 1, code, 0, {}, {4, 64, false, 16}, 4);
    Argument(s, 1, 0, 12, pair_reader, 3, total, 0, {}, {5, 64, false, 16}, 8);
    Check(s.pointee_layouts.size() == 1 && s.pointee_layouts[0].stride == 16 &&
          s.pointee_layouts[0].members == AddressMembers{code, total});
    const auto array = RecordArray(s, 1, "loaded_address1");
    const auto first = s.text.find("constautoitem2=elements1[");
    const auto second = s.text.find("constautoitem3=elements1[");
    const auto call = s.text.find("item2.address,item3.address)");
    Check(array < first && first < second && second < call && call != string::npos);
    const auto left = s.text.find("elements1[");
    const auto right = s.text.rfind("elements1[");
    Check(first < left && left < second && second < right && right < call &&
          s.text.find("elements1[", left + 1) == right);
    Check(s.text.substr(left, s.text.find(']', left) - left) !=
          s.text.substr(right, s.text.find(']', right) - right));
  });

  // A complete scalar element needs no separate direct observation.
  Exercise(Words({load, 0x8b244863, Branch(2, word_reader)}), [](const Source& s) {
    Argument(s, 0, 0, 8, word_reader, 3, code, 0, {}, {4, 32, false, 4}, 4);
    Absent(s);
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 1 &&
          s.pointee_layouts.size() == 1);
    const auto& layout = s.pointee_layouts.front();
    Check(layout.definition == 0 && layout.stride == 4 && layout.members == AddressMembers{code});
    const auto element = s.text.find("elements1[");
    Check(s.text.find("constabcd::native::GuestArray<32>elements1{loaded_address1};") < element &&
          s.text.find("structElement") == string::npos);
    Check(element != string::npos && element == s.text.rfind("elements1["));
  });

  // The second definition has two valid local fields even if the callee
  // conflicts with the first or consumes the unselected base. That local
  // fallback is not a proof that every use belongs to the shared array.
  for (const bool fixed : {false, true}) {
    const auto select = fixed ? 0x8b041065u : advance;  // ADD X5 or X3,X3,X4,LSL #4
    const auto first = fixed ? 0xb94000a8u : read_code;
    const auto last = fixed ? 0xf94004a9u : read_total;
    Exercise(Words({allocate, indirect, spill, reload, advance, read_total, reload,
                    select, first, last, release, Branch(11, wide_reader)}), [=](const Source& s) {
      Check(s.local_address_uses.size() == 1 && s.local_address_uses[0].index_offset.has_value() != fixed);
      Check(s.reloaded_pointee_layouts.empty() && s.pointee_layouts.size() == 2);
      Check(s.pointee_layouts.back().members == AddressMembers{code, total});
    });
  }

  // The local byte overlaps the callee's wide read.
  Exercise(Words({load, advance, read_byte, Branch(3, wide_reader)}), [=](const Source& s) {
    ElementRead(s, 8, byte, forward);
    Argument(s, 0, 0, 12, wide_reader, 3, wide, 0, {}, forward, 4);
    NoElementView(s);
  });

  // X1 = X3 + X4 * 8. The callee's field starts in the next element.
  Exercise(Words({load, 0x8b040c61, 0xb9400028, Branch(3, total_reader)}), [](const Source& s) {
    constexpr artifact::AddressIndex index{4, 64, false, 8};
    ElementRead(s, 8, code, index);
    Argument(s, 0, 0, 12, total_reader, 1, total, 0, {}, index, 4);
    NoElementView(s);
  });

  // The fields fit either stride, but the two ADDs disagree on the scale.
  Exercise(Words({load, 0x8b040c65, 0x394010a8, advance, Branch(4, word_reader)}),
           [=](const Source& s) {
    ElementRead(s, 8, byte, {4, 64, false, 8});
    Argument(s, 0, 0, 16, word_reader, 3, code, 0, {}, forward, 12);
    NoElementView(s);
  });
}

// All callers below save LR, then call at byte 8. The normal result is
// a distinct origin, even when the callee itself reads a pointer field.
void Returned(const Source& source, unsigned target,
              std::source_location where = std::source_location::current()) {
  Check(source.returned_addresses.size() == 1, where);
  const auto& result = source.returned_addresses.front();
  Check(result.definition == 8 && result.target == target && result.result_register == 0, where);
  const auto& text = source.text;
  const auto declaration = "constu64returned_address3=";
  const auto call = string(target == advance_pointer ? "scalar_" : "read_") +
                    std::to_string(target) + "(";
  const auto start = text.find(declaration + call);
  Check(text.find("s.x30=") < start && start != string::npos && start == text.rfind(declaration), where);
  Check(text.find("loaded_address3=") == string::npos, where);
}

void CheckReturnedAddresses() {
  constexpr unsigned copy = 0xaa0003e3;  // MOV X3,X0
  constexpr unsigned advance = Branch(2, advance_pointer, true);
  constexpr unsigned reader = Branch(2, wide_reader, true);
  // The last load overwrites X0, but its address still reads the call result.
  Exercise(Words({allocate, save_link, advance, 0xb9400008, 0xf9400400,
                  restore_link, release, ret}), [](const Source& s) {
    Returned(s, advance_pointer);
    Check(s.local_address_uses.empty() && s.local_dereferences.size() == 2);
    Direct(s, 0, 8, 12, code);
    Direct(s, 1, 8, 16, total);
    Check(s.pointee_layouts.size() == 1);
    const auto& layout = s.pointee_layouts.front();
    Check(layout.definition == 8 && !layout.stride && layout.members == AddressMembers{code, total});
    const auto first = s.text.find("pointee3.field_0.load_le(s)");
    const auto last = s.text.find("pointee3.field_8.load_le(s)");
    Check(s.text.find("constu64returned_address3=") < first && first < last && last != string::npos);
  });

  // An immutable copy reaches both a direct field and another BL.
  Exercise(Words({allocate, save_link, reader, copy, read_total, Branch(5, word_reader, true),
                  restore_link, release, ret}), [](const Source& s) {
    Returned(s, wide_reader);
    Check(s.local_dereferences.size() == 1 && s.local_address_uses.size() == 1 &&
          s.pointee_layouts.empty() && s.call_pointee_layouts.size() == 1);
    Direct(s, 0, 8, 16, total);
    Argument(s, 0, 8, 20, word_reader, 3, code);
    Shared(s, 0, {8}, {0}, {code, total}, {}, "returned_address");
    const auto record = s.text.find("constCallRecord3pointee3{returned_address3};");
    const auto field = s.text.find("pointee3.field_8.load_le(s)");
    const auto call = s.text.find("read_1(s,pointee3.address)");
    Check(s.text.find("constu64returned_address3=") < record && record < field &&
          field < call && call != string::npos);
  });

  // The by-value argument alone proves an address use, but not a record.
  Exercise(Words({allocate, save_link, advance, restore_link, release, Branch(5, result_reader)}),
           [](const Source& s) {
    Returned(s, advance_pointer);
    Check(s.local_dereferences.empty() && s.local_address_uses.size() == 1 &&
          s.pointee_layouts.empty());
    Argument(s, 0, 8, 20, result_reader, 0, code);
    Absent(s);
    const auto view = s.text.find("PointeeField<0,32>pointee3{returned_address3};");
    const auto call = s.text.find("read_10(s,pointee3.address)");
    Check(s.text.find("constu64returned_address3=") < view && view < call && call != string::npos);
  });

  // ADD X3,X3,X4,LSL #4 selects one element before the read and tail transfer.
  Exercise(Words({allocate, save_link, advance, copy, 0x8b041063, read_total,
                  restore_link, release, Branch(8, word_reader)}), [](const Source& s) {
    Returned(s, advance_pointer);
    constexpr artifact::AddressIndex index{4, 64, false, 16};
    Check(s.local_dereferences.size() == 1 && s.local_address_uses.size() == 1);
    const auto& read = s.local_dereferences.front();
    Check(read.definition == 8 && read.offset == 20 && read.index_offset == 16 &&
          read.index == index && read.member == total);
    Argument(s, 0, 8, 32, word_reader, 3, code, 0, {}, index, 16);
    Absent(s);
    Check(s.pointee_layouts.size() == 1);
    const auto& layout = s.pointee_layouts.front();
    Check(layout.definition == 8 && layout.stride == 16 && layout.members == AddressMembers{code, total});
    const auto array = RecordArray(s, 3, "returned_address3");
    const auto item = s.text.find("constautoitem5=elements3[");
    const auto field = s.text.find("item5.field_8.load_le(s)");
    const auto call = s.text.find("read_1(s,item5.address)");
    Check(array < item && item < field && field < call && call != string::npos);
    Check(s.text.find("elements3[") == s.text.rfind("elements3["));
  });

  auto rejected = [](const Source& s) {
    Check(s.returned_addresses.empty() && s.text.find("returned_address") == string::npos);
    Check(s.local_dereferences.empty() && s.local_address_uses.empty() && s.pointee_layouts.empty());
    Absent(s);
  };
  // Returning a number, even a full-width one, supplies no address evidence.
  Exercise(Words({allocate, save_link, advance, 0x91000400, restore_link, release, ret}), rejected);
  // W0 result used as X0, and a wide result narrowed by MOV W3,W0.
  Exercise(Words({allocate, save_link, Branch(2, word_reader, true), 0xf9400400,
                  restore_link, release, ret}), rejected);
  Exercise(Words({allocate, save_link, advance, 0x2a0003e3, read_total,
                  restore_link, release, Branch(7, word_reader)}), rejected);
  // CBZ X2 skips MOV X0,X1. The joined address has two possible origins.
  Exercise(Words({allocate, save_link, advance, 0xb4000042, 0xaa0103e0, 0xf9400400,
                  restore_link, release, ret}), rejected);
}

void CheckRejections() {
  Exercise(Words({load, read_code, Branch(2, word_reader)}), [](const Source& s) {
    Absent(s);  // One interval, despite two independent observations.
    Direct(s, 0, 0, 4, code);
    Argument(s, 0, 0, 8, word_reader, 3, code);
  });
  Exercise(Words({load, read_total, Branch(2, indexed_reader)}), [](const Source& s) {
    Absent(s);
    Direct(s, 0, 0, 4, total);
    Argument(s, 0, 0, 8, indexed_reader, 3, code, 0, {2, 32, false, 4});
  });
  Exercise(Words({load, 0xf8627868, Branch(2, word_reader)}), [](const Source& s) {
    Absent(s);  // LDR X8,[X3,X2,LSL #3] already has an array view.
    Check(s.local_dereferences.size() == 1 && s.pointee_layouts.size() == 1 &&
          s.pointee_layouts[0].stride == 8);
    Argument(s, 0, 0, 8, word_reader, 3, code);
  });
  Exercise(Words({load, read_total, load, Branch(3, word_reader)}), [](const Source& s) {
    Absent(s);  // A second LDR of the same field is a new physical root.
    const auto view = s.text.find("PointeeField<0,32>pointee3{loaded_address3};");
    const auto call = s.text.find("read_1(s,pointee3.address)");
    Check(view < call && call != string::npos && s.text.find("pointee1{") == string::npos);
    Direct(s, 0, 0, 4, total);
    Argument(s, 0, 8, 12, word_reader, 3, code);
  });
}
void CheckWriteUnion() {
  using native::detail::ParameterWrites;
  const auto decode = *arm64::SelectDecoder("arm64");
  const auto store = std::get<native::Operation>(decode(0xb8227861, 0));  // STR W1,[X3,X2,LSL #2]
  const artifact::AddressArgument arguments[] = {
      {0, 1, 3, 1, {}, false, true, false},
      {0, 2, 3, -1, {}, false, true, false}};
  for (int count : {200, 201, 402, 804, 1608}) {
    native::RegisterFacts facts;
    facts.partial_indices.push_back({~std::uint64_t{5}, 0});
    ParameterWrites indexed;
    for (std::size_t i = 0; i < static_cast<std::size_t>(count); ++i) {
      facts.reads.push_back({i, 0, native::RegisterFacts::Purpose::kPartialIndex});
      facts.address_uses.push_back({i, 3, 32 * i});
      indexed.Observe(i, store, 0, facts, arm64::kRegisters);
    }
    Check(indexed.inputs == (1u << 3));
    auto revoked = indexed;
    // Only the second interval overflows. A later successful observation
    // must not resurrect the partially accumulated write set.
    facts.address_uses.back().displacement = INT64_MAX - 12;
    revoked.Observe(count - 1, store, 0, facts, arm64::kRegisters);
    revoked.Observe(0, store, 0, facts, arm64::kRegisters);
    Check(revoked.inputs == UINT32_MAX);
    const auto projected = std::move(indexed).Finish();
    Check(projected.size() == 1 && projected.front().bytes.size() == 2 * facts.reads.size());
    for (int i = 0; i < 2 * count; ++i) {
      const auto range = projected.front().bytes[i];
      Check(range.begin == 16 * i && range.end == 16 * i + 8);
    }

    ParameterWrites writes;
    writes.inputs = 1u << 3;
    auto& local = writes.Ranges(3);
    native::ParameterWriteRanges child[] = {{1, {}}, {2, {}}};
    for (int i = 0; i < count; ++i) {
      // Reverse local order. Both child groups map to the same base,
      // closing adjacent bytes but leaving every fourth byte untouched.
      const int offset = 4 * (count - i - 1);
      local.push_back({offset, offset + 1});
      child[0].bytes.push_back({4 * i, 4 * i + 1});
      child[1].bytes.push_back({4 * i + 3, 4 * i + 4});
    }
    native::StateCall call{0, {}};
    call.parameter_writes = child;
    auto incomplete = writes;
    incomplete.Forward(call, 0, {arguments, 1});
    incomplete.Forward(call, 0, arguments);
    Check(incomplete.inputs == UINT32_MAX);
    writes.Forward(call, 0, arguments);
    Check(writes.inputs == (1u << 3));
    const auto groups = std::move(writes).Finish();
    Check(groups.size() == 1 && groups.front().slot == 3 &&
          groups.front().bytes.size() == static_cast<std::size_t>(count));
    for (int i = 0; i < count; ++i) {
      const auto range = groups.front().bytes[i];
      Check(range.begin == 4 * i && range.end == 4 * i + 3);
    }

    // Reuse the same target and slot at distinct physical sites.
    std::vector<artifact::AddressArgument> sites;
    for (int i = 0; i < count; ++i)
      sites.push_back({8u * i, 1, 3, 4 * i, {}, false, true, false});
    child[0].bytes.resize(1);
    call.parameter_writes = {child, 1};
    ParameterWrites branches;
    for (const auto& site : sites)
      branches.Forward(call, site.offset, sites);
    auto missing = branches;
    missing.Forward(call, 4, sites);
    Check(missing.inputs == UINT32_MAX);
    Check(branches.inputs == (1u << 3));
    const auto merged = std::move(branches).Finish();
    Check(merged.size() == 1 && merged.front().bytes.size() == sites.size());
    for (int i = 0; i < count; ++i) {
      const auto range = merged.front().bytes[i];
      Check(range.begin == 4 * i && range.end == 4 * i + 1);
    }
  }
}
}  // namespace

int main() try {
  CheckWriteUnion();
  CheckOperandWidths();
  CheckForwarding();
  CheckMultipleCalls();
  CheckCallOnlyRecords();
  CheckExistingLayouts();
  CheckReloads();
  CheckElementCalls();
  CheckReturnedAddresses();
  CheckRejections();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

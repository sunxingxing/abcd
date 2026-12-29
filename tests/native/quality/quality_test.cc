// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "argument_layouts.h"
#include "contract.h"
#include "field_mutations.h"
#include "high_product.h"
#include "join_evidence.h"
#include "join_signature.h"
#include "local_address.h"
#include "member_uses.h"
#include "pointee_evidence.h"
#include "pointee_calls.h"
#include "pointee_examples.h"
#include "relocation.h"
#include "writeback_evidence.h"
#include "widening.h"

#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "cli_fixture.h"

namespace quality {
namespace {
namespace fs = std::filesystem;
namespace artifact = abcd::artifact;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;

string Version(const string& tool) {
  const auto version = RunChecked({tool, "--version"});
  return version.substr(0, version.find_first_of("\r\n"));
}

void Write(const fs::path& path, const string& contents) {
  std::ofstream stream;
  stream.exceptions(std::ios::badbit | std::ios::failbit);
  stream.open(path, std::ios::binary);
  stream << contents;
  stream.close();
}

struct Toolchain {
  string host;
  fs::path include_dir, state;
};

struct Unit {
  string code;
  std::uint64_t address;
  unsigned index;
  artifact::Result result;
};

using Units = std::map<string, Unit>;

struct CheckedProbe {
  std::optional<artifact::CheckedSource> source;
  std::optional<artifact::Failure> strict_after;
};

struct Analysis {
  Units units;
  std::map<string, CheckedProbe> checked;
};

bool CheckedEntry(const string& text, unsigned index) {
  const auto name = std::to_string(index) + "(";
  return text.find("bool checked_function_" + name + "RegisterState& s) {") != string::npos &&
         text.find("void function_" + name) == string::npos &&
         text.find(" effect_" + name) == string::npos;
}

// This adapter exists only in the host harness. A failed check must never
// produce a comparable record, even if X0 and the buffer happen to match.
string CheckedTranslation(const artifact::CheckedSource& source, unsigned index,
                          const member_uses::FrameConflict& frame, unsigned write_offset) {
  const auto suffix = std::to_string(index);
  // Place the source object on the independently decoded save slot. Its
  // first byte stays aligned, even for a nested writer. The selected byte
  // starts at zero, so both XOR and replacement can be tested identically.
  const auto lane = write_offset % 8;
  Require(lane && !frame.slots.empty(), "unsupported alias probe");
  Require(source.checked_writes.size() == 1, "missing write site " + suffix);
  const auto& site = source.checked_writes.front();
  Require(site.offset == frame.write && site.saves.size() == frame.slots.size() &&
          site.writes.size() == 1 && site.writes.front().input == 0 &&
          site.writes.front().begin == write_offset && site.writes.front().end == write_offset + 1,
          "wrong alias footprint " + suffix + " ranges=" + std::to_string(site.writes.size()));
  for (const auto& save : site.saves)
    Require(frame.slots.at(save.reg) == save.begin && save.end == save.begin + 8,
            "wrong save range " + suffix);
  string probes;
  for (const auto& [reg, slot] : frame.slots) {
    Require(slot < 0 && slot % 8 == 0, "unaligned save slot");
    const auto name = "x" + std::to_string(reg);
    probes += "  for (u64 byte : {0ull, (s.x1 & 255ull) | 1ull}) {\n"
              "    auto a = s;\n"
              "    const auto at = a.sp - " + std::to_string(-slot - int(lane)) + ";\n"
              "    a.x0 = at - " + std::to_string(write_offset) + ";\n"
              "    a.x1 = byte;\n"
              "    const auto changed = byte << " + std::to_string(8 * lane) + ";\n"
              "    const bool accepted = checked_function_" + suffix + "(a);\n"
              "    if (accepted != (byte == 0) || a.sp != s.sp || a.memory[at] != byte ||\n"
              "        a." + name + " != (s." + name + " | changed)) {\n"
              "      std::fputs(\"checked alias " + name + " failed\", stderr); throw 1;\n"
              "    }\n  }\n";
  }
  return source.body.text + "\nvoid function_" + suffix + "(RegisterState& s) {\n"
      + probes + "  const auto link = s.x30;\n"
      "  if (!checked_function_" + suffix + "(s)) { std::fputs(\"checked return false: \", stderr); throw 1; }\n"
      "  if (s.x30 != link) { std::fputs(\"changed x30: \", stderr); throw 1; }\n"
      "}\n";
}

std::vector<IntegerUse> ForwardedUses(const Units& units, const Example& example, Json& evidence);

string Encode(std::initializer_list<std::uint32_t> words) {
  string bytes;
  for (const auto word : words)
    for (unsigned shift = 0; shift < 32; shift += 8)
      bytes.push_back(static_cast<char>((word >> shift) & 255u));
  return bytes;
}

void CheckJoinEvidence() {
  constexpr auto save = 0xf90007e0u, reload = 0xf94007e8u, read = 0xf9400100u, ret = 0xd65f03c0u;
  // SUB SP,SP,#16; CBZ W1,other; STR X0,[SP,#8]; B join; other: ...
  auto inspect = [&](std::uint32_t other, std::uint32_t use) {
    const auto code = Encode({0xd10043ffu, 0x34000061u, save, 0x14000002u, other, reload,
                              use, 0x910043ffu, ret});
    return InspectAddressJoin(code, std::nullopt).at("kind").get<string>();
  };
  Require(inspect(save, read) == "cross_block" &&
          inspect(0xd503201fu, read) == "unknown" &&  // No definition.
          inspect(0xb9000be0u, read) == "unknown" &&  // STR W0,[SP,#8].
          inspect(0xf90003e0u, read) == "unknown" &&  // Different slot.
          inspect(save, 0xf9400120u) == "unknown",    // LDR X0,[X9].
          "invalid join evidence from a missing, partial or unused definition");
  Require(InspectAddressJoin(Encode({0xf9400400u, ret}), std::nullopt).at("kind") == "branchless",
          "straight-line access credited as a join");
  // STUR/LDUR X0,[X29,#-8] followed by a direct call.
  const auto to_call = Encode({0xd10083ffu, 0x910043fdu, 0x34000061u, 0xf81f83a0u, 0x14000002u, 0xf81f83a0u,
                               0xf85f83a0u, 0x94000008u});
  const auto frame = InspectAddressJoin(to_call, 28);
  Require(frame.at("kind") == "cross_block" && frame.at("entry_offset") == -24 &&
          InspectAddressJoin(std::string_view(to_call).substr(8), 20).at("kind") == "unknown",
          "frame-relative join requires a real frame base");
  auto copied = [&](std::uint32_t move) {
    return InspectAddressJoin(Encode({0xd10043ffu, 0x34000061u, save, 0x14000002u,
                                      save, reload, move, 0x94000008u}), 28);
  };
  const auto full = copied(0xaa0803e0u);  // MOV X0,X8
  Require(full.at("kind") == "cross_block" && full.at("entry_offset") == -8 &&
          copied(0x2a0803e0u).at("kind") == "unknown" &&  // MOV W0,W8
          copied(0xaa0903e0u).at("kind") == "unknown",    // MOV X0,X9
          "a joined address copy must retain all bits of the reload");
}

void CheckMutationEvidence() {
  Example example{"", "field_mutations", "", {Type::kPointer, Type::kU64}, Type::kI64, 0,
                  {{0, 64, 8}, {0, 64, 8, 0, true}, {0, 16, 6, 0, false, 64}}};
  example.mutation = FieldMutation::kAdd;
  // LDR X8,[X0,#8]; ADD X10,X8,X1; STR X10,[X0,#8]; LDRSH X0,[X0,#6]; RET.
  constexpr auto load = 0xf9400408u, add = 0x8b01010au, store = 0xf900040au;
  constexpr auto sign = 0x79800c00u, ret = 0xd65f03c0u;
  const auto code = Encode({load, add, store, sign, ret});
  artifact::Source source{};
  source.address_fields = {{0, 16, 6, 1, 0, {}}, {0, 64, 8, 1, 1, {}}};
  source.field_extensions.push_back({12, 16, 64, true});
  source.field_updates.push_back({0, 8});
  Json row;
  row["metrics"]["field_accesses"] = {{"matched", 3}, {"total", 3}};
  row["field_operations"] = {"record0.field_8.load_le", "record0.field_8.store_le",
                             "record0.field_6.load_signed_le<64>"};
  auto check = [&](const string& bytes, const char* key, unsigned matched, unsigned total) {
    mutations::Score(row, example, bytes, &source, mutations::Inspect(example, bytes));
    const auto& score = row.at("metrics").at(key);
    Require(score.at("matched") == matched && score.at("total") == total, row.dump());
  };
  check(code, "mutation_sites", 1, 1);
  for (const auto& bad : {Encode({load, add, 0xf9000401, sign, ret}),  // STR X1
                          Encode({load, 0x8b01050a, store, sign, ret}),  // shifted operand
                          Encode({load, add, store, 0x79c00c00, ret}),  // LDRSH W0
                          Encode({0xd10043ff, load, 0xf90003e1, add, store, sign, 0x910043ff, ret}),
                          Encode({load, 0x94000000, add, store, sign, ret})})
    check(bad, "verified_mutations", 0, 1);
  source.field_extensions.front().sign = false;
  check(code, "field_extensions", 0, 1);
  source.field_extensions.front().sign = true;
  source.field_extensions.push_back({12, 16, 64, true});
  check(code, "published_field_extensions", 1, 2);
  source.field_extensions.pop_back();
  source.field_updates.front().load_offset = 4;
  check(code, "field_updates", 0, 1);
  source.field_updates.clear();
  check(code, "field_updates", 0, 1);
  example.mutation = FieldMutation::kReplace;
  const auto replace = Encode({load, 0xf9000401, sign, ret});
  source.field_extensions.front().offset = 8;
  check(replace, "independent_replacements", 1, 1);
  source.field_updates.push_back({0, 4});
  check(replace, "published_field_updates", 0, 1);
  check(replace, "independent_replacements", 0, 1);

  // LDRH and LDRB in decreasing field order still publish increasing PCs.
  example.inputs.back() = Type::kU32;
  example.result = Type::kU32;
  example.mutation = FieldMutation::kSubtract;
  example.accesses = {{0, 16, 16}, {0, 16, 16, 0, true}, {0, 8, 5}};
  source.address_fields = {{0, 8, 5, 1, 0, {}}, {0, 16, 16, 1, 1, {}}};
  source.field_extensions = {{0, 16, 32, false}, {12, 8, 32, false}};
  source.field_updates = {{0, 8}};
  row["field_operations"] = {"record0.field_16.load_le", "record0.field_16.store_le",
                             "record0.field_5.load_le"};
  const auto narrow = Encode({0x79402008, 0x4b010108, 0x79002008, 0x39401400, ret});
  check(narrow, "mutation_sites", 1, 1);
  const auto flags = Encode({0x79402008, 0x6b010108, 0x79002008, 0x39401400, ret});
  check(flags, "mutation_sites", 1, 1);
  const auto reload = Encode({0xd10043ff, 0xf90007e0, 0x79402008, 0x6b010108,
                              0x79002008, 0xf94007e0, 0x39401400, 0x910043ff, ret});
  check(reload, "uncertain_base_reloads", 1, 1);
  check(reload, "preserved_uncertain_bases", 0, 1);
  check(narrow, "uncertain_base_reloads", 0, 1);
  std::ranges::reverse(source.field_extensions);
  check(narrow, "field_extensions", 0, 2);
}

void CheckLocalAddress(const argument_layouts::Edge& edge) {
  // SUB SP,#32; save FP/LR; spill X0; STRB through X0; reload X0; BL.
  auto code = [](std::uint32_t load) {
    return Encode({0xd10083ffu, 0xa9017bfdu, 0xf90007e0u, 0x39001001u, load, 0x94000010u,
                   0xa9417bfdu, 0x910083ffu, 0xd65f03c0u});
  };
  const auto reload = local_address::Inspect(code(0xf94007e0u), 12, 20, 3, 0);
  Require(reload && reload->definition == 16 && reload->entry_offset == -24 &&
          !local_address::Inspect(code(0xb9400be0u), 12, 20, 3, 0) &&
          !local_address::Inspect(code(0xf94007e1u), 12, 20, 3, 0) &&
          !local_address::Inspect(code(0xf94007e0u), 16, 20, 3, 0), "unverified local argument reload");
  const string store = "const auto stack_24_address = s.sp - 24ull;\n"
                       "s.store_le<8>(address0 + 4ull, input1, false, true);\n";
  const string load = "const u64 loaded_address5 = s.load_le<64>(stack_24_address, true, false);\n";
  const string call = "s.x0 = effect_3(s, loaded_address5);\n";
  artifact::Source source{};
  const string field = "const abcd::native::PointeeField<4, 8> pointee5{loaded_address5};\n";
  const string via_field = "s.x0 = effect_3(s, pointee5.address);\n";
  source.text = store + load + field + via_field;
  auto members = std::make_shared<artifact::AddressMembers>(edge.child.members);
  source.local_address_uses.push_back({16, 20, 3, artifact::ParameterLayout{0, 0, {}, members, false}});
  auto inspect = [&] { return local_address::Compare(source, *reload, edge.argument.argument, edge.child, 8); };
  const auto valid = inspect();
  Require(valid.site && valid.shape && valid.uses && valid.rendering.consumed, "missed local argument");
  for (const auto& wrong : {store + field + load + via_field, store + load + field + call,
                            store + load + "const abcd::native::PointeeField<4, 32> pointee5{loaded_address5};\n" + via_field,
                            store + load + "const abcd::native::PointeeField<4, 8> pointee5{address0};\n" + via_field}) {
    source.text = wrong;
    Require(!inspect().rendering.consumed, "accepted a displaced or misbound pointer field");
  }
  source.text = store + load + field + via_field;
  source.address_arguments.push_back(edge.argument);
  source.address_arguments.back().offset = reload->call;
  Require(!inspect().site, "credited both entry and reloaded identities at one call slot");
  source.address_arguments.clear();
  auto& use = source.local_address_uses.front();
  use.definition = 12;
  Require(!inspect().site, "accepted a different load definition");
  use.definition = 16;
  use.offset = 16;
  Require(!inspect().site, "accepted a different call site");
  use.offset = 20;
  use.target = 4;
  Require(!inspect().site, "accepted a different callee");
  use.target = 3;
  auto& layout = std::get<artifact::ParameterLayout>(use.layout);
  layout.base = 1;
  Require(!inspect().shape, "accepted a different callee slot");
  layout.base = 0;
  layout.index = {1, 32, false, 8};
  Require(!inspect().shape, "accepted an invented index");
  layout.index = {};
  members->front().uses = {.zero_to_32 = true};
  Require(inspect().shape && !inspect().uses, "accepted an incorrect extension");
  *members = edge.child.members;
  members->front().uses.update = true;
  Require(!inspect().uses, "accepted a caller update on a read-only callee");
  use.layout = artifact::ElementLayout{0, 8, members};
  Require(!inspect().shape, "accepted an element layout instead of a single location");
  use.layout = artifact::ParameterLayout{0, 0, {}, members, false};
  source.local_address_uses.push_back(use);
  Require(!inspect().site, "accepted duplicate local arguments");
  auto consumes = [&](const string& text) { return local_address::InspectText(text, *reload, 8).consumed; };
  Require(consumes(store + load + "s.x0 = read_3(s, loaded_address5);") &&
          !consumes(load + store + call) && !consumes(store + load + "s.x0 = loaded_address5;") &&
          !consumes(store + load + "s.x0 = effect_3(s, address0);") &&
          !consumes(store + "const u64 loaded_address5 = s.load_le<64>(s.sp, true, false);\n" + call) &&
          !consumes(store + "const u64 loaded_address5 = address0;\n" + call),
          "local reload declaration and consumption not distinguished");

  const Access scalar{0, 8, 4, 0, true};
  const string declaration = "const abcd::native::GuestField<8> field0{address0 + 4ull};\n"
                             "const auto stack_24_address = s.sp - 24ull;\n";
  const string write = "field0.store_le(s, input1);\n";
  auto selected = [&](const string& body) {
    return local_address::InspectText(body, *reload, 8, false, &scalar).consumed;
  };
  const string frame = declaration + "const abcd::native::GuestFrameSlot<64> stack_24{s.sp - 24ull};\n";
  const string anchored = "field0.store_le(s, input1); /* store4 */\n";
  const string fresh = "const u64 stack_24_after_store4_read5 = stack_24.load_le(s);\n";
  const string consume_fresh = "s.x0 = read_3(s, stack_24_after_store4_read5);";
  Require(selected(frame + anchored + fresh + consume_fresh) &&
              !selected(frame + write + fresh + consume_fresh) &&
              !selected(frame + anchored + fresh + call) &&
              !selected(frame + "field0.store_le(s, input1); /* store3 */\n" + fresh + consume_fresh) &&
              !selected(frame + anchored + "const u64 stack_24_after_store4_read5 = address0;\n" + consume_fresh),
          "post-store argument must read the exact frame cell after the verified write");
  Require(selected(declaration + write + load + call) &&
              !selected(declaration + load + write + call) &&
              !selected(declaration + write + write + load + call) &&
              !selected(declaration + store + load + call) &&
              !selected("const abcd::native::GuestField<8> field0{address0};\n" + write + load + call),
          "typed store must use the expected field before the physical reload");

  // Cross-block joins and checked readers can both consume a view of the
  // reloaded pointer. A mirror between the load and the view is legitimate.
  const artifact::AddressMembers fields{{0, 32, true, false}, {8, 64, true, false}};
  const auto shared = std::make_shared<const artifact::AddressMembers>(fields);
  const string type = "struct CallRecord5 {\n  u64 address;\n"
                      "  abcd::native::GuestField<32> field_0{address};\n"
                      "  abcd::native::GuestField<64> field_8{address + 8ull};\n};\n";
  const string view = "const CallRecord5 pointee5{loaded_address5};\n";
  const string invoke = "s.x0 = effect_3(s, pointee5.address);\n";
  artifact::Source projected{};
  projected.local_address_uses = {{16, 20, 3, artifact::ParameterLayout{0, 0, {}, shared, false}}};
  projected.call_pointee_layouts = {{{16}, {0}, shared, {}}};
  projected.text = type + store + load + "s.x0 = loaded_address5;\n" + view + invoke;
  auto consumes_view = [&](std::optional<unsigned> bits) {
    return local_address::Compare(projected, *reload, 0, {fields}, bits).rendering.consumed;
  };
  Require(consumes_view(8) && consumes_view(std::nullopt), "missed local record argument");
  auto reject = [&](auto change) {
    auto bad = projected;
    change(bad);
    Require(!local_address::Compare(bad, *reload, 0, {fields}, 8).rendering.consumed,
            "credited an unrelated local record argument");
  };
  reject([](auto& s) { s.call_pointee_layouts.clear(); });
  reject([](auto& s) { s.call_pointee_layouts.front().definitions = {12}; });
  reject([](auto& s) { s.call_pointee_layouts.front().arguments = {1}; });
  reject([](auto& s) { s.call_pointee_layouts.front().store = 8; });
  reject([&](auto& s) { s.call_pointee_layouts.front().members = members; });
  reject([](auto& s) { s.local_address_uses.front().index_offset = 12; });
  reject([&](auto& s) { s.text = type + store + view + load + invoke; });
  reject([&](auto& s) { s.text = type + store + load + invoke + view; });
  reject([&](auto& s) { s.text = type + store + load + view + call; });
  reject([&](auto& s) { s.text = type + store + load + "const CallRecord5 pointee5{address0};\n" + invoke; });
  reject([&](auto& s) { s.text = type + store + load + view + "s.x0 = read_3(s, pointee4.address);"; });
  projected.text = type + store + load + view + "s.x0 = read_3(s, pointee5.address);";
  Require(consumes_view(8), "missed typed reader argument");
}

void CheckMemberEvidence() {
  const string entry = "bool checked_function_1(RegisterState& s) { return true; }";
  Require(CheckedEntry(entry, 1) && !CheckedEntry(entry, 11) &&
          !CheckedEntry(entry + " void function_1(RegisterState& s) {}", 1) &&
          !CheckedEntry(entry + " u64 effect_1(RegisterState& s) {}", 1),
          "checked entry confused with strict definition");
  constexpr auto save = 0xa9be7bfdu, reload = 0xa8c27bfdu;
  constexpr auto bl = 0x94000010u, store = 0x39001001u;
  constexpr auto keep = 0xaa0003f4u, via_saved = 0x39001281u;
  auto frame = member_uses::InspectFrame(Encode({save, keep, bl, via_saved, reload}), 8, false, 4);
  Require(frame && frame->offset == 16 && frame->write == 12 &&
          frame->saved_registers == ((1u << 29) | (1u << 30)), "missing live frame after call");
  frame = member_uses::InspectFrame(Encode({save, store, bl, reload}), 8, false, 4);
  Require(frame && frame->offset == 8 && frame->write == 4, "missing live frame before call");
  // The writer can affect both the link pair and the X20/X19 save at SP+16.
  frame = member_uses::InspectFrame(Encode({save, 0xa9014ff4u, bl, 0xa9414ff4u, reload}), 8, true, 0);
  Require(frame && frame->saved_registers == ((1u << 29) | (1u << 30) | (1u << 19) | (1u << 20)),
          "incomplete register mask at external writer");
  Require(!member_uses::InspectFrame(Encode({store, save, bl, reload}), 8, false, 4) &&
          !member_uses::InspectFrame(Encode({save, store, bl, reload ^ 1}), 8, false, 4) &&
          !member_uses::InspectFrame(Encode({save, store, bl, reload}), 8, false, 5) &&
          !member_uses::InspectFrame(Encode({save, bl, store, reload}), 4, false, 4) &&
          !member_uses::InspectFrame(Encode({save, 0x910043e9u, 0x39001121u, bl, reload}), 12, false, 4) &&
          !member_uses::InspectFrame(Encode({save, 0x34000041u, store, bl, reload}), 12, false, 4) &&
          !member_uses::InspectFrame(Encode({save, 0x14000010u, reload}), 4, true, 0),
          "invented frame conflict");
  using artifact::AddressMembers;
  Example example{"probe", "member_uses", "", {Type::kPointer, Type::kU32}, Type::kI32};
  const AddressMembers child{{4, 8, true, false, {.sign_to_32 = true}}};
  example.read_argument = ReadArgument{0, 0, 0, 0, child, 0, 0, "reader"};
  example.combined_members = {{4, 8, true, true, {.sign_to_32 = true, .zero_to_32 = true}}};
  CheckLocalAddress(argument_layouts::Expectations(example).front());
  artifact::Source source{};
  auto members = std::make_shared<AddressMembers>(example.combined_members);
  source.parameter_layouts.push_back({0, 0, {}, members, true, true});
  auto check = [&](const char* key, unsigned matched, unsigned total) {
    Json row;
    member_uses::Score(row, example, &source);
    const auto& score = row.at("metrics").at(key);
    Require(score.at("matched") == matched && score.at("total") == total, row.dump());
  };
  check("member_uses", 2, 2);
  check("independent_read_write", 1, 1);
  auto& uses = members->front().uses;
  uses.update = true;
  check("independent_read_write", 0, 1);
  check("published_member_uses", 2, 3);
  uses.update = false;
  uses.address = true;
  check("published_member_uses", 2, 3);
  uses.address = false;
  uses.zero_to_32 = false;
  uses.zero_to_64 = true;
  check("member_uses", 1, 2);
  check("member_layouts", 0, 1);
  uses = example.combined_members.front().uses;
  source.parameter_layouts.front().displacement = 8;
  check("member_uses", 0, 2);
  source.parameter_layouts.front().displacement = 0;
  source.parameter_layouts.front().index = {1, 32, false, 32};
  check("member_uses", 0, 2);
  source.parameter_layouts.clear();
  check("member_uses", 0, 2);
}

void CheckProductEvidence() {
  Require(WideningSites(Encode({0x93407c08u, 0xcb21c108u})).has_value() &&
          !WideningSites(Encode({0x93407c01u, 0xcb21c108u})) &&
          !WideningSites(Encode({0x93407c08u, 0xcb214108u})) &&
          !WideningSites(Encode({0xd10043ffu, 0xb90003e0u, 0xb90007e1u, 0xf90003e8u,
                                 0xb98003e8u, 0xb98007e9u})), "unverified word widening");
  auto inspect = [&](std::initializer_list<std::uint32_t> words) {
    return InspectHighProduct(Encode(words));
  };
  constexpr auto ret = 0xd65f03c0u;
  const auto direct = std::get<HighProduct>(inspect({0x9b407c20u, ret}));  // SMULH X0,X1,X0
  Require(direct.Direct() && direct.is_signed && direct.left_slot == 1 && direct.right_slot == 0,
          "wrong direct high product");
  // Spill X0/X1, then reload into X8/X9 before UMULH X0,X8,X9.
  constexpr auto allocate = 0xd10043ffu, release = 0x910043ffu;
  constexpr auto save = 0xf90007e0u, restore = 0xf94007e8u, multiply = 0x9bc97d00u;
  const auto reloaded = std::get<HighProduct>(inspect({
      allocate, save, 0xf90003e1u, restore, 0xf94003e9u, multiply, release, ret}));
  Require(!reloaded.Direct() && !reloaded.is_signed && reloaded.offset == 20 &&
          reloaded.left_slot == 0 && reloaded.right_slot == 1, "lost spilled multiplicands");
  // Adding (X8 ASR 63)*X9 + (X9 ASR 63)*X8 yields the signed high half,
  // but the two operands of UMULH still have unsigned machine uses.
  const auto corrected = std::get<HighProduct>(inspect({
      allocate, save, 0xf90003e1u, restore, 0xf94003e9u, 0x937ffd0au, 0x937ffd2bu,
      0x9b097d4au, 0x9b08296au, multiply, 0x8b0a0000u, release, ret}));
  Require(!corrected.Direct() && !corrected.is_signed && corrected.offset == 36 &&
          corrected.left_slot == 0 && corrected.right_slot == 1, "correction changed machine uses");
  auto reject = [&](std::initializer_list<std::uint32_t> words, std::string_view reason) {
    const auto proof = inspect(words);
    const auto* failure = std::get_if<UnverifiedProduct>(&proof);
    Require(failure && failure->reason == reason, "expected " + string(reason));
  };
  reject({allocate, restore, release, ret}, "uninitialized_reload");
  reject({allocate, save, 0xf90007e1u, restore, 0x9bc17d00u, release, ret},
         "unproven_multiplicands");  // X1 overwrote the saved X0.
  reject({allocate, save, 0xb9000be1u, restore, release, ret}, "unsupported_instruction");
  reject({0x9bc17c00u, 0x9b417c00u, ret}, "multiple_high_products");
  reject({0x9bc17c00u, 0xaa0103e0u, ret}, "lost_product_result");
  // UMULH X2,X0,X1 followed by SUB X0,X2,(X2 ASR 0) returns zero.
  reject({0x9bc17c02u, 0x9340fc43u, 0xcb030040u, ret}, "combined_products");
  reject({0x9bc17c02u, 0x937ffc43u, 0xcb030040u, ret}, "shifted_product");
  reject({0x9bc17c02u, 0x9b018840u, ret}, "multiplied_product");
  reject({0x94000001u, 0x9bc17c00u, ret}, "unsupported_instruction");

  auto arguments = [&](std::initializer_list<std::uint32_t> words, bool tail) {
    return InspectProductArguments(Encode(words), tail);
  };
  Require(std::get<ProductArguments>(arguments({}, true)) == ProductArguments{0, 1},
          "bare tail lost entry arguments");
  // Save FP/LR, spill X0/X1, reload in reverse order before the call.
  Require(std::get<ProductArguments>(arguments({0xd10083ffu, 0xa9017bfdu, 0x910043fdu,
      save, 0xf90003e1u, 0xf94003e0u, 0xf94007e1u}, false)) == ProductArguments{1, 0},
      "wrong forwarded stack arguments");
  Require(std::get<ProductArguments>(arguments({0xa9bf7bfdu, 0x910003fdu, 0xaa0003e8u,
      0xaa0103e0u, 0xaa0803e1u}, false)) == ProductArguments{1, 0}, "wrong forwarded copies");
  Require(std::holds_alternative<UnverifiedProduct>(arguments({allocate}, true)) &&
          std::holds_alternative<UnverifiedProduct>(arguments({0x2a0003e0u}, false)) &&
          std::holds_alternative<UnverifiedProduct>(arguments({allocate, save, release, allocate,
                                                               0xf94007e0u}, false)),
          "unbalanced tail, truncated or stale argument credited");

  // Neither recovery succeeded. The linked expectation must still exist.
  Units units{{"caller", {Encode({0x97fffffcu, ret}), 16, 1, artifact::Failure{}}},
              {"callee", {Encode({0x9bc17c00u, ret}), 0, 0, artifact::Failure{}}}};
  Example caller{"caller", "product_call", "", {Type::kI64, Type::kI64}, Type::kU64};
  caller.product_call = ExpectedProductCall{"callee", false, {0, 1}, false};
  Json proof;
  Require(ForwardedUses(units, caller, proof) == caller.product_call->Uses(), "unverified backward BL");
  caller.product_call->tail = true;
  Require(ForwardedUses(units, caller, proof).empty(), "ordinary call credited as a tail");
  units.at("caller").code = Encode({0x17fffffcu});
  Require(ForwardedUses(units, caller, proof) == caller.product_call->Uses(), "unverified backward B");
  units.at("caller").code = Encode({0x17fffffdu});
  Require(ForwardedUses(units, caller, proof).empty(), "branch into the callee body credited");
}

std::vector<IntegerUse> ProductUses(std::string_view code, Json& evidence) {
  const auto proof = InspectHighProduct(code);
  if (const auto* product = std::get_if<HighProduct>(&proof)) {
    evidence = {{"kind", product->Direct() ? "direct_entry_product" : "verified_product"},
                {"offset", product->offset}, {"word", product->word},
                {"left_slot", product->left_slot}, {"right_slot", product->right_slot},
                {"signed", product->is_signed}};
    return {{product->left_slot, 64, product->is_signed},
            {product->right_slot, 64, product->is_signed}};
  }
  const auto& failure = std::get<UnverifiedProduct>(proof);
  evidence = {{"kind", "unverified_product"}, {"offset", failure.offset},
              {"word", failure.word}, {"reason", failure.reason}};
  return {};
}

// Check the linked B or BL independently of the engine's call graph.
std::optional<bool> DirectTailAt(const Unit& caller, std::size_t i, const Unit& target) {
  if (i % 4 || i > caller.code.size() || caller.code.size() - i < 4) return {};
  const auto word = Word(caller.code, i);
  if ((word & 0x7c000000u) != 0x14000000u) return {};
  const auto displacement = (std::int64_t(word & 0x03ffffffu) ^ 0x02000000) - 0x02000000;
  if (caller.address + i + 4 * displacement != target.address) return {};
  return !(word >> 31);
}

struct Transfer {
  std::size_t offset;
  bool tail;
};

// Each annotated example has exactly one transfer to the expected symbol.
std::optional<Transfer> DirectTransfer(const Unit& caller, const Unit& target) {
  std::optional<Transfer> result;
  for (std::size_t i = 0; i + 4 <= caller.code.size(); i += 4) {
    const auto tail = DirectTailAt(caller, i, target);
    if (!tail) continue;
    if (result) return {};
    result = Transfer{i, *tail};
  }
  return result;
}

void CheckWritebackEvidence() {
  constexpr auto load = 0xf8408413u;  // LDR X19,[X0],#8
  constexpr auto call = 0x94000004u, sum = 0x8b130000u, ret = 0xd65f03c0u;
  Access field{0, 64, 0};
  ReadArgument argument{0, 0, 8, 0};
  auto check = [&](std::initializer_list<std::uint32_t> words, std::size_t site,
                   std::string_view kind = "unverified") {
    const auto evidence = InspectWriteback(Encode(words), field, argument, site);
    Require(evidence.at("kind") == kind, evidence.dump());
    return evidence;
  };
  const auto plain = check({0xa9bf7bf3u, load, call, sum, 0xa8c17bf3u, ret}, 8, "verified");
  Require(plain.at("load_offset") == 4 && plain.at("add_offset") == 12 &&
          plain.at("field_operand") == 19, plain.dump());
  check({0xf9400013u, 0x91002000u, call, sum, ret}, 8, "no_writeback");
  check({load, 0x14000004u, sum, ret}, 4);              // Tail instead of BL.
  check({load + 0x800u, call, sum, ret}, 4);           // Pre-index reads the wrong field.
  check({load + 0x8000u, call, sum, ret}, 4);          // Wrong displacement.
  check({load, 0xaa0103e0u, call, sum, ret}, 8);       // Argument overwritten.
  check({load, call, 0xf94003f3u, sum, ret}, 4);      // Saved register already restored.
  check({0xf8408408u, call, 0x8b080000u, ret}, 4);    // Volatile X8.
  check({load, call, 0x0b130000u, ret}, 4);           // Narrow addition.
  check({load, call, sum, 0xaa1303e0u, ret}, 4);      // Sum does not reach RET.
  field.stride = argument.stride = 32;
  // Zero-extend W1, form the element, load X21, commute the returned sum.
  check({0x2a0103e8u, 0x8b081400u, 0xf8408415u, call, 0x8b0002a0u, ret}, 12, "verified");
  check({0xd37b7c28u, 0x8b080000u, load, call, sum, ret}, 12, "verified");  // UBFIZ
  check({0x8b011400u, load, call, sum, ret}, 8);  // Unconstrained high bits of X1.
  check({0x2a0103e8u, 0x8b081000u, load, call, sum, ret}, 12);
}

void CheckJoinSignatures() {
  using enum Type;
  Example local{"", "", "", {kPointer, kU32}, kU64, 0, {{0, 32, 4}, {0, 64, 24}}};
  local.join = AddressJoin::kLocal;
  Example indexed{"", "", "", {kPointer, kU32, kU32}, kU64};
  indexed.join = AddressJoin::kForwarded;
  indexed.read_argument = ReadArgument{0, 0, 8, 32};
  Example dynamic{"", "", "", {kPointer}, kU64, 0, {{0, 32, 36}}};
  dynamic.join = AddressJoin::kDifferent;
  dynamic.choice_stride = 16;
  auto check = [&](const Example& example, std::initializer_list<std::uint32_t> words, bool valid) {
    const Unit caller{Encode(words), 128, 0, artifact::Failure{}};
    const Unit target{"", caller.address + caller.code.size(), 1, artifact::Failure{}};
    const auto edge = DirectTransfer(caller, target);
    std::optional<std::size_t> site;
    if (edge && edge->tail) site = edge->offset;
    const auto proof = InspectJoinSignature(example, caller.code, site);
    const auto kind = example.join == AddressJoin::kDifferent ? "dynamic_tail" : "selector_eliminated";
    Require(proof.at("kind") == (valid ? kind : "unverified"), proof.dump());
    if (valid && example.join != AddressJoin::kDifferent)
      Require(proof.at("eliminated_slot") == example.inputs.size() - 1, proof.dump());
  };
  constexpr auto ret = 0xd65f03c0u, tail = 0x14000001u;
  // LDR W11,[X0,#4]; LDR X12,[X0,#24]; ADD X0,X11,X12.
  check(local, {0xb940040bu, 0xf9400c0cu, 0x8b0c0160u, ret}, true);
  check(local, {0xf9400c0cu, 0xb940040bu, 0x8b0b0180u, ret}, true);
  check(local, {0xb940040bu, 0xf9400c0cu, 0x8b0c0180u, ret}, false);  // Same field twice.
  check(local, {0x2a0103eau, 0xb940040bu, 0xf9400c0cu, 0x8b0c0160u, ret}, false);  // Reads selector.
  // A W copy may overwrite the dead selector. UBFIZ can also fuse the
  // zero extension and scale, with the constant added before the index.
  check(indexed, {0x2a0103e2u, 0x8b021404u, 0x91002080u, tail}, true);
  check(indexed, {0xd37b7c25u, 0x91002006u, 0x8b0600a0u, tail}, true);
  check(indexed, {0xaa0103e2u, 0x8b021404u, 0x91002080u, tail}, false);  // High bits leak.
  check(indexed, {0x2a0203e2u, 0x8b021404u, 0x91002080u, tail}, false);  // Wrong input.
  check(indexed, {0x2a0103e2u, 0x8b021004u, 0x91002080u, tail}, false);  // Wrong scale.
  check(indexed, {0x2a0103e2u, 0x8b021404u, 0x91004080u, tail}, false);  // Flattened offset.
  // Select the second packet with UBFIZ, AND + shifted ADD or TST + CSEL.
  check(dynamic, {0xb9402403u, 0xd37c0067u, 0x8b0000e0u, tail}, true);
  check(dynamic, {0x39409005u, 0x120000a4u, 0x8b041000u, tail}, true);
  check(dynamic, {0x39409005u, 0x720000bfu, 0x91004006u, 0x9a860000u, tail}, true);
  check(dynamic, {0x39409005u, 0xf24000bfu, 0x91004006u, 0x9a860000u, tail}, true);
  check(dynamic, {0x39409005u, 0x520000bfu, 0x91004006u, 0x9a860000u, tail}, false);
  check(dynamic, {0x39409005u, 0x320000a4u, 0x8b041000u, tail}, false);
  check(dynamic, {0x39409005u, 0x720000bfu, 0x91004006u, 0x9a861000u, tail}, false);
  check(dynamic, {0xb9402003u, 0xd37c0067u, 0x8b0000e0u, tail}, false);  // Wrong field.
  check(dynamic, {0xb9402403u, 0xd37c0467u, 0x8b0000e0u, tail}, false);  // Two bits.
  check(dynamic, {0xb9402403u, 0xd37c0067u, 0x8b0000e4u, tail}, false);  // Stale X0.
  check(dynamic, {0xb9402403u, 0xd37c0067u, 0x8b0000e0u, 0x94000001u}, false);
  check(dynamic, {0xb9402403u, 0xd37c0067u, 0x8b0000e0u, 0x14000002u}, false);
}

std::optional<CallTarget> DirectTarget(const Unit& caller, const Unit& target) {
  const auto* callee = std::get_if<artifact::Source>(&target.result);
  const auto transfer = DirectTransfer(caller, target);
  if (!callee || !transfer) return {};
  return CallTarget{target.index, callee->adapter_commits_result, transfer->offset, transfer->tail, callee};
}

// The caller and callee proofs use linked bytes alone. A missing recovery
// cannot remove either operand from the requested coverage.
std::vector<IntegerUse> ForwardedUses(const Units& units, const Example& example, Json& evidence) {
  const auto& expected = *example.product_call;
  evidence = {{"target", expected.symbol}, {"expected_tail", expected.tail},
              {"expected_arguments", expected.arguments}};
  auto reject = [&](const char* reason) {
    evidence["reason"] = reason;
    return std::vector<IntegerUse>{};
  };
  const auto caller = units.find(example.symbol), target = units.find(expected.symbol);
  if (caller == units.end() || target == units.end()) return reject("missing_symbol");
  const auto transfer = DirectTransfer(caller->second, target->second);
  if (!transfer) return reject("missing_or_ambiguous_transfer");
  const auto& code = caller->second.code;
  evidence["offset"] = transfer->offset;
  evidence["word"] = Word(code, transfer->offset);
  evidence["tail"] = transfer->tail;
  if (transfer->tail != expected.tail) return reject("wrong_transfer_kind");
  const auto arguments = InspectProductArguments(std::string_view(code).substr(0, transfer->offset),
                                                 transfer->tail);
  if (const auto* failure = std::get_if<UnverifiedProduct>(&arguments)) {
    evidence["argument_offset"] = failure->offset;
    evidence["argument_word"] = failure->word;
    return reject(failure->reason);
  }
  const auto& slots = std::get<ProductArguments>(arguments);
  evidence["arguments"] = slots;
  if (slots != expected.arguments) return reject("wrong_entry_arguments");
  auto uses = ProductUses(target->second.code, evidence["machine_product"]);
  if (uses.empty()) return reject("unverified_callee_product");
  for (auto& use : uses) use.slot = slots.at(use.slot);
  if (uses.front() == uses.back()) uses.pop_back();
  return uses;
}

// Complement the source-based recall metric with a check of *every*
// emitted edge, including calls that occur only at one optimization level.
bool MatchesCallee(const Unit& caller, const artifact::StatefulCall& call, const Unit& target) {
  const auto* callee = std::get_if<artifact::Source>(&target.result);
  if (!callee || !callee->stateful.result_bits ||
      DirectTailAt(caller, call.offset, target) != call.tail) return false;
  const auto& entry = callee->stateful;
  return call.signature.inputs == entry.inputs && call.signature.wide_inputs == entry.wide_inputs &&
         call.signature.result_register == entry.result_register &&
         call.signature.result_bits == entry.result_bits && call.references == callee->stateful_references &&
         call.adapter_commits_result == callee->adapter_commits_result;
}

Analysis Analyze(const string& image, std::span<const Example> examples = {}) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  Analysis analysis;
  auto& [units, checked] = analysis;
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
    unsigned index = 0;
    for (const auto& function : backend.Functions()) {
      auto result = examples.empty() ? artifact::Result{artifact::Failure{}} : backend.Recover(index);
      const auto address = std::get<artifact::VirtualAddress>(function.start).value;
      const auto code = function.code;
      Unit unit{string(code.begin(), code.end()), address, index++, std::move(result)};
      Require(units.emplace(string(function.name), std::move(unit)).second, "duplicate symbol");
    }
    // Capture the complete strict baseline before requesting any conditional
    // body. Repeat the refusals only after all requests on this same backend.
    for (const auto& example : examples) {
      if (!example.MemberProbe()) continue;
      const auto unit = units.find(example.symbol);
      if (unit == units.end() || !std::holds_alternative<artifact::Failure>(unit->second.result)) continue;
      checked[example.symbol].source = backend.RecoverChecked(unit->second.index);
    }
    for (auto& [symbol, probe] : checked) {
      const auto again = backend.Recover(units.at(symbol).index);
      if (const auto* failure = std::get_if<artifact::Failure>(&again)) probe.strict_after = *failure;
    }
    return 0;
  });
  if (auto* failure = std::get_if<artifact::Failure>(&status))
    throw std::runtime_error("image rejected: " + string(failure->reason));
  Require(!units.empty() && std::get<int>(status) == 0, "no function ranges");
  return analysis;
}

std::vector<string> Compile(const Catalog& catalog, bool cpp, const string& level) {
  string source = catalog.preamble + "\n";
  std::set<string> names;
  for (const auto& example : catalog.examples) {
    Require(names.insert(example.symbol).second && example.symbol.size() == 3 &&
            example.symbol[0] == 'q' && example.symbol.find_first_not_of("0123456789", 1) == string::npos,
            "invalid anonymous symbol");
    Require(example.inputs.size() <= 3 && !example.inputs.empty(), "unsupported ABI arity");
    source += example.source + "\n";
  }
  Require(names.contains("q00"), "missing entry function");
  const string path = cpp ? "input.cc" : "input.c";
  Write(path, source);
  std::vector<string> flags{"ccache", cpp ? "clang++" : "clang", "--target=aarch64-linux-gnu",
                            "-march=armv8-a", cpp ? "-std=c++20" : "-std=c17", "-ffreestanding",
                            "-fno-builtin", "-fno-ident", "-fno-stack-protector", "-g0", level};
  if (cpp) flags.insert(flags.end(), {"-fno-exceptions", "-fno-rtti"});
  flags.insert(flags.end(), {"-c", path, "-o", "input.o"});
  RunChecked(flags);
  RunChecked({"aarch64-linux-gnu-objcopy", "--strip-debug", "--remove-section=.comment",
              "--remove-section=.llvm_addrsig", "input.o", "unit.o"});
  RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "q00", "-o", "sample", "unit.o"});
  const auto sections = RunChecked({"aarch64-linux-gnu-readelf", "-SW", "sample"});
  Require(sections.find(".debug") == string::npos && sections.find(".zdebug") == string::npos &&
          Read("sample").find(path) == string::npos, "source provenance leaked into sample");
  return flags;
}

std::vector<Trial> Inputs(const Catalog& catalog, const Units& units) {
  std::vector<Trial> trials;
  constexpr std::uint64_t words[]{0, 1, 0x80000000u, 0xffffffffffffffffull, 0x0123456789abcdefull,
                                  0xfffffffeffffffffull, 0x100000000ull, 0x8000000000000000ull};
  for (const auto& example : catalog.examples) {
    if (!units.contains(example.symbol)) continue;
    for (unsigned i = 0; i < std::size(words); ++i) {
      Trial trial;
      trial.symbol = example.symbol;
      trial.pointer = example.inputs.front() == Type::kPointer;
      const auto stride = example.read_argument
          ? std::max(example.read_argument->stride, example.read_argument->callee_stride) : 0u;
      const bool array = std::ranges::any_of(example.accesses, &Access::stride) || stride;
      const auto count = stride ? trial.memory.size() / stride : 4u;
      Require(count != 0, "array element exceeds the external test window");
      // Adjacent trials differ only in the selector. Exercise both choices
      // independently for each valid array index.
      const auto sample = example.Joined() ? i / 2 : i;
      const std::uint64_t second = array ? sample % count : words[(sample + 3) % std::size(words)];
      trial.arguments = {trial.pointer ? 0 : words[sample], second, words[std::size(words) - 1 - sample]};
      // Only the subarray is shared by consecutive trials in the call
      // chain. Independent sentinels protect the untouched prefix and tail.
      std::span<std::uint8_t> payload = trial.memory;
      if (example.projection) {
        const auto [anchor, hop] = *example.projection;
        const auto step = example.element_forward ? example.element_forward->stride
                                                 : example.read_pair->calls.front().stride;
        Require(hop <= anchor && anchor <= payload.size() && step && step <= (payload.size() - anchor) / 2,
                "projected array exceeds the external test window");
        trial.memory.fill(static_cast<std::uint8_t>(0xa5u ^ anchor ^ sample));
        payload = payload.subspan(anchor, 2 * step);
      }
      if (example.element_forward) {
        const auto& forward = *example.element_forward;
        Require(trial.pointer && example.stateful_call && example.inputs.size() == 3 &&
                forward.stride == payload.size() / 2, "invalid element forwarding trial");
        // Match the downstream trials by buffer contents, including the
        // two unequal index pairs that distinguish the argument order.
        trial.arguments[1] = i & 1u;
        trial.arguments[2] = (i >> 1) & 1u;
        if (forward.swap_indices) std::swap(trial.arguments[1], trial.arguments[2]);
      }
      if (example.read_pair) {
        for (const auto& call : example.read_pair->calls) {
          if (!call.stride) continue;
          // Independent index slots vary at different rates. Two envelopes
          // fit exactly, including the final eight-byte total at byte 56.
          const auto elements = payload.size() / call.stride;
          Require(elements == 2 && call.index_slot > 0 && call.index_slot < example.inputs.size(),
                  "invalid array call trial");
          trial.arguments.at(call.index_slot) = (i >> (call.index_slot - 1)) % elements;
        }
      }
      for (unsigned j = 0; j < payload.size(); ++j)
        payload[j] = static_cast<std::uint8_t>(29 * j + 37 * sample + (j >> 2));
      // Exercise both signed extremes and both sides of zero. Keep the
      // existing pattern in every other byte, including neighboring fields.
      for (const auto& access : example.accesses) {
        if (!access.signed_result) continue;
        const auto high = std::uint64_t{1} << (access.bits - 1);
        const std::uint64_t values[]{0, 1, high - 1, high, high + 1, 2 * high - 1, 2 * high - 2, 2};
        for (unsigned j = 0; j < access.bits / 8; ++j)
          trial.memory.at(access.displacement + j) = static_cast<std::uint8_t>(values[i] >> (8 * j));
      }
      if (example.join == AddressJoin::kDifferent) {
        auto& flags = trial.memory.at(static_cast<std::size_t>(example.accesses.front().displacement));
        flags = static_cast<std::uint8_t>((flags & 0xfeu) | (i & 1u));
      } else if (example.Joined()) {
        trial.arguments.at(example.inputs.size() - 1) = i & 1u;
      }
      if (example.PointeeProbe()) pointee_examples::Prepare(example, trial, i);
      trials.push_back(std::move(trial));
    }
  }
  return trials;
}

void Count(Json& metrics, const string& key, std::size_t matched, std::size_t total) {
  Require(matched <= total, "invalid metric " + key);
  metrics[key] = {{"matched", matched}, {"total", total}};
}

// Locate each source callee independently in the linked image. Neither
// the order of the calls nor the order of the published arguments is fixed.
ReadTargets InspectReadPair(Json& row, const Units& units, const Example& example) {
  const auto& pair = *example.read_pair;
  const auto caller = units.find(example.symbol);
  ReadTargets targets{};
  std::set<std::size_t> sites;
  for (std::size_t i = 0; i < pair.calls.size(); ++i) {
    const auto& symbol = pair.calls[i].target;
    const auto target = units.find(symbol);
    Json edge{{"symbol", symbol}, {"verified", false}};
    if (caller == units.end() || target == units.end()) {
      edge["reason"] = "missing_symbol";
    } else if (const auto transfer = DirectTransfer(caller->second, target->second)) {
      const auto& unit = target->second;
      edge["target"] = unit.index;
      edge["offset"] = transfer->offset;
      edge["word"] = Word(caller->second.code, transfer->offset);
      if (transfer->tail || !sites.insert(transfer->offset).second) {
        edge["reason"] = transfer->tail ? "tail_instead_of_call" : "duplicate_site";
      } else {
        const auto* callee = std::get_if<artifact::Source>(&unit.result);
        targets[i] = CallTarget{unit.index, callee && callee->adapter_commits_result,
                                transfer->offset, false, callee};
        edge["verified"] = true;
      }
    } else {
      edge["reason"] = "missing_or_ambiguous_transfer";
    }
    row["linked_calls"].push_back(std::move(edge));
  }
  // The two different anchors must be observed in one straight-line
  // body. Reject intervening branches, extra calls and early exits.
  bool straight = sites.size() == pair.calls.size();
  if (caller != units.end()) {
    const auto& code = caller->second.code;
    straight &= code.size() >= 4 && code.size() % 4 == 0 && Word(code, code.size() - 4) == 0xd65f03c0u;
    for (std::size_t pc = 0; pc + 4 <= code.size(); pc += 4) {
      const auto word = Word(code, pc);
      row["linked_words"].push_back(word);
      if (pc + 4 == code.size() || sites.contains(pc) || word == 0xd503201fu) continue;
      if ((word & 0x1c000000u) == 0x14000000u) {
        straight = false;
        row["unexpected_control_offsets"].push_back(pc);
      }
    }
  }
  Count(row["metrics"], "verified_read_calls", sites.size(), pair.calls.size());
  Count(row["metrics"], "single_call_block", straight, 1);
  return targets;
}

void CheckReadTransfers() {
  Example example{"caller", "", "", {Type::kPointer}, Type::kU64};
  example.read_pair = ReadPair{{ReadArgument{0, 0, 0, 0, {}, 0, 0, "right"},
                               ReadArgument{0, 0, 8, 0, {}, 0, 0, "left"}}};
  Units units{{"caller", {"", 128, 1, artifact::Failure{}}},
              {"left", {"", 64, 2, artifact::Failure{}}},
              {"right", {"", 160, 3, artifact::Failure{}}}};
  auto check = [&](std::uint32_t middle, std::uint32_t last, unsigned count, bool straight) {
    // BL 64 at 128 and BL 160 at 136. The targets need no recovered code.
    units.at("caller").code = Encode({0x97fffff0u, middle, last, 0xd65f03c0u});
    Json row;
    const auto targets = InspectReadPair(row, units, example);
    const auto& metrics = row.at("metrics");
    Require(metrics.at("verified_read_calls").at("matched") == count &&
            metrics.at("single_call_block").at("matched") == unsigned(straight), row.dump());
    if (straight)
      Require(targets[0] && targets[0]->offset == 8 && targets[1] && targets[1]->offset == 0, row.dump());
  };
  check(0xd503201fu, 0x94000006u, 2, true);
  check(0xd503201fu, 0x14000006u, 1, false);  // Tail jump.
  check(0x94000007u, 0x94000006u, 1, false);  // Ambiguous second site.
  check(0x34000040u, 0x94000006u, 2, false);  // One call can be bypassed.
}

// The target and transfer are resolved from linked bytes before inspecting
// any recovered interface. A missing body or unsupported instruction cannot
// remove an experiment from the requested signature denominator.
SignatureBasis SignatureExpectation(Json& row, const Example& example, std::string_view code) {
  auto& proof = row["signature_evidence"];
  if (!example.Joined() || row.at("join_evidence").at("kind") == "cross_block") {
    proof = {{"kind", "source_contract"}};
    return SignatureBasis::kSource;
  }
  if (row.at("join_evidence").at("kind") != "branchless") {
    proof = {{"kind", "unverified"}, {"reason", row.at("join_evidence").at("reason")}};
  } else {
    std::optional<std::size_t> tail;
    if (row.contains("linked_call")) {
      const auto& call = row.at("linked_call");
      if (call.at("verified").get<bool>() && call.at("tail").get<bool>())
        tail = call.at("offset").get<std::size_t>();
    }
    proof = InspectJoinSignature(example, code, tail);
  }
  const bool dynamic = example.join == AddressJoin::kDifferent;
  const bool verified = proof.at("kind") == (dynamic ? "dynamic_tail" : "selector_eliminated");
  Count(row["metrics"], dynamic ? "verified_dynamic_tails" : "verified_selector_eliminations", verified, 1);
  if (!verified) return SignatureBasis::kUnverified;
  return dynamic ? SignatureBasis::kDynamicTail : SignatureBasis::kEliminatedSelector;
}

// Keep the source denominator even if there is no usable translation.
// Publication precision, in contrast, counts only actual publications.
constexpr const char* combined_requirements[]{
    "address_directions", "field_offsets", "field_accesses", "address_arguments",
    "parameter_layouts", "address_steps", "address_call_arguments", "combined_layouts",
    "combined_local_fields", "combined_field_views", "combined_field_loads", "combined_array_views",
    "combined_call_rendering"};

void ScoreWriteback(Json& row, bool recovered) {
  auto& metrics = row.at("metrics");
  const auto& proof = row.at("writeback_evidence");
  const bool proven = proof.at("kind") == "verified";
  const bool absent = proof.at("kind") == "no_writeback";
  const bool eligible = recovered && proven && metrics.at("address_steps").at("matched") == 1 &&
                        metrics.at("combined_local_fields").at("matched") == 1;
  const auto* use = eligible ? &row.at("assessment").at("writeback_use") : nullptr;
  auto matches = [&](const char* key) {
    return use->at(key) == "x" + std::to_string(proof.at(key).get<unsigned>());
  };
  const bool site = use && (proof.at("stride") == 0 ||
      (use->contains("indexed_offset") && use->at("indexed_offset") == proof.at("load_offset")));
  const bool argument = site && use->at("argument").get<bool>() && matches("base_register");
  const bool addition = site && use->at("addition").get<bool>() && matches("load_register");
  Count(metrics, "writeback_classified", proven || absent, 1);
  Count(metrics, "writeback_arguments", argument, proven);
  Count(metrics, "writeback_additions", addition, proven);
  row["writeback_status"] = absent ? "no_writeback" : !proven ? "unverified"
                            : argument && addition ? "matched" : "incomplete";
}

void CheckWritebackScores() {
  Json row;
  auto& metrics = row["metrics"];
  Count(metrics, "address_steps", 1, 1);
  Count(metrics, "combined_local_fields", 1, 1);
  auto& proof = row["writeback_evidence"];
  proof = {{"kind", "verified"}, {"base_register", 0}, {"load_register", 21},
           {"stride", 32}, {"load_offset", 12}};
  auto& use = row["assessment"]["writeback_use"];
  use = {{"argument", true}, {"addition", true}, {"base_register", "x0"},
         {"load_register", "x21"}, {"indexed_offset", 12}};
  auto check = [&](bool recovered, unsigned arguments, unsigned additions, unsigned total) {
    ScoreWriteback(row, recovered);
    const auto& a = metrics.at("writeback_arguments");
    const auto& b = metrics.at("writeback_additions");
    Require(a.at("matched") == arguments && b.at("matched") == additions &&
            a.at("total") == total && b.at("total") == total, row.dump());
  };
  check(true, 1, 1, 1);
  use["load_register"] = "x20";
  check(true, 1, 0, 1);
  use["load_register"] = "x21";
  use["base_register"] = "x1";
  check(true, 0, 1, 1);
  use["base_register"] = "x0";
  use["indexed_offset"] = 16;
  check(true, 0, 0, 1);
  row.erase("assessment");
  check(false, 0, 0, 1);
  proof["kind"] = "no_writeback";
  check(false, 0, 0, 0);
  Require(metrics.at("writeback_classified").at("matched") == 1, row.dump());
  proof["kind"] = "unverified";
  check(false, 0, 0, 0);
  Require(metrics.at("writeback_classified").at("matched") == 0, row.dump());
}

void AssessCombination(Json& row, const Example& example, bool recovered) {
  auto& metrics = row.at("metrics");
  Count(metrics, "combined_execution", row.at("status") == "matched", 1);
  if (!recovered) {
    for (const auto* key : combined_requirements) Count(metrics, key, 0, 1);
    Count(metrics, "indexed_accesses", 0, example.accesses.front().stride != 0);
    Count(metrics, "stateful_calls", 0, example.stateful_call.has_value());
    Count(metrics, "published_address_steps", 0, 0);
    Count(metrics, "published_combined_layouts", 0, 0);
    Count(metrics, "published_stateful_calls", 0, 0);
  }
  auto gaps = Json::array();
  auto inspect = [&](const char* key) {
    const auto& score = metrics.at(key);
    if (score.at("matched") != score.at("total")) gaps.push_back(key);
  };
  for (const auto* key : combined_requirements) inspect(key);
  for (const auto* key : {"indexed_accesses", "published_address_steps", "published_combined_layouts",
                          "member_definitions", "member_arguments", "element_definitions",
                          "element_arguments", "address_passthrough", "stateful_calls", "published_stateful_calls"})
    inspect(key);
  Count(metrics, "combined_complete", gaps.empty(), 1);
  row["layout_status"] = recovered ? (gaps.empty() ? "matched" : "incomplete")
                                   : row.at("status").get<string>();
  row["layout_gaps"] = std::move(gaps);
}

void AssessJoinRow(Json& row, const Example& example, bool recovered,
                   std::span<const Trial> trials, std::string_view guest) {
  const bool different = example.join == AddressJoin::kDifferent;
  row["join_case"] = different ? "different" : example.read_argument ? "forwarded" : "local";
  auto& metrics = row.at("metrics");
  const auto key = different ? "join_conflict_rejected" : "join_layouts";
  if (!recovered) {
    Count(metrics, key, 0, 1);
    Count(metrics, "join_call_rendering", 0, 1);
  }
  // Check the experiment itself against guest results. A negative pair
  // with identical returns would fail to expose a wrong selected pointer.
  std::optional<std::string_view> previous;
  unsigned pairs = 0, seen = 0;
  for (std::size_t i = 0; i < trials.size(); ++i) {
    const auto& trial = trials[i];
    if (trial.symbol != example.symbol) continue;
    const auto choice = different
        ? trial.memory.at(static_cast<std::size_t>(example.accesses.front().displacement)) & 1u
        : trial.arguments.at(example.inputs.size() - 1);
    Require(choice == (seen & 1u), "selector coverage changed");
    if (example.read_argument)
      Require(trial.arguments[1] == ((seen >> 1) & 1u), "incomplete index and selector combinations");
    ++seen;
    const auto result = guest.substr(i * record_size, 8);
    if (!previous) {
      previous = result;
    } else {
      pairs += (*previous != result) == different;
      previous.reset();
    }
  }
  Count(metrics, "join_trial_pairs", pairs, 4);
  Count(metrics, "join_execution", row.at("status") == "matched", 1);
  const bool proven = metrics.at(key).at("matched") == 1;
  row["layout_status"] = recovered ? (proven ? "matched" : "incomplete") : row.at("status").get<string>();
  const auto& kind = row.at("join_evidence").at("kind");
  Count(metrics, "cross_block_proofs", proven && kind == "cross_block", kind == "cross_block");
  if (example.join == AddressJoin::kForwarded) {
    // Disjoint denominators. A straight-line expression is never evidence
    // that the argument consumed the actual load at a physical join.
    const auto check = kind == "cross_block" ? "join_address_arguments" : "join_named_arguments";
    const bool known = kind == "cross_block" || kind == "branchless";
    Count(metrics, "join_argument_bindings",
          known && proven && metrics.contains(check) && metrics.at(check).at("matched") == 1, 1);
  }
  if (!proven || kind == "unknown" || pairs != 4 || row.at("status") != "matched")
    std::cerr << row.at("language") << " " << row.at("optimization") << " " << example.symbol
              << " execution=" << row.at("status") << " layout=" << row.at("layout_status")
              << " shape=" << row.at("join_evidence") << " pairs=" << pairs << '\n';
}

void ScoreReadArguments(Json& row, const ReadPair& pair, bool recovered) {
  auto& metrics = row.at("metrics");
  const bool optimized = row.at("optimization") != "-O0";
  const bool indexed = pair.calls.front().stride != 0;
  const auto* uses = recovered ? &row.at("assessment").at("read_arguments") : nullptr;
  unsigned matched = 0, members = 0, requested = 0, reloads = 0;
  unsigned arrays = 0, named = 0, required_members = 0;
  for (std::size_t i = 0; i < pair.calls.size(); ++i) {
    const auto& expected = pair.calls[i];
    const bool member = optimized && !pair.Conflict() && expected.displacement != 0;
    required_members += pair.IndependentElements() && expected.displacement != 0;
    requested += member;
    if (!uses) continue;
    const auto& use = uses->at(i);
    const bool correct = use.at("verified").get<bool>();
    matched += correct;
    members += member && correct;
    const bool reloaded = !optimized && correct && use.at("consumes_reload").get<bool>() &&
        use.at("base_reload").get<bool>() && (!expected.stride || use.at("index_reload").get<bool>());
    reloads += reloaded;
    // Preserve the arithmetic-compatible pair score. The stricter source
    // scores require the actual definition at each independently linked call.
    if (pair.IndependentElements() && correct && (optimized || reloaded) &&
        use.at("callee_layout_match").get<bool>()) {
      arrays += use.at(optimized ? "entry_array" : "local_array").get<bool>();
      named += expected.displacement && use.at("named_member").get<bool>();
    }
  }
  const bool both = matched == pair.calls.size() && uses->at(0).at("element") != "" &&
                    uses->at(1).at("element") != "";
  const bool distinct = both && uses->at(0).at("element") != uses->at(1).at("element");
  const bool shared = optimized && indexed && !pair.Conflict();
  const bool separate = optimized && pair.Conflict();
  Count(metrics, "read_member_arguments", members, requested);
  Count(metrics, "shared_element_arguments", shared && both && !distinct ? matched : 0,
        shared ? pair.calls.size() : 0);
  Count(metrics, "independent_element_pairs", separate && distinct, separate);
  Count(metrics, "read_argument_reloads", reloads, optimized ? 0 : pair.calls.size());
  const auto required = pair.IndependentElements() ? pair.calls.size() : 0;
  Count(metrics, "independent_array_arguments", arrays, required);
  Count(metrics, "independent_member_arguments", named, required_members);
  Count(metrics, "independent_array_pairs", required && distinct && arrays == required && named == required_members,
        pair.IndependentElements());
}

void CheckReadArgumentScores() {
  ReadPair pair{{ReadArgument{0, 0, 4, 16}, ReadArgument{0, 0, 8, 16}}, {{4, 32, true, false}}};
  Json row{{"optimization", "-O2"}, {"metrics", Json::object()}};
  auto& uses = row["assessment"]["read_arguments"];
  uses = Json::array({{{"verified", true}, {"element", "a"}}, {{"verified", true}, {"element", "a"}}});
  auto check = [&](int members, int shared, int separate) {
    ScoreReadArguments(row, pair, true);
    const auto& metrics = row.at("metrics");
    Require(metrics.at("read_member_arguments").at("matched") == members &&
            metrics.at("shared_element_arguments").at("matched") == shared &&
            metrics.at("independent_element_pairs").at("matched") == separate, row.dump());
  };
  check(2, 2, 0);
  uses[1]["verified"] = false;
  check(1, 0, 0);
  uses[1]["verified"] = true;
  uses[1]["element"] = "b";
  check(2, 0, 0);
  pair.members.clear();
  pair.calls.back().index_slot = 2;
  check(0, 0, 1);
  uses[1]["verified"] = false;
  check(0, 0, 0);
  uses[1]["verified"] = true;
  uses[1]["element"] = "";
  check(0, 0, 0);
  uses[1]["element"] = "a";
  check(0, 0, 0);

  row["optimization"] = "-O0";
  for (auto& use : uses) {
    use["consumes_reload"] = true;
    use["base_reload"] = true;
    use["index_reload"] = true;
  }
  check(0, 0, 0);
  const auto& metrics = row.at("metrics");
  Require(metrics.at("read_argument_reloads").at("matched") == 2, row.dump());
  uses[1]["consumes_reload"] = false;
  check(0, 0, 0);
  Require(metrics.at("read_argument_reloads").at("matched") == 1, row.dump());
  uses[1]["consumes_reload"] = true;
  uses[1]["index_reload"] = false;
  check(0, 0, 0);
  Require(metrics.at("read_argument_reloads").at("matched") == 1, row.dump());
  uses[0]["base_reload"] = false;
  check(0, 0, 0);
  Require(metrics.at("read_argument_reloads").at("matched") == 0 &&
          metrics.at("read_argument_reloads").at("total") == 2, row.dump());

  pair.element_members = {{4, 32, true, false}, {8, 64, true, false}};
  for (auto& use : uses) {
    use["callee_layout_match"] = true;
    use["local_array"] = true;
    use["entry_array"] = false;
    use["named_member"] = true;
  }
  auto independent = [&](unsigned arrays, unsigned named, unsigned pairs) {
    ScoreReadArguments(row, pair, true);
    Require(metrics.at("independent_array_arguments").at("matched") == arrays &&
            metrics.at("independent_member_arguments").at("matched") == named &&
            metrics.at("independent_array_pairs").at("matched") == pairs, row.dump());
  };
  uses[1]["element"] = "b";
  independent(0, 0, 0);  // Each call is missing one of its two reloads.
  uses[0]["base_reload"] = true;
  uses[1]["index_reload"] = true;
  independent(2, 2, 1);
  uses[1]["consumes_reload"] = false;
  independent(1, 1, 0);
  row["optimization"] = "-O2";
  independent(0, 2, 0);
  for (auto& use : uses) use["entry_array"] = true;
  independent(2, 2, 1);
  uses[1]["element"] = "a";
  independent(2, 2, 0);
  uses[1]["element"] = "b";
  uses[1]["entry_array"] = false;
  independent(1, 2, 0);
  check(0, 0, 1);  // The original arithmetic-compatible score is unchanged.
  uses[1]["entry_array"] = true;
  uses[0]["named_member"] = false;
  independent(2, 1, 0);
  uses[0]["named_member"] = true;
  uses[0]["callee_layout_match"] = false;
  independent(1, 1, 0);

  row.erase("assessment");
  row["optimization"] = "-O2";
  ScoreReadArguments(row, pair, false);
  Require(metrics.at("independent_array_arguments").at("total") == 2 &&
          metrics.at("independent_member_arguments").at("total") == 2 &&
          metrics.at("independent_array_pairs").at("total") == 1 &&
          metrics.at("independent_array_pairs").at("matched") == 0, row.dump());
  Require(metrics.at("independent_element_pairs").at("matched") == 0 &&
          metrics.at("independent_element_pairs").at("total") == 1,
          "refusal removed a conflict case");
}

void AssessReadPairRow(Json& row, const ReadPair& pair, bool recovered) {
  auto& metrics = row.at("metrics");
  ScoreReadArguments(row, pair, recovered);
  const bool entry = pair.IndependentElements() && row.at("optimization") != "-O0";
  bool shared_view = false;
  if (entry) {
    Count(metrics, "local_element_views", 0, 0);
    if (recovered) {
      const auto& view = row.at("assessment").at("local_element_view");
      shared_view = !view.at("uses_local_address_array").get<bool>() &&
                    view.at("address_arrays") == (1u << pair.calls.front().base) &&
                    metrics.at("independent_array_pairs").at("matched") == 1;
    }
  }
  Count(metrics, "shared_entry_views", shared_view, entry);
  row["multiple_call_case"] = pair.Conflict() ? "conflict" : pair.calls.front().stride ? "array" : "fields";
  Count(metrics, "multiple_call_execution", row.at("status") == "matched", 1);
  if (!metrics.contains("matching_trials")) Count(metrics, "matching_trials", 0, 8);
  if (!recovered) {
    Count(metrics, "address_arguments", 0, pair.calls.size());
    Count(metrics, "rendered_read_calls", 0, pair.calls.size());
    Count(metrics, "callee_layouts", 0, pair.calls.size());
    Count(metrics, "address_steps", 0, pair.Conflict() ? 0 : pair.calls.size());
    Count(metrics, "parameter_layouts", 0, !pair.Conflict());
    Count(metrics, "multiple_call_layouts", 0, !pair.Conflict());
    Count(metrics, "multiple_call_conflicts", 0, pair.Conflict());
    Count(metrics, "no_local_accesses", 0, 1);
    Count(metrics, "multiple_call_rendering", 0, 1);
    for (const auto* key : {"published_address_arguments", "published_address_steps", "published_stateful_calls"})
      Count(metrics, key, 0, 0);
  }
  auto gaps = Json::array();
  for (const auto* key : {"verified_read_calls", "single_call_block", "address_arguments",
                          "published_address_arguments", "callee_layouts", "parameter_layouts",
                          "address_steps", "published_address_steps", "no_local_accesses",
                          "multiple_call_layouts", "multiple_call_conflicts",
                          "element_layouts", "published_element_layouts"}) {
    const auto& score = metrics.at(key);
    if (score.at("matched") != score.at("total")) gaps.push_back(key);
  }
  row["layout_status"] = recovered ? (gaps.empty() ? "matched" : "incomplete") : row.at("status").get<string>();
  row["layout_gaps"] = gaps;
  for (const auto* key : {"multiple_call_rendering", "rendered_read_calls", "read_member_arguments",
                          "shared_element_arguments", "independent_element_pairs", "read_argument_reloads",
                          "local_element_views", "independent_array_arguments", "independent_member_arguments",
                          "independent_array_pairs", "shared_entry_views",
                          "published_stateful_calls", "abi_signature"}) {
    const auto& score = metrics.at(key);
    if (score.at("matched") != score.at("total")) gaps.push_back(key);
  }
  if (!gaps.empty() || row.at("status") != "matched") {
    std::cerr << row.at("language") << " " << row.at("optimization") << " " << row.at("symbol")
              << " execution=" << row.at("status") << " gaps=" << gaps << " calls=" << row.at("linked_calls");
    if (row.contains("reason")) std::cerr << " reason=" << row.at("reason");
    if (row.contains("mismatches")) std::cerr << " mismatches=" << row.at("mismatches");
    if (recovered) {
      const auto& assessment = row.at("assessment");
      std::cerr << " rendered=" << assessment.at("rendered_read_calls")
                << " operands=" << assessment.at("read_arguments")
                << " expected=" << assessment.at("expected_calls") << " actual=" << assessment.at("actual_arguments")
                << " steps=" << assessment.at("address_steps") << " layouts=" << assessment.at("actual_parameter_layouts");
      if (assessment.contains("actual_element_layouts"))
        std::cerr << " elements=" << assessment.at("actual_element_layouts");
    }
    std::cerr << '\n';
  }
}

void Aggregate(Json& group, const Json& row) {
  auto& count = group["rows"];
  count = count.is_null() ? 1u : count.get<unsigned>() + 1;
  for (const auto& [name, value] : row.at("metrics").items()) {
    const auto matched = value.at("matched").get<std::size_t>();
    const auto total = value.at("total").get<std::size_t>();
    Require(matched <= total, "invalid ratio " + name);
    auto& sum = group["metrics"][name];
    if (sum.is_null()) sum = {{"matched", 0}, {"total", 0}};
    sum["matched"] = sum.at("matched").get<std::size_t>() + matched;
    sum["total"] = sum.at("total").get<std::size_t>() + total;
  }
  const auto status = row.at("status").get<string>();
  auto& n = group["statuses"][status];
  n = n.is_null() ? 1u : n.get<unsigned>() + 1;
  auto& signatures = group["signature_statuses"][row.at("signature_status").get<string>()];
  signatures = signatures.is_null() ? 1u : signatures.get<unsigned>() + 1;
  if (row.contains("layout_status")) {
    auto& layouts = group["layout_statuses"][row.at("layout_status").get<string>()];
    layouts = layouts.is_null() ? 1u : layouts.get<unsigned>() + 1;
  }
  if (row.contains("join_evidence")) {
    auto& shape = group["join_shapes"][row.at("join_evidence").at("kind").get<string>()];
    shape = shape.is_null() ? 1u : shape.get<unsigned>() + 1;
  }
  if (row.contains("writeback_evidence")) {
    auto& shape = group["writeback_shapes"][row.at("writeback_evidence").at("kind").get<string>()];
    shape = shape.is_null() ? 1u : shape.get<unsigned>() + 1;
  }
  auto add = [](Json& sum, const Json& increment) {
    sum = (sum.is_null() ? 0 : sum.get<std::size_t>()) + increment.get<std::size_t>();
  };
  add(group["source_locals"], row.at("source_locals"));
  if (row.contains("assessment"))
    for (const auto& [part, counts] : row.at("assessment").at("lexical").items())
      for (const auto& [key, value] : counts.items())
        add(group["lexical"][part][key], value);
}

bool EqualRecord(std::string_view actual, std::string_view expected, Type result) {
  // Upper bits of X0 are outside the return contract for 32-bit functions.
  const unsigned width = result == Type::kU32 || result == Type::kI32 ? 4 : 8;
  return actual.substr(0, width) == expected.substr(0, width) && actual.substr(8) == expected.substr(8);
}

void ScoreExecution(Json& row, const Example& example, std::span<const Trial> trials,
                    std::string_view expected, const Execution& run) {
  auto& metrics = row["metrics"];
  Count(metrics, "recompiled", run.compiled, 1);
  Count(metrics, "executed", run.ran, run.compiled);
  if (!run.ran) {
    row["status"] = run.compiled ? "execution_failed" : "compilation_failed";
    row["reason"] = run.error;
    return;
  }
  std::size_t total = 0, correct = 0;
  for (std::size_t i = 0; i < trials.size(); ++i) {
    if (trials[i].symbol != example.symbol) continue;
    const auto reference = expected.substr(i * record_size, record_size);
    const auto actual = std::string_view(run.records).substr(total * record_size, record_size);
    if (EqualRecord(actual, reference, example.result)) ++correct;
    else row["mismatches"].push_back({{"trial", total},
               {"memory", actual.substr(8) != reference.substr(8)},
               {"return", !EqualRecord(actual.substr(0, 8), reference.substr(0, 8), example.result)}});
    ++total;
  }
  Require(total && run.records.size() == total * record_size, "incomplete host records for " + example.symbol);
  Count(metrics, "matching_trials", correct, total);
  Count(metrics, "behavior", correct == total, 1);
  row["status"] = correct == total ? "matched" : "mismatch";
}

// Check the actual machine result separately from the translated source.
// The object model works on logical offsets, with no host or guest pointers.
void ScorePointeeTrials(Json& row, const Example& example, std::span<const Trial> trials,
                        std::string_view guest) {
  std::size_t seen = 0, returns = 0, buffers = 0;
  for (std::size_t i = 0; i < trials.size(); ++i) {
    if (trials[i].symbol != example.symbol) continue;
    auto oracle = trials[i];
    Require((example.symbol == "q67") == oracle.relocations.empty(),
            "unexpected pointer relocation count for " + example.symbol);
    const auto result = pointee_examples::Oracle(example, oracle);
    const auto record = guest.substr(i * record_size, record_size);
    const bool narrow = example.result == Type::kU32 || example.result == Type::kI32;
    const bool same = Word(record, 0) == static_cast<std::uint32_t>(result) &&
                      (narrow || Word(record, 4) == (result >> 32));
    const bool buffer_matches = record.substr(8) == std::string_view(
        reinterpret_cast<const char*>(oracle.memory.data()), oracle.memory.size());
    if (!same || !buffer_matches)
      row["oracle_mismatches"].push_back({{"trial", seen}, {"return", !same}, {"memory", !buffer_matches}});
    returns += same;
    buffers += buffer_matches;
    ++seen;
  }
  Count(row["metrics"], "guest_pointee_returns", returns, 8);
  Count(row["metrics"], "guest_pointee_buffers", buffers, 8);
}

constexpr const char* element_forward_requirements[]{
    "verified_element_transfers", "element_layouts", "published_element_layouts",
    "stateful_interfaces", "stateful_calls", "published_stateful_calls", "element_call_rendering",
    "callee_element_layouts", "address_arguments", "published_address_arguments",
    "forwarded_indexed_roles", "forwarded_index_inputs", "forwarded_element_structure",
    "no_invented_positions",
    "abi_signature", "machine_abi_signature"};

// Compare each source wrapper against the independently executed callee.
// The recorded scalar permutation belongs to the trial, never to the layout.
void AssessElementTrials(Json& row, const Example& example, std::span<const Trial> trials,
                         std::string_view guest) {
  const auto [anchor, hop] = example.projection.value_or(ElementProjection{});
  auto bytes = [](const Trial& trial) {
    return std::string_view(reinterpret_cast<const char*>(trial.memory.data()), trial.memory.size());
  };
  auto result = [&](std::size_t i) {
    const auto pos = i * record_size;
    return Word(guest, pos) | (std::uint64_t{Word(guest, pos + 4)} << 32);
  };
  std::array<unsigned, 4> pairs{};
  std::size_t matched = 0, unchanged = 0;
  for (std::size_t i = 0; i < trials.size(); ++i) {
    const auto& input = trials[i];
    if (input.symbol != example.symbol) continue;
    auto args = input.arguments;
    Require(args[1] < 2 && args[2] < 2, "out-of-range element index");
    ++pairs[args[1] + 2 * args[2]];
    const bool preserved = guest.substr(i * record_size + 8, input.memory.size()) == bytes(input);
    unchanged += preserved;
    if (!example.element_forward) continue;
    const auto& forward = *example.element_forward;
    const auto length = 2 * forward.stride;
    if (forward.swap_indices) std::swap(args[1], args[2]);
    const auto target = std::ranges::find_if(trials, [&](const Trial& other) {
      return other.symbol == example.stateful_call->symbol && other.arguments == args &&
             bytes(other).substr(anchor - hop, length) == bytes(input).substr(anchor, length);
    });
    if (target == trials.end()) continue;
    const auto index = static_cast<std::size_t>(target - trials.begin());
    if (preserved && result(i) == result(index) + forward.increment &&
        guest.substr(index * record_size + 8, target->memory.size()) == bytes(*target))
      ++matched;
  }
  auto& evidence = row["forward_trials"];
  evidence = {{"input_counts", pairs}, {"anchor", anchor}, {"hop", hop}};
  auto& metrics = row["metrics"];
  Count(metrics, "element_input_pairs", std::ranges::count(pairs, 2u), pairs.size());
  if (example.projection) Count(metrics, "projection_buffers", unchanged, 8);
  if (example.element_forward) {
    evidence["swap_indices"] = example.element_forward->swap_indices;
    evidence["increment"] = example.element_forward->increment;
    evidence["target"] = example.stateful_call->symbol;
    Count(metrics, "element_guest_transfers", matched, 8);
  }
}

void CheckProjectionTrials() {
  Example example{"outer", "element_projection", "", {Type::kPointer, Type::kU32, Type::kU32}, Type::kU64};
  example.stateful_call = ExpectedStatefulCall{"inner", 7, 1, 0, 64, 0};
  example.element_forward = ElementForward{0, 0, 16, {{0, 64, true, false}}, true, 1};
  example.projection = ElementProjection{16, 8};
  std::array<Trial, 2> trials{{{"outer", {0, 0, 1}, true}, {"inner", {0, 1, 0}, true}}};
  trials[0].memory.fill(1);
  trials[1].memory.fill(2);
  for (unsigned i = 0; i < 32; ++i)
    trials[0].memory[16 + i] = trials[1].memory[8 + i] = static_cast<std::uint8_t>(i);
  auto check = [&](bool match, bool corrupt_prefix = false) {
    string records(2 * record_size, '\0');
    records[0] = 1;
    for (unsigned i = 0; i < trials.size(); ++i)
      std::ranges::copy(trials[i].memory, records.begin() + i * record_size + 8);
    if (corrupt_prefix) records[8] = 0;
    Json row;
    AssessElementTrials(row, example, trials, records);
    Require(row.at("metrics").at("element_guest_transfers").at("matched") == (match ? 1 : 0), row.dump());
  };
  check(true);
  check(false, true);
  ++trials[1].memory[39];  // Last byte of the downstream array.
  check(false);
  --trials[1].memory[39];
  std::swap(trials[1].arguments[1], trials[1].arguments[2]);
  check(false);
}

void ScoreArgumentLayouts(Json& row, const Example& example, const artifact::Source* caller,
                          const ReadTargets& targets, argument_layouts::Paths& paths) {
  const auto expected = argument_layouts::Expectations(example);
  auto& hops = paths[example.symbol];
  const auto published = caller ? caller->argument_layouts.size() : 0;
  if (published) {
    for (const auto& record : caller->argument_layouts)
      row["actual_argument_layouts"].push_back({
          {"argument_index", record.argument_index}, {"target", record.target},
          {"displacement", record.displacement}, {"elements", record.elements},
          {"first_displacement", record.first_displacement},
          {"first_member", record.first_member}, {"member_count", record.member_count},
          {"observed_members", record.observed_members}});
  }
  std::size_t complete = 0, sites = 0, anchors = 0, projected = 0, observed = 0, context = 0;
  std::size_t projected_hits = 0, observed_hits = 0, context_hits = 0;
  std::array<unsigned, 2> parents{}, children{}, parent_hits{}, child_hits{};
  for (std::size_t i = 0; i < expected.size(); ++i) {
    const auto& edge = expected[i];
    const auto& target = targets.at(i);
    const auto window = argument_layouts::ExpectedWindow(edge);
    const auto match = argument_layouts::Inspect(edge, window, caller, target);
    const auto& arg = edge.argument;
    const bool parent = edge.parent.Elements(), child = edge.child.Elements();
    hops.push_back({edge.target, arg.base, arg.argument, parent, match.Complete()});
    row["expected_argument_layouts"].push_back({
        {"symbol", edge.target}, {"site", target ? Json(target->offset) : Json(nullptr)},
        {"target", target ? Json(target->index) : Json(nullptr)}, {"base", arg.base}, {"slot", arg.argument},
        {"argument_displacement", arg.displacement}, {"parent_displacement", edge.parent.anchor},
        {"parent_elements", parent}, {"displacement", edge.child.anchor}, {"elements", child},
        {"first_displacement", edge.child.members.front().displacement},
        {"first_member", window.first}, {"member_count", window.count}, {"observed_members", window.observed},
        {"fields", window.fields}, {"site_match", match.site}, {"parent_match", match.parent},
        {"child_match", match.child}, {"anchor_match", match.anchor}, {"slice_match", match.slice},
        {"observations_match", match.observations},
        {"matched", match.Complete()}});
    sites += match.site;
    anchors += match.site && match.anchor;
    ++parents[parent];
    ++children[child];
    parent_hits[parent] += match.site && match.parent;
    child_hits[child] += match.site && match.child;
    projected += window.count;
    observed += window.observed;
    context += window.count - window.observed;
    const bool endpoints = match.site && match.parent && match.child && match.anchor;
    if (endpoints && match.slice) projected_hits += window.count;
    if (endpoints && match.observations) observed_hits += window.observed;
    if (match.Complete()) context_hits += window.count - window.observed;
    complete += match.Complete();
  }
  auto& metrics = row.at("metrics");
  Count(metrics, "argument_layouts", complete, expected.size());
  Count(metrics, "published_argument_layouts", complete, published);
  Count(metrics, "argument_layout_sites", sites, expected.size());
  Count(metrics, "argument_layout_anchors", anchors, expected.size());
  Count(metrics, "parameter_parents", parent_hits[0], parents[0]);
  Count(metrics, "element_parents", parent_hits[1], parents[1]);
  Count(metrics, "parameter_children", child_hits[0], children[0]);
  Count(metrics, "element_children", child_hits[1], children[1]);
  Count(metrics, "projected_members", projected_hits, projected);
  Count(metrics, "observed_members", observed_hits, observed);
  Count(metrics, "context_members", context_hits, context);
  if (complete != expected.size() || complete != published)
    std::cerr << row.at("language") << " " << row.at("optimization") << " " << example.symbol
              << " argument layouts=" << complete << "/" << expected.size() << " published=" << published << '\n';
}

void ScoreArgumentPaths(Json& row, const argument_layouts::Paths& paths) {
  std::vector<string> path{row.at("symbol").get<string>()};
  std::array<std::size_t, 2> matched{}, total{};
  const auto& roots = paths.at(path.front());
  for (const auto& root : roots) {
    auto results = Json::array();
    argument_layouts::Trace(paths, root, path, true, results);
    for (auto& result : results) {
      ++total[root.elements];
      matched[root.elements] += result.at("matched").get<bool>();
      row["argument_paths"].push_back(std::move(result));
    }
  }
  auto& metrics = row.at("metrics");
  Count(metrics, "parameter_paths", matched[0], total[0]);
  Count(metrics, "element_paths", matched[1], total[1]);
}

// Keep the guest memory oracle independent of the recovery, including
// calls rejected before any host translation can be produced.
void ScoreMemberTrials(Json& row, const Catalog& catalog, const Example& example,
                       std::span<const Trial> trials, std::string_view guest) {
  Example projected{};
  const Example* writer = &example;
  if (example.read_argument && example.read_argument->write) {
    const auto& call = *example.read_argument;
    const auto leaf = std::ranges::find(catalog.examples, call.target, &Example::symbol);
    Require(leaf != catalog.examples.end() && !call.stride && leaf->mutation != FieldMutation::kNone,
            "missing writer source contract");
    projected.mutation = leaf->mutation;
    projected.accesses = leaf->accesses;
    for (auto& access : projected.accesses) access.displacement += call.displacement;
    writer = &projected;
  }
  std::size_t buffers = 0;
  std::set<std::pair<unsigned, unsigned>> indices;
  for (std::size_t i = 0; i < trials.size(); ++i) {
    const auto& trial = trials[i];
    if (trial.symbol != example.symbol) continue;
    const auto record = guest.substr(i * record_size, record_size);
    const bool match = writer->mutation == FieldMutation::kNone
        ? std::ranges::equal(trial.memory, record.substr(8), {}, {}, [](char c) { return std::uint8_t(c); })
        : mutations::ExpectedBuffer(*writer, trial, record);
    if (match) ++buffers;
    else row["unexpected_guest_buffers"].push_back(i);
    if (example.read_argument && example.read_argument->stride)
      indices.emplace(trial.arguments[1], 0);
    if (example.read_pair && example.read_pair->IndependentElements())
      indices.emplace(trial.arguments[1], trial.arguments[2]);
  }
  Count(row["metrics"], "member_buffers", buffers, 8);
  const auto pairs = example.read_pair && example.read_pair->IndependentElements() ? 4u :
                     example.read_argument && example.read_argument->stride ? 2u : 0u;
  Count(row["metrics"], "member_index_combinations", indices.size(), pairs);
}

std::optional<member_uses::FrameConflict> ScoreMemberRow(
    Json& group, Json& row, const Units& units, const Example& example,
    const ReadTargets& targets, argument_layouts::Paths& paths) {
  const auto unit = units.find(example.symbol);
  const bool present = unit != units.end();
  const auto* source = present ? std::get_if<artifact::Source>(&unit->second.result) : nullptr;
  const bool writer_call = example.read_argument && example.read_argument->write;
  const bool leaf = !example.read_argument && !example.read_pair;
  auto& metrics = row.at("metrics");
  if (present && !row.contains("linked_words")) {
    const auto& code = unit->second.code;
    for (std::size_t i = 0; i + 4 <= code.size(); i += 4)
      row["linked_words"].push_back(Word(code, i));
  }
  if (leaf) {
    const auto code = present ? std::string_view(unit->second.code) : std::string_view{};
    row["leaf_evidence"] = mutations::Inspect(example, code);
  }
  const bool verified = !leaf || row.at("leaf_evidence").at("verified") == true;
  Count(metrics, "verified_member_leaves", leaf && verified, leaf);
  const auto edges = argument_layouts::Expectations(example);
  std::size_t linked = 0;
  std::optional<member_uses::FrameConflict> conflict;
  for (const auto& edge : edges) {
    const auto target = units.find(edge.target);
    if (!present || target == units.end()) continue;
    const auto transfer = DirectTransfer(unit->second, target->second);
    if (!transfer) continue;
    ++linked;
    row["member_transfers"].push_back({{"symbol", edge.target}, {"target", target->second.index},
                                        {"offset", transfer->offset}, {"tail", transfer->tail}});
    if (!transfer->tail && (writer_call || example.mutation != FieldMutation::kNone)) {
      const auto displacement = writer_call ? example.read_argument->displacement
                                             : example.accesses.back().displacement;
      conflict = member_uses::InspectFrame(unit->second.code, transfer->offset, writer_call, displacement);
      Require(conflict.has_value(), example.symbol + ": unverified live save at writer edge");
      row["live_save"] = {{"save", conflict->save}, {"write", conflict->write},
                          {"reload", conflict->reload}, {"expected_offset", conflict->offset},
                          {"expected_reason", conflict->reason}};
    }
  }
  const bool refused = conflict && row.at("status") == "refused" &&
                       row.at("reason") == conflict->reason && row.at("offset") == conflict->offset;
  Count(metrics, "verified_frame_refusals", refused, conflict.has_value());
  Count(metrics, "linked_member_calls", linked, edges.size());
  Count(metrics, "unproven_writer_calls", writer_call && refused, writer_call);
  ScoreArgumentLayouts(row, example, source, targets, paths);
  AssessGuestFields(row, example, source);
  member_uses::Score(row, example, source);
  const bool isolated = source && source->address_fields.empty() && source->field_extensions.empty() &&
                        source->field_updates.empty() && !row.contains("guest_field_view");
  Count(metrics, "no_invented_field_sites", isolated, 1);
  const bool elements = example.read_pair && example.read_pair->IndependentElements();
  const auto steps = elements ? 0u : edges.size();
  const bool exact = source && metrics.at("member_layouts").at("matched") == 1 &&
      source->address_arguments.size() == edges.size() && source->address_steps.size() == steps &&
      source->argument_layouts.size() == edges.size() &&
      metrics.at("argument_layouts").at("matched") == edges.size() &&
      metrics.at("address_steps").at("matched") == steps;
  Count(metrics, "member_projections", exact, 1);
  Count(metrics, "forwarded_member_projections", exact && !edges.empty(), !edges.empty());
  const bool success = verified && linked == edges.size() && exact && isolated &&
                       metrics.at("member_buffers").at("matched") == 8 && row.at("status") == "matched";
  Count(metrics, "member_end_to_end", success, 1);
  if (conflict ? !refused : !success)
    std::cerr << row.at("language") << " " << row.at("optimization") << " " << example.symbol
              << " member evidence=" << metrics.at("member_uses") << " projection=" << exact
              << " execution=" << row.at("status") << " reason=" << row.value("reason", "") << '\n';
  Aggregate(group, row);
  Aggregate(group["groups"][row.at("language").get<string>()][row.at("optimization").get<string>()], row);
  const auto* kind = writer_call ? "writer_calls" :
                     example.mutation == FieldMutation::kNone ? "read_only" : "local_writes";
  Aggregate(group[kind], row);
  Aggregate(group[conflict ? "live_save" : "independent_of_saves"], row);
  return conflict;
}

void ScoreLocalAddress(Json& row, const Catalog& catalog, const Units& units, const Example& example,
                       const member_uses::FrameConflict& frame, const artifact::Source* source,
                       bool local_only) {
  const auto edges = argument_layouts::Expectations(example);
  Require(edges.size() == 1, "expected a single reloaded argument");
  const auto& edge = edges.front();
  const auto& caller = units.at(example.symbol);
  const auto& target = units.at(edge.target);
  const auto transfer = DirectTransfer(caller, target);
  const auto reload = local_address::Inspect(caller.code, frame.write, frame.offset, target.index,
                                             edge.argument.argument);
  const auto leaf = std::ranges::find(catalog.examples, edge.target, &Example::symbol);
  Require(leaf != catalog.examples.end(), "missing source operand for " + edge.target);
  auto& detail = row["local_address"];
  detail["callee"] = edge.target;
  detail["callee_evidence"] = mutations::Inspect(*leaf, target.code);
  const bool verified = transfer && !transfer->tail && transfer->offset == frame.offset && reload &&
                        detail.at("callee_evidence").at("verified") == true &&
                        member_uses::Local(*leaf) == edge.child.members;
  if (reload) {
    detail["expected"] = {{"definition", reload->definition}, {"offset", reload->call},
                          {"target", reload->target}, {"slot", edge.argument.argument},
                          {"stack_offset", reload->entry_offset}};
  }
  const auto evidence = verified && source
      ? local_address::Compare(*source, *reload, edge.argument.argument, edge.child,
                               example.accesses.back().bits,
                               source->scalar_fields ? &example.accesses.back() : nullptr)
      : local_address::Evidence{};
  if (source) {
    for (const auto& use : source->local_address_uses) {
      Json item{{"definition", use.definition}, {"offset", use.offset}, {"target", use.target}};
      if (const auto* layout = std::get_if<artifact::ParameterLayout>(&use.layout)) {
        item["base"] = layout->base;
        item["displacement"] = layout->displacement;
        item["index"] = {{"input", layout->index.input}, {"width", layout->index.width},
                         {"sign", layout->index.sign}, {"coefficient", layout->index.coefficient}};
        item["through_call"] = layout->through_call;
        item["combined"] = layout->combined;
        if (layout->members)
          for (const auto& member : *layout->members)
            item["members"].push_back({{"displacement", member.displacement}, {"bits", member.bits},
                {"read", member.read}, {"write", member.write}, {"uses", member_uses::Describe(member.uses)}});
      } else item["elements"] = true;
      detail["published"].push_back(std::move(item));
    }
  }
  const bool isolated = local_only && source && source->address_steps.empty() &&
                        row.at("metrics").at("member_layouts").at("matched") == 0;
  detail["entry_merge"] = isolated ? "unproven" : "unexpected_or_missing_local";
  auto& metrics = row.at("metrics");
  Count(metrics, "verified_local_reloads", verified, 1);
  Count(metrics, "local_address_sites", evidence.site, 1);
  Count(metrics, "local_pointer_layouts", evidence.shape, 1);
  Count(metrics, "published_local_pointer_layouts", evidence.shape,
        source ? source->local_address_uses.size() : 0);
  Count(metrics, "local_callee_uses", evidence.uses, 1);
  Count(metrics, "named_local_reloads", evidence.rendering.declared, 1);
  Count(metrics, "consumed_local_reloads", evidence.rendering.consumed, 1);
  Count(metrics, "unproven_entry_merges", isolated, 1);
}

void ScoreCheckedRow(Json& group, const Json& strict, const Example& example,
                     const Catalog& catalog, const Units& units,
                     const member_uses::FrameConflict& frame, const CheckedProbe& probe,
                     std::span<const Trial> trials, std::string_view expected, const Execution* run) {
  const auto& unit = units.at(example.symbol);
  Json row{{"symbol", example.symbol}, {"index", unit.index}, {"language", strict.at("language")},
           {"optimization", strict.at("optimization")}, {"source_locals", example.source_locals},
           {"live_save", strict.at("live_save")}, {"expected_registers", frame.saved_registers},
           {"signature_status", "unknown"}, {"status", "unavailable"}};
  auto& metrics = row["metrics"];
  const auto* before = std::get_if<artifact::Failure>(&unit.result);
  const auto& after = probe.strict_after;
  auto rejection = [](const artifact::Failure& failure) {
    return Json{{"stage", static_cast<unsigned>(failure.stage)}, {"offset", failure.offset},
                {"reason", failure.reason}};
  };
  row["strict_before"] = before ? rejection(*before) : Json(nullptr);
  row["strict_after"] = after ? rejection(*after) : Json(nullptr);
  const bool stable = before && after && before->offset == frame.offset && before->reason == frame.reason &&
                      before->stage == after->stage && before->offset == after->offset &&
                      before->reason == after->reason;
  const auto* source = probe.source ? &probe.source->body : nullptr;
  const bool mask = probe.source && probe.source->checked_registers == frame.saved_registers;
  Count(metrics, "strict_unchanged", stable, 1);
  Count(metrics, "recovered", source != nullptr, 1);
  Count(metrics, "register_masks", mask, 1);
  Count(metrics, "checked_entries", run != nullptr, 1);
  Count(metrics, "matching_trials", 0, 8);
  Count(metrics, "abi_signature", 0, 1);
  if (source) {
    row["checked_registers"] = probe.source->checked_registers;
    for (const auto& site : probe.source->checked_writes) {
      Json alias{{"offset", site.offset}, {"through_call", site.through_call}};
      for (const auto& save : site.saves)
        alias["saves"].push_back({save.reg, save.begin, save.end});
      for (const auto& write : site.writes)
        alias["writes"].push_back({write.input, write.begin, write.end});
      row["stack_aliases"].push_back(std::move(alias));
    }
    row["recovered_source"] = source->text;
    AssessBodySignature(row, example, *source);
    if (row.at("interface") != "state" && row.at("result").at("bits") != 0)
      row["signature_status"] = metrics.at("abi_signature").at("matched") == 1 ? "matched" : "mismatch";
    if (run) ScoreExecution(row, example, trials, expected, *run);
    else row["status"] = "invalid_entry";
  }
  AssessGuestFields(row, example, source);
  member_uses::Score(row, example, source);
  row["layout_status"] = metrics.at("published_member_layouts").at("total") == 0 ? "unknown" :
                         metrics.at("member_layouts").at("matched") == 1 ? "matched" : "mismatch";
  // A store may change the spilled pointer later reloaded as the BL
  // argument. Check the local member independently without awarding the
  // combined projection or granting an identity to the reloaded pointer.
  const bool reloaded = frame.write < frame.offset && frame.offset >= 4 &&
      (Word(unit.code, frame.offset - 4) & 0xffc003ffu) == 0xf94003e0u;
  if (reloaded) {
    Example local{};
    local.accesses = example.accesses;
    local.mutation = example.mutation;
    Json observation;
    member_uses::Score(observation, local, source);
    const auto& observed = observation.at("metrics");
    const bool valid = observed.at("member_layouts").at("matched") == 1 &&
                       source && source->argument_layouts.empty() && source->address_arguments.empty();
    if (valid) row["layout_status"] = "local_only";
    Count(metrics, "local_only_layouts", valid, 1);
    metrics["local_only_uses"] = observed.at("member_uses");
    metrics["published_local_only_uses"] = observed.at("published_member_uses");
    ScoreLocalAddress(row, catalog, units, example, frame, source, valid);
  }
  const bool success = stable && mask && row.at("status") == "matched";
  // Each ordinary record is emitted only after both host probes for
  // every independently identified slot complete without throwing.
  const auto cases = frame.slots.size() * 8;
  Count(metrics, "saved_byte_changed", success ? cases : 0, cases);
  Count(metrics, "saved_byte_preserved", success ? cases : 0, cases);
  Count(metrics, "end_to_end", success, 1);
  if (!success)
    std::cerr << row.at("language") << " " << row.at("optimization") << " " << example.symbol
              << " checked=" << row.at("status") << " strict unchanged=" << stable
              << " mask matches=" << mask << " " << row.value("reason", "") << '\n';
  Aggregate(group, row);
  Aggregate(group["groups"][row.at("language").get<string>()][row.at("optimization").get<string>()], row);
  group["functions"].push_back(std::move(row));
}

void RequireCheckedEvidence(const Json& group) {
  const auto& metrics = group.at("metrics");
  std::cout << "checked_returns " << group.at("statuses") << " trials " << metrics.at("matching_trials")
            << " signatures " << group.at("signature_statuses") << " member uses " << metrics.at("member_uses")
            << '\n';
  Require(group.at("rows") == 26, "wrong checked return corpus");
  for (const auto* name : {"saved_byte_changed", "saved_byte_preserved"}) {
    const auto& result = metrics.at(name);
    Require(result.at("total") == 672 && result.at("matched") == result.at("total"),
            string("incomplete checked alias evidence for ") + name + ": " + result.dump());
  }
  for (const auto* key : {"strict_unchanged", "recovered", "register_masks", "checked_entries",
                          "abi_signature", "recompiled", "executed", "end_to_end", "matching_trials"}) {
    const auto total = std::string_view(key) == "matching_trials" ? 208 : 26;
    const auto& score = metrics.at(key);
    Require(score.at("matched") == total && score.at("total") == total,
            string("incomplete checked return evidence for ") + key + ": " + score.dump());
  }
  for (const auto* key : {"local_only_layouts", "local_only_uses", "published_local_only_uses"})
    Require(metrics.at(key).at("matched") == 4 && metrics.at(key).at("total") == 4,
            string("invalid local evidence after pointer reload: ") + key);
  Require(metrics.at("member_layouts").at("matched") == 22 &&
          metrics.at("member_layouts").at("total") == 26 &&
          metrics.at("member_uses").at("matched") == 44 &&
          metrics.at("member_uses").at("total") == 52, "checked member coverage changed");
  for (const auto* key : {"verified_local_reloads", "local_address_sites", "local_pointer_layouts",
                          "published_local_pointer_layouts", "local_callee_uses", "named_local_reloads",
                          "consumed_local_reloads", "unproven_entry_merges"}) {
    const auto& score = metrics.at(key);
    Require(score.at("matched") == 4 && score.at("total") == 4,
            string("incomplete checked local pointer evidence for ") + key + ": " + score.dump());
  }
}

void RequireMemberEvidence(const Json& group) {
  const auto& writers = group.at("writer_calls");
  const auto& core = group.at("independent_of_saves");
  std::cout << "member_uses " << group.at("statuses") << " writer calls "
            << writers.at("metrics").at("member_end_to_end") << '\n';
  Require(group.at("rows") == 130 && group.at("read_only").at("rows") == 70 &&
          group.at("local_writes").at("rows") == 50 && writers.at("rows") == 10,
          "incomplete member use corpus");
  auto require = [](const Json& rows, const char* name, unsigned total) {
    const auto& metric = rows.at("metrics").at(name);
    Require(metric.at("matched") == total && metric.at("total") == total,
            string("incomplete member evidence for ") + name + ": " + metric.dump());
  };
  // The entire source corpus remains the denominator. Classify the
  // machine edges independently before checking the decompiler's result.
  require(group, "member_buffers", 1040);
  require(group, "member_index_combinations", 60);
  require(group, "linked_member_calls", 110);
  require(group, "verified_frame_refusals", 26);
  Require(group.at("live_save").at("statuses").at("refused") == 26 &&
          core.at("rows") == 104 && writers.at("statuses").at("matched") == 8 &&
          writers.at("statuses").at("refused") == 2, "writer edge classification changed");
  require(core, "matching_trials", 832);
  require(core, "verified_member_leaves", 40);
  require(core, "forwarded_member_projections", 64);
  require(group, "field_base_arguments", 40);
  require(group, "published_field_bases", 40);
  for (const auto* name : {"subobject_layouts", "subobject_instances", "instance_sites",
                           "instance_mirrors", "instance_calls", "instance_memory_order"}) {
    require(core, name, 8);
    const auto& score = writers.at("metrics").at(name);
    Require(score.at("matched") == 8 && score.at("total") == 10,
            string("writer instance evidence including frame refusals: ") + name + score.dump());
  }
  for (const auto* name : {"member_layouts", "published_member_layouts", "member_projections",
                           "member_end_to_end", "machine_abi_signature", "no_invented_field_sites"})
    require(core, name, 104);
  for (const auto* name : {"argument_layouts", "published_argument_layouts"}) require(core, name, 84);
  require(core, "member_uses", 158);
  require(core, "published_member_uses", 158);
  require(core, "member_sign_to_32", 46);
  require(core, "member_sign_to_64", 20);
  require(core, "member_zero_to_32", 66);
  require(core, "member_zero_to_64", 0);
  require(core, "member_update", 26);
  require(core, "independent_read_write", 8);
  const auto& metrics = group.at("metrics");
  auto overall = [&](const char* name, unsigned hits, unsigned expected) {
    const auto& score = metrics.at(name);
    Require(score.at("matched") == hits && score.at("total") == expected, string(name) + score.dump());
  };
  overall("member_end_to_end", 104, 130);
  overall("matching_trials", 832, 1040);
  overall("member_update", 26, 40);
  overall("member_uses", 158, 210);
  overall("independent_read_write", 8, 20);
}

void RunLevel(const Toolchain& tools, const Catalog& catalog, bool cpp, const string& level, Json& report) {
  cli_fixture::Workspace local;
  const string language = cpp ? "c++20" : "c17";
  const auto flags = Compile(catalog, cpp, level);
  report["compile"][language][level] = flags;
  const auto [units, checked] = Analyze(Read("sample"), catalog.examples);
  report["inline_helpers"].push_back({{"language", language}, {"optimization", level},
      {"helper", cpp ? "rotate_left<11>" : "rotate_left_11"},
      {"standalone_symbol", std::ranges::any_of(units, [](const auto& unit) {
         return unit.first.find("rotate_left") != string::npos;
       })}});
  const auto trials = Inputs(catalog, units);
  const auto expected = Guest(trials, "unit.o");
  Require(expected.size() == trials.size() * record_size, "incomplete guest output");
  const auto guest = Analyze(Read("guest")).units;

  std::vector<Translation> translations;
  std::vector<const Unit*> by_index(units.size());
  for (const auto& [symbol, unit] : units) {
    by_index.at(unit.index) = &unit;
    const auto it = guest.find(symbol);
    Require(it != guest.end() && it->second.address == unit.address && it->second.code == unit.code,
            "different guest function " + symbol);
    if (const auto* source = std::get_if<artifact::Source>(&unit.result))
      translations.push_back({symbol, unit.index, source->text});
  }
  for (const auto& [symbol, probe] : checked) {
    const auto index = units.at(symbol).index;
    if (!probe.source || !CheckedEntry(probe.source->body.text, index)) continue;
    // Sharing a batch must not let a harness-only adapter satisfy a missing
    // ordinary callee or make one checked root callable from another.
    const auto entry = "function_" + std::to_string(index) + "(";
    for (const auto& [name, candidate] : units) {
      if (const auto* source = std::get_if<artifact::Source>(&candidate.result))
        Require(source->text.find(entry) == string::npos, name + ": strict caller of checked root " + symbol);
    }
    for (const auto& [name, other] : checked)
      if (name != symbol && other.source)
        Require(other.source->body.text.find(entry) == string::npos, name + ": nested checked root " + symbol);
    const auto example = std::ranges::find(catalog.examples, symbol, &Example::symbol);
    Require(example != catalog.examples.end() && example->read_argument, "missing checked writer");
    const auto& edge = *example->read_argument;
    const auto call = DirectTransfer(units.at(symbol), units.at(edge.target));
    Require(call && !call->tail, "missing checked call");
    Require(edge.write || !example->accesses.empty(), "missing external byte store");
    const auto anchor = edge.write ? edge.displacement : example->accesses.back().displacement;
    const auto frame = member_uses::InspectFrame(units.at(symbol).code, call->offset, edge.write, anchor);
    Require(frame.has_value(), "missing checked alias frame");
    auto offset = anchor;
    if (edge.write) {
      const auto field = std::ranges::find(edge.members, true, &artifact::AddressMember::write);
      Require(field != edge.members.end() && field->bits == 8 && field->uses.update && !edge.stride,
              "expected a byte update by the linked writer");
      offset += edge.callee_displacement + field->displacement;
    } else {
      Require(example->accesses.back().bits == 8 && example->accesses.back().write,
              "expected an external byte store");
    }
    Require(offset >= 0 && offset < 64, "unsupported checked write offset");
    translations.push_back({symbol, index, CheckedTranslation(*probe.source, index, *frame, offset)});
  }
  std::ranges::sort(translations, {}, &Translation::index);
  auto runs = Host(trials, translations, tools.host, tools.include_dir, tools.state);
  Require(runs.size() == translations.size(), "incomplete recompilation result");
  // Share compilation and the real callees, never strict execution credit.
  std::map<string, Execution> executed, checked_runs;
  for (std::size_t i = 0; i < runs.size(); ++i) {
    const auto& symbol = translations[i].symbol;
    auto& results = checked.contains(symbol) ? checked_runs : executed;
    results.emplace(symbol, std::move(runs[i]));
  }
  argument_layouts::Paths paths;
  std::vector<Json> rows;
  rows.reserve(catalog.examples.size());
  for (const auto& example : catalog.examples) {
    const auto& symbol = example.symbol;
    Json row{{"language", language}, {"optimization", level}, {"symbol", symbol},
             {"category", example.category}, {"source", example.source}, {"source_locals", example.source_locals}};
    const auto unit = units.find(symbol);
    const bool present = unit != units.end();
    const bool inspect_writeback = example.Combined() && example.read_argument &&
        example.read_argument->displacement && example.accesses.size() == 1 &&
        example.accesses.front().bits == 64;
    if (inspect_writeback)
      row["writeback_evidence"] = {{"kind", "unverified"}, {"reason", "missing_symbol"}};
    if (example.Joined()) row["join_evidence"] = {{"kind", "unknown"}, {"reason", "missing_symbol"}};
    if (present) {
      row["address"] = unit->second.address;
      row["code_bytes"] = unit->second.code.size();
      if (example.read_argument || example.Combined() || example.Joined() || example.element_forward) {
        const auto& code = unit->second.code;
        for (std::size_t i = 0; i + 4 <= code.size(); i += 4)
          row["linked_words"].push_back(Word(code, i));
        const auto& target = example.element_forward ? example.stateful_call->symbol
                             : example.read_argument ? example.read_argument->target : example.unproven_target;
        std::optional<std::size_t> offset;
        if (!target.empty()) {
          row["linked_call"] = {{"target", target}, {"verified", false}};
          const auto found = units.find(target);
          if (found != units.end()) {
            if (const auto call = DirectTransfer(unit->second, found->second)) {
              offset = call->offset;
              row["linked_call"] = {{"target", target}, {"verified", true},
                                    {"offset", call->offset}, {"tail", call->tail}};
            }
          }
        }
        if (inspect_writeback)
          row["writeback_evidence"] = InspectWriteback(code, example.accesses.front(),
                                                       *example.read_argument, offset);
        if (example.Joined()) {
          if (!target.empty() && !offset)
            row["join_evidence"] = {{"kind", "unknown"}, {"reason", "unverified_target"}};
          else
            row["join_evidence"] = InspectAddressJoin(code, offset);
        }
      }
    }
    const bool recovered = executed.contains(symbol);
    auto& metrics = row["metrics"];
    Count(metrics, "symbol_present", present, 1);
    Count(metrics, "recovered", recovered, present);
    if (example.PointeeProbe()) {
      Count(metrics, "matching_trials", 0, 8);
      ScorePointeeTrials(row, example, trials, expected);
    } else if (example.MemberProbe()) {
      Count(metrics, "matching_trials", 0, 8);
      ScoreMemberTrials(row, catalog, example, trials, expected);
    } else if (example.mutation != FieldMutation::kNone) {
      Count(metrics, "matching_trials", 0, 8);
      std::size_t buffers = 0;
      for (std::size_t i = 0; i < trials.size(); ++i) {
        if (trials[i].symbol != symbol) continue;
        const auto record = std::string_view(expected).substr(i * record_size, record_size);
        if (mutations::ExpectedBuffer(example, trials[i], record)) ++buffers;
        else row["unexpected_guest_buffers"].push_back(i);
      }
      Count(metrics, "guest_mutation_buffers", buffers, 8);
    }
    if (example.element_forward || example.projection) AssessElementTrials(row, example, trials, expected);
    if (example.element_forward) {
      const bool linked = row.contains("linked_call") && row.at("linked_call").at("verified").get<bool>();
      const bool tail = linked && row.at("linked_call").at("tail").get<bool>();
      Count(metrics, "verified_element_transfers", linked && !(tail && example.element_forward->increment), 1);
      row["element_transfer"] = !linked ? "unknown" : tail ? "tail" : "ordinary";
      Count(metrics, "matching_trials", 0, 8);
    }
    auto read_targets = example.read_pair ? InspectReadPair(row, units, example) : ReadTargets{};
    const auto basis = SignatureExpectation(row, example, present ? std::string_view(unit->second.code)
                                                                 : std::string_view{});
    Count(metrics, "abi_signature", 0, 1);
    Count(metrics, "machine_abi_signature", 0, 1);
    std::optional<JoinedSlot> joined_slot;
    if (example.join == AddressJoin::kForwarded && row.at("join_evidence").at("kind") == "cross_block") {
      const auto& evidence = row.at("join_evidence");
      joined_slot = JoinedSlot{evidence.at("entry_offset").get<std::int64_t>(), evidence.at("base") == 31};
      // The linked call determines the denominator, even on refusal or a
      // missing publication. Reference arguments cannot earn value credit.
      Count(metrics, "join_address_stores", 0, 2);
      Count(metrics, "join_address_reloads", 0, 1);
      Count(metrics, "join_address_arguments", 0, 1);
    }
    // Establish the denominator before inspecting recovery success or output.
    if (!recovered) {
      const bool elements = example.read_pair && example.read_pair->IndependentElements();
      Count(metrics, "element_layouts", 0, elements || example.element_forward);
      Count(metrics, "published_element_layouts", 0, 0);
      Count(metrics, "local_element_views", 0, elements);
      if (example.element_forward) {
        for (const auto* key : {"address_arguments", "stateful_interfaces", "stateful_calls", "callee_element_layouts",
                                "forwarded_indexed_roles", "forwarded_index_inputs", "forwarded_element_structure",
                                "no_invented_positions", "element_call_rendering"})
          Count(metrics, key, 0, 1);
        Count(metrics, "published_address_arguments", 0, 0);
        Count(metrics, "published_stateful_calls", 0, 0);
      }
      const string key = example.product_call ? "forwarded_high_product_results" : "high_product_results";
      Count(metrics, key, 0, example.high_product_result.has_value());
      Count(metrics, "published_" + key, 0, 0);
      if (example.read_argument) {
        Count(metrics, "address_steps", 0, 1);
      }
      if (example.read_argument && !example.Joined()) {
        const auto& argument = *example.read_argument;
        Count(metrics, "address_call_arguments", 0, 1);
        Count(metrics, "member_definitions", 0, argument.displacement != 0);
        Count(metrics, "member_arguments", 0, argument.displacement != 0);
        Count(metrics, "element_definitions", 0, argument.stride != 0);
        Count(metrics, "element_arguments", 0, argument.stride != 0);
        Count(metrics, "address_passthrough", 0, !argument.displacement && !argument.stride);
      }
    }
    std::vector<IntegerUse> machine_uses, forwarded;
    if (example.product_call) {
      const auto& call = *example.product_call;
      auto& proof = row["product_call"];
      forwarded = ForwardedUses(units, example, proof);
      Count(metrics, call.tail ? "verified_tail_product_calls" : "verified_ordinary_product_calls",
            !forwarded.empty(), 1);
      const auto requested = call.Uses().size();
      Count(metrics, "forwarded_verified_operands", forwarded.size(), requested);
      if (forwarded.empty())
        std::cerr << language << " " << level << " " << symbol << " " << proof.dump() << '\n';
      if (!recovered) {
        Count(metrics, "forwarded_integer_uses", 0, requested);
        Count(metrics, "forwarded_product_inputs", 0, requested);
        Count(metrics, "machine_forwarded_integer_uses", 0, requested);
        Count(metrics, "forwarded_source_agreement", 0, 1);
      }
    }
    Json evidence;
    if (example.category == "scalar" && !example.integer_uses.empty()) {
      const auto sites = present ? WideningSites(unit->second.code) : std::nullopt;
      Require(sites.has_value(), symbol + ": missing linked word extensions at " + level);
      row["signed_word_extension_offsets"] = *sites;
      machine_uses = {{0, 32, true}, {1, 32, true}};
    }
    if (example.category == "integer_use") {
      if (present)
        machine_uses = ProductUses(unit->second.code, evidence);
      else
        evidence = {{"kind", "unverified_product"}, {"reason", "missing_symbol"}};
      Count(metrics, "machine_verified_operands", machine_uses.size(), 2);
      if (machine_uses.empty())
        std::cerr << language << " " << level << " " << symbol << " " << evidence.dump() << '\n';
      if (!recovered) {
        row["machine_product"] = evidence;
        Count(metrics, "integer_uses", 0, example.integer_uses.size());
        Count(metrics, "machine_integer_uses", 0, machine_uses.size());
        if (evidence.at("kind") == "direct_entry_product")
          Count(metrics, "direct_integer_uses", 0, example.integer_uses.size());
      }
    }
    if (!present) {
      row["status"] = "no_distinct_symbol";
      row["reason"] = "No standalone body. Cannot distinguish merge, inlining or elimination.";
    } else if (!recovered) {
      const auto& failure = std::get<artifact::Failure>(unit->second.result);
      row["status"] = "refused";
      row["reason"] = failure.reason;
      row["offset"] = failure.offset;
    } else {
      const auto& source = std::get<artifact::Source>(unit->second.result);
      std::size_t matched = 0;
      std::optional<std::size_t> previous;
      for (const auto& call : source.stateful_calls) {
        if ((!previous || *previous < call.offset) && call.target < by_index.size() &&
            by_index[call.target] && MatchesCallee(unit->second, call, *by_index[call.target]))
          ++matched;
        previous = call.offset;
      }
      Count(metrics, "published_stateful_calls", matched, source.stateful_calls.size());
      std::optional<CallTarget> target;
      if (example.read_argument || example.stateful_call) {
        const auto& symbol_name = example.read_argument ? example.read_argument->target
                                                        : example.stateful_call->symbol;
        Require(!example.stateful_call || example.stateful_call->symbol == symbol_name,
                symbol + ": inconsistent call expectations");
        const auto found = units.find(symbol_name);
        if (found != units.end()) target = DirectTarget(unit->second, found->second);
        read_targets.front() = target;
      }
      auto assessment = Assess(example, source, target, machine_uses, forwarded, joined_slot, basis, read_targets);
      if (joined_slot && !assessment.at("joined_address").at("consumed").get<bool>())
        std::cerr << language << " " << level << " " << symbol << " "
                  << assessment.at("joined_address").dump() << '\n';
      const bool calls_match = assessment.at("lexical").at("body").at("effect_calls") ==
                               source.stateful_calls.size();
      if (example.Joined())
        Count(metrics, "join_call_rendering", calls_match, 1);
      else if (example.Combined())
        Count(metrics, "combined_call_rendering", calls_match, 1);
      else if (example.read_pair)
        Count(metrics, "multiple_call_rendering",
              calls_match && assessment.at("rendered_read_calls").size() == example.read_pair->calls.size(), 1);
      else if (!example.element_forward)
        Require(calls_match, symbol + ": direct call count does not match emitted source");
      metrics.update(assessment.at("metrics"));
      if (example.product_call) {
        const auto expected_uses = example.product_call->Uses();
        // A corrected UMULH must still have unsigned machine uses in the
        // caller. Keep the source agreement check independent of the result.
        const auto agreed = std::ranges::count_if(expected_uses, [&](const auto& use) {
          return std::ranges::find(forwarded, use) != forwarded.end();
        });
        const auto& observed = metrics.at("machine_forwarded_integer_uses");
        const auto& published = metrics.at("machine_published_forwarded_integer_uses");
        Count(metrics, "forwarded_source_agreement",
              !forwarded.empty() && observed.at("matched") == forwarded.size() &&
              published.at("matched") == forwarded.size() && published.at("total") == forwarded.size() &&
              metrics.at("forwarded_integer_uses").at("matched") == agreed &&
              metrics.at("published_forwarded_integer_uses").at("matched") == agreed, 1);
        if (forwarded.empty())
          Count(metrics, "machine_forwarded_integer_uses", 0, expected_uses.size());
      }
      if (!evidence.is_null()) {
        // A compiler may use SMULH directly or correct an unsigned high
        // half. Check each row against the independent intersection, never
        // require a fixed number of source/machine disagreements.
        const auto agreed = std::ranges::count_if(example.integer_uses, [&](const auto& use) {
          return std::ranges::find(machine_uses, use) != machine_uses.end();
        });
        Require(metrics.at("integer_uses").at("matched") == agreed &&
                metrics.at("published_integer_uses").at("matched") == agreed,
                symbol + ": incorrect source and instruction agreement at " + level);
        if (evidence.at("kind") == "direct_entry_product")
          metrics["direct_integer_uses"] = metrics.at("integer_uses");
        assessment["high_product_evidence"] = evidence.at("kind");
        assessment["machine_product"] = std::move(evidence);
      }
      assessment.erase("metrics");
      row["assessment"] = std::move(assessment);
      row["recovered_source"] = source.text;
      row["instructions"] = source.instructions;
      ScoreExecution(row, example, trials, expected, executed.at(symbol));
    }
    Count(metrics, "end_to_end", row.at("status") == "matched", present);
    const bool machine_match = metrics.at("machine_abi_signature").at("matched") == 1;
    row["signature_status"] = basis == SignatureBasis::kUnverified ? "unverified"
        : !recovered || row.at("assessment").at("interface") == "state" ? "missing"
        : !machine_match ? "mismatch"
        : basis == SignatureBasis::kEliminatedSelector ? "selector_eliminated" : "matched";
    if (!machine_match)
      std::cerr << language << " " << level << " " << symbol << " signature=" << row.at("signature_status")
                << " evidence=" << row.at("signature_evidence") << '\n';
    if (example.PointeeProbe()) {
      const auto code = present ? std::string_view(unit->second.code) : std::string_view{};
      for (std::size_t i = 0; i + 4 <= code.size(); i += 4)
        row["linked_words"].push_back(Word(code, i));
      const auto* source = present ? std::get_if<artifact::Source>(&unit->second.result) : nullptr;
      if (!example.PointeeCall()) {
        pointee_evidence::Score(row, code, source);
      } else if (symbol != "q67") {
        const auto& target = units.at("q67");
        const auto call = present ? DirectTransfer(unit->second, target) : std::nullopt;
        row["linked_call"] = {{"verified", call.has_value()}, {"target", "q67"}};
        if (call) {
          row["linked_call"]["offset"] = call->offset;
          row["linked_call"]["tail"] = call->tail;
        }
        pointee_calls::Score(row, code, target.code, target.index, call ? call->offset : SIZE_MAX, source);
      }
      auto& group = report[example.PointeeCall() ? "pointee_calls" : "pointees"];
      Aggregate(group, row);
      Aggregate(group["groups"][language][level], row);
      Aggregate(group["symbols"][symbol], row);
      group["functions"].push_back(std::move(row));
      continue;
    }
    if (example.MemberProbe()) {
      const auto frame = ScoreMemberRow(report["member_uses"], row, units, example, read_targets, paths);
      // The linked live frame, not availability of a checked translation,
      // establishes this independent denominator.
      if (frame) {
        const CheckedProbe unavailable{};
        const auto probe = checked.find(symbol);
        const auto run = checked_runs.find(symbol);
        ScoreCheckedRow(report["checked_returns"], row, example, catalog, units, *frame,
                        probe == checked.end() ? unavailable : probe->second,
                        trials, expected, run == checked_runs.end() ? nullptr : &run->second);
      }
      report["member_uses"]["functions"].push_back(std::move(row));
      continue;
    }
    if (example.mutation != FieldMutation::kNone) {
      const auto* source = present ? std::get_if<artifact::Source>(&unit->second.result) : nullptr;
      std::vector<Access> stable;
      const auto bytes = present ? std::string_view(unit->second.code) : std::string_view{};
      auto evidence = mutations::Inspect(example, bytes, &stable);
      if (!evidence.at("verified").get<bool>()) stable.clear();
      AssessGuestFields(row, example, source, stable);
      mutations::Score(row, example, bytes, source, std::move(evidence));
      auto& group = report["field_mutations"];
      const bool uncertain = metrics.at("uncertain_base_reloads").at("matched") == 1;
      if (!uncertain) member_uses::Score(row, example, source);
      Aggregate(group, row);
      Aggregate(group["groups"][language][level], row);
      Aggregate(group[uncertain ? "reloaded_after_store" : "stable_base"], row);
      if (row.at("status") != "matched" ||
          metrics.at(uncertain ? "preserved_uncertain_bases" : "mutation_sites").at("matched") != 1)
        std::cerr << language << " " << level << " " << symbol << " " << row.at("status")
                  << " mutation=" << row.at("mutation_evidence") << '\n';
      group["functions"].push_back(std::move(row));
      continue;
    }
    if (example.Combined()) {
      AssessCombination(row, example, recovered);
      if (inspect_writeback) {
        ScoreWriteback(row, recovered);
        if (row.at("writeback_status") == "incomplete" || row.at("writeback_status") == "unverified")
          std::cerr << language << " " << level << " " << symbol << " writeback=" << row.at("writeback_evidence")
                    << " operands=" << (recovered ? row.at("assessment").at("writeback_use") : Json(nullptr))
                    << '\n';
        Aggregate(report["writebacks"][language][example.accesses.front().stride ? "indexed" : "direct"], row);
      }
      if (row.at("layout_status") != "matched" || row.at("status") != "matched")
        std::cerr << language << " " << level << " " << symbol << " execution=" << row.at("status")
                  << " layout=" << row.at("layout_status") << " gaps=" << row.at("layout_gaps") << '\n';
    } else if (example.Joined()) {
      AssessJoinRow(row, example, recovered, trials, expected);
      // Different incoming pointers prohibit a fixed entry projection.
      // The loaded value still has one use and the callee has an independently
      // specified member list. Do not award this credit to branchless forms.
      const auto& join = row.at("join_evidence");
      if (example.join == AddressJoin::kDifferent && join.at("kind") == "cross_block") {
        const auto& target = units.at(example.unproven_target);
        const auto leaf = std::ranges::find(catalog.examples, example.unproven_target, &Example::symbol);
        Require(leaf != catalog.examples.end(), "missing dynamic reader");
        const auto members = member_uses::Local(*leaf);
        const local_address::Reload reload{join.at("reload"), join.at("use"), target.index,
                                           join.at("slot_offset"), join.at("entry_offset")};
        const auto evidence = recovered
            ? local_address::Compare(std::get<artifact::Source>(unit->second.result), reload,
                                     0, {members}, std::nullopt)
            : local_address::Evidence{};
        Count(metrics, "join_local_addresses",
              !members.empty() && evidence.site && evidence.shape && evidence.uses &&
              evidence.rendering.declared && evidence.rendering.consumed, 1);
      }
      Aggregate(report["joins"][language][row.at("join_case").get<string>()], row);
    } else if (example.read_pair) {
      AssessReadPairRow(row, *example.read_pair, recovered);
      if (!example.projection)
        Aggregate(report["multiple_calls"][row.at("multiple_call_case").get<string>()], row);
    } else if (example.element_forward) {
      auto gaps = Json::array();
      if (example.projection) {
        const auto* view = example.projection->anchor == example.projection->hop
                               ? "typed_array_origins" : "typed_array_containers";
        if (!recovered) {
          Count(metrics, "projected_member_arguments", 0, 1);
          Count(metrics, view, 0, 1);
        }
        const bool consumed = metrics.at("projected_member_arguments").at("matched") == 1;
        const bool reload = consumed && row.at("assessment").at("element_forward").at("member").at("reload") == true;
        Count(metrics, "projected_member_reloads", level == "-O0" && reload, level == "-O0");
        if (!consumed) gaps.push_back("projected_member_arguments");
        if (metrics.at(view).at("matched") != 1) gaps.push_back(view);
        if (level == "-O0" && !reload) gaps.push_back("projected_member_reloads");
      }
      for (const auto* key : element_forward_requirements) {
        const auto& score = metrics.at(key);
        if (score.at("matched") != 1 || score.at("total") != 1) gaps.push_back(key);
      }
      for (const auto* key : {"element_input_pairs", "element_guest_transfers", "matching_trials"}) {
        const auto& score = metrics.at(key);
        if (score.at("matched") != score.at("total")) gaps.push_back(key);
      }
      if (!gaps.empty())
        std::cerr << language << " " << level << " " << symbol << " execution=" << row.at("status")
                  << " forwarding gaps=" << gaps << '\n';
      row["forwarding_gaps"] = std::move(gaps);
      auto& transfers = report[example.projection ? "projection_transfers" : "element_transfers"];
      Aggregate(transfers[language][row.at("element_transfer").get<string>()], row);
    } else {
      Aggregate(report["schema10"], row);
      if (!example.product_call) Aggregate(report["baseline"], row);
    }
    if (!example.read_pair && !example.element_forward) {
      if (!example.Joined()) Aggregate(report["schema11"], row);
      Aggregate(report["schema14"], row);
    }
    if (example.projection) {
      Aggregate(report["projection_stages"][example.read_pair ? "array" : "forward"], row);
    } else {
      if (!example.element_forward) Aggregate(report["schema18"], row);
      Aggregate(report["schema19"], row);
    }
    // Resolve complete source paths after all immediate edges have been
    // checked, independent of physical function order or refusal.
    const auto* source = present ? std::get_if<artifact::Source>(&unit->second.result) : nullptr;
    ScoreArgumentLayouts(row, example, source, read_targets, paths);
    AssessGuestFields(row, example, source);
    if (row.contains("guest_field_view") || row.contains("expected_subobjects") ||
        row.contains("actual_subobjects") || row.contains("actual_instances") ||
        metrics.at("published_instance_headers").at("total") != 0 ||
        metrics.at("published_instance_declarations").at("total") != 0) {
      for (const auto& [key, score] : metrics.items()) {
        if ((key.find("guest_field") == string::npos && key.find("subobject") == string::npos &&
             key.find("instance") == string::npos) ||
            score.at("matched") == score.at("total")) continue;
        std::cerr << language << " " << level << " " << symbol << " " << key << "=" << score << '\n';
      }
    }
    rows.push_back(std::move(row));
  }
  for (auto& row : rows) {
    ScoreArgumentPaths(row, paths);
    Aggregate(report["overall"], row);
    Aggregate(report["groups"][language][level], row);
    Aggregate(report["categories"][row.at("category").get<string>()], row);
    report["functions"].push_back(std::move(row));
  }
  std::cout << language << " " << level << " " << report["groups"][language][level]["statuses"].dump()
            << std::endl;
}

int Main(int argc, char** argv) {
  Require(argc == 5, "usage: native_quality_test host_cxx include_dir memory_state.inc report.json");
  CheckScoring();
  argument_layouts::CheckScoring();
  CheckProductEvidence();
  CheckJoinEvidence();
  CheckJoinSignatures();
  CheckWritebackEvidence();
  CheckWritebackScores();
  CheckReadTransfers();
  CheckReadArgumentScores();
  CheckProjectionTrials();
  if constexpr (std::endian::native != std::endian::little) return 77;
  Json report;
  for (const auto* tool : {"ccache", "clang", "clang++", "aarch64-linux-gnu-ld",
                           "aarch64-linux-gnu-objcopy", "aarch64-linux-gnu-readelf", "qemu-aarch64"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const Toolchain tools{fs::absolute(argv[1]).string(), fs::absolute(argv[2]), fs::absolute(argv[3])};
  const auto output = fs::absolute(argv[4]);
  cli_fixture::Workspace workspace;
  for (const auto* tool : {"ccache", "clang", "clang++", "aarch64-linux-gnu-ld",
                           "aarch64-linux-gnu-objcopy", "aarch64-linux-gnu-readelf", "qemu-aarch64"})
    report["tools"][tool] = Version(tool);
  for (const auto* compiler : {"clang", "clang++"}) {
    const auto version = report["tools"][compiler].get<string>();
    if (version.find("clang version 21.1.8 ") == string::npos && !version.ends_with("clang version 21.1.8")) {
      std::cerr << "baseline requires Clang 21.1.8, found " << version << '\n';
      return 77;
    }
  }
  report["tools"]["host"] = Version(tools.host);
  report["schema"] = 36;
  report["pointee_calls"]["contract"] = {
      {"verified_pointee_calls", "Linked argument, field operand and independent callee observation."},
      {"isolated_call_fields", "Only the argument's physical definition supplies the callee field base."},
      {"published_isolated_call_fields", "Correct argument projections among all emitted PointeeField views."},
      {"record_pointer_fields", "Physical pointer fields consumed locally or at a linked call."},
      {"published_record_pointer_fields", "Confirmed fields among emitted address members."},
      {"pointer_fields", "Single entry field load used directly for a local access and a call."},
      {"published_pointer_fields", "Verified entry pointer loads among all emitted guest address fields."},
      {"exact_pointee_calls", "Every local and remote use and layout agrees, including rejection cases."},
      {"call_pointee_layouts", "One pointer identity supports disjoint local and callee fields."},
      {"published_call_pointee_layouts", "Published definitions, operand indices, fields and write agree."},
      {"rendered_call_pointees", "Local field and by-value argument use their own materialized views."}};
  report["pointees"]["contract"] = {
      {"verified_pointees", "Independent instruction walk covers all memory bases in the function."},
      {"record_pointer_fields", "Physical pointer fields used directly by a later memory operation."},
      {"nested_pointer_fields", "Intermediate pointer reads preserve their loaded base and destination."},
      {"published_nested_pointer_fields", "Verified intermediate reads among emitted pointer cells."},
      {"published_record_pointer_fields", "Confirmed fields among emitted address members."},
      {"pointer_fields", "Single entry field load used directly as an address."},
      {"published_pointer_fields", "Verified entry pointer loads among all emitted guest address fields."},
      {"local_dereferences", "Physical load, transfer, access interpretation and original index definition."},
      {"pointee_layouts", "Disjoint member intervals and stride per observed pointer definition."},
      {"exact_pointees", "Every observed site and layout matches with no extras or duplicates."},
      {"reloaded_pointee_layouts", "Fixed fields grouped by one intact stack write across distinct reloads."},
      {"published_reloaded_pointee_layouts", "Published store, entry SP offset, definitions and members agree."},
      {"exact_reloaded_pointees", "Exact physical observations and all shared layouts in store order."},
      {"rendered_reloaded_pointees", "Each view consumes its own loaded address and issues its own field requests."},
      {"guest_pointee_returns", "Guest ABI return agrees with independent logical object model."},
      {"guest_pointee_buffers", "All external bytes agree after each pointer slot was verified and restored."},
      {"matching_trials", "Recompiled result and full external buffer agree with QEMU."}};
  report["checked_returns"]["contract"] = {
      {"scope", "Separate replay of linked live-save conflicts. No strict recovery or execution credit."},
      {"strict_unchanged", "Same strict refusal stage, site and reason before and after checked recovery."},
      {"register_masks", "Integer save pairs live at the write, including X30. SP is checked separately."},
      {"checked_entries", "Only bool checked_function_N is wrapped for this root by the host harness."},
      {"matching_trials", "True return, preserved registers, ABI result bits and all 64 guest buffer bytes."},
      {"observations", "Body signatures, layouts and member uses are diagnostic only. Missing evidence is unknown."},
      {"verified_local_reloads", "Linked post-write SP reload, direct BL and independently checked leaf accesses."},
      {"local_address_sites", "Physical load and call byte offsets and direct target index."},
      {"local_pointer_layouts", "Callee slot, anchor, index and all member intervals with their directions."},
      {"published_local_pointer_layouts", "Exact shapes among all local address uses on these reload rows."},
      {"local_callee_uses", "Exact complete use sets on those shapes. Never credited as entry observations."},
      {"named_local_reloads", "Immutable address defined by the actual stack load after the verified write."},
      {"consumed_local_reloads", "The linked reader consumes the actual reload directly or through its verified record address."},
      {"unproven_entry_merges", "Local-only caller observations retained with no invented entry projection."},
      {"saved_byte_changed", "Host only. A changed saved byte must return false with the actual restored register."},
      {"saved_byte_preserved", "Host only. An identical byte at the same saved location must allow return."},
      {"limits", "Guest comparisons use disjoint buffers. Alias probes run on recompiled bodies only, without fault injection."}};
  report["member_uses"]["contract"] = {
      {"scope", "Separate from the 380 original and 100 mutation rows. One bit per member and interpretation."},
      {"member_uses", "Source uses matched at their own anchor, index, field offset, width and direction."},
      {"published_member_uses", "All reported uses including wrong extensions, stale updates and duplicates."},
      {"linked_member_calls", "Direct B or BL to the expected symbol in the linked image."},
      {"verified_member_leaves", "Linked scalar instruction evidence for each single-interval leaf."},
      {"forwarded_member_projections", "Complete caller and callee layouts at all linked argument sites."},
      {"member_update", "Source dependency on the old field value. Independent reads and writes do not qualify."},
      {"no_invented_field_sites", "No local record, extension or update sites for single intervals or forwarded shapes."},
      {"member_buffers", "Guest buffers match independently projected writes or remain unchanged."},
      {"verified_frame_refusals", "Linked SP save, external write and restore with exact refusal reason and site."},
      {"writer_calls", "External writes are separate. Unproven callees earn no layout or execution credit."}};
  report["field_mutations"]["contract"] = {
      {"scope", "Separate from the original 380 rows. Ten field writers per language and optimization."},
      {"uncertain_base_reloads", "A saved pointer used for a field after a potentially aliasing external store."},
      {"preserved_uncertain_bases", "No stale record or field evidence when saved pointer identity is unproven."},
      {"verified_mutations", "Linked scalar accesses, extension widths and data reaching each store."},
      {"field_extensions", "Exact load byte offset, access width, result width and sign in linked order."},
      {"field_updates", "Exact same-field load/store byte offsets with a verified arithmetic dependence."},
      {"non_updates", "Ordinary writes and independent replacements without a published update."},
      {"field_method_sequences", "GuestField calls in linked order, including signed result widths."},
      {"guest_mutation_buffers", "All external bytes independently predicted from each source write."},
      {"matching_trials", "Returned bits and all 64 buffer bytes. No fault injection or atomicity claim."}};
  report["instance_contract"] = {
      {"field_base_arguments", "Separate caller ADD or SUB and signed callee field offset with linked operand, index, width and reload evidence."},
      {"published_field_bases", "Verified address bases among all emitted FieldBase declarations."},
      {"element_field_arguments", "One exact scalar field address per eligible indexed call, checked against the linked ADD, operand source and call."},
      {"published_element_fields", "Verified scalar address arguments among all emitted ElementField declarations."},
      {"scope", "All 380 rows. Address instances replace scalar ADD definitions outside record views."},
      {"instance_sites", "Full-width immediate ADD definitions reaching the linked argument slot."},
      {"instance_headers", "Each translation includes guest_subobject.h once after array and field headers."},
      {"published_instance_headers", "Correctly placed required includes among all instance includes."},
      {"subobject_instances", "Sorted physical byte offsets, global forest indices and reload flags."},
      {"published_subobject_instances", "Exact definitions among all published instances."},
      {"instance_declarations", "One immutable child with the producer ID and relative path of its source window."},
      {"published_instance_declarations", "Exact declarations among all emitted GuestSubobject types."},
      {"instance_origins", "The initializer consumes the correct base or element, including real stack operands."},
      {"instance_mirrors", "The address reaches the argument register before the helper call."},
      {"instance_calls", "The linked helper consumes that same live address."},
      {"instance_reloads", "Unoptimized uses trace back to the actual pointer and index loads."},
      {"instance_memory_order", "Relative order of definitions, calls and memory callbacks in all forest rows."}};
  report["subobject_contract"] = {
      {"scope", "All 380 rows. Source windows and independently linked calls establish the forest."},
      {"subobject_layouts", "Root coordinates, exact member slices and parent indices in source order."},
      {"published_subobjects", "Verified windows among all published nodes, including unexpected rows."},
      {"subobject_parents", "Non-root windows linked to their closest enclosing source window."},
      {"subobject_render_flags", "Expected visibility independent of the emitted declaration."},
      {"subobject_metadata_only", "Call-only nodes without invented local fields or record declarations."},
      {"subobject_declarations", "Nested guest views with relative names and absolute address initializers."},
      {"published_subobject_declarations", "Required views among all emitted child declarations."},
      {"subobject_arguments", "Verified child addresses reaching the linked helper in optimized builds."},
      {"subobject_reloads", "Unoptimized calls retain the reloaded base and any reloaded index."}};
  report["guest_field_contract"] = {
      {"scope", "All 380 rows. Source accesses establish the denominators even for missing translations."},
      {"guest_arrays", "Natural scalar array views with a verified base, index, element width and transfer."},
      {"guest_scalar_fields", "Fixed single intervals with independently verified local reads and writes."},
      {"published_guest_scalar_fields", "Verified standalone guest fields among emitted scalar declarations."},
      {"published_scalar_field_slots", "Verified standalone guest fields among published entry slots."},
      {"published_guest_arrays", "Verified scalar array views among emitted GuestArray declarations."},
      {"published_scalar_array_slots", "Verified scalar array views among published scalar array base slots."},
      {"guest_field_headers", "Each field-bearing translation includes guest_field.h after any array header."},
      {"published_guest_field_headers", "Correctly placed required includes among all guest field includes."},
      {"guest_field_records", "Separate typed fields in byte-offset order with aggregate address initializers."},
      {"published_guest_field_records", "Exact source views among all emitted records."},
      {"guest_field_widths", "Storage width of each named field, independent of expression result width."},
      {"guest_field_origins", "Correct base or selected array element, plus the source byte displacement."},
      {"guest_field_loads", "Actual little-endian field reads with the live state, excluding address references."},
      {"guest_field_stores", "Actual little-endian field writes. The current source catalog only reads fields."},
      {"published_guest_fields", "Correctly typed and initialized fields among all emitted GuestField declarations."},
      {"published_guest_field_methods", "Exact source accesses among all emitted field memory operations."}};
  report["argument_layout_contract"] = {
      {"scope", "The same 380 rows. Expected argument windows come from source coordinates."},
      {"argument_layouts", "Exact call-site projections over all expected arguments, including refusals."},
      {"published_argument_layouts", "Exact projections out of all records including duplicates and unexpected sites."},
      {"argument_layout_sites", "One non-reference argument at the linked byte offset, target and ABI slot."},
      {"argument_layout_anchors", "Callee anchor independent of the local argument displacement."},
      {"parameter_parents", "Concrete parent anchor, index and members selected by the caller base."},
      {"element_parents", "Element parent anchor, stride and members, excluding fixed prefix fields."},
      {"parameter_children", "Concrete child at the callee slot with its own anchor and observed members."},
      {"element_children", "Element child at the callee slot with its own anchor, stride and observed members."},
      {"projected_members", "Fields in exact slices between the first and last observed fields inclusive."},
      {"observed_members", "Fields independently observed in the child layout."},
      {"context_members", "Intermediate parent fields with no added observation or access direction."},
      {"parameter_paths", "Complete multi-hop paths from a concrete position to each reachable leaf."},
      {"element_paths", "Complete multi-hop type paths, without inferring a unique element instance."}};
  report["projection_contract"] = {
      {"schema19", "Original 350 rows including identity forwarding."},
      {"projection_stages", "Ten array rows and twenty wrapper rows. Each passes two independent indices."},
      {"element_layouts", "Exact cumulative byte anchor, stride and relative members. No observed prefix fields."},
      {"projected_member_arguments", "The local byte displacement names the actual first argument at the linked call."},
      {"projected_member_reloads", "Unoptimized member arguments consume the saved pointer reload."},
      {"projection_buffers", "The entire 64-byte input including header and trailing sentinels stays unchanged."},
      {"element_guest_transfers", "Pair the two-element payload at caller and callee anchors and check both records."}};
  report["element_forward_contract"] = {
      {"schema18", "Original 330 rows, excluding the two forwarding wrappers."},
      {"verified_element_transfers", "Unique linked B or BL to the immediate target. A continuation requires BL."},
      {"element_call_rendering", "The body invokes exactly the linked stateful helper."},
      {"address_arguments", "Identity base at the linked site with no displacement or dynamic term."},
      {"forwarded_indexed_roles", "Only the forwarded base inherits an indexed read role."},
      {"forwarded_index_inputs", "Both u32 indices retain their independent entry roles."},
      {"forwarded_element_structure", "Exact element-relative member slices and parents, without local instances."},
      {"callee_element_layouts", "Immediate callee shape checked against the source member list."},
      {"no_invented_positions", "No invented element, address step or local access in a forwarding view."},
      {"typed_array_containers", "The linked call receives the enclosing record with the correct residual array offset."},
      {"typed_array_origins", "A proven stride and local byte offset supply the array base at the linked call."},
      {"element_input_pairs", "Both equal and both unequal index combinations, each twice."},
      {"element_guest_transfers", "Guest return and unmodified bytes checked against a separate callee run."}};
  report["writeback_contract"] = {
      {"writeback_shapes", "Linked non-SP writeback loads classified as verified, no_writeback or unverified."},
      {"writeback_classified", "Combined 64-bit field and member calls with no unknown machine shapes."},
      {"writeback_arguments", "Loaded base advances after the load and feeds the linked helper by value."},
      {"writeback_additions", "The immutable loaded value and helper result feed the returned full-width sum."}};
  report["multiple_call_contract"] = {
      {"schema14", "Previous 300 rows with their original signature and execution criteria."},
      {"multiple_calls", "Ten rows each for fields, array and conflict. Eight guest comparisons per row."},
      {"verified_read_calls", "Unique linked BL to each expected target, independent of recovery."},
      {"rendered_read_calls", "One invocation per linked target in the caller body, excluding declarations."},
      {"read_member_arguments", "Optimized calls consuming the correct named member of a proven base or element."},
      {"shared_element_arguments", "Both optimized member arguments use the same immutable element definition."},
      {"independent_element_pairs", "Conflicting indices feed distinct elements, including ordinary arithmetic."},
      {"element_layouts", "Exact per-element member union for calls using independent indices."},
      {"published_element_layouts", "Precision across all functions, including unexpected and duplicate shapes."},
      {"local_element_views", "Unoptimized pairs retaining local address arrays at reload sites."},
      {"shared_entry_views", "Optimized pairs consuming distinct elements of one immutable entry array."},
      {"independent_array_arguments", "Linked calls consuming a subscript of the right base, index and stride."},
      {"independent_member_arguments", "Linked calls consuming a named member at the required element offset."},
      {"independent_array_pairs", "Both operands use distinct local elements and named members, including reloads at -O0."},
      {"read_argument_reloads", "Unoptimized calls whose actual argument consumes fresh stack reads of the saved base and any index."},
      {"single_call_block", "Both calls in a straight-line body ending in RET."},
      {"address_arguments", "Read-only arguments matched by byte site, slot, origin, offset and full index."},
      {"multiple_call_layouts", "Exact entry-relative union and both steps, without local memory accesses."},
      {"multiple_call_conflicts", "Both index arguments retained, no unique layout or step."}};
  report["signature_contract"] = {
      {"abi_signature", "All source contracts including unused parameters. Original 300 scored separately in schema14."},
      {"machine_abi_signature", "Same denominator. Only verified selector elimination changes required inputs. "
                                "Other rows retain their source contract. Unverified evidence fails."},
      {"verified_selector_eliminations", "Straight-line joined field sums or indexed tails, with no read of "
                                         "the redundant selector and all remaining operands verified."},
      {"verified_dynamic_tails", "Direct tails passing a base selected by a loaded field bit. "
                                 "No unique static argument or forwarded layout is justified."},
      {"signature_statuses", "Matched, selector eliminated, missing interface, mismatch or unverified."}};
  report["address_join_contract"] = {
      {"schema11", "Previous 270 rows with their original acceptance criteria."},
      {"join_execution", "All eight executions match for each of the 30 additional callers."},
      {"join_trial_pairs", "Only the selector changes. Guest returns agree for equal origins and differ otherwise."},
      {"join_layouts", "Exact local fields or a linked address step with the correct indexed subobject."},
      {"join_named_arguments", "Legacy straight-line expression check, retained across all forwarding cases."},
      {"join_argument_bindings", "Each call uses a verified local address or a verified joined reload, per linked shape."},
      {"join_address_stores", "Each verified forwarding diamond computes and stores two named addresses."},
      {"join_address_reloads", "One immutable named full-width reload of the same physical slot after both arms."},
      {"join_address_arguments", "The linked value parameter consumes that reload or a full-width named copy."},
      {"join_call_rendering", "Rendered effect calls agree with the published call count."},
      {"join_conflict_rejected", "No unique argument, forwarded layout or step for a memory-selected pointer."},
      {"join_local_addresses", "A verified divergent frame join supplies a local reader operand and child layout."},
      {"cross_block_proofs", "Correct decisions on verified two-store joins only."},
      {"join_shapes", "Linked forward diamond with shared reload, branchless prefix, or unknown."}};
  report["combined_layout_contract"] = {
      {"schema10", "Previous 240 rows, including the original 200-row baseline."},
      {"categories.combined_layout", "30 additional rows. Execution status and layout status are independent."},
      {"combined_layouts", "Exact member union at the entry or element origin, including both flags."},
      {"published_combined_layouts", "Correct unions among all layouts marked combined."},
      {"combined_local_fields", "Local field coordinates and access counts exclude downstream sites."},
      {"combined_field_views", "One record containing only the local field at its actual offset."},
      {"combined_field_loads", "The field address feeds the local load before the call."},
      {"combined_array_views", "One shared array declaration for indexed access, none otherwise."},
      {"combined_call_rendering", "Rendered effect calls agree with the published call count."},
      {"combined_execution", "All eight trials match for each requested caller, including missing symbols as failures."},
      {"combined_complete", "All layout, field and call evidence present, independent of execution."}};
  report["address_step_contract"] = {
      {"address_steps", "Direct linked call site, argument slot, target and matching layouts at both ends."},
      {"published_address_steps", "Exact single hops out of all published address steps."},
      {"address_call_arguments", "Actual read or effect helper calls consuming the expected address."},
      {"member_definitions", "Immutable address definitions adding this hop's positive byte displacement."},
      {"member_arguments", "Member definitions passed to the linked helper."},
      {"element_definitions", "Immutable array addresses with the expected base, stride and word index."},
      {"element_arguments", "Element definitions reaching the helper directly or through a member."},
      {"address_passthrough", "Base and index forwarded separately without local element or member formation."}};
  report["high_product_result_contract"] = {
      {"high_product_results", "Local recall per source function returning the high half of a 64-by-64 product."},
      {"published_high_product_results", "Exact source slot pair in nondecreasing order and product signedness "
                                         "out of all local publications."},
      {"forwarded_high_product_results", "Recall for callers returning the complete product unchanged."},
      {"published_forwarded_high_product_results", "Exact pair and sign out of all caller publications, "
                                                   "including callers that change the return value."}};
  report["integer_use_contract"] = {
      {"signed_word_extension_offsets", "Linked byte offsets of signed widening in entry slot order, "
                                        "including independently tracked word reloads."},
      {"integer_uses", "Recall against source arithmetic interpretations, independent of declarations."},
      {"published_integer_uses", "Unique publications matching source arithmetic interpretations."},
      {"direct_integer_uses", "Source recall when the first instruction multiplies X0 and X1 into X0."},
      {"machine_verified_operands", "Independently traced high-product inputs out of all requested inputs."},
      {"machine_integer_uses", "Recall against verified linked instruction operands."},
      {"machine_published_integer_uses", "Unique, machine-confirmed uses out of all publications."}};
  report["forwarding_contract"] = {
      {"verified_ordinary_product_calls", "Verified BL, target, argument mapping and high multiply."},
      {"verified_tail_product_calls", "Verified B, target, argument mapping and high multiply."},
      {"forwarded_verified_operands", "Caller inputs independently traced through the linked transfer."},
      {"forwarded_integer_uses", "Recall against source interpretations in the called function."},
      {"published_forwarded_integer_uses", "Unique forwarded uses matching the source interpretation."},
      {"forwarded_product_inputs", "Proven callee product factors matching source operand roles."},
      {"published_forwarded_product_inputs", "Correct roles among published callee product factors."},
      {"machine_forwarded_integer_uses", "Recall against linked operand uses mapped to caller slots."},
      {"machine_published_forwarded_integer_uses", "Unique verified uses out of all forwarded publications."},
      {"forwarded_source_agreement", "Calls matching the independent source and machine intersection."}};
  report["abi"] = "AAPCS64";
  report["unassessable"] = {
    {"source_local_identity", "No value-to-declaration mapping after optimization. Counts only."},
    {"signedness", "Storage width does not identify the source type."},
    {"pointer_type", "Address uses do not prove a source pointer declaration."},
    {"nested_type", "Offset ranges alone cannot distinguish flat and nested layouts."}};
  report["trial_contract"] = "Eight deterministic inputs. Compare returned bits and all 64 external bytes.";
  try {
    CheckMutationEvidence();
    CheckMemberEvidence();
    relocation::Check();
    pointee_evidence::Check();
    pointee_calls::Check();
    for (bool cpp : {false, true}) {
      const auto catalog = Examples(cpp);
      report["preamble"][cpp ? "c++20" : "c17"] = catalog.preamble;
      for (const auto* opt : {"-O0", "-O1", "-O2", "-O3", "-Os"})
        RunLevel(tools, catalog, cpp, opt, report);
    }
  } catch (const std::exception& error) {
    report["failure"] = error.what();
    Write(output, report.dump(2) + "\n");
    throw;
  }
  Write(output, report.dump(2) + "\n");
  const auto& pointees = report.at("pointees");
  const auto& pointee_calls = report.at("pointee_calls");
  Require(pointee_calls.at("rows") == 50 && pointee_calls.at("statuses").value("matched", 0) == 50,
          "incomplete cross-function pointer corpus");
  for (const auto& [key, total] : std::initializer_list<std::pair<const char*, unsigned>>{
           {"guest_pointee_returns", 400}, {"guest_pointee_buffers", 400}, {"matching_trials", 400},
           {"recompiled", 50}, {"executed", 50}, {"abi_signature", 50}, {"machine_abi_signature", 50},
           {"verified_pointee_calls", 40}, {"exact_pointee_calls", 40}, {"call_pointee_layouts", 20},
           {"published_call_pointee_layouts", 20}, {"rendered_call_pointees", 20},
           {"pointer_fields", 24}, {"published_pointer_fields", 24},
           {"record_pointer_fields", 16}, {"published_record_pointer_fields", 16},
           {"isolated_call_fields", 10}, {"published_isolated_call_fields", 10}}) {
    const auto& score = pointee_calls.at("metrics").at(key);
    Require(score.at("matched") == total && score.at("total") == total,
            string("incomplete cross-function evidence for ") + key + ": " + score.dump());
  }
  std::cout << "pointees " << pointees.at("statuses") << '\n';
  Require(pointees.at("rows") == 60 && pointees.at("statuses").value("matched", 0) == 60,
          "incomplete pointer corpus");
  auto require_pointees = [&](const char* key, unsigned count) {
    const auto& score = pointees.at("metrics").at(key);
    Require(score.at("matched") == count && score.at("total") == count,
            string("incomplete pointee evidence for ") + key + ": " + score.dump());
  };
  for (const auto* key : {"guest_pointee_returns", "guest_pointee_buffers", "matching_trials"})
    require_pointees(key, 480);
  for (const auto* key : {"abi_signature", "machine_abi_signature", "recompiled", "executed",
                          "verified_pointees", "exact_pointees", "exact_reloaded_pointees"})
    require_pointees(key, 60);
  for (const auto* key : {"local_dereferences", "published_local_dereferences"})
    require_pointees(key, 160);
  for (const auto* key : {"pointer_fields", "published_pointer_fields"})
    require_pointees(key, 40);
  for (const auto* key : {"pointee_layouts", "published_pointee_layouts"})
    require_pointees(key, 50);
  for (const auto* key : {"record_pointer_fields", "published_record_pointer_fields"})
    require_pointees(key, 16);
  for (const auto* key : {"nested_pointer_fields", "published_nested_pointer_fields"})
    require_pointees(key, 8);
  for (const auto* key : {"reloaded_pointee_layouts", "published_reloaded_pointee_layouts",
                          "rendered_reloaded_pointees"})
    require_pointees(key, 8);
  const auto& syntax = pointees.at("lexical").at("body");
  Require(syntax.at("goto") == 0 && syntax.at("array_subscripts") == 18 &&
              syntax.at("field_references") == 134 && syntax.at("address_views") == 78 &&
              syntax.at("local_declarations") == 358 && syntax.at("state_register_reads") == 0 &&
              syntax.at("state_register_writes") == 294,
          "unexpected pointer view syntax " + syntax.dump());
  const auto& mutations_group = report.at("field_mutations");
  std::cout << "field_mutations " << mutations_group.at("statuses") << '\n';
  Require(mutations_group.at("rows") == 100 && mutations_group.at("statuses").value("matched", 0) == 100,
          "incomplete field mutation execution");
  const auto& all_writers = mutations_group.at("metrics");
  for (const auto* key : {"guest_mutation_buffers", "matching_trials"})
    Require(all_writers.at(key).at("matched") == 800 && all_writers.at(key).at("total") == 800,
            string("incomplete field mutation trials for ") + key);
  Require(all_writers.at("verified_mutations").at("matched") == 100 &&
              all_writers.at("preserved_uncertain_bases").at("matched") == 10 &&
              mutations_group.at("reloaded_after_store").at("rows") == 10 &&
              mutations_group.at("stable_base").at("rows") == 90,
          "incomplete field mutation or alias evidence");
  for (const auto* key : {"guest_scalar_fields", "published_guest_scalar_fields", "published_scalar_field_slots"}) {
    const auto& score = mutations_group.at("reloaded_after_store").at("metrics").at(key);
    Require(score.at("matched") == 8 && score.at("total") == 8, string(key) + score.dump());
  }
  auto require_mutation = [&](const char* key, unsigned expected) {
    const auto& score = mutations_group.at("stable_base").at("metrics").at(key);
    Require(score.at("matched") == expected && score.at("total") == expected,
            string("incomplete field mutation evidence for ") + key + ": " + score.dump());
  };
  for (const auto* key : {"verified_mutations", "mutation_sites", "field_method_sequences",
                          "guest_field_records", "published_guest_field_records", "guest_field_headers",
                          "published_guest_field_headers", "guest_field_stores", "parameter_layouts"})
    require_mutation(key, 90);
  for (const auto* key : {"guest_field_widths", "guest_field_origins", "published_guest_fields",
                          "address_directions", "field_offsets"})
    require_mutation(key, 180);
  for (const auto* key : {"field_accesses", "published_field_accesses", "published_guest_field_methods"})
    require_mutation(key, 252);
  require_mutation("guest_field_loads", 162);
  for (const auto* key : {"field_extensions", "published_field_extensions"}) require_mutation(key, 90);
  for (const auto* key : {"signed_extensions", "signed_field_methods", "non_updates"})
    require_mutation(key, 36);
  for (const auto* key : {"field_updates", "published_field_updates", "zero_extensions"})
    require_mutation(key, 54);
  require_mutation("independent_replacements", 18);
  require_mutation("member_layouts", 90);
  require_mutation("published_member_layouts", 90);
  require_mutation("member_uses", 144);
  require_mutation("published_member_uses", 144);
  require_mutation("member_update", 54);
  require_mutation("member_sign_to_32", 18);
  require_mutation("member_sign_to_64", 18);
  require_mutation("member_zero_to_32", 54);
  require_mutation("member_zero_to_64", 0);
  require_mutation("independent_read_write", 18);
  RequireMemberEvidence(report.at("member_uses"));
  RequireCheckedEvidence(report.at("checked_returns"));
  // Independently count local read/write pairs. The checked rows cover
  // live save slots and cannot contribute to the strict numerator.
  for (const auto* key : {"guest_scalar_fields", "published_guest_scalar_fields",
                          "published_scalar_field_slots"}) {
    const auto& strict = report.at("member_uses").at("metrics").at(key);
    const auto& checked = report.at("checked_returns").at("metrics").at(key);
    const auto needed = std::string_view(key) == "guest_scalar_fields" ? 30 : 18;
    Require(strict.at("matched") == 18 && strict.at("total") == needed &&
                checked.at("matched") == 12 && checked.at("total") == 12,
            string(key) + " strict " + strict.dump() + " checked " + checked.dump());
  }
  const auto& original = report.at("schema14");
  std::cout << report.at("overall").dump() << '\n';
  const auto& total = report.at("baseline");
  Require(total.at("rows") == 200 && total.at("statuses").value("matched", 0) == 200 &&
          total.at("metrics").at("matching_trials").at("matched") == 1600 &&
          total.at("metrics").at("high_product_results").at("total") == 20 &&
          total.at("metrics").at("published_high_product_results").at("total") == 20 &&
          total.at("metrics").at("integer_uses").at("total") == 60 &&
          total.at("metrics").at("published_integer_uses").at("total") == 60 &&
          total.at("metrics").at("machine_verified_operands").at("matched") == 40 &&
          total.at("metrics").at("machine_verified_operands").at("total") == 40 &&
          total.at("metrics").at("machine_integer_uses").at("total") == 60 &&
          total.at("metrics").at("machine_published_integer_uses").at("total") == 60 &&
          total.at("metrics").at("address_arguments").at("total") == 60 &&
          total.at("metrics").at("parameter_layouts").at("total") == 60 &&
          total.at("metrics").at("stateful_calls").at("total") == 30,
          "incomplete corpus or behavior differs, inspect the quality report");
  const auto& previous = report.at("schema10");
  const auto& addresses = previous.at("metrics");
  Require(addresses.at("address_steps").at("total") == 60 &&
          addresses.at("published_address_steps").at("total") == 60 &&
          addresses.at("address_call_arguments").at("total") == 60 &&
          addresses.at("member_definitions").at("total") == 40 &&
          addresses.at("member_arguments").at("total") == 40 &&
          addresses.at("element_definitions").at("total") == 30 &&
          addresses.at("element_arguments").at("total") == 30 &&
          addresses.at("address_passthrough").at("total") == 10,
          "incomplete address expression coverage, inspect the quality report");
  const auto& calls = report.at("categories").at("product_call");
  const auto& metrics = calls.at("metrics");
  Require(previous.at("rows") == 240 && calls.at("rows") == 40 &&
          calls.at("statuses").value("matched", 0) == 40 &&
          metrics.at("matching_trials").at("matched") == 320 &&
          metrics.at("verified_ordinary_product_calls").at("matched") == 30 &&
          metrics.at("verified_tail_product_calls").at("matched") == 10 &&
          metrics.at("forwarded_verified_operands").at("matched") == 70 &&
          metrics.at("forwarded_source_agreement").at("matched") == 40 &&
          metrics.at("forwarded_integer_uses").at("total") == 70 &&
          metrics.at("forwarded_product_inputs").at("total") == 70 &&
          metrics.at("published_forwarded_product_inputs").at("total") == 70 &&
          metrics.at("published_forwarded_integer_uses").at("total") == 70 &&
          metrics.at("machine_forwarded_integer_uses").at("total") == 70 &&
          metrics.at("machine_published_forwarded_integer_uses").at("total") == 70 &&
          metrics.at("forwarded_high_product_results").at("total") == 20 &&
          metrics.at("published_forwarded_high_product_results").at("total") == 20,
          "incomplete product forwarding or behavior differs, inspect the quality report");
  const auto& combined = report.at("categories").at("combined_layout");
  Require(report.at("schema11").at("rows") == 270 && combined.at("rows") == 30 &&
          combined.at("statuses").value("matched", 0) == 30 &&
          combined.at("metrics").at("combined_execution").at("matched") == 30 &&
          combined.at("metrics").at("matching_trials").at("matched") == 240,
          "combined layout execution incomplete or different, inspect per-function status");
  auto require_score = [&](const char* key, unsigned expected) {
    const auto& score = combined.at("metrics").at(key);
    Require(score.at("matched") == expected && score.at("total") == expected,
            string("incomplete combined layout evidence for ") + key + ", inspect layout_gaps");
  };
  for (const auto* key : combined_requirements) require_score(key, 30);
  for (const auto* key : {"published_address_steps", "published_combined_layouts", "combined_complete"})
    require_score(key, 30);
  for (const auto* key : {"member_definitions", "member_arguments"}) require_score(key, 20);
  require_score("writeback_classified", 20);
  for (const auto* language : {"c17", "c++20"}) {
    for (const auto* kind : {"direct", "indexed"}) {
      const auto& group = report.at("writebacks").at(language).at(kind);
      const auto proven = group.at("writeback_shapes").value("verified", 0u);
      Require(group.at("rows") == 5 && proven > 0,
              string("missing writeback coverage for ") + language + " " + kind);
      for (const auto* key : {"writeback_arguments", "writeback_additions"}) {
        const auto& score = group.at("metrics").at(key);
        Require(score.at("total") == proven && score.at("matched") == proven,
                string("incomplete ") + key + " for " + language + " " + kind + ": " + score.dump());
      }
    }
  }
  for (const auto* key : {"indexed_accesses", "element_definitions", "element_arguments",
                          "address_passthrough", "stateful_calls"})
    require_score(key, 10);
  const auto& joins = report.at("categories").at("address_join");
  Require(original.at("rows") == 300 && joins.at("rows") == 30 &&
          joins.at("statuses").value("matched", 0) == 30, "incomplete address join execution");
  auto require_joins = [&](const char* key, unsigned expected) {
    const auto& score = joins.at("metrics").at(key);
    Require(score.at("matched") == expected && score.at("total") == expected,
            string("incomplete address join evidence for ") + key);
  };
  require_joins("join_execution", 30);
  require_joins("join_call_rendering", 30);
  require_joins("matching_trials", 240);
  require_joins("join_trial_pairs", 120);
  require_joins("join_layouts", 20);
  require_joins("join_conflict_rejected", 10);
  require_joins("address_steps", 10);
  require_joins("published_address_steps", 10);
  require_joins("join_argument_bindings", 10);
  const auto& signatures = original.at("metrics");
  const auto& machine = signatures.at("machine_abi_signature");
  const auto& declared = signatures.at("abi_signature");
  Require(machine.at("total") == 300 && machine.at("matched") == 300 && declared.at("total") == 300 &&
          declared.at("matched").get<unsigned>() +
              signatures.at("verified_selector_eliminations").at("matched").get<unsigned>() == 300,
          "signature gaps remain, inspect signature_evidence and per-input machine_status");
  // No assumption about which optimization preserved the branch. Every
  // source and language must still exercise the physical reload at least once.
  for (const auto* language : {"c17", "c++20"}) {
    for (const auto* kind : {"local", "forwarded", "different"}) {
      const auto& group = report.at("joins").at(language).at(kind);
      const auto& shapes = group.at("join_shapes");
      const auto& proofs = group.at("metrics").at("cross_block_proofs");
      const auto blocks = shapes.value("cross_block", 0);
      Require(group.at("rows") == 5 && blocks > 0 && blocks + shapes.value("branchless", 0) == 5 &&
              proofs.at("total") == blocks && proofs.at("matched") == blocks,
              string(language) + " " + kind + " missing verified cross-block evidence: " + shapes.dump());
      const auto straight = shapes.value("branchless", 0);
      const auto evidence_key = std::string_view(kind) == "different" ? "verified_dynamic_tails"
                                                                     : "verified_selector_eliminations";
      Require(straight > 0 && group.at("metrics").at(evidence_key).at("total") == straight &&
              group.at("metrics").at(evidence_key).at("matched") == straight,
              string(language) + " " + kind + " missing linked signature evidence");
      if (std::string_view(kind) == "different") {
        const auto& locals = group.at("metrics").at("join_local_addresses");
        Require(locals.at("matched") == blocks && locals.at("total") == blocks,
                string(language) + " lost local reader evidence for divergent frame joins");
      }
      if (std::string_view(kind) == "forwarded") {
        for (const auto* key : {"join_address_stores", "join_address_reloads", "join_address_arguments"}) {
          const auto& score = group.at("metrics").at(key);
          const auto expected = std::string_view(key) == "join_address_stores" ? 2 * blocks : blocks;
          Require(score.at("matched") == expected && score.at("total") == expected,
                  string(language) + " missing " + key + ", inspect joined_address");
        }
      }
    }
  }
  const auto& multiple = report.at("categories").at("multiple_calls");
  Require(report.at("schema18").at("rows") == 330 && multiple.at("rows") == 30 &&
          multiple.at("statuses").value("matched", 0) == 30,
          "incomplete multiple call execution, inspect per-function diagnostics");
  for (const auto* kind : {"fields", "array", "conflict"})
    Require(report.at("multiple_calls").at(kind).at("rows") == 10,
            string("missing multiple call rows for ") + kind);
  auto require_multiple = [&](const char* key, unsigned expected) {
    const auto& score = multiple.at("metrics").at(key);
    Require(score.at("matched") == expected && score.at("total") == expected,
            string("incomplete multiple call evidence for ") + key + ": " + score.dump());
  };
  require_multiple("matching_trials", 240);
  for (const auto* key : {"multiple_call_execution", "single_call_block", "no_local_accesses",
                          "multiple_call_rendering", "abi_signature"})
    require_multiple(key, 30);
  for (const auto* key : {"verified_read_calls", "rendered_read_calls", "address_arguments",
                          "published_address_arguments", "callee_layouts"})
    require_multiple(key, 60);
  require_multiple("parameter_layouts", 20);
  require_multiple("multiple_call_layouts", 20);
  require_multiple("multiple_call_conflicts", 10);
  require_multiple("address_steps", 40);
  require_multiple("published_address_steps", 40);
  require_multiple("read_member_arguments", 24);
  require_multiple("shared_element_arguments", 16);
  require_multiple("independent_element_pairs", 8);
  require_multiple("read_argument_reloads", 12);
  require_multiple("element_layouts", 10);
  require_multiple("local_element_views", 2);
  require_multiple("shared_entry_views", 8);
  require_multiple("independent_array_arguments", 20);
  require_multiple("independent_member_arguments", 20);
  require_multiple("independent_array_pairs", 10);
  const auto& published_elements = report.at("schema18").at("metrics").at("published_element_layouts");
  Require(published_elements.at("matched") == 10 && published_elements.at("total") == 10,
          "missing or unexpected element layouts: " + published_elements.dump());
  const auto& wrappers = report.at("categories").at("element_forward");
  Require(report.at("schema19").at("rows") == 350 && wrappers.at("rows") == 20 &&
          wrappers.at("statuses").value("matched", 0) == 20,
          "incomplete element forwarding execution, inspect forwarding_gaps");
  for (const auto* language : {"c17", "c++20"}) {
    const auto& transfers = report.at("element_transfers").at(language);
    Require(transfers.contains("tail") && transfers.contains("ordinary") && !transfers.contains("unknown"),
            string(language) + " needs both B and BL element forwarding evidence");
  }
  auto require_forward = [&](const char* key, unsigned expected) {
    const auto& score = wrappers.at("metrics").at(key);
    Require(score.at("matched") == expected && score.at("total") == expected,
            string("incomplete element forwarding for ") + key + ": " + score.dump());
  };
  require_forward("element_input_pairs", 80);
  require_forward("element_guest_transfers", 160);
  require_forward("matching_trials", 160);
  for (const auto* key : element_forward_requirements) require_forward(key, 20);
  const auto& projections = report.at("categories").at("element_projection");
  const auto& array = report.at("projection_stages").at("array");
  const auto& projected = report.at("projection_stages").at("forward");
  Require(report.at("overall").at("rows") == 380 && projections.at("rows") == 30 &&
          projections.at("statuses").value("matched", 0) == 30 && array.at("rows") == 10 &&
          projected.at("rows") == 20, "incomplete array projection execution");
  for (const auto* language : {"c17", "c++20"}) {
    const auto& transfers = report.at("projection_transfers").at(language);
    Require(transfers.contains("tail") && transfers.contains("ordinary") && !transfers.contains("unknown"),
            string(language) + " needs both B and BL array projection evidence");
  }
  auto require_projection = [](const Json& group, const char* key, unsigned expected) {
    const auto& score = group.at("metrics").at(key);
    Require(score.at("matched") == expected && score.at("total") == expected,
            string("incomplete array projection for ") + key + ": " + score.dump());
  };
  require_projection(projections, "matching_trials", 240);
  require_projection(projections, "projection_buffers", 240);
  require_projection(projections, "element_input_pairs", 120);
  for (const auto* key : {"element_layouts", "published_element_layouts", "abi_signature", "machine_abi_signature"})
    require_projection(projections, key, 30);
  for (const auto* key : {"single_call_block", "multiple_call_rendering", "multiple_call_conflicts",
                          "no_local_accesses", "independent_array_pairs",
                          "independent_member_arguments"})
    require_projection(array, key, 10);
  for (const auto* key : {"verified_read_calls", "rendered_read_calls", "address_arguments",
                          "published_address_arguments", "callee_layouts", "independent_array_arguments"})
    require_projection(array, key, 20);
  require_projection(array, "read_argument_reloads", 4);
  require_projection(array, "local_element_views", 2);
  require_projection(array, "shared_entry_views", 8);
  for (const auto* key : element_forward_requirements) require_projection(projected, key, 20);
  require_projection(projected, "projected_member_arguments", 20);
  require_projection(projected, "typed_array_origins", 10);
  require_projection(projected, "typed_array_containers", 10);
  require_projection(projected, "projected_member_reloads", 4);
  require_projection(projected, "element_guest_transfers", 160);
  const auto& layouts = report.at("overall").at("metrics");
  auto require_layout = [&](const char* key, unsigned expected) {
    const auto& score = layouts.at(key);
    Require(score.at("matched") == expected && score.at("total") == expected,
            string("incomplete layout evidence for ") + key + ": " + score.dump());
  };
  for (const auto* key : {"guest_scalar_fields", "published_guest_scalar_fields", "published_scalar_field_slots"})
    require_layout(key, 10);
  for (const auto* key : {"argument_layouts", "published_argument_layouts", "argument_layout_sites",
                          "argument_layout_anchors"})
    require_layout(key, 220);
  require_layout("parameter_parents", 140);
  require_layout("element_parents", 80);
  require_layout("parameter_children", 180);
  require_layout("element_children", 40);
  require_layout("projected_members", 560);
  require_layout("observed_members", 490);
  require_layout("context_members", 70);
  require_layout("parameter_paths", 50);
  require_layout("element_paths", 80);
  require_layout("guest_arrays", 10);
  require_layout("published_guest_arrays", 10);
  require_layout("published_scalar_array_slots", 10);
  for (const auto* key : {"guest_field_headers", "published_guest_field_headers",
                          "guest_field_records", "published_guest_field_records"})
    require_layout(key, 70);
  for (const auto* key : {"guest_field_widths", "guest_field_origins", "published_guest_fields",
                          "guest_field_loads", "published_guest_field_methods"})
    require_layout(key, 120);
  require_layout("guest_field_stores", 0);
  for (const auto* key : {"subobject_layouts", "published_subobjects", "subobject_render_flags"})
    require_layout(key, 110);
  require_layout("subobject_parents", 20);
  require_layout("subobject_metadata_only", 90);
  for (const auto* key : {"subobject_declarations", "published_subobject_declarations", "subobject_arguments"})
    require_layout(key, 16);
  require_layout("subobject_reloads", 4);
  for (const auto* key : {"instance_sites", "subobject_instances", "published_subobject_instances",
                          "instance_declarations", "published_instance_declarations", "instance_origins",
                          "instance_mirrors", "instance_calls"})
    require_layout(key, 92);
  for (const auto* key : {"instance_headers", "published_instance_headers"})
    require_layout(key, 72);
  require_layout("instance_memory_order", 90);
  require_layout("instance_reloads", 20);
  require_layout("element_field_arguments", 20);
  require_layout("published_element_fields", 20);
  for (const auto& row : report.at("functions")) {
    const bool forwarded = row.contains("product_call");
    const bool joined = row.contains("join_case");
    if (!joined && row.at("assessment").contains("expected_address_step")) {
      for (const auto* key : {"address_call_arguments", "member_definitions", "member_arguments",
                              "element_definitions", "element_arguments", "address_passthrough"}) {
        const auto& score = row.at("metrics").at(key);
        Require(score.at("matched") == score.at("total"),
                row.at("symbol").get<string>() + " lost " + key + " at " +
                row.at("optimization").get<string>() + ": " + row.at("assessment").at("address_expression").dump());
      }
    }
    if (row.at("metrics").contains("direct_integer_uses")) {
      const auto& uses = row.at("metrics").at("direct_integer_uses");
      Require(uses.at("matched") == uses.at("total"),
              row.at("symbol").get<string>() + " lost integer use evidence");
    }
    for (const auto* key : {"abi_signature", "field_accesses", "indexed_accesses", "address_directions",
                            "address_arguments", "parameter_layouts", "address_steps", "published_address_steps",
                            "published_combined_layouts", "published_element_layouts", "stateful_calls",
                            "published_stateful_calls",
                            forwarded ? "forwarded_high_product_results" : "high_product_results",
                            forwarded ? "published_forwarded_high_product_results" : "published_high_product_results",
                            "machine_forwarded_integer_uses", "machine_published_forwarded_integer_uses",
                            "forwarded_product_inputs", "published_forwarded_product_inputs",
                            "machine_integer_uses", "machine_published_integer_uses"}) {
      if (std::string_view(key) == "abi_signature" &&
          row.at("signature_status") == "selector_eliminated")
        continue;
      const auto& score = row.at("metrics").at(key);
      Require(score.at("matched") == score.at("total"),
              row.at("symbol").get<string>() + " lost " + key + " at " +
              row.at("optimization").get<string>());
    }
  }
  return 0;
}
}  // namespace
}  // namespace quality

int main(int argc, char** argv) try {
  return quality::Main(argc, argv);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

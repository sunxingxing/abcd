// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "pointee_evidence.h"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <variant>

namespace quality::pointee_calls {
namespace artifact = abcd::artifact;
using pointee_evidence::Describe;

// The driver resolves the unique direct edge against linked addresses.
// Independently check the physical arguments at that PC and the leaf's
// access through X0. This probe family passes the local field in W1.
struct Pointer {
  std::size_t definition = 0;
  std::optional<std::size_t> store{};
};

struct Evidence {
  std::vector<std::size_t> entry_reads;
  Pointer local, argument;
  artifact::LocalDereference site{};
  artifact::AddressMember remote{};
  const char* failure = nullptr;
  std::size_t stopped = 0;
};

inline bool Inspect(Evidence& evidence, std::string_view code, std::optional<std::size_t> call) {
  enum class Kind { kUnknown, kEntry, kPointer, kField };
  struct Value {
    Kind kind = Kind::kUnknown;
    Pointer pointer{};
  };
  struct Slot {
    std::int64_t end;
    std::size_t store;
    Value value;
  };
  std::array<Value, 32> regs{};
  regs[0].kind = Kind::kEntry;
  std::map<std::int64_t, Slot> slots;
  std::optional<std::int64_t> frame;
  std::int64_t sp = 0;
  bool field = false, transferred = false;
  auto fail = [&](const char* reason) {
    evidence.failure = reason;
    return false;
  };
  auto adjust = [&](std::int64_t delta) {
    sp += delta;
    slots.clear();
    frame.reset();
    return sp <= 0 && sp % 16 == 0;
  };
  auto invalidate = [&](std::int64_t start, std::int64_t end) {
    auto it = slots.lower_bound(start - 7);
    while (it != slots.end() && it->first < end) {
      if (it->second.end > start) it = slots.erase(it);
      else ++it;
    }
  };
  evidence.stopped = 0;
  if (code.size() % 4) return fail("partial_instruction");
  for (std::size_t pc = 0; pc < code.size(); pc += 4) {
    evidence.stopped = pc;
    const auto word = Word(code, pc);
    const unsigned dst = word & 31, base = (word >> 5) & 31;
    auto assign = [&](Value value) {
      if (dst == 29) frame.reset();
      if (dst != 31) regs[dst] = value;
    };
    if (call == pc) {
      if ((word & 0x7c000000u) != 0x14000000u) return fail("not_direct");
      if (regs[0].kind != Kind::kPointer) return fail("unproven_argument");
      if (!field || regs[1].kind != Kind::kField) return fail("unproven_field_argument");
      evidence.argument = regs[0].pointer;
      if (!(word >> 31)) return (pc + 4 == code.size() && !sp) || fail("invalid_tail");
      transferred = true;
      regs = {};
      slots.clear();
      continue;
    }
    if (word == 0xd65f03c0) {
      if (pc + 4 != code.size() || sp) return fail("invalid_return");
      if (call && !transferred) return fail("missing_call");
      return field || fail("missing_field");
    }
    if (word == 0xd503201f) continue;
    if ((word & 0x7fe0ffe0u) == 0x2a0003e0u) {  // MOV W or X
      auto value = regs[(word >> 16) & 31];
      if (!(word >> 31) && value.kind != Kind::kField) value = {};
      assign(value);
      continue;
    }
    const auto immediate = std::int64_t((word >> 10) & 4095);
    if ((word & 0xbfc003ffu) == 0x910003ffu) {
      if (!adjust(word & (1u << 30) ? -immediate : immediate)) return fail("bad_sp");
      continue;
    }
    if ((word & 0xffc003ffu) == 0x910003fdu) {
      assign({});
      frame = sp + immediate;
      continue;
    }
    // FP/LR save or restore with offset, pre-decrement or post-increment.
    if ((word & 0xfe007fffu) == 0xa8007bfdu) {
      const auto mode = (word >> 23) & 3;
      const auto delta = (int(((word >> 15) & 127) ^ 64) - 64) * 8;
      const bool restore = word & (1u << 22);
      if (!mode || (mode == 3 && (restore || delta >= 0 || !adjust(delta))))
        return fail("bad_frame_pair");
      const auto start = sp + (mode == 2 ? delta : 0);
      if (start < sp || start + 16 > 0) return fail("bad_frame_range");
      if (restore) {
        assign({});
        regs[30] = {};
      } else {
        invalidate(start, start + 16);
      }
      if (mode == 1 && (!restore || delta <= 0 || !adjust(delta))) return fail("bad_pop");
      continue;
    }
    const auto access = pointee_evidence::DecodeTransfer(word);
    if (!access) {
      // ADD (including UXTW) or logical arithmetic in the leaf/epilogue.
      const bool xor_mask = (word & 0xff800000u) == 0xd2000000u && dst != 31 &&
                            (word & 0x00400000u) && (word & 0xfc00u) != 0xfc00u;
      if (!pointee_evidence::Arithmetic(word) && !xor_mask)
        return fail("unsupported_instruction");
      assign({});
      continue;
    }
    const auto& a = *access;
    if (a.index.width) return fail("indexed_access");
    if (base == 31 || (base == 29 && frame)) {
      const auto start = (base == 31 ? sp : *frame) + a.displacement;
      const auto end = start + a.bits / 8;
      if (start < sp || end > 0) return fail("bad_slot");
      if (!a.read) {
        invalidate(start, end);
        slots.emplace(start, Slot{end, pc, regs[dst]});
      } else {
        Value value{};
        const auto found = slots.find(start);
        if (found != slots.end() && found->second.end == end) {
          const auto& slot = found->second;
          if (a.bits == 64 && slot.value.kind == Kind::kPointer)
            value = {Kind::kPointer, {pc, slot.store}};
          else if ((a.bits == 64 && slot.value.kind == Kind::kEntry) ||
                   (a.bits >= 32 && slot.value.kind == Kind::kField))
            value = slot.value;
        }
        assign(value);
      }
      continue;
    }
    if (!a.read || transferred || dst == 31) return fail("unexpected_access");
    const auto origin = regs[base];
    if (call && origin.kind == Kind::kEntry && a.bits == 64) {
      evidence.entry_reads.push_back(pc);
      assign({Kind::kPointer, {pc, {}}});
      continue;
    }
    if (field || origin.kind != (call ? Kind::kPointer : Kind::kEntry))
      return fail("unproven_field");
    field = true;
    if (call) {
      evidence.local = origin.pointer;
      evidence.site = {origin.pointer.definition, pc, pointee_evidence::Member(a)};
    } else {
      evidence.remote = pointee_evidence::Member(a);
    }
    assign({Kind::kField});
  }
  return fail("missing_exit");
}

inline std::optional<artifact::CallPointeeLayout> Expected(const Evidence& e) {
  const auto first = e.local.definition, second = e.argument.definition;
  artifact::CallPointeeLayout layout{{first}, {0}, {}, {}};
  if (first != second) {
    if (!e.local.store || e.local.store != e.argument.store) return {};
    layout.store = e.local.store;
    layout.definitions = {std::min(first, second), std::max(first, second)};
  }
  // There are exactly two observations. Coincident intervals would leave
  // just one member, and partially overlapping intervals are incompatible.
  auto a = e.site.member, b = e.remote;
  if (a.displacement > b.displacement) std::swap(a, b);
  if (a.displacement < 0 || a.displacement + a.bits / 8 > b.displacement) return {};
  layout.members = std::make_shared<const artifact::AddressMembers>(artifact::AddressMembers{a, b});
  return layout;
}

inline Json DescribeLayout(const artifact::CallPointeeLayout& layout) {
  Json result{{"definitions", layout.definitions}, {"arguments", layout.arguments}};
  if (layout.store) result["store"] = *layout.store;
  if (layout.members)
    for (const auto& member : *layout.members) result["members"].push_back(Describe(member));
  return result;
}

inline bool Rendered(string text, const Evidence& e, const artifact::CallPointeeLayout& layout,
                     std::size_t target) {
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; });
  auto number = [](std::size_t pc) { return std::to_string(pc / 4 + 1); };
  const auto type = "CallRecord" + number(layout.definitions.front());
  if (text.find("struct" + type + "{") == string::npos) return false;
  std::map<std::size_t, string> events;
  for (auto pc : layout.definitions) {
    const auto id = number(pc);
    events.emplace(pc, "const" + type + "pointee" + id + "{loaded_address" + id + "};");
  }
  const auto& member = e.site.member;
  auto field = "pointee" + number(e.local.definition) + ".field_" + std::to_string(member.displacement);
  if (member.uses.sign_to_32 || member.uses.sign_to_64)
    field += member.uses.sign_to_32 ? ".load_signed_le<32>(s)" : ".load_signed_le<64>(s)";
  else
    field += ".load_le(s)";
  events.emplace(e.site.offset, field);
  std::string_view remaining(text);
  auto consume = [&](const string& token) {
    const auto pos = remaining.find(token);
    if (pos == remaining.npos) return false;
    remaining.remove_prefix(pos + token.size());
    return true;
  };
  for (const auto& [pc, token] : events) {
    if (pc != e.site.offset) {
      if (!consume("loaded_address" + number(pc) + "=")) return false;
      const auto statement = remaining.substr(0, remaining.find(';'));
      if (statement.find(".load_le<64>(") == statement.npos &&
          statement.find(".load_le(s)") == statement.npos) return false;
    }
    if (!consume(token)) return false;
  }
  const auto args = std::to_string(target) + "(s,pointee" + number(e.argument.definition) + ".address,";
  return consume("read_" + args) || consume("effect_" + args);
}

inline void Score(Json& row, std::string_view code, std::string_view callee, std::size_t target_index,
                  std::size_t call_offset, const artifact::Source* source) {
  Evidence e;
  const bool caller = Inspect(e, code, call_offset);
  const bool verified = caller && Inspect(e, callee, std::nullopt);
  auto& proof = row["pointee_call_evidence"];
  proof = {{"verified", verified}, {"target", target_index}, {"offset", call_offset},
           {"source_available", source != nullptr}, {"published", Json::array()}};
  bool arguments = false, sites = false;
  if (!verified) {
    proof["reason"] = e.failure;
    proof["body"] = caller ? "callee" : "caller";
    proof["stopped"] = e.stopped;
  } else {
    proof["local"] = Describe(e.site);
    proof["argument_definition"] = e.argument.definition;
    proof["callee_member"] = Describe(e.remote);
    if (e.local.store) proof["local_store"] = *e.local.store;
    if (e.argument.store) proof["argument_store"] = *e.argument.store;
    if (source) {
      sites = source->local_dereferences.size() == 1 &&
              Describe(source->local_dereferences.front()) == Describe(e.site) &&
              source->pointee_layouts.empty() && source->reloaded_pointee_layouts.empty();
      if (source->local_address_uses.size() == 1) {
        const auto& use = source->local_address_uses.front();
        const auto* shape = std::get_if<artifact::ParameterLayout>(&use.layout);
        arguments = use.definition == e.argument.definition && use.offset == call_offset &&
                    use.target == target_index && shape && !shape->base && !shape->displacement &&
                    shape->index == artifact::AddressIndex{} && shape->members &&
                    shape->members->size() == 1 && shape->members->front() == e.remote &&
                    !shape->combined && !shape->through_call && source->address_arguments.empty();
      }
    }
  }
  proof["sites_match"] = sites;
  proof["argument_matches"] = arguments;
  const auto expected = verified ? Expected(e) : std::nullopt;
  if (expected) proof["expected"] = DescribeLayout(*expected);
  bool matched = false;
  if (source) {
    for (const auto& layout : source->call_pointee_layouts) {
      const auto item = DescribeLayout(layout);
      proof["published"].push_back(item);
      if (expected && sites && arguments && item == proof.at("expected")) matched = true;
    }
  }
  auto count = [&](const char* key, std::size_t hits, std::size_t total) {
    row["metrics"][key] = {{"matched", hits}, {"total", total}};
  };
  const auto published = proof.at("published").size();
  const bool exact = sites && arguments && matched == expected.has_value() &&
                     published == static_cast<std::size_t>(matched);
  count("verified_pointee_calls", verified, 1);
  pointee_evidence::ScorePointerField(row, code, source, e.entry_reads,
      verified && e.entry_reads.size() == 1 && e.entry_reads.front() == e.local.definition &&
      e.local.definition == e.argument.definition, {e.local.definition, e.argument.definition});
  count("exact_pointee_calls", exact, 1);
  // Distinct roots supply the local read and the isolated argument.
  // Do not project through two reloads of a single conflicting store.
  const bool isolated = verified && e.argument.definition != e.local.definition &&
      (!e.argument.store || e.argument.store != e.local.store);
  string text = source ? source->text : "";
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; });
  const string prefix = "constabcd::native::PointeeField<";
  std::size_t views = 0;
  for (auto i = text.find(prefix); i != string::npos; i = text.find(prefix, i + prefix.size())) ++views;
  bool bound = false;
  if (isolated && exact) {
    const auto id = std::to_string(e.argument.definition / 4 + 1);
    const auto address = "loaded_address" + id;
    const auto view = "pointee" + id;
    const auto init = text.find(prefix + std::to_string(e.remote.displacement) + "," +
        std::to_string(e.remote.bits) + ">" + view + "{" + address + "};");
    const auto args = std::to_string(target_index) + "(s," + view + ".address,";
    const auto call = std::min(text.find("read_" + args), text.find("effect_" + args));
    bound = text.find("constu64" + address + "=") < init && init < call && call != string::npos;
  }
  count("isolated_call_fields", bound, isolated);
  count("published_isolated_call_fields", bound, views);
  count("call_pointee_layouts", matched, expected.has_value());
  count("published_call_pointee_layouts", matched, published);
  count("rendered_call_pointees", exact && expected && Rendered(source->text, e, *expected, target_index),
        expected.has_value());
}

inline void Check() {
  auto words = [](std::initializer_list<std::uint32_t> instructions) {
    string code;
    for (auto word : instructions)
      for (unsigned shift = 0; shift < 32; shift += 8)
        code.push_back(static_cast<char>((word >> shift) & 255));
    return code;
  };
  auto check = [](const Json& row, const char* metric, unsigned hits, unsigned total = 1) {
    const auto& result = row.at("metrics").at(metric);
    if (result.at("matched") != hits || result.at("total") != total)
      throw std::runtime_error(string("pointee call scorer: ") + metric);
  };
  constexpr auto ret = 0xd65f03c0u, tail = 0x14000004u, bl = 0x94000008u;
  const auto leaf = words({0xf940080a, 0x8b214140, ret});  // [X0,#16], ADD X0,X10,W1,UXTW
  auto score = [&](const string& code, std::size_t offset, const artifact::Source& source) {
    Json row;
    Score(row, code, leaf, 3, offset, &source);
    return row;
  };
  const artifact::AddressMember local{4, 32, true, false}, remote{16, 64, true, false};
  const artifact::ParameterLayout parameter{
      0, 0, {}, std::make_shared<const artifact::AddressMembers>(artifact::AddressMembers{remote}), false};
  const auto members = std::make_shared<const artifact::AddressMembers>(artifact::AddressMembers{local, remote});
  // Load into X9, read through X9 and pass a full copy in X0.
  const auto direct = words({0xf9400009, 0xb9400521, 0xaa0903e0, tail});
  artifact::Source good{};
  good.local_dereferences = {{0, 4, local}};
  good.local_address_uses = {{0, 12, 3, parameter}};
  good.call_pointee_layouts = {{{0}, {0}, members, {}}};
  good.text = R"(
    struct CallRecord1 { u64 address; GuestField<32> field_4; GuestField<64> field_16; };
    const u64 loaded_address1 = s.load_le<64>(address0, false, true);
    const CallRecord1 pointee1{loaded_address1};
    s.x1 = pointee1.field_4.load_le(s);
    return read_3(s, pointee1.address, u32(s.x1));)";
  auto row = score(direct, 12, good);
  check(row, "verified_pointee_calls", 1);
  check(row, "exact_pointee_calls", 1);
  check(row, "rendered_call_pointees", 1);
  check(row, "pointer_fields", 0);
  {
    auto typed = good;
    typed.scalar_fields = 1;
    const artifact::AddressMembers root{{0, 64, true, false, {.address = true}}};
    typed.parameter_layouts = {{0, 0, {}, std::make_shared<const artifact::AddressMembers>(root), false}};
    const string declaration = "const abcd::native::GuestAddressField field0{address0};";
    const string raw = "s.load_le<64>(address0, false, true)";
    typed.text.replace(typed.text.find(raw), raw.size(), "field0.load_le(s)");
    typed.text.insert(0, declaration);
    check(score(direct, 12, typed), "pointer_fields", 1);
    check(score(words({0xf9400409, 0xb9400521, 0xaa0903e0, tail}), 12, typed), "pointer_fields", 0);
    typed.text.insert(0, declaration);
    check(score(direct, 12, typed), "published_pointer_fields", 1, 2);
    typed.text += "field0.load_le(s);";
    check(score(direct, 12, typed), "pointer_fields", 0);
  }
  auto reject = [&](auto change) {
    auto bad = good;
    change(bad);
    const auto result = score(direct, 12, bad);
    check(result, "verified_pointee_calls", 1);
    check(result, "exact_pointee_calls", 0);
    check(result, "call_pointee_layouts", 0);
  };
  reject([](auto& s) { s.local_address_uses.front().target++; });
  reject([](auto& s) { s.local_address_uses.front().definition = 8; });
  reject([](auto& s) { std::get<artifact::ParameterLayout>(s.local_address_uses.front().layout).base = 1; });
  reject([](auto& s) { s.local_dereferences.front().member.bits = 16; });
  reject([](auto& s) { s.call_pointee_layouts.front().arguments = {1}; });
  reject([](auto& s) { s.call_pointee_layouts.front().store = 0; });
  reject([&](auto& s) { s.call_pointee_layouts.front().members = parameter.members; });
  auto bad = good;
  bad.call_pointee_layouts.push_back(good.call_pointee_layouts.front());
  row = score(direct, 12, bad);
  check(row, "published_call_pointee_layouts", 1, 2);
  check(row, "exact_pointee_calls", 0);
  check(score(words({0xf9400009, 0xb9400521, 0x2a0903e0, tail}), 12, good),
        "verified_pointee_calls", 0);  // MOV W0,W9
  check(score(direct, 8, good), "verified_pointee_calls", 0);
  // Frame-relative STUR/LDUR recover the leaf's incoming pointer, not
  // a second local pointee. Shift its actual field to catch stale summaries.
  auto stack_leaf = [&](std::uint32_t read) {
    return words({0xd10083ff, 0xa9017bfd, 0x910043fd, 0xf81f83a0, 0xf85f83ab,
                  read, 0x8b214160, 0xa9417bfd, 0x910083ff, ret});
  };
  Score(row, direct, stack_leaf(0xf940096b), 3, 12, &good);
  check(row, "exact_pointee_calls", 1);
  Score(row, direct, stack_leaf(0xf940056b), 3, 12, &good);
  check(row, "verified_pointee_calls", 1);
  check(row, "exact_pointee_calls", 0);

  // A different outer field supplies X0, or the byte at +17 overlaps
  // the callee's eight-byte read. Both edges remain independently valid.
  auto negative = [&](const string& code, artifact::Source source) {
    check(score(code, 12, source), "published_call_pointee_layouts", 0);
    source.call_pointee_layouts.clear();
    const auto result = score(code, 12, source);
    check(result, "call_pointee_layouts", 0, 0);
    check(result, "exact_pointee_calls", 1);
  };
  auto distinct = good;
  distinct.local_address_uses.front().definition = 8;
  negative(words({0xf9400009, 0xb9400521, 0xf9400400, tail}), distinct);
  const auto separate = words({0xf9400009, 0xb9400521, 0xf9400400, tail});
  distinct.call_pointee_layouts.clear();
  distinct.text = "const u64 loaded_address3 = record0.field_8.load_le(s);"
                  "const abcd::native::PointeeField<16, 64> pointee3{loaded_address3};"
                  "return read_3(s, pointee3.address, value2);";
  check(score(separate, 12, distinct), "isolated_call_fields", 1);
  distinct.text.replace(distinct.text.find("{loaded_address3"), 16, "{loaded_address1");
  check(score(separate, 12, distinct), "isolated_call_fields", 0);
  auto overlap = good;
  overlap.local_dereferences.front().member = {17, 8, true, false, {.zero_to_32 = true}};
  negative(words({0xf9400009, 0x39404521, 0xaa0903e0, tail}), overlap);

  // Save FP/LR, spill X9 to [SP,#24], load X10 for the field and X0
  // for the call. The shared record must not erase the second load.
  auto frame = [&](std::uint32_t between) {
    return words({0xa9be7bfd, 0x910003fd, 0xf9400009, 0xf9000fe9, 0xf9400fea,
                  0xb9400541, between, 0xf9400fe0, bl, 0xd2400400, 0xa8c27bfd, ret});
  };
  const auto code = frame(0xd503201f);
  artifact::Source split{};
  split.local_dereferences = {{16, 20, local}};
  split.local_address_uses = {{28, 32, 3, parameter}};
  split.call_pointee_layouts = {{{16, 28}, {0}, members, 12}};
  split.text = R"(
    struct CallRecord5 { u64 address; GuestField<32> field_4; GuestField<64> field_16; };
    const u64 loaded_address5 = s.load_le<64>(sp + 24, true, false);
    const CallRecord5 pointee5{loaded_address5};
    s.x1 = pointee5.field_4.load_le(s);
    const u64 loaded_address8 = s.load_le<64>(sp + 24, true, false);
    const CallRecord5 pointee8{loaded_address8};
    s.x0 = effect_3(s, pointee8.address, u32(s.x1));)";
  row = score(code, 32, split);
  check(row, "exact_pointee_calls", 1);
  check(row, "rendered_call_pointees", 1);
  split.text.at(split.text.find("8.address")) = '5';
  check(score(code, 32, split), "rendered_call_pointees", 0);
  split.call_pointee_layouts.front().store = 8;
  check(score(code, 32, split), "exact_pointee_calls", 0);
  split.call_pointee_layouts.clear();
  check(score(frame(0xf9000fe9), 32, split), "exact_pointee_calls", 1);  // Fresh store.
  check(score(frame(0x39007fe1), 32, split), "verified_pointee_calls", 0);  // STRB at +31.
}
}  // namespace quality::pointee_calls

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "pointee_machine.h"

#include <algorithm>
#include <initializer_list>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace quality::pointee_evidence {
// Build a union independently for each physical pointer load. This is a
// byte-interval check, not a claim that two equal addresses identify a type.
inline std::vector<artifact::PointeeLayout> ExpectedLayouts(const Observation& observation) {
  struct Group {
    std::map<std::int64_t, artifact::AddressMember> fields;
    std::optional<std::uint64_t> stride;
    bool conflict = false;
  };
  std::map<std::size_t, Group> groups;
  for (const auto& site : observation.sites) {
    auto& group = groups[site.definition];
    const auto& member = site.member;
    // The site retains the direction. The element is bounded by the
    // magnitude of the step, including a subtract with a high-bit step.
    const auto coefficient = site.index.coefficient;
    const auto stride = std::min(coefficient, 0 - coefficient);
    if (member.displacement < 0 || (group.stride && *group.stride != stride)) {
      group.conflict = true;
      continue;
    }
    group.stride = stride;
    auto [it, added] = group.fields.emplace(member.displacement, member);
    if (added) continue;
    auto& prior = it->second;
    if (prior.bits != member.bits) group.conflict = true;
    prior.read |= member.read;
    prior.write |= member.write;
    prior.uses.sign_to_32 |= member.uses.sign_to_32;
    prior.uses.sign_to_64 |= member.uses.sign_to_64;
    prior.uses.zero_to_32 |= member.uses.zero_to_32;
    prior.uses.zero_to_64 |= member.uses.zero_to_64;
    prior.uses.address |= member.uses.address;
  }
  std::vector<artifact::PointeeLayout> layouts;
  for (const auto& [definition, group] : groups) {
    if (group.conflict || !group.stride) continue;
    const auto stride = *group.stride;
    if (!stride && group.fields.size() == 1 && !group.fields.begin()->second.uses.address) continue;
    artifact::AddressMembers members;
    std::int64_t end = 0;
    for (const auto& [start, field] : group.fields) {
      if (start < end) break;
      end = start + field.bits / 8;
      if (stride && std::uint64_t(end) > stride) break;
      members.push_back(field);
    }
    if (members.size() == group.fields.size())
      layouts.push_back({definition, stride, std::move(members)});
  }
  return layouts;
}

// Project only a copy of the field observations into store coordinates.
// Actual sites always refer to the reload, even for a spilled indexed ADD.
inline std::vector<artifact::ReloadedPointeeLayout> ExpectedReloads(
    const Observation& observed, const std::vector<artifact::PointeeLayout>& independent) {
  Observation projected;
  std::map<std::size_t, std::set<std::size_t>> roots;
  std::set<std::size_t> excluded_stores;
  for (auto site : observed.sites) {
    const auto origin = observed.origins.find(site.definition);
    if (origin == observed.origins.end()) continue;
    const auto store = origin->second.store;
    if (site.index.width ||
        std::ranges::binary_search(independent, site.definition, {}, &artifact::PointeeLayout::definition)) {
      excluded_stores.insert(store);
      continue;
    }
    roots[store].insert(site.definition);
    site.definition = store;
    projected.sites.push_back(site);
  }
  std::vector<artifact::ReloadedPointeeLayout> result;
  for (auto& layout : ExpectedLayouts(projected)) {
    const auto store = layout.definition;
    const auto& definitions = roots.at(store);
    if (excluded_stores.contains(store) || definitions.size() < 2 || layout.members.size() < 2) continue;
    const auto displacement = observed.origins.at(*definitions.begin()).displacement;
    result.push_back({store, displacement, {definitions.begin(), definitions.end()},
                      std::move(layout.members)});
  }
  return result;
}

inline Json Describe(const artifact::AddressMember& member) {
  const auto uses = member.uses;
  return {{"displacement", member.displacement}, {"bits", member.bits},
          {"read", member.read}, {"write", member.write},
          {"sign_to_32", bool(uses.sign_to_32)}, {"sign_to_64", bool(uses.sign_to_64)},
          {"zero_to_32", bool(uses.zero_to_32)}, {"zero_to_64", bool(uses.zero_to_64)},
          {"update", bool(uses.update)}, {"address", bool(uses.address)}};
}

inline Json Describe(const artifact::LocalDereference& site) {
  const auto& index = site.index;
  Json result{{"definition", site.definition}, {"offset", site.offset}, {"member", Describe(site.member)},
              {"index", {{"input", index.input}, {"width", index.width},
                         {"sign", index.sign}, {"coefficient", index.coefficient}}}};
  if (site.index_offset) result["index_offset"] = *site.index_offset;
  return result;
}

inline Json Describe(const artifact::PointeeLayout& layout) {
  auto members = Json::array();
  for (const auto& member : layout.members) members.push_back(Describe(member));
  return {{"definition", layout.definition}, {"stride", layout.stride}, {"members", members}};
}

inline Json Describe(const artifact::ReloadedPointeeLayout& layout) {
  auto members = Json::array();
  for (const auto& member : layout.members) members.push_back(Describe(member));
  return {{"store", layout.store}, {"displacement", layout.displacement},
          {"definitions", layout.definitions}, {"members", members}};
}

// Score presentation separately from the machine evidence. Each view must
// use its own successful load, and field calls must follow instruction order.
inline bool Rendered(const artifact::ReloadedPointeeLayout& layout,
                     const Observation& observed, std::string_view text) {
  const string type = "StoredRecord" + std::to_string(layout.store / 4 + 1);
  if (text.find("struct" + type + "{") == text.npos) return false;
  std::map<std::size_t, string> events;
  for (auto definition : layout.definitions) {
    const auto id = std::to_string(definition / 4 + 1);
    events.emplace(definition, "const" + type + "pointee" + id + "{loaded_address" + id + "};");
  }
  for (const auto& site : observed.sites) {
    if (!std::ranges::binary_search(layout.definitions, site.definition)) continue;
    const auto& member = site.member;
    string call = "pointee" + std::to_string(site.definition / 4 + 1) +
                  ".field_" + std::to_string(member.displacement);
    if (member.uses.sign_to_32 || member.uses.sign_to_64)
      call += member.uses.sign_to_32 ? ".load_signed_le<32>(s)" : ".load_signed_le<64>(s)";
    else
      call += member.read ? ".load_le(s)" : ".store_le(s,";
    events.emplace(site.offset, std::move(call));
  }
  for (const auto& [pc, token] : events) {
    if (observed.origins.contains(pc)) {
      const auto definition = "loaded_address" + std::to_string(pc / 4 + 1) + "=";
      const auto view = "stack_" + std::to_string(0ull - static_cast<std::uint64_t>(layout.displacement));
      auto load = text.find(definition + view + ".load_le(s)");
      if (load == text.npos) load = text.find(definition + "s.load_le<64>(");
      if (load == text.npos) return false;
      text.remove_prefix(load);
    }
    const auto position = text.find(token);
    if (position == text.npos) return false;
    text.remove_prefix(position + token.size());
  }
  return true;
}

// Both corpora use X0 as the enclosing object. The independent walk
// distinguishes a direct use from reloading a pointer through the frame.
inline void ScorePointerField(Json& row, std::string_view code, const artifact::Source* source,
                              const std::vector<std::size_t>& reads, bool consumed,
                              const std::vector<std::size_t>& direct_uses,
                              const Observation* observed = nullptr) {
  const auto access = reads.size() == 1 ? DecodeTransfer(Word(code, reads.front())) : std::nullopt;
  const bool expected = consumed && access && access->read && access->bits == 64 && !access->index.width;
  string text = source ? source->text : "";
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; });
  constexpr std::string_view type = "abcd::native::GuestAddressField";
  auto occurrences = [&](std::string_view token) {
    std::size_t count = 0;
    for (auto at = text.find(token); at != string::npos; at = text.find(token, at + token.size()))
      ++count;
    return count;
  };
  const auto declarations = occurrences("constabcd::native::GuestAddressFieldfield0{");
  bool matched = false;
  if (expected && source && source->scalar_fields == 1 && source->parameter_layouts.size() == 1) {
    const auto& layout = source->parameter_layouts.front();
    const auto delta = access->displacement;
    const artifact::AddressMembers root{{delta, 64, true, false, {.address = true}}};
    const string offset = delta ? (delta > 0 ? "+" : "") + std::to_string(delta) + "ull" : "";
    const auto declaration = text.find("const" + string(type) + "field0{address0" + offset + "};");
    const string load = "loaded_address" + std::to_string(reads.front() / 4 + 1) + "=field0.load_le(s);";
    const auto site = text.find(load);
    matched = !layout.base && !layout.displacement && !layout.index.width && layout.members &&
              *layout.members == root && declaration < site && site != string::npos &&
              text.find("field0.load_le(s)") == text.rfind("field0.load_le(s)");
  }
  row["metrics"]["pointer_fields"] = {{"matched", unsigned(matched)}, {"total", unsigned(expected)}};
  row["metrics"]["published_pointer_fields"] = {{"matched", unsigned(matched)}, {"total", declarations}};
  std::size_t fields = 0, hits = 0;
  if (reads.size() > 1) {
    for (const auto pc : reads) {
      if (std::ranges::find(direct_uses, pc) == direct_uses.end()) continue;
      ++fields;
      const auto member = DecodeTransfer(Word(code, pc));
      if (!member || member->bits != 64 || member->index.width || !source) continue;
      const auto name = "field_" + std::to_string(member->displacement);
      const auto definition = "loaded_address" + std::to_string(pc / 4 + 1);
      const auto load = definition + "=record0." + name + ".load_le(s);";
      const auto declaration = string(type) + name + ";";
      if (occurrences(declaration) == 1 && occurrences(load) == 1 &&
          text.find(declaration) < text.find(load) &&
          std::ranges::any_of(source->address_fields, [&](const auto& field) {
            return !field.base && field.displacement == member->displacement &&
                   field.bits == 64 && field.uses.address;
          })) ++hits;
    }
  }
  row["metrics"]["record_pointer_fields"] = {{"matched", hits}, {"total", fields}};
  row["metrics"]["published_record_pointer_fields"] =
      {{"matched", hits}, {"total", occurrences("abcd::native::GuestAddressFieldfield_")}};
  if (!observed) return;
  // Follow each intermediate link by the precise loaded value. Using the
  // outer pointer again would be wrong even if both addresses happened to agree.
  std::size_t links = 0, linked = 0;
  for (const auto& site : observed->sites) {
    if (site.index.width || !site.member.uses.address) continue;
    ++links;
    const auto input = std::to_string(site.definition / 4 + 1);
    const auto output = std::to_string(site.offset / 4 + 1);
    const auto delta = site.member.displacement;
    const auto offset = delta ? "+" + std::to_string(delta) + "ull" : "";
    const auto cell = "cell" + input;
    const auto declaration = "const" + string(type) + cell + "{loaded_address" + input + offset + "};";
    const auto read = "loaded_address" + output + "=" + cell + ".load_le(s);";
    if (occurrences(declaration) == 1 && occurrences(cell + ".load_le(s)") == 1 &&
        text.find("loaded_address" + input + "=") < text.find(declaration) &&
        text.find(declaration) < text.find(read) && text.find(read) != string::npos)
      ++linked;
  }
  row["metrics"]["nested_pointer_fields"] = {{"matched", linked}, {"total", links}};
  row["metrics"]["published_nested_pointer_fields"] =
      {{"matched", linked}, {"total", occurrences("constabcd::native::GuestAddressFieldcell")}};
}

inline void Score(Json& row, std::string_view code, const artifact::Source* source) {
  auto observed = Inspect(code);
  const bool decoded = !observed.failure;
  // The probes request direct uses. Missing machine sites alone cannot
  // distinguish optimization from a malformed or unrelated body.
  const bool verified = decoded && observed.computed.empty() && !observed.sites.empty();
  auto& proof = row["pointee_evidence"];
  proof = {{"verified", verified}, {"reloads", observed.reloads},
           {"computed_bases", observed.computed}, {"source_available", source != nullptr}};
  if (!decoded) {
    proof["reason"] = observed.failure;
    proof["offset"] = observed.stopped;
    if (observed.stopped + 4 <= code.size()) proof["word"] = Word(code, observed.stopped);
    // An unknown suffix may consume an earlier load as an address.
    // Do not score partial evidence as a complete observation.
    observed.sites.clear();
  } else if (!observed.computed.empty()) {
    proof["reason"] = "computed_base";
  } else if (observed.sites.empty()) {
    proof["reason"] = "no_direct_access";
  }
  auto ratio = [&](const string& name, std::size_t matched, std::size_t total) {
    row["metrics"][name] = {{"matched", matched}, {"total", total}};
  };
  ratio("verified_pointees", verified, 1);
  std::vector<std::size_t> direct;
  if (verified)
    for (const auto& site : observed.sites) direct.push_back(site.definition);
  ScorePointerField(row, code, source, observed.entry_reads,
                    observed.entry_reads.size() == 1 &&
                    std::ranges::find(direct, observed.entry_reads.front()) != direct.end(), direct,
                    verified ? &observed : nullptr);

  // Each expected key is unique (instruction PC or load PC). Consume it
  // only on a full match, so duplicate and conflicting rows cost precision
  // independently of the order in which they were published.
  auto compare = [&](const string& key, const auto& expected, auto field, auto identity) {
    auto wanted = Json::array(), published = Json::array();
    std::map<std::size_t, std::size_t> remaining;
    for (const auto& item : expected) {
      remaining.emplace(item.*identity, wanted.size());
      wanted.push_back(Describe(item));
    }
    if (source) {
      for (const auto& item : source->*field) {
        published.push_back(Describe(item));
        const auto found = remaining.find(item.*identity);
        if (found != remaining.end() && wanted.at(found->second) == published.back())
          remaining.erase(found);
      }
    }
    const auto matched = wanted.size() - remaining.size();
    ratio(key, matched, wanted.size());
    ratio("published_" + key, matched, published.size());
    const bool exact = verified && source && remaining.empty() && matched == published.size();
    proof[key] = {{"expected", std::move(wanted)}, {"published", std::move(published)},
                  {"exact", exact}};
    return exact;
  };
  const bool sites = compare("local_dereferences", observed.sites,
                             &artifact::Source::local_dereferences, &artifact::LocalDereference::offset);
  const auto independent = ExpectedLayouts(observed);
  const bool layouts = compare("pointee_layouts", independent,
                               &artifact::Source::pointee_layouts, &artifact::PointeeLayout::definition);
  ratio("exact_pointees", sites && layouts, 1);

  const auto expected = ExpectedReloads(observed, independent);
  const bool reloads = compare("reloaded_pointee_layouts", expected,
                              &artifact::Source::reloaded_pointee_layouts,
                              &artifact::ReloadedPointeeLayout::store);
  const bool ordered = source && std::ranges::is_sorted(source->reloaded_pointee_layouts, {},
                                                        &artifact::ReloadedPointeeLayout::store);
  proof["reloaded_pointee_layouts"]["ordered"] = ordered;
  proof["reloaded_pointee_layouts"]["exact"] = reloads && ordered;
  ratio("exact_reloaded_pointees", sites && layouts && reloads && ordered, 1);

  std::size_t rendered = 0;
  if (source && !expected.empty()) {
    string text = source->text;
    std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; });
    for (const auto& layout : expected)
      if (Rendered(layout, observed, text)) ++rendered;
  }
  ratio("rendered_reloaded_pointees", rendered, expected.size());
}

// Synthetic linked words and expectations are intentionally specified
// separately. Mutate the publication, never the machine observations.
inline void Check() {
  auto words = [](std::initializer_list<std::uint32_t> instructions) {
    string code;
    for (auto instruction : instructions)
      for (unsigned shift = 0; shift < 32; shift += 8)
        code.push_back(static_cast<char>((instruction >> shift) & 255));
    return code;
  };
  auto score = [](const string& code, const artifact::Source* source) {
    Json row;
    Score(row, code, source);
    return row;
  };
  auto require = [](bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(string("pointee scorer: ") + reason);
  };
  auto metric = [&](const Json& row, const char* key, unsigned matched, unsigned total) {
    const auto& result = row.at("metrics").at(key);
    require(result.at("matched") == matched && result.at("total") == total, key);
  };
  constexpr auto ret = 0xd65f03c0u;
  // LDR X8,[X0]; LDR X8,[X8,#8]; MOV X9,X8; LDR W1,[X9]; LDR X0,[X8,#8]
  const auto nested = words({0xf9400008, 0xf9400508, 0xaa0803e9, 0xb9400121, 0xf9400500, ret});
  artifact::Source correct{};
  correct.local_dereferences = {{0, 4, {8, 64, true, false, {.address = true}}, {}},
                                {4, 12, {0, 32, true, false}, {}},
                                {4, 16, {8, 64, true, false}, {}}};
  correct.pointee_layouts = {{0, 0, {{8, 64, true, false, {.address = true}}}},
                            {4, 0, {{0, 32, true, false}, {8, 64, true, false}}}};
  metric(score(nested, &correct), "exact_pointees", 1, 1);
  correct.text = "const u64 loaded_address1 = field0.load_le(s);"
                 "const abcd::native::GuestAddressField cell1{loaded_address1 + 8ull};"
                 "const u64 loaded_address2 = cell1.load_le(s);";
  metric(score(nested, &correct), "nested_pointer_fields", 1, 1);
  auto misbound = correct;
  misbound.text.replace(misbound.text.find("{loaded_address1"), 16, "{loaded_address3");
  metric(score(nested, &misbound), "nested_pointer_fields", 0, 1);
  metric(score(nested, nullptr), "local_dereferences", 0, 3);
  auto wrong = correct;
  wrong.local_dereferences[0].member.uses.address = false;
  wrong.local_dereferences[1].definition = 0;
  wrong.local_dereferences[2].member.displacement = 4;
  wrong.pointee_layouts.back().definition = 0;
  auto row = score(nested, &wrong);
  metric(row, "local_dereferences", 0, 3);
  metric(row, "pointee_layouts", 1, 2);
  wrong = correct;
  wrong.local_dereferences.back().offset = 20;
  wrong.pointee_layouts.front().members.back().bits = 32;
  row = score(nested, &wrong);
  metric(row, "local_dereferences", 2, 3);
  metric(row, "pointee_layouts", 1, 2);
  wrong = correct;
  wrong.local_dereferences.push_back(correct.local_dereferences.front());
  wrong.pointee_layouts.push_back(correct.pointee_layouts.front());
  row = score(nested, &wrong);
  metric(row, "published_local_dereferences", 3, 4);
  metric(row, "published_pointee_layouts", 2, 3);
  metric(row, "exact_pointees", 0, 1);

  // LDRSH W0,[X8,W1,UXTW #1]. The signed load has an unsigned index.
  const auto array = words({0xf9400008, 0x78e15900, ret});
  artifact::Source indexed{};
  indexed.local_dereferences = {{0, 4, {0, 16, true, false, {.sign_to_32 = true}}, {1, 32, false, 2}}};
  indexed.pointee_layouts = {{0, 2, {{0, 16, true, false, {.sign_to_32 = true}}}}};
  metric(score(array, &indexed), "exact_pointees", 1, 1);
  indexed.local_dereferences.front().index_offset = 0;
  metric(score(array, &indexed), "local_dereferences", 0, 1);
  indexed.local_dereferences.front().index_offset.reset();
  indexed.local_dereferences.front().index.sign = true;
  indexed.pointee_layouts.front().stride = 4;
  row = score(array, &indexed);
  metric(row, "local_dereferences", 0, 1);
  metric(row, "pointee_layouts", 0, 1);

  // Restore X0's identity only for the first [SP] reload. The later one
  // follows an external STR, and both [SP,#8] reads are independent roots.
  const auto spills = words({0xd10043ff, 0xf90003e0, 0xf94003e8, 0xf9400109,
                             0xf90007e9, 0xf94007ea, 0xb940014b, 0xf94007ea,
                             0xb900054b, 0xf94003e8, 0xf9400100, 0x910043ff, ret});
  artifact::Source separate{};
  separate.local_dereferences = {{20, 24, {0, 32, true, false}, {}},
                                 {28, 32, {4, 32, false, true}, {}},
                                 {36, 40, {0, 64, true, false}, {}}};
  separate.reloaded_pointee_layouts = {{16, -8, {20, 28}, {{0, 32, true, false}, {4, 32, false, true}}}};
  metric(score(spills, &separate), "exact_pointees", 1, 1);
  metric(score(spills, &separate), "exact_reloaded_pointees", 1, 1);
  separate.local_dereferences[1].definition = 20;
  separate.pointee_layouts = {{20, 0, {{0, 32, true, false}, {4, 32, false, true}}}};
  row = score(spills, &separate);
  metric(row, "local_dereferences", 2, 3);
  metric(row, "published_pointee_layouts", 0, 1);
  metric(row, "exact_reloaded_pointees", 0, 1);

  // Equal register numbers or field coordinates cannot unite two roots.
  const auto distinct = words({0xf9400008, 0xf9400409, 0xb9400101, 0xf9400520, ret});
  artifact::Source split{};
  split.local_dereferences = {{0, 8, {0, 32, true, false}, {}}, {4, 12, {8, 64, true, false}, {}}};
  metric(score(distinct, &split), "exact_pointees", 1, 1);
  split.pointee_layouts = correct.pointee_layouts;
  metric(score(distinct, &split), "published_pointee_layouts", 0, 2);

  // Repeated fields combine directions, never an inferred update bit.
  const auto mutate = words({0xf9400008, 0xb9400109, 0x11000529, 0xb9000109, 0xf9400500, ret});
  artifact::Source changed{};
  changed.local_dereferences = {{0, 4, {0, 32, true, false}, {}},
                                {0, 12, {0, 32, false, true}, {}},
                                {0, 16, {8, 64, true, false}, {}}};
  changed.pointee_layouts = {{0, 0, {{0, 32, true, true}, {8, 64, true, false}}}};
  metric(score(mutate, &changed), "exact_pointees", 1, 1);
  changed.pointee_layouts.front().members.front().uses.update = true;
  metric(score(mutate, &changed), "pointee_layouts", 0, 1);
  const auto overlap = words({0xf9400008, 0xf9400109, 0xb9400500, ret});
  metric(score(overlap, nullptr), "pointee_layouts", 0, 0);
  metric(score(overlap, nullptr), "local_dereferences", 0, 2);

  // A one-byte overwrite inside the entry spill revokes its identity.
  const auto partial = words({0xd10043ff, 0xf90003e0, 0x390007e1, 0xf94003e8,
                              0xb9400100, 0x910043ff, ret});
  artifact::Source overwritten{};
  overwritten.local_dereferences = {{12, 16, {0, 32, true, false}, {}}};
  metric(score(partial, &overwritten), "exact_pointees", 1, 1);

  // LDR X8,[X0,#8]; ADD X8,X8,W1,UXTW #4; LDR W9,[X8];
  // LDR X8,[X8,#8]; SUB X0,X8,X9. The address register is overwritten
  // twice, but both field observations start with the same load.
  const auto records = words({0xf9400408, 0x8b215108, 0xb9400109, 0xf9400508, 0xcb090100, ret});
  artifact::Source elements{};
  elements.local_dereferences = {{0, 8, {0, 32, true, false}, {1, 32, false, 16}, 4},
                                 {0, 12, {8, 64, true, false}, {1, 32, false, 16}, 4}};
  elements.pointee_layouts = {{0, 16, {{0, 32, true, false}, {8, 64, true, false}}}};
  metric(score(records, &elements), "exact_pointees", 1, 1);
  auto stale = elements;
  stale.local_dereferences.front().index_offset.reset();
  stale.local_dereferences.back().index_offset = 8;
  metric(score(records, &stale), "local_dereferences", 0, 2);

  // Same coefficient, distinct extension encodings. The index sign must
  // not be erased for SXTX even though the full register is consumed.
  auto scalar = [&](std::uint32_t instruction, unsigned width, bool sign, bool subtract) {
    const auto code = words({0xf9400008, instruction, 0xf9400100, ret});
    artifact::Source expected{};
    const artifact::AddressIndex index{1, static_cast<std::uint8_t>(width), sign,
                                       subtract ? std::uint64_t{0} - 8 : 8};
    expected.local_dereferences = {{0, 8, {0, 64, true, false}, index, 4}};
    expected.pointee_layouts = {{0, 8, {{0, 64, true, false}}}};
    metric(score(code, &expected), "exact_pointees", 1, 1);
  };
  scalar(0x8b010d08, 64, false, false);  // ADD X8,X8,X1,LSL #3
  scalar(0x8b216d08, 64, false, false);  // ADD X8,X8,X1,UXTX #3
  scalar(0xcb21cd08, 32, true, true);    // SUB X8,X8,W1,SXTW #3
  scalar(0xcb21ed08, 64, true, true);    // SUB X8,X8,X1,SXTX #3

  // One observed field preserves the step independently of its width.
  const auto lone = words({0xf9400008, 0x8b011108, 0xf9400100, ret});
  artifact::Source part{};
  part.local_dereferences = {{0, 8, {0, 64, true, false}, {1, 64, false, 16}, 4}};
  metric(score(lone, &part), "exact_pointees", 0, 1);
  part.pointee_layouts = {{0, 8, {{0, 64, true, false}}}};
  metric(score(lone, &part), "exact_pointees", 0, 1);
  part.pointee_layouts.front().stride = 16;
  metric(score(lone, &part), "exact_pointees", 1, 1);
  const auto outside = words({0xf9400008, 0x8b011108, 0xf9400100, 0xf9000902, ret});
  part.local_dereferences.push_back({0, 12, {16, 64, false, true}, {1, 64, false, 16}, 4});
  metric(score(outside, &part), "exact_pointees", 0, 1);
  part.pointee_layouts.clear();
  metric(score(outside, &part), "exact_pointees", 1, 1);

  // Equal roots with different strides cannot form one array. Each ADD
  // has its own site even though both write X9 and consume X8 and X1.
  const auto scales = words({0xf9400008, 0x8b011109, 0xb9400122,
                             0x8b010d09, 0xb9400520, ret});
  artifact::Source mixed{};
  mixed.local_dereferences = {{0, 8, {0, 32, true, false}, {1, 64, false, 16}, 4},
                              {0, 16, {4, 32, true, false}, {1, 64, false, 8}, 12}};
  metric(score(scales, &mixed), "exact_pointees", 1, 1);

  // Spilling the ADD result and reading it twice does not create a
  // shared indexed record. The accesses consume two real reloads.
  const auto spilled = words({0xd10043ff, 0xf9400408, 0x8b215108, 0xf90003e8,
                              0xf94003e8, 0xb9400109, 0xf94003e8, 0xf9400508,
                              0xcb090100, 0x910043ff, ret});
  artifact::Source reloaded{};
  reloaded.local_dereferences = {{16, 20, {0, 32, true, false}, {}},
                                 {24, 28, {8, 64, true, false}, {}}};
  reloaded.reloaded_pointee_layouts = {{12, -16, {16, 24}, {{0, 32, true, false}, {8, 64, true, false}}}};
  reloaded.text = R"(
    struct StoredRecord4 { GuestField<32> field_0; GuestField<64> field_8; };
    const u64 loaded_address5 = s.load_le<64>(sp, true, false);
    const StoredRecord4 pointee5{loaded_address5};
    auto a = pointee5.field_0.load_le(s);
    const u64 loaded_address7 = s.load_le<64>(sp, true, false);
    const StoredRecord4 pointee7{loaded_address7};
    auto b = pointee7.field_8.load_le(s);)";
  row = score(spilled, &reloaded);
  metric(row, "exact_pointees", 1, 1);
  metric(row, "exact_reloaded_pointees", 1, 1);
  metric(row, "rendered_reloaded_pointees", 1, 1);
  metric(score(spilled, nullptr), "reloaded_pointee_layouts", 0, 1);
  wrong = reloaded;
  const string second = "{loaded_address7}";
  wrong.text.replace(wrong.text.find(second), second.size(), "{loaded_address5}");
  metric(score(spilled, &wrong), "rendered_reloaded_pointees", 0, 1);
  auto reject_layout = [&](auto change) {
    auto bad = reloaded;
    change(bad.reloaded_pointee_layouts.front());
    const auto result = score(spilled, &bad);
    metric(result, "reloaded_pointee_layouts", 0, 1);
    metric(result, "published_reloaded_pointee_layouts", 0, 1);
    metric(result, "exact_pointees", 1, 1);
    metric(result, "exact_reloaded_pointees", 0, 1);
  };
  reject_layout([](auto& layout) { layout.store = 8; });
  reject_layout([](auto& layout) { layout.displacement = 0; });
  reject_layout([](auto& layout) { layout.definitions = {24, 16}; });
  reject_layout([](auto& layout) { layout.definitions = {16, 16, 24}; });
  reject_layout([](auto& layout) { layout.members.back().write = true; });
  wrong = reloaded;
  wrong.reloaded_pointee_layouts.push_back(reloaded.reloaded_pointee_layouts.front());
  metric(score(spilled, &wrong), "published_reloaded_pointee_layouts", 1, 2);
  reloaded.pointee_layouts = elements.pointee_layouts;
  metric(score(spilled, &reloaded), "published_pointee_layouts", 0, 1);

  // Independent slots can have identical shapes. Even a complete
  // multiset must be published in increasing store order.
  const auto two_slots = words({0xd10043ff, 0xf9400008, 0xf90007e8, 0xf90003e8,
                                0xf94007e9, 0xb940012a, 0xf94003e9, 0xb940012a,
                                0xf94007e9, 0xf940052b, 0xf94003e9, 0xf9400520,
                                0x910043ff, ret});
  artifact::Source twins{};
  twins.local_dereferences = {{16, 20, {0, 32, true, false}, {}},
                              {24, 28, {0, 32, true, false}, {}},
                              {32, 36, {8, 64, true, false}, {}},
                              {40, 44, {8, 64, true, false}, {}}};
  const auto& fields = reloaded.reloaded_pointee_layouts.front().members;
  twins.reloaded_pointee_layouts = {{8, -8, {16, 32}, fields}, {12, -16, {24, 40}, fields}};
  metric(score(two_slots, &twins), "exact_reloaded_pointees", 1, 1);
  std::ranges::reverse(twins.reloaded_pointee_layouts);
  row = score(two_slots, &twins);
  metric(row, "reloaded_pointee_layouts", 2, 2);
  metric(row, "exact_reloaded_pointees", 0, 1);

  // Three loads reach the same spill. The third supplies the first
  // external write, which kills the spill for the fourth load only.
  const auto barrier = words({0xd10043ff, 0xf9400008, 0xf90003e8, 0xf94003e9, 0xb940012a,
                              0xf94003e9, 0xf940052b, 0xf94003e9, 0xb900012a, 0xf94003e9,
                              0xf9400520, 0x910043ff, ret});
  artifact::Source before_write{};
  before_write.local_dereferences = {{12, 16, {0, 32, true, false}, {}},
                                     {20, 24, {8, 64, true, false}, {}},
                                     {28, 32, {0, 32, false, true}, {}},
                                     {36, 40, {8, 64, true, false}, {}}};
  before_write.reloaded_pointee_layouts = {{8, -16, {12, 20, 28},
                                            {{0, 32, true, true}, {8, 64, true, false}}}};
  metric(score(barrier, &before_write), "exact_reloaded_pointees", 1, 1);
  before_write.reloaded_pointee_layouts.front().definitions.push_back(36);
  metric(score(barrier, &before_write), "reloaded_pointee_layouts", 0, 1);

  // Keep both physical accesses observable even when grouping is invalid.
  auto ungrouped = [&](std::uint32_t between, std::uint32_t next, std::uint32_t use) {
    const auto code = words({0xd10043ff, 0xf9400008, 0xf90003e8, 0xf94003e9, 0xb940012a,
                             between, next, 0xf94003e9, use, 0x910043ff, ret});
    artifact::Source extra{};
    extra.reloaded_pointee_layouts = {{8, -16, {12, 28}, fields}};
    const auto result = score(code, &extra);
    metric(result, "verified_pointees", 1, 1);
    metric(result, "local_dereferences", 0, 2);
    metric(result, "reloaded_pointee_layouts", 0, 0);
    metric(result, "published_reloaded_pointee_layouts", 0, 1);
  };
  constexpr auto nop = 0xd503201fu;
  ungrouped(0xf90003e8, nop, 0xf9400520);  // New STR X8 to the same slot.
  ungrouped(0x39001fe1, nop, 0xf9400520);  // STRB W1,[SP,#7].
  ungrouped(0x910043ff, 0xd10043ff, 0xf9400520);  // Release and reallocate.
  ungrouped(nop, nop, 0xb9400120);  // Only one distinct field.
  ungrouped(nop, nop, 0xf8402120);  // LDUR X0,[X9,#2] overlaps W at 0.
  ungrouped(nop, nop, 0xf8617920);  // LDR X0,[X9,X1,LSL #3].

  const artifact::Source empty{};
  metric(score(words({ret}), &empty), "exact_pointees", 0, 1);
  for (const auto zero : {0x8b1f1108u, 0x8b3f5108u}) {
    artifact::Source direct{};
    direct.local_dereferences = {{0, 8, {0, 64, true, false}, {}}};
    metric(score(words({0xf9400008, zero, 0xf9400100, ret}), &direct), "exact_pointees", 1, 1);
  }
  for (const auto invalid : {0xab011108u, 0x0b011108u, 0x8b411108u}) {
    // ADDS, W ADD and LSR do not establish an indexed address.
    row = score(words({0xf9400008, invalid, 0xf9400100, ret}), &empty);
    require(row.at("pointee_evidence").at("reason") == "computed_base", "invalid indexed base");
    metric(row, "exact_pointees", 0, 1);
  }
  row = score(words({0xf9400008, 0x8b011108, 0xf8627900, ret}), &empty);
  require(row.at("pointee_evidence").at("reason") == "second_address_index", "second index");
  row = score(words({0xf9400008, 0x14000001, ret}), &empty);
  require(row.at("pointee_evidence").at("offset") == 4, "unrecognized control flow");
  metric(row, "verified_pointees", 0, 1);
}
}  // namespace quality::pointee_evidence

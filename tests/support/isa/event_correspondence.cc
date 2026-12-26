// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "event_correspondence.h"
#include "cli_fixture.h"

#include <algorithm>
#include <fstream>
#include <charconv>
#include <cstdint>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace isa_oracle {
namespace {
using Id = std::uint64_t;
using Rows = std::vector<const Json*>;

Json Shape(const Json& value) {
  // Keep typed operation identities, but discard concrete register and entity numbers.
  constexpr std::string_view identities[] = {
      "type", "op", "kind", "completion", "lookup", "mode", "loading",
      "name_setting", "domain", "operation"};
  if (value.is_array()) {
    auto result = Json::array();
    for (const auto& item : value) result.push_back(Shape(item));
    return result;
  }
  if (!value.is_object()) return nullptr;
  auto result = Json::object();
  for (const auto& [key, item] : value.items()) {
    if (std::ranges::find(identities, std::string_view(key)) != std::end(identities))
      result[key] = item;
    else if (item.is_structured())
      result[key] = Shape(item);
  }
  return result;
}

Id Number(const Json& value) {
  if (!value.is_number_integer() || value < 0)
    throw std::invalid_argument("expected a nonnegative method ID or instruction PC");
  return value.get<Id>();
}

struct Methods {
  std::map<Id, const Json*> keys;
  std::map<Json, std::vector<Id>> identities;
  std::map<Id, Rows> sequences;
  std::vector<Id> order;

  Methods(const Json& metadata, const Json& rows) {
    for (const auto& [name, key] : metadata.items()) {
      Id method = 0;
      const auto end = name.data() + name.size();
      const auto parsed = std::from_chars(name.data(), end, method);
      if (parsed.ec != std::errc{} || parsed.ptr != end || !keys.emplace(method, &key).second)
        throw std::invalid_argument("invalid or duplicate method ID: " + name);
      identities[key].push_back(method);
    }
    // Preserve probe order within each method, including interleaved input.
    for (const auto& row : rows) {
      const auto method = Number(row.at("method"));
      auto& sequence = sequences[method];
      if (sequence.empty()) order.push_back(method);
      sequence.push_back(&row);
    }
  }

  const Id* Unique(const Json& key) const {
    const auto it = identities.find(key);
    if (it == identities.end() || it->second.size() != 1) return nullptr;
    return &it->second.front();
  }
};

struct Sequence {
  Json signatures = Json::array();
  Json topology = Json::array();
  bool valid = true;

  explicit Sequence(const Rows& rows) {
    std::map<Id, std::size_t> positions;
    for (std::size_t i = 0; i < rows.size(); ++i) {
      if (!positions.emplace(Number(rows[i]->at("pc")), i).second) valid = false;
    }
    // A raw PC must never compare equal to a resolved instruction ordinal.
    const auto position = [&](const Json& target) -> Json {
      if (target.is_null()) return nullptr;
      const auto found = positions.find(Number(target));
      if (found != positions.end()) return found->second;
      valid = false;
      return {{"unresolved_pc", target}};
    };
    for (const auto* row : rows) {
      const auto& lift = row->at("lift");
      if (lift.at("status") == "ok") {
        signatures.push_back(EventSignature(*row));
      } else {
        signatures.push_back(nullptr);
        valid = false;
      }
      if (lift.contains("dispatch_failure")) valid = false;
      Json handler = nullptr;
      const auto exit = lift.find("exception_exit");
      if (exit != lift.end() && !exit->is_null()) {
        if (!exit->is_object() || !exit->contains("handler_pc")) {
          valid = false;
        } else {
          handler = position(exit->at("handler_pc"));
          if (handler.is_null() && exit->contains("try_id")) valid = false;
        }
      }
      topology.push_back(Json::array({position(row->value("branch_target", Json(nullptr))),
                                      handler, lift.value("exceptional_completion", Json(nullptr))}));
    }
  }
};
}  // namespace

ProbeEvents ReadEvents(const std::filesystem::path& directory, const std::string& probe,
                       const std::string& abc) {
  const auto manifest = Json::parse(cli_fixture::Read(directory / "manifest.json"));
  auto keys = Json::object();
  for (const auto& record : manifest.at("records")) {
    if (!record.contains("metadata") || record.at("metadata").is_null()) continue;
    const auto metadata = Json::parse(cli_fixture::Read(directory /
                                                       record.at("metadata").get<std::string>()));
    for (const auto& method : metadata.at("methods")) {
      const auto abi = method.value("abi", Json::object());
      const auto id = std::to_string(Number(method.at("entity")));
      cli_fixture::Require(!keys.contains(id), "duplicate method ID " + id);
      keys[id] = Json::array(
          {method.at("encoded_name"), method.at("initial_kind"), abi.value("parameter_slots", Json(nullptr))});
    }
  }
  // Use the caller's isolated fixture workspace. Avoid retaining the entire
  // JSONL stream alongside its decoded instruction rows.
  cli_fixture::RunTo({probe, abc}, "probe.jsonl");
  std::ifstream stream("probe.jsonl");
  cli_fixture::Require(stream.is_open(), "cannot open probe output");
  auto rows = Json::array();
  for (std::string line; std::getline(stream, line);) {
    auto row = Json::parse(line);
    if (row.at("type") != "instruction") continue;
    cli_fixture::Require(row.at("sha256") == manifest.at("sha256"), "probe fingerprint mismatch");
    rows.push_back(std::move(row));
  }
  cli_fixture::Require(stream.eof() && !stream.bad(), "incomplete probe output");
  return {std::move(keys), std::move(rows)};
}

Json EventSignature(const Json& row) {
  const auto& lift = row.at("lift");
  return {{"family", lift.at("semantic_family")}, {"roles", Shape(lift.at("roles"))}};
}

Json CompareEvents(const Json& original_keys, const Json& recompiled_keys,
                   const Json& original_rows, const Json& recompiled_rows) {
  const Methods original(original_keys, original_rows);
  const Methods recompiled(recompiled_keys, recompiled_rows);
  auto mismatches = Json::array();
  std::map<std::pair<Id, Id>, const Json*> matched;
  const Rows empty;
  for (const auto method : original.order) {
    const auto key = original.keys.find(method);
    const auto* identity = key == original.keys.end() ? nullptr : key->second;
    const auto* target = identity ? recompiled.Unique(*identity) : nullptr;
    if (!identity || !target || !original.Unique(*identity)) {
      mismatches.push_back({{"method", method}, {"kind", "ambiguous-or-missing-method"},
                            {"key", identity ? *identity : Json(nullptr)}});
      continue;
    }
    const auto& first = original.sequences.at(method);
    const auto found = recompiled.sequences.find(*target);
    const auto& second = found == recompiled.sequences.end() ? empty : found->second;
    Sequence before(first), after(second);
    if (!before.valid || !after.valid || before.signatures != after.signatures ||
        before.topology != after.topology) {
      mismatches.push_back({{"method", method}, {"target", *target}, {"kind", "event-sequence"},
                            {"original", std::move(before.signatures)},
                            {"recompiled", std::move(after.signatures)},
                            {"original_topology", std::move(before.topology)},
                            {"recompiled_topology", std::move(after.topology)}});
      continue;
    }
    // Publish only after the entire ordered sequence and its topology agree.
    for (std::size_t i = 0; i < first.size(); ++i)
      matched.emplace(std::pair{method, Number(first[i]->at("pc"))}, second[i]);
  }

  auto events = Json::array();
  for (const auto& [source, row] : matched) {
    Json witness{{"status", "pass"}, {"method", row->at("method")}, {"pc", row->at("pc")},
                 {"profile", row->at("profile")}, {"opcode", row->at("encoding").at("opcode")},
                 {"semantic_family", row->at("lift").at("semantic_family")}};
    events.push_back({{"method", source.first}, {"pc", source.second},
                      {"witness", std::move(witness)}});
  }
  return {{"events", std::move(events)}, {"mismatches", std::move(mismatches)}};
}
}  // namespace isa_oracle

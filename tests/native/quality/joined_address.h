// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "address_expression.h"

#include <algorithm>
#include <set>

namespace quality {
// Inspect only a verified, single-diamond caller. The two arm expressions
// share the entry spills but never each other's declarations. The merged
// value must be a new load, not an expression reconstructed from the entry.
struct JoinedAddress {
  using Tokens = AddressExpression::Tokens;
  using Token = AddressExpression::Token;

  string slot, reload, argument, failure;
  std::array<string, 2> stored{};
  unsigned stores = 0;
  bool loaded = false, consumed = false;

  Json Report() const {
    return {{"slot", slot}, {"stored", stored}, {"stores", stores}, {"reload", reload},
            {"loaded", loaded}, {"argument", argument}, {"consumed", consumed}, {"failure", failure}};
  }

  void Inspect(Tokens tokens, const ReadArgument& expected, const string& helper,
               JoinedSlot location, std::span<const abcd::artifact::FrameSlot> slots) {
    const auto bytes = std::to_string(std::uint64_t{0} - static_cast<std::uint64_t>(location.offset));
    slot = "stack_" + bytes + "_address";
    const auto physical = std::ranges::find(slots, location.offset, &abcd::artifact::FrameSlot::offset);
    if (location.offset > -8 || physical == slots.end() || physical->bits != 64 ||
        physical->stores != 2 || physical->loads != 1 ||
        std::ranges::any_of(slots, [&](const auto& other) {
          return &other != &*physical && other.offset < location.offset + 8 &&
                 other.offset + other.bits / 8 > location.offset;
        })) {
      failure = "wrong_frame_accesses";
      return;
    }
    const auto suffix = location.stack_base ? ",true,false)" : ",false,true)";
    const auto load = "s.load_le<64>(" + slot + suffix;
    const auto store = "s.store_le<64>(" + slot + ",";
    const auto member = "member_" + std::to_string(expected.displacement) + "_address";
    auto named = [&](Token name) {
      return expected.displacement ? AddressExpression::Numbered(name, member)
                                   : AddressExpression::Numbered(name, "element", "_address");
    };

    enum class Phase { kEntry, kFirst, kElse, kSecond, kJoin };
    Phase phase = Phase::kEntry;
    std::set<Token> declarations;
    std::vector<Token> path;
    std::size_t prefix = 0, begin = 0;
    unsigned depth = 0, initializer = 0, live_depth = 0, calls = 0;
    bool declared = false;
    string live;
    auto reject = [&](const char* reason) { failure = reason; };
    for (std::size_t i = 0; i < tokens.size(); ++i) {
      const auto token = tokens[i];
      if (token == "{") {
        if (!depth) {
          path.assign(tokens.begin(), tokens.begin() + i + 1);
        } else if (phase == Phase::kEntry && depth == 1 && tokens[begin] == "if") {
          if (!declared) return reject("missing_slot");
          prefix = path.size();
          phase = Phase::kFirst;
        } else if (phase == Phase::kElse && depth == 1 && i == begin + 1 && tokens[begin] == "else") {
          phase = Phase::kSecond;
          path.resize(prefix);
        } else if (i != begin) {
          // Braced array views belong to the expression, not a child scope.
          if (tokens[begin] != "const") return reject("unexpected_control");
          ++initializer;
          continue;
        } else if (phase != Phase::kEntry && phase != Phase::kJoin) {
          return reject("nested_arm_scope");
        }
        ++depth;
        begin = i + 1;
        continue;
      }
      if (!depth) continue;
      if (token == "}") {
        if (initializer) {
          --initializer;
          continue;
        }
        if (depth == live_depth) live.clear();
        if (depth == 2 && phase == Phase::kFirst) phase = Phase::kElse;
        else if (depth == 2 && phase == Phase::kSecond) phase = Phase::kJoin;
        if (!--depth) break;  // Never consume an adapter invocation.
        begin = i + 1;
        continue;
      }
      if (token == "goto" || token == "while" || token == "for") return reject("unexpected_control");
      if (token != ";" || initializer) continue;
      const auto statement = tokens.subspan(begin, i - begin);
      begin = i + 1;
      if (statement.empty()) continue;
      const auto text = AddressExpression::Join(statement);
      const bool arm = phase == Phase::kFirst || phase == Phase::kSecond;
      const bool immutable = statement.size() > 4 && statement[0] == "const" && statement[3] == "=";
      const auto name = immutable ? statement[2] : Token{};
      const bool wide = immutable && statement[1] == "u64";
      if (phase == Phase::kElse) return reject("missing_else");
      if (immutable && !declarations.insert(name).second) return reject("shadowed_definition");
      if (!immutable && statement.size() > 2 && statement[0] == "const" &&
          (named(statement[2]) || statement[2] == slot)) return reject("shadowed_definition");
      if (!immutable && statement.size() > 1 &&
          (statement[0] == "u64" || statement[0] == "u32" || statement[0] == "auto") &&
          (named(statement[1]) || statement[1] == slot)) return reject("mutable_definition");
      if (std::ranges::find(statement, slot) != statement.end()) {
        if (phase == Phase::kEntry && depth == 1 && name == slot &&
            text == "constauto" + slot + "=s.sp-" + bytes + "ull") {
          declared = true;
          continue;
        }
        if (arm) {
          const unsigned side = phase == Phase::kFirst ? 0 : 1;
          if (!stored[side].empty()) return reject("repeated_store");
          AddressExpression expression;
          expression.Inspect(path, expected, helper, nullptr, true);
          const auto& producer = expected.displacement ? expression.member : expression.element;
          if (!expression.reloads_valid || expression.members != unsigned(expected.displacement != 0) ||
              expression.elements != unsigned(expected.stride != 0) || !named(producer) ||
              text != store + producer + suffix)
            return reject("wrong_arm_store");
          stored[side] = producer;
          ++stores;
          continue;
        }
        if (phase != Phase::kJoin || stores != 2 || !wide || !named(name) || !reload.empty() ||
            AddressExpression::Join(statement.subspan(4)) != load) {
          loaded = false;
          return reject("wrong_join_access");
        }
        reload = live = name;
        live_depth = depth;
        loaded = true;
        continue;
      }
      // No other write or second load may be hidden behind a slot alias.
      if ((arm || (phase == Phase::kJoin && !calls)) &&
          (text.find("s.store") != string::npos ||
           (phase == Phase::kJoin && text.find("s.load") != string::npos))) {
        loaded = false;
        return reject("unexpected_memory_access");
      }
      if (name.starts_with("element") || name.starts_with("member_")) {
        if (!wide || phase == Phase::kEntry) return reject("wrong_producer_scope");
        if (!arm) {
          if (!named(name) || live.empty() || statement.size() != 5 || statement[4] != live)
            return reject("recomputed_argument");
          live = name;
          live_depth = depth;
        }
      }
      if (statement.front() == "return" && !calls && (statement.size() < 2 || statement[1] != helper))
        return reject("early_return");
      if (phase == Phase::kEntry || arm) {
        if (depth == 1 || arm) {
          path.insert(path.end(), statement.begin(), statement.end());
          path.push_back(";");
        }
      }
      for (std::size_t j = 0; j + 2 < statement.size(); ++j) {
        if (statement[j] != helper || statement[j + 1] != "(" || statement[j + 2] != "s") continue;
        if (++calls != 1 || phase != Phase::kJoin || live.empty() ||
            (j && statement[j - 1] != "=" && !(j == 1 && statement.front() == "return")) ||
            j + 6 != statement.size() || statement[j + 3] != "," || statement[j + 5] != ")")
          return reject("wrong_invocation");
        argument = statement[j + 4];
        if (argument != live) return reject("wrong_argument_definition");
      }
    }
    if (calls != 1 || !loaded) return reject("missing_reload_or_call");
    consumed = true;
  }
};
}  // namespace quality

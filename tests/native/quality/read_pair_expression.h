// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "address_expression.h"

#include <algorithm>
#include <bit>
#include <optional>
#include <set>

namespace quality {
// The two calls share a lexical environment. Only an immutable definition
// may carry an address through a call. A state mirror is never its source.
class ReadPairExpression {
  using Token = AddressExpression::Token;
  using Tokens = AddressExpression::Tokens;
  static constexpr auto Join = AddressExpression::Join;
  static constexpr auto Numbered = AddressExpression::Numbered;

  enum class Kind { kUnknown, kBase, kIndex, kArray, kElement, kMember };
  struct Value {
    Kind kind = Kind::kUnknown;
    Token element{}, member{};
    unsigned depth = 0;
    // Zero denotes an entry value. Otherwise all components must have
    // been reloaded in this same interval between physical calls.
    std::size_t reload = 0;
    // A copy retains the original producer. Renaming scalar arithmetic
    // cannot turn it into an actual subscript or named member definition.
    bool local_array = false;
    bool entry_array = false;
  };

  const ReadArgument& expected_;
  const string base_, index_, offset_, type_;
  std::map<Token, Value> values_;
  std::set<Token> identities_;
  struct Saved {
    const abcd::artifact::FrameSlot* slot;
    Kind kind = Kind::kUnknown;
    bool stored = false;
  };
  std::map<Token, Saved> saved_;
  unsigned scope_ = 0;

  Value Lookup(Token token) const {
    auto it = values_.find(token);
    return it == values_.end() ? Value{} : it->second;
  }

  bool Declare(Token name, Value value) {
    // Distinct scopes may each declare a pair-load scratch. Address
    // definitions, however, must remain unambiguous across both calls.
    if ((name.starts_with("element") || name.starts_with("member_") || name.starts_with("value") ||
         name.starts_with("child") || name.starts_with("field_base") ||
         name.starts_with("entries") || name.starts_with("container")) &&
        !identities_.insert(name).second) return false;
    value.depth = scope_;
    return values_.emplace(name, value).second;
  }

  // Accept unsigned width-preserving views of a proven W operand. Never
  // turn truncation of an unrelated wide address into the expected index.
  std::optional<Value> Index(Tokens tokens) const {
    while (tokens.size() >= 4 && (tokens.front() == "u64" || tokens.front() == "u32") &&
           tokens[1] == "(" && tokens.back() == ")")
      tokens = tokens.subspan(2, tokens.size() - 3);
    if (tokens.size() != 1) return {};
    const auto value = Lookup(tokens.front());
    if (value.kind != Kind::kIndex) return {};
    return value;
  }

  // Check real slot accesses independently of naming. A return-value
  // spill between calls does not qualify as a saved pointer or index.
  Kind StackAccess(Tokens statement, std::span<const abcd::artifact::FrameSlot> slots) {
    const auto text = Join(statement);
    if (text.starts_with("s.store")) {
      // Only a direct scalar write has a known interval here. A narrower,
      // wider or repeated store must not inherit the original slot proof.
      const auto entry = statement.size() >= 15 && statement[2] == "store_le" &&
                         statement[8] == "," ? saved_.find(statement[7]) : saved_.end();
      unsigned bits = 0;
      if (entry != saved_.end())
        for (const auto width : {8u, 16u, 32u, 64u})
          if (statement[4] == std::to_string(width)) bits = width;
      if (!bits) {
        for (auto& [_, prior] : saved_) prior.kind = Kind::kUnknown;
        return Kind::kUnknown;
      }
      auto& current = entry->second;
      const auto begin = current.slot->offset;
      for (auto& [_, prior] : saved_) {
        if (begin < prior.slot->offset + prior.slot->bits / 8 &&
            prior.slot->offset < begin + bits / 8) prior.kind = Kind::kUnknown;
      }
      if (current.stored) return Kind::kUnknown;
      current.stored = true;
      if (bits != current.slot->bits ||
          !(text.ends_with(",true,false)") || text.ends_with(",false,true)"))) return Kind::kUnknown;
      const auto data = statement.subspan(9, statement.size() - 14);
      if (bits == 64 && data.size() == 1 && Lookup(data.front()).kind == Kind::kBase)
        current.kind = Kind::kBase;
      if (bits == 32 && expected_.stride && Index(data)) current.kind = Kind::kIndex;
      return Kind::kUnknown;
    }
    for (const auto& slot : slots) {
      if (slot.offset >= 0 || !slot.loads || slot.stores != 1) continue;
      const auto distance = std::to_string(0ull - static_cast<std::uint64_t>(slot.offset));
      const auto address = "stack_" + distance + "_address";
      if (text.find(address) == string::npos) continue;
      if (statement.size() > 2 && statement[2] == address &&
          text == "constauto" + address + "=s.sp-" + distance + "ull") {
        saved_.emplace(statement[2], Saved{&slot});
        continue;
      }
      auto it = saved_.find(address);
      if (it == saved_.end()) continue;
      const auto access = "<" + std::to_string(slot.bits) + ">(" + address + ",";
      const auto assign = std::ranges::find(statement, "=");
      if (assign == statement.end()) continue;
      const auto rhs = Join(statement.subspan(static_cast<std::size_t>(assign - statement.begin()) + 1));
      for (const auto* flags : {"true,false)", "false,true)"}) {
        const auto call = "s.load_le" + access + flags;
        if (rhs == call || (slot.bits == 32 && rhs == "u32(" + call + ")")) return it->second.kind;
      }
    }
    return Kind::kUnknown;
  }

  Value Definition(Token name, Tokens rhs, bool wide, bool arithmetic) const {
    if (rhs.empty()) return {};
    const bool copy = Numbered(name, "value", {});
    const bool is_element = Numbered(name, "element", "_address") || name == "element" + base_ + "_address";
    const bool is_member = Numbered(name, "member_" + offset_ + "_address", {});
    const auto input = Lookup(rhs.front());
    if (expected_.stride && copy) {
      if (auto index = Index(rhs)) return *index;
    }
    if (!wide) return {};
    // Copy folding may leave the entry operand itself, or a redundant
    // full-width conversion. Never strip a W conversion on a pointer.
    if (copy && rhs.size() == 4 && rhs[0] == "u64" && rhs[1] == "(" && rhs[3] == ")")
      return Lookup(rhs[2]);
    if (rhs.size() == 1 && (copy || (is_element && input.kind == Kind::kElement) ||
                           (is_member && input.kind == Kind::kMember))) return input;
    if ((is_member || (arithmetic && copy)) && expected_.displacement > 0 && rhs.size() == 3 &&
        rhs[1] == "+" && rhs[2] == offset_ + "ull" &&
        input.kind == (expected_.stride ? Kind::kElement : Kind::kBase))
      return {Kind::kMember, input.element, name, 0, input.reload, input.local_array, input.entry_array};
    auto element = [&](Value base, Tokens subscript) -> Value {
      const auto index = Index(subscript);
      if (!index) return {};
      return {Kind::kElement, name, {}, 0, base.reload == index->reload ? base.reload : 0};
    };
    // Incompatible index slots permit independent scalar calculations,
    // never credit for a named shared array element.
    if (arithmetic && copy && input.kind == Kind::kBase && expected_.stride &&
        rhs.size() >= 5 && rhs[1] == "+") {
      const auto term = rhs.subspan(2);
      if (term[term.size() - 2] == "*" && term.back() == std::to_string(expected_.stride) + "ull")
        return element(input, term.first(term.size() - 2));
      if (std::has_single_bit(expected_.stride) && term.size() >= 9 &&
          term[0] == "lsl" && term[1] == "(" && term[2] == "u64" &&
          term[term.size() - 3] == "," && term.back() == ")" &&
          term[term.size() - 2] == std::to_string(std::countr_zero(expected_.stride)))
        return element(input, term.subspan(2, term.size() - 5));
    }
    if (!is_element || !expected_.stride || rhs.back() != "]") return {};
    const auto open = std::ranges::find(rhs, "[");
    if (open == rhs.end()) return {};
    const auto pos = static_cast<std::size_t>(open - rhs.begin());
    const bool array = pos == 1 && input.kind == Kind::kArray;
    const bool temporary = pos > 3 && rhs[pos - 3] == "{" && rhs[pos - 1] == "}" &&
        Lookup(rhs[pos - 2]).kind == Kind::kBase && Join(rhs.first(pos - 3)) == type_;
    if (!(array || temporary)) return {};
    auto result = element(array ? input : Lookup(rhs[pos - 2]), rhs.subspan(pos + 1, rhs.size() - pos - 2));
    result.local_array = temporary && result.kind == Kind::kElement && Numbered(name, "element", "_address");
    result.entry_array = array && !input.reload && rhs.front() == "array" + base_ &&
                         result.kind == Kind::kElement && Numbered(name, "element", "_address");
    return result;
  }

 public:
  explicit ReadPairExpression(const ReadArgument& call)
      : expected_(call), base_(std::to_string(call.base)), index_(std::to_string(call.index_slot)),
        offset_(std::to_string(call.displacement)),
        type_("abcd::native::AddressArray<" + std::to_string(call.stride) + ">") {}

  string argument, element, member, failure;
  AddressExpression::Instance instance;
  bool loaded_base = false, loaded_index = false, consumes_reload = false;
  bool local_array = false, entry_array = false, named_member = false, array_base = false;
  bool Matched() const { return failure.empty() && !argument.empty(); }

  void Inspect(Tokens tokens, Token helper, bool arithmetic,
               std::span<const abcd::artifact::FrameSlot> slots = {}, unsigned trailing_inputs = 0,
               std::uint64_t origin_stride = 0, std::uint64_t remaining = 0) {
    auto reject = [&](const char* why) { failure = why; };
    // Two calls may use the same field type on different elements. Select
    // the actual operand, then prove its definition and index below.
    if (instance.type.starts_with("abcd::native::FieldBase<")) {
      for (std::size_t i = 0; i + 6 < tokens.size(); ++i) {
        if (tokens[i] != helper || tokens[i + 1] != "(" || tokens[i + 2] != "s" ||
            tokens[i + 3] != "," || tokens[i + 5] != "." || tokens[i + 6] != "address") continue;
        if (!instance.call_operand.empty()) return reject("ambiguous_field_call");
        instance.call_operand = tokens[i + 4];
      }
      if (instance.call_operand.empty()) return reject("missing_field_argument");
    }
    std::size_t begin = 0;
    std::size_t interval = 1;
    unsigned initializer = 0, calls = 0;
    std::size_t base_load = 0, index_load = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
      const auto token = tokens[i];
      if (!scope_ && i && token != "{") {
        if (tokens[i - 1] == "u64" && (token == "address" + base_ || token == "input" + base_))
          Declare(token, {Kind::kBase});
        if (expected_.stride && tokens[i - 1] == "u32" &&
            (token == "index" + index_ || token == "input" + index_))
          Declare(token, {Kind::kIndex});
      }
      if (token == "{") {
        if (scope_ && begin != i) {
          if (tokens[begin] != "const") return reject("unexpected_control");
          ++initializer;
        } else {
          ++scope_;
          begin = i + 1;
        }
        continue;
      }
      if (!scope_) continue;
      if (token == "}") {
        if (initializer) {
          --initializer;
        } else {
          if (!--scope_) break;  // Never read the adapter.
          std::erase_if(values_, [&](const auto& item) { return item.second.depth > scope_; });
          begin = i + 1;
        }
        continue;
      }
      if (token == "if" || token == "goto" || token == "while" || token == "for")
        return reject("unexpected_control");
      if (token != ";" || initializer) continue;
      const auto statement = tokens.subspan(begin, i - begin);
      begin = i + 1;
      if (statement.empty()) continue;
      const auto loaded = slots.empty() ? Kind::kUnknown : StackAccess(statement, slots);
      base_load += loaded == Kind::kBase;
      index_load += loaded == Kind::kIndex;
      const auto child = instance.Observe(statement, scope_, expected_, helper);
      if (!child.empty()) {
        const auto input = Lookup(instance.input);
        if (input.kind != (expected_.stride ? Kind::kElement : Kind::kBase))
          return reject("wrong_instance_source");
        instance.origin = true;
        if (!Declare(child, {Kind::kMember, input.element, child, 0, input.reload,
                             input.local_array, input.entry_array}))
          return reject("shadowed_instance");
      } else if (statement.size() > 4 && statement[0] == "const" && statement[3] == "=") {
        const auto name = statement[2];
        auto value = statement[1] == "u64" || statement[1] == "u32"
            ? Definition(name, statement.subspan(4), statement[1] == "u64", arithmetic) : Value{};
        if ((loaded == Kind::kBase && statement[1] == "u64") ||
            (loaded == Kind::kIndex && statement[1] == "u32"))
          value = {loaded, {}, {}, 0, interval};
        if (!Declare(name, value)) return reject("shadowed_definition");
      } else if (statement.size() > 5 && statement.front() == "const" && statement.back() == "}") {
        if (origin_stride) {
          const auto suffix = remaining ? 8u : 6u;
          if (statement.size() < suffix + 2) return reject("short_array_view");
          const auto pos = statement.size() - suffix;
          const auto name = statement[pos];
          const auto open = pos + (remaining ? 2 : 1);
          const auto base = Lookup(statement[open + 1]);
          const auto type = remaining ? "abcd::native::RecordArray<" + std::to_string(origin_stride) +
                                           ",u64," + std::to_string(remaining) + ">"
                                      : "abcd::native::AddressArray<" + std::to_string(origin_stride) + ">";
          if (!Numbered(name, remaining ? "container" : "entries", {}) ||
              Join(statement.subspan(1, pos - 1)) != type || statement[pos + 1] != "{" ||
              statement[open] != "{" || statement[open + 4] != "}" ||
              base.kind != Kind::kBase || statement[open + 2] != "+" ||
              statement[open + 3] != offset_ + "ull" ||
              !Declare(name, {Kind::kMember, {}, name, 0, base.reload}))
            return reject("invalid_array_origin");
          continue;
        }
        const auto pos = statement.size() - 4;
        if (statement[pos + 1] == "{") {
          const bool valid = Join(statement.subspan(1, pos - 1)) == type_ &&
                             Lookup(statement[pos + 2]).kind == Kind::kBase;
          if (!Declare(statement[pos], {valid ? Kind::kArray : Kind::kUnknown, {}, {}, 0,
                                        Lookup(statement[pos + 2]).reload}))
            return reject("shadowed_array");
        }
      } else if (statement.size() > 1 && (statement[0] == "u64" || statement[0] == "u32" ||
                                        statement[0] == "auto") && values_.contains(statement[1])) {
        return reject("mutable_shadow");
      }
      for (std::size_t j = 0; j + 2 < statement.size(); ++j) {
        if (statement[j + 1] != "(" || statement[j + 2] != "s") continue;
        if (statement[j] != helper) {
          if (statement[j].starts_with("read_") || statement[j].starts_with("effect_") ||
              statement[j].starts_with("function_")) {
            base_load = index_load = 0;
            ++interval;
          }
          continue;
        }
        loaded_base = base_load == 1;
        loaded_index = index_load == 1;
        if (++calls != 1 || (j && statement[j - 1] != "=" && !(j == 1 && statement[0] == "return")) ||
            j + 5 >= statement.size() || statement[j + 3] != "," || statement.back() != ")")
          return reject("unexpected_call");
        const auto args = statement.subspan(j + 4, statement.size() - j - 5);
        // An instance supplies its address, never the aggregate itself.
        const bool instance_argument = !instance.name.empty() && args.size() == 3 &&
            args.front() == instance.name && args[1] == "." && args[2] == "address";
        array_base = origin_stride && args.size() > 3 &&
                     Numbered(args[0], remaining ? "container" : "entries", {}) &&
                     args[1] == "." && args[2] == (remaining ? "address" : "base") && args[3] == ",";
        if (origin_stride && !array_base) return reject("missing_array_origin");
        if (!instance_argument && !array_base && args.size() != 1 &&
            (!trailing_inputs || args.size() < 2 || args[1] != ","))
          return reject("unproven_argument");
        unsigned depth = 0, commas = 0;
        for (const auto part : args) {
          if (part == "(") ++depth;
          if (part == ")") {
            if (!depth) return reject("unexpected_call");
            --depth;
          }
          if (part == "," && !depth) ++commas;
        }
        if (depth || commas != trailing_inputs || args.back() == ",") return reject("unexpected_call");
        argument = array_base ? Join(args.first(3)) : instance_argument ? Join(args) : string(args.front());
        const auto value = Lookup(args.front());
        const auto kind = expected_.displacement ? Kind::kMember :
                          expected_.stride ? Kind::kElement : Kind::kBase;
        if (value.kind != kind) return reject("unproven_argument");
        member = value.member;
        element = value.element;
        local_array = value.local_array;
        entry_array = value.entry_array;
        named_member = instance_argument || array_base ||
                       Numbered(value.member, "member_" + offset_ + "_address", {});
        consumes_reload = value.reload == interval && loaded_base && (!expected_.stride || loaded_index);
      }
    }
    if (!calls) reject("missing_call");
    if (!instance.name.empty() && (!instance.Complete() || member != instance.name))
      reject("unverified_instance_use");
  }
};
}  // namespace quality

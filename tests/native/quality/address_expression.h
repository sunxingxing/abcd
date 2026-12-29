// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"

#include <map>
#include <string_view>

namespace quality {
// Expected declaration and qualified paths, derived from the source
// projection, never from published names or the recovered forest.
struct ChildView {
  string declaration, indexed_type;
  std::map<std::int64_t, string> fields, addresses;
};

// These callers are straight-line functions with one address argument.
// Follow immutable copies and real stack reloads in statement order. A
// helper declaration, a state mirror or a mention in the adapter is not a use.
struct AddressExpression {
  using Token = std::string_view;
  using Tokens = std::span<const Token>;

  string base, index, element, member, argument;
  string field_path, child_address;
  unsigned elements = 0, members = 0, calls = 0;
  bool reloads_valid = true, member_from_reload = false, consumed = false;
  unsigned array_declarations = 0, record_declarations = 0, field_loads = 0;
  bool local_field = false, field_consumed = false;

  static bool Numbered(Token token, Token prefix, Token suffix = {}) {
    if (!token.starts_with(prefix) || !token.ends_with(suffix) ||
        token.size() <= prefix.size() + suffix.size()) return false;
    token.remove_prefix(prefix.size());
    token.remove_suffix(suffix.size());
    return token.front() != '0' && token.find_first_not_of("0123456789") == token.npos;
  }

  static string Join(Tokens tokens) {
    string result;
    for (auto token : tokens) result += token;
    return result;
  }

  // One expected immediate ADD on the way to one linked helper. The
  // caller-specific value tracker must separately prove the initializer.
  static string Arguments(const ReadArgument& expected, const string& address) {
    if (!expected.trailing_input) return address;
    return address + ",input" + std::to_string(*expected.trailing_input);
  }

  struct Instance {
    string type, name, input;
    Token call_operand{};
    bool valid = true, origin = false, mirrored = false, reached = false;

    Token Observe(Tokens line, unsigned scope, const ReadArgument& expected, Token helper) {
      if (type.empty() || line.empty()) return {};
      if (line.size() > 5 && line.front() == "const" && line.back() == "}" &&
          line[line.size() - 3] == "{" && Join(line.subspan(1, line.size() - 5)) == type) {
        const auto id = line[line.size() - 4];
        if (!call_operand.empty() && id != call_operand) return {};
        const auto prefix = type.starts_with("abcd::native::ElementField<") ? "element_field" :
                            type.starts_with("abcd::native::FieldBase<") ? "field_base" : "child";
        if (!name.empty() || scope != 1 || !Numbered(id, prefix)) {
          valid = false;
          return {};
        }
        name = id;
        input = line[line.size() - 2];
        return id;
      }
      if (name.empty()) return {};
      const auto use = name + ".address";
      const bool state = line.size() > 4 && line[0] == "s" && line[1] == "." &&
                         line[2] == "x" + std::to_string(expected.slot) && line[3] == "=";
      if (state && !reached && line[4] != helper) {
        if (mirrored) valid = false;
        mirrored = Join(line.subspan(4)) == use;
        valid &= mirrored;
      }
      for (std::size_t i = 0; i < line.size(); ++i) {
        // A faulting callback must already see the computed register.
        if (!mirrored && i && line[i - 1] == "." &&
            (line[i].starts_with("load_") || line[i].starts_with("store_"))) valid = false;
        if (line[i] == name && (i + 2 >= line.size() || line[i + 1] != "." || line[i + 2] != "address"))
          valid = false;
        if (i + 2 >= line.size() || line[i + 1] != "(" || line[i + 2] != "s") continue;
        if (line[i] == helper) {
          if (reached || !mirrored ||
              Join(line.subspan(i)) != string(helper) + "(s," + Arguments(expected, use) + ")")
            valid = false;
          reached = true;
        } else if (!reached && (line[i].starts_with("read_") || line[i].starts_with("effect_") ||
                                line[i].starts_with("function_"))) {
          valid = false;
        }
      }
      return {};
    }

    bool Complete() const { return valid && origin && mirrored && reached && !name.empty(); }
    Json Report() const {
      return {{"type", type}, {"name", name}, {"input", input}, {"origin", origin}, {"mirrored", mirrored},
              {"reached", reached}, {"verified", Complete()}};
    }
  } instance;

  void Inspect(Tokens tokens, const ReadArgument& expected, const string& helper,
               const Access* local = nullptr, bool joined_arm = false,
               std::vector<Tokens>* outer_statements = nullptr, const ChildView* child = nullptr) {
    const auto offset = std::to_string(expected.displacement);
    const auto slot = std::to_string(expected.base);
    base = "address" + slot;
    index = "index1";
    const string array = "array" + slot;
    const string type = "abcd::native::AddressArray<" + std::to_string(expected.stride) + ">";
    auto entry_element = "element" + slot + "_address";
    bool typed_record = false, typed_array = false, typed_child = false;
    const auto record = "record" + slot;
    const auto field = local ? "field_" + std::to_string(local->displacement) : string{};
    field_path = record + "." + field;
    string child_path;
    string array_base, entry_base, entry_index;
    bool entry_element_valid = false, reloaded_index = false, element_from_reload = false;
    auto entry_child = [&](const string& rhs) {
      return !child_path.empty() && rhs == child_path && base == entry_base && !reloaded_index &&
             (!expected.stride || entry_element_valid);
    };
    std::map<string, string> saved, frame_widths;
    unsigned depth = 0, scopes = 0;
    std::size_t begin = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
      const auto token = tokens[i];
      if (token == "{") {
        if (!depth) {
          entry_base = base;
          entry_index = index;
        }
        // Calls can be enclosed in a bare block containing a prototype.
        // Braced array initialization stays part of its enclosing statement.
        if (!depth || (depth == scopes && i == begin)) {
          begin = i + 1;
          ++scopes;
        }
        ++depth;
        continue;
      }
      if (!depth) {
        if (token == "input" + slot) base = token;
        if (token == "input1") index = token;
        continue;
      }
      if (token == "}") {
        if (depth == scopes) {
          --scopes;
          begin = i + 1;
        }
        if (!--depth) break;
        continue;
      }
      if (token != ";" || depth != scopes) continue;
      const auto statement = tokens.subspan(begin, i - begin);
      begin = i + 1;
      if (const auto id = instance.Observe(statement, scopes, expected, helper); !id.empty()) {
        ++members;
        const auto& origin = expected.stride ? element : base;
        if (!origin.empty() && instance.input == origin) {
          instance.origin = true;
          member = instance.name + ".address";
          member_from_reload = expected.stride ? element_from_reload : base.starts_with("stack_");
        }
      }
      if (outer_statements && scopes == 1 && !statement.empty()) outer_statements->push_back(statement);
      const auto text = Join(statement);
      if (text.starts_with("constabcd::native::GuestFrameSlot<")) {
        for (auto word : statement) {
          if (!Numbered(word, "stack_")) continue;
          const string name(word);
          for (const string width : {"32", "64"})
            if (text == "constabcd::native::GuestFrameSlot<" + width + ">" + name +
                        "{s.sp-" + name.substr(6) + "ull}") frame_widths[name] = width;
        }
      }
      if (statement.size() > 3 && statement[2] == "store_le" &&
          frame_widths.contains(string(statement[0]))) {
        const string name(statement[0]);
        const auto key = name + "_address";
        saved.erase(key);
        for (const auto* value : {&base, &index}) {
          if (frame_widths.at(name) != (value == &base ? "64" : "32")) continue;
          const auto prefix = name + ".store_le(s,";
          if (text == prefix + *value + ")" ||
              (value == &index && text == prefix + "u32(" + *value + "))"))
            saved[key] = local ? (value == &base ? entry_base : entry_index) : *value;
        }
      }
      if (text == "const" + type + array + "{" + base + "}") array_base = base;
      if (local) {
        if (text.find(array + "{") != string::npos) ++array_declarations;
        if (local->stride && scopes == 1) {
          // Prove the complete chain from the layout to the selected child.
          // A reload must still use its own base and index at the call site.
          if (text.starts_with("structInputElement" + slot + "{")) {
            const auto delta = local->displacement ? "+" + std::to_string(local->displacement) + "ull" : "";
            typed_child = child && text == child->indexed_type;
            typed_record = typed_child || text == "structInputElement" + slot +
                "{u64address;abcd::native::GuestField<" + std::to_string(local->bits) + ">" +
                field + "{address" + delta + "};}";
          }
          if (typed_record && text == "constabcd::native::AddressArray<" + std::to_string(local->stride) +
              ",InputElement" + slot + ">" + array + "{" + entry_base + "}") typed_array = true;
          if (text.starts_with("constauto" + record + "=")) {
            ++record_declarations;
            const auto select = "constauto" + record + "=" + array;
            entry_element_valid = typed_array && expected.stride == local->stride &&
                (text == select + "[" + entry_index + "]" || text == select + "[u64(u32(" + entry_index + "))]");
            if (entry_element_valid) {
              entry_element = record + ".address";
              local_field = true;
            }
            if (entry_element_valid && typed_child && child->fields.contains(local->displacement) &&
                child->addresses.contains(expected.displacement)) {
              field_path = child->fields.at(local->displacement);
              child_path = child->addresses.at(expected.displacement);
            }
          }
        }
        if (text.find("}" + record + "{") != string::npos) {
          ++record_declarations;
          auto origin = local->stride ? entry_element : entry_base;
          if (local->displacement) origin += "+" + std::to_string(local->displacement) + "ull";
          local_field = (!local->stride || entry_element_valid) &&
              text == "conststruct{abcd::native::GuestField<" + std::to_string(local->bits) + ">" +
                      field + ";}" + record + "{{" + origin + "}}";
          if (child && scopes == 1 && text == child->declaration &&
              child->fields.contains(local->displacement) && child->addresses.contains(expected.displacement) &&
              (!local->stride || entry_element_valid)) {
            local_field = true;
            field_path = child->fields.at(local->displacement);
            child_path = child->addresses.at(expected.displacement);
          }
        }
        const auto load = field_path + ".load_le(s)";
        for (auto pos = text.find(load); pos != string::npos; pos = text.find(load, pos + load.size())) {
          ++field_loads;
          field_consumed = local_field && !calls;
        }
      }

      // Only a matching store and load of the same full slot can replace an
      // entry snapshot. Do not let a later use silently revert to the entry.
      if (statement.size() > 9 && statement[2] == "store_le" && statement[7].starts_with("stack_")) {
        const string address(statement[7]);
        saved.erase(address);
        // Mixed callers can spill the locally read data as well. It is
        // never an address operand, even if it occupies a full word.
        if (local || joined_arm) saved[address].clear();
        for (const auto* value : {&base, &index}) {
          const string width = value == &base ? "64" : "32";
          const auto prefix = "s.store_le<" + width + ">(" + address + ",";
          if (text.starts_with(prefix + *value + ",") ||
              (value == &index && text.starts_with(prefix + "u32(" + *value + "),")))
            saved[address] = local ? (value == &base ? entry_base : entry_index) : *value;
        }
      }
      if (statement.size() > 4 && statement[0] == "const" && statement[3] == "=") {
        const string name(statement[2]);
        const auto rhs = Join(statement.subspan(4));
        const bool wide = statement[1] == "u64";
        if (name.starts_with("stack_")) {
          const auto split = name.find("_value");
          if (split == string::npos) continue;
          const auto reread = name.find("_reread", split);
          if (!Numbered(Token(name).substr(split, reread - split), "_value")) continue;
          if (reread != string::npos &&
              (!Numbered(Token(name).substr(reread), "_reread") ||
               name.substr(0, reread) != (wide ? base : index))) continue;
          const auto address = name.substr(0, split) + "_address";
          const auto prior = saved.find(address);
          const string load = "s.load_le<" + string(wide ? "64" : "32") + ">(" + address;
          // Access through a frame register keeps the tagged general-base
          // flags. Both forms still require the exact named slot and width.
          auto loads = [&](const string& value) {
            const auto cell = name.substr(0, split);
            const auto width = frame_widths.find(cell);
            return value == load + ",true,false)" || value == load + ",false,true)" ||
                   (width != frame_widths.end() && width->second == (wide ? "64" : "32") &&
                    value == cell + ".load_le(s)");
          };
          if ((local || joined_arm) && prior != saved.end() && prior->second.empty()) continue;
          if (prior != saved.end() && wide && prior->second == (local ? entry_base : base) && loads(rhs))
            base = name;
          else if (prior != saved.end() && statement[1] == "u32" &&
                   prior->second == (local ? entry_index : index) &&
                   (loads(rhs) || (rhs.starts_with("u32(") && rhs.ends_with(")") &&
                                   loads(rhs.substr(4, rhs.size() - 5))))) {
            index = name;
            reloaded_index = true;
          } else
            reloads_valid = false;
        } else if (statement[1] == "u32" && Numbered(name, "value") &&
                   (rhs == index || rhs == "u32(" + index + ")")) {
          index = name;
        } else if (Numbered(name, "element", "_address") || (local && name == entry_element)) {
          if (joined_arm && wide && !element.empty() && rhs == element) {
            element = name;
            continue;
          }
          const auto subscript = [&](const string& operand) {
            const auto brackets = "[" + operand + "]";
            return (array_base == base && rhs == array + brackets) ||
                   rhs == type + "{" + base + "}" + brackets;
          };
          const bool indexed = wide && expected.stride &&
              (subscript(index) || subscript("u64(" + index + ")") || subscript("u32(" + index + ")") ||
               subscript("u64(u32(" + index + "))") || subscript("(u64(" + index + ")&4294967295ull)"));
          if (local && name == entry_element) {
            entry_element_valid = indexed && array_base == entry_base;
          } else {
            ++elements;
            if (indexed || (wide && entry_element_valid && rhs == entry_element &&
                            base == entry_base && !reloaded_index)) {
              element = name;
              element_from_reload = indexed && base.starts_with("stack_") && reloaded_index;
            }
          }
        } else if (name.starts_with("member_")) {
          if (joined_arm && wide && !member.empty() && rhs == member &&
              Numbered(name, "member_" + offset + "_address")) {
            member = name;
            continue;
          }
          ++members;
          // An immutable copy of the entry word preserves its identity.
          // A reload must remain a real operand even when it has equal bits.
          if (entry_element_valid && !elements && base == entry_base && !reloaded_index) {
            element = entry_element;
            ++elements;
          }
          const auto& origin = expected.stride ? element : base;
          const bool same_field = local && local_field && !local->stride && !expected.stride &&
              local->base == expected.base && local->displacement == expected.displacement &&
              base == entry_base && rhs == field_path + ".address";
          if (wide && expected.displacement > 0 && !origin.empty() &&
              Numbered(name, "member_" + offset + "_address") &&
              (same_field || rhs == origin + "+" + offset + "ull" || entry_child(rhs))) {
            member = name;
            if (entry_child(rhs)) child_address = rhs;
            // A later reload must not qualify an earlier calculation.
            else member_from_reload = expected.stride ? element_from_reload : base.starts_with("stack_");
          }
        }
      }
      for (std::size_t j = 0; j + 4 < statement.size(); ++j) {
        if (statement[j] != helper || statement[j + 1] != "(" || statement[j + 2] != "s" ||
            statement[j + 3] != "," || statement.back() != ")") continue;
        if (j && statement[j - 1] != "=" && !(j == 1 && statement.front() == "return")) continue;
        ++calls;
        argument = Join(statement.subspan(j + 4, statement.size() - j - 5));
        if (!members && entry_child(argument)) {
          // The immutable child itself can be the operand without a copy.
          member = child_address = argument;
          ++members;
          if (expected.stride && !elements) {
            element = entry_element;
            ++elements;
          }
        }
        const auto& wanted = expected.displacement ? member : expected.stride ? element : base;
        if (!wanted.empty())
          consumed = expected.callee_stride ? argument == wanted + "," + index ||
                                             argument == wanted + ",u32(" + index + ")"
                                           : argument == Arguments(expected, wanted);
      }
    }
    if (!child_address.empty())
      consumed &= entry_child(child_address) && record_declarations == 1 && field_consumed;
    if (!instance.name.empty()) consumed &= instance.Complete();
    consumed &= reloads_valid && calls == 1 && members == unsigned(expected.displacement != 0) &&
                elements == unsigned(expected.stride != 0);
  }
};
}  // namespace quality

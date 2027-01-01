// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/artifact/itanium_name.h"

#include <algorithm>
#include <charconv>
#include <map>
#include <vector>

namespace abcd::artifact {
namespace {
// Itanium C++ ABI §5.1. A component refers only to an earlier prefix.
// Keep the substitution order separate from the unnumbered components.
struct Encoding {
  std::string_view rest;
  enum class Kind { kName, kBuiltin, kFunction, kDestructor, kStandard, kQualified, kPointer, kReference };
  using Id = std::size_t;
  static constexpr Id none = std::string_view::npos;
  struct Part {
    Id parent;
    Kind kind;
    std::string_view text;
    auto operator<=>(const Part&) const = default;
  };
  std::vector<Part> parts;
  std::map<Part, Id> identities;
  std::vector<Id> substitutions;

  Id Add(Id parent, Kind kind, std::string_view text) {
    const Part part{parent, kind, text};
    const auto [it, added] = identities.try_emplace(part, parts.size());
    if (added) {
      parts.push_back(part);
      if (kind == Kind::kName || kind == Kind::kQualified || kind == Kind::kPointer || kind == Kind::kReference)
        substitutions.push_back(it->second);
    }
    return it->second;
  }

  Id Substitution() {
    if (!Take("S")) return none;
    if (Take("_")) return substitutions.empty() ? none : substitutions.front();
    // The first numbered slot is S0_. Only uppercase base-36 digits
    // are valid. Check bounds before adding one to the parsed index.
    if (rest.empty() || (rest.starts_with('0') && !rest.starts_with("0_"))) return none;
    std::size_t index{};
    const auto end = rest.data() + rest.size();
    const auto [next, error] = std::from_chars(rest.data(), end, index, 36);
    if (error != std::errc{} || next == end || *next != '_' || index >= substitutions.size() ||
        index + 1 >= substitutions.size() ||
        std::any_of(rest.data(), next, [](char c) { return c >= 'a' && c <= 'z'; })) return none;
    rest = std::string_view(next + 1, end);
    return substitutions[index + 1];
  }

  void Append(std::string& out, Id id, std::vector<Id>& path) const {
    path.clear();
    for (; id != none; id = parts[id].parent) path.push_back(id);
    while (!path.empty()) {
      const auto& part = parts[path.back()];
      if (part.parent != none && (part.kind == Kind::kName || part.kind == Kind::kFunction ||
                                  part.kind == Kind::kDestructor)) out += "::";
      if (part.kind == Kind::kDestructor) out += '~';
      out += part.text;
      path.pop_back();
    }
  }

  bool Take(std::string_view token) {
    if (!rest.starts_with(token)) return false;
    rest.remove_prefix(token.size());
    return true;
  }

  std::string_view Identifier() {
    if (rest.empty() || rest.front() == '0') return {};
    std::size_t size{};
    const auto end = rest.data() + rest.size();
    const auto [begin, error] = std::from_chars(rest.data(), end, size);
    if (error != std::errc{} || !size || size > static_cast<std::size_t>(end - begin)) return {};
    const std::string_view name(begin, size);
    // Keep arbitrary bytes and assembler-specific spellings in the raw field.
    if (!std::ranges::all_of(name, [](char c) {
          return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9');
        }) || name.starts_with("_GLOBAL__N_")) return {};
    rest = std::string_view(begin + size, end);
    return name;
  }

  Id Name(bool nested, bool function, bool qualified = false) {
    Id scope = none;
    if (Take("St")) {
      scope = Add(none, Kind::kStandard, "std");
    } else if (nested && rest.starts_with('S')) {
      scope = Substitution();
      if (scope == none || parts[scope].kind != Kind::kName) return none;
    }
    for (;;) {
      if (nested && scope != none && function && !qualified) {
        const bool destructor = Take("D0") || Take("D1") || Take("D2");
        if (destructor || Take("C1") || Take("C2") || Take("C3")) {
          if (parts[scope].kind != Kind::kName || !Take("E") || (destructor && rest != "v")) return none;
          return Add(scope, destructor ? Kind::kDestructor : Kind::kFunction, parts[scope].text);
        }
      }
      const auto name = Identifier();
      if (name.empty()) return none;
      const bool final = !nested || Take("E");
      if (final && nested && scope == none) return none;
      scope = Add(scope, final && function ? Kind::kFunction : Kind::kName, name);
      if (final) return scope;
    }
  }

  static std::string_view Builtin(char code) {
    switch (code) {
      case 'v': return "void";
      case 'b': return "bool";
      case 'c': return "char";
      case 'a': return "signed char";
      case 'h': return "unsigned char";
      case 'w': return "wchar_t";
      case 's': return "short";
      case 't': return "unsigned short";
      case 'i': return "int";
      case 'j': return "unsigned int";
      case 'l': return "long";
      case 'm': return "unsigned long";
      case 'x': return "long long";
      case 'y': return "unsigned long long";
      case 'n': return "__int128";
      case 'o': return "unsigned __int128";
      case 'f': return "float";
      case 'd': return "double";
      case 'e': return "long double";
      default: return {};
    }
  }

  Id Parameter() {
    const auto reference = Take("R") ? "&" : Take("O") ? "&&" : "";
    const auto start = rest;
    // Qualifiers belong to the type immediately to their right. Traverse
    // the consumed prefix backwards to print pointer levels in source order.
    bool pointer = false;
    for (;;) {
      const bool is_volatile = Take("V");
      const bool is_const = Take("K");
      if (!pointer && !*reference && (is_const || is_volatile)) return none;
      if (!Take("P")) break;
      pointer = true;
    }
    if (rest.empty() || (rest.front() == 'v' && !pointer)) return none;
    const auto prefix = start.substr(0, start.size() - rest.size());
    Id type;
    if (const auto builtin = Builtin(rest.front()); !builtin.empty()) {
      type = Add(none, Kind::kBuiltin, builtin);
      rest.remove_prefix(1);
    } else if (rest.starts_with('S') && !rest.starts_with("St")) {
      type = Substitution();
      if (type == none) return none;
      if (parts[type].kind == Kind::kReference && (pointer || *reference)) return none;
      if (parts[type].kind == Kind::kQualified) {
        if ((!pointer && !*reference) || (!prefix.empty() && prefix.back() != 'P')) return none;
        const auto& base = parts[parts[type].parent];
        if (!pointer && base.kind == Kind::kBuiltin && base.text == "void") return none;
      }
    } else {
      type = Name(Take("N"), false);
      if (type == none) return none;
    }
    // A complete cv group forms one substitution, not one per qualifier.
    for (auto n = prefix.size(); n;) {
      const char code = prefix[--n];
      if (code == 'P') type = Add(type, Kind::kPointer, "*");
      else if (code == 'K' && n && prefix[n - 1] == 'V') {
        --n;
        type = Add(type, Kind::kQualified, " const volatile");
      } else type = Add(type, Kind::kQualified, code == 'K' ? " const" : " volatile");
    }
    return *reference ? Add(type, Kind::kReference, reference) : type;
  }
};
}  // namespace

std::optional<std::string> ItaniumFunctionSpelling(std::string_view symbol) {
  Encoding input{symbol};
  if (!input.Take("_Z")) return {};
  const bool nested = input.Take("N");
  const bool is_volatile = nested && input.Take("V");
  const bool is_const = nested && input.Take("K");
  const auto reference = nested && input.Take("R") ? " &" : nested && input.Take("O") ? " &&" : "";
  const auto name = input.Name(nested, true, is_const || is_volatile || *reference);
  if (name == Encoding::none || input.rest.empty()) return {};
  std::vector<Encoding::Id> parameters;
  if (input.rest != "v") {
    for (;;) {
      if (input.Take("z")) {
        if (!input.rest.empty()) return {};
        parameters.push_back(input.Add(Encoding::none, Encoding::Kind::kBuiltin, "..."));
        break;
      }
      const auto type = input.Parameter();
      if (type == Encoding::none) return {};
      parameters.push_back(type);
      if (input.rest.empty()) break;
    }
  }
  std::string out;
  std::vector<Encoding::Id> path;
  input.Append(out, name, path);
  out += '(';
  for (auto type : parameters) {
    if (out.back() != '(') out += ", ";
    input.Append(out, type, path);
  }
  out += ')';
  if (is_const) out += " const";
  if (is_volatile) out += " volatile";
  out += reference;
  return out;
}
}  // namespace abcd::artifact

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/artifact/itanium_name.h"

#include <algorithm>
#include <charconv>

namespace abcd::artifact {
namespace {
// Itanium C++ ABI §5.1. Consume only simple names and non-recursive
// declarators. No expansion of numbered substitutions or vendor suffixes.
struct Encoding {
  std::string_view rest;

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

  bool Name(std::string& out, bool nested, bool function, bool qualified = false) {
    const bool standard = Take("St");
    if (standard) out += "std::";
    auto last = Identifier();
    if (last.empty()) return false;
    out += last;
    if (!nested) return true;
    bool scoped = standard;
    while (!Take("E")) {
      out += "::";
      if (function && !qualified) {
        const bool destructor = Take("D0") || Take("D1") || Take("D2");
        if (destructor || Take("C1") || Take("C2") || Take("C3")) {
          if (destructor) out += '~';
          out += last;
          return Take("E") && (!destructor || rest == "v");
        }
      }
      last = Identifier();
      if (last.empty()) return false;
      out += last;
      scoped = true;
    }
    return scoped;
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

  bool Parameter(std::string& out) {
    const auto reference = Take("R") ? "&" : Take("O") ? "&&" : "";
    const auto start = rest;
    // Qualifiers belong to the type immediately to their right. Traverse
    // the consumed prefix backwards to print pointer levels in source order.
    bool pointer = false;
    for (;;) {
      const bool is_volatile = Take("V");
      const bool is_const = Take("K");
      if (!pointer && !*reference && (is_const || is_volatile)) return false;
      if (!Take("P")) break;
      pointer = true;
    }
    if (rest.empty() || (rest.front() == 'v' && !pointer)) return false;
    const auto prefix = start.substr(0, start.size() - rest.size());
    if (const auto builtin = Builtin(rest.front()); !builtin.empty()) {
      out += builtin;
      rest.remove_prefix(1);
    } else if (!Name(out, Take("N"), false)) {
      return false;
    }
    for (auto it = prefix.rbegin(); it != prefix.rend(); ++it)
      out += *it == 'P' ? "*" : *it == 'K' ? " const" : " volatile";
    out += reference;
    return true;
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
  std::string out;
  if (!input.Name(out, nested, true, is_const || is_volatile || *reference) || input.rest.empty()) return {};
  out += '(';
  if (input.rest != "v") {
    for (;;) {
      if (input.Take("z")) {
        if (!input.rest.empty()) return {};
        out += "...";
        break;
      }
      if (!input.Parameter(out)) return {};
      if (input.rest.empty()) break;
      out += ", ";
    }
  }
  out += ')';
  if (is_const) out += " const";
  if (is_volatile) out += " volatile";
  out += reference;
  return out;
}
}  // namespace abcd::artifact

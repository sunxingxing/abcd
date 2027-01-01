// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/artifact/itanium_name.h"

#include <algorithm>
#include <charconv>
#include <map>
#include <vector>

namespace abcd::artifact {
namespace {
struct OperatorName {
  std::string_view code;
  std::string_view spelling;
};
constexpr OperatorName operators[]{
    {"nw", "operator new"}, {"na", "operator new[]"}, {"dl", "operator delete"},
    {"da", "operator delete[]"}, {"aw", "operator co_await"},
    {"ps", "operator+"}, {"ng", "operator-"}, {"ad", "operator&"}, {"de", "operator*"},
    {"co", "operator~"}, {"pl", "operator+"}, {"mi", "operator-"}, {"ml", "operator*"},
    {"dv", "operator/"}, {"rm", "operator%"}, {"an", "operator&"}, {"or", "operator|"},
    {"eo", "operator^"}, {"aS", "operator="}, {"pL", "operator+="}, {"mI", "operator-="},
    {"mL", "operator*="}, {"dV", "operator/="}, {"rM", "operator%="}, {"aN", "operator&="},
    {"oR", "operator|="}, {"eO", "operator^="}, {"ls", "operator<<"}, {"rs", "operator>>"},
    {"lS", "operator<<="}, {"rS", "operator>>="}, {"eq", "operator=="}, {"ne", "operator!="},
    {"lt", "operator<"}, {"gt", "operator>"}, {"le", "operator<="}, {"ge", "operator>="},
    {"ss", "operator<=>"}, {"nt", "operator!"}, {"aa", "operator&&"}, {"oo", "operator||"},
    {"pp", "operator++"}, {"mm", "operator--"}, {"cm", "operator,"}, {"pm", "operator->*"},
    {"pt", "operator->"}, {"cl", "operator()"}, {"ix", "operator[]"}};
static_assert([] {
  for (const auto& op : operators)
    if (op.code.size() != 2 || std::ranges::count(operators, op.code, &OperatorName::code) != 1) return false;
  return true;
}());

// Itanium C++ ABI §5.1. A component refers only to an earlier prefix.
// Keep the substitution order separate from the unnumbered components.
struct Encoding {
  std::string_view rest;
  enum class Kind { kName, kBuiltin, kFunction, kDestructor, kLiteral, kStandard, kQualified, kPointer, kReference };
  using Id = std::size_t;
  static constexpr Id none = std::string_view::npos;
  struct Part {
    Id parent;
    Kind kind;
    std::string_view text;
    std::string_view tags;
    auto operator<=>(const Part&) const = default;
  };
  std::vector<Part> parts;
  std::map<Part, Id> identities;
  std::vector<Id> substitutions;
  Id conversion = none;

  Id Add(Id parent, Kind kind, std::string_view text, std::string_view tags = {}) {
    const Part part{parent, kind, text, tags};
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
                                  part.kind == Kind::kDestructor || part.kind == Kind::kLiteral)) out += "::";
      if (part.kind == Kind::kDestructor) out += '~';
      if (part.kind == Kind::kLiteral) out += "operator\"\" ";
      out += part.text;
      if (!part.tags.empty()) {
        Encoding tags{part.tags};
        while (tags.Take("B")) {
          out += "[abi:";
          out += tags.Identifier();
          out += ']';
        }
      }
      path.pop_back();
    }
  }

  bool Take(std::string_view token) {
    if (!rest.starts_with(token)) return false;
    rest.remove_prefix(token.size());
    return true;
  }

  bool Offset() {
    const bool negative = Take("n");
    if (Take("0")) return !negative && Take("_");
    const auto digits = rest.find_first_not_of("0123456789");
    if (!digits || digits == rest.npos) return false;
    rest.remove_prefix(digits);
    return Take("_");
  }

  bool CallOffset() {
    if (Take("h")) return Offset();
    return Take("v") && Offset() && Offset();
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
      auto name = Identifier();
      const bool special = name.empty();
      const bool literal = special && function && !qualified && Take("li");
      if (literal) {
        name = Identifier();
      } else if (special && function) {
        // Conversion targets use the same type dictionary as parameters.
        // Only a function component may introduce a conversion, so type
        // names cannot recurse back into this case.
        if (nested && scope != none && Take("cv")) {
          conversion = Parameter();
          if (conversion == none || !Take("E") || rest != "v") return none;
          return Add(scope, Kind::kFunction, "operator ");
        }
        const auto op = std::ranges::find(operators, rest.substr(0, 2), &OperatorName::code);
        if (op == std::end(operators)) return none;
        name = op->spelling;
        rest.remove_prefix(2);
      }
      if (name.empty()) return none;
      const auto start = rest;
      while (Take("B"))
        if (Identifier().empty()) return none;
      const auto tags = start.substr(0, start.size() - rest.size());
      const bool final = !nested || Take("E");
      if ((final && nested && scope == none) || (special && !final)) return none;
      const auto kind = literal ? Kind::kLiteral : final && function ? Kind::kFunction : Kind::kName;
      scope = Add(scope, kind, name, tags);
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

  // These complete standard abbreviations and builtins never consume
  // substitution numbers. A pointer or qualification wrapping one does.
  Id ShortType() {
    if (Take("Ds")) return Add(none, Kind::kBuiltin, "char16_t");
    if (Take("Di")) return Add(none, Kind::kBuiltin, "char32_t");
    if (Take("Du")) return Add(none, Kind::kBuiltin, "char8_t");
    if (Take("Dn")) return Add(none, Kind::kBuiltin, "decltype(nullptr)");
    if (Take("Ss")) return Add(none, Kind::kStandard, "std::string");
    if (Take("Si")) return Add(none, Kind::kStandard, "std::istream");
    if (Take("So")) return Add(none, Kind::kStandard, "std::ostream");
    if (Take("Sd")) return Add(none, Kind::kStandard, "std::iostream");
    return none;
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
    } else if (const auto abbreviated = ShortType(); abbreviated != none) {
      type = abbreviated;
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
  std::string_view thunk;
  if (input.Take("T")) {
    const bool covariant = input.Take("c");
    const bool dynamic = input.rest.starts_with('v');
    if (!input.CallOffset() || (covariant && !input.CallOffset()) || !input.rest.starts_with('N')) return {};
    thunk = covariant ? "covariant return thunk to " : dynamic ? "virtual thunk to " : "non-virtual thunk to ";
  }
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
  std::string out(thunk);
  std::vector<Encoding::Id> path;
  input.Append(out, name, path);
  if (input.conversion != Encoding::none) input.Append(out, input.conversion, path);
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

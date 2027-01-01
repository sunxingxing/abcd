// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/artifact/itanium_name.h"

#include <algorithm>
#include <charconv>
#include <deque>
#include <map>
#include <utility>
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

struct StandardClass {
  std::string_view code;
  std::string_view alias;
  std::string_view specialization;
  std::string_view primary;
};
constexpr StandardClass standard_classes[]{
    {"Ss", "std::string", "std::basic_string<char, std::char_traits<char>, std::allocator<char> >", "basic_string"},
    {"Si", "std::istream", "std::basic_istream<char, std::char_traits<char> >", "basic_istream"},
    {"So", "std::ostream", "std::basic_ostream<char, std::char_traits<char> >", "basic_ostream"},
    {"Sd", "std::iostream", "std::basic_iostream<char, std::char_traits<char> >", "basic_iostream"}};
static_assert([] {
  for (const auto& type : standard_classes) {
    if (type.code.size() != 2 || !type.code.starts_with('S') ||
        std::ranges::count(standard_classes, type.code, &StandardClass::code) != 1 ||
        !type.specialization.starts_with("std::") || !type.specialization.substr(5).starts_with(type.primary))
      return false;
  }
  return true;
}());

struct MethodQualifiers {
  enum class Reference { kNone, kLvalue, kRvalue };
  bool is_const = false;
  bool is_volatile = false;
  Reference reference = Reference::kNone;
  auto operator<=>(const MethodQualifiers&) const = default;
};

// Itanium C++ ABI §5.1. A component refers only to earlier components.
// Keep the substitution order separate from the unnumbered components.
struct Encoding {
  std::string_view rest;
  enum class Kind {
    kName, kBuiltin, kFunction, kDestructor, kLiteral, kStandard, kQualified, kPointer, kReference,
    kTemplate, kStandardTemplate, kArgument, kInstance, kValue, kCast, kPack, kArray, kMemberPointer,
    kConstructorTemplate, kOperatorTemplate, kFunctionInstance, kParameter, kSignature, kCSignature,
    kLambda, kMemberLambda, kUnnamed, kPackParameter, kPackQualified, kPackReference,
    kExpansion, kEmptyArguments, kLocalScope
  };
  static bool PackPattern(Kind kind) {
    return kind == Kind::kPackParameter || kind == Kind::kPackQualified || kind == Kind::kPackReference;
  }
  static bool Closure(Kind kind) {
    return kind == Kind::kLambda || kind == Kind::kMemberLambda;
  }
  static bool ClassType(Kind kind) {
    return kind == Kind::kName || kind == Kind::kUnnamed || kind == Kind::kInstance ||
           kind == Kind::kStandard || Closure(kind);
  }
  static bool Signature(Kind kind) {
    return kind == Kind::kSignature || kind == Kind::kCSignature;
  }
  static bool Postfix(Kind kind) {
    return Signature(kind) || kind == Kind::kArray;
  }
  using Id = std::size_t;
  static constexpr Id none = std::string_view::npos;
  struct Part {
    Id parent;
    Kind kind;
    std::string_view text;
    std::string_view tags;
    Id child;
    bool postfix_declarator;
    MethodQualifiers method;
    auto operator<=>(const Part&) const = default;
  };
  // Generated ordinal labels back string views in the component table.
  // Map nodes remain stable until this encoding is discarded.
  std::map<std::pair<Kind, std::size_t>, std::string> labels;
  std::vector<Part> parts;
  std::map<Part, Id> identities;
  std::vector<Id> substitutions;
  std::vector<Id> function_arguments;
  std::map<Id, Id> expansions;
  Id conversion = none;
  Id local_scope = none;
  bool clone_const_destructor = false;

  bool EmptyExpansion(Id type) const {
    return parts[type].kind == Kind::kExpansion && parts[parts[type].child].child == none;
  }

  Id Add(Id parent, Kind kind, std::string_view text, std::string_view tags = {}, Id child = none,
         MethodQualifiers method = {}) {
    // An empty expansion contributes no comma but remains part of the
    // encoded signature, distinct from an ordinary empty parameter list.
    if (kind == Kind::kArgument && EmptyExpansion(child) &&
        (parent == none || parts[parent].kind == Kind::kEmptyArguments)) kind = Kind::kEmptyArguments;
    const bool declarator = Postfix(kind) ||
        (kind == Kind::kParameter && parts[child].postfix_declarator) ||
        ((kind == Kind::kPointer || kind == Kind::kReference || kind == Kind::kQualified ||
          (kind == Kind::kMemberPointer && parent != none)) &&
         parts[parent].postfix_declarator);
    const Part part{parent, kind, text, tags, child, declarator, method};
    const auto [it, added] = identities.try_emplace(part, parts.size());
    if (added) {
      parts.push_back(part);
      if (((Postfix(kind) || kind == Kind::kMemberPointer) && parent != none) || kind == Kind::kName ||
          kind == Kind::kUnnamed || (Closure(kind) && !text.empty()) ||
          PackPattern(kind) || kind == Kind::kExpansion ||
          kind == Kind::kQualified || kind == Kind::kPointer ||
          kind == Kind::kReference || kind == Kind::kTemplate || kind == Kind::kInstance ||
          kind == Kind::kConstructorTemplate || kind == Kind::kOperatorTemplate || kind == Kind::kParameter)
        substitutions.push_back(it->second);
    }
    return it->second;
  }

  // S uses uppercase base 36. T uses decimal. Both omit the first
  // index and encode the second as zero.
  Id Index(std::size_t size, int radix) {
    if (Take("_")) return size ? 0 : none;
    if (rest.empty() || (rest.starts_with('0') && !rest.starts_with("0_"))) return none;
    std::size_t index{};
    const auto end = rest.data() + rest.size();
    const auto [next, error] = std::from_chars(rest.data(), end, index, radix);
    if (error != std::errc{} || next == end || *next != '_' || index >= size || index + 1 >= size ||
        std::any_of(rest.data(), next, [](char c) { return c >= 'a' && c <= 'z'; })) return none;
    rest = std::string_view(next + 1, end);
    return index + 1;
  }

  Id Substitution() {
    if (!Take("S")) return none;
    const auto index = Index(substitutions.size(), 36);
    return index == none ? none : substitutions[index];
  }

  Id ParameterType() {
    const auto start = rest;
    if (!Take("T")) return none;
    const auto index = Index(function_arguments.size(), 10);
    if (index == none || parts[function_arguments[index]].kind == Kind::kValue ||
        parts[function_arguments[index]].kind == Kind::kPack) return none;
    // Keep the encoded identity even when two parameters expand to the
    // same type. Each parameter can acquire its own substitution number.
    return Add(none, Kind::kParameter, start.substr(0, start.size() - rest.size()), {}, function_arguments[index]);
  }

  struct Visit {
    Id id;
    bool after_parent;
    std::string_view token{};
  };

  // Build from the name outwards. A parameter list binds more tightly
  // than a pointer, including when a callback returns another callback.
  void Declarator(Id id, std::string_view name, std::vector<Visit>& path) const {
    std::deque<Visit> plan;
    if (!name.empty()) plan.push_back({none, false, name});
    bool group = false;
    bool separate_prefix = false;
    // Qualifying an array qualifies its element, through every dimension.
    // Keep the original type graph intact for numbered substitutions.
    std::string_view element_cv;
    auto qualify = [&](std::string_view cv) {
      element_cv = element_cv.empty() || element_cv == cv ? cv : " const volatile";
    };
    while (parts[id].postfix_declarator) {
      const auto& part = parts[id];
      if (part.kind == Kind::kParameter) {
        id = part.child;
        continue;
      }
      if (part.kind == Kind::kQualified &&
          (!element_cv.empty() || parts[Resolved(part.parent)].kind == Kind::kArray)) {
        qualify(part.text);
        id = part.parent;
        continue;
      }
      if (Postfix(part.kind)) {
        if (group) {
          plan.push_front({none, false, "("});
          plan.push_back({none, false, ")"});
        }
        if (part.kind == Kind::kArray) {
          plan.push_back({none, false, group ? " [" : "["});
          if (part.child != none) plan.push_back({part.child, false});
          else if (!part.text.empty()) plan.push_back({none, false, part.text});
          plan.push_back({none, false, "]"});
        } else {
          plan.push_back({none, false, "("});
          if (part.child != none) plan.push_back({part.child, false});
          plan.push_back({none, false, ")"});
          if (!part.text.empty()) plan.push_back({none, false, part.text});
          if (part.method.is_const) plan.push_back({none, false, " const"});
          if (part.method.is_volatile) plan.push_back({none, false, " volatile"});
          switch (part.method.reference) {
            case MethodQualifiers::Reference::kNone: break;
            case MethodQualifiers::Reference::kLvalue: plan.push_back({none, false, " &"}); break;
            case MethodQualifiers::Reference::kRvalue: plan.push_back({none, false, " &&"}); break;
          }
        }
        separate_prefix = part.kind == Kind::kArray;
        group = false;
      } else {
        if (separate_prefix || (part.kind == Kind::kQualified && !name.empty() && plan.size() == 1))
          plan.push_front({none, false, " "});
        separate_prefix = part.kind == Kind::kMemberPointer;
        if (!element_cv.empty()) {
          plan.push_front({none, false, element_cv});
          element_cv = {};
        }
        plan.push_front({none, false, part.text});
        if (part.kind == Kind::kMemberPointer) plan.push_front({part.child, false});
        group = true;
      }
      id = part.kind == Kind::kReference && part.child != none ? part.child : part.parent;
    }
    path.insert(path.end(), plan.rbegin(), plan.rend());
    path.push_back({none, false, " "});
    if (!element_cv.empty()) {
      if (parts[id].kind == Kind::kQualified) {
        qualify(parts[id].text);
        id = parts[id].parent;
      }
      path.push_back({none, false, element_cv});
    }
    path.push_back({id, false});
  }

  void Append(std::string& out, Id id, std::vector<Visit>& path, std::string_view name = {}) const {
    path.clear();
    path.push_back({id, false});
    while (!path.empty()) {
      const auto [current, after_parent, token] = path.back();
      path.pop_back();
      if (!token.empty()) {
        out += token;
        continue;
      }
      if (current == none) {
        if (out.back() == '>') out += ' ';
        out += '>';
        continue;
      }
      const auto& part = parts[current];
      if (part.kind == Kind::kEmptyArguments) continue;
      if (part.kind == Kind::kExpansion) {
        if (const auto list = expansions.at(current); list != none) path.push_back({list, false});
        continue;
      }
      if (part.kind == Kind::kCast) {
        out += '(';
        path.push_back({none, false, ")"});
        path.push_back({part.child, false});
        continue;
      }
      if (part.postfix_declarator) {
        Declarator(current, name, path);
        name = {};
        continue;
      }
      if (part.kind == Kind::kPack) {
        if (part.child != none) path.push_back({part.child, false});
        continue;
      }
      if (part.kind == Kind::kParameter) {
        path.push_back({part.child, false});
        continue;
      }
      if (!after_parent && part.parent != none) {
        path.push_back({current, true});
        const bool collapsed = part.kind == Kind::kReference && part.child != none;
        path.push_back({collapsed ? part.child : part.parent, false});
        continue;
      }
      if (Closure(part.kind)) {
        if (part.parent != none && parts[part.parent].kind != Kind::kLocalScope) out += "::";
        out += "{lambda(";
        path.push_back({none, false, part.text});
        if (part.child != none) path.push_back({part.child, false});
        continue;
      }
      if (part.kind == Kind::kMemberPointer) {
        out += ' ';
        path.push_back({none, false, part.text});
        path.push_back({part.child, false});
        continue;
      }
      if (part.kind == Kind::kInstance || part.kind == Kind::kFunctionInstance || part.kind == Kind::kArgument) {
        if (part.kind != Kind::kArgument) {
          if (out.back() == '<') out += ' ';
          out += '<';
          path.push_back({none, false});
        } else if (EmptyExpansion(part.child)) continue;
        else if (part.parent != none && parts[part.parent].kind != Kind::kEmptyArguments &&
                   (parts[part.child].kind != Kind::kPack || parts[part.child].child != none)) out += ", ";
        path.push_back({part.child, false});
        continue;
      }
      if (part.parent != none && parts[part.parent].kind != Kind::kLocalScope &&
                                 (part.kind == Kind::kName || part.kind == Kind::kUnnamed ||
                                  part.kind == Kind::kFunction ||
                                  part.kind == Kind::kDestructor || part.kind == Kind::kLiteral ||
                                  part.kind == Kind::kTemplate || part.kind == Kind::kStandardTemplate ||
                                  part.kind == Kind::kConstructorTemplate || part.kind == Kind::kOperatorTemplate))
        out += "::";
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

  bool TemplatePrefix(Id id) const {
    return parts[id].kind == Kind::kTemplate || parts[id].kind == Kind::kStandardTemplate ||
           parts[id].kind == Kind::kConstructorTemplate || parts[id].kind == Kind::kOperatorTemplate;
  }

  Id TemplateUse(Id id) {
    if (id == none || !TemplatePrefix(id)) return id;
    if (parts[id].kind == Kind::kConstructorTemplate || parts[id].kind == Kind::kOperatorTemplate) return none;
    return Take("I") ? id : none;
  }

  // An abbreviation can introduce a complete class, or just its primary
  // template. Neither consumes a numbered slot on its own.
  Id SubstitutedType(std::string_view* special_member = nullptr) {
    if (Take("Sa")) return TemplateUse(Add(Add(none, Kind::kStandard, "std"), Kind::kStandardTemplate, "allocator"));
    if (Take("Sb")) return TemplateUse(Add(Add(none, Kind::kStandard, "std"), Kind::kStandardTemplate, "basic_string"));
    for (const auto& type : standard_classes) {
      if (!Take(type.code)) continue;
      // A constructor or destructor names the primary class, not its
      // typedef. Expanding the owner must not introduce numbered types.
      if (special_member && (rest.starts_with('C') || rest.starts_with('D'))) {
        *special_member = type.primary;
        return Add(none, Kind::kStandard, type.specialization);
      }
      return Add(none, Kind::kStandard, type.alias);
    }
    return TemplateUse(Substitution());
  }

  std::string_view UnnamedLabel(Kind kind) {
    std::size_t ordinal = 1;
    if (!Take("_")) {
      if (rest.empty() || (rest.starts_with('0') && !rest.starts_with("0_"))) return {};
      const auto end = rest.data() + rest.size();
      const auto [next, error] = std::from_chars(rest.data(), end, ordinal);
      if (error != std::errc{} || next == end || *next != '_' || ordinal > none - 2) return {};
      rest = std::string_view(next + 1, end);
      ordinal += 2;
    }
    auto [it, added] = labels.try_emplace(std::pair{kind, ordinal});
    if (added) it->second = (Closure(kind) ? ")#" : "{unnamed type#") + std::to_string(ordinal) + "}";
    return it->second;
  }

  Id Name(bool nested, bool function, bool qualified, Id scope = none) {
    std::string_view special_member;
    const bool local = function && local_scope != none;
    if (local && scope == none && (!nested || rest.starts_with('S'))) return none;
    if (scope == none) {
      if (Take("St")) {
        scope = Add(none, Kind::kStandard, "std");
      } else if (nested && rest.starts_with('S')) {
        scope = SubstitutedType(&special_member);
        if (scope == none || TemplatePrefix(scope)) return scope;
        if (!ClassType(parts[scope].kind)) return none;
      }
    }
    for (;;) {
      if (nested && scope != none && function && (!qualified || clone_const_destructor)) {
        const bool destructor = Take("D0") || Take("D1") || Take("D2");
        if (destructor || (!qualified && (Take("C1") || Take("C2") || Take("C3")))) {
          const auto owner = parts[scope].kind == Kind::kInstance ? parts[scope].parent : scope;
          if (special_member.empty()) {
            if (parts[owner].kind != Kind::kName && parts[owner].kind != Kind::kUnnamed &&
                !TemplatePrefix(owner)) return none;
            special_member = parts[owner].text;
          }
          if (!destructor && Take("I"))
            return Add(scope, Kind::kConstructorTemplate, special_member);
          if (!Take("E") || (destructor && !rest.starts_with('v'))) return none;
          return Add(scope, destructor ? Kind::kDestructor : Kind::kFunction, special_member);
        }
      }
      // In a nested name M marks a member initializer. In type position
      // it still starts a pointer to member.
      const bool member = nested && scope != none && Take("M");
      if (Take("Ul")) {
        if (function && !nested) return none;
        return Add(local && scope == none ? local_scope : scope,
                   member ? Kind::kMemberLambda : Kind::kLambda, {});
      }
      if (member) return none;
      const bool unnamed = Take("Ut");
      auto name = unnamed ? UnnamedLabel(Kind::kUnnamed) : Identifier();
      if (unnamed && (name.empty() || rest.starts_with('I'))) return none;
      const bool special = name.empty();
      const bool literal = special && function && !qualified && Take("li");
      if (literal) {
        name = Identifier();
      } else if (special && function) {
        // Conversion targets use the same type dictionary as parameters.
        // Only a function component may introduce a conversion, so type
        // names cannot recurse back into this case.
        if (nested && scope != none && Take("cv")) {
          conversion = Parse({});
          if (conversion == none || !Take("E") || !rest.starts_with('v')) return none;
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
      if (!literal && Take("I")) {
        if (local && scope == none) return none;
        return Add(scope, special ? Kind::kOperatorTemplate : Kind::kTemplate, name, tags);
      }
      const bool final = !nested || Take("E");
      if (unnamed && final && function) return none;
      if ((final && nested && scope == none) || (special && !final)) return none;
      const auto kind = unnamed ? Kind::kUnnamed : literal ? Kind::kLiteral :
                        final && function ? Kind::kFunction : Kind::kName;
      scope = Add(local && scope == none ? local_scope : scope, kind, name, tags);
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
    return none;
  }

  Id DecimalValue(Id cast, bool unsigned_type, std::string_view suffix = {}) {
    const bool negative = Take("n");
    if (negative && unsigned_type) return none;
    const auto length = rest.find_first_not_of("0123456789");
    if (!length || length == rest.npos || rest[length] != 'E' ||
        (rest.front() == '0' && (negative || length != 1))) return none;
    const auto digits = rest.substr(0, length);
    rest.remove_prefix(length + 1);
    auto prefix = cast == none ? none : Add(none, Kind::kCast, {}, {}, cast);
    if (negative) prefix = Add(prefix, Kind::kValue, "-");
    const auto number = Add(prefix, Kind::kValue, digits);
    return suffix.empty() ? number : Add(number, Kind::kValue, suffix);
  }

  Id IntegralArgument() {
    if (Take("b0E")) return Add(none, Kind::kValue, "false");
    if (Take("b1E")) return Add(none, Kind::kValue, "true");
    if (rest.empty()) return none;
    if (rest.starts_with("Ds") || rest.starts_with("Di") || rest.starts_with("Du"))
      return DecimalValue(ShortType(), true);
    std::string_view suffix;
    switch (rest.front()) {
      case 'a': case 'c': case 'h': case 's': case 't': case 'w': {
        const auto code = rest.front();
        rest.remove_prefix(1);
        return DecimalValue(Add(none, Kind::kBuiltin, Builtin(code)), code == 'h' || code == 't');
      }
      case 'i': break;
      case 'j': suffix = "u"; break;
      case 'l': suffix = "l"; break;
      case 'm': suffix = "ul"; break;
      case 'x': suffix = "ll"; break;
      case 'y': suffix = "ull"; break;
      default: return none;
    }
    rest.remove_prefix(1);
    return DecimalValue(none, suffix.starts_with('u'), suffix);
  }

  struct Frame {
    bool function = false;
    bool nested = false;
    bool qualified = false;
    bool result = false;
    enum class ArgumentForm { kType, kNamedLiteral, kScopedValue };
    ArgumentForm form = ArgumentForm::kType;
    bool declares_auto = false;
    bool member_type = false;
    bool parameter = false;
    std::string_view reference{};
    std::string_view prefix{};
    Id primary = none;
    Id arguments = none;
    Id return_type = none;
    Id owner = none;
  };

  Id Resolved(Id type) const {
    if (parts[type].kind == Kind::kParameter) type = parts[type].child;
    return type;
  }

  bool InvalidResult(Id type) const {
    type = Resolved(type);
    if (parts[type].kind == Kind::kQualified) type = Resolved(parts[type].parent);
    return Postfix(parts[type].kind);
  }

  Id ArrayBound() {
    const auto start = rest;
    Id value = none;
    if (Take("T")) {
      const auto index = Index(function_arguments.size(), 10);
      if (index == none || parts[function_arguments[index]].kind != Kind::kValue) return none;
      value = function_arguments[index];
      for (auto id = value; id != none && parts[id].kind == Kind::kValue; id = parts[id].parent)
        if (parts[id].text == "-") return none;
    } else {
      const auto digits = rest.find_first_not_of("0123456789");
      if (digits == rest.npos || (digits > 1 && rest.front() == '0')) return none;
      rest.remove_prefix(digits);
    }
    const auto bound = start.substr(0, start.size() - rest.size());
    if (!Take("_")) return none;
    return Add(none, Kind::kArray, bound, {}, value);
  }

  Id StartType(Frame& frame, bool allow_top_qualifiers_and_void) {
    if (frame.parameter && Take("Dp")) return PackExpansion();
    frame.reference = Take("R") ? "&" : Take("O") ? "&&" : "";
    const auto start = rest;
    // Qualifiers belong to the type immediately to their right. Traverse
    // the consumed prefix backwards to print pointer levels in source order.
    bool pointer = false;
    for (;;) {
      const bool is_volatile = Take("V");
      const bool is_const = Take("K");
      if (!allow_top_qualifiers_and_void && !pointer && frame.reference.empty() && (is_const || is_volatile)) return none;
      if (!Take("P")) break;
      pointer = true;
    }
    const bool allow_void = pointer || (allow_top_qualifiers_and_void && frame.reference.empty());
    if (rest.empty() || (rest.front() == 'v' && !allow_void)) return none;
    frame.prefix = start.substr(0, start.size() - rest.size());
    const bool qualified_base = !frame.prefix.empty() && frame.prefix.back() != 'P';
    if (Take("M")) return Add(none, Kind::kMemberPointer, "::*");
    if (Take("A")) return ArrayBound();
    const bool no_throw = Take("Do");
    if (Take("F")) {
      frame.member_type = frame.member_type && !pointer && frame.reference.empty();
      if (qualified_base && !frame.member_type) return none;
      MethodQualifiers method;
      if (qualified_base) {
        method.is_const = frame.prefix.ends_with('K');
        method.is_volatile = frame.prefix.starts_with('V');
        frame.prefix = {};
      }
      // The incomplete signature has no result and takes no substitution slot.
      return Add(none, Take("Y") ? Kind::kCSignature : Kind::kSignature,
                 no_throw ? " noexcept" : "", {}, none, method);
    }
    if (no_throw) return none;
    if (const auto builtin = Builtin(rest.front()); !builtin.empty()) {
      rest.remove_prefix(1);
      return Add(none, Kind::kBuiltin, builtin);
    }
    if (const auto abbreviated = ShortType(); abbreviated != none) return abbreviated;
    if (rest.starts_with('T') || (rest.starts_with('S') && !rest.starts_with("St"))) {
      const auto type = rest.starts_with('T') ? ParameterType() : SubstitutedType();
      if (type == none || (qualified_base && Signature(parts[Resolved(type)].kind))) return none;
      if (PackPattern(parts[type].kind)) return none;
      if (parts[type].kind == Kind::kExpansion)
        return frame.parameter && frame.prefix.empty() && frame.reference.empty() ? type : none;
      const auto& target = parts[Resolved(type)];
      if (target.method != MethodQualifiers{} && (!frame.member_type || pointer || !frame.reference.empty()))
        return none;
      if (parts[type].kind == Kind::kParameter) {
        const auto& bound = parts[parts[type].child];
        const auto& base = bound.kind == Kind::kQualified ? parts[bound.parent] : bound;
        if (!allow_void && base.kind == Kind::kBuiltin && base.text == "void") return none;
        if (bound.kind == Kind::kReference && !frame.prefix.empty()) return none;
        if (bound.kind == Kind::kQualified && !frame.prefix.empty() && frame.prefix.back() != 'P') return none;
        return type;
      }
      if (parts[type].kind == Kind::kReference && (pointer || !frame.reference.empty() || !frame.prefix.empty()))
        return none;
      if (parts[type].kind == Kind::kQualified) {
        if ((!allow_top_qualifiers_and_void && !pointer && frame.reference.empty()) ||
            (!frame.prefix.empty() && frame.prefix.back() != 'P')) return none;
        const auto& base = parts[parts[type].parent];
        if (!pointer && !frame.reference.empty() && base.kind == Kind::kBuiltin && base.text == "void") return none;
      }
      return type;
    }
    frame.nested = Take("N");
    return Name(frame.nested, false, false);
  }

  Id FinishType(const Frame& frame, Id type) {
    const auto prefix = frame.prefix;
    // A complete cv group forms one substitution, not one per qualifier.
    for (auto n = prefix.size(); n;) {
      const char code = prefix[--n];
      if (code == 'P') type = Add(type, Kind::kPointer, "*");
      else if (code == 'K' && n && prefix[n - 1] == 'V') {
        --n;
        type = Add(type, Kind::kQualified, " const volatile");
      } else type = Add(type, Kind::kQualified, code == 'K' ? " const" : " volatile");
    }
    if (frame.reference.empty()) return type;
    if (parts[type].kind == Kind::kParameter) {
      const auto& bound = parts[parts[type].child];
      if (bound.kind == Kind::kReference) {
        const auto ref = bound.text == "&" ? bound.text : frame.reference;
        return Add(type, Kind::kReference, ref, {}, bound.parent);
      }
    }
    return Add(type, Kind::kReference, frame.reference);
  }

  // Number the encoded parameter, its wrappers and the expansion itself.
  // Instantiated element types have no place in this substitution order.
  Id PackExpansion() {
    const std::string_view reference = Take("R") ? "&" : Take("O") ? "&&" : "";
    std::string_view prefix;
    if (!reference.empty()) {
      const auto start = rest;
      Take("V");
      Take("K");
      prefix = start.substr(0, start.size() - rest.size());
    }
    Id pattern = none;
    const auto start = rest;
    if (Take("T")) {
      const auto index = Index(function_arguments.size(), 10);
      if (index == none || parts[function_arguments[index]].kind != Kind::kPack) return none;
      pattern = Add(none, Kind::kPackParameter, start.substr(0, start.size() - rest.size()), {},
                    function_arguments[index]);
    } else {
      pattern = Substitution();
      if (pattern == none || !PackPattern(parts[pattern].kind)) return none;
      if (parts[pattern].kind == Kind::kPackQualified && (reference.empty() || !prefix.empty())) return none;
      if (parts[pattern].kind == Kind::kPackReference && !reference.empty()) return none;
    }
    const auto pack = parts[pattern].child;
    if (!prefix.empty()) pattern = Add(pattern, Kind::kPackQualified, prefix, {}, pack);
    if (!reference.empty()) pattern = Add(pattern, Kind::kPackReference, reference, {}, pack);
    const auto expansion = Add(pattern, Kind::kExpansion, {}, {}, pack);
    expansions.try_emplace(expansion, none);
    return expansion;
  }

  bool ExpandParameters(Id expansion, Id& arguments, std::vector<Id>& parameters) {
    Frame pattern;
    const auto pack = parts[expansion].child;
    auto wrapper = parts[expansion].parent;
    if (parts[wrapper].kind == Kind::kPackReference) {
      pattern.reference = parts[wrapper].text;
      wrapper = parts[wrapper].parent;
      if (parts[wrapper].kind == Kind::kPackQualified) pattern.prefix = parts[wrapper].text;
    }
    parameters.clear();
    for (auto list = parts[pack].child; list != none; list = parts[list].parent) {
      auto type = parts[list].child;
      auto frame = pattern;
      if (parts[type].kind == Kind::kValue) return false;
      if (parts[type].kind == Kind::kReference) {
        if (frame.reference.empty()) {
          parameters.push_back(type);
          continue;
        }
        frame.prefix = {};
        if (parts[type].text == "&") frame.reference = "&";
        type = parts[type].parent;
      }
      if (parts[type].kind == Kind::kQualified) {
        const auto existing = parts[type].text;
        const bool cv = existing == " const volatile" || frame.prefix == "VK" ||
            (existing == " const" && frame.prefix == "V") ||
            (existing == " volatile" && frame.prefix == "K");
        frame.prefix = cv ? "VK" : existing == " const" ? "K" : "V";
        type = parts[type].parent;
      }
      if ((parts[type].kind == Kind::kBuiltin && parts[type].text == "void") ||
          (!frame.prefix.empty() && Signature(parts[Resolved(type)].kind))) return false;
      parameters.push_back(FinishType(frame, type));
    }
    for (auto it = parameters.rbegin(); it != parameters.rend(); ++it)
      arguments = Add(arguments, Kind::kArgument, {}, {}, *it);
    return true;
  }

  bool FinishExpansions() {
    std::vector<Id> elements;
    for (auto& [expansion, arguments] : expansions)
      if (!ExpandParameters(expansion, arguments, elements)) return false;
    return true;
  }

  Id FinishClosure(const Frame& frame) {
    const auto prefix = parts[frame.primary];
    const auto suffix = UnnamedLabel(prefix.kind);
    if (suffix.empty()) return none;
    const bool final = !frame.nested || Take("E");
    if (final && (frame.function || (frame.nested && prefix.parent == none))) return none;
    const auto closure = Add(prefix.parent, prefix.kind, suffix, {}, frame.arguments);
    return final ? closure : Name(true, frame.function, frame.qualified, closure);
  }

  // Suspend the containing name at a template prefix. Each completed
  // argument links to the preceding list without copying it. Only the
  // completed class type gets a new substitution number.
  Id Parse(Frame frame) {
    std::vector<Frame> pending;
    auto type = frame.function ? Name(frame.nested, true, frame.qualified) : StartType(frame, frame.result);
    while (type != none) {
      if (Closure(parts[type].kind) && parts[type].text.empty()) {
        frame.primary = type;
        frame.arguments = none;
        const bool variadic = Take("zE");
        if (variadic || Take("vE")) {
          if (variadic)
            frame.arguments = Add(none, Kind::kArgument, {}, {}, Add(none, Kind::kBuiltin, "..."));
          type = FinishClosure(frame);
          continue;
        }
        pending.push_back(frame);
        frame = {.parameter = true};
        type = StartType(frame, false);
        continue;
      }
      if ((Postfix(parts[type].kind) || parts[type].kind == Kind::kMemberPointer) && parts[type].parent == none) {
        frame.primary = type;
        pending.push_back(frame);
        frame = {};
        type = StartType(frame, true);
        continue;
      }
      if (TemplatePrefix(type)) {
        frame.primary = type;
        frame.arguments = none;
        pending.push_back(frame);
      } else {
        type = FinishType(frame, type);
        if (frame.form == Frame::ArgumentForm::kScopedValue) {
          // X sr <owner type> <source-name> E. Only the owner may
          // consume substitution slots. Never evaluate the member.
          if (!ClassType(parts[Resolved(type)].kind)) return none;
          const auto member = Identifier();
          if (member.empty() || !Take("E")) return none;
          type = Add(Add(type, Kind::kValue, "::"), Kind::kValue, member);
        } else if (frame.form == Frame::ArgumentForm::kNamedLiteral) {
          // Only the type enters the substitution table. A literal remains
          // a value even when its type is reused in a later parameter.
          if (parts[type].kind != Kind::kName) return none;
          type = DecimalValue(type, false);
          if (type == none) return none;
        }
        if (pending.empty()) return type;
        auto& outer = pending.back();
        if (parts[outer.primary].kind == Kind::kMemberPointer) {
          // M <class> <type>. Each operand uses the existing substitution
          // rules before the completed member pointer gets its own slot.
          const auto& target = parts[Resolved(type)];
          if (outer.owner == none) {
            if (!ClassType(target.kind)) return none;
            outer.owner = type;
            frame = {.member_type = true};
            type = StartType(frame, true);
            continue;
          }
          const auto& base = target.kind == Kind::kQualified ? parts[Resolved(target.parent)] : target;
          if (base.kind == Kind::kReference || (base.kind == Kind::kBuiltin && base.text == "void")) return none;
          frame = outer;
          pending.pop_back();
          type = Add(type, Kind::kMemberPointer, "::*", {}, frame.owner);
          continue;
        }
        if (parts[outer.primary].kind == Kind::kArray) {
          auto base = Resolved(type);
          if (parts[base].kind == Kind::kQualified) base = Resolved(parts[base].parent);
          const auto& element = parts[base];
          if (Signature(element.kind) || element.kind == Kind::kReference ||
              (element.kind == Kind::kArray && element.text.empty()) ||
              (element.kind == Kind::kBuiltin && element.text == "void")) return none;
          frame = outer;
          pending.pop_back();
          const auto bound = parts[frame.primary];
          type = Add(type, Kind::kArray, bound.text, {}, bound.child);
          continue;
        }
        const bool closure = Closure(parts[outer.primary].kind);
        if (closure || Signature(parts[outer.primary].kind)) {
          bool done = false;
          auto method = parts[outer.primary].method;
          auto finish = [&] {
            if (!closure && outer.member_type && Take("RE")) method.reference = MethodQualifiers::Reference::kLvalue;
            else if (!closure && outer.member_type && Take("OE")) method.reference = MethodQualifiers::Reference::kRvalue;
            else return Take("E");
            return true;
          };
          if (!closure && outer.return_type == none) {
            if (InvalidResult(type)) return none;
            outer.return_type = type;
            if (Take("v")) {
              if (!finish()) return none;
              done = true;
            }
          } else {
            outer.arguments = Add(outer.arguments, Kind::kArgument, {}, {}, type);
            done = finish();
          }
          if (!done && Take("z")) {
            if (!finish()) return none;
            outer.arguments = Add(outer.arguments, Kind::kArgument, {}, {}, Add(none, Kind::kBuiltin, "..."));
            done = true;
          }
          if (!done) {
            frame = {.parameter = true};
            type = StartType(frame, false);
            continue;
          }
          frame = outer;
          pending.pop_back();
          if (closure) {
            type = FinishClosure(frame);
            continue;
          }
          const auto signature = parts[frame.primary];
          type = Add(frame.return_type, signature.kind, signature.text, {}, frame.arguments, method);
          continue;
        }
        outer.arguments = Add(outer.arguments, Kind::kArgument, {}, {}, type);
        if (Take("E")) {
          frame = outer;
          pending.pop_back();
          // A pack is one binding even when it prints many arguments.
          // Its element list shares the ordinary argument representation.
          if (parts[frame.primary].kind == Kind::kPack) {
            type = Add(none, Kind::kPack, {}, {}, frame.arguments);
            frame = {};
            continue;
          }
          const bool final = !frame.nested || Take("E");
          if (frame.declares_auto && !final) return none;
          if (frame.nested && final && parts[frame.primary].parent == none) return none;
          if (frame.function && final) {
            // Only the final function template binds signature parameters.
            // A surrounding class template does not introduce T_ here.
            for (auto list = frame.arguments; list != none; list = parts[list].parent)
              function_arguments.push_back(parts[list].child);
            std::ranges::reverse(function_arguments);
            return Add(frame.primary, Kind::kFunctionInstance, {}, {}, frame.arguments);
          }
          if (parts[frame.primary].kind == Kind::kConstructorTemplate ||
              parts[frame.primary].kind == Kind::kOperatorTemplate) return none;
          type = Add(frame.primary, Kind::kInstance, {}, {}, frame.arguments);
          if (!final) type = Name(true, frame.function, frame.qualified, type);
          continue;
        }
      }
      frame = {};
      // A placeholder parameter declaration describes the following
      // argument. It takes neither a binding nor a substitution slot.
      const bool auto_pack = Take("TpTnDa");
      const bool auto_value = !auto_pack && Take("TnDa");
      if (auto_pack || auto_value) {
        if (!pending.back().function || !rest.starts_with(auto_pack ? 'J' : 'L')) return none;
        pending.back().declares_auto = true;
      }
      if (Take("J")) {
        if (parts[pending.back().primary].kind == Kind::kPack) return none;
        const auto pack = Add(none, Kind::kPack, {});
        if (Take("E")) {
          if (!rest.starts_with('E')) return none;
          type = pack;
          continue;
        }
        pending.push_back({.declares_auto = auto_pack, .primary = pack});
      }
      const bool literal = Take("L");
      if (!literal && pending.back().declares_auto && parts[pending.back().primary].kind == Kind::kPack)
        return none;
      if (literal && !rest.empty() &&
          (rest.front() == 'N' || rest.front() == 'S' || (rest.front() >= '1' && rest.front() <= '9')))
        frame.form = Frame::ArgumentForm::kNamedLiteral;
      else if (!literal && Take("Xsr"))
        frame.form = Frame::ArgumentForm::kScopedValue;
      type = literal && frame.form != Frame::ArgumentForm::kNamedLiteral
          ? IntegralArgument() : StartType(frame, true);
    }
    return none;
  }
};
}  // namespace

std::optional<std::string> ItaniumFunctionSpelling(std::string_view symbol) {
  Encoding input{symbol};
  if (!input.Take("_Z")) return {};
  const std::string_view clone = input.Take("GTt") ? "transaction clone for " :
                                 input.Take("GTn") ? "non-transaction clone for " : "";
  std::string_view thunk;
  if (input.Take("T")) {
    const bool covariant = input.Take("c");
    const bool dynamic = input.rest.starts_with('v');
    if (!input.CallOffset() || (covariant && !input.CallOffset()) || !input.rest.starts_with('N')) return {};
    thunk = covariant ? "covariant return thunk to " : dynamic ? "virtual thunk to " : "non-virtual thunk to ";
  }
  // Z <function encoding> E <entity name> can nest. Keep one dictionary
  // for the whole symbol, but bind template parameters per declaration.
  struct Function {
    Encoding::Id name = Encoding::none, result = Encoding::none, conversion = Encoding::none;
    std::vector<Encoding::Id> parameters;
    bool is_volatile = false, is_const = false;
    std::string_view reference;
  };
  std::size_t depth = 0;
  while (input.Take("Z")) ++depth;
  std::vector<Function> functions;
  for (;;) {
    auto& fn = functions.emplace_back();
    input.function_arguments.clear();
    input.conversion = Encoding::none;
    const bool nested = input.Take("N");
    fn.is_volatile = nested && input.Take("V");
    fn.is_const = nested && input.Take("K");
    fn.reference = nested && input.Take("R") ? " &" : nested && input.Take("O") ? " &&" : "";
    input.clone_const_destructor = !depth && !clone.empty() && fn.is_const &&
                                   !fn.is_volatile && fn.reference.empty();
    fn.name = input.Parse({true, nested, fn.is_const || fn.is_volatile || !fn.reference.empty()});
    if (fn.name == Encoding::none) return {};
    fn.conversion = input.conversion;
    if (input.parts[fn.name].kind == Encoding::Kind::kFunctionInstance &&
        input.parts[input.parts[fn.name].parent].kind != Encoding::Kind::kConstructorTemplate) {
      fn.result = input.Parse({.result = true});
      if (fn.result == Encoding::none || input.InvalidResult(fn.result)) return {};
    }
    if (!input.Take("v")) {
      do {
        if (input.Take("z")) {
          fn.parameters.push_back(input.Add(Encoding::none, Encoding::Kind::kBuiltin, "..."));
          break;
        }
        const auto type = input.Parse({.parameter = true});
        if (type == Encoding::none) return {};
        if (!input.EmptyExpansion(type)) fn.parameters.push_back(type);
      } while (!input.rest.empty() && !(depth && input.rest.starts_with('E')));
    }
    if (!depth) break;
    if (!input.Take("E")) return {};
    // An enclosing function supplies a scope, not the return type of
    // the local member. Its encoded return still contributed substitutions.
    fn.result = Encoding::none;
    --depth;
    // Distinguish identically named local classes in different functions.
    // A scope marker has no spelling or substitution number of its own.
    input.local_scope = input.Add(Encoding::none, Encoding::Kind::kLocalScope, {}, {}, fn.name);
  }
  if (!input.rest.empty() || !input.FinishExpansions()) return {};
  std::string out(clone);
  out += thunk;
  std::vector<Encoding::Visit> path;
  for (const auto& fn : functions) {
    if (&fn != &functions.front()) out += "::";
    const bool wrap = fn.result != Encoding::none && input.parts[fn.result].postfix_declarator;
    std::string inner;
    auto& declaration = wrap ? inner : out;
    if (fn.result != Encoding::none && !wrap) {
      input.Append(out, fn.result, path);
      out += ' ';
    }
    input.Append(declaration, fn.name, path);
    if (fn.conversion != Encoding::none) input.Append(declaration, fn.conversion, path);
    declaration += '(';
    for (auto type : fn.parameters) {
      if (declaration.back() != '(') declaration += ", ";
      input.Append(declaration, type, path);
    }
    declaration += ')';
    if (fn.is_const) declaration += " const";
    if (fn.is_volatile) declaration += " volatile";
    declaration += fn.reference;
    if (wrap) input.Append(out, fn.result, path, inner);
  }
  return out;
}
}  // namespace abcd::artifact

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MEMBER_KEY_H_
#define ABCD_SOURCE_MEMBER_KEY_H_

#include <algorithm>
#include <string>
#include <string_view>

#include "abcd/abc/method_body.h"

namespace abcd::source {
// Only a commented class fragment can require a caller-supplied key. A
// getter and setter installed by the same operation refer to the same key.
inline std::string UnresolvedMemberKeyName(abc::CodeOffset installation) {
  return "key" + std::to_string(installation.value);
}
enum class MemberKeySyntax { kIdentifier, kQuoted };
// MemberExpression uses IdentifierName, not BindingIdentifier: keywords are
// legal after '.'. This must not select class/object declaration syntax
// (constructor/__proto__ have different semantics there).
inline MemberKeySyntax ClassifyMemberKey(std::u16string_view name) {
  const auto start = [](char16_t ch) {
    return (ch >= u'a' && ch <= u'z') || (ch >= u'A' && ch <= u'Z') ||
           ch == u'_' || ch == u'$';
  };
  if (name.empty() || !start(name.front())) return MemberKeySyntax::kQuoted;
  return std::all_of(name.begin() + 1, name.end(), [&](char16_t ch) {
    return start(ch) || (ch >= u'0' && ch <= u'9');
  }) ? MemberKeySyntax::kIdentifier : MemberKeySyntax::kQuoted;
}
// Class MethodDefinition only, not fields or object data properties. Literal
// constructor/prototype keys have grammar-specific restrictions; keep their
// computed spelling irrespective of placement. This does not admit a member
// rejected by the independent class descriptor/ownership proof.
inline MemberKeySyntax ClassifyMethodKey(std::u16string_view name) {
  if (name == u"constructor" || name == u"prototype")
    return MemberKeySyntax::kQuoted;
  return ClassifyMemberKey(name);
}
// ECMA-262 2024 15.7.1: literal static fields named constructor or prototype
// are early errors. Keep computed spelling and the independent field proof;
// unlike object literals, class fields named __proto__ define own data keys.
inline MemberKeySyntax ClassifyStaticFieldKey(std::u16string_view name) {
  if (name == u"constructor" || name == u"prototype")
    return MemberKeySyntax::kQuoted;
  return ClassifyMemberKey(name);
}
// Object PropertyDefinition with a colon: literal __proto__ changes the
// prototype instead of defining an own data property, even when quoted.
// Keep it computed. Keywords and constructor/prototype are ordinary data keys.
inline MemberKeySyntax ClassifyObjectKey(std::u16string_view name) {
  if (name == u"__proto__") return MemberKeySyntax::kQuoted;
  return ClassifyMemberKey(name);
}
}  // namespace abcd::source
#endif

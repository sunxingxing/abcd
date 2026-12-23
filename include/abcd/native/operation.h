// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>

#include "abcd/artifact/frontend.h"

namespace abcd::native {
enum class Op {
  kNop,
  kReturn,
  kConstant,
  kAdd,
  kSub,
  kAnd,
  kOr,
  kXor,
  kAndNot,
  kOrNot,
  kXorNot,
  kMultiplyAdd,
  kMultiplySub,
  kUDiv,
  kSDiv,
  kLsl,
  kLsr,
  kAsr,
  kRor,
  kBranch,
  kZero,
  kNonzero,
  kBitClear,
  kBitSet,
  kConditional,
  kSelect,
  kInsert,
  kClz,
  kCtz,
  kRbit,
  kRev,
  kReverse16,
  kReverse32,
  kCountLeadingSign,
  kAbs,
  kPopcount,
  kMaxSigned,
  kMaxUnsigned,
  kMinSigned,
  kMinUnsigned
};
enum class Shift { kLeft, kRight, kArithmetic, kRotate };
struct Operation {
  Op op;
  unsigned bits;
  unsigned dst = 0, left = 0, right = 0, extra = 0;
  bool immediate = false, flags = false;
  std::uint64_t value = 0;
  Shift shift = Shift::kLeft;
  unsigned distance = 0;
  std::int64_t displacement = 0;
  unsigned condition = 0;
};
using artifact::Failure;
using artifact::Result;
using artifact::Source;
using Decoded = std::variant<Operation, Failure>;
using Decoder = Decoded (*)(std::uint32_t, std::size_t);
struct RegisterRoles {
  unsigned link, platform, first_preserved, last_preserved, zero, size;
  constexpr bool Valid() const {
    auto special = [&](unsigned id) {
      return id < size && (id < first_preserved || id > last_preserved);
    };
    return first_preserved <= last_preserved && last_preserved < size &&
           special(link) && special(platform) && special(zero) &&
           link != platform && link != zero && zero != platform;
  }
};
struct Point {
  std::optional<Operation> operation;
  std::size_t target = 0;
  bool label = false;
};
bool Branch(Op op);
struct Target {
  Decoder decode;
  RegisterRoles roles;
  std::string_view (*validate)(const Operation&, const RegisterRoles&);
  Result (*render)(std::span<const Point>, std::size_t);
};
Result Recover(artifact::Bytes code, const Target& target);
}  // namespace abcd::native

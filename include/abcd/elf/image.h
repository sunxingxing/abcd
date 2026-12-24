// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include "abcd/artifact/image.h"
namespace abcd::elf {
enum class Kind : std::uint16_t { kObject = 1, kExecutable = 2, kShared = 3 };
struct Object {
  Kind kind;
  std::uint64_t entry;
  artifact::Image image;
  // Optional immutable execution window, not a function extent.
  artifact::Bytes entry_code{};
  std::uint64_t code_base = 0;
};
struct Error {
  std::string_view reason;
};
bool Matches(artifact::Bytes bytes);
std::variant<Object, Error> Parse(artifact::Bytes bytes);
}  // namespace abcd::elf

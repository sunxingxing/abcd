// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <bit>
#include <cstdint>
#include <span>

namespace abcd::elf {

// APS2 uses signed LEB128 even for offsets and symbol/type pairs.
// Decode into the consumer directly. No expanded copy of the RELA table.
class PackedRela {
  using Word = std::uint64_t;
  using Delta = std::int64_t;
  std::span<const std::uint8_t> bytes_;

  bool Read(Word& value) {
    value = 0;
    for (unsigned shift = 0; shift <= 63 && !bytes_.empty(); shift += 7) {
      const auto byte = bytes_.front();
      bytes_ = bytes_.subspan(1);
      if (shift == 63 && byte != 0 && byte != 127) return false;
      value |= Word(byte & 127) << shift;
      if (byte & 128) continue;
      if (shift < 63 && (byte & 64)) value |= UINT64_MAX << (shift + 7);
      return true;
    }
    return false;
  }

 public:
  explicit PackedRela(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

  template <class Visit>
  bool Decode(Visit visit) {
    if (bytes_.size() < 4 || bytes_[0] != 'A' || bytes_[1] != 'P' ||
        bytes_[2] != 'S' || bytes_[3] != '2') return false;
    bytes_ = bytes_.subspan(4);
    Word remaining, address, addend = 0;
    if (!Read(remaining) || remaining > INT64_MAX || !Read(address)) return false;
    const bool has_records = remaining != 0;
    while (remaining) {
      constexpr Word same_info = 1, same_stride = 2, same_addend = 4, has_addend = 8;
      Word count, flags, step = 0, info = 0, change = 0;
      if (!Read(count) || !count || count > remaining || !Read(flags) || flags > 15 ||
          ((flags & same_addend) && !(flags & has_addend))) return false;
      remaining -= count;
      if ((flags & same_stride) && !Read(step)) return false;
      if ((flags & same_info) && !Read(info)) return false;
      if ((flags & same_addend) && !Read(change)) return false;
      if (!(flags & has_addend)) addend = 0;
      // Fully grouped records may have no per-entry bytes. Require each
      // such write to own distinct file-backed storage in the consumer.
      const bool implicit = (flags & 3) == 3 && (!(flags & has_addend) || (flags & same_addend));
      if (implicit && count > 1 && !step) return false;
      for (Word i = 0; i < count; ++i) {
        if (!(flags & same_stride) && !Read(step)) return false;
        if (!(flags & same_info) && !Read(info)) return false;
        if ((flags & has_addend) && !(flags & same_addend) && !Read(change)) return false;
        const auto next = address + step;
        if ((next < address) != (std::bit_cast<Delta>(step) < 0)) return false;
        address = next;
        if (!(flags & same_addend) || !i) {
          const auto sum = addend + change;
          if (((sum ^ addend) & (sum ^ change)) >> 63) return false;
          addend = sum;
        }
        if (!visit(address, info, std::bit_cast<Delta>(addend), implicit)) return false;
      }
    }
    // The declared count delimits the stream. Only inert zero fill may
    // follow a complete, nonempty set of individually validated writes.
    if (!has_records) return bytes_.empty();
    for (const auto byte : bytes_)
      if (byte) return false;
    return true;
  }
};
}  // namespace abcd::elf

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ABC_METHOD_BODY_CACHE_H_
#define ABCD_ABC_METHOD_BODY_CACHE_H_

#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>

#include "abcd/abc/method_body.h"

namespace abcd::abc {
// Per open file, retain only recent method bodies used by an inspection and
// then by recovery. Collisions and large bodies fall through to the decoder.
// The bound governs retention only; it never refuses a method.
class MethodBodyCache {
 public:
  using Body = std::shared_ptr<const MethodBody>;

  [[nodiscard]] Body Find(ProfileId profile, const CodeInfo& code, std::size_t available) {
    if (!used_.load(std::memory_order_acquire)) return {};
    auto& slot = SlotFor(code.offset);
    std::unique_lock lock(slot.mutex);
    return WaitForBody(slot, lock, {profile, code}, available);
  }

  template<class Decode>
  [[nodiscard]] BorrowedBodyResult Borrow(ProfileId profile, const CodeInfo& code,
                                          std::size_t available, Decode decode) {
    const Key key{profile, code};
    auto& slot = SlotFor(code.offset);
    std::unique_lock lock(slot.mutex);
    if (auto cached = WaitForBody(slot, lock, key, available)) return cached;
    std::size_t peak = 0;
    if (slot.decoding) {
      // An unrelated key collided with this slot. Its decode is independent.
      lock.unlock();
      return decode(peak);
    }
    slot.decoding = key;
    used_.store(true, std::memory_order_release);
    lock.unlock();
    const DecodeClaim claim{slot};
    auto result = decode(peak);
    if (const auto* body = std::get_if<Body>(&result)) {
      const auto bytes = (*body)->instructions.capacity() * sizeof(BodyInstruction) +
          (*body)->tries.capacity() * sizeof(TryRegion) + (*body)->handlers.capacity() * sizeof(CatchHandler);
      if (bytes <= kRetentionBytesPerSlot) {
        std::lock_guard publish(slot.mutex);
        slot.entry = {key, peak, *body};
      }
    }
    return result;
  }

 private:
  static constexpr std::size_t kSlots = 256;
  static constexpr std::size_t kRetentionBytesPerSlot = 24 * 1024;
  struct Key {
    ProfileId profile = ProfileId::kUnknown;
    CodeInfo code{};
    bool operator==(const Key&) const = default;
  };
  struct Entry {
    Key key;
    std::size_t peak = 0;
    Body body;
  };
  struct Slot {
    std::mutex mutex;
    std::condition_variable ready;
    std::optional<Key> decoding;
    Entry entry;
  };
  struct DecodeClaim {
    Slot& slot;
    ~DecodeClaim() {
      {
        std::lock_guard lock(slot.mutex);
        slot.decoding.reset();
      }
      slot.ready.notify_all();
    }
  };
  static Body WaitForBody(Slot& slot, std::unique_lock<std::mutex>& lock, const Key& key,
                          std::size_t available) {
    const auto matches = [&] { return slot.entry.key == key && slot.entry.peak <= available; };
    // The producer already runs synchronously with no deferred worker work.
    // Wait only for the same decode, never for an unrelated slot collision.
    slot.ready.wait(lock, [&] { return matches() || slot.decoding != key; });
    return matches() ? slot.entry.body : Body{};
  }
  [[nodiscard]] Slot& SlotFor(EntityOffset offset) {
    const auto id = offset.value;
    return slots_[(id ^ (id >> 8) ^ (id >> 16)) % kSlots];
  }
  std::atomic<bool> used_{false};
  std::array<Slot, kSlots> slots_;
};
}  // namespace abcd::abc

#endif

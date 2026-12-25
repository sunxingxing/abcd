// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <memory>
#include <utility>

#include "abcd/ir/defined_bytes.h"
#include "abcd/native/operation.h"

namespace abcd::native {
// One downward-growing frame, relative to entry SP. Snapshots on normal
// and exceptional edges share storage until a transfer changes coverage.
class StackDefinitions {
  using Offset = ir::MemoryRange::Offset;

 public:
  void Enable() { bytes_ = std::make_shared<ir::DefinedBytes>(); }

  void Forget() {
    if (bytes_) Edit() = {};
  }

  bool CanRead(Offset stack, Offset begin, Offset end) const {
    return bytes_ && ir::MemoryRange{stack, 0}.Contains({begin, end}) &&
           bytes_->Covers({begin, end});
  }

  void Commit(Offset stack, Offset next, bool local, Offset begin, Offset end,
              const ir::MemoryEffect& effect) {
    if (!bytes_) return;
    // Pre-index allocation changes the active interval before the write.
    // Post-index release expires slots only after a successful transfer.
    const ir::MemoryRange active{std::min(stack, next), 0};
    if (local && effect.WritesData() && !effect.guarded_stack && !effect.conditional &&
        !effect.atomic_update && active.Contains({begin, end}) &&
        !bytes_->Covers({begin, end}))
      Edit().Define({begin, end});
    if (next > stack && bytes_->BeginsBefore(next)) Edit().DropBefore(next);
  }

  JoinResult Join(const StackDefinitions& incoming) {
    if (bytes_ == incoming.bytes_) return {false, {}};
    if (!bytes_ || !incoming.bytes_)
      return {false, "inconsistent_stack_projection"};
    auto common = bytes_->NarrowedBy(*incoming.bytes_);
    if (!common) return {false, {}};
    if (bytes_.use_count() == 1)
      *bytes_ = std::move(*common);
    else
      bytes_ = std::make_shared<ir::DefinedBytes>(std::move(*common));
    return {true, {}};
  }

 private:
  ir::DefinedBytes& Edit() {
    if (bytes_.use_count() != 1)
      bytes_ = std::make_shared<ir::DefinedBytes>(*bytes_);
    return *bytes_;
  }
  std::shared_ptr<ir::DefinedBytes> bytes_;
};
}  // namespace abcd::native

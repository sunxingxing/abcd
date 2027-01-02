// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <array>
#include <cstdint>
#include <memory>
#include <optional>

#include "abcd/native/operation.h"
#include "abcd/native/stack_definitions.h"
namespace abcd::native {
struct CleanupPath;
}
namespace abcd::abi {
// Arm 64-bit Procedure Call Standard. Normal returns and proven callees.
struct Aapcs64 {
  static constexpr unsigned entry_stack_alignment = 16;
  // A reserved platform register is protected even if the wrapper never reads it.
  static constexpr native::ReturnChecks EnvironmentReturn(const native::RegisterRoles& roles) {
    const auto platform = roles.ReservesPlatform() ? (1u << roles.platform) : 0u;
    return {roles.PreservedMask() | platform | (1u << roles.link),
            0xffu << 8};  // D8..D15, not the volatile upper halves.
  }
  // Integer arguments occupy X0-X7. Only a single X0 result is projected.
  static constexpr native::ScalarConvention scalar{0xff, 0};
  struct State {
    std::int64_t offset = 0;
    // Demand-selected incoming values still intact on every predecessor.
    std::uint32_t entry_inputs = 0;

   private:
    friend struct Aapcs64;
    // Full-word zero on every incoming normal path. No entry assumptions.
    std::uint32_t known_zero = 0;
    struct Saves;
    std::shared_ptr<Saves> slots;
    native::StackDefinitions initialized;
    std::uint64_t dirty = 0;
    // GPR or vector half -> protected entry value plus one, or zero.
    // High halves are volatile carriers only, never preservation obligations.
    // A protected carrier must independently restore its own value.
    // Never substitutes for a stack slot in an unwind description.
    std::array<std::uint8_t, 96> register_saves{};
    // Zero is the plain incoming LR. A proof holds only at the entry SP
    // and is meaningful only while the link register is clean.
    std::uint64_t link_origin = 0;
    Saves& Edit();
    std::optional<std::int64_t> FirstOverlappingSave(ir::MemoryRange range) const;
    void Invalidate(std::int64_t start, std::int64_t end);
    bool Matches(std::int64_t start, unsigned id, std::uint64_t link = 0) const;
  };
  static State Entry(bool track_stack_reads = false);
  static void DescribeSaves(const State& state, artifact::CheckedWrite& write);
  // Apply a proven helper write on normal return, relative to the caller's entry SP.
  static bool AllowsFrameWrites(const State& state, ir::MemoryRange range);
  static bool ApplyFrameStore(State& state, ir::MemoryRange range);
  static bool VerifyCleanup(State state, const native::RegisterRoles& roles,
                            const native::CleanupPath& path,
                            artifact::ByteOrder order,
                            std::optional<std::uint64_t> frame_origin);
  static bool VerifyUnwind(const State& state,
                           const native::RegisterRoles& roles,
                           const artifact::FrameRow& row,
                           std::optional<std::uint64_t> frame_origin);
  static native::JoinResult Join(State& previous, const State& incoming);
  static artifact::ExitFrame CheckExitFrame(const State& state, bool authenticated = false);
  static std::string_view Transfer(
      const native::Operation& operation, const native::RegisterRoles& roles,
      State& state, bool* private_writes = nullptr,
      artifact::ByteOrder data_order = artifact::ByteOrder::kLittle,
      std::optional<std::uint64_t> stack_index = std::nullopt,
      std::optional<std::uint64_t> frame_base = std::nullopt,
      bool require_defined_load = false,
      ir::MemoryRange* frame_access = nullptr,
      std::optional<std::uint64_t> link_site = std::nullopt,
      std::uint32_t* preserved_writes = nullptr,
      native::ReturnChecks* return_checks = nullptr, bool external_writer = false,
      ir::CallContract completion = {}, bool check_preservation_at_exit = false,
      std::optional<ir::KnownBits> load_index = std::nullopt);
};
}  // namespace abcd::abi

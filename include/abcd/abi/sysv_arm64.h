// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/native/operation.h"

namespace abcd::abi {
// A declaration permits a conditional reading only. In particular, a
// nonlocal transfer (longjmp) does not imply process termination, and
// a symbol version does not identify the runtime provider.
inline constexpr bool DeclaresNoNormalReturn(const artifact::UndefinedSymbol& symbol) {
  if (symbol.weak || symbol.kind != artifact::SymbolKind::kFunction ||
      !symbol.version || symbol.version->weak) return false;
  const auto& version = *symbol.version;
  const auto name = symbol.name;
  const bool common = name == "__stack_chk_fail" || name == "abort" ||
                      name == "exit" || name == "_exit" || name == "_Exit";
  if (version.dependency == "libc.so" && version.name == "LIBC") return common;
  // AArch64 LP64 glibc exports. Do not infer compatibility from a version
  // number comparison. quick_exit has two distinct exported versions.
  if (version.dependency != "libc.so.6") return false;
  if (version.name == "GLIBC_2.24") return name == "quick_exit";
  if (version.name != "GLIBC_2.17") return false;
  return common || name == "quick_exit" || name == "pthread_exit" ||
         name == "__assert_fail" || name == "__assert_perror_fail" ||
         name == "err" || name == "errx" || name == "verr" || name == "verrx" ||
         name == "longjmp" || name == "_longjmp" || name == "siglongjmp" ||
         name == "__longjmp_chk";
}

// SysV ARM64 procedure linkage table. Decode through the selected ISA
// profile and prove that the branch consumes the slot loaded via IP0.
// This identifies a storage location, not a value or callable contract.
inline std::optional<std::uint64_t> ProcedureLinkageSlot(
    artifact::Bytes code, std::uint64_t address, const native::Decoder& decode,
    bool signed_slot) {
  using native::Op;
  const unsigned bytes = signed_slot ? 20 : 16;
  if (address % 4 || code.size() < bytes || address > UINT64_MAX - (bytes - 1)) return {};
  std::size_t at = 0;
  auto next = [&]() -> std::optional<native::Operation> {
    const auto word = native::DecodeWord(code, at, decode);
    at += 4;
    if (const auto* op = std::get_if<native::Operation>(&word)) return *op;
    return {};
  };
  auto page = next();
  if (page && page->op == Op::kBranchTargetIdentification && page->value == 1) {
    if (code.size() < bytes + 4 || address > UINT64_MAX - (bytes + 3)) return {};
    address += 4;
    page = next();
  }
  if (!page || page->op != Op::kRelativeAddress || page->distance != 12 || page->dst != 16)
    return {};
  const auto load = next();
  if (!load || load->op != Op::kLoad || !load->PlainFieldTransfer() ||
      load->memory.mode != native::AddressMode::kOffset || load->memory.bits != 64 ||
      load->dst != 17 || load->left != 16) return {};
  const auto add = next();
  if (!add || add->bits != 64 || add->dst != 16 || add->flags) return {};
  // The decoder folds ADD X16, X16, #0 to a full-width identity write.
  // Only a zero slot displacement permits that identity.
  const bool identity = add->op == Op::kNop && add->identity_write;
  if (!identity && (add->op != Op::kAdd || !add->immediate || add->left != 16 ||
                    add->value >= 4096)) return {};
  const auto offset = identity ? 0 : add->value;
  if (load->AccessDisplacement() != static_cast<std::int64_t>(offset)) return {};
  // The loaded target and its modifier must refer to the same slot.
  // This proves the shape of the request, never authentication success.
  if (signed_slot) {
    const auto auth = next();
    if (!auth || auth->op != Op::kPointerTransform || auth->bits != 64 ||
        auth->pointer_action != native::PointerAction::kAuthenticateCodeA ||
        auth->dst != 17 || auth->left != 17 || auth->right != 16 ||
        auth->right_stack || auth->conditional_second_modifier) return {};
  }
  const auto branch = next();
  if (!branch || !branch->PlainJump() || !branch->register_target || branch->left != 17)
    return {};
  const auto base = address & ~std::uint64_t{4095};
  const auto slot_page = base + static_cast<std::uint64_t>(page->displacement);
  if (page->displacement < 0 ? slot_page > base : slot_page < base) return {};
  return slot_page + offset;
}
}  // namespace abcd::abi

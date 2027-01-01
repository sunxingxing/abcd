// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <string_view>

#include "abcd/native/operation.h"

namespace abcd::abi {
namespace detail {
// libstdc++ declarations from cxxabi.h, exception and bits/functexcept.h.
// Match the exported signature, including overloaded parameter types.
constexpr bool CxxNoNormalReturn(std::string_view name, std::string_view version) {
  if (version == "CXXABI_1.3")
    return name == "__cxa_throw" || name == "__cxa_rethrow" ||
           name == "__cxa_bad_cast" || name == "__cxa_bad_typeid";
  if (version == "CXXABI_1.3.8") return name == "__cxa_throw_bad_array_new_length";
  if (version == "GLIBCXX_3.4.11") return name == "_ZSt20__throw_system_errori";
  if (version == "GLIBCXX_3.4.14")
    return name == "_ZSt20__throw_future_errori" || name == "_ZSt25__throw_bad_function_callv";
  if (version == "GLIBCXX_3.4.20") return name == "_ZSt24__throw_out_of_range_fmtPKcz";
  if (version == "GLIBCXX_3.4.26") return name == "_ZSt19__throw_ios_failurePKci";
  if (version == "GLIBCXX_3.4.29") return name == "_ZSt28__throw_bad_array_new_lengthv";
  if (version != "GLIBCXX_3.4") return false;
  constexpr std::string_view declarations[]{
      "_ZSt9terminatev", "_ZSt10unexpectedv", "_ZSt21__throw_bad_exceptionv",
      "_ZSt17__throw_bad_allocv", "_ZSt16__throw_bad_castv", "_ZSt18__throw_bad_typeidv",
      "_ZSt19__throw_logic_errorPKc", "_ZSt20__throw_domain_errorPKc",
      "_ZSt24__throw_invalid_argumentPKc", "_ZSt20__throw_length_errorPKc",
      "_ZSt20__throw_out_of_rangePKc", "_ZSt21__throw_runtime_errorPKc",
      "_ZSt19__throw_range_errorPKc", "_ZSt22__throw_overflow_errorPKc",
      "_ZSt23__throw_underflow_errorPKc", "_ZSt19__throw_ios_failurePKc"};
  for (auto declaration : declarations)
    if (name == declaration) return true;
  return false;
}

// GCC 12.2 libgfortran.h and runtime/stop.c declare these entry points
// _Noreturn. gfortran.map assigns os_error_at to a separate ABI version.
constexpr bool FortranNoNormalReturn(std::string_view name, std::string_view version) {
  if (version == "GFORTRAN_10") return name == "_gfortran_os_error_at";
  if (version != "GFORTRAN_8") return false;
  return name == "_gfortran_os_error" || name == "_gfortran_runtime_error" ||
         name == "_gfortran_runtime_error_at" || name == "_gfortran_stop_numeric" ||
         name == "_gfortran_stop_string" || name == "_gfortran_error_stop_numeric" ||
         name == "_gfortran_error_stop_string";
}

constexpr bool NoNormalReturn(std::string_view name, std::string_view version,
                              std::string_view provider) {
  if (provider == "libstdc++.so.6") return CxxNoNormalReturn(name, version);
  if (provider == "libgfortran.so.5") return FortranNoNormalReturn(name, version);
  // Continue an existing unwind. Raising or rethrowing can report failure.
  if (provider == "libgcc_s.so.1")
    return version == "GCC_3.0" && name == "_Unwind_Resume";
  const bool common = name == "__stack_chk_fail" || name == "abort" ||
                      name == "exit" || name == "_exit" || name == "_Exit";
  if (provider == "libc.so" && version == "LIBC") return common;
  // AArch64 LP64 glibc exports. Do not infer compatibility from a version
  // number comparison. quick_exit has two distinct exported versions.
  if (provider != "libc.so.6") return false;
  if (version == "GLIBC_2.24") return name == "quick_exit";
  if (version != "GLIBC_2.17") return false;
  return common || name == "quick_exit" || name == "pthread_exit" ||
         name == "__assert_fail" || name == "__assert_perror_fail" || name == "__chk_fail" ||
         name == "err" || name == "errx" || name == "verr" || name == "verrx" ||
         name == "longjmp" || name == "_longjmp" || name == "siglongjmp" ||
         name == "__longjmp_chk";
}
}  // namespace detail

// A declaration permits a conditional reading only. A nonlocal transfer
// need not terminate the process. Neither side proves runtime binding.
inline constexpr bool DeclaresNoNormalReturn(const artifact::UndefinedSymbol& symbol) {
  return !symbol.weak && symbol.kind == artifact::SymbolKind::kFunction &&
         symbol.version && !symbol.version->weak &&
         detail::NoNormalReturn(symbol.name, symbol.version->name, symbol.version->dependency);
}
inline constexpr bool DeclaresNoNormalReturn(const artifact::VersionedSymbol& symbol,
                                             std::string_view soname) {
  return !symbol.weak && symbol.version &&
         detail::NoNormalReturn(symbol.name, *symbol.version, soname);
}

// SysV ARM64 procedure linkage table. Decode through the selected ISA
// profile and prove that the branch consumes the slot loaded via IP0.
// This identifies a storage location, not a value or callable contract.
struct ProcedureLinkage {
  std::uint64_t slot;
  std::size_t bytes;
};
inline std::optional<ProcedureLinkage> DecodeProcedureLinkage(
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
  return ProcedureLinkage{slot_page + offset, at};
}

inline std::optional<std::uint64_t> ProcedureLinkageSlot(
    artifact::Bytes code, std::uint64_t address, const native::Decoder& decode,
    bool signed_slot) {
  if (auto entry = DecodeProcedureLinkage(code, address, decode, signed_slot)) return entry->slot;
  return {};
}
}  // namespace abcd::abi

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <span>
#include <string>
#include <utility>
#include "abcd/native/operation.h"
namespace abcd::artifact { struct ReturnPointee; }
namespace abcd::arm64 {
inline constexpr native::RegisterRoles kRegisters{30, 18, 19, 29, 31, 32, 29};
static_assert(kRegisters.Valid());
native::Result Render(const native::StructuredFunction& function);
void DefineFunction(native::Source& source, std::size_t index);
std::string DefineReturnView(std::size_t index, unsigned result_register,
                             std::uint64_t stride, const artifact::AddressMembers& members,
                             std::int64_t displacement = 0, const artifact::AddressMembers& prefix = {},
                             std::span<const std::uint64_t> slice_strides = {},
                             std::span<const artifact::ReturnPointee> pointees = {});
std::string DefineOpenReturnObserver(native::ReturnChecks checks, unsigned link);
void DefineChecked(artifact::CheckedSource& source, std::size_t index,
                   artifact::EntryRegion::StopStatement stop = {},
                   std::span<const artifact::DispatchStop> failures = {});
struct Features {
  bool cssc = false;
  bool flagm = false;
  bool flagm2 = false;
  bool lor = false;
  bool rcpc = false;
  bool rcpc2 = false;
  bool rcpc3 = false;
  bool lse = false;
  bool lse128 = false;
  bool lsui = false;
  bool lsfe = false;
  bool lut = false;
  bool faminmax = false;
  bool bf16 = false;
  bool f16f32dot = false;
  bool f16mm = false;
  bool f16f32mm = false;
  bool speculation_barrier = false;
  bool fp16 = false;
  bool frintts = false;
  bool fprcvt = false;
  bool fp8 = false;
  bool fp8dot2 = false;
  bool fp8dot4 = false;
  bool fp8fma = false;
  bool f8f16mm = false;
  bool f8f32mm = false;
  bool hbc = false;
  bool compare_branch = false;
  bool crc = false;
  bool dot_product = false;
  bool integer_matrix = false;
  bool rounding_double_multiply = false;
  bool complex_arithmetic = false;
  bool javascript_conversion = false;
  bool widening_float_multiply = false;
  bool polynomial_multiply_64 = false;
  bool range_prefetch = false;
  bool prefetch_intent_read = false;
  bool memory_tagging = false;
  bool memory_tagging2 = false;
  bool checked_pointer_arithmetic = false;
  bool ls64 = false;
  bool ls64_v = false;
  bool ls64_accdata = false;
  bool guarded_control_stack = false;
  bool aes = false;
  bool sha1 = false;
  bool sha256 = false;
  bool sha512 = false;
  bool sm3 = false;
  bool sm4 = false;
  bool sha3 = false;
  bool sysreg128 = false;
  bool sysinstr128 = false;
  bool uao = false;
  bool pan = false;
  bool nmi = false;
  bool ebep = false;
  bool dit = false;
  bool ssbs = false;
  bool feature_check = false;
  bool wfxt = false;
  bool xs = false;
  bool bti = false;
  bool clrbhb = false;
  bool ras = false;
  bool spe = false;
  bool trf = false;
  bool cmh = false;
  bool lscp = false;
  bool mops = false;
  bool translation_hardening = false;
  bool descriptor128 = false;
  bool pointer_authentication = false;
  bool pointer_authentication_lr = false;
  bool scalable_vectors = false;
};
std::optional<native::Decoder> SelectDecoder(std::string_view profile);
std::optional<std::pair<std::string, native::Decoder>> ReplayDecoder(
    std::string_view base, std::span<const std::string_view> observed);
// Observations belong to one serialized reading solve and must outlive
// every copy of the decoder. They do not change subsequent decodes.
native::Decoder ReadingDecoder(std::vector<std::string_view>& observed);
native::Decoded Decode(std::uint32_t word, std::size_t offset,
                       Features features);
native::Decoded Baseline(std::uint32_t word, std::size_t offset);
}  // namespace abcd::arm64

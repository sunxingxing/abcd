// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/arm64/decode.h"
#include "encoding_table.h"

namespace abcd::arm64 {

// The selector stays local to this frontend/backend pair. The native operation
// exposes its vector inputs in argument order, including the prior destination.
enum class TransformInputs : std::uint8_t { kN, kScalarN, kDN, kNM, kDNM, kDScalarNM, kNMA, kIndexedDNM };
struct VectorTransform {
  unsigned bits;
  std::string_view name;
  bool Features::*enabled;
  std::string_view missing;
  TransformInputs inputs;
  unsigned element;
};

inline constexpr VectorTransform kTransforms[]{
    {0x4e284800, "aese", &Features::aes, "requires_aes", TransformInputs::kDN, 8},
    {0x4e285800, "aesd", &Features::aes, "requires_aes", TransformInputs::kDN, 8},
    {0x4e286800, "aesmc", &Features::aes, "requires_aes", TransformInputs::kN, 8},
    {0x4e287800, "aesimc", &Features::aes, "requires_aes", TransformInputs::kN, 8},
    {0x5e000000, "sha1c", &Features::sha1, "requires_sha1", TransformInputs::kDScalarNM, 32},
    {0x5e001000, "sha1p", &Features::sha1, "requires_sha1", TransformInputs::kDScalarNM, 32},
    {0x5e002000, "sha1m", &Features::sha1, "requires_sha1", TransformInputs::kDScalarNM, 32},
    {0x5e003000, "sha1su0", &Features::sha1, "requires_sha1", TransformInputs::kDNM, 32},
    {0x5e280800, "sha1h", &Features::sha1, "requires_sha1", TransformInputs::kScalarN, 32},
    {0x5e281800, "sha1su1", &Features::sha1, "requires_sha1", TransformInputs::kDN, 32},
    {0x5e004000, "sha256h", &Features::sha256, "requires_sha256", TransformInputs::kDNM, 32},
    {0x5e005000, "sha256h2", &Features::sha256, "requires_sha256", TransformInputs::kDNM, 32},
    {0x5e006000, "sha256su1", &Features::sha256, "requires_sha256", TransformInputs::kDNM, 32},
    {0x5e282800, "sha256su0", &Features::sha256, "requires_sha256", TransformInputs::kDN, 32},
    {0xce608000, "sha512h", &Features::sha512, "requires_sha512", TransformInputs::kDNM, 64},
    {0xce608400, "sha512h2", &Features::sha512, "requires_sha512", TransformInputs::kDNM, 64},
    {0xce608800, "sha512su1", &Features::sha512, "requires_sha512", TransformInputs::kDNM, 64},
    {0xcec08000, "sha512su0", &Features::sha512, "requires_sha512", TransformInputs::kDN, 64},
    {0xce400000, "sm3ss1", &Features::sm3, "requires_sm3", TransformInputs::kNMA, 32},
    {0xce408000, "sm3tt1a", &Features::sm3, "requires_sm3", TransformInputs::kIndexedDNM, 32},
    {0xce408400, "sm3tt1b", &Features::sm3, "requires_sm3", TransformInputs::kIndexedDNM, 32},
    {0xce408800, "sm3tt2a", &Features::sm3, "requires_sm3", TransformInputs::kIndexedDNM, 32},
    {0xce408c00, "sm3tt2b", &Features::sm3, "requires_sm3", TransformInputs::kIndexedDNM, 32},
    {0xce60c000, "sm3partw1", &Features::sm3, "requires_sm3", TransformInputs::kDNM, 32},
    {0xce60c400, "sm3partw2", &Features::sm3, "requires_sm3", TransformInputs::kDNM, 32},
    {0xce60c800, "sm4ekey", &Features::sm4, "requires_sm4", TransformInputs::kNM, 32},
    {0xcec08400, "sm4e", &Features::sm4, "requires_sm4", TransformInputs::kDN, 32},
};

}  // namespace abcd::arm64

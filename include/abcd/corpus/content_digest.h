// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_CORPUS_CONTENT_DIGEST_H_
#define ABCD_CORPUS_CONTENT_DIGEST_H_

#include "abcd/corpus/abc_file.h"

namespace abcd::corpus {
// Hash arbitrary file content under the same descriptor checks as an ABC
// fingerprint. Engine binaries have no ABC prefix or Adler-32 field.
[[nodiscard]] std::variant<Sha256, FileError> ContentDigest(const AbcFile& file);
}  // namespace abcd::corpus

#endif  // ABCD_CORPUS_CONTENT_DIGEST_H_

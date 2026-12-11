// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_CORPUS_MANIFEST_JSON_H_
#define ABCD_CORPUS_MANIFEST_JSON_H_

#include <string_view>

#include "abcd/corpus/manifest.h"

namespace abcd::corpus {
std::optional<ManifestError> ValidateEntries(
    const std::vector<CorpusEntry>& entries);
ManifestResult DecodeManifest(std::string_view bytes);
std::variant<std::string, ManifestError> EncodeManifest(
    const std::vector<CorpusEntry>& entries);
}  // namespace abcd::corpus
#endif  // ABCD_CORPUS_MANIFEST_JSON_H_

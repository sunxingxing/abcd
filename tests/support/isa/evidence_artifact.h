// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "event_correspondence.h"

#include <filesystem>
#include <string>

namespace isa_oracle {
std::string FileDigest(const std::filesystem::path& file);
Json DescribeArtifact(const std::filesystem::path& file);

// Label must be one filename in an existing evidence directory. Publication
// requires hard links and fails if the destination already exists.
Json CopyArtifact(const std::filesystem::path& directory, const std::filesystem::path& label,
                  const std::filesystem::path& file);
}  // namespace isa_oracle

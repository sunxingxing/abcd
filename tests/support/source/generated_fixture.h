// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace source_fixture {
// Resolve ABCD_SOURCE_FIXTURE before entering the consumer's own workspace.
std::filesystem::path Publication();

// An empty publication or a different argument list runs the generator afresh.
std::string Read(const std::filesystem::path& generator, const std::vector<std::string>& args,
                 std::size_t max_bytes, const std::filesystem::path& publication);

// Invalidate the previous publication before generation. Only a complete,
// identity-checked JSON v1 artifact becomes visible at the destination.
void Publish(const std::filesystem::path& publication, std::size_t max_bytes,
             std::chrono::milliseconds timeout, const std::filesystem::path& generator,
             const std::vector<std::string>& args);
}  // namespace source_fixture

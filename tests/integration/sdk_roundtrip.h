// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace sdk_roundtrip {
namespace fs = std::filesystem;
using std::string;
using Strings = std::vector<string>;

void Write(const fs::path& path, const string& data);
fs::path Unique(const fs::path& parent, const string& prefix);
string NormalizeNewlines(string data);
string Adapt(const fs::path& path);
string SdkPath(const fs::path& path);
void Logged(const Strings& command, const fs::path& log);
Strings CompileModule(const fs::path& compiler, const fs::path& source,
                      const fs::path& abc, const string& record, const string& mode);
string UnifiedDiff(const Strings& a, const Strings& b);

// Keep the complete listing and its original method order. Only the
// source binary path and platform line endings are excluded.
struct Assembly {
  Strings lines, order;
  std::map<string, string> methods;
  explicit Assembly(const fs::path& path);
};
}  // namespace sdk_roundtrip

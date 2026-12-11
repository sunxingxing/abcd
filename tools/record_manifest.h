// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TOOLS_RECORD_MANIFEST_H_
#define ABCD_TOOLS_RECORD_MANIFEST_H_

#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

namespace abcd::tools {

// The writer may finish independent files in any order. Keep one offset per
// selected record, not its maps or JSON tree. Compact JSON escapes newlines,
// so a line identifies a whole row. Only the final stream uses input order.
class ManifestRows {
 public:
  explicit ManifestRows(std::ostream& output) : output_(output) {}
  ~ManifestRows() { CloseRows(); }

  bool Reorder(const std::filesystem::path& staging, std::size_t count) {
    if (rows_.is_open()) return false;
    auto path = staging / ".manifest-rows";
    rows_.open(path, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
    if (!rows_) return false;
    path_ = std::move(path);
    offsets_.assign(count, -1);
    return true;
  }

  template<class Row>
  bool Append(std::size_t ordinal, const Row& row) {
    if (!rows_.is_open()) {
      if (ordinal != written_++) return false;
      if (ordinal) output_ << ',';
      return bool(output_ << row);
    }
    if (ordinal >= offsets_.size() || offsets_[ordinal] != -1) return false;
    offsets_[ordinal] = rows_.tellp();
    return offsets_[ordinal] >= 0 && bool(rows_ << row << '\n');
  }

  bool Finish() {
    if (!rows_.is_open()) return bool(output_);
    const bool written = WriteRows();
    return CloseRows() && written;
  }

 private:
  bool WriteRows() {
    if (!rows_.flush()) return false;
    std::string row;
    for (const auto offset : offsets_) {
      if (offset < 0 || !std::getline(rows_.seekg(offset), row) || rows_.eof()) return false;
      if (written_++) output_ << ',';
      if (!(output_ << row)) return false;
    }
    return true;
  }

  bool CloseRows() {
    if (rows_.is_open()) rows_.close();
    // Readers may open the live output directory. A scratch unlink failure
    // must not turn a successfully written manifest into an export failure.
    std::error_code error;
    if (!path_.empty() && std::filesystem::remove(path_, error)) path_.clear();
    return bool(rows_);
  }

  std::ostream& output_;
  std::fstream rows_;
  std::filesystem::path path_;
  std::vector<std::streamoff> offsets_;
  std::size_t written_ = 0;
};

}  // namespace abcd::tools
#endif  // ABCD_TOOLS_RECORD_MANIFEST_H_

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_SOURCE_TEXT_H_
#define ABCD_SOURCE_SOURCE_TEXT_H_

#include <ostream>
#include <string>
#include <string_view>
#include <utility>

namespace abcd::source {
// Transfer the stream's buffer to the writer. Count spare capacity for queue
// backpressure, including the terminator and conservatively any inline bytes.
class SourceText {
 public:
  SourceText() = default;
  explicit SourceText(std::string bytes) noexcept : bytes_(std::move(bytes)) {}
  SourceText(SourceText&&) noexcept = default;
  SourceText& operator=(SourceText&&) noexcept = default;
  // Trailing metadata leaves every printed source span unchanged.
  void AppendComment(std::string_view comment) { bytes_.append(comment); }
  std::string_view View() const { return bytes_; }
  const char* data() const { return bytes_.data(); }
  std::size_t size() const { return bytes_.size(); }
  std::size_t AllocatedBytes() const { return bytes_.capacity() + 1; }
  std::size_t find(std::string_view text, std::size_t pos = 0) const { return View().find(text, pos); }
  friend std::ostream& operator<<(std::ostream& out, const SourceText& text) { return out << text.View(); }

 private:
  std::string bytes_;
};
}  // namespace abcd::source
#endif

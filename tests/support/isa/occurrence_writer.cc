// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "occurrence_writer.h"

#include <zlib.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <limits>
#include <map>
#include <random>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace isa_oracle {
namespace {
namespace fs = std::filesystem;
using Id = std::uint64_t;
using Site = std::pair<Id, Id>;
using Witnesses = std::map<Site, const Json*>;

Id Number(const Json& value) {
  if (!value.is_number_integer() || value < 0)
    throw std::invalid_argument("invalid occurrence identifier");
  return value.get<Id>();
}

Site Location(const Json& event) {
  return {Number(event.at("method")), Number(event.at("pc"))};
}

std::map<Id, Witnesses> IndexReports(const Json& reports) {
  if (!reports.is_object() || reports.empty())
    throw std::invalid_argument("expected covered record reports");
  std::map<Id, Witnesses> index;
  for (const auto& [name, report] : reports.items()) {
    Id record = 0;
    const auto end = name.data() + name.size();
    const auto parsed = std::from_chars(name.data(), end, record);
    if (parsed.ec != std::errc{} || parsed.ptr != end || index.contains(record))
      throw std::invalid_argument("invalid or duplicate covered record: " + name);
    // A covered record can have no matches. Its lifted rows still get node evidence.
    auto& witnesses = index[record];
    const auto& events = report.at("events");
    if (!events.is_array()) throw std::invalid_argument("expected an event array");
    std::set<Site> targets;
    for (const auto& event : events) {
      const auto& witness = event.at("witness");
      if (witness.at("status") != "pass")
        throw std::invalid_argument("invalid round-trip witness for record " + name);
      if (!witnesses.emplace(Location(event), &witness).second ||
          !targets.insert(Location(witness)).second)
        throw std::invalid_argument("duplicate round-trip witness for record " + name);
    }
  }
  return index;
}

// Exclusive creation and same-directory rename keep an existing destination
// intact on validation, serialization, write, close or publication failure.
class GzipOutput {
 public:
  explicit GzipOutput(const fs::path& destination) : temporary_(destination) {
    temporary_ += ".tmp-" + std::to_string(std::random_device{}());
#ifdef _WIN32
    file_ = gzopen_w(temporary_.c_str(), "wb9x");
#else
    file_ = gzopen(temporary_.c_str(), "wb9x");
#endif
    if (!file_) throw std::runtime_error("cannot create temporary occurrence file");
  }
  GzipOutput(const GzipOutput&) = delete;
  GzipOutput& operator=(const GzipOutput&) = delete;
  ~GzipOutput() {
    if (file_) gzclose(file_);
    if (!temporary_.empty()) {
      std::error_code error;
      fs::remove(temporary_, error);
    }
  }

  void Write(std::string_view bytes) {
    while (!bytes.empty()) {
      const auto size = std::min<std::size_t>(bytes.size(), std::numeric_limits<int>::max());
      if (gzwrite(file_, bytes.data(), static_cast<unsigned>(size)) != static_cast<int>(size))
        throw std::runtime_error("cannot write gzip occurrence data");
      bytes.remove_prefix(size);
    }
  }

  void Publish(const fs::path& destination) {
    if (gzclose(std::exchange(file_, nullptr)) != Z_OK)
      throw std::runtime_error("cannot finish gzip occurrence file");
    fs::rename(temporary_, destination);
    temporary_.clear();
  }

 private:
  fs::path temporary_;
  gzFile file_ = nullptr;
};
}  // namespace

void WriteOccurrences(const fs::path& destination, const std::string& digest,
                      const Json& rows, const Json& reports) {
  if (digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != std::string::npos)
    throw std::invalid_argument("invalid ABC SHA-256 digest");
  if (!rows.is_array()) throw std::invalid_argument("expected probe instruction rows");
  auto index = IndexReports(reports);
  GzipOutput output(destination);
  for (const auto& row : rows) {
    if (row.at("sha256") != digest)
      throw std::invalid_argument("oracle probe fingerprint mismatch");
    const auto record = index.find(Number(row.at("record")));
    if (record == index.end() || row.at("lift").at("status") != "ok") continue;
    auto& witnesses = record->second;
    const auto match = witnesses.find(Location(row));
    const Json* witness = nullptr;
    if (match != witnesses.end()) {
      witness = std::exchange(match->second, nullptr);
      if (!witness) throw std::invalid_argument("round-trip witness reused by duplicate probe row");
    }
    nlohmann::ordered_json occurrence{
        {"sha256", digest}, {"profile", row.at("profile")}, {"record", row.at("record")},
        {"method", row.at("method")}, {"pc", row.at("pc")},
        {"semantic_family", row.at("lift").at("semantic_family")},
        {"opcode", row.at("encoding").at("opcode")}, {"node", {{"status", "pass"}}},
        {"ark_round_trip", witness ? *witness : Json(nullptr)},
        {"ark_runtime", nullptr}};
    auto line = occurrence.dump(-1, ' ', true);
    line.push_back('\n');
    output.Write(line);
  }
  output.Publish(destination);
}
}  // namespace isa_oracle

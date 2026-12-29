// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "readability.h"

#include <fstream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

namespace readability {
namespace {
using Json = nlohmann::json;
using std::string;
using Key = std::tuple<string, string, string>;  // Symbol, representation, exact body.
struct Review {
  string grade, reason;
};

string Digest(const string& text) {
  unsigned char bytes[EVP_MAX_MD_SIZE];
  unsigned size = 0;
  if (EVP_Digest(text.data(), text.size(), bytes, &size, EVP_sha256(), nullptr) != 1 || size != 32)
    throw std::runtime_error("cannot fingerprint reading view");
  constexpr char digits[] = "0123456789abcdef";
  string result;
  for (unsigned i = 0; i < size; ++i) {
    result += digits[bytes[i] >> 4];
    result += digits[bytes[i] & 15];
  }
  return result;
}

// A truncated note can leave only sentence separators in an otherwise
// valid review. Skip whole UTF-8 sequences, never individual high bytes.
bool HasExplanation(std::string_view note) {
  while (!note.empty()) {
    const auto c = static_cast<unsigned char>(note.front());
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return true;
    if (c < 128) {
      note.remove_prefix(1);
      continue;
    }
    // CJK punctuation and full-width separators used by the review corpus.
    const auto before = note.size();
    for (std::string_view mark : {"。", "，", "、", "；", "：", "…", "　"}) {
      if (!note.starts_with(mark)) continue;
      note.remove_prefix(mark.size());
      break;
    }
    if (note.size() == before) return true;
  }
  return false;
}

std::map<Key, Review> Load(std::istream& input) {
  std::map<Key, Review> result;
  for (string line; std::getline(input, line);) {
    if (line.ends_with('\r')) line.pop_back();
    if (line.empty() || line.starts_with('#')) continue;
    std::size_t cursor = 0;
    auto next = [&] {
      const auto end = line.find('\t', cursor);
      if (end == string::npos || end == cursor) throw std::runtime_error("incomplete readability row");
      auto field = line.substr(cursor, end - cursor);
      cursor = end + 1;
      return field;
    };
    const auto name = next(), kind = next(), hash = next(), grade = next();
    const auto reason = line.substr(cursor);
    if ((kind != "reading_text" && kind != "recovered_source") ||
        hash.size() != 64 || hash.find_first_not_of("0123456789abcdef") != string::npos ||
        (grade != "complete" && grade != "partial" && grade != "none") ||
        !HasExplanation(reason) || reason.find('\t') != string::npos ||
        !result.emplace(Key{name, kind, hash}, Review{grade, reason}).second)
      throw std::runtime_error("invalid or duplicate readability row for " + name);
  }
  if (!input.eof()) throw std::runtime_error("cannot read readability data");
  return result;
}

struct Totals {
  unsigned complete = 0, partial = 0, none = 0, pending = 0;
  void Add(const string& grade) {
    if (grade == "complete") ++complete;
    else if (grade == "partial") ++partial;
    else if (grade == "none") ++none;
    else ++pending;
  }
  Json Report() const {
    return {{"complete", complete}, {"partial", partial}, {"none", none}, {"unassessed", pending},
            {"total", complete + partial + none + pending}};
  }
};
}  // namespace

void Assess(Json& report, std::istream& input) {
  const auto reviews = Load(input);
  std::set<Key> matched;
  Totals overall;
  for (auto& variant : report.at("variants")) {
    Totals variant_counts;
    for (auto& [name, row] : variant.at("functions").items()) {
      const string kind = row.contains("reading_text") ? "reading_text" : "recovered_source";
      string grade = "none";
      Json assessment;
      if (row.contains(kind) && !row.at(kind).get_ref<const string&>().empty()) {
        const auto hash = Digest(row.at(kind).get_ref<const string&>());
        assessment = {{"sha256", hash}, {"representation", kind}};
        const Key key{name, kind, hash};
        if (auto it = reviews.find(key); it != reviews.end()) {
          matched.insert(key);
          grade = it->second.grade;
          assessment["reason"] = it->second.reason;
        } else {
          grade = "unassessed";
          assessment["reason"] = "no_matching_review";
        }
      } else assessment["reason"] = "no_source_body";
      assessment["grade"] = grade;
      row["readability_review"] = std::move(assessment);
      variant_counts.Add(grade);
      overall.Add(grade);
    }
    variant["readability"] = variant_counts.Report();
  }
  report["readability"] = overall.Report();
  report["readability"]["matched_reviews"] = matched.size();
  report["readability"]["unused_reviews"] = reviews.size() - matched.size();
}

void Assess(Json& report, const std::filesystem::path& directory) {
  const auto app = report.at("application").get<string>();
  if (app != "ledger" && app != "routes") throw std::runtime_error("unknown review corpus");
  std::ifstream input(directory / (app + "-readability.tsv"));
  if (!input) throw std::runtime_error("missing readability data for " + app);
  Assess(report, input);
}
}  // namespace readability

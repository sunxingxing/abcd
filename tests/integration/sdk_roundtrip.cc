// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sdk_roundtrip.h"
#include "cli_fixture.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <random>
#include <regex>
#include <stdexcept>
#include <utility>

namespace sdk_roundtrip {
using namespace std::chrono_literals;
using cli_fixture::Read;
using cli_fixture::Require;

void Write(const fs::path& path, const string& data) {
  std::ofstream output(path, std::ios::binary);
  output << data;
  output.close();
  Require(output.good(), "cannot write " + path.string());
}

fs::path Unique(const fs::path& parent, const string& prefix) {
  fs::create_directories(parent);
  std::random_device random;
  for (;;) {
    const auto dir = parent / (prefix + std::to_string(random()));
    if (fs::create_directory(dir)) return dir;
  }
}

string NormalizeNewlines(string data) {
  size_t write = 0;
  for (size_t i = 0; i < data.size(); ++i) {
    if (data[i] == '\r' && i + 1 < data.size() && data[i + 1] == '\n') continue;
    data[write++] = data[i] == '\r' ? '\n' : data[i];
  }
  data.resize(write);
  return data;
}

Assembly::Assembly(const fs::path& path) {
  const auto text = NormalizeNewlines(Read(path));
  string header, body;
  for (size_t start = 0; start < text.size();) {
    const auto next = text.find('\n', start);
    auto line = text.substr(start, next == string::npos ? string::npos : next + 1 - start);
    start += line.size();
    if (line.starts_with("# source binary: ")) continue;
    if (!header.empty()) {
      if (line.starts_with('}')) {
        Require(methods.emplace(header, body + "}").second, "duplicate method: " + header);
        order.push_back(header);
        header.clear();
        body.clear();
      } else {
        body += line;
      }
    } else if (line.starts_with(".function ") && line.ends_with('\n')) {
      header = line.substr(0, line.size() - 1);
    }
    lines.push_back(std::move(line));
  }
  Require(header.empty() && !methods.empty(), "incomplete disassembly: " + path.string());
}

// Match the longest contiguous equal runs, ignoring popular anchors on long
// listings. Context lines and changes retain the original instruction text.
struct Range { size_t a, end_a, b, end_b; };
struct Match { size_t a, b, count; };

string UnifiedDiff(const Strings& a, const Strings& b) {
  if (a == b) return {};
  std::map<string, std::vector<size_t>> positions;
  for (size_t j = 0; j < b.size(); ++j) positions[b[j]].push_back(j);
  std::vector<Range> pending{{0, a.size(), 0, b.size()}};
  std::vector<Match> matches;
  while (!pending.empty()) {
    const auto r = pending.back();
    pending.pop_back();
    Match best{r.a, r.b, 0};
    std::map<size_t, size_t> previous;
    for (size_t i = r.a; i < r.end_a; ++i) {
      std::map<size_t, size_t> current;
      const auto& indices = positions[a[i]];
      if (b.size() < 200 || indices.size() <= b.size() / 100 + 1) {
        for (auto j : indices) {
          if (j < r.b) continue;
          if (j >= r.end_b) break;
          const auto length = current[j + 1] = previous[j] + 1;
          if (length > best.count) best = {i + 1 - length, j + 1 - length, length};
        }
      }
      previous.swap(current);
    }
    while (best.a > r.a && best.b > r.b && a[best.a - 1] == b[best.b - 1]) {
      --best.a;
      --best.b;
      ++best.count;
    }
    while (best.a + best.count < r.end_a && best.b + best.count < r.end_b &&
           a[best.a + best.count] == b[best.b + best.count]) ++best.count;
    if (!best.count) continue;
    matches.push_back(best);
    if (best.a > r.a && best.b > r.b) pending.push_back({r.a, best.a, r.b, best.b});
    if (best.a + best.count < r.end_a && best.b + best.count < r.end_b)
      pending.push_back({best.a + best.count, r.end_a, best.b + best.count, r.end_b});
  }
  std::ranges::sort(matches, {}, &Match::a);
  matches.push_back({a.size(), b.size(), 0});
  std::vector<Range> edits;
  size_t x = 0, y = 0;
  for (const auto& match : matches) {
    if (match.a != x || match.b != y) edits.push_back({x, match.a, y, match.b});
    x = match.a + match.count;
    y = match.b + match.count;
  }
  auto label = [](size_t start, size_t end) {
    const auto length = end - start;
    return std::to_string(start + (length != 0)) + (length == 1 ? "" : "," + std::to_string(length));
  };
  string diff = "--- original\n+++ emitted\n";
  for (size_t i = 0; i < edits.size();) {
    const auto first = edits[i];
    const auto context = std::min<size_t>(3, first.a);
    x = first.a - context;
    y = first.b - context;
    auto last = i;
    while (last + 1 < edits.size() && edits[last + 1].a <= edits[last].end_a + 6) ++last;
    const auto end_a = std::min(a.size(), edits[last].end_a + 3);
    const auto end_b = std::min(b.size(), edits[last].end_b + 3);
    diff += "@@ -" + label(x, end_a) + " +" + label(y, end_b) + " @@\n";
    for (; i <= last; ++i) {
      const auto edit = edits[i];
      while (x < edit.a) diff += " " + a[x++];
      while (x < edit.end_a) diff += "-" + a[x++];
      for (auto j = edit.b; j < edit.end_b; ++j) diff += "+" + b[j];
    }
    while (x < end_a) diff += " " + a[x++];
  }
  return diff;
}

string Adapt(const fs::path& path) {
  // Only remove quotes from identifier export aliases, on both sides.
  static const std::regex alias(R"alias( as "([A-Za-z_$][\w$]*)")alias");
  return std::regex_replace(NormalizeNewlines(Read(path)), alias, " as $1");
}

void Logged(const Strings& command, const fs::path& log) {
  try {
    const auto result = cli_fixture::RunCombined(command, 120s);
    Write(log, result.output);
    Require(result.status == 0, "SDK command failed: " + log.string());
  } catch (const std::runtime_error& error) {
    if (!fs::exists(log)) Write(log, string(error.what()) + "\n");
    throw;
  }
}

string SdkPath(const fs::path& path) {
  return fs::relative(path).generic_string();
}

Strings CompileModule(const fs::path& compiler, const fs::path& source,
                      const fs::path& abc, const string& record, const string& mode) {
  Strings command{compiler.string(), "--module", "--merge-abc", "--record-name=" + record,
                  "--source-file=input.js", "--extension=js", "--output=" + SdkPath(abc)};
  if (mode != "default") {
    Require(mode == "O0" || mode == "O1", "unknown SDK mode: " + mode);
    command.push_back("--opt-level=" + mode.substr(1));
  }
  command.push_back(SdkPath(source));
  Logged(command, fs::path(abc).replace_extension(".compile.log"));
  return command;
}

}  // namespace sdk_roundtrip

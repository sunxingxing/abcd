// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "check_architecture.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>

namespace abcd::architecture {
namespace {
namespace fs = std::filesystem;
using std::string;
using View = std::string_view;

const std::map<View, std::set<View>> allowed{
    {"scratch", {}}, {"base", {}}, {"artifact", {"base"}}, {"elf", {"artifact"}},
    {"ir", {}}, {"graph", {"ir"}}, {"native", {"ir", "artifact", "graph", "scratch"}},
    {"arm64", {"native"}}, {"abi", {"native"}},
    {"factory", {"artifact", "arm64", "native", "abi", "elf"}},
    {"file", {"base"}}, {"abc", {"base", "file", "scratch"}},
    {"analysis", {"ir", "graph", "scratch", "base", "file", "abc"}},
    {"source", {"ir", "graph", "scratch", "base", "file", "abc", "analysis"}},
    {"structure", {"base", "file", "abc", "analysis", "source"}},
    {"corpus", {"base", "file", "abc"}},
    {"tools", {"artifact", "base", "file", "abc", "analysis", "source", "structure", "corpus"}},
};

View Layer(View path) {
  if (path == "src/phase_arena.h") return "scratch";
  if (path == "src/artifact/factory.cc") return "factory";
  if (path.starts_with("tests/")) return "tests";
  if (path.starts_with("tools/")) return "tools";
  if (path.starts_with("include/abcd/")) path.remove_prefix(13);
  else if (path.starts_with("src/")) path.remove_prefix(4);
  else return {};
  if (path == "corpus/abc_file.h" || path == "corpus/abc_file.cc" ||
      path == "corpus/windows_file.h" || path == "corpus/content_digest.h")
    return "file";
  const auto slash = path.find('/');
  return slash == View::npos ? "base" : path.substr(0, slash);
}

string IncludeIssue(View path, View source, string name, bool system) {
  std::replace(name.begin(), name.end(), '\\', '/');
  if (name.starts_with("abcd/")) name = "include/" + name;
  else if (!name.starts_with("src/") && !name.starts_with("include/") &&
           !name.starts_with("tests/") && !name.starts_with("tools/")) {
    if (system && !name.starts_with('.')) return {};
    name = (fs::path(path).parent_path() / name).generic_string();
  }
  const auto target = fs::path(name).lexically_normal().generic_string();
  if ((path == "src/corpus/abc_file.cc" && (target == "src/abc/constant_pool_cache.h" ||
                                          target == "src/abc/method_body_cache.h")) ||
      (path == "include/abcd/corpus/abc_file.h" && target == "include/abcd/abc/header.h"))
    return {};
  auto dest = Layer(target);
  if ((!dest.empty() && dest != source && !allowed.at(source).contains(dest)) ||
      (path.starts_with("include/") && target.starts_with("src/")))
    return "forbidden include " + string(source) + " -> " + string(dest) + ": " + target;
  return {};
}

bool Consume(View& text, View token) {
  if (!text.starts_with(token)) return false;
  text.remove_prefix(token.size());
  return true;
}

void Trim(View& text, View space = " \t\r\n\f\v") {
  text.remove_prefix(std::min(text.size(), text.find_first_not_of(space)));
}

// Skip literals as units. Searching for the matching raw delimiter avoids
// interpreting generated C++ inside renderer templates as production code.
void SkipLiteral(View& text) {
  if (text.starts_with("R\"")) {
    const auto open = text.substr(0, 19).find('(');
    if (open != View::npos && text.substr(2, open - 2).find_first_of(" )\\\t\r\n") == View::npos) {
      const auto close = ")" + string(text.substr(2, open - 2)) + "\"";
      const auto end = text.find(close, open + 1);
      text.remove_prefix(end == View::npos ? text.size() : end + close.size());
      return;
    }
    text.remove_prefix(1);
  }
  const char quote = text.front();
  text.remove_prefix(1);
  while (!text.empty()) {
    const auto c = text.front();
    text.remove_prefix(1);
    if (c == quote || c == '\n') break;
    if (c == '\\' && !text.empty()) text.remove_prefix(1);
  }
}

bool HostOrder(View token, View rest) {
  if (token == "endian") {
    Trim(rest);
    if (!Consume(rest, "::")) return false;
    Trim(rest);
    return Consume(rest, "native") && (rest.empty() ||
        !(std::isalnum(static_cast<unsigned char>(rest.front())) || rest.front() == '_'));
  }
  return token == "__BYTE_ORDER" || token == "__BYTE_ORDER__" ||
         token == "__LITTLE_ENDIAN__" || token == "__BIG_ENDIAN__" ||
         token == "__ARMEB__" || token == "__ARMEL__" ||
         token == "__AARCH64EB__" || token == "__AARCH64EL__";
}

bool Analysis(View token) {
  static const std::set<View> calls{
      "PlanControl", "BuildPostdominators", "BuildControlPlan", "BuildControlSkeleton",
      "BuildRecoveryFlow", "BuildDominators", "BuildEdgeDominance", "BuildValueEdgeDominance",
      "BuildExceptionEdgeDominance", "SolveFlowNormalKinds", "AnalyzeFlowNormalKinds",
      "SolveProjectionDomains", "ResolveSealedCalls", "RecoverDispatch",
      "DescribeCalls", "ProveRegisterTargets", "ProveRegisterReads"};
  return calls.contains(token);
}

void Inspect(const string& path, View text, std::vector<string>& issues) {
  const auto source = Layer(path);
  size_t line = 1, reported = 0;
  auto report = [&](const string& reason) {
    issues.push_back(path + ":" + std::to_string(line) + ": " + reason);
  };
  if (!allowed.contains(source)) {
    report("unclassified production layer " + string(source));
    return;
  }
  const bool printer = path == "src/source/tree_printer.cc" || path == "src/arm64/render.cc";
  const bool shared = source == "graph" || source == "ir";
  // Replace comments with whitespace before resolving qualified names and
  // calls. Retain line breaks so diagnostics point at the original token.
  string code(text);
  bool start = true;
  while (!text.empty()) {
    const auto before = text;
    if (Consume(text, "//")) {
      text.remove_prefix(std::min(text.size(), text.find('\n')));
    } else if (Consume(text, "/*")) {
      auto end = text.find("*/");
      text.remove_prefix(end == View::npos ? text.size() : end + 2);
    } else if (start && Consume(text, "#")) {
      Trim(text, " \t");
      if (Consume(text, "include")) {
        Trim(text, " \t");
        const bool system = Consume(text, "<");
        if (system || Consume(text, "\"")) {
          const auto end = text.find_first_of(system ? ">\n" : "\"\n");
          if (end != View::npos && text[end] != '\n') {
            auto issue = IncludeIssue(path, source, string(text.substr(0, end)), system);
            if (!issue.empty()) report(issue);
            text.remove_prefix(end + 1);
          }
        }
      }
      start = false;
    } else if (text.starts_with("R\"") || text.front() == '"' ||
               (text.front() == '\'' && !(text.size() > 1 && text.size() < code.size() &&
                 std::isxdigit(static_cast<unsigned char>(text.data()[-1])) &&
                 std::isxdigit(static_cast<unsigned char>(text[1]))))) {
      SkipLiteral(text);
      start = false;
    } else {
      const char c = text.front();
      if (c == '\n') ++line;
      if (c != ' ' && c != '\t') start = c == '\n';
      text.remove_prefix(1);
      continue;
    }
    for (auto i = code.size() - before.size(); i < code.size() - text.size(); ++i) {
      if (code[i] == '\n') {
        ++line;
        start = true;
      } else {
        code[i] = ' ';
      }
    }
  }
  line = 1;
  text = code;
  while (!text.empty()) {
    auto word = [](unsigned char c) { return std::isalnum(c) || c == '_'; };
    if (!word(text.front())) {
      if (text.front() == '\n') ++line;
      text.remove_prefix(1);
      continue;
    }
    auto token = text.substr(0, std::find_if_not(text.begin(), text.end(), word) - text.begin());
    text.remove_prefix(token.size());
    if (source != "tools" && reported != line && token.size() >= 6 &&
        std::ranges::search(token, View("budget"), [](unsigned char x, char y) {
          return std::tolower(x) == y;
        }).begin() != token.end()) {
      report("resource budget in engine code");
      reported = line;
    }
    if (shared && HostOrder(token, text)) report("host byte order in shared analysis");
    if (printer && Analysis(token)) {
      auto rest = text;
      Trim(rest);
      if (rest.starts_with('(')) report("printer starts analysis: " + string(token) + "(");
    }
  }
}
}  // namespace

std::vector<string> Check(const fs::path& root) {
  std::vector<string> files, issues;
  for (auto folder : {"include/abcd", "src", "tools"}) {
    if (!fs::is_directory(root / folder))
      throw std::runtime_error(string("Missing production directory: ") + folder);
    for (const auto& entry : fs::recursive_directory_iterator(root / folder)) {
      const auto ext = entry.path().extension();
      if (ext == ".cc" || ext == ".cpp" || ext == ".h" || ext == ".hpp" || ext == ".inc")
        files.push_back(entry.path().lexically_relative(root).generic_string());
    }
  }
  if (files.empty()) throw std::runtime_error("No production files");
  std::sort(files.begin(), files.end());
  for (const auto& path : files) {
    std::ifstream input(root / path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read " + path);
    Inspect(path, string(std::istreambuf_iterator<char>(input), {}), issues);
  }
  return issues;
}
}  // namespace abcd::architecture

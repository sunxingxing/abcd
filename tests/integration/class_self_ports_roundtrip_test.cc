// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <regex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using std::string;
using Strings = std::vector<string>;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::FileDigest;
using isa_oracle::Json;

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

struct Assembly {
  Strings lines, order;
  std::map<string, string> methods;

  explicit Assembly(const fs::path& path) {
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
};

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

struct Suite {
  fs::path engine, probe, fixtures, root, compiler, disassembler;

  void Logged(const Strings& command, const fs::path& log) const {
    try {
      const auto result = cli_fixture::RunCombined(command, 120s);
      Write(log, result.output);
      Require(result.status == 0, "SDK command failed: " + log.string());
    } catch (const std::runtime_error& error) {
      if (!fs::exists(log)) Write(log, string(error.what()) + "\n");
      throw;
    }
  }

  string SdkPath(const fs::path& path) const {
    return fs::relative(path).generic_string();
  }

  Assembly Disassemble(const fs::path& abc, const fs::path& listing, const fs::path& log) const {
    Logged({disassembler.string(), SdkPath(abc), SdkPath(listing)}, log);
    return Assembly(listing);
  }

  Json Verify(const fs::path& abc, const fs::path& log, bool certificate_only) const {
    Strings command{probe.string(), abc.string()};
    // Only the exporter resolves the module load in completed_self. Its
    // isolated creator probe verifies the raw scope certificate instead.
    if (certificate_only) command.push_back("--certificate-only");
    command.push_back("--current-contract");
    const auto result = cli_fixture::RunCombined(command);
    Write(log, NormalizeNewlines(result.output));
    Require(result.status == 0, abc.string() + ": raw verification failed\n" + result.output);
    return {{"layer", certificate_only ? "raw_scope" : "raw_scope_and_ports"},
            {"status", "pass"}, {"returncode", result.status}};
  }

  void Compare(const string& name, const string& suffix, Json& comparisons) const {
    const auto fixture = name + suffix;
    const auto directory = root / fixture;
    Require(fs::create_directory(directory), directory.string());
    const auto exported = directory / "export";
    const auto input = fixtures / (fixture + ".abc");
    RunChecked({engine.string(), input.string(), exported.string(), "--workers", "8",
                "--value-source", "--language-source", "--debug-artifacts"});
    const auto manifest = Json::parse(Read(exported / "manifest.json"));
    const Json* complete = nullptr;
    for (const auto& record : manifest.at("records")) {
      if (!record.contains("source_status") || record.at("source_status") != 0) continue;
      Require(!complete, "multiple successful records: " + fixture);
      complete = &record;
    }
    Require(complete, "no successful record: " + fixture);
    const auto source = exported / complete->at("source").get<string>();
    Write(directory / "emitted.js", Adapt(source));
    Write(directory / "original.js", Adapt(fixtures / (name + ".js")));

    for (const string mode : {"default", "O0", "O1"}) {
      Json commands = Json::array(), proofs = Json::object();
      auto compile = [&](const string& side) {
        const auto base = mode + "-" + side;
        const auto abc = directory / (base + ".abc");
        Strings command{compiler.string(), "--module", "--merge-abc", "--record-name=" + source.stem().string(),
                        "--source-file=input.js", "--extension=js", "--output=" + SdkPath(abc)};
        if (mode != "default") command.push_back("--opt-level=" + mode.substr(1));
        command.push_back(SdkPath(directory / (side + ".js")));
        commands.push_back(command);
        Logged(command, directory / (base + ".compile.log"));
        auto assembly = Disassemble(abc, directory / (base + ".pa"), directory / (base + ".disasm.log"));
        proofs[side] = Verify(abc, directory / (base + ".proof.log"), name == "completed_self");
        return assembly;
      };
      const auto original = compile("original");
      const auto emitted = compile("emitted");
      if (mode == (suffix.empty() ? "O0" : "O1")) {
        // Stage the frozen bytes under the run root even when the fixture
        // directory is on another volume or outside a WSL-mounted drive.
        const auto local = fs::absolute(input.filename());
        fs::copy_file(input, local);
        const auto frozen = Disassemble(local, directory / "fixture-original.pa", directory / "fixture-disasm.log");
        Require(frozen.methods == original.methods, fixture + ": original ABC method comparison failed");
      }

      const auto label = fixture + "/" + mode;
      Require(original.methods.size() == emitted.methods.size(), label + ": method count mismatch");
      Json methods = Json::array();
      for (const auto& method : original.order) {
        Require(emitted.methods.contains(method), label + ": missing " + method);
        methods.push_back({{"method", method}, {"identical", original.methods.at(method) == emitted.methods.at(method)}});
      }
      // Report exact differences, including metadata outside function bodies.
      Write(directory / (mode + ".diff"), UnifiedDiff(original.lines, emitted.lines));
      comparisons.push_back({{"fixture", fixture}, {"mode", mode}, {"identical", original.lines == emitted.lines},
                             {"raw_port_verification", proofs}, {"methods", methods}, {"commands", commands}});
    }
  }

  void Run() const {
    const auto digest = FileDigest(compiler);
    Json comparisons = Json::array();
    for (const string name : {"self", "outer", "branches", "constructor_throw", "completed", "completed_throw",
                              "completed_self", "reentry", "accessors", "member_nested", "member_throwing"}) {
      for (const auto* suffix : {"", "-O1"}) Compare(name, suffix, comparisons);
    }
    const Json report{{"compiler", compiler.string()}, {"sha256", digest}, {"comparisons", comparisons}};
    Write(root / "summary.json", report.dump(2) + "\n");
    size_t identical = 0, passed = 0, unverified = 0;
    for (const auto& row : comparisons) {
      if (row.at("identical") == true) ++identical;
      for (const auto& proof : row.at("raw_port_verification")) {
        if (proof.at("status") == "pass") ++passed;
        else ++unverified;
      }
    }
    std::cout << Json{{"comparisons", comparisons.size()}, {"identical", identical},
                      {"different", comparisons.size() - identical},
                      {"raw_port_verification", {{"pass", passed}, {"unverified", unverified}}},
                      {"sha256", digest}} << '\n';
  }
};

}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 7,
          "usage: class_self_ports_roundtrip_test engine probe fixtures output compiler disassembler");
  for (const auto* tool : {argv[5], argv[6]}) {
    if (!fs::is_regular_file(tool)) {
      std::cerr << "Missing SDK tool: " << tool << '\n';
      return 77;
    }
  }
  const Suite suite{fs::absolute(argv[1]), fs::absolute(argv[2]), fs::canonical(argv[3]),
                    Unique(fs::absolute(argv[4]), "run-"), fs::absolute(argv[5]), fs::absolute(argv[6])};
  fs::current_path(suite.root);
  cli_fixture::Workspace workspace;
  suite.Run();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

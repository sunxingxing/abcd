// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>
#ifndef _WIN32
#include <sys/stat.h>
#endif

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;
using Strings = std::vector<string>;
using Tree = std::map<fs::path, string>;
constexpr unsigned kRecords = 24;

void Write(const fs::path& path, const string& text) {
  std::ofstream out(path, std::ios::binary);
  out << text;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

Tree Files(const fs::path& root) {
  Tree tree;
  for (const auto& entry : fs::recursive_directory_iterator(root)) {
    if (entry.is_regular_file()) tree.emplace(entry.path().lexically_relative(root), Read(entry.path()));
  }
  return tree;
}

void Compile(const fs::path& compiler) {
  string entries;
  for (unsigned i = 0; i < kRecords; ++i) {
    const string name = (i < 10 ? "parallel_0" : "parallel_") + std::to_string(i);
    const string source = name + ".js";
    string body;
    for (unsigned j = 0; j < i % 8; ++j) body += "input += 1;";
    Write(source, "export function value(input) { " + body + " return input + " + std::to_string(i) + "; }\n");
    // Paths inside the response file must also be relative for Windows es2abc under WSL.
    entries += source + ";" + name + ";module;" + source + ";workers\n";
  }
  Write("entries", entries);
  RunChecked({compiler.string(), "--module", "--merge-abc", "--extension=js", "--output=batch.abc", "@entries"});
}

void UnsetDebugArtifacts() {
#ifdef _WIN32
  Require(_wputenv_s(L"ABCD_DEBUG_ARTIFACTS", L"") == 0, "unset ABCD_DEBUG_ARTIFACTS");
#else
  Require(unsetenv("ABCD_DEBUG_ARTIFACTS") == 0, "unset ABCD_DEBUG_ARTIFACTS");
#endif
}

void SetCache(const fs::path& path) {
#ifdef _WIN32
  const auto status = _wputenv_s(L"ABCD_CACHE_DIR", path.c_str());
#else
  const auto status = setenv("ABCD_CACHE_DIR", path.c_str(), 1);
#endif
  Require(status == 0, "set ABCD_CACHE_DIR");
}

bool AtLeast(const Json& value, int minimum) {
  return value.is_number() && value >= minimum;
}

bool SupportsPrivateCache() {
#ifdef _WIN32
  return true;
#else
  // Probe independently of the CLI. Some mounted volumes grant group
  // and other permissions even when mkdir explicitly requests 0700.
  Require(::mkdir("permission-probe", S_IRWXU) == 0, "cannot probe private directory permissions");
  const auto permissions = fs::status("permission-probe").permissions();
  return (permissions & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none;
#endif
}

void CheckServiceThreads(const Json& performance) {
  Require(performance.at("io_workers") == 1 && performance.at("coordinator_threads") == 1, performance.dump());
}

struct Suite {
  string tool, abc;

  Tree CompareWorkers(bool debug) const {
    const string mode = debug ? "debug" : "source";
    Tree baseline;
    Json baseline_calls;
    for (unsigned count : {1u, 8u}) {
      const auto out = mode + "-" + std::to_string(count);
      Strings args{tool, abc, out, "--workers", std::to_string(count), "--performance-summary"};
      if (debug) args.push_back("--debug-artifacts");
      const auto report = Json::parse(RunChecked(args));
      Require(report.at("workers") == count, report.dump());
      const auto& performance = report.at("performance");
      CheckServiceThreads(performance);
      Require(performance.at("source_index_builds") == 1, performance.dump());
      Require(performance.at("record_schedule") == (count == 1 ? "input_order" : "bytecode_buckets"),
              performance.dump());
      Require(AtLeast(performance.at("record_schedule_wall_ns"), 0) && performance.at("workers") == count &&
              AtLeast(performance.at("writer_work_ns"), 1) && AtLeast(performance.at("source_bytes"), 1) &&
              AtLeast(performance.at("peak_output_bytes"), 1), performance.dump());
      Require(performance.at("phases").is_object(), performance.dump());
      Json calls = Json::object();
      for (const auto& [phase, values] : performance.at("phases").items()) calls[phase] = values.at("calls");
      if (count == 1) {
        baseline = Files(out);
        baseline_calls = calls;
      } else {
        auto parallel = Files(out);
        Require(parallel == baseline, mode + ": output tree differs by worker count");
        Require(calls == baseline_calls, mode + ": phase calls differ " + baseline_calls.dump() + " / " + calls.dump());
        if (debug) return parallel;
      }
    }
    return baseline;
  }

  void CheckPolicies(const Tree& debug) const {
    for (const string policy : {"auto", "balanced", "performance", "efficiency"}) {
      const auto report = Json::parse(RunChecked({tool, "d", abc, "-o", policy, "--cpu-policy=" + policy,
                                                  "--performance-summary"}));
      const auto& performance = report.at("performance");
      const auto& cpu = performance.at("cpu");
      const auto& recovery = report.at("recovery");
      const auto selected = recovery.at("selected").get<std::uint64_t>();
      std::cout << policy << ' ' << report.at("workers") << ' ' << cpu << ' '
                << performance.at("record_schedule_wall_ns") << std::endl;
      Require(cpu.at("policy") == policy && recovery.at("complete") == kRecords, report.dump());
      CheckServiceThreads(performance);
      const auto claims = cpu.at("performance_claims").get<std::uint64_t>() +
                          cpu.at("efficiency_claims").get<std::uint64_t>() +
                          cpu.at("system_claims").get<std::uint64_t>();
      Require(claims == selected, report.dump());
      Require(cpu.at("coordinator_efficiency_applied") == false && cpu.at("writer_efficiency_applied") == false &&
              AtLeast(performance.at("source_submit_wait_ns"), 0), performance.dump());
      const auto fast = cpu.at("performance_cores").get<std::uint64_t>();
      const auto efficient = cpu.at("efficiency_cores").get<std::uint64_t>();
      if (policy == "auto") {
        Require(cpu.at("mechanism") == "system" &&
                report.at("workers") == std::min(cpu.at("available_threads").get<std::uint64_t>(), selected),
                report.dump());
      } else if (fast && efficient) {
        const auto count = policy == "balanced" ? fast + efficient : policy == "performance" ? fast : efficient;
        Require(report.at("workers") == std::min(count, selected), report.dump());
        if (policy == "performance") Require(cpu.at("efficiency_workers") == 0, cpu.dump());
        if (policy == "efficiency") Require(cpu.at("performance_workers") == 0, cpu.dump());
      }
    }
    // Match the baseline cache settings while exercising opposite queue ends.
    for (const string policy : {"performance", "efficiency"}) {
      const auto out = "debug-" + policy;
      RunChecked({tool, abc, out, "-j8", "--cpu-policy", policy, "--debug-artifacts"});
      Require(Files(out) == debug, out + ": debug artifacts differ from debug-8");
    }
  }

  void CheckSelection(const Tree& release, const Tree& debug) const {
    Require(release.size() == kRecords, "unexpected source file count");
    for (const auto& file : release) Require(file.first.extension() == ".mjs", file.first.string());
    const auto manifest = Json::parse(debug.at("manifest.json"));
    struct Record {
      string entity;
      fs::path path;
    };
    std::vector<Record> records;
    for (const auto& row : manifest.at("records")) {
      if (!row.value("source_complete", false)) continue;
      const fs::path source = row.at("source").get<string>();
      Require(!source.empty() && *source.begin() == "sources", source.string());
      const auto path = source.lexically_relative("sources");
      Require(debug.at(source) == release.at(path), "debug source differs: " + source.string());
      records.push_back({std::to_string(row.at("entity").get<std::uint64_t>()), path});
    }
    Require(records.size() == kRecords, "unexpected complete record count");
    const bool cacheable = SupportsPrivateCache();
    SetCache(fs::absolute("selected-cache"));
    auto selected = [&](const string& name, std::size_t first, std::size_t end) {
      string entities;
      Tree expected;
      for (auto i = first; i < end; ++i) {
        entities += records[i].entity + "\n";
        expected.emplace(records[i].path, release.at(records[i].path));
      }
      Write("selected.txt", entities);
      const auto report = Json::parse(RunChecked({tool, "d", abc, "-o", name, "-j8", "--performance-summary",
                                                  "--entities", "selected.txt"}));
      Require(report.at("recovery").at("complete") == end - first, report.dump());
      Require(Files(name) == expected, name + ": selected source tree mismatch");
      const auto& performance = report.at("performance");
      Require(performance.at("record_cache_enabled") == cacheable, report.dump());
      if (!cacheable)
        Require(!report.contains("record_cache_hits") && performance.at("cache_prefetched_bytes") == 0 &&
                performance.at("source_index_builds") == 1, report.dump());
      return report;
    };
    const auto cold = selected("prime", 0, 1);
    const auto partial = selected("partial", 0, 2);
    const auto warm = selected("selected-warm", 1, 2);
    if (!cacheable) {
      Require(Files("selected-cache").empty(), "untrusted directory received cached files");
      return;
    }
    Require(cold.at("record_cache_hits") == 0 && cold.at("performance").at("source_index_builds") == 1, cold.dump());
    Require(partial.at("record_cache_hits") == 1 && partial.at("performance").at("source_index_builds") == 1 &&
            partial.at("performance").at("cache_prefetched_bytes") == cold.at("performance").at("source_bytes"),
            partial.dump());
    Require(warm.at("record_cache_hits") == 1 && warm.at("performance").at("source_index_builds") == 0, warm.dump());
  }

  void CheckInvalidWorkers() const {
    const auto help = RunChecked({tool, "d", "--help"});
    Require(help.find("--workers <n>") != string::npos && help.find("Positive compute worker count") != string::npos, help);
    constexpr std::uint64_t limit = std::numeric_limits<unsigned>::max();
    for (const auto& bad : Strings{"0", std::to_string(limit + 1), "8x", "9999999999999999999999"}) {
      const auto out = "bad-" + bad;
      const auto result = cli_fixture::RunCombined({tool, abc, out, "--workers", bad});
      Require(result.status != 0 && !fs::exists(out), bad + ": " + result.output);
    }
  }
};
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: record_pipeline_export_test engine compiler");
  const auto tool = fs::absolute(argv[1]);
  const fs::path compiler = argv[2];
  if (!fs::is_regular_file(compiler)) {
    std::cerr << "Missing SDK tool: " << compiler << '\n';
    return 77;
  }
  const auto sdk = fs::absolute(compiler);
  cli_fixture::Workspace workspace;
  Compile(sdk);
  UnsetDebugArtifacts();
  SetCache("off");
  const Suite suite{tool.string(), fs::absolute("batch.abc").string()};
  const auto release = suite.CompareWorkers(false);
  const auto debug = suite.CompareWorkers(true);
  suite.CheckPolicies(debug);
  suite.CheckSelection(release, debug);
  suite.CheckInvalidWorkers();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <nlohmann/json.hpp>
#include <zlib.h>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using Json = nlohmann::json;
using std::string;
using Args = std::vector<string>;
using Tree = std::map<fs::path, string>;

string Utf8(const fs::path& path) {
  const auto bytes = path.u8string();
  return {bytes.begin(), bytes.end()};
}

fs::path Path(const string& bytes) {
  return std::u8string(bytes.begin(), bytes.end());
}

void Write(const fs::path& file, const string& data) {
  std::ofstream out(file, std::ios::binary);
  out << data;
  out.close();
  Require(out.good(), Utf8(file));
}

Tree Artifacts(const fs::path& root) {
  Tree files;
  for (const auto& item : fs::recursive_directory_iterator(root)) {
    if (item.is_regular_file()) files.emplace(item.path().lexically_relative(root), Read(item.path()));
  }
  return files;
}

std::set<fs::path> Entries() {
  std::set<fs::path> names;
  for (const auto& entry : fs::directory_iterator(".")) names.insert(entry.path().filename());
  return names;
}

void Contains(const string& text, const string& fragment) {
  Require(text.find(fragment) != string::npos, "missing " + fragment + " in " + text);
}

void SetCache(const fs::path& path) {
#ifdef _WIN32
  Require(_wputenv_s(L"ABCD_CACHE_DIR", path.c_str()) == 0, "set cache");
#else
  Require(setenv("ABCD_CACHE_DIR", path.c_str(), 1) == 0, "set cache");
#endif
}

bool PrivateDirectories() {
#ifndef _WIN32
  // Probe the filesystem independently of the CLI. WSL mounts without
  // metadata may ignore the owner-only mode requested by mkdir.
  constexpr char probe[] = "permission-probe";
  Require(mkdir(probe, 0700) == 0, "mkdir permission probe");
  struct stat info{};
  Require(lstat(probe, &info) == 0 && S_ISDIR(info.st_mode), "stat permission probe");
  Require(rmdir(probe) == 0, "remove permission probe");
  Require(info.st_uid == geteuid(), "unexpected permission probe owner");
  if (!(info.st_mode & (S_IRWXG | S_IRWXO))) return true;
#ifdef __linux__
  const auto release = Read("/proc/sys/kernel/osrelease");
  Require(release.find("microsoft") != string::npos || release.find("Microsoft") != string::npos,
          "mkdir ignored owner-only permissions outside WSL");
  return false;
#else
  throw std::runtime_error("mkdir ignored owner-only permissions");
#endif
#else
  return true;
#endif
}

fs::path UniqueFile(const fs::path& root, const std::regex& pattern) {
  fs::path match;
  for (const auto& item : fs::recursive_directory_iterator(root)) {
    if (!std::regex_match(Utf8(item.path().filename()), pattern)) continue;
    Require(match.empty(), "multiple cache entries: " + Utf8(item.path()));
    match = item.path();
  }
  Require(fs::is_regular_file(match), "expected one cache file");
  return match;
}

void Normalize(string& text) {
  // Match UTF-8 text-mode subprocess capture, including Windows CRLF.
  static_cast<void>(Json(text).dump());
  std::size_t end = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\r') {
      if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
      text[end++] = '\n';
    } else {
      text[end++] = text[i];
    }
  }
  text.resize(end);
}

struct Suite {
  string engine;
  fs::path fixture;
  bool diagnostics;
  const string sample = Utf8(u8"\u5e94\u7528 sample.abc");
  const string unicode = Utf8(fs::absolute(fs::path(u8"\u8f93\u5165 \u6587\u4ef6") / u8"\u5e94\u7528 \U00020000.abc"));
  const Json recovery{{"selected", 4}, {"complete", 1}, {"incomplete", 0}, {"approximate", 0},
                      {"structural_only", 3}, {"without_source", 0}};

  cli_fixture::SeparateResult Run(Args args, int expected = 0, const string& capture = "command") const {
    args.insert(args.begin(), engine);
    auto result = cli_fixture::RunSeparate(args, capture);
    Normalize(result.output);
    Normalize(result.error);
    if (result.status != expected) {
      throw std::runtime_error(Json(args).dump() + " status " + std::to_string(result.status) +
                               " stdout: " + result.output + " stderr: " + result.error);
    }
    return result;
  }

  Json Report(const Args& args, int expected = 0) const {
    return Json::parse(Run(args, expected).output);
  }

  std::array<Json, 2> Parallel(const Args& first, const Args& second) const {
    auto launch = [&](Args args, string capture) {
      return std::async(std::launch::async, [this, args, capture] {
        return Json::parse(Run(args, 0, capture).output);
      });
    };
    auto a = launch(first, "first");
    auto b = launch(second, "second");
    return {a.get(), b.get()};
  }

  std::size_t Help() const {
    const auto top = Run({"--help"}).output;
    Require(std::all_of(top.begin(), top.end(), [](unsigned char c) { return c < 128; }), top);
    for (auto key : {"d, decompile", "i, inspect", "--cpu-policy"}) Contains(top, key);
    Require(Run({}).output == top, top);
    const auto help = Run({"decompile", "--help"}).output;
    for (auto key : {"--output", "--require-complete", "--cpu-policy", "approximate_source",
                     "incomplete_source", "~r0000007b", "%26"}) Contains(help, key);
    std::smatch match;
    const std::regex workers(R"(--workers <n> +Positive compute worker count \(default: (\d+), available logical processors)");
    Require(std::regex_search(help, match, workers), help);
    const std::size_t automatic = std::stoul(match[1].str());
    Require(automatic >= 1, help);
    Require(help == Run({"d", "--help"}).output && help == Run({"help", "d"}).output &&
            help == Run({"help", "decompile"}).output, help);
    const auto inspect = Run({"inspect", "-h"}).output;
    Contains(inspect, "--json");
    Contains(inspect, "Alias: abcd i");
    Require(inspect == Run({"i", "--help"}).output && inspect == Run({"help", "i"}).output &&
            inspect == Run({"help", "inspect"}).output, inspect);
    Contains(top, help);
    Contains(top, inspect);
    const std::map<string, string> descriptions{
        {".mjs", "ES module"}, {".cjs", "CommonJS"}, {".js", "JavaScript script"}, {".ets", "ArkTS"},
        {"manifest.json", "Record status"}, {"dependencies.json", "Module requests"},
        {"records/*.record.json", "metadata"}, {"records/*.d.ts", "without bodies"},
        {"positions/*.entry-positions.json", "Bytecode"}, {"positions/*.method-positions.json", "Partial"}};
    for (const auto& [label, meaning] : descriptions) {
      std::istringstream lines(help);
      bool found = false;
      for (string line; std::getline(lines, line);) {
        line.erase(0, line.find_first_not_of(" \t"));
        if (line.starts_with(label + " ") && line.find(meaning) != string::npos) found = true;
      }
      Require(found, label);
    }
    const auto version = Run({"--version"}).output;
    Require(std::regex_match(version, std::regex(R"(abcd \d+\.\d+\.\d+ \((?:[0-9a-f]{12,40}|source-archive)\)\n)")),
            version);
    Require(Run({"-V"}).output == version, version);
    return automatic;
  }

  void Inspect() const {
    const auto before = Entries();
    auto mismatch = Report({"i", "--json", sample, "--target-profile=arm64"}, 2);
    Require(mismatch.at("error") == "profile_requires_native_input", mismatch.dump());
    const auto inspection = Run({"inspect", sample}).output;
    Contains(inspection, "Kind: dynamic");
    Require(inspection == Run({"i", sample}).output, inspection);
    const auto report = Report({"inspect", "--json", "--", "-sample.abc"});
    Require(report.at("kind") == "dynamic" && report.at("size_bytes") == fs::file_size(fixture) &&
            std::regex_match(report.at("abc_version").get<string>(), std::regex(R"(\d+\.\d+\.\d+\.\d+)")),
            report.dump());
    const auto alias = Report({"i", "--json", "--", "-sample.abc"});
    for (auto key : {"input", "kind", "abc_version", "size_bytes"}) Require(alias.at(key) == report.at(key), key);
    Require(Entries() == before, "inspect created files");
  }

  void CapturedPayload() const {
    auto payload = Read(fixture);
    Write("capture.abc", payload + "unrelated");
    const auto info = Report({"i", "--json", "capture.abc"});
    Require(info.at("kind") == "dynamic" && info.at("trailing_bytes") == 9 &&
            info.at("size_bytes") == payload.size() + 9, info.dump());
    const auto result = Report({"d", "--json", "capture.abc", "-o", "bounded"});
    Require(result.at("recovery") == recovery && result.at("trailing_bytes") == 9, result.dump());
    Run({"d", "capture.abc", "--require-complete", "-o", "bounded-strict"}, 1);
    payload.at(8) ^= 1;
    Write("bad-checksum.abc", payload + "unrelated");
    Run({"d", "bad-checksum.abc", "-o", "bad-payload"}, 1);
    Write("short.abc", Read(fixture).substr(0, payload.size() - 1));
    Run({"d", "short.abc", "-o", "short-payload"}, 1);
  }

  void Damaged() const {
    const auto raw = Read(fixture.parent_path() / "terminal_close_return-O0.abc");
    const string guard("\xfb\x14\x12\x9b\xdd\x00\x60\x04", 8);
    const auto pos = raw.find(guard);
    Require(pos != string::npos && raw.find(guard, pos + 1) == string::npos && pos >= 12, "instruction guard");
    for (int offset : {0, 3}) {
      auto bytes = raw;
      bytes[pos + offset] = static_cast<char>(0xff);
      Require(bytes.size() - 12 <= std::numeric_limits<uInt>::max(), "ABC too large");
      const auto checksum = adler32(1, reinterpret_cast<const Bytef*>(bytes.data() + 12),
                                    static_cast<uInt>(bytes.size() - 12));
      for (unsigned i = 0; i < 4; ++i) bytes[8 + i] = static_cast<char>((checksum >> (8 * i)) & 255);
      Write("damaged.abc", bytes);
      const auto out = "damaged-" + std::to_string(offset);
      const auto failure = Report({"d", "damaged.abc", "-o", out, "--json", "--workers", "8", "--debug-artifacts"}, 3);
      const auto manifest = Json::parse(Read(fs::path(out) / "manifest.json"));
      const auto& rows = manifest.at("records");
      Require(failure.at("recovery").at("without_source") == 1 && rows.size() > 1 &&
              failure.at("recovery").at("structural_only") == rows.size() - 1, failure.dump());
      std::size_t failed = 0;
      for (const auto& row : rows) {
        if (row.at("source_status") == 2) continue;
        ++failed;
        Require(row.at("source_status") == 3 &&
                row.at("source_causes").at(0).at("domain") == "abcd::abc::BodyError", row.dump());
      }
      Require(failed == 1, failure.dump());
    }
  }

  Json Debug() const {
    const auto named = Report({"decompile", "--output=explicit", sample, "--json", "--require-complete",
                               "--workers", "8", "--debug-artifacts"});
    const auto legacy = Report({sample, "legacy", "--require-complete", "--workers", "8", "--debug-artifacts"});
    Require(named.at("counts") == legacy.at("counts") && !legacy.contains("recovery") &&
            named.at("recovery") == recovery, named.dump() + legacy.dump());
    Damaged();
    const auto files = Artifacts("explicit");
    Require(files.contains("manifest.json") && !files.contains(".manifest-rows") && files == Artifacts("legacy"),
            "legacy debug tree");
    const auto alias = Report({"d", sample, "-o", "alias", "--json", "--require-complete",
                               "--workers", "8", "--debug-artifacts"});
    Require(alias.at("recovery") == recovery && files == Artifacts("alias"), alias.dump());

    fs::create_directory(Path(unicode).parent_path());
    fs::copy_file(Path(sample), Path(unicode));
    const auto inspected = Report({"inspect", "--json", unicode});
    Require(Path(inspected.at("input").get<string>()) == Path(unicode), inspected.dump());
    Contains(Run({"inspect", unicode}).output, "Input: " + unicode);
    const auto directory = fs::absolute(fs::path(u8"\u8f93\u51fa \u76ee\u5f55") / u8"\u8c03\u8bd5 \U00020000");
    const auto exported = Report({"d", unicode, "-o", Utf8(directory), "--json", "--workers", "8", "--debug-artifacts"});
    Require(Path(exported.at("output").get<string>()) == directory && exported.at("recovery") == recovery &&
            Artifacts(directory) == files, exported.dump());
    return Json::parse(files.at("manifest.json"));
  }

  Tree Defaults() const {
    const auto text = Run({"d", sample, "-j", "8"}).output;
    Contains(text, "complete");
    std::istringstream lines(text);
    string output;
    for (string line; std::getline(lines, line);) {
      if (line.starts_with("Output: ")) {
        output = line.substr(8);
        break;
      }
    }
    Require(!output.empty(), text);
    const auto root = fs::absolute(Path(output));
    const string suffix = R"(_\d{8}_\d{6}_\d{6})";
    Require(std::regex_match(Utf8(root.filename()), std::regex(Utf8(u8"\u5e94\u7528") + R"( sample\.abc)" + suffix)),
            output);
    const auto baseline = Artifacts(root);
    Require(std::any_of(baseline.begin(), baseline.end(), [](const auto& file) {
      return file.first.extension() == ".mjs";
    }) && !fs::exists(root / "manifest.json"), output);
    const auto repeated = Report({"d", sample, "-j8", "--json"});
    const auto next = fs::absolute(Path(repeated.at("output").get<string>()));
    Require(next != root && Artifacts(next) == baseline, repeated.dump());
    const string name = Utf8(u8"\u65e0\u6269\u5c55\u540d");
    fs::copy_file(Path(sample), Path(name));
    const auto extensionless = Report({"d", name, "-j8", "--json"});
    const auto result = extensionless.at("output").get<string>();
    Require(std::regex_match(result, std::regex(name + suffix)) && Artifacts(Path(result)) == baseline, result);
    return baseline;
  }

  void Workers(std::size_t automatic, const Tree& baseline) const {
    for (auto invalid : {"0", "4294967296"}) {
      const auto error = Run({"decompile", sample, "-j", invalid}, 2).error;
      Contains(error, "--workers");
      Require(Run({"d", sample, "-j", invalid}, 2).error == error, error);
    }
    Contains(Run({"d", sample, "--cpu-policy=invalid"}, 2).error, "--cpu-policy");
    Contains(Run({"d", sample, "--cpu-policy", "auto", "--cpu-policy=balanced"}, 2).error, "--cpu-policy");
    for (const string mode : {"auto", "balanced", "performance", "efficiency"}) {
      const auto report = Report({"d", sample, "-o", mode, "-j8", "--cpu-policy", mode, "--performance-summary"});
      const auto& cpu = report.at("performance").at("cpu");
      const auto selected = report.at("recovery").at("selected").get<std::size_t>();
      auto sum = [&](const string& suffix) {
        return cpu.at("performance_" + suffix).get<std::size_t>() + cpu.at("efficiency_" + suffix).get<std::size_t>() +
               cpu.at("system_" + suffix).get<std::size_t>();
      };
      Require(cpu.at("policy") == mode && sum("workers") == std::min<std::size_t>(8, selected) &&
              sum("claims") == selected, cpu.dump());
      if (cpu.at("performance_cores") == 0 || cpu.at("efficiency_cores") == 0) {
        Require(cpu.at("mechanism") == "system" && cpu.at("system_claims") == selected, cpu.dump());
      }
      Require(Artifacts(mode) == baseline, mode);
    }
    const auto standard = Report({"d", sample, "-o", "automatic", "--json"});
    Require(standard.at("workers") == std::min(automatic, standard.at("recovery").at("selected").get<std::size_t>()),
            standard.dump());
    const auto single = Report({"d", sample, "-o", "single", "-j1", "--json"});
    Require(single.at("workers") == 1, single.dump());
    const auto upper = Report({"d", sample, "-o", "upper", "-j", std::to_string(automatic + 1), "--json"});
    Require(upper.at("workers") == std::min(automatic + 1, upper.at("recovery").at("selected").get<std::size_t>()),
            upper.dump());
    Contains(Run({"decompile", sample, "-o"}, 2).error, "--output");
    Contains(Run({"decompile", "missing.abc"}, 1).error, "cannot open input");
    Run({"decompile", "-odash/", "-j8", "--", "-sample.abc"});
    Require(Artifacts("dash") == baseline, "dash input");
    const auto plain = Report({"decompile", sample, "-o", "plain", "-j8", "--json", "--require-complete"});
    Require(plain.at("recovery") == recovery && Artifacts("plain") == baseline, plain.dump());
  }

  void Shards() const {
    const auto no_source = Utf8(u8"\u6ca1\u6709\u6e90\u7801");
    const auto only = Run({"d", unicode, "-o", no_source, "-j8", "--shard=0/4"}, 3);
    Contains(only.error, "no source files were recovered");
    Contains(only.error, "--debug-artifacts");
    Require(fs::is_directory(Path(no_source)) && Artifacts(Path(no_source)).empty(), no_source);
    for (const auto& entry : Entries()) Require(!Utf8(entry).starts_with(no_source + ".partial."), Utf8(entry));
    const auto unselected = Run({"d", unicode, "-o", "not-selected", "-j8", "--shard=7/8", "--performance-summary"}, 3);
    const auto report = Json::parse(unselected.output);
    Require(report.at("recovery").at("selected") == 0 && report.at("performance").at("source_index_builds") == 0 &&
            report.at("output") == "not-selected", unselected.output);
    Contains(unselected.error, "no records were selected");
    Require(fs::is_directory("not-selected") && Artifacts("not-selected").empty(), "not-selected");
    const auto diagnostic = Utf8(u8"\u7ed3\u6784\u8bca\u65ad");
    const auto debug = Report({"decompile", sample, "-o", diagnostic, "--workers", "8", "--debug-artifacts",
                               "--shard=0/4", "--json"}, 3);
    Require(Path(debug.at("output").get<string>()) == Path(diagnostic) &&
            fs::is_regular_file(Path(diagnostic) / "manifest.json"), debug.dump());
    const auto empty = Run({"decompile", sample, "-o", "empty", "-j8", "--shard=0/4", "--json",
                            "--require-complete"}, 3);
    const auto result = Json::parse(empty.output);
    auto expected = recovery;
    expected["selected"] = 1;
    expected["complete"] = 0;
    expected["structural_only"] = 1;
    Require(result.at("recovery") == expected && result.at("output") == "empty" &&
            fs::is_directory("empty") && Artifacts("empty").empty(), empty.output);
    Contains(empty.error, "--require-complete");
    Contains(Run({sample, "legacy-empty", "-j8", "--shard=0/4", "--require-complete"}, 3).error, "--require-complete");
    Require(fs::is_directory("legacy-empty") && Artifacts("legacy-empty").empty(), "legacy-empty");
    Contains(Run({"inspect", sample, "--require-complete"}, 2).error, "--require-complete");
    const auto error = Run({"i", sample, "-j", "2"}, 2).error;
    Require(error == Run({"inspect", sample, "-j", "2"}, 2).error, error);
  }

  void Collisions(const Tree& baseline) const {
    fs::create_directory("occupied-empty");
    Write("occupied-file", "keep");
    for (const string target : {"plain", "occupied-empty", "occupied-file"}) {
      auto snapshot = [&] {
        return fs::is_directory(target) ? Artifacts(target) : Tree{{fs::path{}, Read(target)}};
      };
      const auto before = snapshot();
      const auto collision = Report({"d", sample, "-o", target, "-j8", "--json"});
      const auto out = collision.at("output").get<string>();
      Require(std::regex_match(out, std::regex(target + "_[0-9a-f]{32}")) && Artifacts(Path(out)) == baseline &&
              snapshot() == before, collision.dump());
    }
    const Args args{"d", sample, "-o", "concurrent-output", "-j8", "--json"};
    const auto pair = Parallel(args, args);
    Require(pair[0].at("output") != pair[1].at("output"), "concurrent output collision");
    for (const auto& result : pair) {
      Require(Artifacts(Path(result.at("output").get<string>())) == baseline, result.dump());
    }
    for (const auto& entry : Entries()) Require(Utf8(entry).find(".partial.") == string::npos, Utf8(entry));
  }

  void Diagnostics(const Json& cold) const {
    for (auto key : {"memory_baseline_bytes", "memory_baseline_exceeded"}) Require(!cold.contains(key), key);
    if (diagnostics) {
      Require(cold.at("allocation_failure_observed") == false, cold.dump());
      const auto& rss = cold.at("peak_rss_bytes");
      Require(rss.is_null() || (rss.is_number() && rss >= 0), cold.dump());
    } else {
      for (auto key : {"allocation_failure_observed", "peak_rss_bytes", "process_limit", "address_space_limit_bytes"}) {
        Require(!cold.contains(key), key);
      }
    }
  }

  void Measured(const Tree& baseline) const {
    SetCache("off");
    const auto measured = Report({"d", unicode, "-o", "measured", "-j8", "--performance-summary"});
    const auto& timing = measured.at("performance");
    Require(timing.at("record_schedule") == "bytecode_buckets" && timing.at("record_cache_enabled") == false,
            measured.dump());
    const auto& slow = timing.at("slow_records");
    Require(slow.size() == 1 && slow.at(0).at("source_stem") == "completion_ports" &&
            slow.at(0).at("methods").get<long long>() > 0 && slow.at(0).at("recovery_wall_ns").get<long long>() > 0,
            slow.dump());
    auto metric = [&](const char* key) { return timing.at(key).get<long long>(); };
    Require(metric("peak_prepared_source_capacity_bytes") >= metric("source_bytes") && metric("source_bytes") > 0 &&
            metric("cache_open_wall_ns") == 0 && metric("source_index_builds") == 1, timing.dump());
    Require(metric("census_wall_ns") > 0 && metric("census_wall_ns") <= metric("source_index_wall_ns") &&
            metric("source_index_wall_ns") > 0 && metric("source_index_wall_ns") <= metric("setup_wall_ns") &&
            metric("pipeline_wall_ns") > 0 &&
            metric("pipeline_wall_ns") <= metric("export_wall_ns") - metric("setup_wall_ns"), timing.dump());
    Require(Artifacts("measured") == baseline, "uncached tree");
  }

  void DamageCache(const fs::path& cache, const Tree& baseline) const {
    SetCache(cache);
    const auto record = UniqueFile(cache, std::regex(R"(.*\.record)"));
    auto bytes = Read(record);
    Require(!bytes.empty(), "empty record slot");
    // Keep the length unchanged so only payload validation can reject it.
    bytes.back() ^= 1;
    Write(record, bytes);
    const auto rejected = Report({"d", unicode, "-o", "bad-digest", "-j8", "--json"});
    Require(rejected.at("record_cache_hits") == 0 && Artifacts("bad-digest") == baseline, rejected.dump());
    auto truncate = [](const fs::path& file) {
      auto contents = Read(file);
      Require(!contents.empty(), Utf8(file));
      contents.pop_back();
      Write(file, contents);
    };
    truncate(record);
    const auto repaired = Report({"d", unicode, "-o", "repaired", "-j8", "--performance-summary"});
    Require(repaired.at("performance").at("source_index_builds") == 1 && repaired.at("record_cache_hits") == 0 &&
            repaired.at("performance").at("census_cache_hit") == true, repaired.dump());
    truncate(UniqueFile(cache, std::regex(R"(sites-.*\.bin)")));
    Write(record, "broken");
    const auto rebuilt = Report({"d", unicode, "-o", "rebuilt", "-j8", "--performance-summary"});
    Require(rebuilt.at("performance").at("census_cache_hit") == false &&
            Artifacts("rebuilt") == Artifacts("cold") && Artifacts("repaired") == baseline, rebuilt.dump());
#ifndef _WIN32
    const auto shard = record.parent_path();
    const auto detached = fs::absolute("detached-shard");
    fs::rename(shard, detached);
    fs::create_directory_symlink(detached, shard);
    const auto linked = Report({"d", unicode, "-o", "linked-cache", "--json"});
    Require(linked.at("record_cache_hits") == 0 && Artifacts("linked-cache") == baseline, linked.dump());
    fs::remove(shard);
    fs::rename(detached, shard);
#endif
  }

  void WarmCache(const Json& manifest, const Json& cold, const Tree& baseline) const {
    const auto warm = Report({"d", unicode, "-o", "warm", "-j8", "--json"});
    Require(cold.at("record_cache_hits") == 0 && warm.at("record_cache_hits") == 1 &&
            cold.at("recovery") == warm.at("recovery") && warm.at("recovery") == recovery, warm.dump());
    Require(Artifacts("cold") == Artifacts("warm") && Artifacts("warm") == baseline, "cache output identity");
    const Json* record = nullptr;
    for (const auto& row : manifest.at("records")) {
      if (!row.value("source_complete", false)) continue;
      Require(!record, "multiple complete sources");
      record = &row;
    }
    Require(record != nullptr, "no complete source");
    const auto entities = fs::absolute(u8"\u9009\u62e9\u8bb0\u5f55.txt");
    Write(entities, std::to_string(record->at("entity").get<unsigned long long>()) + "\n");
    const auto selected = Report({"d", unicode, "-o", "selected", "-j8", "--performance-summary",
                                  "--entities", Utf8(entities)});
    Require(selected.at("performance").at("source_index_builds") == 0 && selected.at("record_cache_hits") == 1 &&
            selected.at("recovery").at("selected") == 1 && Artifacts("selected") == Artifacts("warm"), selected.dump());
    const auto measured = Report({"d", unicode, "-o", "measured-warm", "-j8", "--performance-summary"});
    const auto& timing = measured.at("performance");
    Require(measured.at("record_cache_hits") == 1 && timing.at("record_cache_enabled") == true &&
            timing.at("source_index_builds") == 0 && timing.at("census_wall_ns") == 0 &&
            timing.at("record_schedule") == "input_order" && timing.at("record_schedule_wall_ns") == 0 &&
            timing.at("source_index_wall_ns") == 0, measured.dump());
    const auto open = timing.at("cache_open_wall_ns").get<long long>();
    Require(timing.at("cache_prefetched_bytes") == timing.at("source_bytes") &&
            measured.at("recovery") == cold.at("recovery") && open >= 0 && open <= timing.at("setup_wall_ns").get<long long>() &&
            timing.at("slow_records").empty() && Artifacts("measured-warm") == Artifacts("warm"), measured.dump());
  }

  void Cache(const Json& manifest, const Tree& baseline) const {
    const bool private_dirs = PrivateDirectories();
    const auto cache = fs::absolute(u8"\u6e90\u7801 \u7f13\u5b58");
    SetCache(cache);
    const auto cold = Report({"d", unicode, "-o", "cold", "-j8", "--performance-summary"});
    const auto& timing = cold.at("performance");
    Require(timing.at("source_index_builds") == 1 && timing.at("io_workers") == 1 &&
            timing.at("coordinator_threads") == 1, cold.dump());
    Contains(Run({"d", unicode, "--shard=1,1/2"}, 2).error, "duplicate shard");
    const auto combined = Report({"d", unicode, "-o", "combined", "--shard=1,0/2", "--performance-summary"});
    Require(combined.at("recovery") == cold.at("recovery") && cold.at("recovery") == recovery &&
            Artifacts("combined") == Artifacts("cold") && Artifacts("cold") == baseline, combined.dump());
    Diagnostics(cold);
    if (!private_dirs) {
      for (const auto* report : {&cold, &combined}) {
        const auto& performance = report->at("performance");
        Require(performance.at("record_cache_enabled") == false && !report->contains("record_cache_hits") &&
                performance.at("source_index_builds") == 1 && performance.at("cache_open_wall_ns") == 0,
                report->dump());
      }
      Require(fs::is_directory(cache) && Artifacts(cache).empty(), "non-private cache accepted writes");
      std::cout << "Owner-only mkdir unavailable, verified cache refusal\n";
      Measured(baseline);
      return;
    }
    Require(combined.at("performance").at("source_index_builds") == 0, combined.dump());
    WarmCache(manifest, cold, baseline);
    const auto warm = Artifacts("warm");
    Measured(warm);
    DamageCache(cache, warm);

    SetCache(fs::absolute(u8"\u5171\u4eab\u7f13\u5b58"));
    const auto parallel = Parallel({"d", unicode, "-o", "parallel-a", "-j8", "--json"},
                                   {"d", unicode, "-o", "parallel-b", "-j8", "--json"});
    for (const auto& result : parallel) Require(result.at("recovery") == recovery, result.dump());
    Require(Artifacts("parallel-a") == baseline && Artifacts("parallel-b") == baseline, "concurrent cache output");
    const auto after = Report({"d", unicode, "-o", "after-parallel", "-j8", "--json"});
    Require(after.at("record_cache_hits") == 1, after.dump());
  }

  void Check() const {
    fs::copy_file(fixture, Path(sample));
    fs::copy_file(fixture, "-sample.abc");
    const auto automatic = Help();
    Inspect();
    const auto manifest = Debug();
    const auto baseline = Defaults();
    Workers(automatic, baseline);
    Shards();
    Collisions(baseline);
    Cache(manifest, baseline);
    CapturedPayload();
    Write("invalid.abc", "invalid ABC");
    const auto invalid = Report({"inspect", "--json", "invalid.abc"}, 1);
    const auto alias = Report({"i", "--json", "invalid.abc"}, 1);
    Require(alias.at("kind") == invalid.at("kind") && invalid.at("kind") == "invalid", invalid.dump());
  }
};
}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) try {
  Require(_wputenv_s(L"ABCD_DEBUG_ARTIFACTS", L"0") == 0, "disable debug artifacts");
#else
int main(int argc, char** argv) try {
  Require(setenv("ABCD_DEBUG_ARTIFACTS", "0", 1) == 0, "disable debug artifacts");
#endif
  Require(argc == 3 || argc == 4, "usage: abcd_cli_test executable fixture [diagnostics]");
  const auto engine = fs::absolute(argv[1]);
  const auto fixture = fs::absolute(argv[2]);
  const bool diagnostics = argc == 3 || Utf8(argv[3]) == "ON";
  SetCache("off");
  cli_fixture::Workspace workspace;
  Suite{Utf8(engine), fixture, diagnostics}.Check();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

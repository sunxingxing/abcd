// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using isa_oracle::FileDigest;
using Json = nlohmann::json;
using std::string;
using Number = std::uint64_t;
using Proof = std::tuple<string, string, bool>;
using Census = std::map<Proof, std::size_t>;
constexpr const char* metrics[] = {"wall_ns", "exclusive_wall_ns", "cpu_ns", "exclusive_cpu_ns"};

struct Options {
  fs::path tool, source, baseline, output, entities;
  std::uint32_t method = 0;
};

Options Parse(int argc, char** argv) {
  Options options;
  std::vector<string> positional;
  for (int i = 1; i < argc; ++i) {
    const string arg = argv[i];
    if (!arg.starts_with("--")) {
      positional.push_back(arg);
      continue;
    }
    const auto equal = arg.find('=');
    const auto name = arg.substr(0, equal);
    Require(equal != string::npos || i + 1 < argc, "missing value for " + name);
    const auto path = fs::absolute(equal == string::npos ? string(argv[++i]) : arg.substr(equal + 1));
    if (name == "--baseline") options.baseline = path;
    else if (name == "--output") options.output = path;
    else if (name == "--entities") options.entities = path;
    else throw std::invalid_argument("unknown option: " + name);
  }
  Require(positional.size() == 3,
          "usage: for_of_performance_test tool source method [--baseline tool --output dir] [--entities list]");
  Require(options.baseline.empty() || !options.output.empty(), "--baseline requires --output");
  options.tool = fs::absolute(positional[0]);
  options.source = fs::absolute(positional[1]);
  const auto& method = positional[2];
  const auto end = method.data() + method.size();
  const auto parsed = std::from_chars(method.data(), end, options.method);
  Require(parsed.ec == std::errc{} && parsed.ptr == end, "invalid method: " + method);
  return options;
}

struct ExportResult {
  Json profile, record, rss;
};

void Validate(const Json& profile, std::uint32_t method) {
  Require(profile.at("method_performance") == method && profile.at("dropped") == false,
          "wrong method or dropped samples");
  const auto& samples = profile.at("samples");
  Require(samples.is_array() && !samples.empty(), "no performance samples");
  Number total = 0;
  for (const auto& sample : samples) {
    if (sample.at("phase") == "method") total += sample.at("wall_ns").get<Number>();
    for (const auto* field : {"accounted_peak_bytes", "retained_bytes", "charged_work"})
      Require(!sample.contains(field), string("unexpected sample field: ") + field);
    Require(sample.at("wall_ns").get<Number>() >= sample.at("exclusive_wall_ns").get<Number>(),
            "invalid exclusive wall time");
    const auto& cpu = sample.at("cpu_ns");
    if (!cpu.is_null()) {
      const auto& exclusive = sample.at("exclusive_cpu_ns");
      Require(cpu.get<Number>() >= exclusive.get<Number>(), "invalid exclusive CPU time");
    }
  }
  Require(total > 0 && profile.at("method_wall_ns") == total, "incorrect total method wall time");
}

ExportResult Export(const Options& options, const fs::path& tool, const fs::path& output) {
  // The positional CLI emits a manifest only with debug artifacts enabled.
  std::vector<string> args{tool.string(), options.source.string(), output.string(),
                           "--value-source", "--performance-method", std::to_string(options.method),
                           "--debug-artifacts"};
  if (!options.baseline.empty() && !options.entities.empty())
    args.insert(args.end(), {"--entities", options.entities.string()});
  const auto result = cli_fixture::RunCombined(args);
  if (result.status != 0) throw std::runtime_error("export failed: " + result.output);

  // Diagnostics, export_started and the final summary share the captured stream.
  Json profile, summary;
  std::istringstream lines(result.output);
  for (string line; std::getline(lines, line);) {
    if (line.find("\"method_performance\"") != string::npos) {
      Require(profile.is_null(), "multiple method performance reports");
      profile = Json::parse(line);
    } else if (line.find("\"counts\"") != string::npos) {
      auto row = Json::parse(line, nullptr, false);
      if (row.contains("counts") && row.contains("workers")) summary = std::move(row);
    }
  }
  if (profile.is_null() || summary.is_null())
    throw std::runtime_error("missing method profile or export summary: " + result.output);
  Validate(profile, options.method);
  const auto manifest = Json::parse(cli_fixture::Read(output / "manifest.json"));
  for (const auto& record : manifest.at("records")) {
    if (record.at("entity") == profile.at("record"))
      return {std::move(profile), record, summary.value("peak_rss_bytes", Json(nullptr))};
  }
  throw std::runtime_error("profile record missing from manifest");
}

Census CountProofs(const Json& profile) {
  Census counts;
  for (const auto& sample : profile.at("samples")) {
    const auto phase = sample.at("phase").get<string>();
    if (phase != "close_solve" && phase != "port_solve" &&
        phase != "close_reuse" && phase != "close_entries") continue;
    if (sample.contains("input"))
      ++counts[{phase, sample.at("input").dump(), sample.at("verification").get<bool>()}];
  }
  return counts;
}

void CheckProofs(const Census& counts) {
  bool solve = false, verify = false, ports = false, entries = false, composed = false, reuse = false;
  for (const auto& [key, count] : counts) {
    const auto& [phase, input, verification] = key;
    if (phase == "close_solve" || phase == "port_solve") {
      Require(count == 1, "repeated " + phase + ": " + input);
      if (phase == "port_solve") ports = true;
      else if (verification) verify = true;
      else solve = true;
    } else if (phase == "close_entries") {
      entries = true;
    } else if (phase == "close_reuse") {
      reuse = true;
      Require(counts.contains({"close_solve", input, true}), "reuse without verified solve: " + input);
    }
  }
  Require(solve && verify, "expected both close derivation and verification");
  Require(entries, "missing close entry equations");
  Require(reuse, "missing close reuse");
  if (!ports) return;
  for (const auto& [key, count] : counts) {
    const auto& [phase, input, verification] = key;
    if (phase != "close_entries" || Json::parse(input).at("replay") != 1) continue;
    composed = true;
    Require(count == 1 && counts.contains({phase, input, !verification}),
            "missing or repeated composed entry proof: " + input);
  }
  Require(composed, "missing composed entry equations");
}

Json Summarize(const ExportResult& run, const Census& counts) {
  auto phases = Json::object();
  for (const auto& sample : run.profile.at("samples")) {
    auto& totals = phases[sample.at("phase").get<string>()];
    if (totals.is_null()) totals = Json::object();
    for (const auto* key : metrics) {
      if (sample.contains(key) && !sample.at(key).is_null())
        totals[key] = totals.value(key, Number{0}) + sample.at(key).get<Number>();
    }
  }
  auto proofs = Json::array();
  for (const auto& [key, count] : counts) {
    const auto& [phase, input, verification] = key;
    proofs.push_back({{"phase", phase}, {"identity", Json::parse(input)},
                      {"verification", verification}, {"count", count}});
  }
  return {{"phases", std::move(phases)}, {"peak_rss_bytes", run.rss}, {"counts", std::move(proofs)}};
}

Json Artifacts(const fs::path& output) {
  auto hashes = Json::object();
  for (const auto& entry : fs::recursive_directory_iterator(output)) {
    if (entry.is_regular_file())
      hashes[entry.path().lexically_relative(output).string()] = FileDigest(entry.path());
  }
  return hashes;
}

void Save(const fs::path& path, const Json& data) {
  std::ofstream file(path, std::ios::binary);
  file << data.dump(2) << '\n';
  file.close();
  Require(file.good(), "cannot write " + path.string());
}

Json Medians(const Json& runs) {
  Require(runs.size() == 5, "expected five measured exports");
  std::map<string, std::vector<Number>> observations;
  for (const auto& run : runs) {
    if (!run.at("peak_rss_bytes").is_null())
      observations["peak_rss_bytes"].push_back(run.at("peak_rss_bytes").get<Number>());
    for (const auto& [phase, totals] : run.at("phases").items()) {
      for (const auto* key : metrics) {
        if (totals.contains(key)) observations[phase + "." + key].push_back(totals.at(key).get<Number>());
      }
    }
  }
  auto result = Json::object();
  for (auto& [name, values] : observations) {
    if (values.size() != runs.size()) continue;
    std::sort(values.begin(), values.end());
    result[name] = {{"median", values[values.size() / 2]}, {"min", values.front()}, {"max", values.back()}};
  }
  return result;
}

void Compare(const Options& options) {
  const auto& out = options.output;
  Require(fs::create_directories(out), "comparison output already exists: " + out.string());
  const std::array<string, 2> names{"baseline", "candidate"};
  const std::array tools{options.baseline, options.tool};
  Json samples{{"baseline", Json::array()}, {"candidate", Json::array()}};
  Json expected, profile, record;
  // Alternate the order for one warmup pair and five measured pairs.
  for (int index = 0; index < 6; ++index) {
    for (int step = 0; step < 2; ++step) {
      const auto side = (index + step) % 2;
      const auto& name = names[side];
      const auto label = std::to_string(index) + "-" + name;
      auto run = Export(options, tools[side], out / label);
      const auto hashes = Artifacts(out / label);
      if (expected.is_null()) expected = hashes;
      Require(hashes == expected, label + ": artifact mismatch: " + run.record.dump());
      Save(out / (label + ".json"), run.profile);
      if (index) samples[name].push_back(Summarize(run, CountProofs(run.profile)));
      profile = std::move(run.profile);
      record = std::move(run.record);
    }
  }
  Json medians, binaries;
  for (std::size_t i = 0; i < names.size(); ++i) {
    medians[names[i]] = Medians(samples.at(names[i]));
    binaries[names[i]] = FileDigest(tools[i]);
  }
  Json report{{"method", options.method}, {"record", record.at("entity")},
              {"status", profile.at("source_status")}, {"sha256", profile.at("sha256")},
              {"profile", profile.at("profile")}, {"workers", profile.at("workers")},
              {"binary_sha256", binaries}, {"medians", medians},
              {"samples", std::move(samples)}, {"artifact_hashes", std::move(expected)}};
  Save(out / "comparison.json", report);
  std::cout << Json{{"status", report.at("status")}, {"method", options.method},
                    {"medians", medians}}.dump() << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc == 2 && (string(argv[1]) == "--help" || string(argv[1]) == "-h")) {
    std::cout << "usage: for_of_performance_test tool source method "
                 "[--baseline tool --output dir] [--entities list]\n";
    return 0;
  }
  const auto options = Parse(argc, argv);
  cli_fixture::Workspace workspace;
  if (!options.baseline.empty()) {
    Compare(options);
  } else {
    const auto run = Export(options, options.tool, fs::current_path() / "record");
    Require(run.record.at("source_complete") == true && run.profile.at("source_status") == "complete",
            "incomplete source: " + run.record.dump());
    const auto counts = CountProofs(run.profile);
    CheckProofs(counts);
    std::cout << Summarize(run, counts).dump() << '\n';
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

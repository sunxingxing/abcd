// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "event_correspondence.h"
#include "occurrence_writer.h"
#include "evidence_artifact.h"

#include <zlib.h>
#include "cli_fixture.h"

#include <filesystem>
#include <iostream>
#include <string>
#include <utility>

namespace {
using cli_fixture::Require;
using isa_oracle::CompareEvents;
using isa_oracle::Json;

void CheckCorrespondence() {
  const auto key = Json::array({"f", "function", 2});
  const Json before{{"7", key}}, after{{"12", key}};
  const auto instruction = [](int method, int pc) {
    return Json{{"method", method}, {"pc", pc}, {"profile", 1}, {"encoding", {{"opcode", 41}}},
                {"lift", {{"status", "ok"}, {"semantic_family", "Assignment"},
                          {"roles", {{"source", {{"op", "Get"}, {"reg", 5}}}}}}}};
  };
  auto left = Json::array({instruction(7, 0), instruction(7, 3)});
  auto right = Json::array({instruction(12, 0), instruction(12, 6)});
  left[0]["branch_target"] = 3;
  right[0]["branch_target"] = 6;
  left[0]["lift"]["exception_exit"] = {{"handler_pc", 3}};
  right[0]["lift"]["exception_exit"] = {{"handler_pc", 6}};
  right[1]["lift"]["roles"]["source"]["reg"] = 8;
  const auto match = CompareEvents(before, after, left, right);
  const auto& events = match.at("events");
  Require(match.at("mismatches").empty() && events.size() == 2 &&
              events.at(1).at("pc") == 3 && events.at(1).at("witness").at("pc") == 6 &&
              events.at(1).at("witness").at("method") == 12, match.dump());

  auto reject = [&](const Json& keys, const Json& rows) {
    const auto report = CompareEvents(before, keys, left, rows);
    Require(report.at("events").empty() && report.at("mismatches").size() == 1, report.dump());
  };
  reject({{"12", key}, {"13", key}}, right);
  reject(Json::object(), right);
  reject(after, Json::array({right[0]}));
  auto change = [&](const char* path, Json value) {
    auto changed = right;
    changed[Json::json_pointer(path)] = std::move(value);
    reject(after, changed);
  };
  change("/1/lift/roles/source/op", "Copy");
  change("/1/lift/status", "refused");
  change("/1/pc", 0);
  change("/0/branch_target", 0);
  change("/0/branch_target", 1);  // An unresolved PC is not instruction ordinal one.
  change("/0/lift/exception_exit/handler_pc", 0);
  change("/0/lift/exception_exit/handler_pc", 1);
  change("/0/lift/exceptional_completion", "throw");
  change("/0/lift/dispatch_failure", true);
}

void CheckOccurrences() {
  cli_fixture::Workspace workspace;
  const std::string digest(64, 'f');
  const Json row{{"sha256", digest}, {"profile", 1}, {"record", 17}, {"method", 2}, {"pc", 0},
                 {"encoding", {{"opcode", 12}}},
                 {"lift", {{"status", "ok"}, {"semantic_family", "Get"}}}};
  auto rows = Json::array({row, row, row, row});
  rows[1]["pc"] = 4;
  rows[2]["record"] = 18;
  rows[3]["lift"]["status"] = "refused";
  const Json witness{{"status", "pass"}, {"method", 9}, {"pc", 8}, {"profile", 2},
                     {"opcode", 14}, {"semantic_family", "Get"}};
  const Json event{{"method", 2}, {"pc", 0}, {"witness", witness}};
  Json reports{{"17", {{"events", Json::array({event})}}}};
  constexpr auto path = "occurrences.jsonl.gz";
  isa_oracle::WriteOccurrences(path, digest, rows, reports);
  const auto original = cli_fixture::Read(path);
  auto file = gzopen(path, "rb");
  Require(file != nullptr, "missing occurrence stream");
  std::string lines;
  char buffer[512];
  int count;
  while ((count = gzread(file, buffer, sizeof(buffer))) > 0) lines.append(buffer, count);
  const auto result = gzclose(file);
  Require(!count && result == Z_OK, "invalid gzip output");
  const auto split = lines.find('\n');
  Require(split != lines.npos && lines.find('\n', split + 1) == lines.size() - 1, lines);
  auto expected = Json{{"sha256", digest}, {"profile", 1}, {"record", 17}, {"method", 2},
                       {"pc", 0}, {"opcode", 12}, {"semantic_family", "Get"},
                       {"node", {{"status", "pass"}}}, {"ark_runtime", nullptr},
                       {"ark_round_trip", witness}};
  Require(Json::parse(lines.substr(0, split)) == expected, lines);
  expected["pc"] = 4;
  expected["ark_round_trip"] = nullptr;
  Require(Json::parse(lines.substr(split + 1)) == expected, lines);
  auto reject = [&] {
    try {
      isa_oracle::WriteOccurrences(path, digest, rows, reports);
    } catch (const std::invalid_argument&) {
      Require(cli_fixture::Read(path) == original, "failed write replaced existing evidence");
      return;
    }
    throw std::runtime_error("invalid evidence accepted");
  };
  rows[1]["sha256"] = "wrong";
  reject();
  rows[1]["sha256"] = digest;
  reports["17"]["events"].push_back(event);
  reject();
}

// Exercise real probe rows and metadata. Comparing the same artifact checks
// the evidence adapter, not independent execution or recompilation.
void CheckProbe(char** argv) {
  namespace fs = std::filesystem;
  const auto probe = fs::absolute(argv[1]).string();
  const auto engine = fs::absolute(argv[2]).string();
  const auto abc = fs::absolute(argv[3]).string();
  cli_fixture::Workspace workspace;
  cli_fixture::RunChecked({engine, abc, "export"});
  const auto [keys, rows] = isa_oracle::ReadEvents("export", probe, abc);
  const auto input = isa_oracle::DescribeArtifact(abc);
  const auto copy = isa_oracle::CopyArtifact(".", "verified input.abc", abc);
  Require(copy == isa_oracle::DescribeArtifact("verified input.abc") &&
              input.at("sha256") == copy.at("sha256") && input.at("path") != copy.at("path"),
          "artifact copy metadata mismatch");
  Require(!rows.empty() && rows.front().at("sha256") == input.at("sha256"),
          "artifact digest differs from the probe");
  auto reject = [&](const fs::path& label, const fs::path& source) {
    try {
      isa_oracle::CopyArtifact(".", label, source);
    } catch (const std::exception&) {
      return;
    }
    throw std::runtime_error("unexpected artifact publication");
  };
  reject("verified input.abc", "export/manifest.json");
  reject("export/other.abc", abc);
  reject("missing.abc", "missing-input");
  Require(!fs::exists("missing.abc") && !fs::exists("export/other.abc") &&
              copy == isa_oracle::DescribeArtifact("verified input.abc"),
          "failed copy altered evidence");
  const auto report = CompareEvents(keys, keys, rows, rows);
  Require(!rows.empty() && report.at("events").size() == rows.size(), report.at("mismatches").dump());
  std::cout << rows.size() << " probe instructions checked\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "expected probe, engine and fixture");
  CheckCorrespondence();
  CheckOccurrences();
  CheckProbe(argv);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

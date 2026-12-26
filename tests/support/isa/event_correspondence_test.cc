// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "event_correspondence.h"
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
  const auto report = CompareEvents(keys, keys, rows, rows);
  Require(!rows.empty() && report.at("events").size() == rows.size(), report.at("mismatches").dump());
  std::cout << rows.size() << " probe instructions checked\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "expected probe, engine and fixture");
  CheckCorrespondence();
  CheckProbe(argv);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

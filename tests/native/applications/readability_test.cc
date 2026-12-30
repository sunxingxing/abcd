// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "call_correspondence.h"
#include "readability.h"

#include <cstdint>
#include <filesystem>
#include <set>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

namespace {
using Json = nlohmann::json;
using std::string;

void Check(bool ok) {
  if (!ok) throw std::runtime_error("readability review contract");
}

void TestCalls() {
  using readability::CorrespondingCalls;
  Json call{{"byte_offset", 4u}, {"tail", false}, {"target_source", "indirect"},
            {"transfer_owner", "unknown"}, {"transfer_resolution", "unknown"},
            {"target_evidence", "none"}, {"implementation", "unknown"}, {"target_register", 8u}};
  auto second = call;
  second["byte_offset"] = 12u;
  const auto summary = Json::array({call, second});
  auto reading = summary;
  reading.at(0)["pre_transfer_values"] = Json::array();
  Check(CorrespondingCalls(summary, reading));
  auto observed = reading;
  observed.at(1)["target_observation"] =
      {{"definition_offset", 4u}, {"evaluation", "normal_return"}, {"register", 8u}};
  Check(CorrespondingCalls(summary, observed));
  Check(!CorrespondingCalls(observed, observed));
  auto copied = observed;
  auto& slot = copied.at(1).at("target_observation")["source_register"];
  slot = 0u;
  Check(CorrespondingCalls(summary, copied));
  slot = 8u;
  Check(!CorrespondingCalls(summary, copied));
  slot = -1;
  Check(!CorrespondingCalls(summary, copied));
  auto terminal = summary;
  terminal.at(0)["tail"] = true;
  observed.at(0)["tail"] = true;
  Check(!CorrespondingCalls(terminal, observed));
  observed.at(0)["tail"] = false;
  observed.at(1).at("target_observation")["definition_offset"] = 8u;
  Check(!CorrespondingCalls(summary, observed));
  observed.at(1).at("target_observation")["definition_offset"] = 4u;
  observed.at(1).at("target_observation")["register"] = 9u;
  Check(!CorrespondingCalls(summary, observed));
  Check(!CorrespondingCalls(summary, Json::array({second, call})));
  Check(!CorrespondingCalls(summary, Json::array({call})));
  Check(!CorrespondingCalls(summary, Json::array({call, call})));
  const auto repeated = Json::array({call, call});
  Check(!CorrespondingCalls(repeated, repeated));
  for (const auto& patch : {Json{{"tail", true}}, Json{{"target_register", 9u}},
                            Json{{"function", 0u}}, Json{{"target_va", 4096u}},
                            Json{{"target_evidence", "exact"}}}) {
    auto edited = reading;
    edited.at(1).update(patch);
    Check(!CorrespondingCalls(summary, edited));
  }
}

void CheckCalls(const Json& report) {
  std::size_t views = 0, sites = 0;
  for (const auto& variant : report.at("variants")) {
    std::size_t verified = 0, modules = 0;
    for (const auto& [name, row] : variant.at("functions").items()) {
      if (!row.contains("reading")) continue;
      const auto& calls = row.at("call_summary").at("calls");
      if (!readability::CorrespondingCalls(calls, row.at("reading").at("calls")))
        throw std::runtime_error("inconsistent reading calls in " + name);
      ++views;
      if (row.contains("open_adapter")) {
        const auto& trace = row.at("boundary_trace");
        const auto& offsets = trace.at("observed_offsets");
        Check(trace.at("qemu_matched") == true && trace.at("guest_edges_matched") == true &&
              offsets.is_array() && offsets.size() == calls.size());
        auto remaining = offsets.get<std::set<std::uint64_t>>();
        for (const auto& call : calls)
          Check(remaining.erase(call.at("byte_offset").get<std::uint64_t>()) == 1);
        ++modules;
        verified += calls.size();
      }
      sites += calls.size();
    }
    const auto& coverage = variant.at("business_open_verification");
    Check(modules == coverage.at("conditional_modules") && verified == coverage.at("conditional_sites"));
  }
  std::cout << Json{{"reading_views", views}, {"reading_sites", sites}}.dump() << '\n';
}

void Test() {
  TestCalls();
  Json variant = {{"runtime", {{"runtime_only", {{"reading_text", "abc"}}}}},
                  {"functions", {{"f", {{"reading_text", "abc"}, {"strict", false}}},
                                 {"g", {{"recovered_source", "abc"}, {"strict", true}}},
                                 {"h", {{"open_adapter", "abc"}}}}}};
  Json report = {{"variants", Json::array({variant, variant})}};
  const string digest = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
  const auto row = "f\treading_text\t" + digest + "\tcomplete\tordered reduction\n";
  const auto alternate = "g\treading_text\t" + digest + "\tpartial\tmissing condition\n";
  auto& second = report["variants"][1]["functions"];
  second["f"]["reading_text"] = "abc ";
  second["g"]["reading_text"] = "abc";
  std::istringstream data(row + alternate);
  readability::Assess(report, data);
  const auto& result = report.at("readability");
  Check(result.at("total") == 6 && result.at("complete") == 1 && result.at("none") == 2 &&
        result.at("partial") == 1 && result.at("unassessed") == 2 && result.at("matched_reviews") == 2);
  Check(second.at("f").at("readability_review").at("grade") == "unassessed");
  Check(second.at("g").at("strict") == true && second.at("g").at("readability_review").at("grade") == "partial");
  for (const auto& broken : {row + row, row.substr(0, 12), "f\treading_text\t" + digest + "\tok\tgrade",
                             "f\treading_text\t" + digest + "\tcomplete\t。",
                             "f\treading_text\t" + digest + "\tpartial\t ...　， "}) {
    std::istringstream bad(broken);
    bool rejected = false;
    try { readability::Assess(report, bad); }
    catch (const std::runtime_error&) { rejected = true; }
    Check(rejected);
  }
}

void Inventory(const char* path) {
  std::ifstream file(path);
  Json report = Json::parse(file);
  std::istringstream empty;
  readability::Assess(report, empty);
  for (const auto& variant : report.at("variants"))
    for (const auto& [name, row] : variant.at("functions").items()) {
      const auto& review = row.at("readability_review");
      std::cout << name << '\t' << variant.at("language").get<string>() << '\t'
                << variant.at("optimization").get<string>() << '\t'
                << review.value("representation", "-") << '\t' << review.value("sha256", "-") << '\n';
    }
}
}  // namespace

int main(int argc, char** argv) try {
  Test();
  if (argc == 3 && string(argv[1]) == "--inventory") Inventory(argv[2]);
  else if (argc == 3 && string(argv[1]) == "--check-calls") {
    std::ifstream file(argv[2]);
    CheckCalls(Json::parse(file));
  }
  else if (argc == 4 && string(argv[1]) == "--review") {
    // Reassess archived bodies after a review-only edit. Keep execution
    // evidence untouched and never overwrite the input benchmark.
    std::ifstream file(argv[2]);
    auto report = Json::parse(file);
    readability::Assess(report, std::filesystem::path(argv[3]));
    const auto& counts = report.at("readability");
    std::cout << counts.dump() << '\n';
    Check(counts.at("unassessed") == 0 && counts.at("unused_reviews") == 0);
  }
  else Check(argc == 1);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

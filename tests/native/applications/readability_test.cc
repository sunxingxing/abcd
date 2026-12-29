// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "readability.h"

#include <filesystem>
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

void Test() {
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

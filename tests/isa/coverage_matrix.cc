// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "coverage_matrix.h"

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"

#include <algorithm>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace isa_oracle {
namespace {
using std::string;

void Check(bool ok, const string& message) {
  if (!ok) throw std::invalid_argument(message);
}

string Attribute(const string& tag, const string& key) {
  const std::regex attribute("\\s" + key + R"attr(\s*=\s*"([^"]*)")attr");
  std::smatch match;
  Check(std::regex_search(tag, match, attribute), "missing CTest attribute " + key);
  return match[1].str();
}
}  // namespace

Catalog ReadCatalog(const string& probe, const std::filesystem::path& generated) {
  const auto header = cli_fixture::Read(generated);
  const std::regex label(R"(\bk(\w+)\s*=\s*(\d+))");
  std::map<unsigned, string> names;
  for (std::sregex_iterator it(header.begin(), header.end(), label), end; it != end; ++it)
    names[static_cast<unsigned>(std::stoul(it->str(2)))] = it->str(1);
  std::istringstream lines(cli_fixture::RunChecked({probe, "--catalog"}));
  Catalog specs;
  for (string line; std::getline(lines, line);) {
    auto row = Json::parse(line);
    const auto opcode = row.at("opcode").get<unsigned>();
    row["name"] = names.at(opcode);
    Check(specs.emplace(opcode, std::move(row)).second, "duplicate opcode in catalog");
  }
  Check(specs.size() == 332, "pinned catalog must contain 332 distinct variants");
  return specs;
}

void ValidateEncoding(const Json& instruction, const Json& spec) {
  for (const string key : {"opcode", "prefix", "opcode_byte", "size", "format", "acc_read", "acc_write"})
    Check(instruction.at("encoding").at(key) == spec.at(key), "encoding mismatch: " + key);
}

void ValidateRegistry(const Json& entry, const string& digest, const std::set<unsigned>& seen) {
  Check(entry.at("sha256") == digest, "stale fixture hash");
  for (const auto& opcode : entry.value("opcodes", Json::array()))
    Check(seen.contains(opcode.get<unsigned>()), "registered opcode missing from decode");
  for (const auto& oracle : entry.value("oracles", Json::object())) {
    if (oracle.value("status", "") == "pass")
      Check(!oracle.value("skipped", false) && !oracle.value("evidence", "").empty(),
            "oracle pass without execution evidence");
  }
  if (entry.value("classification", "") == "SupportedVerified") {
    Check(entry.value("lift_status", "") == "ok" && entry.value("recovery_status", "") == "complete",
          "refusal cannot count as support");
    throw std::invalid_argument("fixture labels cannot replace imported occurrence evidence");
  }
}

bool ValidateNonExecutable(const Json& entry, const Json& instruction, const std::filesystem::path& root) {
  if (entry.value("classification", "") != "NonExecutable") return false;
  Check(FileDigest(root / entry.at("evidence").get<string>()) == entry.at("evidence_sha256").get<string>(),
        "stale runtime evidence");
  const auto& opcode = instruction.at("encoding").at("opcode");
  const auto& codes = entry.at("opcodes");
  if (instruction.at("profile") != entry.at("profile") ||
      std::find(codes.begin(), codes.end(), opcode) == codes.end()) return false;
  const auto& lift = instruction.at("lift");
  const Json proof{{"opcode", opcode}, {"evidence", entry.at("evidence_id")}};
  Check(lift.at("status") == "refused" && lift.at("cause").at("domain") == "SemanticError" &&
        lift.at("cause").at("value") == 7 && lift.value("non_executable", Json(nullptr)) == proof,
        "non-executable classification without typed runtime refusal");
  const auto& failure = instruction.at("recovery").at("language_source_v10").at("record_first_refusal");
  Check(failure.is_object() && failure.value("non_executable", Json(nullptr)) == proof,
        "non-executable classification without record refusal");
  return true;
}

// CTest generates one testsuite with double-quoted attributes. Accept only a
// completed, uniquely named run. A successful process exit alone includes skips.
void ValidateCTestReport(const string& xml, const string& test) {
  const auto suite = xml.find("<testsuite ");
  const auto start = xml.find("<testcase ");
  const auto finish = xml.find("</testcase>");
  const auto close = xml.find("</testsuite>");
  Check(suite < start && start < finish && finish < close && close != string::npos &&
        xml.find("<testcase ", start + 1) == string::npos &&
        xml.find("<testsuite ", suite + 1) == string::npos, "expected exactly one CTest case");
  const auto header = xml.substr(suite, xml.find('>', suite) - suite);
  const auto item = xml.substr(start, xml.find('>', start) - start);
  Check(Attribute(header, "tests") == "1" && Attribute(header, "failures") == "0" &&
        Attribute(header, "skipped") == "0" && Attribute(item, "name") == test &&
        Attribute(item, "status") == "run", "oracle producer skipped or did not execute");
  for (const std::string_view token : {"<skipped", "<failure", "<error"})
    Check(xml.find(token) == string::npos, "oracle producer skipped or failed");
}
}  // namespace isa_oracle

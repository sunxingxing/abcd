// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "coverage_matrix.h"

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace {
using namespace isa_oracle;
using cli_fixture::Require;
using std::string;
namespace fs = std::filesystem;

template<class Action>
void Reject(Action action) {
  try {
    action();
  } catch (const std::invalid_argument&) {
    return;
  }
  throw std::runtime_error("accepted invalid coverage evidence");
}

void CheckRegistry(const fs::path& root) {
  auto entry = Json::parse(cli_fixture::Read(root / "tests/isa/coverage_manifest.json")).at("fixtures").at(0);
  const Json proof{{"opcode", entry.at("opcodes").at(0)}, {"evidence", entry.at("evidence_id")}};
  const Json row{{"profile", entry.at("profile")}, {"encoding", {{"opcode", proof.at("opcode")}}},
                 {"lift", {{"status", "refused"}, {"cause", {{"domain", "SemanticError"}, {"value", 7}}},
                           {"non_executable", proof}}},
                 {"recovery", {{"language_source_v10", {{"record_first_refusal", {{"non_executable", proof}}}}}}}};
  Require(ValidateNonExecutable(entry, row, root), "missing typed non-executable evidence");
  auto bad = row;
  bad["lift"]["status"] = "ok";
  Reject([&] { ValidateNonExecutable(entry, bad, root); });
  bad = row;
  bad["lift"]["non_executable"]["evidence"] = 9;
  Reject([&] { ValidateNonExecutable(entry, bad, root); });
  bad = row;
  bad["recovery"]["language_source_v10"]["record_first_refusal"] = nullptr;
  Reject([&] { ValidateNonExecutable(entry, bad, root); });
  entry["evidence_sha256"] = string(64, '0');
  Reject([&] { ValidateNonExecutable(entry, row, root); });

  entry = {{"sha256", "abc"}, {"opcodes", Json::array({1})}};
  ValidateRegistry(entry, "abc", {1});
  Reject([&] { ValidateRegistry(entry, "stale", {1}); });
  Reject([&] { ValidateRegistry(entry, "abc", {2}); });
  entry["classification"] = "SupportedVerified";
  entry["lift_status"] = "refused";
  Reject([&] { ValidateRegistry(entry, "abc", {1}); });
  entry["lift_status"] = "ok";
  entry["recovery_status"] = "complete";
  Reject([&] { ValidateRegistry(entry, "abc", {1}); });
  entry.erase("classification");
  entry["oracles"] = {{"node", {{"status", "pass"}, {"skipped", true}, {"evidence", "log"}}}};
  Reject([&] { ValidateRegistry(entry, "abc", {1}); });
}

void CheckCatalog(const Catalog& catalog) {
  Require(catalog.size() == 332, "catalog size");
  const Json* operands = nullptr;
  for (const auto& [opcode, spec] : catalog) {
    Require(spec.at("opcode") == opcode, "catalog identity");
    ValidateEncoding({{"encoding", spec}}, spec);
    if (!spec.at("format").empty()) operands = &spec;
  }
  for (const auto* field : {"prefix", "size", "opcode_byte"}) {
    auto bad = catalog.begin()->second;
    bad[field] = 999;
    Reject([&] { ValidateEncoding({{"encoding", bad}}, catalog.begin()->second); });
  }
  Require(operands, "catalog without operands");
  auto changed = *operands;
  auto& width = changed.at("format").at(0).at("width");
  width = width.get<unsigned>() + 1;
  Reject([&] { ValidateEncoding({{"encoding", changed}}, *operands); });
}

// Capture stderr separately: a rejected manifest must not publish stdout rows.
struct ProbeErrors {
#ifdef _WIN32
  HANDLE previous = GetStdHandle(STD_ERROR_HANDLE);
  HANDLE stream = INVALID_HANDLE_VALUE;
  ProbeErrors() {
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    stream = CreateFileW(L"probe.stderr", GENERIC_WRITE, FILE_SHARE_READ, &security, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
    Require(stream != INVALID_HANDLE_VALUE && SetStdHandle(STD_ERROR_HANDLE, stream), "redirect stderr");
  }
  ~ProbeErrors() {
    SetStdHandle(STD_ERROR_HANDLE, previous);
    CloseHandle(stream);
  }
#else
  int previous = dup(STDERR_FILENO);
  ProbeErrors() {
    const auto stream = open("probe.stderr", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    Require(previous >= 0 && stream >= 0 && dup2(stream, STDERR_FILENO) >= 0, "redirect stderr");
    close(stream);
  }
  ~ProbeErrors() {
    dup2(previous, STDERR_FILENO);
    close(previous);
  }
#endif
};

void CheckProbe(const string& probe, const string& fixture, const Catalog& catalog) {
  const auto digest = FileDigest(fixture);
  std::istringstream raw(cli_fixture::RunChecked({probe, fixture}));
  std::set<unsigned> failures, seen;
  Json site;
  bool continued = false;
  for (string line; std::getline(raw, line);) {
    const auto row = Json::parse(line);
    if (row.at("type") != "instruction") continue;
    if (site.is_null()) site = row;
    Require(row.at("sha256") == digest, "probe fingerprint");
    const auto opcode = row.at("encoding").at("opcode").get<unsigned>();
    ValidateEncoding(row, catalog.at(opcode));
    seen.insert(opcode);
    const auto method = row.at("method").get<unsigned>();
    const auto& lift = row.at("lift");
    if (lift.at("status") == "refused") failures.insert(method);
    if (lift.at("status") == "ok") {
      continued |= failures.contains(method);
      Require(lift.contains("roles") && lift.contains("normal_commit") && lift.contains("exception_exit"),
              row.dump());
    }
  }
  Require(!site.is_null() && continued, "probe stopped after refusal");
  ValidateRegistry({{"sha256", digest}, {"opcodes", seen}}, digest, seen);
  const Json failure{{"method", site.at("method")}, {"pc", 0},
                     {"causes", Json::array({Json{{"domain", "test::Failure"}, {"value", 1}}})}};
  Json manifest{{"source_contract", "language_source_v10"}, {"sha256", digest},
                {"records", Json::array({Json{{"entity", site.at("record")}, {"source_status", 3},
                                             {"source_failure", failure}}})}};
  auto save = [&] {
    std::ofstream out("manifest.json");
    out << manifest;
    out.close();
    Require(out.good(), "write manifest");
  };
  save();
  const std::vector<string> args{probe, fixture, "manifest.json"};
  std::istringstream joined(cli_fixture::RunChecked(args));
  Json recovery;
  for (string line; std::getline(joined, line);) {
    const auto row = Json::parse(line);
    if (row.at("type") != "instruction") continue;
    recovery = row.at("recovery").at("language_source_v10");
    break;
  }
  Require(recovery.at("method_first_refusal") == failure &&
          recovery.at("record_first_refusal").at("pc") == 0, recovery.dump());
  manifest["sha256"] = "stale";
  save();
  const auto refused = [&] {
    ProbeErrors capture;
    return cli_fixture::Run(args);
  }();
  Require(refused.status != 0 && refused.output.empty(), "stale probe published output");
  Require(Json::parse(cli_fixture::Read("probe.stderr")).at("type") == "input_failure", "stale manifest diagnostic");
}

void CheckProducerGate() {
  const string start = R"(<testsuite tests="1" failures="0" skipped="0">)";
  const string item = R"(<testcase name="producer" status="run">)";
  const string end = "</testcase></testsuite>";
  ValidateCTestReport(start + item + end, "producer");
  Reject([&] { ValidateCTestReport(start + item + end, "other"); });
  Reject([&] { ValidateCTestReport(start + item + "<skipped/>" + end, "producer"); });
  Reject([&] { ValidateCTestReport(start + item + "<failure/>" + end, "producer"); });
  Reject([&] { ValidateCTestReport(start + item + "</testcase>" + item + end, "producer"); });
  Reject([&] { ValidateCTestReport(start + item, "producer"); });
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: coverage_matrix_test probe generated_isa.h fixture.abc source_root");
  const auto probe = fs::canonical(argv[1]).string();
  const auto header = fs::canonical(argv[2]);
  const auto fixture = fs::canonical(argv[3]).string();
  const auto root = fs::canonical(argv[4]);
  cli_fixture::Workspace workspace;
  CheckRegistry(root);
  CheckProducerGate();
  const auto catalog = ReadCatalog(probe, header);
  CheckCatalog(catalog);
  CheckProbe(probe, fixture, catalog);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

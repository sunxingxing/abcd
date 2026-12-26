// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "coverage_matrix.h"
#include "oracle_import.h"

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <regex>
#include <set>
#include <stdexcept>
#include <utility>
#include <vector>
#include <zlib.h>

namespace {
namespace fs = std::filesystem;
using namespace isa_oracle;
using cli_fixture::Require;
using std::string;
using Strings = std::vector<string>;
using Id = std::uint64_t;

void Write(const fs::path& path, const string& text) {
  std::ofstream output(path, std::ios::binary);
  output << text;
  output.close();
  Require(output.good(), "cannot write " + path.string());
}

fs::path NewRun(const fs::path& output) {
  fs::create_directories(output);
  std::random_device random;
  for (;;) {
    const auto run = output / ("oracle-run-" + std::to_string(random()));
    if (fs::create_directory(run)) return fs::canonical(run);
  }
}

class EvidenceDirectory {
 public:
  explicit EvidenceDirectory(const fs::path& path) {
#ifdef _WIN32
    if (const auto* value = _wgetenv(L"ABCD_ISA_ORACLE_DIR")) previous_ = value;
    Require(_wputenv_s(L"ABCD_ISA_ORACLE_DIR", path.c_str()) == 0, "set evidence directory");
#else
    if (const auto* value = std::getenv("ABCD_ISA_ORACLE_DIR")) previous_ = value;
    Require(setenv("ABCD_ISA_ORACLE_DIR", path.c_str(), 1) == 0, "set evidence directory");
#endif
  }
  ~EvidenceDirectory() {
#ifdef _WIN32
    _wputenv_s(L"ABCD_ISA_ORACLE_DIR", previous_.c_str());
#else
    if (previous_.empty()) unsetenv("ABCD_ISA_ORACLE_DIR");
    else setenv("ABCD_ISA_ORACLE_DIR", previous_.c_str(), 1);
#endif
  }

 private:
  fs::path previous_;
};

class JoinedRows {
 public:
  explicit JoinedRows(const fs::path& output) : output_(output), temporary_(output.string() + ".partial") {
#ifdef _WIN32
    stream_ = gzopen_w(temporary_.c_str(), "wbx");
#else
    stream_ = gzopen(temporary_.c_str(), "wbx");
#endif
    Require(stream_ != nullptr, "cannot create occurrence output");
  }
  JoinedRows(const JoinedRows&) = delete;
  JoinedRows& operator=(const JoinedRows&) = delete;
  ~JoinedRows() {
    if (stream_) gzclose(stream_);
    if (!temporary_.empty()) {
      std::error_code error;
      fs::remove(temporary_, error);
    }
  }
  void Append(const Json& row) {
    const auto line = row.dump() + "\n";
    Require(line.size() <= std::numeric_limits<int>::max() &&
            gzwrite(stream_, line.data(), static_cast<unsigned>(line.size())) == static_cast<int>(line.size()),
            "write joined occurrence");
  }
  void Publish() {
    Require(gzclose(std::exchange(stream_, nullptr)) == Z_OK, "close joined occurrences");
    fs::rename(temporary_, output_);
    temporary_.clear();
  }

 private:
  fs::path output_, temporary_;
  gzFile stream_ = nullptr;
};

struct Tools {
  fs::path root, build, output;
  string ctest, engine, probe, config;
};

struct Producer {
  string test;
  fs::path source, writer;
  EvidenceReader reader;
  Json source_identity, writer_identity;
};

struct Submission {
  const Producer* producer;
  fs::path file;
  string digest;
};
using Groups = std::map<string, std::vector<Submission>>;

std::vector<Producer> Select(const Tools& tools, const Json& registry, const Strings& arguments,
                             const string& engine_hash, const string& probe_hash) {
  std::map<string, fs::path> registered;
  for (const auto& entry : registry.at("oracle_producers")) {
    const auto test = entry.at("test").get<string>();
    Require(registered.emplace(test, tools.root / entry.at("producer").get<string>()).second,
            "ambiguous producer: " + test);
    for (const auto& subset : entry.value("subsets", Strings{}))
      Require(registered.emplace(subset, registered.at(test)).second, "ambiguous subset: " + subset);
  }
  std::vector<Producer> producers;
  std::set<string> seen;
  Require(!arguments.empty() && arguments.size() % 2 == 0, "expected test/writer pairs");
  for (size_t i = 0; i < arguments.size(); i += 2) {
    const auto& test = arguments[i];
    Require(std::regex_match(test, std::regex("[A-Za-z0-9_-]+")) && seen.insert(test).second,
            "invalid or repeated test: " + test);
    const auto source = fs::canonical(registered.at(test));
    Require(source.extension() == ".cc", "expected a registered C++ producer: " + test);
    const auto writer = fs::canonical(arguments[i + 1]);
    producers.push_back({test, source, writer, EvidenceReader(engine_hash, probe_hash, {{source, writer}}),
                         DescribeArtifact(source), DescribeArtifact(writer)});
  }
  return producers;
}

// The writer copies all run-owned artifacts beside the receipt. Reject
// references to other sessions even if their bytes happen to be identical.
void RequireLocalArtifacts(const fs::path& directory, const Json& evidence) {
  const auto local = [&](const Json& artifact) {
    const auto& name = artifact.at("path").get_ref<const string&>();
    const fs::path path(std::u8string(name.begin(), name.end()));
    Require(path.is_absolute() && fs::canonical(path).parent_path() == directory,
            "evidence artifact outside producer transaction: " + name);
  };
  for (const auto* field : {"abc", "manifest", "original", "occurrences"}) local(evidence.at(field));
  for (const auto& record : evidence.at("records")) {
    local(record.at("emitted"));
    if (record.contains("round_trip") && !record.at("round_trip").is_null()) local(record.at("round_trip"));
  }
}

Json Collect(const Tools& tools, const Producer& producer, Groups& groups) {
  const auto directory = tools.output / producer.test;
  Require(fs::create_directory(directory), "producer run directory already exists");
  const auto junit = directory / "ctest.xml";
  Strings command{tools.ctest, "--test-dir", tools.build.string(), "--no-tests=error",
                  "-R", "^" + producer.test + "$"};
  if (!tools.config.empty()) command.insert(command.end(), {"-C", tools.config});
  // Independently supplied build target, registry source and actual CTest
  // executable must agree. Never infer a trusted writer from evidence.json.
  auto query = command;
  query.push_back("--show-only=json-v1");
  const auto listing = Json::parse(cli_fixture::RunChecked(query));
  const auto& tests = listing.at("tests");
  Require(tests.size() == 1 && tests.at(0).at("name") == producer.test, "unexpected CTest selection");
  const auto& executable = tests.at(0).at("command").at(0);
  Require(fs::canonical(executable.get<string>()) == producer.writer, "CTest writer mismatch");
  command.insert(command.end(), {"--output-junit", junit.string(), "--output-on-failure"});
  {
    EvidenceDirectory environment(directory);
    const auto result = cli_fixture::RunCombined(command);
    Write(directory / "ctest.log", result.output);
    Require(result.status == 0, "producer failed: " + directory.string());
  }
  ValidateCTestReport(cli_fixture::Read(junit), producer.test);
  std::vector<fs::path> files;
  for (const auto& child : fs::directory_iterator(directory)) {
    Require(!child.is_symlink(), "unexpected link in producer output");
    if (!child.is_directory()) continue;
    const auto file = child.path() / "evidence.json";
    Require(!fs::is_symlink(file) && fs::is_regular_file(file), "unpublished evidence: " + file.string());
    files.push_back(file);
  }
  Require(!files.empty(), "producer supplied no evidence: " + producer.test);
  std::ranges::sort(files);
  Json paths = Json::array(), receipts = Json::array();
  for (const auto& file : files) {
    // This digest is only a grouping hint. Verify the artifacts and the
    // claimed fingerprint independently before selecting input for recovery.
    Require(fs::file_size(file) <= 16 * 1024 * 1024, "oversized oracle metadata");
    const auto fingerprint = FileDigest(file);
    const auto metadata = Json::parse(cli_fixture::Read(file));
    RequireLocalArtifacts(file.parent_path(), metadata);
    const auto digest = metadata.at("abc").at("sha256").get<string>();
    groups[digest].push_back({&producer, file, fingerprint});
    paths.push_back(file.string());
    receipts.push_back({{"path", file.string()}, {"sha256", fingerprint}});
  }
  return {{"test", producer.test}, {"command", command}, {"producer", producer.source_identity},
          {"writer", producer.writer_identity}, {"junit", DescribeArtifact(junit)}, {"evidence", paths},
          {"evidence_artifacts", receipts}};
}

struct Profile {
  size_t instructions = 0;
  size_t complete = 0;
  std::map<string, size_t> counts;
  std::map<string, string> examples;
};
using Profiles = std::map<std::pair<Id, unsigned>, Profile>;

void Account(Profiles& profiles, const Json& row, unsigned opcode) {
  auto& stats = profiles[{row.at("profile").get<Id>(), opcode}];
  ++stats.instructions;
  if (row.at("recovery").at("language_source_v10").at("record_status") == 0 &&
      row.at("lift").at("status") == "ok") ++stats.complete;
  for (const auto& [kind, pass] : row.at("oracles").items()) {
    if (pass.is_null()) continue;
    ++stats.counts[kind];
    stats.examples.try_emplace(kind, pass.at("evidence").get<string>());
  }
}

Json Measure(const Tools& tools, const Catalog& catalog, OccurrenceIndex& index, Profiles& profiles) {
  const auto& [abc, digest] = index.Input();
  Require(index.Size() > 0 && FileDigest(abc) == digest, "empty index or changed oracle ABC");
  const auto directory = tools.output / "measurements" / digest;
  Require(fs::create_directories(directory), "measurement already exists");
  const auto recovery = directory / "recovery";
  const auto manifest = recovery / "manifest.json";
  const auto result = cli_fixture::RunCombined({tools.engine, abc.string(), recovery.string(),
                                                "--value-source", "--debug-artifacts"});
  Write(directory / "recovery.log", result.output);
  Require(result.status == 0, "recovery failed: " + directory.string());
  const auto document = Json::parse(cli_fixture::Read(manifest));
  Require(document.at("sha256") == digest && document.at("source_contract") == "language_source_v10",
          "recovery fingerprint or contract mismatch");
  // Probe performs the manifest join by record, method and original PC,
  // including omitted members. Stream the rows instead of buffering stdout.
  cli_fixture::RunTo({tools.probe, abc.string(), manifest.string()}, "probe.jsonl");
  std::ifstream rows("probe.jsonl");
  Require(rows.good(), "cannot read fresh probe output");
  const auto output = directory / "occurrences.jsonl.gz";
  JoinedRows joined(output);
  size_t count = 0;
  std::set<unsigned> seen;
  for (string line; std::getline(rows, line);) {
    auto row = Json::parse(line);
    Require(row.at("sha256") == digest, "raw fingerprint mismatch");
    if (row.at("type") == "instruction") {
      const auto opcode = row.at("encoding").at("opcode").get<unsigned>();
      ValidateEncoding(row, catalog.at(opcode));
      row["oracles"] = index.Join(row);
      Account(profiles, row, opcode);
      seen.insert(opcode);
      ++count;
    } else {
      Require(row.at("type") == "method_no_code", "unexpected probe failure: " + line);
    }
    joined.Append(row);
  }
  Require(rows.eof() && !rows.bad() && FileDigest(abc) == digest, "incomplete probe or changed ABC");
  index.RequireComplete();
  joined.Publish();
  return {{"group", "oracle_fixtures"}, {"path", abc.string()}, {"sha256", digest},
          {"instructions", count}, {"variants", seen.size()}, {"oracle_occurrences", index.Imported()},
          {"distinct_occurrences", index.Size()}, {"manifest", DescribeArtifact(manifest)},
          {"occurrences", DescribeArtifact(output)}};
}

void Summarize(Json& report, const Catalog& catalog, const Profiles& profiles) {
  std::set<Id> observed;
  for (const auto& [key, stats] : profiles)
    if (stats.instructions) observed.insert(key.first);
  Require(!observed.empty(), "no measured profiles");
  auto rows = Json::array();
  auto variants = Json::array();
  std::map<string, size_t> classes{{"SupportedVerified", 0}, {"SupportedUnverified", 0}, {"Unmeasured", 0}};
  for (const auto& [opcode, spec] : catalog) {
    Json variant = spec;
    variant.erase("profile");
    auto verified = Json::array();
    auto members = Json::array();
    size_t occurrences = 0, complete = 0;
    for (auto profile : observed) {
      const auto found = profiles.find({profile, opcode});
      const Profile empty;
      const auto& stats = found == profiles.end() ? empty : found->second;
      Json row = spec;
      row["profile"] = profile;
      row["occurrences"] = stats.instructions;
      row["complete_occurrences"] = stats.complete;
      row["classification"] = stats.complete ? "SupportedUnverified" : "Unmeasured";
      occurrences += stats.instructions;
      complete += stats.complete;
      for (const auto* kind : {"node", "ark_round_trip", "ark_runtime"}) {
        auto& value = row["oracles"][kind];
        if (stats.counts.contains(kind))
          value = {{"pass_occurrences", stats.counts.at(kind)}, {"example", stats.examples.at(kind)}};
      }
      if (!stats.counts.empty()) {
        Require(stats.complete > 0, "oracle without complete recovery");
        row["classification"] = "SupportedVerified";
        verified.push_back(profile);
      }
      members.push_back(row);
      rows.push_back(std::move(row));
    }
    const string classification = !verified.empty() ? "SupportedVerified" :
                                  complete ? "SupportedUnverified" : "Unmeasured";
    ++classes.at(classification);
    variant["occurrences"] = occurrences;
    variant["classification"] = classification;
    variant["verified_profiles"] = std::move(verified);
    variant["profiles"] = std::move(members);
    variants.push_back(std::move(variant));
  }
  report["rows"] = std::move(variants);
  report["profile_rows"] = std::move(rows);
  report["classes"] = classes;
}

void Run(const Tools& tools, const Strings& arguments) {
  const auto registry_path = tools.root / "tests/isa/coverage_manifest.json";
  const auto header = tools.build / "generated/abcd/abc/generated_isa.h";
  const auto engine_hash = FileDigest(tools.engine);
  const auto probe_hash = FileDigest(tools.probe);
  const auto registry_hash = FileDigest(registry_path);
  const auto header_hash = FileDigest(header);
  const auto registry = Json::parse(cli_fixture::Read(registry_path));
  const auto producers = Select(tools, registry, arguments, engine_hash, probe_hash);
  fs::current_path(tools.output);
  cli_fixture::Workspace workspace;
  const auto catalog = ReadCatalog(tools.probe, header);
  Json report{{"schema", 1}, {"scope", "selected_cpp_oracle_producers"}, {"full_matrix", false},
              {"registered_producers", registry.at("oracle_producers").size()},
              {"selected_producers", producers.size()}, {"structure_sha256", engine_hash},
              {"probe_sha256", probe_hash}, {"registry_sha256", registry_hash},
              {"generated_isa_sha256", header_hash}, {"contract", "language_source_v10"},
              {"oracle_runs", Json::array()}, {"files", Json::array()}};
  Groups groups;
  for (const auto& producer : producers)
    report["oracle_runs"].push_back(Collect(tools, producer, groups));
  Profiles profiles;
  size_t imported = 0, distinct = 0;
  for (const auto& [digest, submissions] : groups) {
    OccurrenceIndex index;
    for (const auto& submission : submissions) {
      Require(FileDigest(submission.file) == submission.digest, "evidence changed before import");
      index.Import(submission.producer->reader, submission.file);
      Require(index.Input().digest == digest && FileDigest(submission.file) == submission.digest,
              "evidence changed during import");
    }
    report["files"].push_back(Measure(tools, catalog, index, profiles));
    imported += index.Imported();
    distinct += index.Size();
  }
  report["oracle_occurrences"] = imported;
  report["distinct_occurrences"] = distinct;
  Summarize(report, catalog, profiles);
  Require(FileDigest(tools.engine) == engine_hash && FileDigest(tools.probe) == probe_hash &&
          FileDigest(registry_path) == registry_hash && FileDigest(header) == header_hash,
          "coverage inputs changed during measurement");
  for (const auto& producer : producers) {
    Require(DescribeArtifact(producer.writer) == producer.writer_identity, "producer binary changed");
    Require(DescribeArtifact(producer.source) == producer.source_identity,
            "producer source changed");
  }
  // Evidence paths must remain stable. Publish only the final report as a
  // commit marker; directories without it are failed or interrupted runs.
  const auto summary = tools.output / "oracle-coverage.json";
  Write(tools.output / "oracle-coverage.partial", report.dump(2) + "\n");
  fs::rename(tools.output / "oracle-coverage.partial", summary);
  std::cout << Json{{"report", summary.string()}, {"classes", report.at("classes")},
                    {"oracle_occurrences", imported}, {"distinct_occurrences", distinct}} << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc >= 9, "usage: isa_oracle_coverage root build output ctest engine probe "
                     "[--config configuration] test writer [test writer ...]");
  Tools tools{fs::canonical(argv[1]), fs::canonical(argv[2]), NewRun(fs::absolute(argv[3])),
              fs::canonical(argv[4]).string(), fs::canonical(argv[5]).string(),
              fs::canonical(argv[6]).string(), {}};
  int first = 7;
  if (string(argv[first]) == "--config") {
    tools.config = argv[first + 1];
    first += 2;
  }
  Run(tools, Strings(argv + first, argv + argc));
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

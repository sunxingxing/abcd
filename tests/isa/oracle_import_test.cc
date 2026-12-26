// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "oracle_import.h"

#include "cli_fixture.h"
#include "isa/evidence_artifact.h"
#include "isa/occurrence_writer.h"

#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <zlib.h>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using isa_oracle::DescribeArtifact;
using isa_oracle::EvidenceReader;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using isa_oracle::Key;
using std::string;

Json File(const fs::path& name, const string& contents) {
  std::ofstream out(name, std::ios::binary);
  out << contents;
  out.close();
  Require(out.good(), "cannot write " + name.string());
  return DescribeArtifact(name);
}

template<class Error = std::invalid_argument, class Action>
void Reject(const string& reason, Action action) {
  try {
    action();
  } catch (const Error& error) {
    Require(string(error.what()).find(reason) != string::npos, "unexpected rejection: " + string(error.what()));
    return;
  }
  throw std::runtime_error("missing rejection: " + reason);
}

// Keep only this unit fixture in memory. Stage the whole import so that even
// a failure at the end of the gzip stream cannot make a partial pass visible.
class FixtureIndex {
 public:
  void Import(const EvidenceReader& reader) {
    auto pending = entries_;
    reader.Read("evidence.json", [&](const isa_oracle::OccurrenceKey& key, const Json& passes) {
      auto [it, inserted] = pending.try_emplace(key, passes);
      if (!inserted) {
        for (const auto* kind : {"node", "ark_round_trip"})
          if (!passes.at(kind).is_null()) it->second[kind] = passes.at(kind);
      }
    });
    entries_.swap(pending);
  }

  Json Lookup(const Json& instruction) const {
    const auto it = entries_.find(Key(instruction));
    if (it == entries_.end())
      return {{"node", nullptr}, {"ark_round_trip", nullptr}, {"ark_runtime", nullptr}};
    return EvidenceReader::Lookup(instruction, it->second);
  }

 private:
  std::map<isa_oracle::OccurrenceKey, Json> entries_;
};

struct Fixture {
  Json evidence, manifest, row;
  Fixture() {
    evidence = {{"schema", 1}, {"cases", 1}, {"writer", File("writer", "current writer")},
                {"producer", File("producer.cc", "// trusted unit fixture")},
                {"engine", File("engine", "engine")}, {"probe", File("probe", "probe")},
                {"abc", File("input.abc", "abc")}, {"original", File("original.js", "export{}")},
                {"contract", "language_source_v10"},
                {"records", Json::array({Json{{"record", 1}, {"emitted", File("emitted.mjs", "export{}")},
                                             {"round_trip", nullptr}}})}};
    manifest = {{"sha256", evidence.at("abc").at("sha256")}, {"source_contract", "language_source_v10"},
                {"records", Json::array({Json{{"entity", 1}, {"source_status", 0}}})}};
    evidence["manifest"] = File("manifest.json", manifest.dump());
    row = {{"sha256", evidence.at("abc").at("sha256")}, {"profile", 6}, {"record", 1},
           {"method", 2}, {"pc", 0}, {"opcode", 10}, {"semantic_family", "typed::Family"},
           {"node", {{"status", "pass"}}}, {"ark_round_trip", nullptr}, {"ark_runtime", nullptr}};
  }

  EvidenceReader Reader() const {
    return EvidenceReader(FileDigest("engine"), FileDigest("probe"), {{"producer.cc", "writer"}});
  }

  Json Instruction() const {
    Json instruction = row;
    instruction["encoding"] = {{"opcode", row.at("opcode")}};
    instruction["lift"] = {{"status", "ok"}, {"semantic_family", row.at("semantic_family")}};
    instruction["recovery"] = {{"language_source_v10", {{"record_status", 0}}}};
    return instruction;
  }

  // Deliberately allow malformed witnesses that the real writer won't emit.
  void Persist(const string& extra = "") {
    const auto data = row.dump() + "\n" + extra;
    constexpr auto path = "occurrences.jsonl.gz";
    auto stream = gzopen(path, "wb");
    Require(stream != nullptr, "cannot open occurrence fixture");
    const auto written = gzwrite(stream, data.data(), static_cast<unsigned>(data.size()));
    const auto closed = gzclose(stream);
    Require(written == static_cast<int>(data.size()) && closed == Z_OK, "gzip fixture write failed");
    evidence["occurrences"] = DescribeArtifact(path);
    File("evidence.json", evidence.dump());
  }

  void ExpectFailure(const string& reason) {
    Persist();
    Reject(reason, [&] { FixtureIndex{}.Import(Reader()); });
  }
};

void EventChecks() {
  auto signature = [](int operation) {
    return isa_oracle::EventSignature({{"lift", {{"semantic_family", "typed::GlobalAccess"},
        {"roles", {{"type", "typed::GlobalAccess"}, {"operation", operation}}}}}});
  };
  Require(signature(0) != signature(2) && signature(4) != signature(5), "global operation identity lost");
  for (std::size_t n : {200, 201, 400, 800}) {
    constexpr std::size_t charge = 8192;
    for (std::size_t deficit : {0, 1}) {
      isa_oracle::EventBudget budget(n * charge - deficit);
      for (std::size_t i = 0; i < n - deficit; ++i) budget.Admit(charge);
      const auto expected = deficit ? charge - 1 : 0;
      Require(budget.Remaining() == expected, "incorrect event charge");
      Reject<std::length_error>("event byte resource limit", [&] { budget.Admit(charge); });
      Require(budget.Remaining() == expected, "failed charge consumed bytes");
    }
  }
}

void IdentityAndLookup(const fs::path& producer, const fs::path& executable) {
  Fixture f;
  const auto instruction = f.Instruction();
  // Exercise actual C++ writer output with the source and running binary
  // registered independently, just as they must be by the coverage driver.
  f.evidence["producer"] = DescribeArtifact(producer);
  f.evidence["writer"] = DescribeArtifact(executable);
  const EvidenceReader reader(FileDigest("engine"), FileDigest("probe"), {{producer, executable}});
  isa_oracle::WriteOccurrences("valid.gz", f.row.at("sha256").get<string>(), Json::array({instruction}),
                               Json{{"1", {{"events", Json::array()}}}});
  f.evidence["occurrences"] = DescribeArtifact("valid.gz");
  File("evidence.json", f.evidence.dump());
  FixtureIndex index;
  index.Import(reader);
  const auto hit = index.Lookup(instruction);
  Require(hit.at("node").at("status") == "pass" && hit.at("ark_runtime").is_null(), hit.dump());
  const Json changes{{"profile", 5}, {"record", 9}, {"method", 3}, {"pc", 1}, {"sha256", "other"}};
  for (const auto& [key, value] : changes.items()) {
    auto other = instruction;
    other[key] = value;
    Require(index.Lookup(other).at("node").is_null(), "transferred evidence across " + key);
  }
  auto bad = instruction;
  bad["lift"]["status"] = "refused";
  Reject("refuses raw lift", [&] { index.Lookup(bad); });
  bad = instruction;
  bad["recovery"]["language_source_v10"]["record_status"] = 3;
  Reject("not currently complete", [&] { index.Lookup(bad); });
  bad = instruction;
  bad["encoding"]["opcode"] = 11;
  Reject("opcode/family changed", [&] { index.Lookup(bad); });
  bad = instruction;
  bad["lift"]["semantic_family"] = "typed::Other";
  Reject("opcode/family changed", [&] { index.Lookup(bad); });
}

void Records() {
  Fixture f;
  f.evidence["contract"] = "language_numeric_constructors_v1";
  f.ExpectFailure("unknown oracle recovery contract");
  f.evidence["contract"] = "language_source_v10";
  auto& record = f.evidence["records"].at(0);
  record["record"] = 9;
  f.ExpectFailure("incomplete record");
  record["record"] = 1;
  record["source_mode"] = "script";
  f.ExpectFailure("script/module");
  f.manifest["records"].at(0)["source_language"] = "javascript-script";
  f.evidence["manifest"] = File("manifest.json", f.manifest.dump());
  f.Persist();
  FixtureIndex index;
  index.Import(f.Reader());
  Require(index.Lookup(f.Instruction()).at("node").at("status") == "pass", "script evidence missing");
  f.manifest["records"].at(0)["source_status"] = 3;
  f.evidence["manifest"] = File("manifest.json", f.manifest.dump());
  f.ExpectFailure("incomplete record");
}

void Provenance() {
  {
    Fixture f;
    File("original.js", "changed");
    f.ExpectFailure("stale oracle artifact");
  }
  {
    Fixture f;
    f.evidence["dependencies"] = Json::array({File("runner.mjs", "original")});
    File("runner.mjs", "changed");
    f.ExpectFailure("stale oracle artifact");
  }
  {
    Fixture f;
    f.evidence["producer"]["sha256"] = "stale";
    f.ExpectFailure("stale oracle artifact");
    f.evidence["producer"] = File("unregistered.cc", "// trusted unit fixture");
    f.ExpectFailure("unregistered oracle producer");
  }
  for (const string key : {"engine", "probe"}) {
    Fixture f;
    f.evidence[key] = File("substitute", "substituted binary");
    f.ExpectFailure("stale production/probe binary");
  }
  {
    Fixture f;
    const auto reader = f.Reader();
    f.evidence["writer"] = File("duplicate", "current writer");
    f.Persist();
    Reject("stale oracle writer", [&] { FixtureIndex{}.Import(reader); });
    f.evidence["writer"] = File("writer", "different writer at registered path");
    f.Persist();
    Reject("stale oracle writer", [&] { FixtureIndex{}.Import(reader); });
  }
  {
    Fixture f;
    const auto reader = f.Reader();
    f.evidence["producer"] = File("producer.cc", "// changed after registration");
    f.Persist();
    Reject("stale oracle producer", [&] { FixtureIndex{}.Import(reader); });
  }
  {
    Fixture f;
    File("second.cc", "// other trusted producer");
    f.evidence["writer"] = File("second-writer", "other trusted writer");
    const EvidenceReader reader(FileDigest("engine"), FileDigest("probe"),
                                {{"producer.cc", "writer"}, {"second.cc", "second-writer"}});
    f.Persist();
    Reject("stale oracle writer", [&] { FixtureIndex{}.Import(reader); });
  }
}

void Passes() {
  Fixture f;
  f.row["node"]["skipped"] = true;
  f.ExpectFailure("skipped/refused");
  f.row["node"].erase("skipped");
  f.row["ark_runtime"] = {{"status", "pass"}};
  f.ExpectFailure("Ark runtime oracle unavailable");
  f.row["ark_runtime"] = nullptr;
  Json witness{{"status", "pass"}, {"semantic_family", "typed::Family"}, {"method", 3}, {"pc", 5}};
  f.row["ark_round_trip"] = witness;
  f.ExpectFailure("round-trip event correspondence changed");
  witness["profile"] = 6;
  witness["opcode"] = 11;
  const Json receipt{{"compiler", f.evidence.at("engine")}, {"disassembler", f.evidence.at("probe")},
                     {"abc", f.evidence.at("abc")}, {"mismatches", Json::array()},
                     {"events", Json::array({Json{{"method", 2}, {"pc", 0}, {"witness", witness}}})}};
  f.evidence["records"].at(0)["round_trip"] = File("round-trip.json", receipt.dump());
  f.row["node"] = nullptr;
  f.row["ark_round_trip"] = witness;
  f.Persist();
  FixtureIndex index;
  index.Import(f.Reader());
  const auto result = index.Lookup(f.Instruction());
  Require(result.at("node").is_null() && result.at("ark_round_trip").at("status") == "pass", result.dump());
  f.row["ark_round_trip"]["pc"] = 6;
  f.ExpectFailure("round-trip event correspondence changed");
  f.row["ark_round_trip"]["semantic_family"] = "typed::Other";
  f.ExpectFailure("round-trip semantic-family mismatch");
}

void AtomicImport() {
  Fixture f;
  auto bad = f.row;
  bad["node"]["skipped"] = true;
  bad["pc"] = 1;
  f.Persist(bad.dump() + "\n");
  FixtureIndex index;
  Reject("skipped/refused", [&] { index.Import(f.Reader()); });
  Require(index.Lookup(f.Instruction()).at("node").is_null(), "partial import escaped");
}

}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 1, "usage: oracle_import_test");
  const auto executable = fs::canonical(argv[0]);
  const auto producer = fs::canonical(__FILE__);
  cli_fixture::Workspace workspace;
  EventChecks();
  IdentityAndLookup(producer, executable);
  Records();
  Provenance();
  Passes();
  AtomicImport();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

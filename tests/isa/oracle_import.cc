// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "oracle_import.h"

#include "isa/evidence_artifact.h"

#include <array>
#include <fstream>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <zlib.h>

namespace isa_oracle {
namespace {
namespace fs = std::filesystem;
using std::string;
using Id = std::uint64_t;
constexpr auto kContract = "language_source_v10";
constexpr std::size_t kMetadataLimit = 16 * 1024 * 1024;
constexpr std::size_t kOccurrenceLimit = 1024 * 1024;

void Check(bool condition, const string& message) {
  if (!condition) throw std::invalid_argument(message);
}

Id Number(const Json& value) {
  Check(value.is_number_integer() && value >= 0, "invalid oracle identifier");
  return value.get<Id>();
}

fs::path Path(const Json& artifact) {
  const auto& name = artifact.at("path").get_ref<const string&>();
  Check(name.find('\0') == string::npos, "invalid oracle path");
  std::u8string utf8(name.begin(), name.end());
  const fs::path path(utf8);
  Check(path.is_absolute(), "expected absolute oracle path");
  return fs::canonical(path);
}

fs::path VerifyArtifact(const Json& artifact) {
  const auto file = Path(artifact);
  Check(FileDigest(file) == artifact.at("sha256").get_ref<const string&>(), "stale oracle artifact: " + file.string());
  return file;
}

Json Metadata(const fs::path& path) {
  const auto size = fs::file_size(path);
  Check(size <= kMetadataLimit, "oracle metadata resource limit");
  std::ifstream input(path, std::ios::binary);
  string bytes(static_cast<std::size_t>(size), '\0');
  input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  Check(input.good() && input.peek() == std::char_traits<char>::eof() && !input.bad(),
        "incomplete oracle metadata");
  return Json::parse(bytes);
}

template<class Consume>
void Occurrences(const fs::path& path, Consume consume) {
#ifdef _WIN32
  auto file = gzopen_w(path.c_str(), "rb");
#else
  auto file = gzopen(path.c_str(), "rb");
#endif
  std::unique_ptr<std::remove_pointer_t<gzFile>, decltype(&gzclose)> stream(file, gzclose);
  Check(file && !gzdirect(file), "expected gzip occurrence stream");
  std::array<char, 32768> chunk;
  string line;
  for (;;) {
    const auto count = gzread(file, chunk.data(), static_cast<unsigned>(chunk.size()));
    Check(count >= 0, "invalid gzip occurrence stream");
    if (!count) break;
    std::string_view remaining(chunk.data(), static_cast<std::size_t>(count));
    while (!remaining.empty()) {
      const auto newline = remaining.find('\n');
      const auto length = newline == remaining.npos ? remaining.size() : newline + 1;
      Check(line.size() + length <= kOccurrenceLimit, "oracle occurrence resource limit");
      line.append(remaining.substr(0, length));
      remaining.remove_prefix(length);
      if (newline != remaining.npos) {
        consume(Json::parse(line));
        line.clear();
      }
    }
  }
  Check(gzeof(file) && gzclose(stream.release()) == Z_OK, "truncated gzip occurrence stream");
  if (!line.empty()) consume(Json::parse(line));
}

using Site = std::tuple<Id, Id, Id>;
struct Records {
  std::set<Id> covered;
  std::map<Site, Json> witnesses;
};

Records VerifyRecords(const Json& manifest, const Json& evidence) {
  std::map<Id, string> complete;
  for (const auto& row : manifest.at("records")) {
    if (!row.contains("source_status") || row.at("source_status") != 0) continue;
    const auto mode = row.value("source_language", "") == "javascript-script" ? "script" : "module";
    Check(complete.emplace(Number(row.at("entity")), mode).second, "duplicate manifest record");
  }
  Records result;
  for (const auto& record : evidence.at("records")) {
    const auto id = Number(record.at("record"));
    Check(complete.contains(id), "oracle has incomplete record");
    Check(result.covered.insert(id).second, "duplicate oracle record");
    Check(record.value("source_mode", "module") == complete.at(id), "oracle script/module mode mismatch");
    VerifyArtifact(record.at("emitted"));
    if (!record.contains("round_trip") || record.at("round_trip").is_null()) continue;
    const auto receipt = Metadata(VerifyArtifact(record.at("round_trip")));
    for (const auto* key : {"compiler", "disassembler", "abc"}) VerifyArtifact(receipt.at(key));
    std::set<std::pair<Id, Id>> targets;
    for (const auto& event : receipt.at("events")) {
      const auto& witness = event.at("witness");
      const Site site{id, Number(event.at("method")), Number(event.at("pc"))};
      Check(result.witnesses.emplace(site, witness).second &&
            targets.emplace(Number(witness.at("method")), Number(witness.at("pc"))).second,
            "duplicate round-trip event");
    }
  }
  Check(!result.covered.empty(), "oracle has no covered records");
  return result;
}
}  // namespace

void EventBudget::Admit(std::size_t charge) {
  if (charge > remaining_) throw std::length_error("round-trip event byte resource limit");
  remaining_ -= charge;
}

OccurrenceKey Key(const Json& row) {
  return {row.at("sha256").get<string>(), Number(row.at("profile")), Number(row.at("record")),
          Number(row.at("method")), Number(row.at("pc"))};
}

EvidenceReader::EvidenceReader(string engine_digest, string probe_digest,
                               const std::vector<TrustedProducer>& producers)
    : engine_digest_(std::move(engine_digest)), probe_digest_(std::move(probe_digest)) {
  for (const auto& producer : producers) {
    const auto source = fs::canonical(producer.source);
    Check(trusted_.emplace(source, std::pair{FileDigest(source), DescribeArtifact(producer.writer)}).second,
          "duplicate oracle producer registration");
  }
}

EvidenceInput EvidenceReader::Read(const fs::path& file, const Consumer& consume) const {
  const auto path = fs::canonical(file);
  const auto evidence = Metadata(path);
  Check(evidence.at("schema") == 1 && Number(evidence.at("cases")) > 0,
        "oracle schema or executed-case count");
  const auto producer = trusted_.find(Path(evidence.at("producer")));
  Check(producer != trusted_.end(), "unregistered oracle producer");
  for (const auto* key : {"writer", "producer", "engine", "probe", "original"})
    VerifyArtifact(evidence.at(key));
  if (evidence.contains("dependencies"))
    for (const auto& dependency : evidence.at("dependencies")) VerifyArtifact(dependency);
  const auto& [source_digest, writer] = producer->second;
  Check(evidence.at("producer").at("sha256") == source_digest, "stale oracle producer");
  const auto& actual = evidence.at("writer");
  Check(Path(actual) == Path(writer) && actual.at("sha256") == writer.at("sha256"), "stale oracle writer");
  Check(evidence.at("engine").at("sha256") == engine_digest_ &&
        evidence.at("probe").at("sha256") == probe_digest_, "oracle belongs to stale production/probe binary");
  Check(evidence.at("contract") == kContract, "unknown oracle recovery contract");
  const auto manifest = Metadata(VerifyArtifact(evidence.at("manifest")));
  const auto abc = VerifyArtifact(evidence.at("abc"));
  const auto& digest = evidence.at("abc").at("sha256");
  Check(manifest.at("sha256") == digest && manifest.at("source_contract") == kContract,
        "oracle manifest identity");
  Check(evidence.at("records").is_array() && manifest.at("records").is_array(), "invalid oracle records");
  const auto records = VerifyRecords(manifest, evidence);
  const auto path_bytes = path.u8string();
  const string location(path_bytes.begin(), path_bytes.end());
  Occurrences(VerifyArtifact(evidence.at("occurrences")), [&](const Json& row) {
    const auto key = Key(row);
    const auto id = std::get<2>(key);
    Check(row.at("sha256") == digest && records.covered.contains(id), "oracle occurrence identity");
    Check(!row.contains("ark_runtime") || row.at("ark_runtime").is_null(), "Ark runtime oracle unavailable");
    Json passes{{"node", nullptr}, {"ark_round_trip", nullptr}, {"ark_runtime", nullptr}};
    for (const string kind : {"node", "ark_round_trip"}) {
      if (!row.contains(kind) || row.at(kind).is_null()) continue;
      const auto& witness = row.at(kind);
      Check(witness.value("status", "") == "pass" && !witness.value("skipped", false),
            "skipped/refused oracle cannot pass");
      if (kind == "ark_round_trip") {
        Check(witness.at("semantic_family") == row.at("semantic_family"), "round-trip semantic-family mismatch");
        const auto match = records.witnesses.find({id, Number(row.at("method")), Number(row.at("pc"))});
        Check(match != records.witnesses.end() && match->second == witness,
              "round-trip event correspondence changed");
      }
      passes[kind] = {{"status", "pass"}, {"evidence", location}, {"cases", evidence.at("cases")},
                      {"semantic_family", row.at("semantic_family")}, {"opcode", row.at("opcode")},
                      {"witness", witness}, {"exclusions", evidence.value("exclusions", Json::array())}};
    }
    consume(key, passes);
  });
  return {abc, digest.get<string>()};
}

Json EvidenceReader::Lookup(const Json& instruction, const Json& passes) {
  Check(instruction.at("recovery").at(kContract).at("record_status") == 0,
        "oracle recovery is not currently complete");
  Check(instruction.at("lift").at("status") == "ok", "oracle occurrence now refuses raw lift");
  Check(passes.at("ark_runtime").is_null(), "Ark runtime oracle unavailable");
  for (const auto* kind : {"node", "ark_round_trip"}) {
    const auto& item = passes.at(kind);
    if (item.is_null()) continue;
    Check(item.at("opcode") == instruction.at("encoding").at("opcode") &&
          item.at("semantic_family") == instruction.at("lift").at("semantic_family"),
          "oracle occurrence opcode/family changed");
  }
  return passes;
}

namespace {
Json NoPasses() {
  return {{"node", nullptr}, {"ark_round_trip", nullptr}, {"ark_runtime", nullptr}};
}

void MergePasses(Json& previous, const Json& incoming) {
  for (const auto* kind : {"node", "ark_round_trip"}) {
    const auto& next = incoming.at(kind);
    if (next.is_null()) continue;
    for (const auto* existing : {"node", "ark_round_trip"}) {
      const auto& old = previous.at(existing);
      if (old.is_null()) continue;
      Check(old.at("opcode") == next.at("opcode") &&
            old.at("semantic_family") == next.at("semantic_family"),
            "conflicting occurrence identity");
    }
    previous[kind] = next;
  }
}
}  // namespace

void OccurrenceIndex::Import(const EvidenceReader& reader, const fs::path& file) {
  Check(!joining_, "cannot import during probe join");
  // No mutation until the entire stream, including its gzip trailer, is valid.
  std::map<OccurrenceKey, Entry> pending;
  auto input = reader.Read(file, [&](const OccurrenceKey& key, const Json& passes) {
    const auto prior = entries_.find(key);
    auto [it, inserted] = pending.try_emplace(key);
    Check(inserted, "duplicate occurrence within evidence");
    if (prior == entries_.end()) it->second.passes = passes;
    else {
      it->second.passes = prior->second.passes;
      MergePasses(it->second.passes, passes);
    }
  });
  Check(input_.digest.empty() || input_.digest == input.digest, "mixed ABC occurrence index");
  if (input_.digest.empty()) input_ = std::move(input);
  imported_ += pending.size();
  entries_.merge(pending);
  for (auto& [key, entry] : pending) entries_.at(key).passes.swap(entry.passes);
}

Json OccurrenceIndex::Lookup(const Json& instruction) const {
  const auto it = entries_.find(Key(instruction));
  return it == entries_.end() ? NoPasses() : EvidenceReader::Lookup(instruction, it->second.passes);
}

Json OccurrenceIndex::Join(const Json& instruction) {
  joining_ = true;
  const auto key = Key(instruction);
  Check(std::get<0>(key) == input_.digest, "raw fingerprint mismatch");
  const auto it = entries_.find(key);
  if (it == entries_.end()) return NoPasses();
  Check(!it->second.matched, "duplicate probe occurrence");
  auto passes = EvidenceReader::Lookup(instruction, it->second.passes);
  it->second.matched = true;
  ++matched_;
  return passes;
}

void OccurrenceIndex::RequireComplete() const {
  Check(joining_ && matched_ == entries_.size(), "unmatched oracle occurrence");
}
}  // namespace isa_oracle

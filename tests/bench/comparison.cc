// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <string_view>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;

string Bytes(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  file.exceptions(std::ios::badbit | std::ios::failbit);
  return {std::istreambuf_iterator<char>(file), {}};
}

string Digest(const string& bytes) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned length = 0;
  Require(EVP_Digest(bytes.data(), bytes.size(), digest, &length, EVP_sha256(), nullptr) == 1 &&
          length == 32, "SHA-256");
  constexpr char digits[] = "0123456789abcdef";
  string text;
  for (unsigned i = 0; i != length; ++i) {
    text += digits[digest[i] >> 4];
    text += digits[digest[i] & 15];
  }
  return text;
}

struct Result {
  string source, diagnostics;
  std::array<size_t, 4> counts{};
  bool operator==(const Result&) const = default;
};

// The engine driver frames each image by byte length, then terminates
// each function body (including an absent reading) with a NUL.
std::string_view Take(std::string_view& bytes, char separator) {
  const auto end = bytes.find(separator);
  Require(end != std::string_view::npos, "truncated recovery result");
  const auto field = bytes.substr(0, end);
  bytes.remove_prefix(end + 1);
  return field;
}

std::string_view Image(std::string_view& bytes) {
  const auto length = Take(bytes, '\n');
  size_t size = 0;
  const auto last = length.data() + length.size();
  const auto parsed = std::from_chars(length.data(), last, size);
  Require(parsed.ec == std::errc{} && parsed.ptr == last && size <= bytes.size(),
          "invalid recovery frame length");
  const auto frame = bytes.substr(0, size);
  bytes.remove_prefix(size);
  return frame;
}

// Decode the existing benchmark stream outside the measured process.
// A file may contain several failing records or no selected records.
void CheckAbcFiles(const Result& result, const std::vector<fs::path>& paths, bool require_complete) {
  std::string_view diagnostics = result.diagnostics, source = result.source;
  size_t complete = 0, failed = 0, refused = 0, incomplete = 0;
  size_t affected = 0, unselected = 0;
  auto number = [](std::string_view field) {
    size_t value{};
    const auto end = field.data() + field.size();
    const auto parsed = std::from_chars(field.data(), end, value);
    Require(parsed.ec == std::errc{} && parsed.ptr == end, "invalid ABC diagnostic number");
    return value;
  };
  auto pair = [&] {
    auto row = Take(diagnostics, '\n');
    const auto first = number(Take(row, ' '));
    return std::pair{first, number(row)};
  };
  for (const auto& path : paths) {
    Require(Take(diagnostics, '\n') == path.string(), "unexpected ABC order");
    auto bodies = Image(source);
    bool selected = false, problem = false;
    // The driver receives absolute paths. Record headers start with an offset.
    while (!diagnostics.empty() && diagnostics.front() >= '0' && diagnostics.front() <= '9') {
      selected = true;
      const auto [offset, kind] = pair();
      if (kind == 0) {
        Take(bodies, '\0');
        if (!diagnostics.starts_with("incomplete\n")) {
          ++complete;
          continue;
        }
        Take(diagnostics, '\n');
        ++incomplete;
      } else if (kind == 1) {
        ++failed;
      } else {
        Require(kind == 2, "unknown ABC recovery status");
        ++refused;
      }
      problem = true;
      std::cout << path.parent_path().filename().string() << '/' << path.filename().string()
                << " record_offset=" << offset;
      if (kind == 2) {
        const auto [category, reason] = pair();
        std::cout << " refusal_class=" << category << " reason=" << reason;
      } else {
        std::cout << (kind == 1 ? " program_failure" : " incomplete");
      }
      std::cout << '\n';
    }
    Require(bodies.empty(), "extra ABC record body");
    affected += problem;
    unselected += !selected;
  }
  Require(diagnostics.empty() && source.empty() && complete == result.counts[0] &&
          failed + refused + incomplete == result.counts[1], "ABC census mismatch");
  if (require_complete) Require(!affected && !unselected, "incomplete ABC fixture coverage");
  std::cout << "abc affected_files=" << affected << " no_selected_records=" << unselected
            << " complete_records=" << complete << " program_failures=" << failed
            << " refusals=" << refused << " incomplete=" << incomplete << '\n';
}

void CompareBodies(const Result& baseline, const Result& candidate,
                   const std::vector<fs::path>& paths) {
  std::string_view before = baseline.source, after = candidate.source;
  std::string_view diagnostics = baseline.diagnostics;
  size_t strict = 0, refused = 0, strict_changes = 0, reading_changes = 0, gained = 0, lost = 0;
  for (const auto& path : paths) {
    Require(Take(diagnostics, '\n') == path.string(), "unexpected image order");
    const auto left = Image(before), right = Image(after);
    auto old_body = left, new_body = right;
    string changed;
    for (size_t i = 0; !old_body.empty() || !new_body.empty(); ++i) {
      const auto old_text = Take(old_body, '\0'), new_text = Take(new_body, '\0');
      const bool accepted = Take(diagnostics, '\n') == "ok";
      if (accepted) ++strict;
      else ++refused;
      if (old_text == new_text) continue;
      if (accepted) ++strict_changes;
      else ++reading_changes;
      gained += old_text.empty();
      lost += new_text.empty();
      changed += (accepted ? " S" : " R") + std::to_string(i);
    }
    if (!changed.empty())
      std::cout << path.filename().string() << " bytes=" << left.size() << "->" << right.size()
                << " changed_indices=" << changed << '\n';
  }
  Require(before.empty() && after.empty() && diagnostics.empty() &&
          strict == baseline.counts[0] && refused == baseline.counts[1], "image census mismatch");
  std::cout << "elf strict_changed=" << strict_changes << " reading_changed=" << reading_changes
            << " gained=" << gained << " lost=" << lost << '\n';
  Require(!lost, "previously recovered ELF body missing");
}

struct Samples {
  static constexpr int rounds = 6;
  using Series = std::array<double, rounds>;
  Series wall{}, cpu{};

  static double Median(Series values) {
    std::ranges::sort(values);
    return (values[(rounds - 1) / 2] + values[rounds / 2]) / 2;
  }
  // Preserve the run order. Sorting the two series in place loses the pairing.
  static double PairedChange(const Series& before, const Series& after) {
    Series changes{};
    for (int i = 0; i < rounds; ++i)
      changes[i] = 100 * (after[i] / before[i] - 1);
    return Median(changes);
  }
  void Report(const string& name) const {
    const auto [low, high] = std::ranges::minmax(wall);
    std::cout << name << " wall_ms=" << Median(wall) << " cpu_ms=" << Median(cpu)
              << " range_ms=" << low << ".." << high << '\n';
  }
};

std::vector<fs::path> CallFixtures(const fs::path& tests) {
  std::vector<fs::path> fixtures;
  for (const auto& dir : fs::directory_iterator(tests / "fixtures/isa")) {
    if (!dir.is_directory() || dir.path().filename().string().find("call") == string::npos) continue;
    for (const auto& file : fs::directory_iterator(dir))
      if (file.path().extension() == ".abc") fixtures.push_back(file.path());
  }
  return fixtures;
}

void Compare(const std::array<string, 2>& versions, string name, std::vector<fs::path> paths,
             unsigned repetitions, bool check_workers = false) {
  Require(!paths.empty(), name + " missing inputs");
  std::ranges::sort(paths);
  const auto list = name + ".list";
  std::ofstream inputs(list);
  inputs.exceptions(std::ios::failbit | std::ios::badbit);
  string hashes;
  for (const auto& path : paths) {
    inputs << path.string() << '\n';
    hashes += Digest(Bytes(path)) + '\n';
  }
  inputs.close();
  std::cout << name << " inputs=" << paths.size() << " sha256=" << Digest(hashes) << '\n';
  std::array<Samples, 2> samples{};
  auto run = [&](unsigned version, int round) {
    const string prefix = name + std::to_string(version);
    const auto output = RunChecked({versions[version], list,
        round < 0 ? "1" : std::to_string(repetitions), prefix,
        check_workers && version == 0 ? "1" : round < 0 ? "8" : "4"});
    std::istringstream stream(output);
    Result result;
    double wall{}, cpu{};
    stream >> wall >> cpu;
    for (auto& count : result.counts) stream >> count;
    string extra;
    Require(stream && std::isfinite(wall) && std::isfinite(cpu) && wall > 0 && cpu > 0 &&
            !(stream >> extra), "invalid measurement " + output);
    result.source = Bytes(prefix + ".source");
    result.diagnostics = Bytes(prefix + ".diag");
    Require(!result.source.empty() && !result.diagnostics.empty() && result.counts[0],
            "empty recovery " + prefix);
    if (round >= 0) {
      samples[version].wall[round] = wall * 1000 / repetitions;
      samples[version].cpu[round] = cpu * 1000 / repetitions;
    }
    std::cout << prefix << " round=" << round << " " << output << std::flush;
    return result;
  };
  const std::array references{run(0, -1), run(1, -1)};
  Require(references[0].counts == references[1].counts &&
          references[0].diagnostics == references[1].diagnostics, name + " outcome changed");
  if (name == "abc") {
    Require(references[0].source == references[1].source, "ABC source changed");
    CheckAbcFiles(references[1], paths, check_workers);
    if (check_workers) {
      std::cout << "ABC 1/8 workers matched source_sha256=" << Digest(references[1].source) << '\n';
      return;
    }
  } else {
    CompareBodies(references[0], references[1], paths);
  }
  // ELF readability changes are reviewed independently against the business corpus.
  for (int round = 0; round < Samples::rounds; ++round)
    for (unsigned position : {0u, 1u}) {
      const unsigned version = position ^ (round & 1);
      Require(run(version, round) == references[version], name + " worker output mismatch");
    }
  for (unsigned version : {0u, 1u}) {
    std::cout << "source_sha256=" << Digest(references[version].source) << " ";
    samples[version].Report(name + std::to_string(version));
  }
  std::cout << name << " paired_wall_pct=" << Samples::PairedChange(samples[0].wall, samples[1].wall)
            << " paired_cpu_pct=" << Samples::PairedChange(samples[0].cpu, samples[1].cpu)
            << " source_equal=" << (references[0].source == references[1].source) << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc == 4 && std::string_view(argv[1]) == "--abc-workers") {
    const auto engine = fs::absolute(argv[2]).string();
    auto fixtures = CallFixtures(fs::absolute(argv[3]));
    cli_fixture::Workspace workspace;
    Compare({engine, engine}, "abc", std::move(fixtures), 1, true);
    return 0;
  }
  Require(argc == 5, "expected baseline candidate fixture-builder tests");
  const std::array versions{fs::absolute(argv[1]).string(), fs::absolute(argv[2]).string()};
  const auto builder = fs::absolute(argv[3]).string();
  const auto tests = fs::absolute(argv[4]);
  cli_fixture::Workspace workspace;
  for (const auto& version : versions)
    std::cout << version << " sha256=" << Digest(Bytes(version)) << '\n';
  fs::create_directory("images");
  for (const auto& app : {"ledger", "routes"})
    RunChecked({builder, "--benchmark-inputs", (tests / "native").string(), "images", app});
  std::vector<fs::path> images;
  for (const auto& image : fs::directory_iterator("images")) images.push_back(image.path());
  Require(images.size() == 20, "incomplete application builds");
  Compare(versions, "abc", CallFixtures(tests), 3);
  Compare(versions, "elf", std::move(images), 200);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

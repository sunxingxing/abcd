// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

// Manual engine benchmark. Link this same driver against each checkout.
// Inputs are trusted, independently built fixtures, never production data.
#include <array>
#include <charconv>
#include <chrono>
#include <ctime>
#include <exception>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include "abc/metadata_cursor.h"
#include "abcd/analysis/creation_site_instructions.h"
#include "abcd/analysis/method_roles.h"
#include "abcd/artifact/frontend.h"
#include "abcd/corpus/detect.h"
#include "abcd/source/global_reference.h"
#include "abcd/source/record_module_context.h"
#include "abcd/source/record_program.h"
#include "abcd/source/record_source.h"
#include "abcd/source/source_contract.h"
#include "abcd/source/source_route.h"
#include "source/record_context.h"

namespace {
using namespace abcd;
struct Item {
  std::string name;
  std::unique_ptr<corpus::AbcFile> file;
  std::string source, diagnoses;
  size_t accepted{}, refused{}, calls{}, open{};
  void Recover() {
    source.clear();
    diagnoses.clear();
    accepted = refused = calls = open = 0;
    auto bytes = file->Snapshot();
    if (auto* factory = artifact::SelectFrontend(bytes)) {
      auto result =
          factory->Visit(bytes, [&](const artifact::Backend& backend) {
            std::vector<artifact::FunctionArgument> args;
            for (size_t i = 0; i < backend.Functions().size(); ++i) {
              artifact::RecoveryEvidence facts;
              auto entry = backend.Recover(i, &args, &facts);
              calls += facts.summary.calls.size();
              open += !facts.open_body.empty() && !facts.verification.open_unwind_prefix;
              if (auto* success = std::get_if<artifact::Source>(&entry)) {
                ++accepted;
                source += success->text;
                diagnoses += "ok\n";
              } else {
                ++refused;
                source += facts.reading;
                diagnoses += std::get<artifact::Failure>(entry).reason;
                diagnoses += '\n';
              }
              source += '\0';
            }
            return 0;
          });
      if (!std::holds_alternative<int>(result)) throw std::runtime_error(name);
      return;
    }
    auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
    auto header = std::get<abc::Header>(abc::ParseHeader(
        std::span(hash.prefix).first(hash.prefix_size), hash.size));
    auto identity = source::MakeRouteInputIdentity(hash, header);
    identity.contract = source::kSourceContract;
    auto index =
        std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
    auto lookup =
        std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
    auto pack = std::get<abc::FilePackaging>(
        abc::DetectFilePackaging(*file, header, index));
    auto bundle = pack == abc::FilePackaging::kBundle
                      ? std::optional{source::BundleSourceEntry::Find(index)}
                      : std::nullopt;
    auto census = analysis::CreationSiteInstructions::CollectIndexed(
        *file, header, index, {}, nullptr, 1);
    auto sites = census ? &*census : nullptr;
    auto roles = std::get<analysis::MethodRoleIndex>(
        analysis::MethodRoleIndex::Build(*file, header, index, lookup, sites));
    auto funcs = std::get<analysis::FunctionCreationSites>(
        analysis::FunctionCreationSites::Build(*file, header, index, lookup,
                                               sites));
    auto classes = std::get<analysis::ClassMethodSites>(
        analysis::ClassMethodSites::Build(*file, header, index, lookup, sites));
    for (auto& record : index.records) {
      abc::MetadataReadWindow window(*file);
      auto context = source::ReadRecordModuleContext(
          *file, header, index, record, pack, bundle ? &*bundle : nullptr);
      auto* ready = std::get_if<source::RecordModuleContext>(&context);
      if (!ready) throw std::runtime_error(name);
      source::RecordContext bound(*file, header, index, lookup, record, *ready);
      if (!bound.module &&
          !(bound.attributes && bound.attributes->common_js.value_or(false)) &&
          !(source::GlobalScripts(identity.contract) && bound.HasEntry()))
        continue;
      auto result =
          source::RecoverRecord(bound, roles, identity, &funcs, &classes, {},
                                nullptr, source::RecordSourceMode::kVerified,
                                source::RecordPositionOutput::kOmit);
      diagnoses += std::to_string(record.offset.value) + " " +
                   std::to_string(result.index()) + "\n";
      if (auto* refusal = std::get_if<source::RouteRefusal>(&result)) {
        diagnoses +=
            std::to_string(
                static_cast<unsigned>(refusal->failure.failure_class)) +
            " " +
            std::to_string(static_cast<unsigned>(refusal->failure.reason)) +
            "\n";
      }
      if (auto* p = std::get_if<source::PrintedSource>(&result)) {
        if (p->incomplete) {
          ++refused;
          diagnoses += "incomplete\n";
        } else
          ++accepted;
        source += p->text.View();
        source += '\0';
      } else
        ++refused;
    }
  }
};
// No shared worker state or final source cache. Each file owns the last
// result only so the caller can compare the two versions outside timing.
template <size_t Workers>
void Batch(std::vector<Item>& jobs, size_t repeat) {
  std::array<std::exception_ptr, Workers> errors{};
  std::array<std::jthread, Workers> workers;
  for (size_t t = 0; t < Workers; t++)
    workers[t] = std::jthread([&, t] {
      try {
        for (size_t r = 0; r < repeat; r++)
          for (size_t i = t; i < jobs.size(); i += Workers) jobs[i].Recover();
      } catch (...) {
        errors[t] = std::current_exception();
      }
    });
  for (auto& w : workers) w.join();
  for (auto& error : errors)
    if (error) std::rethrow_exception(error);
}
}  // namespace
int main(int argc, char** argv) try {
  if (argc != 5)
    throw std::runtime_error(
        "usage: recovery LIST REPETITIONS OUTPUT_PREFIX 1|4|8");
  size_t repeat{};
  const std::string_view count(argv[2]);
  const auto end = count.data() + count.size();
  const auto parsed = std::from_chars(count.data(), end, repeat);
  const auto threads = std::string_view(argv[4]);
  if (parsed.ec != std::errc{} || parsed.ptr != end || !repeat ||
      (threads != "1" && threads != "4" && threads != "8"))
    throw std::runtime_error("invalid benchmark configuration");
  const auto batch = threads == "1" ? Batch<1> : threads == "4" ? Batch<4> : Batch<8>;
  std::vector<Item> jobs;
  std::ifstream list(argv[1]);
  for (std::string name; getline(list, name);) {
    auto file = std::get<std::unique_ptr<abcd::corpus::AbcFile>>(
        abcd::corpus::AbcFile::Open(name));
    if (file->PrepareSnapshot() || file->Snapshot().empty())
      throw std::runtime_error(name);
    jobs.push_back({name, std::move(file)});
  }
  if (jobs.empty() || !list.eof())
    throw std::runtime_error("missing or incomplete input list");
  batch(jobs, 1);
  auto start = std::chrono::steady_clock::now();
  auto cpu = clock();
  batch(jobs, repeat);
  auto seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - start)
          .count();
  auto used = double(clock() - cpu) / CLOCKS_PER_SEC;
  std::ofstream out(std::string(argv[3]) + ".source", std::ios::binary),
      diag(std::string(argv[3]) + ".diag");
  size_t accepted = 0, refused = 0, calls = 0, adapters = 0;
  for (auto& job : jobs) {
    out << job.source.size() << '\n' << job.source;
    diag << job.name << '\n' << job.diagnoses;
    accepted += job.accepted;
    refused += job.refused;
    calls += job.calls;
    adapters += job.open;
  }
  std::cout << seconds << " " << used << " " << accepted << " " << refused
            << " " << calls << " " << adapters << "\n";
  out.close();
  diag.close();
  return (!out || !diag);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

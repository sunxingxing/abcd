// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "sve_predicate_guest.h"

#include <set>

namespace sve_coverage {
using cli_fixture::Require;
using sve_predicate_guest::Json;
using sve_predicate_guest::models;
using std::string;
inline constexpr auto inventory = "40954b8af39dbd35863c13fee1ee3e1b95bf9d77c7d460f7cbcbff1169abc8e8";

// Consume only the current suite's successful, unrestricted QEMU runs.
// A CPU/length pair is a runtime observation, never a separate ISA form.
template<class Probes>
Json Observations(const std::filesystem::path& directory, const string& stem,
                  const Probes& probes, const string& input_bytes, unsigned samples) {
  Json observations = Json::array();
  string version;
  for (const string order : {"le", "be"}) {
    auto rows = Json::parse(cli_fixture::Read(directory / (stem + "." + order + ".json")));
    Require(rows.is_array() && rows.size() == std::size(models) * probes.size(),
            "incomplete CPU evidence for " + stem);
    std::size_t index = 0;
    for (const auto& model : models) {
      for (const auto& probe : probes) {
        auto& row = rows.at(index++);
        const auto& runtime = row.at("runtime");
        const auto emulator = order == "le" ? "qemu-aarch64 version " : "qemu-aarch64_be version ";
        const auto label = runtime.at("version").get<string>();
        Require(label.starts_with(emulator), "wrong emulator for " + order);
        const auto release = label.substr(std::string_view(emulator).size());
        if (version.empty()) version = release;
        Require(!release.empty() && version == release, "unpaired QEMU releases");
        Require(row.at("word") == probe.word && row.at("byte_order") == order &&
                    row.at("probe") == probe.name + ":" + model.name &&
                    row.at("case_id") == sve_predicate_guest::CaseId(probe.instruction, input_bytes) &&
                    row.at("oracle") == "qemu" && row.at("disabled") == "requires_sve" &&
                    row.at("executions") == model.bits.size() * samples &&
                    runtime.at("predicate_inputs") == samples &&
                    runtime.at("environment") == "linux-user" &&
                    runtime.at("cpus") == Json::array({model.name}) &&
                    runtime.at("vector_bits") == model.bits &&
                    !runtime.contains("oracle_limited_vector_bits"),
                "unexpected SVE observation: " + probe.name);
        row["scope"] = "scalable_" + stem.substr(4);
        row["test"] = "native_" + stem + "_test";
        observations.push_back(std::move(row));
      }
    }
  }
  return observations;
}

// Extend only an untouched SVE row in the pinned inventory. Other rows,
// including their original verification status, belong to the input report.
inline void Extend(Json& report, const string& name, const string& test, Json profiles, Json observations) {
  Require(report.at("release") == "2026-03" && report.at("sha256") == inventory,
          "wrong ARM64 inventory");
  auto& row = report.at("forms").at(name);
  const Json gaps = {"decode", "lift", "effects", "output", "negative", "execution",
                     "feature_gate", "runtime_state"};
  Require(row.at("group") == "sve" && row.at("status") == "unverified" &&
              row.at("gaps") == gaps && row.at("evidence") == Json::object() &&
              !row.contains("probes") && !row.contains("decoder_profiles") &&
              !observations.empty() && !profiles.empty(), "refusing to replace existing evidence");
  std::set<string> observed;
  for (const auto& probe : observations) {
    Require(probe.at("test") == test, "wrong test owner");
    const auto& runtime = probe.at("runtime");
    observed.insert("observed/linux-user/" + runtime.at("cpus").at(0).get<string>() +
                    "/" + probe.at("byte_order").get<string>());
  }
  for (const auto& stage : gaps)
    if (stage != "runtime_state") row["evidence"][stage.get<string>()] = test;
  row["status"] = "partial";
  row["gaps"] = Json::array({"runtime_state"});
  for (const string axis : {"group", "revision", "features"}) {
    auto& bucket = report.at("groups").at(axis + "=" + row.at(axis).get<string>());
    const auto remaining = bucket.at("unverified").get<unsigned>();
    Require(remaining && remaining <= bucket.at("forms").get<unsigned>(), "bad inventory counts");
    if (remaining == 1) bucket.erase("unverified");
    else bucket["unverified"] = remaining - 1;
    auto add = [&](const string& key, std::size_t count = 1) {
      bucket[key] = bucket.value(key, std::size_t{}) + count;
    };
    add("partial");
    for (const auto& [key, value] : row.at("evidence").items()) add(key);
    add("profile_checked_forms");
    add("profile_checks", profiles.size());
    for (const auto& key : observed) add(key);
  }
  row["decoder_profiles"] = std::move(profiles);
  row["probes"] = std::move(observations);
}
}  // namespace sve_coverage

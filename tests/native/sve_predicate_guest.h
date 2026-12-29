// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "cli_fixture.h"
#include "execution_evidence.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

namespace sve_predicate_guest {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;
using std::string_view;
using std::to_string;

inline constexpr auto lengths = [] {
  std::array<unsigned, 16> bits{};
  for (unsigned i = 0; i < bits.size(); ++i) bits[i] = 128 * (i + 1);
  return bits;
}();

struct Model {
  string name;
  std::vector<unsigned> bits;
};
inline const Model models[] = {{"max", std::vector<unsigned>(lengths.begin(), lengths.end())},
                               {"a64fx", {512}}, {"neoverse-v1", {256}}, {"neoverse-n2", {128}}};

struct Tools {
  string engine, compiler, include;
  fs::path evidence;
};

inline void Write(const string& file, const string& data) {
  std::ofstream out(file, std::ios::binary);
  out << data;
  out.close();
  Require(out.good(), "write " + file);
}

inline string Function(const string& name, const string& body) {
  return ".text\n.global " + name + "\n.type " + name + ", %function\n" + name + ":\n" +
         body + "\n.size " + name + ", .-" + name + "\n";
}

inline void Assemble(const string& stem, const string& program, bool big) {
  Write(stem + ".S", program);
  std::vector<string> command{"ccache", "aarch64-linux-gnu-gcc"};
  if (big) command.push_back("-mbig-endian");
  command.insert(command.end(), {"-Wa,-march=armv8.2-a+sve", "-c", stem + ".S", "-o", stem + ".o"});
  RunChecked(command);
}

inline Json Export(const Tools& tools, const string& file, const string& directory, int status, bool sve) {
  std::vector<string> command{tools.engine, "d", "--json", file, "-o", directory, "--require-complete"};
  if (sve) command.insert(command.end(), {"--target-profile", "arm64+sve"});
  const auto report = Json::parse(RunChecked(command, status));
  auto rows = Json::parse(Read(fs::path(directory) / "manifest.json")).at("entries");
  Require(rows.is_array() && report.at("written") == std::count_if(rows.begin(), rows.end(),
              [](const Json& row) { return row.contains("source"); }), directory + ": " + report.dump());
  return rows;
}

inline std::uint64_t Word(string_view data, std::size_t offset, unsigned bytes, bool big) {
  std::uint64_t result = 0;
  for (unsigned i = 0; i < bytes; ++i)
    result = (result << 8) | static_cast<unsigned char>(data.at(offset + (big ? i : bytes - 1 - i)));
  return result;
}

inline string Hex(string_view bytes) {
  constexpr char digits[] = "0123456789abcdef";
  string hex;
  for (unsigned char byte : bytes) {
    hex += digits[byte >> 4];
    hex += digits[byte & 15];
  }
  return hex;
}

inline string CaseId(const string& instruction, const string& inputs) {
  const auto bytes = instruction + "\nret\n" + inputs;
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned size = 0;
  Require(EVP_Digest(bytes.data(), bytes.size(), digest, &size, EVP_sha256(), nullptr) == 1 && size == 32,
          "SHA-256 failed for " + instruction);
  return Hex({reinterpret_cast<const char*>(digest), size});
}

// Only a measured control failure can exclude a direct QEMU observation.
using OracleLimits = std::map<std::pair<string, std::uint32_t>, std::vector<unsigned>>;

struct Target {
  const Tools& tools;
  bool big;
  string order = big ? "be" : "le";
  string emulator = big ? "qemu-aarch64_be" : "qemu-aarch64";

  // Each symbol is one independently encoded instruction and RET.
  template<class Probe>
  Json Recover(const string& stem, const std::vector<Probe>& probes) const {
    string program;
    for (const auto& p : probes) program += Function(p.name, p.instruction + "\nret");
    Assemble(stem, program, big);
    const auto object = stem + ".o";
    RunChecked({"aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", object, stem + ".bin"});
    const auto bytes = Read(stem + ".bin");
    Require(bytes.size() == probes.size() * 8, "unexpected " + stem + " instruction count");
    for (std::size_t i = 0; i < probes.size(); ++i) {
      Require(Word(bytes, i * 8, 4, false) == probes[i].word && Word(bytes, i * 8 + 4, 4, false) == 0xd65f03c0,
              "assembler mismatch: " + probes[i].instruction);
    }
    const auto off = Export(tools, object, "off-" + order, 3, false);
    Require(off.size() == probes.size(), order + ": disabled count");
    for (std::size_t i = 0; i < probes.size(); ++i) {
      const auto& row = off.at(i);
      Require(row.at("symbol") == probes[i].name && row.at("refused") == "requires_sve", row.dump());
    }
    auto rows = Export(tools, object, "on-" + order, 0, true);
    Require(rows.size() == probes.size(), order + ": enabled count");
    for (std::size_t i = 0; i < probes.size(); ++i) {
      const auto& row = rows.at(i);
      Require(row.at("symbol") == probes[i].name && !row.contains("scalar_projection"), row.dump());
    }
    return rows;
  }

  string Source(const Json& row) const {
    return Read(fs::path("on-" + order) / row.at("source").get<string>());
  }

  void Compile(const string& host, const string& guest, const string& object) const {
    Write("host.cc", host);
    RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include, "-c", "host.cc", "-o", "host.o"});
    RunChecked({tools.compiler, "host.o", "-o", "host"});
    Assemble("driver", guest, big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "guest", "driver.o", object});
  }

  // Host output depends on vector length alone. Each CPU must report its
  // actual length in the first eight bytes, in the guest's byte order.
  template<class Compare>
  void Execute(Compare compare) const {
    ExecuteModels([&](const Model&, const string& cpu, unsigned bits, string_view guest, string_view host) {
      compare(cpu, bits, guest, host);
    });
  }

  template<class Compare>
  void ExecuteModels(Compare compare) const {
    std::map<unsigned, string> hosts;
    for (unsigned bits : lengths) hosts.emplace(bits, RunChecked({"./host", to_string(bits)}));
    for (const auto& model : models) {
      for (unsigned bits : model.bits) {
        const auto cpu = model.name == "max" ? "max,sve-default-vector-length=" + to_string(bits / 8) : model.name;
        const auto guest = RunChecked({emulator, "-cpu", cpu, "guest"});
        Require(guest.size() >= 8 && Word(guest, 0, 8, big) == bits / 8, order + " " + cpu + ": unexpected VL");
        compare(model, cpu, bits, string_view(guest).substr(8), string_view(hosts.at(bits)));
      }
    }
  }

  template<class Probe>
  void Evidence(const string& stem, const std::vector<Probe>& probes, const string& input_bytes = {},
                const string& sample_field = {}, std::size_t samples = 1,
                const OracleLimits& limits = {}) const {
    if (tools.evidence.empty()) return;
    const auto version = RunChecked({emulator, "--version"});
    Require(!version.empty(), emulator + ": missing version");
    // Initializers have no input samples and use the bare name on max.
    // Readers identify the input bytes and qualify every CPU, including max.
    const bool sampled = !sample_field.empty();
    Require(sampled ? samples > 0 : samples == 1 && input_bytes.empty(), "invalid predicate sample count");
    std::vector<string> ids;
    if (sampled) {
      ids.reserve(probes.size());
      for (const auto& probe : probes) ids.push_back(CaseId(probe.instruction, input_bytes));
    }
    Json cases = Json::array();
    for (const auto& model : models) {
      Json runtime{{"environment", "linux-user"}, {"version", version.substr(0, version.find_first_of("\r\n"))},
                   {"cpus", Json::array({model.name})}, {"vector_bits", model.bits}};
      if (sampled) runtime[sample_field] = samples;
      const auto suffix = !sampled && model.name == "max" ? string{} : ":" + model.name;
      for (std::size_t i = 0; i < probes.size(); ++i) {
        const auto& p = probes[i];
        cases.push_back({{"word", p.word}, {"probe", p.name + suffix},
                         {"executions", model.bits.size() * samples}, {"byte_order", order}, {"oracle", "qemu"},
                         {"disabled", "requires_sve"}, {"runtime", runtime}});
        if (sampled) cases.back()["case_id"] = ids[i];
        if (limits.empty()) continue;
        const auto it = limits.find({model.name, p.word});
        if (it == limits.end()) continue;
        const auto& excluded = it->second;
        std::vector<unsigned> qualified;
        for (auto bits : model.bits)
          if (std::find(excluded.begin(), excluded.end(), bits) == excluded.end()) qualified.push_back(bits);
        Require(qualified.size() + excluded.size() == model.bits.size(), "invalid excluded VLs for " + p.name);
        auto& item = cases.back();
        item["executions"] = qualified.size() * samples;
        item["runtime"]["vector_bits"] = qualified;
        item["runtime"]["oracle_limited_vector_bits"] = excluded;
      }
    }
    cli_fixture::WriteEvidenceFile(tools.evidence / (stem + "." + order + ".json"), cases.dump());
  }
};

template<class Check>
int RunSuite(const char* engine, const fs::path& compiler, const char* include, Check check) {
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           "aarch64-linux-gnu-objcopy", "qemu-aarch64", "qemu-aarch64_be"}) {
    if (!cli_fixture::Available(tool)) {
      std::cout << "missing: " << tool << '\n';
      return 77;
    }
  }
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  const Tools tools{fs::absolute(engine).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(),
                    fs::absolute(include).string(), evidence ? fs::absolute(*evidence ? evidence : ".") : fs::path{}};
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) check(Target{tools, big});
  return 0;
}
inline constexpr auto predicate_write_state = R"cpp(
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include "abcd/arm64/scalable_predicate.h"

struct RegisterState {
  std::uint64_t x0 = 0, x1 = 0;
  unsigned vl;
  bool fault = false;
  unsigned reads = 0;
  unsigned written = 16;
  bool n, z, c, v;
  std::array<std::array<std::uint8_t, 32>, 16> predicates;

  RegisterState(unsigned bits, unsigned flags)
      : vl(bits), n(flags & 8), z(flags & 4), c(flags & 2), v(flags & 1) {
    for (auto& p : predicates) p.fill(0xa5);
  }
  unsigned Flags() const { return n * 8 + z * 4 + c * 2 + v; }
  unsigned sve_vector_bits() {
    if (++reads != 1 || written != 16) std::abort();
    if (fault) throw 42;
    return vl;
  }
  void write_sve_predicate(unsigned reg, const abcd::arm64::ScalablePredicate& value) {
    if (reg >= predicates.size() || written != 16 || reads != 1 || fault) std::abort();
    const auto bytes = value.Bytes();
    if (bytes.size() != vl / 64) std::abort();
    written = reg;
    std::copy(bytes.begin(), bytes.end(), predicates[reg].begin());
  }
  void CheckOtherRegisters(unsigned reg) const {
    for (unsigned i = 0; i < predicates.size(); ++i)
      if (i != reg && !std::ranges::all_of(predicates[i], [](auto b) { return b == 0xa5; }))
        std::abort();
  }
};
)cpp";

}  // namespace sve_predicate_guest

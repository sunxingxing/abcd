// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "cli_fixture.h"
#include "execution_evidence.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace floating_guest {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;
using std::string_view;
using std::to_string;
using Args = std::vector<string>;
using Conversions = std::map<string, bool>;
using Vector = std::array<std::uint64_t, 5>;

struct Tools {
  string engine, compiler, include;
  fs::path evidence;
};

inline void Write(const string& file, string_view data) {
  std::ofstream output(file, std::ios::binary);
  output << data;
  output.close();
  Require(output.good(), "write " + file);
}

inline string Capture(const Args& command, std::size_t size) {
  // These binary snapshots can exceed 80 MiB. Read directly into one buffer.
  cli_fixture::RunTo(command, "snapshots");
  const auto actual = fs::file_size("snapshots");
  Require(actual == size, command.front() + ": expected " + to_string(size) + " bytes, got " + to_string(actual));
  string bytes(size, '\0');
  std::ifstream file("snapshots", std::ios::binary);
  Require(bool(file.read(bytes.data(), size)), "read snapshots");
  return bytes;
}

inline void Inputs(const string& file, const std::vector<Vector>& vectors, unsigned fields, bool big) {
  string bytes;
  bytes.reserve(vectors.size() * fields * 8);
  for (const auto& input : vectors)
    for (unsigned i = 0; i < fields; ++i)
      for (unsigned j = 0; j < 8; ++j)
        bytes += static_cast<char>((input.at(i) >> (8 * (big ? 7 - j : j))) & 255);
  Write(file, bytes);
}

inline string Function(const string& name, const string& body) {
  return ".text\n.global " + name + "\n.type " + name + ", %function\n" + name + ":\n" +
         body + "\n.size " + name + ", .-" + name + "\n";
}

inline void Assemble(const string& name, const string& program, bool big = false, const string& arch = "armv8-a") {
  Write(name + ".S", program);
  Args args{"ccache", "aarch64-linux-gnu-gcc"};
  if (big) args.push_back("-mbig-endian");
  args.insert(args.end(), {"-Wa,-march=" + arch, "-c", name + ".S", "-o", name + ".o"});
  RunChecked(args);
}

inline Json Export(const Tools& tools, const string& object, const string& directory, int status,
                   const string& profile = {}) {
  Args args{tools.engine, "d", "--json", object, "-o", directory, "--require-complete"};
  if (!profile.empty()) args.insert(args.end(), {"--target-profile", profile});
  const auto result = Json::parse(RunChecked(args, status));
  auto rows = Json::parse(Read(fs::path(directory) / "manifest.json")).at("entries");
  Require(rows.is_array() && result.at("written") == std::count_if(rows.begin(), rows.end(),
              [](const Json& row) { return row.contains("source"); }), directory + ": " + result.dump());
  return rows;
}

inline string Source(const string& directory, const Json& row) {
  return Read(fs::path(directory) / row.at("source").get<string>());
}

inline void CheckEndian(const string& folder, const Json& rows, const Json& baseline,
                        const string& other_folder, const Json& other, const Json& disabled) {
  Require(rows.size() == baseline.size() && rows.size() == other.size() && rows.size() == disabled.size(),
          other_folder + ": mismatched manifest lengths");
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto name = rows.at(i).at("symbol").get<string>();
    Require(other.at(i).at("symbol") == name && baseline.at(i).at("symbol") == name &&
            disabled.at(i).at("symbol") == name &&
            baseline.at(i).value("refused", Json(nullptr)) == disabled.at(i).value("refused", Json(nullptr)) &&
            Source(folder, rows.at(i)) == Source(other_folder, other.at(i)), "endian mismatch: " + name);
  }
}

inline string Emulator(bool big) { return big ? "qemu-aarch64_be" : "qemu-aarch64"; }

inline string Version(bool big) {
  const auto text = RunChecked({Emulator(big), "--version"});
  Require(!text.empty(), "missing QEMU version");
  return text.substr(0, text.find_first_of("\r\n"));
}

inline std::uint32_t Word(string_view bytes, std::size_t offset) {
  std::uint32_t word = 0;
  for (unsigned i = 0; i < 4; ++i)
    word |= std::uint32_t(static_cast<unsigned char>(bytes.at(offset + i))) << (8 * i);
  return word;
}

inline string Text(const string& object) {
  RunChecked({"aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", object, "words.bin"});
  return Read("words.bin");
}

inline Json Runtime(const string& version, const Args& fields) {
  return {{"environment", "linux-user"}, {"version", version}, {"cpus", Json::array({"max"})}, {"observed", fields}};
}

// Assemble witnesses from the object symbol table, never the exporter's offsets.
// Only explicitly paired FMOV conversions can witness a multi-instruction body.
inline void Evidence(const Tools& tools, const string& object, const string& stem, bool big, const Json& rows,
                     const Json& baseline, std::size_t executions, const Json& runtime,
                     const Conversions& conversions = {}, std::optional<bool> native = std::nullopt) {
  if (tools.evidence.empty()) return;
  Require(executions && rows.size() == baseline.size() && Read(object).at(5) == (big ? 2 : 1),
          object + ": inconsistent evidence");
  const auto text = Text(object);
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", object}));
  std::map<string, std::pair<std::size_t, std::size_t>> offsets;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    string type, name;
    std::size_t start, size;
    if (!(fields >> std::hex >> start >> size >> type >> name) || type != "T") continue;
    Require(start <= text.size() && size <= text.size() - start && offsets.emplace(name, std::pair{start, size}).second,
            "invalid text symbol: " + line);
  }
  const string order = big ? "be" : "le";
  Json cases = Json::array();
  std::size_t transfers = 0;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto name = rows.at(i).at("symbol").get<string>();
    const auto& off = baseline.at(i);
    Require(off.at("symbol") == name && rows.at(i).contains("source"), "unmatched " + name);
    const auto [start, size] = offsets.at(name);
    offsets.erase(name);
    const auto conversion = conversions.find(name);
    if (conversion == conversions.end() && size != 8) continue;
    auto word = Word(text, start);
    Json item{{"probe", name}, {"executions", executions}, {"byte_order", order},
              {"disabled", off.value("refused", Json(nullptr))}};
    if (conversion != conversions.end()) {
      Require(size == 12, name + ": conversion length");
      const auto second = Word(text, start + 4);
      const bool to_integer = conversion->second;
      Require((to_integer ? second == 0x9e670000u : word == 0x9e660000u), name + ": wrong FMOV");
      if (!to_integer) word = second;
      Require((word & 1023) == 0, name + ": conversion register mismatch");
      item["transfer"] = to_integer ? "to_integer" : "from_integer";
      ++transfers;
    }
    Require(Word(text, start + size - 4) == 0xd65f03c0u, name + ": missing RET");
    item["word"] = word;
    if (native.has_value()) {
      item["oracle"] = "qemu_sequence";
      item["native_available"] = *native;
    } else {
      item["oracle"] = "qemu";
      item["runtime"] = runtime;
    }
    cases.push_back(std::move(item));
  }
  Require(!cases.empty() && offsets.empty() && transfers == conversions.size(), "incomplete " + object);
  cli_fixture::WriteEvidenceFile(tools.evidence / (stem + "." + order + ".json"), cases.dump());
}

inline string Hex(string_view bytes) {
  constexpr char digits[] = "0123456789abcdef";
  string text;
  for (unsigned char byte : bytes) {
    text += digits[byte >> 4];
    text += digits[byte & 15];
  }
  return text;
}

inline string Execute(const string& stem, const string& object, string code, std::size_t size, bool big) {
  code += "adr x1,results\nldr x2,=" + to_string(size) + "\nmov x8,#64\n1: mov x0,#1\nsvc #0\n"
          "cmp x0,#0\nb.le failed\nadd x1,x1,x0\nsubs x2,x2,x0\nb.ne 1b\nmov x0,#0\nb done\n"
          "failed: mov x0,#1\ndone: mov x8,#93\nsvc #0\n.ltorg\n.balign 16\ninputs: .incbin \"" +
          stem + "-inputs\"\n.bss\n.balign 16\nresults: .skip " + to_string(size) + "\n";
  Assemble(stem + "_driver", code, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", stem + "-run",
              stem + "_driver.o", object});
  return Capture({Emulator(big), "-cpu", "max", stem + "-run"}, size);
}

struct Program {
  string stem, leaves, arch, profile, disabled_profile, folder;
  Args fields;
};

// The first field is a raw 128-bit vector, followed by 64-bit status fields.
// The driver supplies the assembly prefix and writes target-order fp-inputs.
template<class Driver>
void Verify(const Tools& tools, const Program& program, const Json& rows, const Json& baseline,
            std::size_t count, string_view actual, Driver driver, const Conversions& conversions = {}) {
  Require(!program.fields.empty() && count, "empty floating observation");
  const auto stride = 16 + 8 * (program.fields.size() - 1);
  const auto size = rows.size() * count * stride;
  Require(actual.size() == size, "floating host result size");
  for (bool big : {false, true}) {
    if (big && tools.evidence.empty() && !cli_fixture::Available("qemu-aarch64_be")) continue;
    const auto object = program.stem + (big ? "_be.o" : ".o");
    Json other, disabled;
    if (big) {
      Assemble(program.stem + "_be", program.leaves, true, program.arch);
      disabled = Export(tools, object, program.stem + "-be-off", 3, program.disabled_profile);
      other = Export(tools, object, program.stem + "-be-on", 0, program.profile);
      CheckEndian(program.folder, rows, baseline, program.stem + "-be-on", other, disabled);
    }
    const auto expected = Execute("fp", object, driver(big), size, big);
    const auto mismatch = std::mismatch(actual.begin(), actual.end(), expected.begin()).first;
    if (mismatch != actual.end()) {
      const auto record = static_cast<std::size_t>(mismatch - actual.begin()) / stride;
      const auto offset = record * stride;
      throw std::runtime_error(Emulator(big) + " " + rows.at(record / count).at("symbol").get<string>() +
                               " input " + to_string(record % count) + " host=" + Hex(actual.substr(offset, stride)) +
                               " guest=" + Hex(string_view(expected).substr(offset, stride)));
    }
    const auto version = Version(big);
    Evidence(tools, object, program.stem + ".o", big, big ? other : rows, big ? disabled : baseline,
             count, Runtime(version, program.fields), conversions);
    std::cout << program.stem << ' ' << version << ' ' << size / stride << " snapshots\n";
  }
}
}  // namespace floating_guest

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;
using std::uint64_t;

struct Edit {
  uint64_t offset, value;
  unsigned width;
};
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "expected abcd, clang and ld.lld");
  cli_fixture::Workspace workspace;
  std::ofstream("input.s") << R"(
    .text
    .p2align 2
    .global framed, bare, marker
    .set marker,0
    .type framed,%function
framed:
    .cfi_startproc
    add x0,x0,1
    ret
    .cfi_endproc
    .size framed,.-framed
    .type bare,%function
bare:
    ret
    .size bare,.-bare
)";
  RunChecked({"ccache", argv[2], "--target=aarch64-linux-gnu", "-c", "input.s", "-o", "input.o"});
  RunChecked({argv[3], "-shared", "--eh-frame-hdr", "input.o", "-o", "input.so"});
  const auto data = Read("input.so");
  const auto get = [&](uint64_t at, unsigned width) {
    uint64_t value = 0;
    while (width) value = (value << 8) | static_cast<unsigned char>(data.at(at + --width));
    return value;
  };
  const auto sections = get(40, 8), count = get(60, 2);
  const auto find = [&](uint64_t start, uint64_t entries, unsigned stride, unsigned field,
                        unsigned width, unsigned value) {
    for (uint64_t i = 0; i < entries; ++i)
      if (get(start + i * stride + field, width) == value) return start + i * stride;
    throw std::runtime_error("missing ELF fixture entry " + std::to_string(value));
  };
  const auto code = find(sections, count, 64, 8, 8, 6);
  const auto sym = find(sections, count, 64, 4, 4, 2);
  const auto dynsym = find(sections, count, 64, 4, 4, 11);
  const auto marker = find(get(dynsym + 24, 8), get(dynsym + 32, 8) / 24, 24, 6, 2, 0xfff1);
  const auto program = [&](unsigned type) { return find(get(32, 8), get(56, 2), 56, 0, 4, type); };
  const auto frame = program(0x6474e550), dynamic = program(2), load = program(1);
  const auto run = [&](const string& name, std::initializer_list<Edit> edits, const string& reason = "") {
    auto image = data;
    for (const auto& edit : edits)
      for (unsigned i = 0; i < edit.width; ++i)
        image.at(edit.offset + i) = static_cast<char>(edit.value >> (8 * i));
    std::ofstream("edited.so", std::ios::binary) << image;
    const auto result = cli_fixture::RunSeparate({argv[1], "d", "edited.so", "-o", name, "--json"});
    const auto report = result.output + result.error;
    if (!reason.empty()) {
      Require(result.status == 1 && report.find(reason) != string::npos, report);
      return Json{};
    }
    Require(result.status == 0 || result.status == 3, report);
    return Json(Json::parse(Read(name + "/manifest.json")).at("entries"));
  };
  const auto baseline = run("baseline", {});
  Require(baseline.size() == 2, baseline.dump());
  for (const auto& row : baseline) Require(row.contains("source"), row.dump());
  const auto check = [&](const string& error, Edit edit) {
    const auto rows = run(error, {edit});
    Require(rows.size() == 2, rows.dump());
    const auto& framed = rows.at(0);
    const auto& bare = rows.at(1);
    Require(!framed.contains("source") && framed.at("refused") == error &&
            framed.at("conditional_reading").at("linkage") == "unverified", framed.dump());
    Require(!bare.contains("source") && bare.at("refused") == "unverified_function_range" &&
            !bare.contains("conditional_reading"), bare.dump());
    for (auto pos : {frame, dynamic}) run(error + std::to_string(pos), {edit, {pos, 0, 4}}, error);
    run(error + "load", {edit, {load + 48, 3, 8}}, "load_alignment");
  };
  check("section_zero", {sections + 4, 1, 4});
  run("extended", {{sections + 4, 1, 4}, {56, 0xffff, 2}}, "section_zero");
  check("section_range", {code + 16, UINT64_MAX - 3, 8});
  check("section_alignment", {code + 16, UINT64_MAX - 2, 8});
  check("symbol_section", {marker + 6, count, 2});
  check("symbol_table", {sym + 56, 7, 8});
  check("section_name_table", {62, (sym - sections) / 64, 2});
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

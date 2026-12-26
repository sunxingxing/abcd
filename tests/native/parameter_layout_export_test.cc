// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace {
using Json = nlohmann::json;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;

struct Example {
  const char* name;
  const char* body;
};

constexpr Example examples[] = {
    // Discover the two callees from the outermost caller before exporting them.
    {"outer", "add x0,x0,#16\nb middle"},
    {"middle", "add x0,x0,#8\nb inner"},
    {"inner", "ldr w1,[x0]\nldr x0,[x0,#8]\nret"},
    {"offset_argument", "add x3,x0,#8\nb single_read"},
    {"negative_argument", "sub x3,x1,#8\nb single_read"},
    {"single_read", "ldr w0,[x3,#12]\nret"},
    {"single_write", "strh w1,[x2,#6]\nret"},
    // Visit X4 first. Layout order follows the base, independent of instruction order.
    {"two_bases", "ldr w5,[x4,#4]\nldr w6,[x4]\nstr w1,[x3,#8]\n"
                  "ldr x0,[x3]\nldr w1,[x3,#8]\nret"},
    // The inner record ends exactly at byte 16. A stride of 8 cannot contain it.
    {"scaled", "sub x0,x0,w2,sxtw #4\nb inner"},
    {"crosses_element", "add x0,x0,x2,lsl #3\nb inner"},
    {"two_indices", "add x0,x0,x3,lsl #4\nb scaled"},
    {"unknown_base", "cbz x2,1f\nmov x0,x1\n1: b inner"},
    {"conflict", "ldr w1,[x0]\nldr x0,[x0]\nret"},
    {"arithmetic", "add x0,x0,x1\nret"},
};

void Assemble() {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("layouts.S");
  out << ".text\n";
  for (const auto& [name, body] : examples)
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << body << "\n.size " << name << ",.-" << name << '\n';
  out.close();
  RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
              "-c", "layouts.S", "-o", "layouts.o"});
  RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "outer",
              "-o", "sample", "layouts.o"});
}

Json Member(std::int64_t displacement, unsigned bits, bool read, bool write) {
  return {{"displacement", displacement}, {"bits", bits}, {"read", read}, {"write", write}};
}

Json Layout(unsigned base, std::int64_t displacement, bool through_call, const Json& members) {
  return {{"base_register", base}, {"displacement", displacement},
          {"through_call", through_call}, {"members", members}};
}

void CheckExport(const string& cli) {
  const auto report = Json::parse(RunChecked({cli, "d", "--json", "sample", "-o", "out",
                                              "--require-complete"}));
  auto entries = Json::parse(cli_fixture::Read("out/manifest.json")).at("entries");
  Require(report.at("written") == std::size(examples) && entries.size() == std::size(examples),
          report.dump());
  std::map<string, Json> rows;
  for (auto& row : entries) {
    const auto name = row.at("symbol").get<string>();
    Require(row.contains("source") && rows.emplace(name, std::move(row)).second, name);
  }

  auto check = [&](const char* name, const Json& expected) {
    const auto& row = rows.at(name);
    Require(row.contains("parameter_layouts") && row.at("parameter_layouts") == expected, row.dump());
  };
  const auto fields = Json::array({Member(0, 32, true, false), Member(8, 64, true, false)});
  check("inner", Json::array({Layout(0, 0, false, fields)}));
  check("middle", Json::array({Layout(0, 8, true, fields)}));
  check("outer", Json::array({Layout(0, 24, true, fields)}));
  Require(rows.at("inner").at("address_fields").size() == 2, rows.at("inner").dump());

  // A member's own offset stays relative to the anchor, including after a base rename.
  const auto word = Json::array({Member(12, 32, true, false)});
  check("single_read", Json::array({Layout(3, 0, false, word)}));
  check("offset_argument", Json::array({Layout(0, 8, true, word)}));
  check("negative_argument", Json::array({Layout(1, -8, true, word)}));
  const auto half = Json::array({Member(6, 16, false, true)});
  check("single_write", Json::array({Layout(2, 0, false, half)}));
  const auto mixed = Json::array({Member(0, 64, true, false), Member(8, 32, true, true)});
  const auto words = Json::array({Member(0, 32, true, false), Member(4, 32, true, false)});
  check("two_bases", Json::array({Layout(3, 0, false, mixed), Layout(4, 0, false, words)}));

  auto scaled = Layout(0, 0, true, fields);
  scaled.update({{"index_register", 2}, {"index_bits", 32}, {"sign_extend", true},
                 {"subtract", true}, {"stride_bytes", 16}});
  check("scaled", Json::array({scaled}));
  for (const auto* name : {"middle", "outer", "offset_argument", "negative_argument", "scaled"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("address_inputs") && !row.contains("address_fields") &&
                !row.contains("indexed_accesses"), row.dump());
  }
  for (const auto* name : {"arithmetic", "unknown_base", "conflict", "two_indices", "crosses_element"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("parameter_layouts"), row.dump());
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: parameter_layout_export_test abcd");
  for (const auto* tool : {"ccache", "clang", "aarch64-linux-gnu-ld"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto cli = std::filesystem::absolute(argv[1]).string();
  cli_fixture::Workspace workspace;
  Assemble();
  CheckExport(cli);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

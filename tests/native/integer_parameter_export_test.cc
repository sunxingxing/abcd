// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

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
    // Both call orders must report the same forwarded uses and no local ones.
    {"tail_before", "b signed_divide"},
    {"signed_divide", "sdiv x0,x7,x1\nret"},
    {"tail_after", "b signed_divide"},
    {"ordinary", "str x30,[sp,#-16]!\nbl signed_divide\nldr x30,[sp],#16\nret"},
    {"unsigned_divide", "udiv w0,w2,w0\nret"},
    {"both", "sdiv x0,x2,x1\nudiv x0,x0,x2\nret"},
    // Observe X1 before W1, but emit the narrower use first.
    {"widths", "udiv x0,x2,x1\nsdiv w0,w0,w1\nret"},
    {"wide_product", "smaddl x0,w2,w1,x3\nret"},
    {"high_product", "umulh x0,x4,x1\nret"},
    {"corrected_high", "umulh x0,x4,x1\nlsr x5,x4,#63\nmsub x0,x5,x1,x0\n"
                       "lsr x5,x1,#63\nmsub x0,x5,x4,x0\nret"},
    {"tail_corrected", "b corrected_high"},
    {"tail_again", "b tail_corrected"},
    {"changed_result", "str x30,[sp,#-16]!\nbl corrected_high\nadd x0,x0,#1\nldr x30,[sp],#16\nret"},
    {"relay_changed", "b changed_result"},
    {"incomplete_high", "umulh x0,x4,x1\nlsr x5,x4,#63\nmsub x0,x5,x1,x0\nret"},
    {"supervisor", "umulh x0,x4,x1\nsvc #0\nret"},
    {"copy_word", "mov w0,w2\nsdiv w0,w0,w1\nret"},
    {"copy_truncated", "mov w0,w2\nsdiv x0,x0,x1\nret"},
    // FEAT_CMPBR, W1 against W2, target PC+12. Keep the assembler at Armv8-A.
    {"signed_byte", ".inst 0x74028061\nmov x0,#3\nret\nmov x0,#7\nret"},    // CBBGT
    {"unsigned_half", ".inst 0x7442c061\nmov x0,#3\nret\nmov x0,#7\nret"},  // CBHHI
    {"equal_byte", ".inst 0x74c28061\nmov x0,#3\nret\nmov x0,#7\nret"},    // CBBEQ
    // Scope ends after the reload, while the copied register remains live.
    {"byte_reload", "sub sp,sp,#16\nstrb w3,[sp]\nldrsb w1,[sp]\nadd sp,sp,#16\n"
                    ".inst 0x74028061\nmov x0,#3\nret\nmov x0,#7\nret"},
    {"half_reload", "sub sp,sp,#16\nstrh w3,[sp]\nldrh w1,[sp]\nadd sp,sp,#16\n"
                    ".inst 0x7442c061\nmov x0,#3\nret\nmov x0,#7\nret"},
    {"extended_byte", "sub sp,sp,#16\nstrb w3,[sp]\nldrsb w1,[sp]\nadd sp,sp,#16\n"
                      ".inst 0x7442c061\nmov x0,#3\nret\nmov x0,#7\nret"},
    {"neutral", "add x0,x1,x2\nret"},
    {"extend_half", "sxth x0,w3\nret"},
    {"shifted_right", "add x0,x1,x3,asr #7\nret"},
    {"shift_signed", "asr w0,w3,#17\nret"},
    {"forward_half", "mov w3,w1\nb extend_half"},
    {"truncate_half", "sxth x0,w3\nand x0,x0,#65535\nret"},
    {"address_index", "ldrsb x0,[x3,w2,sxtw]\nret"},
    {"extended_output", "add x1,x0,w1,sxtw\neor w0,w1,w0\nret"},
    {"wide_return", "add w1,w0,#1\neor x0,x1,x0\nret"},
    {"word_return", "add w1,w0,#3\neor w0,w1,w0\nret"},
    {"aliased_output", "add x1,x0,x1\neor w0,w1,w0\nret"},
    {"reused_result", "add x1,x0,x1\neor w0,w1,w0\nsub x1,x1,x0\nret"},
    {"early_result", "add x1,x1,#1\neor x0,x1,x0\nsub x1,x1,#2\nret"},
};

void Assemble() {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("parameters.S");
  out << ".text\n";
  for (const auto& [name, body] : examples)
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << body << "\n.size " << name << ",.-" << name << '\n';
  out.close();
  RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
              "-c", "parameters.S", "-o", "parameters.o"});
  RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "tail_before",
              "-o", "sample", "parameters.o"});
}

Json Use(unsigned slot, unsigned bits, bool signed_use, bool unsigned_use) {
  return {{"register", slot}, {"bits", bits}, {"signed", signed_use}, {"unsigned", unsigned_use}};
}

void CheckExport(const string& cli) {
  const auto report = Json::parse(RunChecked({cli, "d", "--json", "sample", "-o", "out",
                                              "--require-complete", "--target-profile", "arm64+cmpbr"}));
  auto entries = Json::parse(cli_fixture::Read("out/manifest.json")).at("entries");
  Require(report.at("written") == std::size(examples) && entries.size() == std::size(examples),
          report.dump());
  std::map<string, Json> rows;
  std::map<string, std::size_t> indices;
  for (auto& row : entries) {
    const auto name = row.at("symbol").get<string>();
    indices.emplace(name, rows.size());
    Require(row.contains("source") && rows.emplace(name, std::move(row)).second, name);
  }
  auto check = [&](const char* name, const Json& expected) {
    const auto& row = rows.at(name);
    Require(row.contains("integer_parameter_uses") && row.at("integer_parameter_uses") == expected,
            row.dump());
  };
  check("signed_divide", Json::array({Use(1, 64, true, false), Use(7, 64, true, false)}));
  check("extend_half", Json::array({Use(3, 16, true, false)}));
  check("shifted_right", Json::array({Use(3, 64, true, false)}));
  check("shift_signed", Json::array({Use(3, 32, true, false)}));
  check("extended_output", Json::array({Use(1, 32, true, false)}));
  auto computation = [&](const string& name, const string& type, const string& parameters,
                         const string& arguments, const string& body) {
    const auto& row = rows.at(name);
    const auto source = cli_fixture::Read(std::filesystem::path("out") / row.at("source").get<string>());
    const auto helper = "compute_" + std::to_string(indices.at(name));
    Require(!row.contains("scalar_projection") &&
            source.find(type + " " + helper + "(" + parameters + ", u64& output1) {\n" +
                        body + "\n}") != string::npos &&
            source.find("s.x0 = " + helper + "(" + arguments + ", s.x1);") != string::npos, source);
  };
  computation("extended_output", "u32", "u64 input0, u32 input1", "s.x0, u32(s.x1)",
              "  const u64 value1 = input0 + u64(int(input1));\n  output1 = value1;\n"
              "  return u32(value1) ^ u32(input0);");
  computation("wide_return", "u64", "u64 input0", "s.x0",
              "  const u32 value1 = u32(input0) + 1u;\n  output1 = value1;\n"
              "  return u64(value1) ^ input0;");
  computation("word_return", "u32", "u32 input0", "u32(s.x0)",
              "  const u32 value1 = input0 + 3u;\n  output1 = value1;\n  return value1 ^ input0;");
  computation("aliased_output", "u32", "u64 input0, u64 input1", "s.x0, s.x1",
              "  const u64 value1 = input0 + input1;\n  output1 = value1;\n"
              "  return u32(value1) ^ u32(input0);");
  computation("reused_result", "u32", "u64 input0, u64 input1", "s.x0, s.x1",
              "  const u64 value1 = input0 + input1;\n  const u32 value2 = u32(value1) ^ u32(input0);\n"
              "  const u64 value3 = value1 - u64(value2);\n  output1 = value3;\n  return value2;");
  computation("early_result", "u64", "u64 input0, u64 input1", "s.x0, s.x1",
              "  const u64 value1 = input1 + 1ull;\n  const u64 value3 = value1 - 2ull;\n"
              "  output1 = value3;\n  return value1 ^ input0;");
  check("unsigned_divide", Json::array({Use(0, 32, false, true), Use(2, 32, false, true)}));
  check("both", Json::array({Use(1, 64, true, false), Use(2, 64, true, true)}));
  check("widths", Json::array({Use(1, 32, true, false), Use(1, 64, false, true),
                               Use(2, 64, false, true)}));
  const auto signed_words = Json::array({Use(1, 32, true, false), Use(2, 32, true, false)});
  check("wide_product", signed_words);
  for (const auto* name : {"high_product", "corrected_high", "incomplete_high"})
    check(name, Json::array({Use(1, 64, false, true), Use(4, 64, false, true)}));
  for (const auto& [name, row] : rows) {
    const bool corrected = name == "tail_corrected" || name == "tail_again";
    const bool changed = name == "changed_result" || name == "relay_changed";
    if (corrected || changed) {
      Require(row.at("forwarded_high_product_inputs") ==
              Json::array({Use(1, 64, true, false), Use(4, 64, true, false)}), row.dump());
    } else {
      Require(!row.contains("forwarded_high_product_inputs"), row.dump());
    }
    if (name == "tail_before" || name == "tail_after" || name == "ordinary") {
      Require(row.at("forwarded_integer_uses") == rows.at("signed_divide").at("integer_parameter_uses"),
              row.dump());
    } else if (name == "forward_half") {
      Require(row.at("forwarded_integer_uses") == Json::array({Use(1, 16, true, false)}), row.dump());
    } else if (corrected || changed) {
      Require(!row.contains("integer_parameter_uses") &&
                  row.at("forwarded_integer_uses") == rows.at("corrected_high").at("integer_parameter_uses"),
              row.dump());
    } else {
      Require(!row.contains("forwarded_integer_uses"), row.dump());
    }
    if (name == "high_product" || name == "corrected_high" || corrected) {
      const Json product{{"first", 1}, {"second", 4}, {"bits", 64}, {"signed", name != "high_product"}};
      Require(row.at("high_product_result") == product, row.dump());
    } else {
      Require(!row.contains("high_product_result"), row.dump());
    }
  }
  check("copy_word", signed_words);
  check("copy_truncated", Json::array({Use(1, 64, true, false)}));
  check("signed_byte", Json::array({Use(1, 8, true, false), Use(2, 8, true, false)}));
  check("unsigned_half", Json::array({Use(1, 16, false, true), Use(2, 16, false, true)}));
  check("byte_reload", Json::array({Use(2, 8, true, false), Use(3, 8, true, false)}));
  check("half_reload", Json::array({Use(2, 16, false, true), Use(3, 16, false, true)}));
  check("extended_byte", Json::array({Use(2, 16, false, true), Use(3, 8, true, false)}));
  for (const auto* name : {"tail_before", "tail_after", "ordinary", "equal_byte", "neutral",
                           "address_index", "forward_half", "truncate_half"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("integer_parameter_uses"), row.dump());
  }

  // Evidence never changes the ABI storage contract.
  const Json projection{{"inputs", Json::array({{{"register", 1}, {"bits", 64}},
                                                {{"register", 7}, {"bits", 64}}})},
                        {"result_register", 0}, {"result_bits", 64}};
  for (const auto* name : {"tail_before", "signed_divide", "tail_after"}) {
    const auto& row = rows.at(name);
    Require(row.at("scalar_projection") == projection, row.dump());
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: integer_parameter_export_test abcd");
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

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
    // X0 and W1 reach the first call unchanged. Later sites see new W1 values.
    {"ordinary", "str x30,[sp,#-16]!\nbl mixed\nldr x30,[sp],#16\nret"},
    {"tail_mixed", "b mixed"},
    {"several", "str x30,[sp,#-16]!\nbl mixed\nmov w1,#7\nbl word_result\n"
                "mov w1,#9\nbl mixed\nldr x30,[sp],#16\nret"},
    {"tail_word", "add w0,w0,#1\nb word_result"},
    {"call_loop", "str x30,[sp,#-16]!\nadd x2,x2,#1\nbl feedback\nldr x30,[sp],#16\nret"},
    // The final sum can be committed by the adapter. In word_result the link
    // reload can still fault after W0 changes, so the body must publish it.
    {"mixed", "sub sp,sp,#16\nstr w1,[sp,#8]\nldr w8,[sp,#8]\n"
              "add x0,x8,x0\nadd sp,sp,#16\nret"},
    {"word_result", "str x30,[sp,#-16]!\nadd w0,w0,w1\nldr x30,[sp],#16\nret"},
    {"feedback", "ands x8,x1,#7\nb.eq 2f\n1: add x0,x0,x2\nadd x2,x2,#5\n"
                 "subs x8,x8,#1\nb.ne 1b\n2: ret"},
    {"call_scalar", "str x30,[sp,#-16]!\nbl scalar_leaf\nldr x30,[sp],#16\nret"},
    {"scalar_leaf", "add x0,x0,x1\nret"},
    {"tail_read", "b read_leaf"},
    {"read_leaf", "ldr w0,[x0]\nret"},
};

void Assemble() {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("calls.S");
  out << ".text\n";
  for (const auto& [name, body] : examples)
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << body << "\n.size " << name << ",.-" << name << '\n';
  out.close();
  RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
              "-c", "calls.S", "-o", "calls.o"});
  RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "ordinary",
              "-o", "sample", "calls.o"});
}

Json Input(unsigned slot, unsigned bits, bool reference = false) {
  return {{"register", slot}, {"bits", bits}, {"aliases_state_slot", reference}};
}

void CheckExport(const string& cli) {
  const auto report = Json::parse(RunChecked({cli, "d", "--json", "sample", "-o", "out",
                                              "--require-complete"}));
  const auto entries = Json::parse(cli_fixture::Read("out/manifest.json")).at("entries");
  Require(report.at("written") == std::size(examples) && entries.size() == std::size(examples),
          report.dump());
  std::map<string, std::size_t> indices;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto& row = entries.at(i);
    Require(row.contains("source") && row.at("id") == "function_" + std::to_string(i) &&
                indices.emplace(row.at("symbol").get<string>(), i).second, row.dump());
  }
  auto entry = [&](const char* name) -> const Json& { return entries.at(indices.at(name)); };
  auto target = [&](const char* name, const Json& inputs, unsigned bits, bool commits) {
    const auto& row = entry(name);
    Json signature{{"inputs", inputs}, {"result_register", 0}, {"result_bits", bits},
                   {"adapter_commits_result", commits}};
    auto expected = signature;
    expected.update({{"requires_register_state", true}, {"preserves_effects", true},
                     {"result_on_normal_return", true}});
    Require(!row.contains("scalar_projection") && row.at("stateful_interface") == expected,
            row.dump());
    signature["target"] = indices.at(name);
    return signature;
  };
  const auto mixed = target("mixed", Json::array({Input(0, 64), Input(1, 32)}), 64, true);
  const auto word = target("word_result", Json::array({Input(0, 32), Input(1, 32)}), 32, false);
  const auto loop = target("feedback", Json::array({Input(0, 64, true), Input(1, 64),
                                                    Input(2, 64, true)}), 64, false);
  auto site = [](Json signature, unsigned offset, bool tail = false) {
    signature["offset"] = offset;
    signature["tail"] = tail;
    return signature;
  };
  auto check = [&](const char* name, const Json& calls) {
    const auto& row = entry(name);
    Require(row.contains("stateful_calls") && row.at("stateful_calls") == calls, row.dump());
    const auto text = cli_fixture::Read(std::filesystem::path("out") / row.at("source").get<string>());
    std::size_t cursor = 0;
    for (const auto& call : calls) {
      const auto prefix = "effect_" + std::to_string(call.at("target").get<std::size_t>()) + "(s, ";
      const auto start = text.find(prefix, cursor);
      Require(start != string::npos, text);
      cursor = text.find(';', start);
      Require(cursor != string::npos, text);
      if (call.at("target") == indices.at("feedback")) {
        const auto args = text.substr(start + prefix.size(), cursor - start - prefix.size());
        // X0 is forwarded by reference. X2 has already been redefined and
        // must bind to its live slot rather than the entry snapshot.
        Require(args == "inout0, input1, s.x2)" &&
                    text.find("s.x2 = input2 + 1ull;") < start &&
                    text.find("(s, s.x0, s.x1, s.x2);") != string::npos, text);
      }
    }
  };
  check("ordinary", Json::array({site(mixed, 4)}));
  check("tail_mixed", Json::array({site(mixed, 0, true)}));
  check("several", Json::array({site(mixed, 4), site(word, 12), site(mixed, 20)}));
  check("tail_word", Json::array({site(word, 4, true)}));
  check("call_loop", Json::array({site(loop, 8)}));
  target("call_loop", Json::array({Input(0, 64, true), Input(1, 64), Input(2, 64)}), 64, false);

  // Neither the adapter's own effect invocation nor scalar/reader calls are sites.
  for (const char* name : {"mixed", "word_result", "feedback", "call_scalar", "scalar_leaf",
                           "tail_read", "read_leaf"}) {
    const auto& row = entry(name);
    Require(!row.contains("stateful_calls"), row.dump());
  }
  const auto& scalar = entry("scalar_leaf").at("scalar_projection");
  Require(scalar.at("inputs") == Json::array({{{"register", 0}, {"bits", 64}},
                                              {{"register", 1}, {"bits", 64}}}), scalar.dump());
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: stateful_call_export_test abcd");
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

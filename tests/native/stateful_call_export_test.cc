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
    {"call_element", "str x30,[sp,#-16]!\nbl tail_element\nldr x30,[sp],#16\nret"},
    {"two_terms", "add x0,x0,x2,lsl #5\nb tail_element"},
    {"tail_element", "add x3,x0,w1,sxtw #3\nb field_reader"},
    {"field_reader", "ldr w0,[x3,#4]\nret"},
    // The word reader is one normal exit, the local X0 result is another.
    {"mixed_exits", "cbz x2,1f\nadd x3,x0,w1,uxtw #3\nb field_reader\n1: add x0,x0,#1\nret"},
    {"tail_read", "b read_leaf"},
    {"read_leaf", "ldr w0,[x0]\nret"},
    {"call_narrow", "str x30,[sp,#-16]!\nbl tail_narrow\nldr x30,[sp],#16\nret"},
    {"tail_narrow", "add x3,x0,w1,sxtw #3\nb read_half"},
    {"element_access", "cbz x5,1f\nadd x3,x1,w2,uxtw #3\nb read_half\n"
                       "1: add x3,x1,w4,sxtw #3\nb write_half"},
    {"read_half", "ldrsh x0,[x3,#4]\nret"},
    {"write_half", "strh w0,[x3,#4]\nret"},
    {"byte_views", "ldrsb w8,[x3]\nldrsb x9,[x3]\nldrb w0,[x3]\n"
                   "add x0,x0,x8\nadd x0,x0,x9\nret"},
    {"byte_update", "ldrb w0,[x3]\nadd w0,w0,#1\nstrb w0,[x3]\nret"},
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

  // Only the outer BL and the second scaled tail invoke an effect body.
  // Both tail helpers forward the result. The outer BL must commit before reloading LR.
  const auto inputs = Json::array({Input(0, 64), Input(1, 32)});
  const auto element = target("tail_element", inputs, 32, true);
  target("call_element", inputs, 32, false);
  check("call_element", Json::array({site(element, 4)}));
  const auto three = Json::array({Input(0, 64), Input(1, 32), Input(2, 64)});
  target("mixed_exits", three, 64, false);
  target("two_terms", three, 32, true);
  check("two_terms", Json::array({site(element, 4, true)}));

  auto body = [&](const char* name) {
    return cli_fixture::Read(std::filesystem::path("out") / entry(name).at("source").get<string>());
  };
  auto effect = [&](const char* name) {
    return "effect_" + std::to_string(indices.at(name)) + "(s, ";
  };
  const auto reader = "read_" + std::to_string(indices.at("field_reader")) + "(s, ";
  const auto inner = body("tail_element");
  const auto chained = body("two_terms");
  Require(inner.find("return " + reader) != string::npos &&
              inner.find("s.x0 = " + effect("tail_element")) != string::npos, inner);
  Require(chained.find("return " + effect("tail_element")) != string::npos &&
              chained.find("s.x0 = " + effect("two_terms")) != string::npos, chained);
  const auto ordinary = body("call_element");
  const auto invoke = ordinary.find("const u32 result = " + effect("tail_element"));
  const auto commit = ordinary.find("s.x0 = result;");
  const auto restore = ordinary.find("s.load_le<64>");
  Require(ordinary.find("s.x30 = ") < invoke && invoke < commit && commit < restore &&
              restore < ordinary.find("return result;") && ordinary.find("return result;") != string::npos &&
              ordinary.rfind("s.x0 = ") == commit && ordinary.find("s.x0 = ") == commit, ordinary);
  // A callee that already commits its own result must not cause a second commit.
  const auto word_tail = body("tail_word");
  Require(entry("tail_word").at("stateful_interface").at("adapter_commits_result") == false &&
              word_tail.find("s.x0 = " + effect("tail_word")) == string::npos &&
              word_tail.find("return " + effect("word_result")) != string::npos, word_tail);

  const Json term{{"index_register", 1}, {"index_bits", 32}, {"sign_extend", true},
                  {"subtract", false}, {"stride_bytes", 8}};
  Json layout{{"base_register", 0}, {"displacement", 0}, {"through_call", true},
              {"members", Json::array({{{"displacement", 4}, {"bits", 32},
                                       {"read", true}, {"write", false}}})}};
  layout.update(term);
  for (bool outer : {false, true}) {
    const auto& row = entry(outer ? "call_element" : "tail_element");
    const auto callee = indices.at(outer ? "tail_element" : "field_reader");
    Json argument{{"offset", 4}, {"argument_register", outer ? 0 : 3},
                  {"base_register", 0}, {"displacement", 0}, {"callee_read", true},
                  {"callee_write", false}, {"callee_indexed", outer}};
    if (!outer) argument.update(term);
    const Json step{{"argument_index", 0}, {"target", callee}};
    Require(row.at("address_arguments") == Json::array({argument}) &&
                row.at("address_steps") == Json::array({step}) &&
                row.at("parameter_layouts") == Json::array({layout}) &&
                !row.contains("address_inputs") && !row.contains("indexed_accesses") &&
                row.contains("forwarded_address_inputs") == outer, row.dump());
  }
  const Json forwarded{{"register", 0}, {"read", true}, {"write", false}, {"indexed", true}};
  Require(entry("call_element").at("forwarded_address_inputs") == Json::array({forwarded}),
          entry("call_element").dump());

  // The index extension and the transferred data's extension are independent.
  const Json half{{"displacement", 4}, {"bits", 16}, {"read", true}, {"write", false},
                  {"uses", {{"sign_to_64", true}}}};
  auto narrow = layout;
  narrow["members"] = Json::array({half});
  for (const auto* name : {"call_narrow", "tail_narrow"})
    Require(entry(name).at("parameter_layouts") == Json::array({narrow}), entry(name).dump());

  // An alternative store contributes a direction, not a read-modify-write.
  auto both = half;
  both["write"] = true;
  const auto& array = entry("element_access");
  const Json element_layout{{"base_register", 1}, {"stride_bytes", 8},
                            {"members", Json::array({both})}};
  Require(array.at("element_layouts") == Json::array({element_layout}) &&
              !array.contains("parameter_layouts") && !array.contains("address_steps"), array.dump());

  auto single = [&](const char* name, const Json& member) {
    const Json shape{{"base_register", 3}, {"displacement", 0}, {"through_call", false},
                     {"members", Json::array({member})}};
    Require(entry(name).at("parameter_layouts") == Json::array({shape}), entry(name).dump());
  };
  single("read_half", half);
  single("write_half", {{"displacement", 4}, {"bits", 16}, {"read", false}, {"write", true}});
  single("byte_views", {{"displacement", 0}, {"bits", 8}, {"read", true}, {"write", false},
                        {"uses", {{"sign_to_32", true}, {"sign_to_64", true}, {"zero_to_32", true}}}});
  single("byte_update", {{"displacement", 0}, {"bits", 8}, {"read", true}, {"write", true},
                         {"uses", {{"zero_to_32", true}, {"update", true}}}});
  for (const auto* name : {"call_narrow", "tail_narrow", "element_access", "read_half",
                           "write_half", "byte_views", "byte_update"}) {
    const auto& row = entry(name);
    Require(!row.contains("address_fields") && !row.contains("field_extensions") &&
                !row.contains("field_updates"), row.dump());
  }

  // A second independent index invalidates the composed layout, but not
  // the actual call or the address expression proved at its own site.
  const auto& twice = entry("two_terms");
  const Json translated{{"offset", 4}, {"argument_register", 0}, {"base_register", 0},
                        {"displacement", 0}, {"index_register", 2}, {"index_bits", 64},
                        {"sign_extend", false}, {"subtract", false}, {"stride_bytes", 32},
                        {"callee_read", true}, {"callee_write", false}, {"callee_indexed", true}};
  Require(twice.at("address_arguments") == Json::array({translated}) &&
              !twice.contains("address_steps") && !twice.contains("parameter_layouts") &&
              !twice.contains("forwarded_address_inputs"), twice.dump());
  for (const auto* name : {"tail_read", "read_leaf", "field_reader"})
    Require(!entry(name).contains("stateful_interface"), entry(name).dump());

  // Neither the adapter's own effect invocation nor scalar/reader calls are sites.
  for (const char* name : {"mixed", "word_result", "feedback", "call_scalar", "scalar_leaf",
                           "tail_read", "read_leaf", "tail_element", "field_reader", "mixed_exits"}) {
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

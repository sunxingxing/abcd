// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using std::string;

using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunTo;

constexpr auto start = R"(
.text
.global _start
_start:
  b setup
finished:
  mov x9,sp
  cmp x9,x21
  b.ne fail
  adr x9,finished
  cmp x30,x9
  b.ne fail
.ifdef added_base
  // The leaf added the guest pointer. Express it relative to the host memory window.
  adr x10,results
  add x10,x10,#48
  sub x0,x0,x10
.endif
.ifdef forwarded_index
  mov w9,#-2
.ifdef wide_index
  movk x9,#1,lsl #32
.endif
  cmp x4,x9
  b.ne fail
.endif
.ifdef stack_store
  sub x9,x21,#16
  cmp x3,x9
  b.ne fail
.endif
.ifdef address_case
  add x9,x21,#16
  cmp x3,x9
  b.ne fail
.ifdef copied_address
  cmp x2,x9
  b.ne fail
  // Compare the verified guest pointer as an offset into the host memory window.
  adr x10,results
  add x10,x10,#48
  sub x2,x2,x10
.endif
.endif
  adr x9,results
  stp x0,x1,[x9]
  stp x2,x19,[x9,#16]
  stp x29,x30,[x9,#32]
  mov x0,#1
  mov x1,x9
  mov x2,#176
  mov x8,#64
  svc #0
  mov x0,#0
  b exit
fail:
  mov x0,#1
exit:
  mov x8,#93
  svc #0
setup:
  adr x21,stack_top
.ifdef address_case
  sub x21,x21,#32
  add x3,x21,#16
  mov x9,#first_word
  mov x10,#-3
  stp x9,x10,[x3]
.endif
  mov sp,x21
  mov x0,#entry_x0
.ifdef loop_count
  mov x1,#loop_count
.else
  mov x1,#1
.endif
.ifdef forwarded_index
  mov w4,#-2
.ifdef wide_index
  movk x4,#1,lsl #32
.endif
  mov x9,#-4
  stur x9,[x3,#forwarded_index]
.endif
.ifdef unsigned_index
  movk x1,#1,lsl #32
.endif
.ifdef signed_index
  mov w1,#-1
  mov x9,#-4
  stur x9,[x3,#-8]
.endif
.ifdef copied_address
  mov x2,x3
  add x3,x3,#8
.else
  mov x2,#0
.endif
.ifdef store_case
  mov x1,#0x2211
  movk x1,#0x4433,lsl #16
  movk x1,#0x6655,lsl #32
  movk x1,#0x8877,lsl #48
  mov x2,#1
.ifdef word_index
  movk x2,#1,lsl #32
.endif
.ifdef negative_index
  mov w2,#-1
.endif
.endif
.ifdef state_inputs
.ifdef entry_x2
  mov x2,#entry_x2
.endif
  mov x8,#-2
.endif
  mov x19,#19
  mov x29,#29
  adr x30,finished
  b outer
.bss
.balign 16
results:
  .skip 176
stack_top:
)";

string Function(const string& name, const string& body) {
  return ".text\n.global " + name + "\n.type " + name + ", %function\n" + name +
         ":\n" + body + "\n.size " + name + ", .-" + name + "\n";
}

nlohmann::json ExportGuest(const char* cli) {
  RunTo({"ccache", "aarch64-linux-gnu-gcc", "-c", "guest.S", "-o", "guest.o"});
  RunTo({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-o", "guest", "guest.o"});
  RunTo({"qemu-aarch64", "guest"}, "expected");
  RunTo({cli, "d", "--json", "guest", "-o", "out", "--require-complete"}, "report");
  const auto entries = nlohmann::json::parse(Read("out/manifest.json")).at("entries");
  Require(nlohmann::json::parse(Read("report")).at("written") == entries.size(), "incomplete export");
  return entries;
}

string CompareHost(std::ofstream& host, const char* compiler, const string& source) {
  host << R"(
  u64 regs[]{s.x0,s.x1,s.x2,s.x19,s.x29,s.x30};
  std::fwrite(regs, sizeof(regs), 1, stdout);
  std::fwrite(s.memory.data(), 1, s.memory.size(), stdout);
}
)";
  host.close();
  RunTo({"ccache", compiler, "-std=c++20", "-O2", "-I", ABCD_RUNTIME_INCLUDE,
         "-c", "host.cc", "-o", "host.o"});
  RunTo({compiler, "host.o", "-o", "host"});
  RunTo({"./host"}, "actual");
  const auto bytes = Read("actual");
  Require(bytes.size() == 176 && bytes == Read("expected"), "state mismatch\n" + source);
  return bytes;
}

enum class Kind {
  Narrow, Multiple, NarrowSum, Shifted, Cancelled, Join, NarrowPhi, WidePhi, EntryZero,
  MutableZero, NarrowWrapper, WideWrapper, NarrowMultiWrapper, WideMultiWrapper, Expression,
  NarrowExpression, Private, ByteProduct, HalfProduct, SignedByte, WordCount, Address, IndexedAddress,
  CopiedAddress, SignedAddress, UnsignedIndex, SignedIndex, ObservableRead
};
struct Case {
  Kind kind;
  string caller, worker;
  std::uint64_t x0, x1;
  std::uint64_t x2 = 0;
  string expected_return = {};
  int entry_x0 = 41;
  std::uint64_t leaf_mask = 1;
  bool leaf_reads_x1 = false;
  string expected_phi = {};
  unsigned load_bits = 64;
  bool computed_index = false;
};

void Compare(const Case& test, bool reverse, const char* cli, const char* compiler,
             const string& state) {
  const bool word_index = test.kind == Kind::UnsignedIndex || test.kind == Kind::SignedIndex;
  const bool indexed = test.kind == Kind::IndexedAddress || word_index;
  const bool copied = test.kind == Kind::CopiedAddress;
  const bool ordinary = test.caller.find("bl worker") != string::npos;
  const bool signed_byte = test.kind == Kind::SignedAddress;
  const bool observable_read = test.kind == Kind::ObservableRead;
  const bool address = test.kind == Kind::Address || observable_read || indexed || copied || signed_byte;
  const auto caller = Function("outer", address ? test.caller :
      "str x30,[sp,#-16]!\nldr x30,[sp],#16\n" + test.caller + "\nb worker");
  const bool multi = test.kind == Kind::NarrowMultiWrapper || test.kind == Kind::WideMultiWrapper;
  const bool wrapper = multi || test.kind == Kind::NarrowWrapper || test.kind == Kind::WideWrapper;
  const auto worker = Function("worker", test.worker + (wrapper ? "\nb leaf" : "\nret"));
  auto leaf_body = "and x0,x0,#" + std::to_string(test.leaf_mask);
  if (multi) leaf_body += test.leaf_reads_x1 ? "\nadd x1,x0,x1" : "\nadd x1,x0,#1";
  const auto leaf = wrapper ? Function("leaf", leaf_body + "\nret") : string{};
  std::ofstream("guest.S") << ".equ entry_x0, " << test.entry_x0 << '\n'
                           << ".equ first_word, " << (signed_byte ? 254 : -2) << '\n'
                           << (address ? ".equ address_case, 1\n" : "")
                           << (test.kind == Kind::UnsignedIndex ? ".equ unsigned_index, 1\n" : "")
                           << (test.kind == Kind::SignedIndex ? ".equ signed_index, 1\n" : "")
                           << (copied ? ".equ copied_address, 1\n" : "") << start
                           << (reverse ? leaf + worker + caller : caller + worker + leaf);
  const auto entries = ExportGuest(cli);
  const auto count = wrapper ? 3u : 2u;
  Require(entries.size() == count, "incomplete export");
  const auto& outer = entries.at(reverse ? count - 1 : 0);
  const auto worker_index = reverse ? count - 2 : 1;
  const auto& target = entries.at(worker_index);
  Require(outer.at("symbol") == "outer" && target.at("symbol") == "worker",
          "unexpected symbol order");
  const string source = Read(fs::path("out") / outer.at("source").get<string>());
  const string id = std::to_string(worker_index);
  auto check = [&](const string& text) {
    Require(source.find(text) != string::npos, text + "\n" + source);
  };
  auto once = [&](const string& text) {
    check(text);
    Require(source.find(text) == source.rfind(text), source);
  };
  auto before = [&](const string& first, const string& second) {
    check(first);
    check(second);
    Require(source.find(first) < source.find(second), source);
  };
  if (!address) {
    once("s.x0 = ");
    const string link = "s.x30 = ";
    const auto write = source.find(link);
    Require(write == source.rfind(link), source);
    if (write != string::npos)
      Require(source.find_first_of("0123456789", write + link.size()) != write + link.size(), source);
  }
  if (address) {
    const auto inputs = nlohmann::json::array({
        {{"register", 3}, {"read", true}, {"write", false}, {"indexed", indexed}}});
    Require(target.at("address_inputs") == inputs && !target.contains("forwarded_address_inputs"),
            target.dump());
    auto forwarded = inputs;
    if (copied) forwarded.at(0)["register"] = 2;
    Require(outer.at("forwarded_address_inputs") == forwarded && !outer.contains("address_inputs"),
            outer.dump());
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    const bool bare_tail = test.caller == "b worker";
    // Bare forwarding preserves the reader interface. Prepared tails expose
    // the wrapper's inputs. A volatile X1 observation after BL remains opaque.
    const bool stateful = !bare_tail && !observable_read;
    Require(outer.contains("stateful_interface") == stateful, outer.dump());
    Require((source.find("address3") != string::npos) == (bare_tail || (stateful && !copied)),
            source);
    if (copied) Require((source.find("address2") != string::npos) == stateful, source);
    const string adapter = target.at("id").get<string>() + "(s);";
    const string helper = "read_" + id;
    const string type = test.load_bits == 32 ? "u32 " : "u64 ";
    const string destination = ordinary ? "const " + type + "result = " : "return ";
    if (ordinary && stateful) {
      once("s.x0 = ");
      before("s.x30 = ", destination + helper + "(");
      before(destination + helper + "(", "s.x0 = result;");
      before("s.x0 = result;", "s.x30 = s.load_le<64>");
      before("s.x30 = s.load_le<64>", "return result;");
    }
    const string index_type = test.kind == Kind::SignedIndex ? "std::int32_t" :
                              word_index ? "u32" : "u64";
    const string parameter = indexed ? ", const " + index_type + " index1" : "";
    const string argument = word_index ? ", " + index_type + "(s.x1)" : indexed ? ", s.x1" : "";
    const string signature = type + helper + "(RegisterState& s, const u64 address3" +
                             parameter + ") {";
    once(type + helper + "(RegisterState&, u64" + (indexed ? ", " + index_type : "") + ");");
    const string call = "s.x0 = " + helper + "(s, s.x3" + argument + ");";
    Require(body.find(signature) != string::npos && body.find(call) != string::npos, body);
    if (indexed) Require(body.find("address3") != body.rfind("address3"), body);
    Require(source.find(adapter) == string::npos, source);
    if (copied || test.computed_index) {
      const string local = !test.expected_phi.empty() ? "value4" : ordinary ? "value2" : "value1";
      const string publish = copied ? "s.x3 = address2;" : "s.x1 = " + local + ";";
      const string args = copied ? "address2" : (stateful ? "address3, " : "s.x3, ") +
                                                index_type + "(" + local + ")";
      const string invoke = destination + helper + "(s, " + args + ");";
      if (copied) {
        Require(stateful && source.find(local) == string::npos, source);
        once("s.x3 = ");
      } else {
        const string rhs = !test.expected_phi.empty() ? test.expected_phi :
                           test.kind == Kind::SignedIndex ? "input1 + 2ull" : "input1 - 1ull";
        const string definition = "const u64 " + local + " = " + rhs + ";";
        once(definition);
        Require(source.find_first_not_of(" \t\n", source.find(definition) + definition.size()) ==
                    source.find(publish), source);
      }
      once(publish);
      if (!test.expected_phi.empty()) once("s.x1 = ");
      once(invoke);
      before(publish, invoke);
      if (!ordinary) {
        Require(source.find("s.x30 = ") == string::npos, source);
        Require(outer.at("stateful_interface").at("adapter_commits_result") == true, outer.dump());
        once("s.x0 = ");
        before(invoke, "s.x0 = effect_" + std::to_string(reverse ? count - 1 : 0) + "(s, ");
      }
    } else if (bare_tail) {
      const string reader = "read_" + std::to_string(reverse ? count - 1 : 0);
      once(type + reader + "(RegisterState& s, const u64 address3" + parameter + ") {");
      const string forward = "return " + helper + "(s, address3" + (indexed ? ", index1" : "") + ");";
      const string commit = "s.x0 = " + reader + "(s, s.x3" + argument + ");";
      once(forward);
      once(commit);
      once("s.x0 = ");
      before(forward, commit);
      Require(source.find(call) == string::npos, source);
    } else if (observable_read) {
      const string result = "const " + type + "call_result2 = " + helper + "(s, s.x3);";
      once(helper + "(s, s.x3);");
      once("s.x0 = ");
      check(result);
      const auto publish = source.find_first_not_of(" \t\n", source.find(result) + result.size());
      Require(publish == source.find("s.x0 = call_result2;"), source);
      before("s.x0 = call_result2;", test.load_bits == 32 ? "s.x2 = u64(call_result2) + s.x1;" :
                                                            "s.x2 = call_result2 + s.x1;");
    } else {
      const string offset = !indexed ? "" : test.kind == Kind::SignedIndex
                                             ? ", std::int32_t(index1)" : ", index1";
      once(destination + helper + "(s, address3" + offset + ");");
      once("s.x0 = ");
      Require(source.find(call) == string::npos, source);
    }
  } else if (wrapper) {
    const auto leaf_index = reverse ? 0 : 2;
    const auto& last = entries.at(leaf_index);
    Require(last.at("symbol") == "leaf", "unexpected leaf order");
    const bool narrow = test.kind == Kind::NarrowWrapper || test.kind == Kind::NarrowMultiWrapper;
    const string prefix = multi ? "compute_" : "scalar_";
    const string input = test.leaf_reads_x1 ? ", u64 input1" : "";
    const string output = multi ? ", u64& output1" : "";
    const string width = narrow ? "u32" : "u64";
    const string argument = narrow ? "u32(value3)" : "value3";
    const string args = argument + (test.leaf_reads_x1 ? ", value4" : "") + (multi ? ", s.x1" : "");
    const string call = "s.x0 = " + prefix + id + "(" + args + ");";
    before("const u64 value3 = s.x0 | ", call);
    if (test.leaf_reads_x1) before("const u64 value4 = s.x1 | ", call);
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    const string parameters = " input0" + input + output + ") {";
    const string signature = "u64 " + prefix + id + "(" + width + parameters;
    const string helper = prefix + std::to_string(leaf_index);
    const string low = test.leaf_mask <= 0xff ? "std::uint8_t" : "std::uint16_t";
    const auto forward = body.find("return " + helper + "(" + low + "(");
    Require(body.find(signature) != string::npos && forward != string::npos, body);
    if (multi) {
      Require(source.find("s.x1 = ") == string::npos, source);
      const string forwarded = test.leaf_reads_x1 ? ", input1, output1);" : ", output1);";
      Require(body.find(forwarded, forward) < body.find(';', forward), body);
    }
    const auto mask = Read(fs::path("out") / last.at("source").get<string>());
    const string leaf_signature = "u64 " + helper + "(" + low + " low0" + input + output +
                                  ") {\n  const u32 input0 = low0;";
    Require(mask.find(leaf_signature) != string::npos, mask);
    const unsigned bits = test.leaf_mask <= 0xff ? 8 : 16;
    Require(last.at("narrow_parameters") ==
                nlohmann::json::array({{{"register", 0}, {"bits", bits}}}), last.dump());
    Require(!target.contains("narrow_parameters"), target.dump());
  } else if (test.kind == Kind::ByteProduct || test.kind == Kind::HalfProduct) {
    const string low = test.kind == Kind::ByteProduct ? "std::uint8_t" : "std::uint16_t";
    const unsigned bits = test.kind == Kind::ByteProduct ? 8 : 16;
    Require(target.at("narrow_parameters") == nlohmann::json::array({
                {{"register", 0}, {"bits", bits}}, {{"register", 1}, {"bits", bits}}}), target.dump());
    const string call = "s.x0 = scalar_" + id + "(" + low + "(u32(value3)), " +
                        low + "(u32(s.x1)));";
    check(call);
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    const string signature = "u32 scalar_" + id + "(" + low + " low0, " + low + " low1) {\n"
                             "  const u32 input0 = low0;\n  const u32 input1 = low1;";
    Require(body.find(signature) != string::npos &&
                body.find("input0 * input1") != string::npos, body);
  } else if (test.kind == Kind::SignedByte) {
    check("s.x0 = scalar_" + id + "(value3, std::uint8_t(u32(s.x1)));");
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    Require(body.find("u64 scalar_" + id + "(u64 input0, std::uint8_t low1) {\n"
                      "  const u32 input1 = low1;") != string::npos, body);
  } else if (test.kind == Kind::WordCount) {
    before("const u64 value3 = s.x0 + 3ull;",
           "s.x0 = scalar_" + id + "(std::uint8_t(u32(value3)), u32(s.x1));");
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    Require(body.find("u32 scalar_" + id + "(std::uint8_t low0, u32 input1) {\n"
                      "  const u32 input0 = low0;") != string::npos, body);
    Require(body.find(test.expected_return) != string::npos, test.expected_return + "\n" + body);
  } else if (test.kind == Kind::Expression || test.kind == Kind::NarrowExpression) {
    const auto arguments = test.kind == Kind::Expression ? "(value3, s.x1);"
                                                         : "(u32(value3), u32(s.x1));";
    before("const u64 value3 = s.x0 + 3ull;", "s.x0 = scalar_" + id + arguments);
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    Require(body.find(test.expected_return) != string::npos, test.expected_return + "\n" + body);
  } else if (test.kind == Kind::Private) {
    before("const u64 value3 = s.x0 + 3ull;", "s.x0 = compute_" + id + "(value3, s.x1, s.x2);");
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    const string signature = "u64 compute_" + id + "(u64 input0, u64 input1, u64& output2) {";
    Require(body.find(signature) != string::npos, body);
    const auto use = body.find(test.expected_return);
    Require(use != string::npos, test.expected_return + "\n" + body);
    if (!test.expected_phi.empty())
      Require(body.find(test.expected_phi) < use, test.expected_phi + "\n" + body);
    if (test.expected_phi.starts_with("const u64 local2 = "))
      Require(body.find("output2 = local2;") != string::npos, body);
    const auto sum = body.find("const u64 value1 = input0 + input1;");
    Require(test.expected_return.starts_with("value1") ? sum < use : sum == string::npos, body);
  } else if (test.kind == Kind::Narrow) {
    before("const u64 value3 = s.x0 - 43ull;", "s.x0 = scalar_");
    check("s.x0 = scalar_" + id + "(u32(value3));");
  } else if (test.kind == Kind::Multiple) {
    before("const u64 value3 = s.x0 + 3ull;", "const u64 value4 = ");
    before("const u64 value4 = s.x1 + 4ull;", "s.x0 = compute_");
    check("s.x0 = compute_" + id + "(value3, value4, s.x1);");
  } else if (test.kind == Kind::Cancelled) {
    check("s.x0 = compute_" + id + "(value3, s.x2);");
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    Require(body.find("u64 compute_" + id + "(u64 input0, u64& output2) {") != string::npos &&
                body.find("input8") == string::npos, body);
  } else if (test.kind == Kind::Shifted) {
    check("s.x0 = compute_" + id + "(value3, std::uint8_t(u32(s.x1)), s.x2);");
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    Require(body.find("u32 compute_" + id + "(u64 input0, std::uint8_t low1, u64& output2) {\n"
                      "  const u32 input1 = low1;") != string::npos, body);
  } else if (test.kind == Kind::NarrowPhi || test.kind == Kind::WidePhi) {
    const bool narrow = test.kind == Kind::NarrowPhi;
    const string width = narrow ? "u32" : "u64";
    const string argument = narrow ? "u32(value3)" : "value3";
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    const string signature = "u64 compute_" + id + "(" + width +
                             " input0, u64 input1, u64& output2) {";
    Require(body.find(signature) != string::npos, body);
    const string call = "s.x0 = compute_" + id + "(" + argument + ", s.x1, s.x2);";
    before("const u64 value3 = s.x0 | ", call);
  } else if (test.kind == Kind::EntryZero || test.kind == Kind::MutableZero) {
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    check("s.x0 = compute_" + id + "(s.x1, s.x2);");
    Require(body.find("input2") == string::npos, body);
    const string storage = test.kind == Kind::EntryZero ? "const u64 local2 =" : "u64 local2 = 0u;";
    Require(body.find(storage) != string::npos, body);
  } else if (test.kind == Kind::NarrowSum) {
    const auto body = Read(fs::path("out") / target.at("source").get<string>());
    Require(body.find("u32 compute_" + id + "(u32 input0, u32 input1, u64& output2) {") !=
                string::npos,
            body);
    before("const u64 value3 = s.x0 | ", "s.x1 = s.x1 | ");
    once("s.x1 = ");
    before("s.x1 = s.x1 | ", "s.x0 = compute_");
    check("s.x0 = compute_" + id + "(u32(value3), u32(s.x1), s.x2);");
  } else {
    once("const u64 value3 = s.x1 + 2ull;\n  s.x1 = value3;");
    once("s.x1 = ");
    const string condition = test.caller.find("cbnz") == string::npos ? " == 0" : " != 0";
    const string selection = "const u64 value7 = (value3" + condition +
                             ") ? s.x0 - 43ull : u32(s.x0) - 43u;";
    once("value7 = ");
    before("s.x1 = value3;", selection);
    before(selection, "s.x0 = scalar_" + id + "(value7, s.x1);");
  }
  if (test.kind == Kind::Narrow || test.kind == Kind::Multiple)
    Require(source.find("s.x1 = ") == string::npos, source);
  std::ofstream host("host.cc");
  host << state << '\n';
  if (test.expected_return.find("std::rotr(") != string::npos) host << "#include <bit>\n";
  for (const auto& entry : entries)
    host << Read(fs::path("out") / entry.at("source").get<string>()) << '\n';
  host << "int main() { RegisterState s; s.x0=" << test.entry_x0 << "; s.x1=1; s.x30=0x400004;\n";
  if (address) host << R"(
  s.sp = 96;
  s.x3 = 112;
  s.write<64, false>(112, )" << (signed_byte ? "254" : "~1ull") << R"(, false, true);
  s.write<64, false>(120, ~2ull, false, true);
)";
  if (copied) host << "  s.x2 = 112; s.x3 = 120;\n";
  if (test.kind == Kind::UnsignedIndex) host << "  s.x1 = 0x100000001ull;\n";
  if (test.kind == Kind::SignedIndex) host << R"(
  s.x1 = 0xffffffffu;
  s.write<64, false>(104, ~3ull, false, true);
)";
  if (address) {
    // A failed load leaves X0 intact. A BL has already saved and replaced the link.
    const auto link = outer.at("va").get<std::uint64_t>() + (copied || test.computed_index ? 12 : 8);
    host << R"(
  auto probe = [&](auto invoke, bool saved, u64 link, u64 expected_x1) {
    auto failed = s;
    failed.fault = failed.accesses + saved;
    auto memory = s.memory;
    if (saved) {
      for (unsigned i = 0; i < 8; ++i) memory[80 + i] = s.x30 >> (8 * i);
    }
    try {
      invoke(failed);
      return false;
    } catch (int error) {
      return error == 1 && failed.accesses == s.accesses + saved + 1 &&
             !failed.last_stack && failed.last_tag_check && failed.memory == memory &&
             failed.x0 == s.x0 && failed.x1 == expected_x1 && failed.x2 == s.x2 &&
             failed.x3 == 112 && failed.sp == (saved ? 80 : 96) && failed.x30 == link;
    }
  };
)";
    host << "  if (!probe(" << outer.at("id").get<string>() << ", " << ordinary << ", "
         << (ordinary ? link : 0x400004) << "ull, " << test.x1 << "ull)) return 2;\n";
    if (!copied)
      host << "  if (!probe(" << target.at("id").get<string>() << ", false, s.x30, s.x1)) return 3;\n";
  }
  host << outer.at("id").get<string>() << "(s);\n";
  if (address) host << "  if (s.x3 != 112) return 1;\n";
  host << "  if (s.sp != " << (address ? 96 : 128) << ") return 1;\n";
  const auto bytes = CompareHost(host, compiler, source);
  const std::array<std::uint64_t, 6> regs{test.x0, test.x1, test.x2, 19, 29, 0x400004};
  Require(std::memcmp(bytes.data(), regs.data(), sizeof(regs)) == 0, source);
}

// X8 has no ordinary scalar argument slot. The W2 producer must still
// zero-extend before both X-width consumers, and both writes remain visible.
enum class StateLeaf { Linear, WordArm, WideArm, Loop, Bypass, WordUpdate, EntryLoop, Guard };

void CompareStateLocals(StateLeaf test, const char* cli, const char* compiler, const string& state) {
  const bool linear = test == StateLeaf::Linear;
  const bool loop = test == StateLeaf::Loop;
  const bool guard = test == StateLeaf::Guard;
  const bool bypass = test == StateLeaf::Bypass || test == StateLeaf::WordUpdate || guard;
  const bool entry_loop = test == StateLeaf::EntryLoop;
  const bool incoming = bypass || entry_loop;
  const bool zero = test == StateLeaf::WideArm || test == StateLeaf::Bypass;
  const int entry = loop || entry_loop ? 3 : zero ? 0 : 1;
  const std::uint64_t entry_x2 = bypass ? 0x1ffffffffull : entry_loop ? 17 : 0;
  // Both arms produce the same low word. Only the W2 write clears the upper half.
  const string body =
      linear ? "add w2,w0,w8\neor x1,x2,x1\nmul x0,x2,x1\nret" :
      guard ? "cbz x0,1f\ncbnz x2,1f\nadd w2,w8,w1\n1: eor x0,x2,x1\nret" :
      bypass ? "cbz x0,1f\nadd w2,w8,w1\n1: eor x0,x2,x1\nret" :
      entry_loop ? "1: add x2,x2,x8\nsub x0,x0,#1\ncbnz x0,1b\neor x0,x2,x1\nret" :
      loop ? "add x2,x8,x1\n1: add x2,x2,x1\nsub x0,x0,#1\ncbnz x0,1b\neor x0,x2,x1\nret" :
             "cbz x0,1f\nadd w2,w8,w1\nb 2f\n1: add x2,x8,x1\n2: eor x0,x2,x1\nret";
  std::ofstream("guest.S") << ".equ entry_x0, " << entry << "\n.equ state_inputs, 1\n"
                           << (incoming ? ".equ entry_x2, " + std::to_string(entry_x2) + "\n" : "")
                           << start << Function("outer", body);
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 1 && entries.at(0).at("id") == "function_0", entries.dump());
  const auto source = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  Require(source.find("compute_0(") == string::npos, source);
  if (linear) {
    Require(source.find("const u32 value1 = ") != string::npos &&
            source.find("const u64 value2 = ") != string::npos, source);
  } else if (test == StateLeaf::WordArm || test == StateLeaf::WideArm) {
    const auto select = source.find("const u64 value4 = (s.x0 == 0) ? s.x8 + s.x1 : "
                                    "u32(s.x8) + u32(s.x1);\n  s.x2 = value4;");
    const auto use = source.find("value4 ^ s.x1");
    Require(select < use && use != string::npos && source.find("s.x2 = ") == source.rfind("s.x2 = "),
            source);
  } else {
    const string prefix = "s.x2 = ";
    const auto first = source.find(prefix);
    const auto last = source.rfind(prefix);
    Require(first != string::npos, source);
    if (incoming)
      Require(first == last, source);
    else
      Require(first < last && source.find(prefix, first + 1) == last, source);
    const auto begin = first + prefix.size();
    const auto name = source.substr(begin, source.find(';', begin) - begin);
    Require(name.starts_with("value") && name.size() > 5 &&
            name.find_first_not_of("0123456789", 5) == string::npos, source);
    const string declaration = "u64 " + name + (incoming ? " = s.x2;" : " = s.x8 + s.x1;");
    const auto init = source.find(declaration);
    Require(init < first && init == source.rfind(declaration) &&
            source.find(prefix + name + ";", last) == last, source);
    const auto next = source.find(name + " = ", incoming ? init + declaration.size() : first);
    Require(source.find(name + " = ") < first && next < last &&
            source.find(name + " ^ s.x1", last) != string::npos, source);
    if (incoming) {
      auto control = source.find(bypass ? "if (" : "do {");
      if (entry_loop && control == string::npos) control = source.find("for (;;) {");
      Require(init < control && control < next, source);
      if (guard) Require(source.find(name, control) < next, source);
      if (entry_loop) Require(source.find(name + " = " + name + " + s.x8;") == next, source);
    } else {
      const auto body_start = source.find("do {");
      Require(loop && first < body_start && body_start < next &&
                  source.find("u64 " + name + ";") == string::npos, source);
    }
  }
  std::ofstream host("host.cc");
  host << state << '\n' << source << R"(
int main() {
  RegisterState s;
  s.x0 = )" << entry << R"(; s.x1 = 1; s.x2 = )" << entry_x2 << R"(ull;
  s.x8 = ~1ull; s.x30 = 0x400004;
  function_0(s);
  if (s.x8 != ~1ull || s.sp != 128) return 1;
)";
  const auto bytes = CompareHost(host, compiler, source);
  if (!linear) {
    const std::uint64_t x2 = (test == StateLeaf::Bypass || guard) ? entry_x2 : entry_loop ? 11ull :
                             loop ? 2ull : test == StateLeaf::WideArm ? ~0ull : 0xffffffffull;
    const std::array<std::uint64_t, 3> expected{x2 ^ 1, 1, x2};
    Require(std::memcmp(bytes.data(), expected.data(), sizeof(expected)) == 0, source);
  }
}

constexpr auto mixed_selection = "(s.x0 == 0) ? s.x0 - s.x1 : u32(s.x0) + u32(s.x1)";

struct PreservedX0Case {
  string body;
  int entry;
  std::uint64_t x2;
  unsigned writes;
  string selection = {};
};

string CheckPublishedX2(const string& source, const PreservedX0Case& test, bool wide = false) {
  const auto writes = test.writes;
  if (!test.selection.empty()) {
    Require(source.find("const u64 value4 = " + test.selection + ";") != string::npos &&
            source.find("value4 = ") == source.rfind("value4 = "), source);
    wide = true;
  }
  // Publish immediately after the definition or its pure loop's closing test.
  const string prefix = "s.x2 = ";
  const auto first = source.find(prefix);
  Require(first != string::npos, source);
  const auto begin = first + prefix.size();
  const auto name = source.substr(begin, source.find(';', begin) - begin);
  const string role = writes == 1 ? "value" : "countdown";
  Require(name.starts_with(role) && name.size() > role.size() &&
          name.find_first_not_of("0123456789", role.size()) == string::npos, source);
  if (!test.selection.empty()) Require(name == "value4" && writes == 1, source);
  const bool linear = writes == 1;
  const string declaration = linear ? (wide ? "const u64 " : "const u32 ") + name + " = "
                                    : "u64 " + name + " = s.x0 + s.x1;";
  Require(source.find(declaration) < first, source);
  if (!linear) {
    const auto loop = source.find("do {");
    const auto update = source.find("--" + name + ";");
    Require(first < loop && loop < update && update != string::npos &&
            source.find("u64 " + name + ";") == string::npos, source);
  }
  std::size_t cursor = 0;
  for (unsigned i = 0; i < writes; ++i) {
    const auto definition = source.find(i ? "--" + name + ";" : name + " = ", cursor);
    const auto mirror = source.find(prefix, cursor);
    Require(definition < mirror && mirror != string::npos, source);
    auto next = source.find_first_not_of(" \t\n", source.find(';', definition) + 1);
    if (!linear && i == 1) {
      const string condition = "} while (" + name + " != 0);";
      Require(source.find(condition, next) == next, source);
      next = source.find_first_not_of(" \t\n", next + condition.size());
    }
    Require(next == mirror &&
            source.find(prefix + name + ";", mirror) == mirror, source);
    cursor = mirror + prefix.size();
  }
  Require(source.find(prefix, cursor) == string::npos, source);
  return linear && !wide ? "u64(" + name + ")" : name;
}

void ComparePreservedX0(const PreservedX0Case& test, const char* cli, const char* compiler,
                        const string& state) {
  std::ofstream("guest.S") << ".equ entry_x0, " << test.entry << '\n' << start
                           << Function("outer", test.body);
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 1 && entries.at(0).at("id") == "function_0", entries.dump());
  const auto source = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  Require(source.find("scalar_0(") == string::npos && source.find("compute_0(") == string::npos &&
          source.find("s.x0 = ") == string::npos, source);

  const auto operand = CheckPublishedX2(source, test);
  Require(source.find(operand + " ^ s.x1", source.rfind("s.x2 = ")) != string::npos, source);

  std::ofstream host("host.cc");
  host << state << '\n' << source << R"(
int main() {
  RegisterState s;
  s.x0 = )" << test.entry << R"(; s.x1 = 1; s.x2 = 0; s.x30 = 0x400004;
  function_0(s);
  if (s.sp != 128) return 1;
)";
  const auto bytes = CompareHost(host, compiler, source);
  const std::array<std::uint64_t, 3> expected{
      static_cast<std::uint64_t>(test.entry), test.x2 ^ 1, test.x2};
  Require(std::memcmp(bytes.data(), expected.data(), sizeof(expected)) == 0, source);
}

void CompareObservableCall(bool word, bool prepare, const char* cli, const char* compiler,
                           const string& state) {
  // The two results share their low word. X2 observes whether BL returned W0 or X0.
  string caller = "str x30,[sp,#-16]!\n";
  if (prepare) caller += "sub x1,x1,#2\n";
  caller += "bl worker\n";
  caller += prepare ? "add x2,x0,#1\n" : "add x2,x0,x1\n";
  caller += "ldr x30,[sp],#16\nret";
  string body = word ? "add w0,w0,#1" : "add x0,x0,#1";
  if (prepare) body = word ? "add w0,w0,w1" : "add x0,x0,x1";
  std::ofstream("guest.S") << ".equ entry_x0, -3\n" << start << Function("outer", caller)
                           << Function("worker", body + "\nret");
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 2 && entries.at(0).at("symbol") == "outer" &&
          entries.at(1).at("symbol") == "worker", entries.dump());
  const auto source = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  const auto worker = Read(fs::path("out") / entries.at(1).at("source").get<string>());
  string code = source;
  std::erase_if(code, [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; });
  const string name = prepare ? "call_result3" : "call_result2";
  const auto& signature = entries.at(0).at("stateful_interface");
  Require(!entries.at(0).contains("scalar_projection") &&
          signature.at("requires_register_state") && signature.at("preserves_effects") &&
          signature.at("result_on_normal_return") && !signature.at("adapter_commits_result") &&
          signature.at("inputs").at(0).at("bits") == (word ? 32 : 64) &&
          signature.at("inputs").at(1).at("bits") == 64 &&
          signature.at("result_bits") == (word ? 32 : 64), signature.dump());
  string arguments = "input0";
  if (prepare) {
    // Even a W1 consumer must leave the full computed X1 visible on return.
    const auto argument = code.find("constu64value2=input1-2ull;s.x1=value2;");
    Require(argument < code.find("s.x30=") && code.find("s.x1=") == code.rfind("s.x1="), source);
    arguments += word ? ",u32(value2)" : ",value2";
  }
  const string call = (word ? "constu32" : "constu64") + name + "=scalar_1(" + arguments + ");";
  const auto result = code.find(call + "s.x0=" + name + ";");
  const string operand = word ? "u64(" + name + ")" : name;
  const auto use = code.find("s.x2=" + operand + (prepare ? "+1ull;" : "+input1;"));
  Require(code.find("return" + name + ";") != string::npos, source);
  Require(code.find("s.x30=") < result && result < use && use < code.rfind("s.x30=") &&
          code.rfind("s.x30=") != string::npos && code.find("s.x0=") == code.rfind("s.x0="), source);

  std::ofstream host("host.cc");
  host << state << '\n' << worker << '\n' << source << R"(
int main() {
  RegisterState s;
  s.x0 = -3; s.x1 = 1; s.x2 = 0; s.x30 = 0x400004;
  function_0(s);
  if (s.sp != 128 || s.x30 != 0x400004) return 1;
)";
  const auto bytes = CompareHost(host, compiler, source);
  const std::uint64_t sum = prepare ? ~3ull : ~1ull;
  const std::uint64_t result0 = word ? std::uint32_t(sum) : sum;
  const std::array<std::uint64_t, 6> regs{result0, prepare ? ~0ull : 1ull, result0 + 1, 19, 29, 0x400004};
  Require(std::memcmp(bytes.data(), regs.data(), sizeof(regs)) == 0, source);
}

void CheckLinearLoad(const string& source, bool byte) {
  const auto before = source.find("const u64 value1 = input0 + input1;\n  s.x2 = value1;");
  // The fault must see X0, but a successful load into X2 leaves its
  // pre-load SSA definition available to the following addition.
  const auto first_use = source.find("const u64 value2 = value1 ^ input1;\n  s.x0 = value2;");
  const auto definition = source.find(byte ? "const u32 value3 = " : "const u64 value3 = s.load_le<64>(");
  const auto load = source.find(byte ? "s.load_le<8>(" : "s.load_le<64>(");
  Require(before < first_use && first_use < definition && definition < load &&
          load != string::npos, source);
  const auto publish = source.find(";\n  s.x2 = value3;", load);
  Require(publish != string::npos && publish == source.find(';', definition), source);
  const string operand = byte ? "u64(value3)" : "value3";
  const auto after = source.find("const u64 value4 = " + operand + " + value2;\n  s.x1 = value4;");
  const auto last_use = source.find("return value4 ^ " + operand + ";");
  Require(publish < after && after < last_use && last_use != string::npos, source);
  Require(source.rfind("value1") < load && source.find("value4") > load, source);
}

void CheckJoinedLoads(const string& source) {
  string code = source;
  std::erase_if(code, [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; });
  string shared;
  std::size_t join = 0;
  for (const auto* call : {"s.load_le<64>(", "s.load_le<8>("}) {
    const auto load = code.find(call);
    Require(load != string::npos && load == code.rfind(call), source);
    const auto end = code.find(';', load);
    const string mirror = ";s.x2=";
    Require(end != string::npos && code.compare(end, mirror.size(), mirror) == 0, source);
    const auto begin = end + mirror.size();
    const auto publish = code.find(';', begin);
    Require(publish != string::npos, source);
    const auto name = code.substr(begin, publish - begin);
    Require(name.starts_with("value") && name.size() > 5 &&
            name.find_first_not_of("0123456789", 5) == string::npos, source);
    if (shared.empty()) shared = name;
    const auto assignment = code.rfind(shared + "=", load);
    Require(name == shared && code.find("u64" + shared + ";") < assignment &&
            assignment < load && code.find(';', assignment) == end, source);
    if (publish > join) join = publish;
  }
  const auto saved = code.find("constu64value2=value1^input1;s.x0=value2;");
  Require(saved < code.find("s.load_le<"), source);
  const auto sum = code.find("=" + shared + "+value2;", join);
  const auto result = code.find("^" + shared + ";", join);
  Require(sum < result && result != string::npos, source);
}

void CompareStackReload(bool byte, const char* cli, const char* compiler, const string& state) {
  const string transfers = byte ? "strb w0,[sp]\nldrb w2,[sp]" : "str x0,[sp]\nldr x2,[sp]";
  std::ofstream("guest.S") << ".equ entry_x0, -2\n" << start
                           << Function("outer", "sub sp,sp,#16\n" + transfers +
                                                "\nadd x0,x2,x1\nadd sp,sp,#16\nret");
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 1 && entries.at(0).at("id") == "function_0", entries.dump());
  const auto source = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  string code = source;
  std::erase_if(code, [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; });
  const string access = byte ? "<8>(stack_16_address," : "<64>(stack_16_address,";
  const auto store = code.find("s.store_le" + access);
  const auto load = code.find("s.load_le" + access);
  const string type = byte ? "constu32" : "constu64";
  const auto definition = code.find(type + "stack_16_value");
  Require(code.find("stack_16_address=") < store && store < definition && definition < load &&
          load != string::npos, source);
  const auto begin = definition + type.size();
  const auto equal = code.find('=', begin);
  Require(equal < load && code.find(';', equal) == code.find(';', load), source);
  const auto name = code.substr(begin, equal - begin);
  const string prefix = "stack_16_value";
  Require(name.size() > prefix.size() && name.find_first_not_of("0123456789", prefix.size()) ==
              string::npos, source);
  const auto publish = code.find(";s.x2=" + name + ";", load);
  const string operand = byte ? "u64(" + name + ")" : name;
  const auto use = code.find("s.sp=s.sp+16ull;return" + operand + "+input1;");
  Require(entries.at(0).at("stateful_interface").at("adapter_commits_result") &&
          use < code.find("s.x0=effect_0(") &&
          code.find("s.x0=effect_0(") != string::npos, source);
  Require(publish == code.find(';', load) && publish < use && use != string::npos, source);

  std::ofstream host("host.cc");
  host << state << '\n' << source << R"(
int main() {
  RegisterState s;
  s.x0 = ~1ull; s.x1 = 1; s.x2 = 0; s.x30 = 0x400004;
  auto stored = s.memory;
  for (unsigned i = 0; i < )" << (byte ? 1 : 8) << R"(; ++i) stored[112 + i] = s.x0 >> (8 * i);
  // A fault at the reload must leave the completed store and the allocated frame intact.
  for (int site : {0, 1}) {
    auto failed = s;
    failed.fault = site;
    try {
      function_0(failed);
      return 1;
    } catch (int error) {
      if (error != 1 || failed.accesses != unsigned(site + 1) || !failed.last_stack ||
          failed.last_tag_check || failed.memory != (site ? stored : s.memory) ||
          failed.sp != 112 || failed.x0 != s.x0 || failed.x1 != s.x1 ||
          failed.x2 != s.x2 || failed.x30 != s.x30) return 2;
    }
  }
  function_0(s);
  if (s.accesses != 2 || !s.last_stack || s.last_tag_check ||
      s.memory != stored || s.sp != 128) return 3;
)";
  const auto bytes = CompareHost(host, compiler, source);
  const std::uint64_t loaded = byte ? 254 : ~1ull;
  const std::array<std::uint64_t, 3> expected{loaded + 1, 1, loaded};
  Require(std::memcmp(bytes.data(), expected.data(), sizeof(expected)) == 0, source);
}

void CompareLoadBoundary(const char* cli, const char* compiler, const string& state,
                         bool byte, bool branch) {
  string instruction = byte ? "ldrb w2,[x3]" : "ldr x2,[x3]";
  if (branch) {
    // X1 is one. Reverse the condition to execute each load with identical input state.
    instruction = byte ? "cbnz x1,1f" : "cbz x1,1f";
    instruction += "\nldr x2,[x3]\nb 2f\n1: ldrb w2,[x3]\n2:";
  }
  std::ofstream("guest.S") << ".equ entry_x0, 41\n.equ first_word, -2\n.equ address_case, 1\n"
                           << start << Function("outer", "add x2,x0,x1\neor x0,x2,x1\n" + instruction +
                                                        "\nadd x1,x2,x0\neor x0,x1,x2\nret");
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 1 && entries.at(0).at("id") == "function_0", entries.dump());
  const auto source = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  if (branch) CheckJoinedLoads(source);
  else CheckLinearLoad(source, byte);

  std::ofstream host("host.cc");
  host << state << '\n' << source << R"(
int main() {
  RegisterState s;
  s.sp = 96; s.x0 = 41; s.x1 = 1; s.x2 = 0; s.x3 = 112; s.x30 = 0x400004;
  s.write<64, false>(112, ~1ull, false, true);
  s.write<64, false>(120, ~2ull, false, true);
  const auto initial = s;
  auto failed = s;
  failed.fault = failed.accesses;
  try {
    function_0(failed);
    return 1;
  } catch (int error) {
    // Both arithmetic writes precede the fault. The load and its consumers cannot commit.
    if (error != 1 || failed.accesses != initial.accesses + 1 || failed.last_stack ||
        !failed.last_tag_check || failed.memory != initial.memory || failed.x0 != 43 ||
        failed.x1 != 1 || failed.x2 != 42 || failed.x3 != initial.x3 ||
        failed.sp != initial.sp || failed.x30 != initial.x30) return 2;
  }
  function_0(s);
  if (s.accesses != initial.accesses + 1 || s.last_stack || !s.last_tag_check ||
      s.memory != initial.memory || s.sp != initial.sp || s.x3 != initial.x3) return 3;
)";
  const auto bytes = CompareHost(host, compiler, source);
  const std::uint64_t loaded = byte ? 254 : ~1ull;
  const std::array<std::uint64_t, 3> expected{(loaded + 43) ^ loaded, loaded + 43, loaded};
  Require(std::memcmp(bytes.data(), expected.data(), sizeof(expected)) == 0, source);
}

void CompareSelectedStore(bool taken, const char* cli, const char* compiler, const string& state) {
  // Reverse the definition order on the taken edge. Each join has one W and one X producer.
  const string body = "cbz x0,1f\nadd w1,w8,#1\nadd x2,x8,#9\nb 2f\n"
                      "1: sub w2,w8,#3\nsub x1,x8,#1\n"
                      "2: sub x0,x1,x2\nstr x0,[x3]\nret";
  std::ofstream("guest.S") << ".equ entry_x0, " << (taken ? 0 : 1) << "\n.equ first_word, -2\n"
                              ".equ address_case, 1\n.equ state_inputs, 1\n"
                           << start << Function("outer", body);
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 1 && entries.at(0).at("id") == "function_0", entries.dump());
  const auto source = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  Require(source.find("write_0(") == string::npos, source);  // X8 is outside the ABI inputs.
  const auto guard = source.find("const bool take0 = (s.x0 == 0);");
  Require(guard != string::npos && source.find("s.x0 == 0") == source.rfind("s.x0 == 0"), source);
  const auto first = source.find("s.x1 = ");
  const auto second = source.find("s.x2 = ");
  const auto suffix = source.find("s.x0 = ");
  Require(first == source.rfind("s.x1 = ") && second == source.rfind("s.x2 = ") &&
          first < suffix && second < suffix && suffix < source.find("s.store_le<64>(") &&
          source.find("s.store_le<64>(") != string::npos, source);
  auto selection = [&](std::size_t mirror, const string& arms) {
    const auto begin = mirror + string("s.x1 = ").size();
    const auto name = source.substr(begin, source.find(';', begin) - begin);
    const auto definition = source.find("const u64 " + name + " = take0 ? " + arms + ";");
    Require(name.starts_with("value") && guard < definition && definition < first &&
            definition < second, source);
    return name;
  };
  const auto x1 = selection(first, "s.x8 - 1ull : u32(s.x8) + 1u");
  const auto x2 = selection(second, "u32(s.x8) - 3u : s.x8 + 9ull");
  const auto difference = source.find(x1 + " - " + x2 + ";");
  Require(first < difference && second < difference && difference < suffix, source);

  std::ofstream host("host.cc");
  host << state << '\n' << source << R"(
int main() {
  RegisterState s;
  s.sp = 96; s.x0 = )" << (taken ? 0 : 1) << R"(; s.x1 = 1; s.x2 = 0; s.x3 = 112;
  s.x8 = ~1ull; s.x30 = 0x400004;
  s.write<64, false>(112, ~1ull, false, true);
  s.write<64, false>(120, ~2ull, false, true);
  const u64 x1 = s.x0 == 0 ? ~2ull : 0xffffffffull;
  const u64 x2 = s.x0 == 0 ? 0xfffffffbull : 7ull;
  const auto initial = s;
  auto failed = s;
  failed.fault = s.accesses;
  try {
    function_0(failed);
    return 1;
  } catch (int error) {
    if (error != 1 || failed.memory != initial.memory || failed.accesses != initial.accesses + 1 ||
        failed.last_stack || !failed.last_tag_check || failed.x1 != x1 || failed.x2 != x2 ||
        failed.x0 != x1 - x2 || failed.x3 != 112 || failed.x8 != initial.x8 ||
        failed.sp != 96 || failed.x30 != initial.x30) return 2;
  }
  auto expected = initial.memory;
  for (unsigned i = 0; i < 8; ++i) expected[112 + i] = (x1 - x2) >> (8 * i);
  function_0(s);
  if (s.memory != expected || s.accesses != initial.accesses + 1 || s.last_stack ||
      !s.last_tag_check || s.x0 != x1 - x2 || s.x1 != x1 || s.x2 != x2 ||
      s.x3 != 112 || s.x8 != initial.x8 || s.sp != 96 || s.x30 != initial.x30) return 3;
)";
  CompareHost(host, compiler, source);
}

void CompareComputedStore(const PreservedX0Case& test, const char* cli, const char* compiler,
                          const string& state, const string& folded = {}) {
  std::ofstream("guest.S") << ".equ entry_x0, " << test.entry << "\n.equ first_word, -2\n"
                              ".equ address_case, 1\n"
                           << start << Function("outer", test.body + "\nstr x2,[x3]\nret");
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 1 && entries.at(0).at("id") == "function_0", entries.dump());
  const auto source = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  const auto operand = CheckPublishedX2(source, test, folded.starts_with("const u64"));
  const string type = !test.selection.empty() || folded.starts_with("const u64") ? "u64" : "u32";
  const string signature = "void write_0(RegisterState& s, const u64 address3, const " +
                           type + " input0, const " + type + " input1) {";
  Require(source.find(signature) < source.find("s.x2 = "), source);
  if (!test.selection.empty()) {
    const auto selection = source.find("const u64 value4 = " + test.selection + ";");
    const auto store = source.find("s.store_le<64>(address3, value4,");
    const auto adapter = source.find("write_0(s, s.x3, s.x0, s.x1);");
    Require(source.find(signature) < selection && selection < store && store < adapter &&
            adapter != string::npos && source.rfind("s.store_le<") == store, source);
  }
  if (!folded.empty()) {
    Require(source.find(folded + ";") != string::npos && source.find("value1 = ") == string::npos,
            source);
  }
  const auto store = source.find("s.store_le<64>(");
  Require(store != string::npos && source.rfind("s.x2 = ") < store, source);
  const auto data = source.find(',', store);
  Require(data != string::npos && source.compare(data, operand.size() + 3, ", " + operand + ",") == 0,
          source);

  std::ofstream host("host.cc");
  host << state << '\n' << source << R"(
int main() {
  RegisterState s;
  s.sp = 96; s.x0 = )" << test.entry << R"(; s.x1 = 1; s.x2 = 0; s.x3 = 112; s.x30 = 0x400004;
  s.write<64, false>(112, ~1ull, false, true);
  s.write<64, false>(120, ~2ull, false, true);
  const u64 value = )" << test.x2 << R"(ull;
  const auto initial = s;
  auto failed = s;
  failed.fault = failed.accesses;
  try {
    function_0(failed);
    return 1;
  } catch (int error) {
    if (error != 1 || failed.accesses != initial.accesses + 1 || failed.last_stack ||
        !failed.last_tag_check || failed.memory != initial.memory || failed.x2 != value ||
        failed.x0 != initial.x0 || failed.x1 != initial.x1 || failed.x3 != initial.x3 ||
        failed.sp != initial.sp || failed.x30 != initial.x30) return 2;
  }
  auto expected = initial.memory;
  for (unsigned i = 0; i < 8; ++i) expected[112 + i] = value >> (8 * i);
  function_0(s);
  if (s.memory != expected || s.x2 != value || s.accesses != initial.accesses + 1 ||
      s.last_stack || !s.last_tag_check || s.sp != initial.sp || s.x3 != initial.x3) return 3;
)";
  CompareHost(host, compiler, source);
}

enum class StoreValue { Input, Zero, Index, Expression };

struct StoreCase {
  string instruction, type;
  unsigned bytes, index_bits, offset;
  StoreValue value = StoreValue::Input;
  std::uint64_t result = 0;
};

void CheckStoreWrapper(const string& source, unsigned index, const string& parameters,
                       const string& forwarded, const string& arguments) {
  const string id = std::to_string(index);
  const string signature = "void write_" + id + "(RegisterState& s, const u64 address3" +
                           parameters + ") {";
  const string invoke = "write_" + std::to_string(index + 1) + "(s, address3" + forwarded + ");";
  const string adapter = "void function_" + id + "(RegisterState& s) {\n  write_" + id +
                         "(s, s.x3" + arguments + ");";
  const auto call = source.find(invoke);
  Require(source.find(signature) < call && call < source.find(adapter) &&
          source.find(adapter) != string::npos && call == source.rfind(invoke) &&
          source.find("return") == string::npos && source.find("s.x30 = ") == string::npos, source);
}

enum class LoadOrder { Single, X0ThenX2, X2ThenX0 };

struct MemoryChain {
  string body, parameters, forwarded, arguments;
  std::uint64_t x0, x1, x2;
  std::int64_t first_word = -2;
  bool bypass = false;
  std::optional<unsigned> iterations = {};
  bool multi_return = false;
  bool compound_guard = false;
  bool reordered = false;
  LoadOrder loads = LoadOrder::Single;
};

void CompareMemoryChain(const MemoryChain& test, bool writer, bool tail, const char* cli,
                        const char* compiler, const string& state) {
  const auto entry_x0 = writer && test.bypass ? test.x0 : 41ull;
  const bool loop = test.iterations.has_value();
  const auto entry_x1 = loop ? *test.iterations : 0x100000001ull;
  const auto entry_x2 = writer && (test.bypass || loop) ? 0x1ffffffffull : 73ull;
  std::ofstream("guest.S") << ".equ entry_x0, " << entry_x0 << "\n.equ first_word, " << test.first_word
                           << "\n.equ address_case, 1\n.equ state_inputs, 1\n"
                           << (loop ? ".equ loop_count, " + std::to_string(entry_x1) + "\n"
                                    : ".equ unsigned_index, 1\n")
                           << ".equ entry_x2, " << entry_x2 << '\n'
                           << start << (tail ? Function("outer", "b worker") : "")
                           << Function(tail ? "worker" : "outer", test.body + "\nret");
  const auto entries = ExportGuest(cli);
  Require(entries.size() == (tail ? 2u : 1u) && entries[0].at("symbol") == "outer", entries.dump());
  const auto leaf = Read(fs::path("out") / entries.at(tail ? 1 : 0).at("source").get<string>());
  const string id = tail ? "1" : "0";
  const string helper = (writer ? "write_" : "read_") + id;
  const string signature = "(RegisterState& s, const u64 address3" + test.parameters + ") {";
  const string adapter = "(s, s.x3" + test.arguments + ");";
  const auto definition = leaf.find((writer ? "void " : "u64 ") + helper + signature);
  const auto invoke = leaf.find((writer ? "" : "s.x0 = ") + helper + adapter);
  const bool two_loads = test.loads != LoadOrder::Single;
  const auto access = two_loads ? leaf.find("record3.field_")
                                : leaf.find(writer ? "s.store_le<64>(" : "s.load_le<64>(");
  const auto publish = leaf.find("s.x2 = ");
  Require(definition < access && access < invoke && invoke != string::npos, leaf);
  const bool x2_first = test.loads == LoadOrder::X2ThenX0;
  if (two_loads) {
    const auto header = leaf.find("#include \"abcd/native/guest_field.h\"");
    const auto low = leaf.find("abcd::native::GuestField<64> field_0;");
    const auto high = leaf.find("abcd::native::GuestField<64> field_8;");
    const auto record = leaf.find("record3{{address3}, {address3 + 8ull}};");
    Require(header < definition && definition < low && low < high && high < record &&
            record < access && leaf.find("s.load_le<") == string::npos, leaf);
    const auto base = leaf.find("record3.field_0.load_le(s)");
    const auto offset = leaf.find("record3.field_8.load_le(s)");
    const auto second = x2_first ? base : offset;
    const auto first_write = x2_first ? publish : leaf.find("s.x0 = ");
    Require(access == (x2_first ? offset : base) && access < first_write && first_write < second &&
            second < invoke && leaf.find("record3.field_", access + 1) == second &&
            leaf.rfind("record3.field_") == second && publish < invoke, leaf);
  } else if (test.reordered) {
    const auto guard = leaf.find("if (", definition);
    const auto alternate = leaf.find("else", guard);
    const auto join = leaf.find("+ 1ull", alternate);
    Require(definition < guard && guard < alternate && alternate < join && join < invoke &&
            leaf.find("goto ") == string::npos && leaf.find("block_") == string::npos, leaf);
    if (writer) {
      Require(guard < publish && publish < alternate && alternate < leaf.rfind("s.x2 = ") &&
              leaf.rfind("s.x2 = ") < join && join < leaf.find("s.x1 = ") &&
              leaf.find("s.x1 = ") < access, leaf);
    } else {
      Require(access < guard && leaf.find("s.x", definition) == invoke, leaf);
    }
  } else if (test.multi_return && !loop) {
    const auto guard = leaf.find("if (", access);
    const auto first = leaf.find("return ", definition);
    Require(guard < first && first < invoke && leaf.find("input1", guard) < first, leaf);
    const auto second = leaf.find("return ", first + 1);
    Require(second < invoke && leaf.find("return ", second + 1) >= invoke &&
            leaf.find("s.load_le<") == access && leaf.rfind("s.load_le<") == access &&
            leaf.find("s.x", definition) == invoke, leaf);
  } else if (loop) {
    const auto counter = leaf.find("s.x1 = ", definition);
    if (writer) {
      Require(definition < publish && publish < access && counter < access, leaf);
    } else {
      Require(access < counter && counter < invoke && publish == string::npos &&
              leaf.find("s.x0 = ") == invoke, leaf);
      if (test.multi_return) {
        const auto header = leaf.find("while (", access);
        const auto early = leaf.find("return ", header);
        const auto guard = leaf.find("if (", counter);
        const auto shared = leaf.find("return ", guard);
        const auto narrowed = leaf.find("return u64(", shared);
        Require(leaf.find("goto ") == string::npos && leaf.find("block_") == string::npos &&
                leaf.find("s.load_le<") == access && leaf.rfind("s.load_le<") == access &&
                header < early && early < counter && counter < guard && guard < shared &&
                shared < narrowed && narrowed < invoke, leaf);
        // The folded loop exit and the post-loop fallthrough return the same full load.
        const auto statement = leaf.substr(early, leaf.find(';', early) - early + 1);
        Require(leaf.find(statement, shared) == shared, leaf);
        if (test.compound_guard) {
          const auto condition = leaf.substr(guard, leaf.find('\n', guard) - guard);
          Require(condition.find("input2") != string::npos &&
                  (condition.find(" && ") != string::npos || condition.find(" || ") != string::npos),
                  leaf);
        }
      }
    }
  } else if (test.bypass) {
    const auto guard = leaf.find("if (", definition);
    const auto close = leaf.find('}', guard);
    Require(guard < close && close < invoke, leaf);
    const string prefix = writer ? "s.x2 = " : "return ";
    const auto use = leaf.find(prefix, guard);
    Require(use < invoke, leaf);
    const auto begin = use + prefix.size();
    const auto local = leaf.substr(begin, leaf.find(';', begin) - begin);
    const auto update = leaf.find(local + " = ", guard);
    Require(!local.empty() && leaf.find("u64 " + local, definition) < guard &&
            update < close && update < use && leaf.find("input1", update) < close, leaf);
    if (writer) {
      Require(leaf.find(local + " = input2;", definition) < guard &&
              leaf.find("input0", guard) < update && publish == use && use < close && close < access &&
              leaf.rfind("s.x2 = ") == publish && leaf.find("s.x1 = ") == string::npos &&
              leaf.find("s.store_le<64>(address3, " + local + ",") == access, leaf);
    } else {
      Require(access < guard && leaf.find(local, guard) < update && close < use &&
              publish == string::npos && leaf.find("s.x0 = ") == invoke, leaf);
    }
  } else {
    Require(definition < publish && publish < invoke && publish == leaf.rfind("s.x2 = "), leaf);
    if (writer) {
      Require(publish < access && definition < leaf.find("s.x1 = ") && leaf.find("s.x1 = ") < access,
              leaf);
    } else {
      Require(access < publish && leaf.find("s.x0 = ") == invoke, leaf);
    }
  }
  string wrapper;
  if (tail) {
    wrapper = Read(fs::path("out") / entries[0].at("source").get<string>());
    if (writer) {
      CheckStoreWrapper(wrapper, 0, test.parameters, test.forwarded, test.arguments);
    } else {
      const auto call = wrapper.find("return read_1(s, address3" + test.forwarded + ");");
      Require(wrapper.find("u64 read_0" + signature) < call && call != string::npos &&
              wrapper.find("s.x0 = read_0" + adapter) != string::npos &&
              wrapper.find("s.x30 = ") == string::npos, wrapper);
      if (two_loads)
        Require(wrapper.find("guest_field.h") == string::npos &&
                wrapper.find("record3.") == string::npos, wrapper);
    }
  }

  std::ofstream host("host.cc");
  host << state << '\n' << wrapper << '\n' << leaf << R"(
int main() {
  RegisterState s;
  s.sp = 96; s.x0 = )" << entry_x0 << R"(ull; s.x1 = )" << entry_x1 << R"(ull;
  s.x2 = )" << entry_x2 << R"(ull; s.x3 = 112;
  s.x8 = ~1ull; s.x30 = 0x400004;
  s.write<64, false>(112, )" << test.first_word << R"(, false, true);
  s.write<64, false>(120, ~2ull, false, true);
  const auto initial = s;
  const bool writer = )" << writer << R"(;
  const u64 x0 = )" << test.x0 << "ull, x1 = " << test.x1 << "ull, x2 = " << test.x2 << R"(ull;
  const unsigned sites = )" << (two_loads ? 2 : 1) << R"(;
  const bool x2_first = )" << x2_first << R"(;
  auto check = [&](const RegisterState& actual, unsigned attempts, u64 want0, u64 want1, u64 want2) {
    return actual.accesses == initial.accesses + attempts && !actual.last_stack && actual.last_tag_check &&
           actual.x0 == want0 && actual.x1 == want1 && actual.x2 == want2 && actual.x3 == initial.x3 &&
           actual.x8 == initial.x8 && actual.x19 == initial.x19 && actual.x29 == initial.x29 &&
           actual.x30 == initial.x30 && actual.sp == initial.sp;
  };
  for (unsigned site = 0; site < sites; ++site) {
    auto failed = initial;
    failed.fault = initial.accesses + site;
    try {
      function_0(failed);
      return 1;
    } catch (int error) {
      // A fault at the second LDR exposes only the first destination.
      const u64 before0 = site && !x2_first ? )" << test.first_word << R"( : initial.x0;
      const u64 before2 = site && x2_first ? ~2ull : initial.x2;
      if (error != 1 || failed.memory != initial.memory ||
          !check(failed, site + 1, writer ? x0 : before0, writer ? x1 : initial.x1,
                 writer ? x2 : before2)) return 2;
    }
  }
  auto expected = initial.memory;
  if (writer)
    for (unsigned i = 0; i < 8; ++i) expected[112 + i] = )"
         << (test.bypass || loop ? "x2" : "x1") << R"( >> (8 * i);
  function_0(s);
  if (s.memory != expected || !check(s, sites, x0, x1, x2)) return 3;
)";
  CompareHost(host, compiler, wrapper + leaf);
}

std::size_t CompareMemoryChains(bool writer, const char* cli, const char* compiler, const string& state) {
  const string selected = "ldr x2,[x3]\ncbz x2,1f\nadd w0,w2,w1\nb 2f\n1: sub x0,x2,x1\n2:";
  const string read_bypass = "ldr x0,[x3]\ncbz x0,1f\nadd w0,w0,w1\n1:";
  const MemoryChain readers[] = {
      {read_bypass, ", const u32 input1", ", input1", ", u32(s.x1)",
       0, 0x100000001ull, 73, 0, true},
      {read_bypass, ", const u32 input1", ", input1", ", u32(s.x1)",
       1, 0x100000001ull, 73, 0x100000000ll, true},
      // The zero arm consumes all of X1. A nonzero high word must bypass it even when W2 is zero.
      {selected, ", const u64 input1", ", input1", ", s.x1",
       ~0x100000000ull, 0x100000001ull, 0, 0},
      {selected, ", const u64 input1", ", input1", ", s.x1",
       1, 0x100000001ull, 0x100000000ull, 0x100000000ll},
      {selected, ", const u64 input1", ", input1", ", s.x1",
       0xffffffffull, 0x100000001ull, ~1ull},
      {"ldr x2,[x3]\nadd x0,x2,x0", ", const u64 input0", ", input0", ", s.x0",
       39, 0x100000001ull, ~1ull},
      {"ldr x2,[x3]\nadd x2,x2,x0\nadd x0,x2,x0", ", const u64 input0", ", input0", ", s.x0",
       80, 0x100000001ull, 39},
      {"ldr x0,[x3]\nadd w2,w0,w1\nsub x0,x2,x0", ", const u32 input1", ", input1", ", u32(s.x1)",
       0x100000001ull, 0x100000001ull, 0xffffffffull},
  };
  const string write_bypass = "cbz x0,1f\nadd w2,w2,w1\n1: str x2,[x3]";
  const string parameters = ", const u64 input0, const u32 input1, const u64 input2";
  const MemoryChain writers[] = {
      // With X0 zero the high bits of X2 survive. Otherwise the W2 sum wraps to zero.
      {write_bypass, parameters, ", input0, input1, input2", ", s.x0, u32(s.x1), s.x2",
       0, 0x100000001ull, 0x1ffffffffull, -2, true},
      {write_bypass, parameters, ", input0, input1, input2", ", s.x0, u32(s.x1), s.x2",
       0x100000000ull, 0x100000001ull, 0, -2, true},
      {"add x2,x0,x1\nsub x1,x2,x0\nstr x1,[x3]", ", const u64 input0, const u64 input1",
       ", input0, input1", ", s.x0, s.x1", 41, 0x100000001ull, 0x10000002aull},
      // Change X1 as well as X2 so both publications are observable on the fault path.
      {"add x2,x0,x1\nsub x1,x2,x1\nstr x1,[x3]", ", const u64 input0, const u64 input1",
       ", input0, input1", ", s.x0, s.x1", 41, 41, 0x10000002aull},
  };
  std::size_t count = 0;
  const auto cases = writer ? std::span<const MemoryChain>(writers) : std::span<const MemoryChain>(readers);
  const auto compare = [&](const MemoryChain& test) {
    for (bool tail : {false, true}) {
      cli_fixture::Workspace workspace;
      CompareMemoryChain(test, writer, tail, cli, compiler, state);
      ++count;
    }
  };
  for (const auto& test : cases) compare(test);
  // Both paths go backwards to a shared computation placed before the
  // arms. The CFG is acyclic and the lexical scheduler moves the join.
  for (bool taken : {false, true}) {
    const string branch = taken ? "cbnz" : "cbz";
    if (writer) {
      compare({.body = branch + " x0,2f\nb 3f\n1: add x1,x2,#1\nb 4f\n"
                       "2: add w2,w1,w0\nb 1b\n3: sub x2,x1,x0\nb 1b\n4: str x1,[x3]",
               .parameters = ", const u64 input0, const u64 input1",
               .forwarded = ", input0, input1", .arguments = ", s.x0, s.x1",
               .x0 = 41, .x1 = taken ? 43ull : 0xffffffd9ull, .x2 = taken ? 42ull : 0xffffffd8ull,
               .reordered = true});
    } else {
      compare({.body = "ldr x0,[x3]\n" + branch + " x1,2f\nb 3f\n1: add x0,x0,#1\nb 4f\n"
                       "2: add w0,w0,w2\nb 1b\n3: sub x0,x0,x2\nb 1b\n4:",
               .parameters = ", const u64 input1, const u64 input2",
               .forwarded = ", input1, input2", .arguments = ", s.x1, s.x2",
               .x0 = taken ? 72ull : ~73ull, .x1 = 0x100000001ull, .x2 = 73,
               .reordered = true});
    }
  }
  if (!writer) {
    // The two addresses contain -2 and -3. Reverse the fault-visible destination
    // without changing the final mapping from addresses to registers.
    for (auto order : {LoadOrder::X0ThenX2, LoadOrder::X2ThenX0}) {
      const string loads = order == LoadOrder::X0ThenX2
                               ? "ldr x0,[x3]\nldr x2,[x3,#8]\n"
                               : "ldr x2,[x3,#8]\nldr x0,[x3]\n";
      compare({.body = loads + "add x0,x0,x2",
               .parameters = "", .forwarded = "", .arguments = "",
               .x0 = ~4ull, .x1 = 0x100000001ull, .x2 = ~2ull, .loads = order});
      for (bool taken : {false, true}) {
        compare({.body = loads + (taken ? "cbnz" : "cbz") +
                         " x1,1f\nadd w0,w0,w2\nb 2f\n1: sub x0,x0,x2\n2: add x0,x0,#1",
                 .parameters = ", const u64 input1", .forwarded = ", input1", .arguments = ", s.x1",
                 .x0 = taken ? 2ull : 0xfffffffcull, .x1 = 0x100000001ull, .x2 = ~2ull,
                 .loads = order});
      }
    }
    // X1 is nonzero. Invert the guard to exercise both returns with identical inputs.
    for (bool taken : {false, true}) {
      const string prefix = string("ldr x0,[x3]\n") + (taken ? "cbnz" : "cbz") +
                            " x1,1f\nadd w0,w0,w2\nret\n1:";
      compare({.body = prefix,
               .parameters = ", const u64 input1, const u32 input2",
               .forwarded = ", input1, input2", .arguments = ", s.x1, u32(s.x2)",
               .x0 = taken ? ~1ull : 71ull, .x1 = 0x100000001ull, .x2 = 73,
               .multi_return = true});
      compare({.body = prefix + " sub x0,x0,x2",
               .parameters = ", const u64 input1, const u64 input2",
               .forwarded = ", input1, input2", .arguments = ", s.x1, s.x2",
               .x0 = taken ? ~74ull : 71ull, .x1 = 0x100000001ull, .x2 = 73,
               .multi_return = true});
      // The inner exit and the post-loop fallthrough share the full-width RET.
      const string loop = string("ldr x0,[x3]\n1: cbz x1,2f\n") + (taken ? "cbnz" : "cbz") +
                          " x2,3f\nsub x1,x1,#1\nb 1b\n2: ";
      const auto shared_return = [&](const string& suffix, std::uint64_t result, bool compound) {
        compare({.body = loop + suffix,
                 .parameters = ", const u64 input1, const u64 input2",
                 .forwarded = ", input1, input2", .arguments = ", s.x1, s.x2",
                 .x0 = taken ? ~1ull : result, .x1 = taken ? 3ull : 0ull, .x2 = 73,
                 .iterations = 3, .multi_return = true, .compound_guard = compound});
      };
      shared_return("cbnz x2,4f\n3: ret\n4: add w0,w0,w2", 71, false);
      // Both operands are nonzero. Reach the shared RET, or take the ADD on the second test.
      shared_return("cbz x0,4f\ncbz x2,4f\n3: nop\nnop\nret\n4: add w0,w0,w2", ~1ull, true);
      shared_return("cbz x0,4f\ncbnz x2,4f\n3: b 5f\n5: ret\n4: add w0,w0,w2", 71, true);
      if (!taken)
        shared_return("cbnz x0,4f\ncbz x2,4f\n3: nop\nret\n4: add w0,w0,w2", 71, true);
    }
  }
  // Only the zero-trip path preserves the high word of the loaded X0 or incoming X2.
  for (unsigned iterations : {0u, 1u, 3u}) {
    if (writer) {
      compare({"1: cbz x1,2f\nadd w2,w2,w0\nsub x1,x1,#1\nb 1b\n2: str x2,[x3]",
               ", const u32 input0, const u64 input1, const u64 input2",
               ", input0, input1, input2", ", u32(s.x0), s.x1, s.x2",
               41, 0, iterations ? 41ull * iterations - 1 : 0x1ffffffffull, -2, false, iterations});
    } else {
      compare({"ldr x0,[x3]\n1: cbz x1,2f\nadd w0,w0,w2\nsub x1,x1,#1\nb 1b\n2:",
               ", const u64 input1, const u32 input2", ", input1, input2", ", s.x1, u32(s.x2)",
               iterations ? 73ull * iterations - 2 : ~1ull, 0, 73, -2, false, iterations});
    }
  }
  return count;
}

void CompareStore(const StoreCase& test, bool tail, const char* cli, const char* compiler,
                  const string& state) {
  const bool computed = tail && test.value == StoreValue::Input && !test.index_bits;
  const string caller = computed ? "add x1,x1,#3\nb worker" : "b worker";
  const auto leaf = Function(tail ? "worker" : "outer", test.instruction + "\nret");
  const bool word = test.index_bits == 32;
  const bool negative = test.offset < 112;
  const auto index = negative ? 0xffffffffull : word ? 0x100000001ull : 1ull;
  std::ofstream("guest.S") << ".equ entry_x0, 41\n.equ first_word, -2\n"
                              ".equ address_case, 1\n.equ store_case, 1\n"
                           << (word ? ".equ word_index, 1\n" : "")
                           << (negative ? ".equ negative_index, 1\n" : "")
                           << start << (tail ? Function("outer", caller) : "") << leaf;
  const auto entries = ExportGuest(cli);
  Require(entries.size() == (tail ? 2u : 1u) && entries.at(0).at("id") == "function_0", entries.dump());
  const auto& entry = entries.at(tail ? 1 : 0);
  const auto inputs = nlohmann::json::array({
      {{"register", 3}, {"read", false}, {"write", true}, {"indexed", test.index_bits != 0}}});
  Require(entry.at("address_inputs") == inputs, entry.dump());
  const auto source = Read(fs::path("out") / entry.at("source").get<string>());
  // Both computed writers read X0 and X2 at full width, even when W2 also indexes the store.
  const bool expression = test.value == StoreValue::Expression;
  const bool narrow = word && !expression && !(test.value == StoreValue::Index && test.bytes == 8);
  string parameters = narrow ? ", const u32 index2" : test.index_bits ? ", const u64 index2" : "";
  string arguments = narrow ? ", u32(s.x2)" : test.index_bits ? ", s.x2" : "";
  string forwarded = test.index_bits ? ", index2" : "";
  if (expression) {
    parameters += ", const u64 input0";
    arguments += ", s.x0";
    forwarded += ", input0";
    if (!test.index_bits) {
      parameters += ", const u64 input2";
      arguments += ", s.x2";
      forwarded += ", input2";
    }
  } else if (test.value == StoreValue::Input) {
    forwarded += ", input1";
    parameters += ", const " + test.type + " input1";
    arguments += test.bytes == 8 ? ", s.x1" : ", " + test.type + "(s.x1)";
  }
  const string id = tail ? "1" : "0";
  const string helper = "write_" + id;
  const string signature = "void " + helper + "(RegisterState& s, const u64 address3" + parameters + ") {";
  const string adapter = "void function_" + id + "(RegisterState& s) {\n  " + helper +
                         "(s, s.x3" + arguments + ");";
  const string value = test.value == StoreValue::Zero ? "0ull" :
                       test.value == StoreValue::Index ? "s.x2" : "expected_x1";
  Require(source.find(signature) != string::npos && source.find(adapter) != string::npos, source);

  if (expression) {
    const auto publish = source.find("s.x1 = ");
    const auto width = std::to_string(test.bytes * 8);
    const auto store = source.find(".store_le");
    if (test.index_bits) {
      Require(source.find("GuestArray<" + width + "> array3{address3};") < publish &&
              source.find("array3[u64(u32(index2))].store_le(s, value1);") < store, source);
    } else {
      Require(source.find("s.store_le<" + width + ">(") < store, source);
    }
    Require(source.find(signature) < publish && publish < store && store < source.find(adapter) &&
            publish == source.rfind("s.x1 = ") && store == source.rfind(".store_le"), source);
    const auto body = source.substr(source.find(signature) + signature.size(),
                                    store - source.find(signature) - signature.size());
    Require(body.find("input0") != string::npos &&
            body.find(test.index_bits ? "index2" : "input2") != string::npos &&
            body.find("s.x0") == string::npos && body.find("s.x2") == string::npos, source);
  }

  string outer;
  if (tail) {
    outer = Read(fs::path("out") / entries.at(0).at("source").get<string>());
    Require(outer.find("function_1(s);") == string::npos && outer.find("s.x30 = ") == string::npos,
            outer);
    if (computed) {
      const string data = test.bytes == 8 ? ", value1" : ", " + test.type + "(value1)";
      const string invoke = helper + "(s, s.x3" + data + ");";
      const auto call = outer.find(invoke);
      Require(call != string::npos && call == outer.rfind(invoke), outer);
      const string definition = "const u64 value1 = s.x1 + 3ull;";
      const auto init = outer.find(definition);
      const auto publish = outer.find("s.x1 = value1;");
      Require(init < publish && publish < call &&
              outer.find_first_not_of(" \t\n", init + definition.size()) == publish, outer);
    } else {
      CheckStoreWrapper(outer, 0, parameters, forwarded, arguments);
    }
  }

  std::ofstream host("host.cc");
  host << state << '\n' << outer << '\n' << source << R"(
int main() {
  RegisterState s;
  s.sp = 96; s.x0 = 41; s.x1 = 0x8877665544332211ull;
  s.x2 = )" << index << R"(ull; s.x3 = 112; s.x30 = 0x400004;
  s.write<64, false>(112, ~1ull, false, true);
  s.write<64, false>(120, ~2ull, false, true);
  const u64 expected_x1 = )" << (expression ? std::to_string(test.result) + "ull" :
                                computed ? "s.x1 + 3ull" : "s.x1") << R"(;
  auto failed = s;
  failed.fault = failed.accesses;
  try {
    function_0(failed);
    return 1;
  } catch (int error) {
    if (error != 1 || failed.accesses != s.accesses + 1 || failed.last_stack ||
        !failed.last_tag_check || failed.memory != s.memory || failed.x0 != s.x0 ||
        failed.x1 != expected_x1 || failed.x2 != s.x2 || failed.x3 != s.x3 ||
        failed.sp != s.sp || failed.x30 != s.x30) return 2;
  }
  auto expected = s.memory;
  for (unsigned i = 0; i < )" << test.bytes << R"(; ++i)
    expected[)" << test.offset << R"( + i] = )" << value << R"( >> (8 * i);
  function_0(s);
  if (s.x1 != expected_x1 || s.memory != expected || s.accesses != failed.accesses || s.last_stack ||
      !s.last_tag_check || s.sp != 96 || s.x3 != 112) return 3;
)";
  CompareHost(host, compiler, outer + source);
}

void CheckDerivedAddresses(const char* cli) {
  cli_fixture::Workspace workspace;
  struct Derived {
    const char* setup;
    const char* address;  // No name when reachable definitions disagree.
  };
  constexpr Derived cases[] = {
      {"mov x9,#1\nadd x8,x3,x9,lsl #3", "address3 + 8ull"},
      {"mov x9,#2\nsub x8,x3,x9,lsl #2", "address3 - 8ull"},
      {"mov w9,#-1\nadd x8,x3,w9,sxtw #3", "address3 - 8ull"},
      {"mov x9,#8\nadd x8,x9,x3", "address3 + 8ull"},
      {"mov x9,#8\nadd x8,x9,w3,uxtw", nullptr},
      {"mov x9,#8\nsub x8,x9,x3", nullptr},
      {"mov x9,#8\nadd x8,x9,x3,lsl #1", nullptr},
      {"mov x9,#8\nadd w8,w3,w9", nullptr},
      {"add x8,x3,#1\ncsinc x8,x8,x3,eq", "address3 + 1ull"},
      {"mov x8,x3\ncsel x8,x8,x3,eq", "address3"},
      {"cmp xzr,xzr\ncsel x8,x3,x4,eq", "address3"},
      {"cmp xzr,xzr\ncsinc x8,x4,x3,ne", "address3 + 1ull"},
      {"csel x8,x3,x4,eq", nullptr},
      {"add x8,x3,#1\ncsel x8,x8,x3,eq", nullptr},
      {"csel w8,w3,w3,eq", nullptr},
      {"csneg x8,x3,x3,eq", nullptr},
      {"csinv x8,x3,x3,eq", nullptr},
      {"cbz x0,1f\nmov x9,#8\nb 2f\n1: mov x9,#4\n2: add x8,x3,x9", nullptr},
  };
  std::ofstream guest("guest.S");
  guest << ".text\n.global _start\n_start:\nmov x0,#0\nmov x8,#93\nsvc #0\n"
        << Function("direct", "ldr x0,[x3,x8]\nret")
        << Function("split", "add x9,x3,x8\nldr x0,[x9]\nret")
        << Function("combined", "add x9,x3,x8,lsl #3\nmov x10,#8\nldr x0,[x9,x10]\nret")
        << Function("choice", "cbz x0,1f\nmov x9,#2\nb 2f\n1: mov x9,#3\n"
                              "2: str w1,[x3,x9,lsl #2]\nldr x1,[x3]\nldr w0,[x3,#8]\nret")
        << Function("induction", "mov x9,#2\n1: str w1,[x3,x9,lsl #2]\nsub x9,x9,#1\n"
                                 "cbnz x9,1b\nldr x1,[x3]\nldr w0,[x3,#8]\nret")
        << Function("two_indices", "add x8,x3,x2,lsl #3\nstr w1,[x8,x2,lsl #2]\nldr w0,[x8,#4]\nret");
  for (unsigned i = 0; i < std::size(cases); ++i)
    guest << Function("derived" + std::to_string(i), string(cases[i].setup) + "\nldr x0,[x8]\nret");
  guest.close();
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 6 + std::size(cases), entries.dump());
  auto source = [&](unsigned i) {
    return Read(fs::path("out") / entries.at(i).at("source").get<string>());
  };
  const nlohmann::json direct = {{{"register", 3}, {"read", true}, {"write", false}, {"indexed", true}}};
  Require(entries[0].at("address_inputs") == direct &&
          source(0).find("address3 + s.x8") != string::npos, source(0));
  for (unsigned i : {1u, 2u})
    Require(!entries[i].contains("address_inputs") && !entries[i].contains("indexed_accesses"),
            entries[i].dump());
  Require(source(2).find("load_le<64>(value1 + value2,") != string::npos, source(2));
  for (unsigned i : {3u, 4u, 5u}) {
    const auto text = source(i);
    Require(!entries[i].contains("address_fields") &&
            (!entries[i].contains("frame_slots") || entries[i].at("frame_slots").empty()),
            entries[i].dump());
    if (i != 5) {
      Require(text.find("store_le<32>(address3 + ") != string::npos, text);
      continue;
    }
    // Both uses share x8 = x3 + 8*x2. Only the store adds another
    // 4*x2. The load reads field +4, possibly aliasing the preceding store.
    const auto base = text.find("value1 = address3 + index2 * 8ull;");
    const auto publish = text.find("s.x8 = value1;");
    const auto store = text.find("s.store_le<32>(abcd::native::AddressArray<4>{value1}[index2], input1,");
    const auto load = text.find("array3[index2].field_4.load_le(s)");
    Require(text.find("GuestField<32> field_4{address + 4ull};") < base &&
            text.find("AddressArray<8, InputElement3> array3{address3};") < base &&
            base < publish && publish < store && store < load && load != string::npos, text);
  }
  for (unsigned i = 0; i < std::size(cases); ++i) {
    const auto text = source(i + 6);
    const auto address = cases[i].address;
    if (address) {
      Require(text.find(string("load_le<64>(") + address + ",") != string::npos, text);
    } else {
      Require(!entries[i + 6].contains("address_inputs"), text);
      const auto write = text.rfind("s.x8 = ");
      Require(write != string::npos, text);
      const auto value = text.substr(write + 7, text.find(';', write) - write - 7);
      // CSEL W8,W3,W3 still zero-extends. Both arms read the same
      // narrow input, which can replace a reload but not the X8 write.
      if (value == "input3") {
        Require(std::string_view(cases[i].setup) == "csel w8,w3,w3,eq" &&
                text.find("const u32 input3)") < write &&
                text.find("load_le<64>(u64(input3),", write) != string::npos, text);
        continue;
      }
      const bool narrow = text.find("const u32 " + value + " = ") != string::npos;
      const auto operand = narrow ? "u64(" + value + ")" : value;
      Require(text.find("load_le<64>(s.x8,", write) != string::npos ||
              (value.starts_with("value") &&
               text.find("load_le<64>(" + operand + ",", write) != string::npos), text);
    }
  }
}

// Check the source form independently of the execution comparison: an
// observed GPR must be published, but need not be reloaded from state.
void CheckMemoryBindings(const char* cli) {
  cli_fixture::Workspace workspace;
  std::ofstream guest("guest.S");
  guest << ".text\n.global _start\n_start:\nmov x0,#0\nmov x8,#93\nsvc #0\n";
  guest << Function("chain", "add w0,w0,w1\neor x0,x0,x1\nstr x0,[x3]\n"
                             "sub x0,x0,#3\nadd x0,x0,x1\nret");
  for (const string branch : {"cbz", "cbnz"})
    guest << Function("diamond_" + branch,
                      branch + " x2,1f\nadd w0,w0,#1\nb 2f\n1: sub x0,x0,#1\n"
                               "2: eor x0,x0,x1\nstr x0,[x3]\nadd x0,x0,#3\nsub x0,x0,x1\nret");
  guest << Function("bypass", "add x0,x0,#7\ncbnz x2,1f\nstr x1,[x3]\n"
                              "1: sub x0,x0,#1\nadd x0,x0,x1\nret")
        << Function("reload", "str x1,[x3]\ncbnz x2,1f\nadd x0,x0,#1\nb 2f\n"
                              "1: ldr x0,[x3]\n2: sub x0,x0,#1\nadd x0,x0,x1\nret")
        << Function("after_loop", "mov x2,#3\n1: sub x2,x2,#1\ncbnz x2,1b\n"
                                  "mov x2,#7\nstr x2,[x3]\nret")
        << Function("inside_loop", "mov x2,#3\n1: sub x2,x2,#1\nstr x2,[x3]\n"
                                   "cbnz x2,1b\nmov x2,#7\nret");
  guest.close();
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 7, entries.dump());
  auto check = [&](unsigned index, std::initializer_list<const char*> expected) {
    const auto& entry = entries.at(index);
    Require(!entry.contains("scalar_projection"), entry.dump());
    const auto text = Read(fs::path("out") / entry.at("source").get<string>());
    size_t position = 0;
    for (const auto* token : expected) {
      position = text.find(token, position);
      Require(position != string::npos, text);
      ++position;
    }
    return text;
  };
  check(0, {"const u32 value1", "value2 = u64(value1) ^ input1;", "s.x0 = value2;",
            "s.store_le<64>(address3, value2,", "return value2 - 3ull + input1;"});
  for (unsigned index : {1u, 2u}) {
    const auto selection = index == 1
        ? "const u64 value4 = (input2 == 0) ? input0 - 1ull : u32(input0) + 1u;"
        : "const u64 value4 = (input2 != 0) ? input0 - 1ull : u32(input0) + 1u;";
    const auto text = check(index, {selection, "value5 = value4 ^ input1;", "s.x0 = value5;",
                                    "s.store_le<64>(address3, value5,", "return value5 + 3ull - input1;"});
    Require(text.find("value4 = ") == text.rfind("value4 = ") &&
            text.find("s.x0 = value4;") == string::npos, text);
  }
  check(3, {"value1 = input0 + 7ull;", "s.x0 = value1;", "s.store_le", "return value1 - 1ull + input1;"});
  const auto reload = check(4, {"field3.store_le(s, input1);", "value3 = input0 + 1ull;",
                                "value3 = field3.load_le(s);",
                                "return value3 - 1ull + input1;"});
  Require(reload.find("s.x0 = value3;") == string::npos, reload);
  check(5, {"u64 countdown1 = 3ull;", "--countdown1;", "while (countdown1 != 0);", "s.store_le"});
  check(6, {"value1 = value1 - 1ull;", "s.x2 = value1;", "s.store_le<64>(address3, value1,",
            "while (value1 != 0);", "s.x2 = 7ull;"});
}

struct DirectAddressCase {
  string setup, address;
  unsigned offset;
  std::uint64_t index;
};

void CompareDirectAddress(const DirectAddressCase& test, const char* cli, const char* compiler,
                          const string& state) {
  // In the indexed forms LDR must consume the old W2 before replacing X2.
  const string body = "sub sp,sp,#32\nadd x3,sp,#16\n" + test.setup +
                      "str x1," + test.address + "\nldr x2," + test.address + "\nadd sp,sp,#32\nret";
  std::ofstream("guest.S") << ".equ entry_x0, 41\n.equ store_case, 1\n.equ stack_store, 1\n"
                           << start << Function("outer", body);
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 1 && entries.at(0).at("id") == "function_0", entries.dump());
  const auto source = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  const auto base = source.find("const u64 value2 = s.sp + 16ull;\n  s.x3 = value2;");
  const auto store = source.find("s.store_le<64>(");
  const auto load = source.find("s.load_le<64>(");
  Require(store < load && load != string::npos, source);
  if (!test.setup.empty()) {
    const auto index = source.find("const u64 value3 = ");
    const auto publish = source.find("s.x2 = value3;");
    Require(base < index && index < publish && publish < store, source);
  }
  for (auto site : {store, load}) {
    const auto begin = source.find('(', site) + 1;
    const auto address = source.substr(begin, source.find(',', begin) - begin);
    if (test.setup.empty()) {
      Require(address == "stack_16_address", source);
    } else {
      Require(address.find("value2") != string::npos && address.find("value3") != string::npos &&
              address.find("s.x") == string::npos, source);
    }
  }

  std::ofstream host("host.cc");
  host << state << '\n' << source << R"(
int main() {
  RegisterState s;
  s.x0 = 41; s.x1 = 0x8877665544332211ull; s.x2 = 1; s.x30 = 0x400004;
  auto stored = s.memory;
  for (unsigned i = 0; i < 8; ++i) stored[)" << test.offset << R"( + i] = s.x1 >> (8 * i);
  for (int site : {0, 1}) {
    auto failed = s;
    failed.fault = site;
    try {
      function_0(failed);
      return 1;
    } catch (int error) {
      if (error != 1 || failed.accesses != unsigned(site + 1) || failed.last_stack ||
          !failed.last_tag_check || failed.memory != (site ? stored : s.memory) ||
          failed.sp != 96 || failed.x3 != 112 || failed.x0 != s.x0 || failed.x1 != s.x1 ||
          failed.x2 != )" << test.index << R"(ull || failed.x30 != s.x30) return 2;
    }
  }
  function_0(s);
  if (s.accesses != 2 || s.last_stack || !s.last_tag_check || s.memory != stored ||
      s.sp != 128 || s.x3 != 112 || s.x2 != s.x1 || s.x30 != 0x400004) return 3;
)";
  CompareHost(host, compiler, source);
}

void CompareReplacedIndex(const char* cli, const char* compiler, const string& state) {
  // W2 selects SP+24 until the load replaces X2 with -1, then SXTW selects SP+8.
  const string body = "sub sp,sp,#32\nadd x3,sp,#16\norr x2,x2,#0x100000000\n"
                      "str x0,[x3,w2,sxtw #3]\nldr x2,[x3,w2,sxtw #3]\n"
                      "str x1,[x3,w2,sxtw #3]\nadd sp,sp,#32\nret";
  std::ofstream("guest.S") << ".equ entry_x0, -1\n.equ store_case, 1\n.equ stack_store, 1\n"
                           << start << Function("outer", body);
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 1 && entries.at(0).at("id") == "function_0", entries.dump());
  const auto source = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  const auto first = source.find("s.store_le<64>(");
  const auto load = source.find("const u64 value5 = s.load_le<64>(");
  const auto publish = source.find(";\n  s.x2 = value5;", load);
  const auto last = source.rfind("s.store_le<64>(");
  Require(first < load && load < publish && publish == source.find(';', load) && publish < last, source);
  for (auto site : {first, load, last}) {
    const auto begin = source.find('(', site) + 1;
    const auto address = source.substr(begin, source.find(',', begin) - begin);
    Require(address.find("value2") != string::npos && address.find("s.x") == string::npos &&
            address.find(site == last ? "value5" : "value3") != string::npos, source);
  }

  std::ofstream host("host.cc");
  host << state << '\n' << source << R"(
int main() {
  RegisterState s;
  s.x0 = ~0ull; s.x1 = 0x8877665544332211ull; s.x2 = 1; s.x30 = 0x400004;
  auto expected = s.memory;
  for (unsigned i = 0; i < 8; ++i) expected[120 + i] = 0xff;
  for (int site : {0, 1, 2}) {
    auto failed = s;
    failed.fault = site;
    try {
      function_0(failed);
      return 1;
    } catch (int error) {
      if (error != 1 || failed.accesses != unsigned(site + 1) || failed.last_stack ||
          !failed.last_tag_check || failed.memory != (site ? expected : s.memory) ||
          failed.sp != 96 || failed.x3 != 112 || failed.x0 != s.x0 || failed.x1 != s.x1 ||
          failed.x2 != (site == 2 ? s.x0 : 0x100000001ull) || failed.x30 != s.x30) return 2;
    }
  }
  for (unsigned i = 0; i < 8; ++i) expected[104 + i] = s.x1 >> (8 * i);
  function_0(s);
  if (s.accesses != 3 || s.last_stack || !s.last_tag_check || s.memory != expected ||
      s.sp != 128 || s.x3 != 112 || s.x2 != s.x0 || s.x30 != 0x400004) return 3;
)";
  CompareHost(host, compiler, source);
}

struct ForwardedReadCase {
  bool indexed;
  unsigned load_bits, result_bits;
  string operations;
  std::uint64_t expected;
  unsigned input1 = 0, input2 = 0;
  unsigned index_use = 0;
  bool added_base = false;
};

void CompareForwardedRead(const ForwardedReadCase& test, const char* cli, const char* compiler,
                          const string& state) {
  const bool indexed = test.indexed;
  const bool word = test.load_bits == 32;
  const bool wide_index = test.index_use == 64;
  const string address = !indexed ? "[x3]" : word ? "[x3,w4,sxtw #2]" : "[x3,w4,sxtw #3]";
  const string load = (word ? "ldr w0," : "ldr x0,") + address;
  // W4 holds -2. Seed the same data at the scaled address for either access width.
  std::ofstream("guest.S") << ".equ entry_x0, 41\n.equ first_word, -2\n.equ address_case, 1\n"
                           << (test.added_base ? ".equ added_base, 1\n" : "")
                           << (wide_index ? ".equ wide_index, 1\n" : "")
                           << (!indexed ? "" : word ? ".equ forwarded_index, -8\n" :
                                                     ".equ forwarded_index, -16\n") << start
                           << Function("outer", "str x30,[sp,#-16]!\nbl wrapper\nldr x30,[sp],#16\nret")
                           << Function("wrapper", "b leaf")
                           << Function("leaf", load + "\n" + test.operations + "ret");
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 3 && entries[0].at("symbol") == "outer" &&
          entries[1].at("symbol") == "wrapper" && entries[2].at("symbol") == "leaf", entries.dump());
  auto source = [&](unsigned i) { return Read(fs::path("out") / entries[i].at("source").get<string>()); };
  const auto outer = source(0), wrapper = source(1), leaf = source(2);
  const string type = test.result_bits == 32 ? "u32 " : "u64 ";
  string parameter, argument, forwarded, caller_arguments, types;
  auto append = [&](const string& kind, const string& name, const string& reg) {
    parameter += ", const " + kind + " " + name;
    argument += ", " + (kind == "u64" ? reg : kind + "(" + reg + ")");
    forwarded += ", " + name;
    caller_arguments += ", " + (kind == "std::int32_t" ? kind + "(" + name + ")" : name);
    types += ", " + kind;
  };
  if (indexed) {
    const bool unsigned_word = test.index_use == 32 && leaf.find("const u32 index4") != string::npos;
    append(wide_index ? "u64" : unsigned_word ? "u32" : "std::int32_t", "index4", "s.x4");
  }
  if (test.input1) append(test.input1 == 64 ? "u64" : "u32", "input1", "s.x1");
  if (test.input2) append(test.input2 == 64 ? "u64" : "u32", "input2", "s.x2");
  const string signature = "(RegisterState& s, const u64 address3" + parameter + ") {";
  const string forward = "return read_2(s, address3" + forwarded + ");";
  const string prototype = "(RegisterState&, u64" + types + ");";
  Require(outer.find(type + "read_1" + prototype) != string::npos, outer);
  Require(wrapper.find(type + "read_2" + prototype) != string::npos, wrapper);
  const auto width = std::to_string(test.load_bits);
  const auto access = leaf.find(".load_le");
  if (leaf.find("GuestArray<") != string::npos) {
    Require(indexed && leaf.find("GuestArray<" + width + "> array3{address3};") < access &&
            leaf.find("array3[") < access && leaf.find("index4", leaf.find("array3[")) < access &&
            leaf.find("].load_le(s)") + 1 == access, leaf);
  } else {
    Require(leaf.find("s.load_le<" + width + ">(") < access, leaf);
  }
  const auto commit = leaf.find("s.x0 = read_2(s, s.x3" + argument + ");");
  Require(leaf.find(type + "read_2" + signature) < access && access < commit &&
          commit != string::npos && access == leaf.rfind(".load_le") &&
          leaf.find("s.x0 = ") == commit && leaf.rfind("s.x0 = ") == commit, leaf);
  if (!test.operations.empty()) {
    const auto begin = leaf.find(';', access);
    const auto end = leaf.find("void function_2(", begin);
    Require(begin < end && end < commit, leaf);
    const auto arithmetic = leaf.substr(begin, end - begin);
    Require(arithmetic.find("s.x") == string::npos, leaf);
    if (test.input1) Require(arithmetic.find("input1") != string::npos, leaf);
    if (test.input2) Require(arithmetic.find("input2") != string::npos, leaf);
    if (test.added_base) Require(arithmetic.find("address3") != string::npos, leaf);
    if (test.index_use) Require(arithmetic.find("index4") != string::npos, leaf);
  }
  Require(wrapper.find(type + "read_1" + signature) < wrapper.find(forward) &&
          wrapper.find(forward) != string::npos && wrapper.find("s.x30 = ") == string::npos &&
          wrapper.find("s.x0 = read_1(s, s.x3" + argument + ");") != string::npos, wrapper);
  const auto call = outer.find("const " + type + "result = read_1(s, address3" + caller_arguments + ");");
  const auto publish = outer.find("s.x0 = result;");
  Require(outer.find("s.x30 = ") < call && call < publish && publish < outer.rfind("s.x30 = ") &&
          outer.rfind("s.x30 = ") < outer.find("return result;") &&
          outer.find("return result;") != string::npos, outer);

  std::ofstream host("host.cc");
  host << state << '\n' << outer << '\n' << wrapper << '\n' << leaf << R"(
int main() {
  RegisterState s;
  s.sp = 96; s.x0 = 41; s.x1 = 1; s.x2 = 0; s.x3 = 112; s.x30 = 0x400004;
  s.write<64, false>(112, ~1ull, false, true);
  s.write<64, false>(120, ~2ull, false, true);
)";
  if (indexed)
    host << "  s.x4 = " << (wide_index ? "0x1fffffffeull" : "0xfffffffeu")
         << "; s.write<64, false>(" << (word ? 104 : 96)
         << ", ~3ull, false, true);\n";
  host << R"(
  const auto initial = s;
  auto saved = s.memory;
  for (unsigned i = 0; i < 8; ++i) saved[80 + i] = s.x30 >> (8 * i);
  const u64 link = )" << entries[0].at("va").get<std::uint64_t>() + 8 << R"(ull;
  // Fault separately at the caller's save, the forwarded load and the caller's restore.
  for (int site : {0, 1, 2}) {
    auto failed = initial;
    failed.fault = initial.accesses + site;
    try {
      function_0(failed);
      return 1;
    } catch (int error) {
      if (error != 1 || failed.accesses != initial.accesses + site + 1 ||
          failed.last_stack != (site != 1) || !failed.last_tag_check ||
          failed.memory != (site ? saved : initial.memory) || failed.sp != (site ? 80 : 96) ||
          failed.x30 != (site ? link : initial.x30) || failed.x1 != initial.x1 ||
          failed.x2 != initial.x2 || failed.x3 != initial.x3 || failed.x4 != initial.x4 ||
          failed.x0 != (site == 2 ? )" << test.expected << R"(ull : initial.x0))
        return 2;
    }
  }
  function_0(s);
  if (s.accesses != initial.accesses + 3 || s.memory != saved || s.sp != 96 ||
      s.x3 != initial.x3 || s.x4 != initial.x4 || s.x30 != initial.x30) return 3;
)";
  const auto bytes = CompareHost(host, compiler, outer + wrapper + leaf);
  const std::array<std::uint64_t, 6> regs{test.expected, 1, 0, 19, 29, 0x400004};
  Require(std::memcmp(bytes.data(), regs.data(), sizeof(regs)) == 0, outer);
}

void CompareStackReadCall(const char* cli, const char* compiler, const string& state) {
  // After the second allocation SP + 16 points to the saved link, not the stored input.
  std::ofstream("guest.S") << ".equ entry_x0, 41\n.equ store_case, 1\n.equ stack_store, 1\n"
                           << start
                           << Function("outer", "str x30,[sp,#-32]!\nstr x1,[sp,#16]\n"
                                                "add x3,sp,#16\nsub sp,sp,#16\nbl worker\n"
                                                "add sp,sp,#16\nadd x2,x0,#1\nldr x30,[sp],#32\nret")
                           << Function("worker", "ldr x0,[x3]\nret");
  const auto entries = ExportGuest(cli);
  Require(entries.size() == 2 && entries.at(0).at("symbol") == "outer" &&
          entries.at(1).at("symbol") == "worker", entries.dump());
  const auto outer = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  const auto worker = Read(fs::path("out") / entries.at(1).at("source").get<string>());
  const auto base = outer.find("const u64 value3 = s.sp + 16ull;\n  s.x3 = value3;");
  const auto move = outer.find("s.sp = ", base);
  const auto call = outer.find("read_1(s, value3);");
  Require(base < move && move < call && call != string::npos, outer);

  std::ofstream host("host.cc");
  host << state << '\n' << outer << '\n' << worker << R"(
int main() {
  RegisterState s;
  s.x0 = 41; s.x1 = 0x8877665544332211ull; s.x2 = 1; s.x30 = 0x400004;
  auto expected = s.memory;
  for (unsigned i = 0; i < 8; ++i) {
    expected[96 + i] = s.x30 >> (8 * i);
    expected[112 + i] = s.x1 >> (8 * i);
  }
  auto failed = s;
  failed.fault = 2;
  try {
    function_0(failed);
    return 1;
  } catch (int error) {
    if (error != 1 || failed.accesses != 3 || failed.last_stack || !failed.last_tag_check ||
        failed.memory != expected || failed.sp != 80 || failed.x3 != 112 ||
        failed.x0 != s.x0 || failed.x1 != s.x1 || failed.x2 != s.x2 ||
        failed.x30 != )" << entries.at(0).at("va").get<std::uint64_t>() + 20 << R"(ull) return 2;
  }
  function_0(s);
  if (s.accesses != 4 || s.memory != expected || s.sp != 128 || s.x3 != 112 ||
      s.x30 != 0x400004 || s.x0 != s.x1 || s.x2 != s.x1 + 1) return 3;
)";
  CompareHost(host, compiler, outer + worker);
}

void CompareStackStoreCall(bool byte, bool forwarded, const char* cli, const char* compiler,
                           const string& state) {
  // The saved link and the worker's destination occupy disjoint halves of the frame.
  std::ofstream("guest.S") << ".equ entry_x0, 41\n.equ store_case, 1\n.equ stack_store, 1\n"
                           << start
                           << Function("outer", "str x30,[sp,#-32]!\nadd x3,sp,#16\nbl worker\n"
                                                "ldr x30,[sp],#32\nret")
                           << (forwarded ? Function("worker", "b leaf") : "")
                           << Function(forwarded ? "leaf" : "worker",
                                       byte ? "strb w1,[x3,#3]\nret" : "str x1,[x3]\nret");
  const auto entries = ExportGuest(cli);
  Require(entries.size() == (forwarded ? 3u : 2u) && entries.at(0).at("symbol") == "outer" &&
          entries.at(1).at("symbol") == "worker", entries.dump());
  const auto outer = Read(fs::path("out") / entries.at(0).at("source").get<string>());
  const auto worker = Read(fs::path("out") / entries.at(1).at("source").get<string>());
  const string type = byte ? "std::uint8_t" : "u64";
  const string data = byte ? "std::uint8_t(s.x1)" : "s.x1";
  string leaf;
  if (forwarded) {
    Require(entries.at(2).at("symbol") == "leaf", entries.dump());
    leaf = Read(fs::path("out") / entries.at(2).at("source").get<string>());
    CheckStoreWrapper(worker, 1, ", const " + type + " input1", ", input1", ", " + data);
  }
  const auto declaration = outer.find("void write_1(RegisterState&, u64, const " + type + " input1);");
  const auto link = outer.find("s.x30 = ");
  const auto base = outer.find("const u64 value2 = s.sp + 16ull;\n  s.x3 = value2;");
  Require(base < link, outer);
  const string invoke = "write_1(s, value2, " + data + ");";
  const auto call = outer.find(invoke);
  Require(declaration < call && link < call && call != string::npos &&
          call == outer.rfind(invoke) && outer.find("function_1(s);") == string::npos, outer);

  std::ofstream host("host.cc");
  host << state << '\n' << outer << '\n' << worker << '\n' << leaf << R"(
int main() {
  RegisterState s;
  s.x0 = 41; s.x1 = 0x8877665544332211ull; s.x2 = 1; s.x30 = 0x400004;
  auto expected = s.memory;
  for (unsigned i = 0; i < 8; ++i) expected[96 + i] = s.x30 >> (8 * i);
  auto failed = s;
  failed.fault = s.accesses + 1;
  try {
    function_0(failed);
    return 1;
  } catch (int error) {
    if (error != 1 || failed.accesses != 2 || failed.last_stack || !failed.last_tag_check ||
        failed.memory != expected || failed.sp != 96 || failed.x3 != 112 ||
        failed.x0 != s.x0 || failed.x1 != s.x1 || failed.x2 != s.x2 ||
        failed.x30 != )" << entries.at(0).at("va").get<std::uint64_t>() + 12 << R"(ull) return 2;
  }
  for (unsigned i = 0; i < )" << (byte ? 1 : 8) << R"(; ++i)
    expected[)" << (byte ? 115 : 112) << R"( + i] = s.x1 >> (8 * i);
  function_0(s);
  if (s.accesses != 3 || s.memory != expected || s.sp != 128 ||
      s.x3 != 112 || s.x30 != 0x400004) return 3;
)";
  CompareHost(host, compiler, outer + worker + leaf);
}

std::size_t CompareStores(const char* cli, const char* compiler, const string& state, bool leaves_only) {
  // The low words match, but the full store must preserve the X2 arm's upper bits.
  const string store_diamond = "cbz x0,1f\nadd w2,w0,w1\nb 2f\n1: sub x2,x0,x1\n2:";
  const string selected = "(input0 == 0) ? input0 - input1 : u32(input0) + u32(input1)";
  const PreservedX0Case computed_stores[] = {
      {"add w2,w0,w1", -2, 0xffffffffull, 1},
      {store_diamond, -2, 0xffffffffull, 1, selected},
      {store_diamond, 0, ~0ull, 1, selected},
  };
  for (const auto& test : computed_stores) {
    cli_fixture::Workspace workspace;
    CompareComputedStore(test, cli, compiler, state);
  }
  const StoreCase stores[] = {
      {"str x1,[x3]", "u64", 8, 0, 112},
      {"strb w1,[x3]", "std::uint8_t", 1, 0, 112},
      {"strh w1,[x3]", "std::uint16_t", 2, 0, 112},
      {"str w1,[x3]", "u32", 4, 0, 112},
      {"str x1,[x3,x2,lsl #3]", "u64", 8, 64, 120},
      {"str w1,[x3,w2,uxtw #2]", "u32", 4, 32, 116},
      {"strh w1,[x3,w2,sxtw #1]", "std::uint16_t", 2, 32, 110},
      // X1 = 1 - 41 + 3. STRB narrows the memory write, never the fault-visible register.
      {"sub x1,x2,x0\nadd x1,x1,#3\nstrb w1,[x3,#3]", {}, 1, 0, 115, StoreValue::Expression, ~36ull},
      // X2 contributes all 64 bits to the result but only the low word to the address.
      {"add x1,x0,x2\nstr x1,[x3,w2,uxtw #3]", {}, 8, 32, 120, StoreValue::Expression, 0x10000002aull},
      {"str xzr,[x3]", {}, 8, 0, 112, StoreValue::Zero},
      {"str x2,[x3,w2,uxtw #3]", {}, 8, 32, 120, StoreValue::Index},
      {"strb w2,[x3,x2]", {}, 1, 64, 113, StoreValue::Index},
  };
  for (const auto& test : stores) {
    for (bool tail : {false, true}) {
      if (tail && leaves_only) continue;
      cli_fixture::Workspace workspace;
      CompareStore(test, tail, cli, compiler, state);
    }
  }
  const auto leaves = std::size(computed_stores) + std::size(stores);
  if (leaves_only) return leaves;
  for (bool taken : {false, true}) {
    cli_fixture::Workspace workspace;
    CompareSelectedStore(taken, cli, compiler, state);
  }
  for (bool byte : {false, true}) {
    for (bool forwarded : {false, true}) {
      cli_fixture::Workspace workspace;
      CompareStackStoreCall(byte, forwarded, cli, compiler, state);
    }
  }
  return leaves + std::size(stores) + 6 + CompareMemoryChains(true, cli, compiler, state);
}

}  // namespace

int main(int argc, char** argv) try {
  const bool leaves_only = argc == 5 && string(argv[4]) == "--leaves-only";
  const bool reads_only = argc == 5 && string(argv[4]) == "--reads-only";
  const bool stores_only = argc == 5 && string(argv[4]) == "--stores-only";
  const bool addresses_only = argc == 5 && string(argv[4]) == "--addresses-only";
  const bool forwarded_only = argc == 5 && string(argv[4]) == "--forwarded-reads-only";
  Require(argc == 4 || leaves_only || reads_only || stores_only || addresses_only || forwarded_only,
          "expected abcd, C++ compiler, state header and optional --leaves-only, --reads-only, "
          "--stores-only, --addresses-only or --forwarded-reads-only");
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           "qemu-aarch64"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "Missing " << tool << '\n';
      return 77;
    }
  }
  // Only bit zero survives the X2 join. Moving one shift from 31 to 32
  // makes the high half of X0 observable on the nonzero path.
  const string narrow_phi = "cbz x1,1f\nlsr x2,x0,#31\nb 2f\n1: lsr x2,x0,#30\n"
                            "2: and x0,x2,#1\nadd x2,x0,#1";
  const string wide_phi = "cbz x1,1f\nlsr x2,x0,#32\nb 2f\n1: lsr x2,x0,#30\n"
                          "2: and x0,x2,#1\nadd x2,x0,#1";
  // X1 must differ from one to expose a missing pair of parentheses in the product.
  const string prepare = "add x0,x0,#3\nadd x1,x1,#3";
  const string arms = "3: add x0,x0,x1\nb 2f\n1: sub x0,x0,x1\n2:";
  const string mixed_arms = "add w0,w0,#5\nb 2f\n1: sub x0,x0,x1\n2:";
  const string square_arms = "add x0,x0,x1\nmul x0,x0,x0\nb 2f\n1: sub x0,x0,x1\n2:";
  const string square_return = "  const u64 value2 = input0 + input1;\n  return value2 * value2;";
  const string square_join = "    const u64 value2 = input0 + input1;\n    value3 = value2 * value2;";
  const string square_x2 = "2: mul x0,x2,x2\nadd x2,x1,#1";
  const string guarded_square = "3: add x2,x0,x1\nb 2f\n1: sub x2,x0,x1\n" + square_x2;
  const string nested_square = "cbz x0,1f\nadd x2,x0,x1\nb 2f\n1: sub x2,x0,x1\n"
                               "2: mul x0,x2,x2\n3: add x2,x1,#1";
  const string published_square = "add x2,x0,x1\nb 2f\n1: sub x2,x0,x1\n2: mul x0,x2,x2";
  const string mixed_square = "sub w2,w0,#4\nb 2f\n1: sub x2,x0,x1\n2: mul x0,x2,x2";
  const string direct_call = "str x30,[sp,#-16]!\nbl worker\nldr x30,[sp],#16\nret";
  const string select_index = "cbz x0,1f\nmov w1,#1\nb 2f\n1: sub x1,x1,#1\n2: b worker";
  const string index_phi = "(input0 == 0) ? input1 - 1ull : 1u";
  const Case reads[] = {
      // X3 points into the harness frame, above the caller's saved link.
      {Kind::Address, direct_call, "ldr x0,[x3]", ~1ull, 1},
      {Kind::Address, "b worker", "ldr x0,[x3]", ~1ull, 1},
      // Seed 0xfe with zero upper bytes so a full-width or unsigned load gives 254.
      {Kind::SignedAddress, direct_call, "ldrsb x0,[x3]", ~1ull, 1},
      {Kind::IndexedAddress, direct_call, "ldr x0,[x3,x1,lsl #3]", ~2ull, 1},
      {Kind::IndexedAddress, "b worker", "ldr x0,[x3,x1,lsl #3]", ~2ull, 1},
      // UXTW ignores bit 32. SXTW treats the zero-extended W1 as a negative index.
      {Kind::UnsignedIndex, direct_call, "ldr x0,[x3,w1,uxtw #3]", ~2ull, 0x100000001ull},
      {Kind::UnsignedIndex, "b worker", "ldr x0,[x3,w1,uxtw #3]", ~2ull, 0x100000001ull},
      {Kind::SignedIndex, direct_call, "ldr x0,[x3,w1,sxtw #3]", ~3ull, 0xffffffffu},
      {Kind::SignedIndex, "b worker", "ldr x0,[x3,w1,sxtw #3]", ~3ull, 0xffffffffu},
      // Prepare X1 before the call. The worker consumes W1 but the fault exposes all of X1.
      {.kind = Kind::SignedIndex,
       .caller = "str x30,[sp,#-16]!\nadd x1,x1,#2\nbl worker\nldr x30,[sp],#16\nret",
       .worker = "ldr x0,[x3,w1,sxtw #3]", .x0 = ~2ull, .x1 = 0x100000001ull, .computed_index = true},
      {.kind = Kind::UnsignedIndex, .caller = "sub x1,x1,#1\nb worker",
       .worker = "ldr x0,[x3,w1,uxtw #3]", .x0 = ~1ull, .x1 = 0x100000000ull, .computed_index = true},
      {.kind = Kind::UnsignedIndex, .caller = select_index, .worker = "ldr x0,[x3,w1,uxtw #3]",
       .x0 = ~2ull, .x1 = 1, .entry_x0 = 41, .expected_phi = index_phi, .computed_index = true},
      {.kind = Kind::UnsignedIndex, .caller = select_index, .worker = "ldr x0,[x3,w1,uxtw #3]",
       .x0 = ~1ull, .x1 = 0x100000000ull, .entry_x0 = 0, .expected_phi = index_phi, .computed_index = true},
      // Incoming X3 points at the other word, so omitting the copy changes the load.
      {Kind::CopiedAddress, "str x30,[sp,#-16]!\nmov x3,x2\nbl worker\nldr x30,[sp],#16\nret",
       "ldr x0,[x3]", ~1ull, 1, 112},
      {Kind::CopiedAddress, "mov x3,x2\nb worker", "ldr x0,[x3]", ~1ull, 1, 112},
      {.kind = Kind::CopiedAddress, .caller = "mov x3,x2\nb worker", .worker = "ldr w0,[x3]",
       .x0 = 0xfffffffeu, .x1 = 1, .x2 = 112, .load_bits = 32},
      {.kind = Kind::Address, .caller = direct_call, .worker = "ldr w0,[x3]",
       .x0 = 0xfffffffeu, .x1 = 1, .load_bits = 32},
      {.kind = Kind::SignedAddress, .caller = "b worker", .worker = "ldrsb w0,[x3]",
       .x0 = 0xfffffffeu, .x1 = 1, .load_bits = 32},
  };
  const Case cases[] = {
      {Kind::Narrow, "sub x0,x0,#43", "sub w0,w0,#1", 0xfffffffd, 1},
      {Kind::Multiple, "add x0,x0,#3\nadd x1,x1,#4", "add x1,x0,x1\neor x0,x1,x0", 29, 49},
      // Both low halves are 65535. Their product must be evaluated in unsigned arithmetic.
      {Kind::HalfProduct, "sub x0,x0,#42\nsub x1,x1,#2",
       "mul w0,w0,w1\nand w0,w0,#65535", 1, 0xffffffffffffffffull},
      // The same high garbage crosses the byte boundary when the mask gains bit eight.
      {Kind::ByteProduct, "sub x0,x0,#169\nsub x1,x1,#4",
       "mul w0,w0,w1\nand w0,w0,#255", 128, 0xfffffffffffffffdull},
      {Kind::HalfProduct, "sub x0,x0,#169\nsub x1,x1,#4",
       "mul w0,w0,w1\nand w0,w0,#511", 384, 0xfffffffffffffffdull},
      // The low byte of 510 is -2 under SXTB.
      {Kind::SignedByte, "add x0,x0,#3\nadd x1,x1,#509", "add x0,x0,w1,sxtb", 42, 510},
      // The count is narrow but the high half of the shifted data reaches W0.
      {Kind::Shifted, "orr x0,x0,#0x100000000",
       "lsr x2,x0,x1\nadd w0,w2,#1\nadd w2,w0,#1", 0x80000015, 1, 0x80000016},
      // The external X8 read cancels. EON produces all ones, not zero.
      {Kind::Cancelled, "add x0,x0,#3",
       "eon x2,x8,x8\nadd x0,x2,x0\nadd x2,x0,#1", 43, 1, 44},
      // A cancelled self-read still needs a defined value in generated code.
      {Kind::EntryZero, "movz x2,#73",
       "lsl x2,x2,#32\nand x2,x2,#1\ncbz x1,1f\nadd x0,x2,#3\nret\n1: add x0,x2,#4", 3, 1, 0},
      {Kind::MutableZero, "movz x2,#73",
       "cbz x1,1f\nlsl x2,x2,#32\nand x2,x2,#1\nb 2f\n1: movz x2,#42\n2: add x0,x2,#3",
       3, 1, 0},
      // The two branch inputs differ only above W1.
      {Kind::NarrowPhi, "orr x0,x0,#0x180000000\nlsl x1,x1,#32", narrow_phi, 1, 0x100000000, 2},
      {Kind::NarrowPhi, "orr x0,x0,#0x180000000\nsub x1,x1,#1", narrow_phi, 0, 0, 1},
      {Kind::WidePhi, "orr x0,x0,#0x100000000\nlsl x1,x1,#32", wide_phi, 1, 0x100000000, 2},
      {Kind::WidePhi, "orr x0,x0,#0x100000000\nsub x1,x1,#1", wide_phi, 0, 0, 1},
      // Only the low half of the wide sum reaches either output. X1 stays observable.
      {Kind::NarrowSum, "orr x0,x0,#0x100000000\norr x1,x1,#0x100000000",
       "add x2,x0,x1\nadd w0,w2,#1\nadd w2,w0,#1", 43, 0x100000001, 44},
      {Kind::Join, "add x1,x1,#2\ncbz x1,1f\nsub w0,w0,#43\nb 2f\n1: sub x0,x0,#43\n2:",
       "eor x0,x0,x1", 0xfffffffd, 3},
      {Kind::Join, "add x1,x1,#2\ncbnz x1,1f\nsub w0,w0,#43\nb 2f\n1: sub x0,x0,#43\n2:",
       "eor x0,x0,x1", 0xfffffffffffffffd, 3},
      // The leaf observes only bit zero. Its wrapper selects bit 31 or 32 of the input.
      {Kind::NarrowWrapper, "orr x0,x0,#0x100000000", "lsr x0,x0,#31", 0, 1},
      {Kind::NarrowWrapper, "orr x0,x0,#0x180000000", "lsr x0,x0,#31", 1, 1},
      {Kind::WideWrapper, "orr x0,x0,#0x100000000", "lsr x0,x0,#32", 1, 1},
      {Kind::WideWrapper, "orr x0,x0,#0x200000000", "lsr x0,x0,#32", 0, 1},
      // Bits 30 through 32 are set. Each mask reaches bit 31, then bit 32.
      {Kind::NarrowWrapper, "orr x0,x0,#0x1c0000000", "lsr x0,x0,#27", 24, 1, 0, {}, 41, 31},
      {Kind::WideWrapper, "orr x0,x0,#0x1c0000000", "lsr x0,x0,#28", 28, 1, 0, {}, 41, 31},
      {Kind::NarrowWrapper, "orr x0,x0,#0x1c0000000", "lsr x0,x0,#19", 6144, 1, 0, {}, 41, 8191},
      {Kind::WideWrapper, "orr x0,x0,#0x1c0000000", "lsr x0,x0,#20", 7168, 1, 0, {}, 41, 8191},
      // The second output depends only on the masked result, so the same widths apply.
      {Kind::NarrowMultiWrapper, "orr x0,x0,#0x100000000", "lsr x0,x0,#31", 0, 1},
      {Kind::NarrowMultiWrapper, "orr x0,x0,#0x180000000", "lsr x0,x0,#31", 1, 2},
      {Kind::WideMultiWrapper, "orr x0,x0,#0x100000000", "lsr x0,x0,#32", 1, 2},
      {Kind::WideMultiWrapper, "orr x0,x0,#0x200000000", "lsr x0,x0,#32", 0, 1},
      {Kind::NarrowMultiWrapper, "orr x0,x0,#0x1c0000000", "lsr x0,x0,#27",
       24, 25, 0, {}, 41, 31},
      {Kind::WideMultiWrapper, "orr x0,x0,#0x1c0000000", "lsr x0,x0,#28",
       28, 29, 0, {}, 41, 31},
      {Kind::NarrowMultiWrapper, "orr x0,x0,#0x1c0000000", "lsr x0,x0,#19",
       6144, 6145, 0, {}, 41, 8191},
      {Kind::WideMultiWrapper, "orr x0,x0,#0x1c0000000", "lsr x0,x0,#20",
       7168, 7169, 0, {}, 41, 8191},
      // The incoming X1 contributes bit 32 to output1 regardless of the width of input0.
      {Kind::NarrowMultiWrapper, "orr x0,x0,#0x1c0000000\norr x1,x1,#0x100000000",
       "lsr x0,x0,#27", 24, 0x100000019, 0, {}, 41, 31, true},
      {Kind::WideMultiWrapper, "orr x0,x0,#0x1c0000000\norr x1,x1,#0x100000000",
       "lsr x0,x0,#28", 28, 0x10000001d, 0, {}, 41, 31, true},
      {Kind::Expression, prepare, "add x0,x0,x1\nsub x0,x0,#3", 45, 4, 0,
       "return input0 + input1 - 3ull;"},
      {Kind::Expression, prepare, "add x0,x0,x1\nmul x0,x0,x1", 192, 4, 0,
       "return (input0 + input1) * input1;"},
      {Kind::Expression, prepare, "add x0,x0,x1\nsub x0,x1,x0", 0xffffffffffffffd4, 4, 0,
       "return input1 - (input0 + input1);"},
      {Kind::NarrowExpression, prepare, "sub w0,w1,w0\nmul w0,w0,w1", 0xffffff60, 4, 0,
       "return (input1 - input0) * input1;"},
      {Kind::Expression, prepare, "eor x0,x0,x1\nand x0,x0,x1", 0, 4, 0,
       "return (input0 ^ input1) & input1;"},
      {Kind::Expression, prepare,
       "add x0,x0,x1\nsub x0,x0,#3\nadd x0,x0,x1\nmul x0,x0,x1", 196, 4, 0,
       "return (input0 + input1 - 3ull + input1) * input1;"},
      {Kind::Expression, prepare,
       "mul x0,x0,x1\nmul x0,x0,x1\nmul x0,x0,x1\nadd x0,x0,x1", 2820, 4, 0,
       "return input0 * input1 * input1 * input1 + input1;"},
      {Kind::Expression, prepare, "eor x0,x0,x1\neor x0,x0,#1\neor x0,x0,#2", 43, 4, 0,
       "return input0 ^ input1 ^ 1ull ^ 2ull;"},
      // With X1 set to four, CBZ executes the update and CBNZ preserves the incoming X0.
      {Kind::Expression, prepare, "cbz x1,1f\nadd x0,x0,#5\n1:", 49, 4, 0,
       "return (input1 == 0) ? input0 : input0 + 5ull;"},
      {Kind::Expression, prepare, "cbnz x1,1f\nadd x0,x0,#5\n1:", 44, 4, 0,
       "return (input1 != 0) ? input0 : input0 + 5ull;"},
      {Kind::Expression, prepare, "cbz x1,1f\nadd x0,x0,x1\nsub x0,x0,#3\n1:", 45, 4, 0,
       "return (input1 == 0) ? input0 : input0 + input1 - 3ull;"},
      {Kind::Expression, prepare, "cbnz x1,1f\nadd x0,x0,x1\nsub x0,x0,#3\n1:", 44, 4, 0,
       "return (input1 != 0) ? input0 : input0 + input1 - 3ull;"},
      {Kind::Expression, prepare, "cbz x1,1f\nadd x0,x0,x1\nmul x0,x0,x1\n1:", 192, 4, 0,
       "return (input1 == 0) ? input0 : (input0 + input1) * input1;"},
      {Kind::Expression, prepare, "cbnz x1,1f\nadd x0,x0,x1\nmul x0,x0,x1\n1:", 44, 4, 0,
       "return (input1 != 0) ? input0 : (input0 + input1) * input1;"},
      // X0 starts at -5 and reaches the worker as -2. W0 wraps to 3,
      // but the bypass must also preserve the upper 32 bits.
      {Kind::Expression, prepare, "cbz x1,1f\nadd w0,w0,#5\n1:", 3, 4, 0,
       "return (input1 == 0) ? input0 : u32(input0) + 5u;", -5},
      {Kind::Expression, prepare, "cbnz x1,1f\nadd w0,w0,#5\n1:", 0xfffffffffffffffeull, 4, 0,
       "return (input1 != 0) ? input0 : u32(input0) + 5u;", -5},
      // Both arms define X0 before the shared return.
      {Kind::Expression, prepare,
       "cbnz x0,1f\nsub x0,x0,x1\nb 2f\n1: add x0,x0,x1\n2:", 48, 4, 0,
       "return (input0 != 0) ? input0 + input1 : input0 - input1;"},
      {Kind::Expression, prepare,
       "cbz x1,1f\nadd x0,x0,x1\nb 2f\n1: sub x0,x0,x1\n2:", 48, 4, 0,
       "return (input1 == 0) ? input0 - input1 : input0 + input1;"},
      {Kind::Expression, prepare,
       "cbnz x1,1f\nadd x0,x0,x1\nb 2f\n1: sub x0,x0,x1\n2:", 40, 4, 0,
       "return (input1 != 0) ? input0 - input1 : input0 + input1;"},
      {Kind::Expression, prepare,
       "cbz x1,1f\nadd x0,x0,x1\nmul x0,x0,x1\nb 2f\n1: sub x0,x0,x1\n2:", 192, 4, 0,
       "return (input1 == 0) ? input0 - input1 : (input0 + input1) * input1;"},
      {Kind::Expression, prepare,
       "cbnz x1,1f\nadd x0,x0,x1\nmul x0,x0,x1\nb 2f\n1: sub x0,x0,x1\n2:", 40, 4, 0,
       "return (input1 != 0) ? input0 - input1 : (input0 + input1) * input1;"},
      // The first branch can select either arm without evaluating the second condition.
      {Kind::Expression, prepare, "cbz x1,1f\ncbz x0,1f\n" + arms, 48, 4, 0,
       "return ((input1 == 0) || (input0 == 0)) ? input0 - input1 : input0 + input1;"},
      {Kind::Expression, prepare, "cbnz x1,1f\ncbnz x0,1f\n" + arms, 40, 4, 0,
       "return ((input1 != 0) || (input0 != 0)) ? input0 - input1 : input0 + input1;"},
      {Kind::Expression, prepare, "cbz x1,3f\ncbnz x0,1f\n" + arms, 40, 4, 0,
       "return ((input1 != 0) && (input0 != 0)) ? input0 - input1 : input0 + input1;"},
      {Kind::Expression, prepare, "cbnz x1,3f\ncbnz x0,1f\n" + arms, 48, 4, 0,
       "return ((input1 == 0) && (input0 != 0)) ? input0 - input1 : input0 + input1;"},
      // The last condition is true for X1 = 4, but the first branch bypasses the whole OR.
      {Kind::Expression, prepare, "cbnz w1,3f\ncbz x0,1f\ncbnz x1,1f\n" + arms, 48, 4, 0,
       "return ((u32(input1) == 0) && ((input0 == 0) || (input1 != 0))) ? "
       "input0 - input1 : input0 + input1;"},
      // Keep the selected value available to the shared suffix, including repeated reads.
      {Kind::Expression, prepare, "cbz x1,1f\n" + arms + "\nmul x0,x0,x1", 192, 4, 0,
       "const u64 value2 = (input1 == 0) ? input0 - input1 : input0 + input1;\n"
       "  return value2 * input1;"},
      {Kind::Expression, prepare, "cbnz x1,1f\n" + arms + "\nmul x0,x0,x1", 160, 4, 0,
       "const u64 value2 = (input1 != 0) ? input0 - input1 : input0 + input1;\n"
       "  return value2 * input1;"},
      {Kind::Expression, prepare, "cbz x1,1f\n" + arms + "\nadd x0,x0,x0", 96, 4, 0,
       "const u64 value2 = (input1 == 0) ? input0 - input1 : input0 + input1;\n"
       "  return value2 + value2;"},
      {Kind::Expression, prepare, "cbz x1,1f\n" + arms + "\nsub x0,x1,x0\nadd x0,x0,x0",
       0xffffffffffffffa8, 4, 0,
       "const u64 value2 = (input1 == 0) ? input0 - input1 : input0 + input1;\n"
       "  const u64 value5 = input1 - value2;\n"
       "  return value5 + value5;"},
      {Kind::Expression, prepare,
       "cbnz x1,1f\n" + arms + "\nadd x0,x0,x1\nsub x0,x0,#3\nmul x0,x0,x1", 164, 4, 0,
       "const u64 value2 = (input1 != 0) ? input0 - input1 : input0 + input1;\n"
       "  return (value2 + input1 - 3ull) * input1;"},
      // The shared subtraction reads the selected value on its right.
      {Kind::Expression, prepare, "cbz x1,1f\nadd w0,w0,#5\n1: sub x0,x1,x0", 1, 4, 0,
       "const u64 value2 = (input1 == 0) ? input0 : u32(input0) + 5u;\n"
       "  return input1 - value2;", -5},
      {Kind::Expression, prepare, "cbnz x1,1f\nadd w0,w0,#5\n1: sub x0,x1,x0", 6, 4, 0,
       "const u64 value2 = (input1 != 0) ? input0 : u32(input0) + 5u;\n"
       "  return input1 - value2;", -5},
      // The bypass carries the original X0 into the shared multiply.
      {Kind::Expression, prepare, "cbz x1,1f\nadd x0,x0,x1\n1: mul x0,x0,x1", 192, 4, 0,
       "const u64 value2 = (input1 == 0) ? input0 : input0 + input1;\n"
       "  return value2 * input1;"},
      {Kind::Expression, prepare, "cbnz x1,1f\nadd x0,x0,x1\n1: mul x0,x0,x1", 176, 4, 0,
       "const u64 value2 = (input1 != 0) ? input0 : input0 + input1;\n"
       "  return value2 * input1;"},
      {Kind::Expression, prepare, "cbz x1,1f\nadd x0,x0,x1\n1: mul x0,x0,x0", 2304, 4, 0,
       "const u64 value2 = (input1 == 0) ? input0 : input0 + input1;\n"
       "  return value2 * value2;"},
      {Kind::Expression, prepare, "cbnz x1,1f\nadd x0,x0,x1\n1: mul x0,x0,x0", 1936, 4, 0,
       "const u64 value2 = (input1 != 0) ? input0 : input0 + input1;\n"
       "  return value2 * value2;"},
      // At worker entry X0 is -2. The W arm wraps to 3, while the X arm retains -6.
      {Kind::Expression, prepare, "cbz x1,1f\n" + mixed_arms, 3, 4, 0,
       "return (input1 == 0) ? input0 - input1 : u32(input0) + 5u;", -5},
      {Kind::Expression, prepare, "cbnz x1,1f\n" + mixed_arms, 0xfffffffffffffffaull, 4, 0,
       "return (input1 != 0) ? input0 - input1 : u32(input0) + 5u;", -5},
      {Kind::Expression, prepare, "cbz x1,1f\n" + mixed_arms + "\nmul x0,x0,x1", 12, 4, 0,
       "const u64 value4 = (input1 == 0) ? input0 - input1 : u32(input0) + 5u;\n"
       "  return value4 * input1;", -5},
      {Kind::Expression, prepare, "cbnz x1,1f\n" + mixed_arms + "\nmul x0,x0,x1",
       0xffffffffffffffe8ull, 4, 0,
       "const u64 value4 = (input1 != 0) ? input0 - input1 : u32(input0) + 5u;\n"
       "  return value4 * input1;", -5},
      // Reverse the widths so the branch target must zero-extend a W result with bit 31 set.
      {Kind::Expression, prepare, "cbnz x1,1f\nadd x0,x0,x1\nb 2f\n1: sub w0,w0,#4\n2:",
       0xfffffffa, 4, 0, "return (input1 != 0) ? u32(input0) - 4u : input0 + input1;", -5},
      {Kind::Expression, prepare,
       "cbnz x1,1f\nadd x0,x0,x1\nb 2f\n1: sub w0,w0,#4\n2: mul x0,x0,x1", 0x3ffffffe8, 4, 0,
       "const u64 value2 = (input1 != 0) ? u32(input0) - 4u : input0 + input1;\n"
       "  return value2 * input1;", -5},
      // Keep the local on the taken path even when both of its uses feed a chain.
      {Kind::Expression, prepare,
       "cbnz x1,1f\nsub x0,x0,x1\nb 2f\n1: add x0,x0,x1\nmul x0,x0,x0\nadd x0,x0,x1\n2:",
       2308, 4, 0, "  if (input1 != 0) {\n    const u64 value4 = input0 + input1;\n"
                   "    return value4 * value4 + input1;\n  }\n  return input0 - input1;"},
      {Kind::Expression, prepare, "cbz x1,1f\nadd x0,x0,x1\nmul x0,x0,x0\n1:", 2304, 4, 0,
       "  if (input1 == 0) {\n    return input0;\n  }\n" + square_return},
      // The sum is read twice only on the fallthrough arm.
      {Kind::Expression, prepare, "cbz x1,1f\n" + square_arms, 2304, 4, 0, square_return},
      {Kind::Expression, prepare, "cbnz x1,1f\n" + square_arms, 40, 4, 0, square_return},
      {Kind::Expression, prepare, "cbz x1,1f\n" + square_arms + "\nadd x0,x0,x1",
       2308, 4, 0, square_join},
      {Kind::Expression, prepare, "cbnz x1,1f\n" + square_arms + "\nadd x0,x0,x1",
       44, 4, 0, square_join},
      {Kind::Private, prepare, "add x2,x0,x1\nmul x0,x2,x2\nsub x2,x1,#1",
       2304, 4, 3, "value1 * value1;"},
      {Kind::Private, prepare, "add x2,x0,x1\nsub x0,x2,x1\nadd x2,x1,#1",
       44, 4, 5, "input0 + input1 - input1;"},
      // A NOP between definition and use must preserve operand grouping.
      {Kind::Expression, prepare, "add x0,x0,x1\nnop\nmul x0,x0,x1", 192, 4, 0,
       "return (input0 + input1) * input1;"},
      {Kind::Expression, prepare, "add x0,x0,x1\nnop\nsub x0,x1,x0", 0xffffffffffffffd4, 4, 0,
       "return input1 - (input0 + input1);"},
      {Kind::Expression, prepare,
       "add x0,x0,x1\nnop\nsub x0,x0,#3\nnop\nadd x0,x0,x1\nnop\nmul x0,x0,x1", 196, 4, 0,
       "return (input0 + input1 - 3ull + input1) * input1;"},
      // The intervening X0 write dies before the private X2 sum is consumed.
      {Kind::Private, prepare, "add x2,x0,x1\nadd x0,x1,x1\nsub x0,x2,x1\nadd x2,x1,#1",
       44, 4, 5, "input0 + input1 - input1;"},
      // A physical join may begin with an elided site. Both uses still read the Phi.
      {Kind::Expression, prepare, "cbz x1,1f\nadd x0,x0,x1\nnop\n1: nop\nmul x0,x0,x0\nnop",
       2304, 4, 0, "const u64 value2 = (input1 == 0) ? input0 : input0 + input1;\n"
                   "  return value2 * value2;"},
      {Kind::Expression, prepare,
       "cbnz x1,1f\nadd w0,w0,#5\nnop\nb 2f\n1: nop\nsub x0,x0,x1\nnop\n2: nop\nmul x0,x0,x1",
       0xffffffffffffffe8ull, 4, 0,
       "const u64 value6 = (input1 != 0) ? input0 - input1 : u32(input0) + 5u;\n"
       "  return value6 * input1;", -5},
      // A NOP can separate the sum from its use inside an arm or after the join.
      {Kind::Expression, prepare,
       "cbz x1,1f\nadd x0,x0,x1\nnop\nmul x0,x0,x1\nb 2f\n1: sub x0,x0,x1\n2:", 192, 4, 0,
       "return (input1 == 0) ? input0 - input1 : (input0 + input1) * input1;"},
      {Kind::Expression, prepare,
       "cbz x1,1f\n" + arms + "\nadd x0,x0,x1\nnop\nmul x0,x0,x1", 208, 4, 0,
       "const u64 value2 = (input1 == 0) ? input0 - input1 : input0 + input1;\n"
       "  return (value2 + input1) * input1;"},
      {Kind::Expression, prepare,
       "cbnz x1,1f\n" + arms + "\nadd x0,x0,x1\nnop\nsub x0,x1,x0", 0xffffffffffffffd8, 4, 0,
       "const u64 value2 = (input1 != 0) ? input0 - input1 : input0 + input1;\n"
       "  return input1 - (value2 + input1);"},
      // A NOP-only suffix still permits a direct conditional return.
      {Kind::Expression, prepare, "cbz x1,1f\n" + arms + "\nnop", 48, 4, 0,
       "return (input1 == 0) ? input0 - input1 : input0 + input1;"},
      {Kind::Expression, prepare, "cbnz x1,1f\nadd x0,x0,x1\n1: nop", 44, 4, 0,
       "return (input1 != 0) ? input0 : input0 + input1;"},
      // An explicit NOP arm carries the entry value on either edge.
      {Kind::Expression, prepare, "cbnz x1,1f\nadd x0,x0,x1\nb 2f\n1: nop\n2:", 44, 4, 0,
       "return (input1 != 0) ? input0 : input0 + input1;"},
      {Kind::Expression, prepare, "cbz x1,1f\nnop\nb 2f\n1: add x0,x0,x1\n2:", 44, 4, 0,
       "return (input1 == 0) ? input0 + input1 : input0;"},
      // The joined value takes its name from the physical ADD site.
      {Kind::Expression, prepare,
       "cbz x1,1f\nadd x0,x0,x1\nb 2f\n1: nop\n2: mul x0,x0,x1", 192, 4, 0,
       "const u64 value2 = (input1 == 0) ? input0 : input0 + input1;\n"
       "  return value2 * input1;"},
      {Kind::Expression, prepare,
       "cbnz x1,1f\nnop\nb 2f\n1: add x0,x0,x1\n2: mul x0,x0,x1", 192, 4, 0,
       "const u64 value4 = (input1 != 0) ? input0 + input1 : input0;\n"
       "  return value4 * input1;"},
      // The middle commutative operation reads the preceding result on its right.
      {Kind::Expression, prepare, "add x0,x0,x1\nadd x0,x1,x0\nsub x0,x0,x1", 48, 4, 0,
       "return input0 + input1 + input1 - input1;"},
      {Kind::NarrowExpression, prepare, "sub w0,w0,#50\nadd w0,w1,w0\nsub w0,w0,#1",
       0xfffffffd, 4, 0, "return input0 - 50u + input1 - 1u;"},
      {Kind::Expression, prepare, "eor x0,x0,#1\neor x0,x1,x0\neor x0,x0,#2", 43, 4, 0,
       "return input0 ^ 1ull ^ input1 ^ 2ull;"},
      {Kind::NarrowExpression, prepare, "mul w0,w0,w1\nmul w0,w1,w0\nadd w0,w0,w1", 708, 4, 0,
       "return input0 * input1 * input1 + input1;"},
      {Kind::Private, prepare, "add x2,x0,x1\nadd x0,x1,x2\nsub x0,x0,#3\nadd x2,x1,#1",
       49, 4, 5, "input0 + input1 + input1 - 3ull;"},
      // Select either variable shift with a full-width branch input.
      {Kind::Expression, prepare,
       "cbz x1,1f\nlsl x0,x0,x1\nb 2f\n1: lsr x0,x0,x1\n2:", 704, 4, 0,
       "return (input1 == 0) ? input0 >> (input1 & 63) : input0 << (input1 & 63);"},
      {Kind::Expression, prepare,
       "cbnz x1,1f\nlsl x0,x0,x1\nb 2f\n1: lsr x0,x0,x1\n2:", 2, 4, 0,
       "return (input1 != 0) ? input0 >> (input1 & 63) : input0 << (input1 & 63);"},
      // Starting at -2 distinguishes sign extension from rotation.
      {Kind::NarrowExpression, prepare,
       "cbz w1,1f\nasr w0,w0,w1\nb 2f\n1: ror w0,w0,w1\n2:", 0xffffffff, 4, 0,
       "return (input1 == 0) ? std::rotr(input0, int(input1 & 31)) : u32(int(input0) >> (input1 & 31));", -5},
      {Kind::NarrowExpression, prepare,
       "cbnz w1,1f\nasr w0,w0,w1\nb 2f\n1: ror w0,w0,w1\n2:", 0xefffffff, 4, 0,
       "return (input1 != 0) ? std::rotr(input0, int(input1 & 31)) : u32(int(input0) >> (input1 & 31));", -5},
      {Kind::Expression, prepare, "cbz x1,1f\n" + arms + "\nror x0,x0,x1", 3, 4, 0,
       "const u64 value2 = (input1 == 0) ? input0 - input1 : input0 + input1;\n"
       "  return std::rotr(value2, int(input1 & 63));"},
      {Kind::Expression, prepare, "cbnz x1,1f\n" + arms + "\nasr x0,x0,x1",
       0xffffffffffffffffull, 4, 0,
       "const u64 value2 = (input1 != 0) ? input0 - input1 : input0 + input1;\n"
       "  return u64(static_cast<long long>(value2) >> (input1 & 63));", -5},
      {Kind::Expression, prepare, "lsr x0,x0,x1\nadd x0,x0,x1", 6, 4, 0,
       "return (input0 >> (input1 & 63)) + input1;"},
      {Kind::NarrowExpression, prepare, "add w0,w0,w1\nlsl w0,w0,w1", 768, 4, 0,
       "return (input0 + input1) << (input1 & 31);"},
      {Kind::WordCount, prepare, "add w0,w0,w1\nlsl w0,w1,w0", 262144, 4, 0,
       "return input1 << ((input0 + input1) & 31);"},
      // The first full-width definition names the private X2 join. Only the later X2 escapes.
      {Kind::Private, prepare, "cbz x1,1f\nadd x2,x0,x1\nb 2f\n1: sub x2,x0,x1\n" + square_x2,
       2304, 4, 5, "value2 * value2;", 41, 1, false,
       "const u64 value2 = (input1 == 0) ? input0 - input1 : input0 + input1;"},
      {Kind::Private, prepare, "cbnz x1,1f\nadd x2,x0,x1\nb 2f\n1: sub x2,x0,x1\n" + square_x2,
       1600, 4, 5, "value2 * value2;", 41, 1, false,
       "const u64 value2 = (input1 != 0) ? input0 - input1 : input0 + input1;"},
      {Kind::Private, prepare,
       "cbnz x1,1f\nnop\nadd x2,x0,x1\nb 2f\n1: sub x2,x0,x1\nnop\n" + square_x2,
       1600, 4, 5, "value3 * value3;", 41, 1, false,
       "const u64 value3 = (input1 != 0) ? input0 - input1 : input0 + input1;"},
      {Kind::Private, prepare,
       "cbz x1,1f\nadd x2,x0,x1\nsub x2,x2,#3\nb 2f\n1: sub x2,x0,x1\n" + square_x2,
       2025, 4, 5, "value3 * value3;", 41, 1, false,
       "const u64 value3 = (input1 == 0) ? input0 - input1 : input0 + input1 - 3ull;"},
      // Short-circuit heads select a private X2 before the shared square.
      {Kind::Private, prepare, "cbz x1,1f\ncbz x0,1f\n" + guarded_square,
       2304, 4, 5, "value3 * value3;", 41, 1, false,
       "const u64 value3 = ((input1 == 0) || (input0 == 0)) ? input0 - input1 : input0 + input1;"},
      {Kind::Private, prepare, "cbnz x1,1f\ncbnz x0,1f\n" + guarded_square,
       1600, 4, 5, "value3 * value3;", 41, 1, false,
       "const u64 value3 = ((input1 != 0) || (input0 != 0)) ? input0 - input1 : input0 + input1;"},
      {Kind::Private, prepare, "cbz x1,3f\ncbnz x0,1f\n" + guarded_square,
       1600, 4, 5, "value3 * value3;", 41, 1, false,
       "const u64 value3 = ((input1 != 0) && (input0 != 0)) ? input0 - input1 : input0 + input1;"},
      {Kind::Private, prepare, "cbnz x1,3f\ncbnz x0,1f\n" + guarded_square,
       2304, 4, 5, "value3 * value3;", 41, 1, false,
       "const u64 value3 = ((input1 == 0) && (input0 != 0)) ? input0 - input1 : input0 + input1;"},
      {Kind::Private, prepare, "cbnz w1,3f\ncbz x0,1f\ncbnz x1,1f\n" + guarded_square,
       2304, 4, 5, "value4 * value4;", 41, 1, false,
       "const u64 value4 = ((u32(input1) == 0) && ((input0 == 0) || (input1 != 0))) ? "
       "input0 - input1 : input0 + input1;"},
      {Kind::Private, prepare, "cbz w1,3f\ncbz x0,1f\ncbnz x1,1f\n" + guarded_square,
       1600, 4, 5, "value4 * value4;", 41, 1, false,
       "const u64 value4 = ((u32(input1) != 0) && ((input0 == 0) || (input1 != 0))) ? "
       "input0 - input1 : input0 + input1;"},
      // The outer guard may skip the entire square while still publishing X2.
      {Kind::Private, prepare, "cbz x1,3f\n" + nested_square,
       2304, 4, 5, "value3 * value3;", 41, 1, false,
       "const u64 value3 = (result == 0) ? result - input1 : result + input1;"},
      {Kind::Private, prepare, "cbnz x1,3f\n" + nested_square,
       44, 4, 5, "value3 * value3;", 41, 1, false,
       "const u64 value3 = (result == 0) ? result - input1 : result + input1;"},
      // Overwritten writes occupy instruction slots but cannot name the X2 join.
      {Kind::Private, prepare,
       "cbz x1,1f\nmov x2,#7\nadd x2,x0,x1\nb 2f\n1: sub x2,x0,x1\n" + square_x2,
       2304, 4, 5, "value3 * value3;", 41, 1, false,
       "const u64 value3 = (input1 == 0) ? input0 - input1 : input0 + input1;"},
      {Kind::Private, prepare,
       "cbnz x1,1f\nadd x2,x0,x1\nb 2f\n1: add x2,x0,x1\nsub x2,x0,x1\n" + square_x2,
       1600, 4, 5, "value2 * value2;", 41, 1, false,
       "const u64 value2 = (input1 != 0) ? input0 - input1 : input0 + input1;"},
      // The live X write owns a mixed-width join even when a dead X write precedes W2.
      {Kind::Private, prepare,
       "cbz x1,1f\nmov x2,#7\nadd w2,w0,#5\nb 2f\n1: sub x2,x0,x1\n" + square_x2,
       9, 4, 5, "value5 * value5;", -5, 1, false,
       "const u64 value5 = (input1 == 0) ? input0 - input1 : u32(input0) + 5u;"},
      {Kind::Private, prepare,
       "cbnz x1,1f\nadd w2,w0,#5\nb 2f\n1: mov x2,#7\nsub x2,x0,x1\n" + square_x2,
       36, 4, 5, "value5 * value5;", -5, 1, false,
       "const u64 value5 = (input1 != 0) ? input0 - input1 : u32(input0) + 5u;"},
      {Kind::Private, prepare,
       "cbnz x1,1f\nmov x2,#7\nadd x2,x0,x1\nb 2f\n1: add x2,x0,x1\nsub w2,w0,#4\n" +
           square_x2,
       0xfffffff400000024ull, 4, 5, "value3 * value3;", -5, 1, false,
       "const u64 value3 = (input1 != 0) ? u32(input0) - 4u : input0 + input1;"},
      // The same joined value feeds the square and the observable X2 output.
      {Kind::Private, prepare, "cbz x1,1f\n" + published_square,
       2304, 4, 48, "local2 * local2;", 41, 1, false,
       "const u64 local2 = (input1 == 0) ? input0 - input1 : input0 + input1;"},
      {Kind::Private, prepare, "cbnz x1,1f\n" + published_square,
       1600, 4, 40, "local2 * local2;", 41, 1, false,
       "const u64 local2 = (input1 != 0) ? input0 - input1 : input0 + input1;"},
      // Both arms produce the same low word, but only W2 clears the upper half.
      {Kind::Private, prepare, "cbz x1,1f\n" + mixed_square,
       0xfffffff400000024ull, 4, 0xfffffffa, "local2 * local2;", -5, 1, false,
       "const u64 local2 = (input1 == 0) ? input0 - input1 : u32(input0) - 4u;"},
      {Kind::Private, prepare, "cbnz x1,1f\n" + mixed_square,
       36, 4, 0xfffffffffffffffaull, "local2 * local2;", -5, 1, false,
       "const u64 local2 = (input1 != 0) ? input0 - input1 : u32(input0) - 4u;"},
  };
  const auto state = Read(argv[3]);
  const auto cli = fs::absolute(argv[1]);
  const DirectAddressCase addresses[] = {
      {"", "[x3]", 112, 1},
      {"orr x2,x2,#0x100000000\n", "[x3,w2,uxtw #3]", 120, 0x100000001ull},
      {"eor x2,x2,#0xfffffffe\n", "[x3,w2,sxtw #3]", 104, 0xffffffffull},
  };
  if (argc == 4 || addresses_only) {
    CheckMemoryBindings(cli.c_str());
    CheckDerivedAddresses(cli.c_str());
    for (const auto& test : addresses) {
      cli_fixture::Workspace workspace;
      CompareDirectAddress(test, cli.c_str(), argv[2], state);
    }
    {
      cli_fixture::Workspace workspace;
      CompareReplacedIndex(cli.c_str(), argv[2], state);
    }
    {
      cli_fixture::Workspace workspace;
      CompareComputedStore({"add x2,x0,x1\nsub x2,x2,#3\nmul x2,x2,x0", 5, 15, 1},
                           cli.c_str(), argv[2], state,
                           "const u64 value3 = (input0 + input1 - 3ull) * input0");
    }
    {
      cli_fixture::Workspace workspace;
      CompareComputedStore({"eor w2,w0,w1\nadd w2,w2,w0", -3, 0xfffffff9ull, 1},
                           cli.c_str(), argv[2], state,
                           "const u32 value2 = (input0 ^ input1) + input0");
    }
    // The store can fault after either arm. Both outcomes must expose the selected X2.
    const string select = "cbnz x0,1f\nmov w2,#7\nb 2f\n1: sub x2,x0,x1\n2:";
    for (int entry : {0, -2}) {
      cli_fixture::Workspace workspace;
      CompareComputedStore({select, entry, entry ? ~2ull : 7ull, 1,
                            "(input0 != 0) ? input0 - input1 : 7u"},
                           cli.c_str(), argv[2], state);
    }
    std::cout << std::size(addresses) + 5 << " direct addresses matched 176 bytes of registers and stack each" << std::endl;
    if (addresses_only) return 0;
  }
  if (stores_only) {
    const auto count = CompareStores(cli.c_str(), argv[2], state, false);
    std::cout << count << " store layouts matched 176 bytes of registers and stack each\n";
    return 0;
  }
  std::size_t read_count = 0;
  if (!leaves_only) {
    const ForwardedReadCase forwarded_reads[] = {
        {false, 64, 64, "", ~1ull},
        {true, 32, 32, "", 0xfffffffcu},
        // W arithmetic wraps before widening. X arithmetic can carry past bit 31.
        {false, 32, 64, "add w0,w0,#1\nadd x0,x0,#2\n", 0x100000001ull},
        {true, 32, 64, "add w0,w0,#5\nsub x0,x0,#2\n", ~0ull},
        {false, 64, 32, "sub x0,x0,#1\nadd w0,w0,#5\n", 2},
        {true, 64, 32, "sub x0,x0,#1\nsub w0,w0,#1\n", 0xfffffffau},
        {false, 64, 64, "add x0,x0,x1\n", ~0ull, 64},
        // Consume X2 first. The interface still orders scalar slots by register number.
        {false, 32, 64, "sub w0,w0,w2\nadd x0,x0,x1\n", 0xffffffffull, 64, 32},
        {true, 64, 32, "eor x0,x0,x2\nsub w0,w0,w1\n", 0xfffffffbu, 32, 64},
        {false, 64, 64, "add x0,x0,x3\n", 110, 0, 0, 0, true},
        // The signed W index is -2 for addressing, but an unsigned operand for arithmetic.
        {true, 32, 64, "add w0,w0,w4\nadd x0,x0,#1\n", 0xfffffffbu, 0, 0, 32},
        {true, 64, 64, "add x0,x0,x4\nadd x0,x0,x1\n", 0x1fffffffbull, 64, 0, 64},
        // Cancellation cannot eliminate a faulting read.
        {false, 64, 64, "eor x0,x0,x0\n", 0},
    };
    for (const auto& test : forwarded_reads) {
      cli_fixture::Workspace workspace;
      CompareForwardedRead(test, cli.c_str(), argv[2], state);
      ++read_count;
    }
    if (forwarded_only) {
      std::cout << read_count << " forwarded reads matched 176 bytes of registers and stack each\n";
      return 0;
    }
  }
  auto compare_both_orders = [&](const Case& test) {
    for (bool reverse : {false, true}) {
      cli_fixture::Workspace workspace;
      Compare(test, reverse, cli.c_str(), argv[2], state);
    }
  };
  if (!leaves_only) {
    read_count += CompareMemoryChains(false, cli.c_str(), argv[2], state);
    for (const auto& test : reads) compare_both_orders(test);
    if (!reads_only)
      for (const auto& test : cases) compare_both_orders(test);
  }
  const string consume = "str x30,[sp,#-16]!\nbl worker\nadd x2,x0,x1\nldr x30,[sp],#16\nret";
  const Case observable_reads[] = {
      {Kind::ObservableRead, consume, "ldr x0,[x3]", ~1ull, 1, ~0ull},
      {.kind = Kind::ObservableRead, .caller = consume, .worker = "ldr w0,[x3]",
       .x0 = 0xfffffffeu, .x1 = 1, .x2 = 0xffffffffu, .load_bits = 32},
  };
  for (const auto& test : observable_reads) compare_both_orders(test);
  read_count += 2 * std::size(observable_reads);
  if (!leaves_only) {
    cli_fixture::Workspace workspace;
    CompareStackReadCall(cli.c_str(), argv[2], state);
    read_count += 2 * std::size(reads) + 1;
  }
  if (reads_only) {
    std::cout << read_count << " read calls matched 176 bytes of registers and stack each\n";
    return 0;
  }
  for (bool word : {false, true}) {
    for (bool prepare_argument : {false, true}) {
      cli_fixture::Workspace workspace;
      CompareObservableCall(word, prepare_argument, cli.c_str(), argv[2], state);
    }
  }
  const StateLeaf leaves[] = {StateLeaf::Linear, StateLeaf::WordArm, StateLeaf::WideArm,
                              StateLeaf::Loop, StateLeaf::Bypass, StateLeaf::WordUpdate,
                              StateLeaf::EntryLoop, StateLeaf::Guard};
  for (const auto test : leaves) {
    cli_fixture::Workspace workspace;
    CompareStateLocals(test, cli.c_str(), argv[2], state);
  }
  // Both diamond arms produce 0xffffffff in W2. Only the taken arm sets the high bits.
  const string diamond = "cbz x0,1f\nadd w2,w0,w1\nb 2f\n1: sub x2,x0,x1\n2: eor x1,x2,x1\nret";
  const PreservedX0Case preserved[] = {
      {"add w2,w0,w1\neor x1,x2,x1\nret", -2, 0xffffffffull, 1},
      {diamond, -2, 0xffffffffull, 1, mixed_selection},
      {diamond, 0, ~0ull, 1, mixed_selection},
      {"add x2,x0,x1\n1: sub x2,x2,#1\ncbnz x2,1b\neor x1,x2,x1\nret", 3, 0, 2},
  };
  for (const auto& test : preserved) {
    cli_fixture::Workspace workspace;
    ComparePreservedX0(test, cli.c_str(), argv[2], state);
  }
  for (bool byte : {false, true}) {
    cli_fixture::Workspace workspace;
    CompareStackReload(byte, cli.c_str(), argv[2], state);
  }
  for (bool branch : {false, true}) {
    for (bool byte : {false, true}) {
      cli_fixture::Workspace workspace;
      CompareLoadBoundary(cli.c_str(), argv[2], state, byte, branch);
    }
  }
  const auto store_count = CompareStores(cli.c_str(), argv[2], state, leaves_only);
  if (!leaves_only) std::cout << 2 * std::size(cases) << " tail layouts and ";
  std::cout << std::size(leaves) + std::size(preserved) + 6 << " state leaves, "
            << read_count << " read calls, 4 scalar calls and "
            << store_count
            << " store layouts matched 176 bytes of registers and stack each\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << fs::current_path() << ": " << error.what() << '\n';
  return 1;
}

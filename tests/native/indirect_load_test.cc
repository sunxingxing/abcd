// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

Json Export(const string& cli, const string& clang, const string& linker, const string& body,
            bool big = false) {
  std::ofstream("action.s") << ".text\n.global action\n.type action,%function\naction:\n"
      << body << "\n.size action,.-action\n";
  RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-c", "action.s"});
  RunChecked({linker, "-shared", "action.o", "-o", "action.so"});
  const auto result = cli_fixture::RunSeparate({cli, "d", "action.so", "-o", "out", "--json"});
  Require(result.status == 0 || result.status == 3, result.output + result.error);
  const auto rows = Json::parse(Read("out/manifest.json")).at("entries");
  Require(rows.size() == 1, rows.dump());
  return rows.at(0);
}

void Verify(const string& cli, const string& clang, const string& linker,
            const string& setup, std::optional<unsigned> expected,
            unsigned base = 0, int displacement = 0, Json index = nullptr) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "stp x29,x30,[sp,#-16]!\n" + setup + "\nblr x9\nldp x29,x30,[sp],#16\nret");
  const auto& calls = row.at("call_summary").at("calls");
  Require(!row.contains("source") && !calls.empty(), row.dump());
  const auto& call = calls.back();
  Require(call.at("target_register") == 9 && call.at("implementation") == "unknown", call.dump());
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  if (!expected) {
    Require(!call.contains("target_load") && !call.contains("entry_transfer") &&
            text.find("target_from_load_") == string::npos, call.dump() + text);
    return;
  }
  Json operand{{"byte_offset", *expected}, {"value_known", false}, {"bits", 64},
               {"base_register", base}, {"displacement", displacement}};
  if (!index.is_null()) operand["index"] = index;
  Require(call.at("target_load") == operand, call.dump());
  if (base < 8)
    Require(call.contains("target_base_source") &&
            call.at("target_base_source") == Json{{"kind", "entry"}, {"register", base}}, call.dump());
  Require(!call.contains("function") && !call.contains("link_symbol") && !call.contains("target_va"),
          call.dump());
  const auto& prefix = row.at("entry_region").at("transfers").at(call.at("entry_transfer").get<unsigned>());
  Require(prefix.at("kind") == "call" && prefix.at("byte_offset") == call.at("byte_offset") &&
          prefix.at("target_register") == call.at("target_register"), row.dump());
  const auto& prior = prefix.at("target_load");
  if (!index.is_null()) {
    Require(prior.at("index") == index, prior.dump());
    if (index.at("scale") == 1)
      Require(!prior.contains("dispatch_table") && !prior.contains("slot_import") &&
              text.find("GuestArray<64>") == string::npos, prior.dump() + text);
  }
  for (const auto* key : {"byte_offset", "bits", "base_register", "displacement"})
    Require(prior.at(key) == operand.at(key), row.dump());
  Require(text.find("target loaded at +" + std::to_string(*expected) + " from [reg" +
                    std::to_string(base)) != string::npos, text);
  const auto alias = "target_from_load_" + std::to_string(*expected) + "_at_" + call.at("byte_offset").dump();
  const auto first = text.find(alias);
  Require(first != string::npos && text.find("normal_return_of(" + alias + ",") != string::npos, text);
  const auto second = text.find(alias, first + alias.size());
  Require(second != string::npos && text.find(alias, second + alias.size()) == string::npos, text);
  const auto load = text.find(".load_le");
  Require(load != string::npos && text.find(".load_le", load + 1) == string::npos, text);
}

void PreparedHistory(const string& cli, const string& clang, const string& linker, bool big) {
  const auto reading = [&](const string& setup) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, setup + "\nblr x3\nblr x4\nadd x0,x2,x19\nret", big);
    Require(!row.contains("source") && row.at("call_summary").at("calls").size() == 2, row.dump());
    return Read("out/" + row.at("reading").at("path").get<string>());
  };
  const auto literal = reading("mov x19,#7\nmovk x19,#1,lsl #16");
  Require(literal.find("s.x19; // if x19 preserved across all calls from +8: 65543ull at +4") != string::npos &&
          literal.find("s.x0 = s.x2 + x19_after_call4;") != string::npos, literal);
  const auto relative = reading("adr x19,.+32\nsub x19,x19,#8");
  Require(relative.find("if x19 preserved across all calls from +8: s.function_address(0) + 24ull at +4") !=
          string::npos, relative);
  const auto copied = reading("mov x8,#71\nmov x19,x8\nmov x8,x0");
  Require(copied.find("if x19 preserved across all calls from +12: 71ull at +4") != string::npos, copied);
  for (const auto* input : {"mov x19,#7\nmovk x19,#1,lsl #16\nadd x19,x19,x2",
                            "adr x19,.+32\nadd w19,w19,#4",
                            "mov x19,#7\ncbz x5,1f\nmov x19,#8\n1:"}) {
    const auto unknown = reading(input);
    Require(unknown.find("if x19 preserved") == string::npos, unknown);
  }
}

void PhysicalTargets(const string& cli, const string& clang, const string& linker, bool big) {
  const auto product = [&](const string& setup, bool preserves) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, setup + "; br x10", big);
    const auto& stop = row.at("entry_region").at("transfers").front();
    Require(!row.contains("source") && !stop.contains("target_va") &&
            stop.contains("target_entry_register") == preserves &&
            (!preserves || stop.at("target_entry_register") == 3), stop.dump());
  };
  product("mov x8,#0; madd x10,x8,x2,x3", true);
  product("mov x8,#0x100000000; smsubl x10,w2,w8,x3", true);
  product("mov x8,#0x100000000; msub x10,x8,x8,x3", true);
  product("mov x8,#0x80000000; msub x10,x8,x8,x3", false);
  product("mov x8,#0; cbz x0,1f; sub x8,x2,x2; 1: madd x10,x2,x8,x3", true);
  product("mov x8,#0x100000000; msub x10,x2,x8,x3", false);
  product("mov w8,#0; madd w10,w8,w2,w3", false);
  product("mov x8,#0; 1: umaddl x10,w8,w2,x3; mov x8,#1; cbnz x0,1b", false);
  product("mov x8,#0; cbz x0,1f; mov x8,#1; 1: madd x10,x8,x2,x3", false);
  product("mov x8,#0; cbz x0,1f; mov x8,#0x100000000; 1: msub x10,x8,x2,x3", false);
  {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        "add x6,x3,w4,sxtw #3; add x6,x6,#24; mov x8,#0; madd x6,x8,x1,x6; ldr x9,[x6,#16]; br x9", big);
    const auto& stop = row.at("entry_region").at("transfers").front();
    const auto& load = stop.at("target_load");
    const Json base{{"kind", "entry"}, {"register", 3}, {"addend", 24}, {"index_register", 4},
                    {"index_bits", 32}, {"sign_extend", true}, {"subtract", false}, {"stride_bytes", 8}};
    Require(!row.contains("source") && !stop.contains("target_va") &&
            load.at("base_source") == base && load.at("displacement") == 16, stop.dump());
  }
  const auto inserted = [&](const string& setup, bool same) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        "dup v0.2d,x3; " + setup + "; umov x10,v0.d[1]; br x10", big);
    const auto& stop = row.at("entry_region").at("transfers").front();
    Require(stop.at("target_register") == 10 && stop.contains("target_entry_register") == same &&
            !row.contains("source"), stop.dump());
    if (same) Require(stop.at("target_entry_register") == 3, stop.dump());
  };
  inserted("ins v0.b[15],v0.b[7]", true);
  inserted("ins v0.h[4],w3", true);
  inserted("ins v0.b[15],v0.b[6]", false);
  inserted("ins v0.h[4],w4", false);
  inserted("add x3,x3,#8; ins v0.s[2],w3", false);
  const auto verify = [&](const string& setup, int displacement, int element, bool stack = false) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, setup + "; blr x9; ret", big);
    const auto& call = row.at("call_summary").at("calls").back();
    Json operand{{"byte_offset", 0}, {"bits", 64}, {"displacement", displacement}};
    if (stack) operand["stack_base"] = true;
    else operand["base_register"] = 3;
    if (element >= 0) operand["pair_element"] = element;
    const auto& stop = row.at("entry_region").at("transfers").at(call.at("entry_transfer").get<unsigned>());
    auto entry_operand = operand;
    if (!stack) entry_operand["base_source"] = {{"kind", "entry"}, {"register", 3}};
    Require(stop.at("target_load") == entry_operand && !call.contains("target_input") &&
            call.at("implementation") == "unknown" && !call.contains("target_va"), row.dump());
    operand["value_known"] = false;
    Require(call.at("target_load") == operand, call.dump());
    if (stack) Require(!call.contains("target_base_source"), call.dump());
    else Require(call.at("target_base_source") == Json{{"kind", "entry"}, {"register", 3}}, call.dump());
    const auto text = Read("out/" + row.at("reading").at("path").get<string>());
    Require(text.find(stack ? "target loaded at +0 from [sp" : "target loaded at +0 from [reg3") != string::npos &&
            (element < 0 || text.find("element " + std::to_string(element)) != string::npos), text);
  };
  verify("ldp x9,x8,[x3,#-16]", -16, 0);
  verify("ldp x8,x10,[x3,#16]!; mov x9,x10", 24, 1);
  verify("ldp x8,x10,[x3],#16; cbz w1,1f; mov x9,x10; b 2f; 1: mov x9,x10; 2: nop", 8, 1);
  verify("ldr x9,[x3],#8", 0, -1);
  verify("ldr x9,[x3,#-8]!", -8, -1);
  verify("ldp x8,x9,[sp,#16]", 24, 1, true);
  verify("ldr x9,[sp,#24]", 24, -1, true);
  for (auto setup : {"ldp x8,x10,[x3]; cbz w1,1f; mov x9,x8; b 2f; 1: mov x9,x10; 2: nop",
                     "ldp x8,x10,[x3],#16; mov x9,x3", "ldr x8,[x3,#8]!; mov x9,x3",
                     "ldp w8,w9,[x3]", "ldp x8,x10,[x3]; mov w9,w10"}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, string(setup) + "; blr x9; ret", big);
    Require(!row.at("call_summary").at("calls").back().contains("target_load") &&
            !row.at("entry_region").at("transfers").back().contains("target_load"), row.dump());
  }
}

void Resumption(const string& cli, const string& clang, const string& linker,
                const string& body, std::optional<unsigned> origin) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, body);
  const auto& call = row.at("call_summary").at("calls").back();
  Require(!row.contains("source") && call.at("target_register") == 19 &&
          call.at("implementation") == "unknown" && !call.contains("target_va") &&
          !call.contains("function") && !call.contains("entry_transfer"), row.dump());
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  if (!origin) {
    Require(!call.contains("target_load") && text.find("target_from_load_") == string::npos, row.dump());
    return;
  }
  const auto& load = call.at("target_load");
  Require(load.at("byte_offset") == *origin && load.at("base_register") == 3 &&
          load.at("value_known") == false, row.dump());
  const auto alias = "target_from_load_" + std::to_string(*origin) + "_at_" + call.at("byte_offset").dump();
  Require(text.find("normal_return_of(" + alias + ",") != string::npos &&
          text.find("target loaded at +" + std::to_string(*origin)) != string::npos, text);
}

void ManyPaths(const string& cli, const string& clang, const string& linker, unsigned count) {
  cli_fixture::Workspace workspace;
  // The second request can only occur after resumption. It belongs to
  // the call list but has no counterpart in the entry transfer list.
  string body = "cbnz x1,1f\nblr x2\nblr x3\nret\n1:\n";
  for (unsigned i = 0; i < count; ++i)
    body += "cmp x1,#" + std::to_string(i + 1) + "\nb.ne 1f\nldr x9,[x0,#" +
            std::to_string(i * 8) + "]\nblr x9\nret\n1:\n";
  const auto row = Export(cli, clang, linker, body + "ret");
  const auto& calls = row.at("call_summary").at("calls");
  const auto& transfers = row.at("entry_region").at("transfers");
  Require(calls.size() == count + 2 && transfers.size() == count + 1 &&
          !calls.at(0).contains("entry_transfer") && !calls.at(1).contains("entry_transfer"), "call counts");
  for (unsigned i = 0; i < count; ++i) {
    const auto& call = calls.at(i + 2);
    const auto& stop = transfers.at(i + 1);
    Require(call.at("entry_transfer") == i + 1 && call.at("byte_offset") == stop.at("byte_offset") &&
            call.at("target_load").at("byte_offset") == 24 + 20 * i &&
            call.at("target_load").at("displacement") == 8 * i, call.dump());
  }
}

void RepeatedResponses(const string& cli, const string& clang, const string& linker, unsigned count) {
  cli_fixture::Workspace workspace;
  string body = "blr x1\n";
  for (unsigned i = 0; i < count; ++i)
    body += "ldr x19,[x3]\ncbz x0,1f\nmov x4,x2\n1: blr x19\nblr x19\n";
  const auto row = Export(cli, clang, linker, body + "ret");
  const auto& calls = row.at("call_summary").at("calls");
  Require(calls.size() == count * 2 + 1, "response count");
  for (unsigned i = 0; i < count; ++i) {
    const auto& fresh = calls.at(1 + 2 * i);
    const auto& stale = calls.at(2 + 2 * i);
    const Json base{{"kind", "normal_response"}, {"register", 3}, {"byte_offset", 20 * i}};
    Require(fresh.at("target_load").at("byte_offset") == 4 + 20 * i &&
            !fresh.contains("conditional_target_load") &&
            stale.at("conditional_target_load").at("byte_offset") == 4 + 20 * i &&
            stale.at("conditional_target_load").at("requires") == "preceding_normal_returns_preserve_abi_state" &&
            fresh.at("target_base_source") == base &&
            stale.at("conditional_target_load").at("base_source") == base &&
            !stale.contains("target_base_source") && !stale.contains("target_root") &&
            !stale.contains("target_load") && !fresh.contains("entry_transfer") &&
            !stale.contains("entry_transfer"), fresh.dump() + stale.dump());
  }
}

void SharedConditionalBase(const string& cli, const string& clang, const string& linker, unsigned count) {
  cli_fixture::Workspace workspace;
  string body = "ldr x8,[x0]; ldr x19,[x8,#16]\n";
  for (unsigned i = 0; i < count; ++i) body += "blr x19\n";
  const auto row = Export(cli, clang, linker, body + "ret");
  const auto& history = row.at("call_summary").at("target_base_loads");
  Require(!row.at("reading").contains("target_base_loads"), "duplicated pointer history");
  for (const auto* key : {"reading", "call_summary"}) {
    const auto& view = row.at(key);
    const auto& calls = view.at("calls");
    Require(history.size() == 1 && history.front().at("byte_offset") == 0 &&
            history.front().at("base_source") == Json{{"kind", "entry"}, {"register", 0}} &&
            calls.size() == count, history.dump());
    const auto& source = calls.front().at("target_base_source");
    Require(source == Json{{"kind", "load"}, {"byte_offset", 0}} &&
            !calls.front().contains("conditional_target_load"), source.dump());
    for (unsigned i = 1; i < count; ++i) {
      const auto& call = calls.at(i);
      const auto& load = call.at("conditional_target_load");
      Require(load.at("base_source") == source && load.at("byte_offset") == 4 &&
              !call.contains("target_root") && !call.contains("target_base_source") &&
              !call.contains("entry_transfer") && !call.contains("target_load"), call.dump());
    }
  }
}

void RepeatedRoots(const string& cli, const string& clang, const string& linker, unsigned count) {
  cli_fixture::Workspace workspace;
  string body = "blr x1\n";
  for (unsigned i = 0; i < count; ++i)
    body += "ldr x8,[x0]; ldr x9,[x8,#16]; mov x3,x0; blr x9\n";
  const auto row = Export(cli, clang, linker, body + "ret");
  const auto& calls = row.at("call_summary").at("calls");
  Require(calls.size() == count + 1, "response root count");
  for (unsigned i = 0; i < count; ++i) {
    const auto& call = calls.at(i + 1);
    Require(call.at("target_root") == Json{{"response_offset", 16 * i}, {"response_register", 0},
                                           {"pre_transfer_registers", {0, 3}}}, call.dump());
  }
}

void RepeatedBases(const string& cli, const string& clang, const string& linker, unsigned count) {
  cli_fixture::Workspace workspace;
  string body = "blr x1\n";
  for (unsigned i = 0; i < count; ++i)
    body += "ldr x9,[x21,#8]\nmov x8,x21\nldr x10,[x8,#16]\nblr x10\n";
  const auto row = Export(cli, clang, linker, body + "ret");
  const auto& calls = row.at("call_summary").at("calls");
  Require(calls.size() == count + 1, "base observation count");
  for (unsigned i = 0; i < count; ++i) {
    const auto& call = calls.at(i + 1);
    Require(call.at("target_load").at("base_register") == 8 &&
            call.at("target_base_source") == Json{{"kind", "normal_response"},
                                                  {"byte_offset", 16 * i}, {"register", 21}}, call.dump());
  }
}

Json Field(int offset, unsigned bits, bool read = true, bool write = false) {
  return {{"displacement", offset}, {"bits", bits}, {"read", read}, {"write", write}};
}

void Pointee(const string& cli, const string& clang, const string& linker,
             const string& accesses, const Json& expected, unsigned unmerged = 0) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, "ldr x8,[x0]\n" + accesses +
                          "\nldr x9,[x8,#16]\nblr x9\nret");
  const auto& summary = row.at("call_summary");
  const auto& loads = summary.at("target_base_loads");
  Require(loads.size() == 1 && !row.contains("source") &&
          summary.at("calls").at(0).at("implementation") == "unknown", row.dump());
  const auto& node = loads.at(0);
  Require(node.value("pointee_accesses", Json(nullptr)) == expected, node.dump());
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  Require((text.find("observed accesses through loaded pointer") != string::npos) == !expected.is_null(), text);
  if (expected.is_null()) {
    const auto& sites = node.at("pointee_sites");
    Require(sites.size() == unmerged && sites.back().at("bits") == 64 && sites.back().at("displacement") == 16 &&
            text.find("unmerged fixed access") != string::npos, node.dump() + text);
    if (sites.size() == 4)
      Require(sites[0].at("offset") == 4 && sites[1].at("offset") == 4 &&
              sites[0].at("displacement") == 8 && sites[1].at("displacement") == 16 &&
              sites[2].at("offset") == 8 && sites[2].at("write"), sites.dump());
  }
}

void IndexedPointee(const string& cli, const string& clang, const string& linker, bool mixed) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, string("ldr x8,[x0]; mov x7,x8; ") +
      (mixed ? "str w6,[x7,x2]; ldrh w5,[x8,#4]; " : "") +
      "ldr x9,[x7,w2,sxtw #3]; mov w2,w4; blr x9; ret");
  const auto& summary = row.at("call_summary");
  const auto& node = summary.at("target_base_loads").at(0);
  const auto& sites = node.at("pointee_sites");
  Require(sites.size() == (mixed ? 3 : 1) && node.contains("pointee_accesses") == mixed &&
          summary.at("calls").at(0).at("implementation") == "unknown", node.dump());
  const auto& target = sites.back();
  Require(target.at("definition") == 0 && target.at("offset") == (mixed ? 16 : 8) &&
          target.at("bits") == 64 && target.at("read") && !target.at("write") &&
          target.at("index_register") == 2 && target.at("index_bits") == 32 &&
          target.at("sign_extend") && target.at("stride_bytes") == 8 &&
          target.at("index_role") == "physical" && !target.contains("index_offset"), target.dump());
  if (mixed) {
    auto half = Field(4, 16);
    half["uses"]["zero_to_32"] = true;
    Require(node.at("pointee_accesses") == Json::array({half}) &&
            sites[0].at("offset") == 8 && sites[0].at("bits") == 32 && sites[0].at("write") &&
            sites[0].at("index_bits") == 64 && sites[0].at("stride_bytes") == 1 &&
            !sites[1].contains("index_register") && sites[1].at("offset") == 12, node.dump());
  }
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  Require(text.find("through pointer loaded at +0 + i32(reg2) * 8 (index at access)") != string::npos, text);
}

void ReadingExtensions(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "ldr x8,[x0]; ldrsb w4,[x8]; ldrb w5,[x8]; ldrsb x6,[x8]; strb w5,[x8]; "
      "ldpsw x4,x5,[x8,#8]; ldr h0,[x8,#16]; ldrsh x4,[x8,w2,uxtw #1]; "
      "ldr x9,[x8,#24]; blr x9; ret", big);
  const auto& node = row.at("call_summary").at("target_base_loads")[0];
  const auto& sites = node.at("pointee_sites");
  const Json s32{{"sign_to_32", true}}, s64{{"sign_to_64", true}}, z32{{"zero_to_32", true}};
  Require(sites.size() == 9 && sites[0].at("uses") == s32 && sites[1].at("uses") == z32 &&
          sites[2].at("uses") == s64 && !sites[3].contains("uses") &&
          sites[4].at("uses") == s64 && sites[5].at("uses") == s64 &&
          !sites[6].contains("uses") && sites[7].at("uses") == s64 &&
          !sites[7].at("sign_extend") && !sites[8].contains("uses"), node.dump());
  auto mixed = Field(0, 8, true, true);
  mixed["uses"] = {{"sign_to_32", true}, {"sign_to_64", true}, {"zero_to_32", true}};
  auto first = Field(8, 32), second = Field(12, 32);
  first["uses"] = second["uses"] = s64;
  Require(node.at("pointee_accesses") ==
          Json::array({mixed, first, second, Field(16, 16), Field(24, 64)}), node.dump());
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  Require(text.find("+0:8RW (sign-extend to 32, sign-extend to 64, zero-extend to 32)") != string::npos &&
          text.find("+0:16R (sign-extend to 64)") != string::npos, text);
}

void PointeeAfterCall(const string& cli, const string& clang, const string& linker) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "ldr x19,[x0]; ldr w5,[x19]; ldr x9,[x19,#16]; blr x9; ldr w6,[x19,#4]; "
      "ldr x19,[x0]; ldr x10,[x19,#24]; blr x10; ret");
  const auto& nodes = row.at("call_summary").at("target_base_loads");
  Require(nodes.size() == 2 && nodes[0].at("byte_offset") == 0 && nodes[1].at("byte_offset") == 20 &&
          nodes[0].at("pointee_sites").size() == 2 && nodes[1].at("pointee_sites").size() == 1 &&
          nodes[1].at("pointee_sites")[0].at("definition") == 20 &&
          nodes[0].at("pointee_accesses") == Json::array({Field(0, 32), Field(16, 64)}) &&
          nodes[1].at("pointee_accesses") == Json::array({Field(24, 64)}), nodes.dump());
}

void CheckRoot(const Json& call, const string& text, unsigned entry, const Json& registers) {
  if (registers.empty()) {
    Require(!call.contains("target_root") && text.find("address chain from") == string::npos, call.dump() + text);
    return;
  }
  string note = "address chain from entry reg" + std::to_string(entry) + " still in";
  for (const auto& reg : registers) note += " reg" + reg.dump();
  Require(call.contains("target_root") &&
          call.at("target_root") == Json{{"entry_register", entry}, {"pre_transfer_registers", registers}} &&
          text.find(note + " before transfer") != string::npos, call.dump() + text);
}

void TransferRoot(const string& cli, const string& clang, const string& linker,
                  const string& setup, const Json& registers) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, setup + "; blr x9; ret");
  const auto& call = row.at("call_summary").at("calls").back();
  Require(call.at("implementation") == "unknown" && !row.contains("source"), row.dump());
  CheckRoot(call, Read("out/" + row.at("reading").at("path").get<string>()), 2, registers);
}

void ResponseRoot(const string& cli, const string& clang, const string& linker, bool big) {
  struct Case { string setup; unsigned reg; Json slots; };
  const Case cases[]{
      {"blr x1; ldr x9,[x0]", 0, {0}},
      {"blr x11; ldr x9,[x2]", 2, {2}},
      {"blr x1; ldr x9,[x3]", 3, {3}},
      {"blr x1; ldr x9,[x3]; mov w3,w3", 3, {}},
      {"blr x1; ldr x9,[x12]; mov x5,x12", 12, {5}},
      {"blr x1; mov x3,x0; ldp x6,x7,[x0]; ldr x9,[x7,#8]", 0, {0,3}},
      {"blr x1; add x8,x0,#16; mov x4,x0; mov w0,w0; ldr x9,[x8]", 0, {4}},
      {"blr x1; ldr x2,[x19]; mov x4,x19; ldr x9,[x19]", 19, {4}},
      {"blr x1; ldr x9,[x0]; cbz x1,1f; mov x3,x0; b 2f; 1: mov x3,x0; 2: nop", 0, {0,3}},
      {"blr x1; ldr x9,[x0]; mov w0,w0", 0, {}},
      {"blr x1; ldr x9,[x0]; add x0,x0,#8", 0, {}},
      {"blr x1; ldr x9,[x0]; cbz x1,1f; mov x0,x1; 1: nop", 0, {}},
      {"1: blr x1; cbnz x2,1b; ldr x9,[x0]", 0, {}},
      {"blr x1; ldr x9,[x0]; ldr x0,[x0]", 0, {}},
  };
  for (const auto& test : cases) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, test.setup + "; blr x9; ret", big);
    const auto text = Read("out/" + row.at("reading").at("path").get<string>());
    const auto note = "address chain from reg" + std::to_string(test.reg) + " after normal response at +0 still in";
    for (const auto* view : {"call_summary", "reading"}) {
      const auto& call = row.at(view).at("calls").back();
      Require(call.contains("target_load") && call.at("implementation") == "unknown" &&
              !call.contains("target_va") && !row.contains("source"), row.dump());
      if (test.slots.empty()) {
        Require(!call.contains("target_root") && text.find(note) == string::npos, call.dump() + text);
      } else {
        const Json expected{{"response_register", test.reg}, {"response_offset", 0},
                            {"pre_transfer_registers", test.slots}};
        Require(call.contains("target_root") && call.at("target_root") == expected &&
                text.find(note) != string::npos && text.find("address chain from entry") == string::npos,
                test.setup + call.dump() + text);
      }
    }
  }
}

void RetainedPointers(const string& cli, const string& clang, const string& linker, bool big) {
  const Json first{{"byte_offset", 0}, {"pre_transfer_registers", {1}}};
  const Json second{{"byte_offset", 4}, {"pre_transfer_registers", {2, 4}}};
  const Json lane{{"byte_offset", 0}, {"pair_element", 1}, {"pre_transfer_registers", {2}}};
  struct Case { string setup; Json retained; };
  const Case cases[]{
      {"ldr x1,[x0]; ldr x2,[x1]; mov x4,x2; ldr x9,[x2]", {first, second}},
      {"ldp x1,x2,[x0]; add x8,x2,#16; ldr x9,[x8]", {lane}},
      {"ldr x1,[x0]; ldr x9,[x1]; cbz x3,1f; mov x1,x1; 1: nop", {first}},
      {"ldr x1,[x0]; ldr x9,[x1]; mov w1,w1", {}},
      {"ldr x1,[x0]; ldr x9,[x1]; ldr x1,[x0]", {}},
      {"ldr x1,[x0]; ldr x9,[x1]; cbz x3,1f; mov x1,x2; 1: nop", {}},
      {"ldp x1,x2,[x0]; ldr x9,[x2]; mov x2,x1", {}},
      {"1: ldr x1,[x0]; cbnz x3,1b; ldr x9,[x1]", {}},
  };
  for (const auto& test : cases) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, test.setup + "; blr x9; ret", big);
    const auto text = Read("out/" + row.at("reading").at("path").get<string>());
    for (const auto* view : {"call_summary", "reading"}) {
      const auto& call = row.at(view).at("calls").back();
      Require(call.contains("target_load") && !call.contains("target_va") &&
              call.at("implementation") == "unknown" && !row.contains("source"), row.dump());
      Require(call.contains("retained_base_loads") == !test.retained.empty() &&
              (test.retained.empty() || call.at("retained_base_loads") == test.retained) &&
              (text.find("address chain pointer loaded at +") != string::npos) == !test.retained.empty(),
              test.setup + call.dump() + text);
    }
  }
}

void RetainedChain(const string& cli, const string& clang, const string& linker, unsigned depth) {
  cli_fixture::Workspace workspace;
  string body = "ldr x1,[x0]; ldr x8,[x1]\n";
  for (unsigned i = 1; i < depth; ++i) body += "ldr x8,[x8]\n";
  const auto row = Export(cli, clang, linker, body +
      "ldr x2,[x0]; cbz x3,1f; ldr x9,[x8]; blr x9; ret; 1: ldr x9,[x2]; blr x9; ret");
  const auto& calls = row.at("call_summary").at("calls");
  Require(calls.size() == 2, row.dump());
  for (unsigned i = 0; i < 2; ++i) {
    const Json expected{{"byte_offset", i ? (depth + 1) * 4 : 0}, {"pre_transfer_registers", {i + 1}}};
    Require(calls[i].at("retained_base_loads") == Json::array({expected}), calls[i].dump());
  }
}

void LoadChain(const string& cli, const string& clang, const string& linker, unsigned depth) {
  cli_fixture::Workspace workspace;
  string body = "ldr x8,[x0,w1,sxtw #3]\n";
  for (unsigned i = 1; i < depth; ++i) body += "ldur x8,[x8,#-8]\n";
  // Two disjoint requests consume the same chain. The second address
  // cannot be derived by re-reading memory at either transfer.
  const auto row = Export(cli, clang, linker, body +
      "cbz x2,1f\nldr x9,[x8,#16]\nblr x9\nret\n1: ldr x10,[x8,#32]\nblr x10\nret");
  const auto& summary = row.at("call_summary");
  const auto& calls = summary.at("calls");
  const auto& loads = summary.at("target_base_loads");
  Require(calls.size() == 2 && loads.size() == depth && !row.contains("source"), "shared chain");
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  for (const auto& call : calls) {
    CheckRoot(call, text, 0, {0});
    Require(call.at("target_base_source").at("byte_offset") == 4 * (depth - 1) &&
            call.at("implementation") == "unknown" && !call.contains("target_va"), call.dump());
  }
  for (unsigned i = 0; i < depth; ++i) {
    const auto& node = loads.at(depth - 1 - i);
    const auto& sites = node.at("pointee_sites");
    Require(sites.size() == (i + 1 == depth ? 2 : 1) && sites.front().at("definition") == 4 * i, sites.dump());
    Require(node.at("byte_offset") == 4 * i && node.at("value_known") == false &&
            node.at("base_register") == (i ? 8 : 0) && node.at("displacement") == (i ? -8 : 0), node.dump());
    auto next = Field(-8, 64);
    next["uses"]["address"] = true;
    Require(node.at("pointee_accesses") == (i + 1 == depth
                ? Json::array({Field(16, 64), Field(32, 64)}) : Json::array({next})), node.dump());
    if (i)
      Require(node.at("base_source") == Json{{"kind", "load"}, {"byte_offset", 4 * (i - 1)}}, node.dump());
    else
      Require(node.at("base_source") == Json{{"kind", "entry"}, {"register", 0}} &&
              node.at("index") == Json{{"register", 1}, {"width", 32}, {"signed", true}, {"scale", 8}}, node.dump());
  }
  const auto first = text.find("Pointer load at +0 from [reg0 + i32(reg1) * 8]");
  Require(first != string::npos && text.find("Pointer load at +0 ", first + 1) == string::npos, "repeated chain");
}

void PairBases(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  // Request the second component first. A site-only key would mix the
  // indexed read on that path with the fixed field on the other path.
  const auto row = Export(cli, clang, linker,
      "ldp x8,x10,[x0,#16]; cbz x1,1f; mov x7,x10; ldr x9,[x7,w2,sxtw #3]; blr x9; ret; "
      "1: ldr x9,[x8,#32]; blr x9; ret", big);
  const auto& summary = row.at("call_summary");
  const auto& nodes = summary.at("target_base_loads");
  const auto& calls = summary.at("calls");
  Require(nodes.size() == 2 && calls.size() == 2, summary.dump());
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  for (unsigned i = 0; i < 2; ++i) {
    const auto& node = nodes[i];
    const auto part = 1 - i;
    Require(node.at("pair_element") == part && node.at("byte_offset") == 0 &&
            node.at("displacement") == 16 + part * 8 && node.at("base_register") == 0 &&
            node.at("base_source") == Json{{"kind", "entry"}, {"register", 0}} &&
            calls[i].at("target_base_source") ==
                Json{{"kind", "load"}, {"byte_offset", 0}, {"pair_element", part}} &&
            node.at("pointee_sites").size() == 1 &&
            node.at("pointee_sites")[0].at("offset") == (i ? 24 : 12), summary.dump());
    CheckRoot(calls[i], text, 0, {0});
  }
  Require(!nodes[0].contains("pointee_accesses") &&
          nodes[1].at("pointee_accesses") == Json::array({Field(32, 64)}) &&
          text.find("through pointer loaded at +0 element 1 + i32(reg2) * 8") != string::npos &&
          text.find("base from load at +0 element 0") != string::npos, text);
}

void AdjustedPointer(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "ldp x8,x10,[x0,#16]; sub x11,x10,#32; ldr x6,[x11,#8]; "
      "add x12,x11,#48; ldr x19,[x12,#8]; blr x19; blr x19; ret", big);
  const Json base{{"kind", "load"}, {"byte_offset", 0}, {"pair_element", 1}, {"addend", 16}};
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  const auto& nodes = row.at("call_summary").at("target_base_loads");
  Require(!row.at("reading").contains("target_base_loads") &&
          nodes.size() == 1 && nodes[0].at("pair_element") == 1 &&
          nodes[0].at("displacement") == 24 && nodes[0].at("pointee_sites").size() == 2 &&
          nodes[0].at("pointee_accesses") == Json::array({Field(-24, 64), Field(24, 64)}), nodes.dump());
  for (const auto* view : {"call_summary", "reading"}) {
    const auto& calls = row.at(view).at("calls");
    Require(calls.size() == 2 && calls[0].at("target_base_source") == base &&
            calls[0].at("target_load").at("displacement") == 8 &&
            calls[1].at("conditional_target_load").at("base_source") == base &&
            !calls[1].contains("target_root") && !calls[1].contains("target_base_source") &&
            !calls[0].contains("target_slot_import") && !row.contains("source"), calls.dump());
    CheckRoot(calls[0], text, 0, {0});
  }
  Require(text.find("base from load at +0 element 1 + 16") != string::npos, text);
}

void AdjustedChain(const string& cli, const string& clang, const string& linker, unsigned count) {
  cli_fixture::Workspace workspace;
  string body = "ldr x8,[x0]; ";
  for (unsigned i = 1; i < count; ++i) body += "add x8,x8,#24; ldur x8,[x8,#-8]; ";
  const auto row = Export(cli, clang, linker, body + "ldr x9,[x8]; blr x9; ret");
  const auto& nodes = row.at("call_summary").at("target_base_loads");
  Require(nodes.size() == count, "adjusted chain size");
  auto field = Field(16, 64);
  field["uses"]["address"] = true;
  for (unsigned i = 1; i < count; ++i) {
    const auto& node = nodes[count - i - 1];
    Require(node.at("byte_offset") == 8 * i && node.at("displacement") == -8 &&
            node.at("base_source") == Json{{"kind", "load"}, {"byte_offset", 8 * (i - 1)}, {"addend", 24}} &&
            nodes[count - i].at("pointee_accesses") == Json::array({field}), node.dump());
  }
}

void NestedPair(const string& cli, const string& clang, const string& linker, unsigned part) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, string("ldr x4,[sp,#8]; ldp x5,x6,[x4,#16]; ") +
      (part ? "mov x8,x6; " : "mov x8,x5; ") + "ldr x9,[x8]; blr x9; ret");
  const auto& summary = row.at("call_summary");
  const auto& nodes = summary.at("target_base_loads");
  Json fields = Json::array({Field(16, 64), Field(24, 64)});
  fields[part]["uses"]["address"] = true;
  Require(nodes.size() == 2 && nodes[0].at("pair_element") == part &&
          nodes[0].at("base_source") == Json{{"kind", "load"}, {"byte_offset", 0}} &&
          nodes[1].at("stack_base") && !nodes[1].contains("base_source") &&
          nodes[1].at("pointee_accesses") == fields &&
          !summary.at("calls")[0].contains("target_root"), summary.dump());
}

void UpdatingChain(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "ldr x4,[x0]; ldp x5,x6,[x4,#-16]!; ldr x7,[x4,#48]; "
      "ldr x9,[x6],#32; ldr w2,[x6,#20]; blr x9; ret", big);
  const auto& summary = row.at("call_summary");
  const auto& nodes = summary.at("target_base_loads");
  Require(nodes.size() == 2, summary.dump());
  const auto& pair = nodes[0];
  const auto& root = nodes[1];
  auto pointer = Field(-8, 64);
  pointer["uses"]["address"] = true;
  Require(root.at("pointee_accesses") == Json::array({Field(-16, 64), pointer, Field(32, 64)}) &&
          root.at("pointee_sites").size() == 3 &&
          root.at("pointee_sites")[1].at("offset") == 4 &&
          root.at("pointee_sites")[2].at("offset") == 8 &&
          pair.at("pair_element") == 1 && pair.at("displacement") == -8 &&
          pair.at("pointee_accesses") == Json::array({Field(0, 64), Field(52, 32)}) &&
          pair.at("pointee_sites").size() == 2 &&
          pair.at("pointee_sites")[0].at("offset") == 12 &&
          pair.at("pointee_sites")[1].at("offset") == 16 &&
          summary.at("calls")[0].at("target_base_source") ==
              Json{{"kind", "load"}, {"byte_offset", 4}, {"pair_element", 1}}, summary.dump());
}

void RetryLoads(const string& cli, const string& clang, const string& linker) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      ".inst 0xd503245f\nldr x8,[x0,#24]\nldr x9,[x8,#8]\nblr x9\nret");
  const auto& view = row.at("conditional_reading");
  const auto& nodes = view.at("target_base_loads");
  Require(row.at("refused") == "requires_bti" && !view.at("observed_extensions").empty() &&
          !row.value("call_summary", Json::object()).contains("target_base_loads") &&
          nodes.size() == 1 && nodes.at(0).at("byte_offset") == 4 &&
          nodes.at(0).at("pointee_accesses") == Json::array({Field(8, 64)}) &&
          view.at("calls").at(0).at("target_base_source").at("byte_offset") == 4, row.dump());
  const auto text = Read("out/" + view.at("path").get<string>());
  CheckRoot(view.at("calls").at(0), text, 0, {0});
  Require(text.find("Pointer load at +4 from [reg0 + 24]") != string::npos, text);
}

void LoadBoundary(const string& cli, const string& clang, const string& linker,
                  const string& setup, const Json& expected) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, setup + "ldr x8,[x4,#8]; ldr x9,[x8]; blr x9; ret");
  const auto& summary = row.at("call_summary");
  const auto& nodes = summary.at("target_base_loads");
  Require(nodes.size() == 1 && nodes.at(0).value("base_source", Json(nullptr)) == expected, nodes.dump());
  const auto& node = nodes.at(0);
  const bool anchored = !expected.is_null() && expected.at("kind") == "pc_relative" &&
                        !expected.contains("computed_index");
  Require(node.contains("linked_address") == anchored && !node.contains("slot_import"), node.dump());
  if (anchored) {
    const auto& address = node.at("linked_address");
    Require(address.at("va") == row.at("va").get<std::uint64_t>() + 32 + 8 &&
            address.at("requires_bias_multiple_of") == 1, node.dump());
  }
}

void IndexedBase(const string& cli, const string& clang, const string& linker, bool scaled) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, scaled ?
      "adr x4,.+32; ldr x8,[x4,x1,lsl #3]; ldr x9,[x8]; blr x9; ret" :
      "adr x4,.+32; ldr x8,[x4,x1]; ldr x9,[x8]; blr x9; ret");
  const auto& node = row.at("call_summary").at("target_base_loads").at(0);
  Require(node.at("base_source").at("kind") == "pc_relative" &&
          node.at("index").at("scale") == (scaled ? 8 : 1) &&
          !node.contains("linked_address") && !node.contains("slot_import"), node.dump());
}

void BaseSource(const string& cli, const string& clang, const string& linker,
                const string& setup, const Json& expected, const string& note = {}, bool big = false) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, setup + "ldr x9,[x8,#16]; blr x9; ret", big);
  const auto& call = row.at("call_summary").at("calls").back();
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  Require(call.at("target_load").at("base_register") == 8 &&
          call.at("implementation") == "unknown" && !row.contains("source"), row.dump());
  if (expected.is_null()) {
    Require(!call.contains("target_base_source") && text.find("base from ") == string::npos, call.dump() + text);
  } else {
    Require(call.contains("target_base_source") && call.at("target_base_source") == expected &&
            text.find("base from " + note) != string::npos, call.dump() + text);
    if (expected.at("kind") == "normal_response" && expected.at("register") == 8)
      Require(!call.contains("target_base_calculation") && !call.contains("target_slot_import") &&
              !call.contains("target_va") && !call.contains("target_root"), call.dump());
    if (expected.at("kind") == "stack_pointer")
      Require(!row.at("call_summary").contains("target_base_loads"), row.dump());
  }
}

Json ComputedIndex(unsigned reg, unsigned offset, unsigned width = 64, bool sign = false,
                   unsigned stride = 1, bool subtract = false) {
  return {{"index_register", reg}, {"index_offset", offset}, {"index_bits", width},
          {"sign_extend", sign}, {"stride_bytes", stride}, {"subtract", subtract}};
}

void JoinedBaseAddresses(const string& cli, const string& clang, const string& linker, bool big) {
  const string split = "cbz x2,1f; add x8,x4,#16; b 2f; 1: add x8,x4,#24; sub x8,x8,#8; 2: ";
  BaseSource(cli, clang, linker, split, {{"kind","entry"},{"register",4},{"addend",16}},
             "entry reg4 + 16", big);
  BaseSource(cli, clang, linker, "ldr x4,[x0]; " + split + "sub x8,x8,#8; ",
             {{"kind","load"},{"byte_offset",0},{"addend",8}}, "load at +0 + 8", big);
  BaseSource(cli, clang, linker, "ldp x5,x4,[x0]; " + split,
             {{"kind","load"},{"byte_offset",0},{"pair_element",1},{"addend",16}},
             "load at +0 element 1 + 16", big);
  BaseSource(cli, clang, linker, "blr x1; mov x4,x0; " + split,
             {{"kind","normal_response"},{"byte_offset",0},{"register",0},{"addend",16}},
             "reg0 after normal response at +0 + 16", big);
  BaseSource(cli, clang, linker, "adr x4,.+32; " + split,
             {{"kind","pc_relative"},{"pc_offset",0},{"alignment",1},{"addend",48}},
             "pc(+0) + 48", big);
  BaseSource(cli, clang, linker, "sub x4,sp,#32; " + split,
             {{"kind","stack_pointer"},{"byte_offset",0},{"addend",-16}}, "sp at +0 -16", big);
  BaseSource(cli, clang, linker, "csel x4,x5,x6,eq; " + split,
             {{"kind","selection"},{"byte_offset",0},{"nzcv_mask",0xf0f0},{"true_register",5},
              {"false_register",6},{"false_action","identity"},{"addend",16}},
             "selection at +0 (NZCV mask 61680 ? reg5 : reg6) + 16", big);
  BaseSource(cli, clang, linker, "mov x8,x4; cbz x2,1f; ldr w5,[x8],#16; b 2f; 1: add x8,x8,#16; 2: ",
             {{"kind","entry"},{"register",4},{"addend",16}}, "entry reg4 + 16", big);
  BaseSource(cli, clang, linker, split + "add x8,x8,x3; ",
             {{"kind","entry"},{"register",4},{"addend",16},{"computed_index",ComputedIndex(3,20)}},
             "entry reg4 + 16 + u64(reg3) * 1 (index at +20)", big);
  for (auto setup : {"cbz x2,1f; add x8,x4,#16; b 2f; 1: add x8,x4,#8; 2: ",
                     "cbz x2,1f; add x8,x4,#16; b 2f; 1: add w8,w4,#16; 2: ",
                     "cbz x2,1f; add x8,x4,#16; b 2f; 1: add x8,x5,#16; 2: ",
                     "cbz x2,1f; adr x8,.+32; b 2f; 1: adr x8,.+24; 2: ",
                     "cbz x2,1f; sub x8,sp,#16; b 2f; 1: sub x8,sp,#16; 2: ",
                     "cbz x2,1f; csel x8,x5,x6,eq; b 2f; 1: csel x8,x5,x6,eq; 2: ",
                     "ldp x4,x5,[x0]; cbz x2,1f; add x8,x4,#16; b 2f; 1: add x8,x5,#16; 2: ",
                     "cbz x2,1f; ldr x4,[x0]; b 2f; 1: ldr x4,[x0]; 2: add x8,x4,#16; ",
                     "cbz x2,1f; blr x1; b 2f; 1: blr x1; 2: add x8,x0,#16; ",
                     "mov x8,x4; 1: add x8,x8,#8; cbnz x2,1b; "})
    BaseSource(cli, clang, linker, setup, nullptr, {}, big);
}

void SelectedPointer(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "cmp x1,x2; csel x8,x8,x5,eq; mov x5,x0; cmp x2,x3; sub x8,x8,#8; "
      "ldr x19,[x8,#24]; blr x19; blr x19; ret", big);
  const Json source{{"kind", "selection"}, {"byte_offset", 4}, {"nzcv_mask", 0xf0f0},
                    {"true_register", 8}, {"false_register", 5}, {"false_action", "identity"},
                    {"addend", -8}};
  for (const auto* key : {"call_summary", "reading"}) {
    const auto& calls = row.at(key).at("calls");
    Require(calls.size() == 2 && calls[0].at("target_base_source") == source &&
            calls[0].at("target_load").at("displacement") == 24 &&
            calls[1].at("conditional_target_load").at("base_source") == source &&
            !calls[1].contains("target_base_source") && !calls[0].contains("target_root") &&
            !calls[0].contains("target_slot_import") && !row.contains("source"), calls.dump());
  }
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  Require(text.find("selection at +4 (NZCV mask 61680 ? reg8 : reg5) -8") != string::npos, text);
}

void SelectionInputs(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "ldp x10,x11,[x0]; add x11,x11,#24; csel x10,x11,x10,eq; "
      "csel x8,x10,x3,ne; ldr x19,[x8]; blr x19; blr x19; ret", big);
  const auto& summary = row.at("call_summary");
  const auto& choices = summary.at("target_base_selections");
  const auto& loads = summary.at("target_base_loads");
  Require(choices.size() == 2 && choices[0].at("byte_offset") == 12 &&
          choices[0].at("true_source").at("kind") == "selection" &&
          choices[0].at("true_source").at("byte_offset") == 8 &&
          choices[0].at("false_source") == Json{{"kind", "entry"}, {"register", 3}} &&
          choices[1].at("byte_offset") == 8 &&
          choices[1].at("true_source") == Json{{"kind", "load"}, {"byte_offset", 0},
                                               {"pair_element", 1}, {"addend", 24}} &&
          choices[1].at("false_source") == Json{{"kind", "load"}, {"byte_offset", 0},
                                                {"pair_element", 0}}, choices.dump());
  Require(loads.size() == 2 && loads[0].at("pair_element") == 1 && loads[1].at("pair_element") == 0 &&
          loads[0].at("selection_input_only") && loads[1].at("selection_input_only") &&
          !summary.at("calls")[0].contains("target_root") &&
          !row.at("reading").contains("target_base_selections") && !row.contains("source"), summary.dump());
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  Require(text.find("Selection at +12, true input from selection at +8") != string::npos &&
          text.find("false input from entry reg3") != string::npos, text);
}

void SelectionFlags(const string& cli, const string& clang, const string& linker,
                    const string& setup, std::optional<unsigned> writer,
                    std::optional<bool> holds, bool big = false) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, setup +
      "csel x8,x0,x1,eq; cmp x2,x3; ldr x9,[x8]; blr x9; ret; 2: ret", big);
  const auto& summary = row.at("call_summary");
  const auto& pick = summary.at("target_base_selections").at(0);
  const auto& call = summary.at("calls").back();
  Require(pick.contains("flags_offset") == writer.has_value() &&
          (!writer || pick.at("flags_offset") == *writer) &&
          pick.contains("condition_holds") == holds.has_value() &&
          (!holds || pick.at("condition_holds") == *holds) &&
          !call.contains("target_root") && !call.contains("target_slot_import") &&
          !row.contains("source"), summary.dump());
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  if (writer) Require(text.find("flags last written at +" + std::to_string(*writer)) != string::npos, text);
  if (holds) Require(text.find(*holds ? "condition always true" : "condition always false") != string::npos, text);
}

void PartialSelection(const string& cli, const string& clang, const string& linker) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "blr x4; mov x8,x0; cbz x3,1f; mov x8,x1; 1: csneg x8,x8,x0,ne; ldr x9,[x8]; blr x9; ret");
  const auto& summary = row.at("call_summary");
  const auto& inputs = summary.at("target_base_selections");
  Require(inputs == Json::array({Json{{"byte_offset", 16},
          {"false_source", {{"kind", "normal_response"}, {"byte_offset", 0}, {"register", 0}}}}}) &&
          summary.at("calls").back().at("target_base_source").at("false_action") == "negate" &&
          !summary.contains("target_base_loads"), summary.dump());
}

void RetrySelection(const string& cli, const string& clang, const string& linker) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      ".inst 0xd503245f; ldr x8,[x0]; ldr x10,[x8,#16]; csel x9,x8,x10,eq; ldr x11,[x9]; blr x11; ret");
  const auto& view = row.at("conditional_reading");
  const auto& inputs = view.at("target_base_selections");
  const auto& loads = view.at("target_base_loads");
  Require(row.at("refused") == "requires_bti" &&
          !row.value("call_summary", Json::object()).contains("target_base_selections") &&
          inputs.size() == 1 && inputs[0].at("byte_offset") == 12 &&
          inputs[0].at("true_source").at("byte_offset") == 4 &&
          inputs[0].at("false_source").at("byte_offset") == 8 &&
          loads.size() == 2 && !loads[0].contains("selection_input_only") &&
          loads[0].at("pointee_accesses") == Json::array({Field(16, 64)}) &&
          loads[1].at("selection_input_only") && loads[1].at("base_source") == inputs[0].at("true_source"),
          view.dump());
}

void SelectionChain(const string& cli, const string& clang, const string& linker, unsigned count) {
  cli_fixture::Workspace workspace;
  string body = "ldr x8,[x0]; ";
  for (unsigned i = 0; i < count; ++i) body += "csel x8,x8,x1,ne; ";
  const auto row = Export(cli, clang, linker, body + "ldr x9,[x8]; blr x9; ret");
  const auto& summary = row.at("call_summary");
  const auto& choices = summary.at("target_base_selections");
  Require(choices.size() == count && summary.at("target_base_loads").size() == 1, "selection count");
  for (unsigned i = 0; i < count; ++i) {
    const auto& node = choices[count - 1 - i];
    Require(node.at("byte_offset") == 4 * (i + 1) && node.at("true_source").at("byte_offset") == 4 * i &&
            node.at("true_source").at("kind") == (i ? "selection" : "load") &&
            node.at("false_source") == Json{{"kind", "entry"}, {"register", 1}}, node.dump());
  }
}

void ComputedPointer(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "ldr x8,[x0]; add x8,x8,#32; sub x11,x8,w3,sxtw #3; mov x3,x2; "
      "sub x12,x11,#8; ldr x19,[x12,#16]; blr x19; blr x19; ret", big);
  const auto term = ComputedIndex(3, 8, 32, true, 8, true);
  const Json base{{"kind", "load"}, {"byte_offset", 0}, {"addend", 24}, {"computed_index", term}};
  for (const auto* key : {"call_summary", "reading"}) {
    const auto& calls = row.at(key).at("calls");
    Require(calls.size() == 2 && calls[0].at("target_base_source") == base &&
            calls[1].at("conditional_target_load").at("base_source") == base &&
            !calls[1].contains("target_root") && !calls[0].contains("target_slot_import"), calls.dump());
  }
  const auto& node = row.at("call_summary").at("target_base_loads").at(0);
  const auto& site = node.at("pointee_sites").at(0);
  Require(!node.contains("pointee_accesses") && site.at("offset") == 20 &&
          site.at("displacement") == 40 && site.at("index_role") == "physical", node.dump());
  for (const auto& [name, value] : term.items()) Require(site.at(name) == value, site.dump());
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  Require(text.find("base from load at +0 + 24 - i32(reg3) * 8 (index at +8)") != string::npos &&
          text.find("index at access") == string::npos, text);
}

void SharedIndex(const string& cli, const string& clang, const string& linker, bool rejected_first) {
  cli_fixture::Workspace workspace;
  const string two_steps = "ldr x9,[x10]; blr x9; ret; ";
  const string two_sites = "ldr x9,[x8,x4,lsl #3]; blr x9; ret; ";
  const auto row = Export(cli, clang, linker,
      "ldr x8,[x0]; add x8,x8,w2,uxtw #3; add x10,x8,x2; cbz x1,1f; " +
      (rejected_first ? two_steps : two_sites) + "1: " + (rejected_first ? two_sites : two_steps));
  const auto& summary = row.at("call_summary");
  const auto& calls = summary.at("calls");
  const auto& nodes = summary.at("target_base_loads");
  const auto& accepted = calls.at(rejected_first ? 1 : 0);
  Require(calls.size() == 2 && !calls.at(rejected_first ? 0 : 1).contains("target_base_source") &&
          accepted.at("target_base_source").at("computed_index") == ComputedIndex(2, 4, 32, false, 8) &&
          accepted.at("target_load").at("index").at("register") == 4 &&
          nodes.size() == 1 && !nodes[0].contains("pointee_sites") &&
          !nodes[0].contains("pointee_accesses"), summary.dump());
}

void AdjustedAddress(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "nop; adrp x12,-4096; add x13,x12,#96; cbz w1,1f; mov x14,x13; b 2f; "
      "1: mov x14,x13; 2: sub x14,x14,#8; ldr x19,[x14,#24]; blr x19; blr x19; ret", big);
  const Json base{{"kind", "pc_relative"}, {"pc_offset", 4}, {"alignment", 4096}, {"addend", -4008}};
  for (const auto* view : {"reading", "call_summary"}) {
    const auto& calls = row.at(view).at("calls");
    Require(calls.size() == 2 && calls[0].at("target_base_source") == base &&
            calls[0].at("target_load").at("displacement") == 24 &&
            calls[1].at("conditional_target_load").at("base_source") == base &&
            !calls[1].contains("target_base_source") && !calls[1].contains("target_slot_import"),
            calls.dump());
  }
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  Require(text.find("base from align_down(pc(+4), 4096) -4008") != string::npos, text);
}

void SingleSlot(const string& cli, const string& clang, const string& linker,
                const string& body, unsigned bits, unsigned offset = 0) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, body + "; ret");
  const auto& edge = row.at("call_summary").at("calls").back();
  const auto& reading = row.at("reading");
  const auto& site = reading.at("calls").back();
  const auto text = Read("out/" + reading.at("path").get<string>());
  Require(!row.contains("source") && !edge.contains("pre_transfer_values") &&
          edge.at("implementation") == "unknown" && !site.contains("input_origins"), row.dump());
  if (!bits) {
    Require(!site.contains("pre_transfer_values") && text.find("pre-transfer state only") == string::npos,
            site.dump() + text);
    return;
  }
  const auto& values = site.at("pre_transfer_values");
  const auto& value = values.front();
  Require(edge.contains("target_load") && values.size() == 1 && value.at("register") == 3 &&
          value.at("definition_bits") == bits && value.at("definition_offset") == offset &&
          text.find("pre-transfer state only: reg[3]:" + std::to_string(bits) + "=" +
                    value.at("expression").get<string>()) != string::npos, site.dump() + text);
}

void ComputedTargets(const string& cli, const string& clang, const string& linker, bool big) {
  for (const bool sign : {false, true}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        sign ? "sxtw x9,w4; br x9" : "mov w9,w4; br x9", big);
    const auto& region = row.at("entry_region");
    const auto& nodes = region.at("target_sources");
    const auto& stop = region.at("transfers").at(0);
    Require(nodes.size() == 3 && nodes[0].at("operator") == "+" &&
            nodes[0].at("right_extension") == Json{{"bits", 32}, {"signed", sign}} &&
            nodes[1].at("expression").at("absolute") == 0 && nodes[2].at("entry_register") == 4 &&
            !stop.contains("target_entry_register") && !stop.contains("target_expression") &&
            !stop.contains("target_va") && !row.contains("source"), row.dump());
  }
  {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        "lsl x8,x3,#4; ldr x7,[x2]; csel x9,x7,x8,eq; cbz x1,1f; br x9; 1: br x9", big);
    const auto& region = row.at("entry_region");
    const auto& nodes = region.at("target_sources");
    const auto& stops = region.at("transfers");
    Require(stops.size() == 2 && stops[0].at("target_source_index") == 0 &&
            stops[1].at("target_source_index") == 0 && nodes.size() == 5 &&
            nodes[0].at("alternatives") == Json::array({1, 2}) &&
            region.at("prior_loads").size() == 1 && !row.contains("source"), row.dump());
  }
  for (const bool subtract : {false, true}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        string("mov w7,#24; mov x8,#4; ") + (subtract ? "smsubl" : "umaddl") +
        " x9,w3,w7,x8; blr x9; ret", big);
    const auto& region = row.at("entry_region");
    const auto& stop = region.at("transfers").at(0);
    const auto& nodes = region.at("target_sources");
    Require(nodes.size() == 5 && stop.at("target_source_index") == 0 &&
            nodes[0].at("operator") == (subtract ? "-" : "+") &&
            nodes[0].at("left") == 1 && nodes[0].at("right") == 2 &&
            nodes[1].at("expression").at("absolute") == 4 &&
            nodes[2].at("operator") == "*" && nodes[2].at("bits") == 64 &&
            nodes[2].at("left_extension") == Json{{"bits", 32}, {"signed", subtract}} &&
            nodes[2].at("left") == 3 && nodes[2].at("right") == 4 &&
            nodes[3].at("entry_register") == 3 && nodes[4].at("expression").at("absolute") == 24 &&
            !stop.contains("target_entry_register") && !stop.contains("target_va") &&
            !region.contains("prior_loads") && !row.contains("source"), row.dump());
    const auto text = Read("out/" + region.at("path").get<string>());
    Require(text.find(subtract ? "u64(i32(#3) * #4)" : "u64(u32(#3) * #4)") != string::npos, text);
  }
  {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, "lsl x8,x3,#4; eor x9,x8,x8,ror #9; br x9", big);
    const auto& nodes = row.at("entry_region").at("target_sources");
    Require(nodes.size() == 4 && nodes[0].at("left") == 1 && nodes[0].at("right") == 1 &&
            nodes[0].at("right_shift").at("distance") == 9 && nodes[1].at("operator") == "*" &&
            !nodes[1].contains("left_extension") && nodes[2].at("entry_register") == 3 &&
            nodes[3].at("expression").at("absolute") == 16, row.dump());
  }
  for (bool nested : {false, true}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        string("sub x4,x0,#16; add x5,x4,w1,sxtw #2; ") +
        (nested ? "ldr w7,[x2]; eor x5,x5,x7,ror #9; br x5" : "br x5"), big);
    const auto& region = row.at("entry_region");
    const auto& stop = region.at("transfers").at(0);
    const auto& nodes = region.at("target_sources");
    const Json expected{{"kind", "entry"}, {"register", 0}, {"addend", -16}, {"index_register", 1},
                        {"index_bits", 32}, {"sign_extend", true}, {"subtract", false}, {"stride_bytes", 4}};
    Require(nodes.size() == (nested ? 3 : 1) && nodes.at(nested ? 1 : 0).at("entry_address") == expected &&
            stop.at("target_source_index") == 0 && !stop.contains("target_entry_register") &&
            !stop.contains("target_va") && !stop.contains("target_load") && !row.contains("source"), row.dump());
    if (nested)
      Require(nodes[0].at("right_shift").at("kind") == "rotr" && nodes[2].at("scalar_read").at("bits") == 32,
              row.dump());
    const auto text = Read("out/" + region.at("path").get<string>());
    Require(text.find("entry reg0 -16 + i32(entry reg1) * 4") != string::npos, text);
  }
  struct Case { string instruction, symbol; };
  for (const auto& example : {Case{"add", "+"}, Case{"sub", "-"}, Case{"and", "&"},
                              Case{"orr", "|"}, Case{"eor", "^"}}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, "ldr x5,[x0]; ldr x6,[x1]; " +
                            example.instruction + " x6,x6,x5; br x6", big);
    const auto& region = row.at("entry_region");
    const auto& stop = region.at("transfers").at(0);
    const auto& nodes = region.at("target_sources");
    const auto& loads = region.at("prior_loads");
    const Json binary{{"operator", example.symbol}, {"bits", 64}, {"left", 1}, {"right", 2}};
    Require(!row.contains("source") && !stop.contains("target_va") && !stop.contains("target_load") &&
            stop.at("target_source_index") == 0 && nodes.size() == 3 && nodes[0] == binary &&
            loads.at(nodes[1].at("prior_load").get<unsigned>()).at("byte_offset") == 4 &&
            loads.at(nodes[2].at("prior_load").get<unsigned>()).at("byte_offset") == 0, row.dump());
    const auto text = Read("out/" + region.at("path").get<string>());
    Require(text.find("source #0 = u64(#1 " + example.symbol + " #2)") != string::npos, text);
  }
  {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        "ldr x5,[x0]; ldr x6,[x1]; csel x7,x5,x6,eq; add x8,x7,x7; blr x8; ret", big);
    const auto& region = row.at("entry_region");
    const auto& nodes = region.at("target_sources");
    Require(nodes.size() == 4 && nodes[0].at("left") == 1 && nodes[0].at("right") == 1 &&
            nodes[1].at("alternatives") == Json::array({2, 3}) && region.at("prior_loads").size() == 2,
            row.dump());
  }
  for (const string code : {"add w5,w5,w6", "sub x5,x5,w6,sxtw"}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, "ldr x5,[x0]; ldr x6,[x1]; " + code + "; br x5", big);
    const auto& region = row.at("entry_region");
    const auto& root = region.at("target_sources").at(0);
    const bool word = code.starts_with("add");
    Require(root.at("bits") == (word ? 32 : 64) && root.at("operator") == (word ? "+" : "-") &&
            !root.contains("left_extension") && root.contains("right_extension") == !word &&
            (word || root.at("right_extension") == Json{{"bits", 32}, {"signed", true}}) &&
            region.at("prior_loads").size() == 2 && !region.at("transfers").at(0).contains("target_load"),
            code + row.dump());
  }
  for (bool sign : {false, true}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        string("sub w7,w0,#17; mov w8,#12; ") + (sign ? "smull" : "umull") +
        " x9,w7,w8; adr x10,.; add x11,x10,x9; br x11", big);
    const auto& region = row.at("entry_region");
    const auto& nodes = region.at("target_sources");
    const auto& product = nodes.at(2);
    const auto& delta = nodes.at(3);
    const Json extension{{"bits", 32}, {"signed", sign}};
    Require(nodes.size() == 7 && nodes[0].at("operator") == "+" && nodes[0].at("right") == 2 &&
            nodes[1].at("expression").at("pc_offset") == 12 && product.at("operator") == "*" &&
            product.at("bits") == 64 && product.at("left") == 3 && product.at("right") == 4 &&
            product.at("left_extension") == extension && product.at("right_extension") == extension &&
            delta.at("bits") == 32 && delta.at("operator") == "-" && delta.at("left") == 5 &&
            delta.at("right") == 6 && nodes[4].at("expression").at("absolute") == 12 &&
            nodes[5].at("entry_register") == 0 && nodes[6].at("expression").at("absolute") == 17 &&
            !region.contains("prior_loads") && !row.contains("source"), row.dump());
    const auto text = Read("out/" + region.at("path").get<string>());
    Require(text.find(sign ? "u64(i32(#3) * i32(#4))" : "u64(u32(#3) * u32(#4))") != string::npos &&
            text.find("u32(#5 - #6)") != string::npos, text);
  }
  {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        "ldr x9,[x0]; ldr x8,[x1]; add x8,x8,#4; 1: csel x9,x9,x8,eq; cbnz x2,1b; br x9", big);
    const auto& region = row.at("entry_region");
    const auto& nodes = region.at("target_sources");
    Require(nodes.size() == 5 && nodes.at(0).at("alternatives").size() == 2 &&
            nodes.at(2).at("operator") == "+" && nodes.at(4).at("expression").at("absolute") == 4 &&
            region.at("prior_loads").size() == 2, row.dump());
  }
  struct ShiftCase { string code, kind; unsigned bits, distance; bool extend = false; };
  const ShiftCase shifts[] = {
      {"add w5,w5,w6,lsl #2", "shl", 32, 2},
      {"sub x5,x5,w6,sxtw #1", "shl", 64, 1, true},
      {"eor x5,x5,x6,lsr #3", "lshr", 64, 3},
      {"and w5,w5,w6,asr #31", "ashr", 32, 31},
      {"orr x5,x5,x6,ror #63", "rotr", 64, 63},
  };
  for (const auto& example : shifts) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, "ldr x5,[x0]; ldr x6,[x1]; " + example.code + "; br x5", big);
    const auto& region = row.at("entry_region");
    const auto& root = region.at("target_sources").at(0);
    const Json shift{{"kind", example.kind}, {"distance", example.distance}};
    Require(root.at("bits") == example.bits && root.at("right_shift") == shift &&
            root.contains("right_extension") == example.extend &&
            (!example.extend || root.at("right_extension") == Json{{"bits", 32}, {"signed", true}}) &&
            region.at("prior_loads").size() == 2 && !row.contains("source"), row.dump());
    const auto text = Read("out/" + region.at("path").get<string>());
    Require(text.find(example.kind + std::to_string(example.bits) + "(" +
            (example.extend ? "i32(#2)" : "#2") + ", " + std::to_string(example.distance) + ")") != string::npos, text);
  }
  struct LoadCase { string code; unsigned bits, result; bool sign; };
  const LoadCase loads[] = {
      {"ldrb w8,[x1,#3]", 8, 32, false}, {"ldrsb w8,[x1,#3]", 8, 32, true},
      {"ldrsh x8,[x1,#2]", 16, 64, true}, {"ldrh w8,[x1,x2,lsl #1]", 16, 32, false},
      {"ldr w8,[x1]", 32, 32, false}, {"ldrsw x8,[x1],#4", 32, 64, true},
  };
  for (const auto& example : loads) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, example.code + "; add x9,x0,x8,lsl #2; br x9", big);
    const auto& region = row.at("entry_region");
    const auto& nodes = region.at("target_sources");
    const auto& load = nodes.at(2).at("scalar_read");
    Require(nodes.at(0).at("right_shift").at("distance") == 2 && load.at("byte_offset") == 0 &&
            load.at("base_register") == 1 && load.at("bits") == example.bits &&
            load.at("result_bits") == example.result && load.at("sign_extend") == example.sign &&
            !load.at("value_known") && !region.contains("prior_loads") &&
            !region.at("transfers").at(0).contains("target_load") && !row.contains("source"), row.dump());
    if (load.contains("index"))
      Require(load.at("index").at("register") == 2 && load.at("index").at("scale") == 2, row.dump());
  }
  struct ProductCase { string code, operation; unsigned bits; bool wide = false, sign = false; };
  const ProductCase products[]{
      {"madd x5,x5,x6,x7", "+", 64}, {"msub w5,w5,w6,w7", "-", 32},
      {"smsubl x5,w5,w6,x7", "-", 64, true, true}, {"umaddl x5,w5,w6,x7", "+", 64, true},
      {"mneg x5,x5,x6", "-", 64}};
  for (const auto& example : products) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, "ldr x5,[x0]; ldr x6,[x1]; " + example.code + "; br x5", big);
    const auto& region = row.at("entry_region");
    const auto& nodes = region.at("target_sources");
    const auto& root = nodes.at(0);
    const auto& accumulator = nodes.at(root.at("left").get<unsigned>());
    const auto& product = nodes.at(root.at("right").get<unsigned>());
    Require(nodes.size() == 5 && root.at("operator") == example.operation && root.at("bits") == example.bits &&
            !root.contains("left_extension") && !root.contains("right_extension") &&
            (example.code.starts_with("mneg") ? accumulator.at("expression").at("absolute") == 0
                                              : accumulator.at("entry_register") == 7) &&
            product.at("operator") == "*" && product.at("bits") == example.bits &&
            region.at("prior_loads").size() == 2 && !row.contains("source") &&
            !region.at("transfers").front().contains("target_load"), example.code + row.dump());
    for (const string key : {"left", "right"}) {
      const auto& input = nodes.at(product.at(key).get<unsigned>());
      const auto& load = region.at("prior_loads").at(input.at("prior_load").get<unsigned>());
      Require(load.at("base_register") == (key == "left" ? 0 : 1) &&
              product.contains(key + "_extension") == example.wide &&
              (!example.wide || product.at(key + "_extension") == Json{{"bits", 32}, {"signed", example.sign}}),
              example.code + row.dump());
    }
  }
  if (!big) for (unsigned count : {200, 201, 402, 804}) {
    cli_fixture::Workspace workspace;
    string body = "ldr x9,[x1]\n";
    for (unsigned i = 0; i < count; ++i) body += "msub x9,x9,x9,x9\n";
    const auto row = Export(cli, clang, linker, body + "br x9");
    const auto& region = row.at("entry_region");
    const auto& nodes = region.at("target_sources");
    Require(region.at("prior_loads").size() == 1 && nodes.size() == 2 * count + 1,
            "unexpected product growth at " + std::to_string(count));
    unsigned id = region.at("transfers").front().at("target_source_index");
    for (unsigned i = 0; i < count; ++i) {
      const auto& difference = nodes.at(id);
      const auto& product = nodes.at(difference.at("right").get<unsigned>());
      id = difference.at("left");
      Require(difference.at("operator") == "-" && product.at("operator") == "*" &&
              product.at("left") == id && product.at("right") == id, difference.dump());
    }
    Require(nodes.at(id).at("prior_load") == 0, nodes.at(id).dump());
  }
  for (const string code : {"lsl x7,x0,#4; adc x6,x6,x2; csel x5,x7,x6,ne",
                            "adc x7,x0,x1; madd x5,x5,x6,x7", "1: smsubl x5,w0,w6,x5; cbnz x2,1b",
                            "adc x5,x5,x6; add x5,x6,x5,lsl #3",
                            "adc x5,x5,x6", "1: add x5,x5,x6; cbnz x2,1b",
                            "1: sub x7,x5,x6; csel x5,x7,x6,eq; cbnz x2,1b"}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, "ldr x5,[x0]; ldr x6,[x1]; " + code + "; br x5", big);
    const auto& region = row.at("entry_region");
    Require(!region.contains("target_sources") && !region.contains("prior_loads") &&
            !region.at("transfers").at(0).contains("target_source_index"), code + row.dump());
  }
}

void EntryChoices(const string& cli, const string& clang, const string& linker, bool big) {
  struct Case { string code; unsigned loads; unsigned stops = 1; Json other = nullptr; };
  const Case examples[] = {
      {"cbz x0,1f; ldr x9,[x1]; b 2f; 1: ldr x9,[x1]; 2: br x9", 2},
      {"ldp x9,x10,[x1]; cmp x0,#0; csel x11,x9,x10,eq; blr x11; ret", 2},
      {"ldr x9,[x0]; adr x10,.; csel x11,x9,x10,ne; br x11", 1, 1,
       {{"expression", {{"pc_offset", 4}, {"alignment", 1}, {"addend", 0}}}}},
      {"ldr x9,[x0]; csel x11,x9,x1,ne; br x11", 1, 1, {{"entry_register", 1}}},
      {"ldr x9,[x0]; ldr x8,[x1]; 1: csel x9,x9,x8,eq; cbnz x2,1b; br x9", 2},
      {"ldr x9,[x0]; ldr x8,[x1]; csel x11,x9,x8,eq; cbz x2,1f; br x11; 1: br x11", 2, 2},
      {"ldr x9,[x0]; ldr w8,[x1]; csel x11,x9,x8,eq; br x11", 1, 1,
       {{"scalar_read", {{"byte_offset", 4}, {"bits", 32}, {"result_bits", 32}, {"base_register", 1},
                         {"base_source", {{"kind", "entry"}, {"register", 1}}},
                         {"displacement", 0}, {"sign_extend", false}, {"value_known", false}}}}},
      {"ldr x9,[x0]; ldar w8,[x1]; csel x11,x9,x8,eq; br x11", 0},
      {"ldr x9,[x0]; ldr x8,[x1]; csel w11,w9,w8,eq; br x11", 0},
      {"ldr x9,[x0]; ldr x8,[x1]; csinc x11,x9,x8,eq; br x11", 0},
      {"ldr x9,[x0]; ldr x8,[x1]; adc x8,x8,x3; 1: csel x9,x9,x8,eq; cbnz x2,1b; br x9", 0},
  };
  for (const auto& example : examples) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, example.code, big);
    const auto detail = example.code + row.dump();
    Require(row.contains("entry_region") && !row.contains("source"), detail);
    const auto& region = row.at("entry_region");
    Require(region.at("transfers").size() == example.stops &&
            region.contains("target_sources") == bool(example.loads) &&
            region.contains("prior_loads") == bool(example.loads), detail);
    for (const auto& stop : region.at("transfers"))
      Require(!stop.contains("target_va") && !stop.contains("target_load") &&
              !stop.contains("target_expression") &&
              stop.value("target_source_index", -1) == (example.loads ? 0 : -1), detail);
    if (!example.loads) continue;
    const auto& nodes = region.at("target_sources");
    const auto& loads = region.at("prior_loads");
    Require(nodes.size() == 3 && nodes[0].at("alternatives") == Json::array({1, 2}) &&
            loads.size() == example.loads, detail);
    unsigned reads = 0;
    for (unsigned i : {1, 2}) {
      if (nodes[i].contains("prior_load")) Require(nodes[i].at("prior_load") == reads++, detail);
      else {
        auto expected = example.other;
        if (expected.contains("expression"))
          expected["target_location"] = {{"function", "function_0"}, {"byte_offset", 4},
              {"linked_target_va", row.at("va").get<std::uint64_t>() + 4}, {"scope", "physical_only"},
              {"requires_bias_multiple_of", 1}};
        Require(nodes[i] == expected, detail);
      }
    }
    Require(reads == example.loads, detail);
    if (reads == 2)
      Require(loads[0].at("byte_offset") != loads[1].at("byte_offset") ||
              loads[0].at("pair_element") != loads[1].at("pair_element"), detail);
    const auto text = Read("out/" + region.at("path").get<string>());
    Require(text.find("from source #0") != string::npos && text.find("source #0 = one of #1 #2") != string::npos, text);
  }
  if (big) return;
  for (unsigned count : {200, 201, 402, 804}) {
    cli_fixture::Workspace workspace;
    string body = "ldr x9,[x1]\n";
    for (unsigned i = 1; i < count; ++i) body += "ldr x8,[x2]; csel x9,x9,x8,eq\n";
    const auto row = Export(cli, clang, linker, body + "br x9");
    const auto& region = row.at("entry_region");
    Require(region.at("prior_loads").size() == count && region.at("target_sources").size() == 2 * count - 1,
            "unexpected source growth at " + std::to_string(count));
  }
}

void EntryLocations(const string& cli, const string& clang, const string& linker, bool big) {
  for (bool mixed : {false, true}) {
    cli_fixture::Workspace workspace;
    const string setup = ".pushsection .data\n.balign 8\nslots: .quad local,action,callback\n"
                         ".type callback,%function\n.popsection\n"
                         "adr x1,slots; ldp x5,x6,[x1]; ldr x7,[x1,#16]; cmp x0,#0; "
                         "csel x8,x5,x6,eq; csel x9,x8,x7,lt; adr x10,local; csel x11,x9,x10,ne; ";
    const auto row = Export(cli, clang, linker, setup +
        (mixed ? "eor x11,x11,x2; " : "") + "br x11; local: ret", big);
    const auto& region = row.at("entry_region");
    const auto& stop = region.at("transfers").at(0);
    Require(!row.contains("source") && !stop.contains("target_va") && !stop.contains("target_location") &&
            !stop.contains("target_load") && region.at("prior_loads").size() == 3, row.dump());
    unsigned initial = 0, definition = 0, imported = 0, pc = 0;
    for (const auto& node : region.at("target_sources")) {
      if (node.contains("target_location")) {
        const auto& location = node.at("target_location");
        Require(node.contains("expression") && location.at("scope") == "physical_only" &&
                location.at("byte_offset") == 36 && location.at("requires_bias_multiple_of") == 1, row.dump());
        ++pc;
      }
      for (const auto key : {"initial_code_slot", "slot_definition", "slot_import"}) {
        if (!node.contains(key)) continue;
        const auto& slot = node.at(key);
        Require(node.contains("prior_load") && !slot.at("value_known") &&
                slot.at("requires_bias_multiple_of") == 1, row.dump());
        if (slot.contains("linked_target_va")) {
          Require(slot.at("byte_offset") == 36 && slot.at("image_range") == "function_0", row.dump());
          ++initial;
        } else if (slot.contains("definition_va")) {
          Require(slot.at("name") == "action", row.dump());
          ++definition;
        } else {
          Require(slot.at("name") == "callback", row.dump());
          ++imported;
        }
      }
    }
    const unsigned expected = mixed ? 0 : 1;
    Require(pc == expected && initial == expected && definition == expected && imported == expected, row.dump());
    const auto text = Read("out/" + region.at("path").get<string>());
    Require((text.find("physical location function_0 +36") != string::npos) == !mixed &&
            (text.find("initial code address") != string::npos) == !mixed, text);
  }
  for (const string setup : {"adr x9,.", "adr x9,.+1", "adr x9,.+100"}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, setup + "; blr x9; ret", big);
    const auto& stop = row.at("entry_region").at("transfers").at(0);
    Require(stop.contains("target_location") == (setup == "adr x9,.") &&
            !stop.contains("target_va") && !row.contains("source"), row.dump());
  }
}

void EntryAddress(const string& cli, const string& clang, const string& linker, bool big) {
  struct Case { string code; Json expression; };
  const Json anchored{{"pc_offset", 0}, {"alignment", 1}, {"addend", -12}};
  const Case examples[] = {
      {"adr x4,.; sub x11,x4,#12; br x11", anchored},
      {"adr x4,.; mov x8,#3; sub x11,x4,x8,lsl #2; br x11", anchored},
      {"adr x4,.; mov x8,#-12; add x11,x8,x4; br x11", anchored},
      {"adr x4,.; mov x8,#-3; add x11,x4,w8,sxtw #2; br x11", anchored},
      {"adr x4,.; mov x8,#3; mov x9,#4; msub x11,x8,x9,x4; br x11", anchored},
      {"adr x4,.; mov x8,#-3; mov x9,#4; smaddl x11,w8,w9,x4; br x11", anchored},
      {"adr x4,.; mov x8,#-12; add x11,x8,w4,uxtw; br x11", nullptr},
      {"adr x4,.; mov x8,#-12; add x11,x8,x4,lsl #1; br x11", nullptr},
      {"adr x4,.; mov x8,#12; sub x11,x8,x4; br x11", nullptr},
      {"adr x4,.; add x5,x4,#12; sub x11,x5,x4; br x11", {{"absolute", 12}}},
      {"adr x4,.; adr x5,.+12; sub x11,x5,x4; br x11", nullptr},
      {"adr x4,.; mov x5,sp; sub x11,x5,x4; br x11", nullptr},
      {"adr x4,.; mov x8,#3; 1: sub x11,x4,x8,lsl #2; mov x8,#2; cbnz x0,1b; br x11", nullptr},
      {"adr x4,.-12; mov x8,#0; madd x11,x8,x2,x4; br x11", anchored},
      {"adr x4,.-12; mov x8,#0x100000000; umsubl x11,w2,w8,x4; br x11", anchored},
      {"adr x4,.-12; mov x8,#0x100000000; msub x11,x2,x8,x4; br x11", nullptr},
      {"adr x4,.-12; cbz w0,1f; mov x11,x4; b 2f; 1: mov x11,x4; 2: br x11", anchored},
      {"adr x4,.-12; sub sp,sp,#16; str x4,[sp]; ldr x11,[sp]; br x11", anchored},
      {"mov x11,#0x1234; br x11", {{"absolute", 0x1234}}},
      {"mov x11,#0; blr x11; ret", {{"absolute", 0}}},
      {"adr x11,.; cbz w0,1f; add x11,x11,#4; 1: br x11", nullptr},
      {"adr x11,.; mov w11,w11; br x11", nullptr},
      {"adr x11,.; ldr x11,[x11]; br x11", nullptr},
      {"adr x4,.; sub sp,sp,#16; str x4,[sp]; strb w0,[sp]; ldr x11,[sp]; br x11", nullptr},
  };
  for (const auto& example : examples) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, example.code, big);
    Require(row.contains("entry_region"), example.code + row.dump());
    const auto& region = row.at("entry_region");
    const auto& stop = region.at("transfers").at(0);
    Require(!row.contains("source") && !stop.contains("target_va") &&
            stop.value("target_expression", Json(nullptr)) == example.expression, example.code + row.dump());
    const auto text = Read("out/" + region.at("path").get<string>());
    Require((text.find("via register 11 = ") != string::npos) == !example.expression.is_null() &&
            text.find("incomplete_before(" + stop.at("byte_offset").dump() + ")") != string::npos, text);
  }
}

void RelativeJump(const string& cli, const string& clang, const string& linker,
                  const string& body, unsigned bits = 0, bool sign = false, unsigned shift = 0) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, body + "\nbr x11");
  const auto& stop = row.at("entry_region").at("transfers").at(0);
  Require(!row.contains("source") && stop.at("kind") == "jump" &&
          !stop.contains("target_load") && !stop.contains("target_va") &&
          stop.contains("relative_target") == bool(bits), row.dump());
  if (!bits) return;
  const auto& target = stop.at("relative_target");
  const auto& load = target.at("load");
  const auto text = Read("out/" + row.at("entry_region").at("path").get<string>());
  Require(load.at("bits") == bits && load.at("base_register") == 5 &&
          load.at("index").at("register") == 3 && target.at("signed") == sign &&
          target.at("shift") == shift && target.at("base").contains("pc_offset") &&
          load.at("byte_offset") != target.at("add_offset") &&
          text.find(" loaded at +" + load.at("byte_offset").dump() + " from [reg5") != string::npos &&
          text.find("incomplete_before(" + stop.at("byte_offset").dump() + ")") != string::npos,
          target.dump() + text);
}

void GuardedIndex(const string& cli, const string& clang, const string& linker,
                  const string& guard, std::optional<unsigned> expected, bool wide = false) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker, guard + "\n2: ldrh w4,[x5," +
      (wide ? "x3,lsl" : "w3,uxtw") + " #1]; adr x7,.; add x7,x7,w4,sxth #2; br x7\n3: ret");
  const auto& stop = row.at("entry_region").at("transfers").at(0);
  const auto& index = stop.at("relative_target").at("load").at("index");
  Require(index.contains("upper_inclusive") == expected.has_value() &&
          (!expected || index.at("upper_inclusive") == *expected), row.dump());
}

void PointerChain(const string& cli, const string& clang, const string& linker, bool big, unsigned depth,
                  bool broken = false) {
  cli_fixture::Workspace workspace;
  string data = "here: .pushsection .data\n.balign 8\nslots: .quad table0\n";
  string body = "adr x5,slots; ldr x5,[x5]\n";
  for (unsigned i = 0; i < depth; ++i) {
    const auto next = broken && i == 0 ? "0" : "table" + std::to_string(i + 1);
    data += "table" + std::to_string(i) + ": .quad 0," + next + "\n";
    body += "ldr x5,[x5,#8]\n";
  }
  const auto row = Export(cli, clang, linker, data + "table" + std::to_string(depth) +
      ": .quad here,here\n.popsection\n" + body +
      "cbz x2,1f; ldr x7,[x5]; blr x7; ret; 1: ldr x8,[x5,#8]; blr x8; ret", big);
  const auto& summary = row.at("call_summary");
  const auto& nodes = summary.at("target_base_loads");
  Require(nodes.size() == depth + 1 && summary.at("calls").size() == 2, summary.dump());
  const auto& entry = row.at("entry_region");
  const auto& prior = entry.at("prior_loads");
  Require(prior.size() == depth && entry.at("transfers").size() == 2, entry.dump());
  auto base = nodes.back().at("initial_data_va").get<std::uint64_t>();
  for (unsigned i = depth; i; --i) {
    const auto& node = nodes.at(i - 1);
    Require(!node.contains("linked_address") && !node.contains("initial_data_va") &&
            !node.at("value_known") && node.contains("base_candidate") == (!broken || i == depth), node.dump());
    if (broken && i != depth) continue;
    const auto& candidate = node.at("base_candidate");
    Require(candidate.at("base_va") == base && candidate.at("requires_base") == "initial_data" &&
            candidate.at("linked_address").at("va") == base + 8 &&
            candidate.contains("initial_data_va") == !broken, candidate.dump());
    base += 16;
    if (!broken) Require(candidate.at("initial_data_va") == base, candidate.dump());
  }
  for (unsigned i = 0; i < 2; ++i) {
    const auto& call = summary.at("calls").at(i);
    const auto& target = call.at("target_load");
    const auto& stop = entry.at("transfers").at(i);
    const auto& load = stop.at("target_load");
    Require(!stop.contains("target_va") && !load.contains("initial_code_slot") &&
            load.contains("slot_candidate") == !broken &&
            (broken || (load.at("slot_candidate") == target.at("slot_candidate") &&
                        !load.at("slot_candidate").at("initial_code_slot").at("value_known"))), stop.dump());
    const Json* read = &load.at("base_load");
    for (unsigned level = 0; level < depth; ++level) {
      const auto& expected = nodes.at(level);
      Require(!read->at("value_known") && !read->contains("linked_address") &&
              read->at("byte_offset") == expected.at("byte_offset") &&
              read->contains("base_candidate") == expected.contains("base_candidate") &&
              (!expected.contains("base_candidate") ||
               read->at("base_candidate") == expected.at("base_candidate")), read->dump());
      read = &prior.at(read->at("base_read").get<unsigned>());
    }
    Require(read->at("initial_data_va") == nodes.back().at("initial_data_va"), read->dump());
    Require(!call.contains("target_va") && call.at("implementation") == "unknown" &&
            target.contains("slot_candidate") == !broken, call.dump());
    if (!broken) Require(target.at("slot_candidate").at("initial_code_slot").at("slot_va") ==
                         base + target.at("displacement").get<unsigned>(), call.dump());
  }
  const auto text = Read("out/" + row.at("reading").at("path").get<string>());
  Require(text.find("candidate if loaded base equals initial data") != string::npos, text);
  const auto header = Read("out/" + entry.at("path").get<string>());
  Require(header.find("candidate if loaded base equals initial data") != string::npos, header);
}

void PairedPointerChain(const string& cli, const string& clang, const string& linker, bool big) {
  for (const auto& [bytes, indexed] : {std::pair{15u, false}, {16u, false}, {16u, true}}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        "here: .pushsection .data\n.balign 8\n.global middle\n.type middle,%object\n.size middle," +
        std::to_string(bytes) + "\nslots: .quad 0,middle\nmiddle: .quad 0,table\ntable: .quad 0,here\n"
        ".popsection\nadr x5,slots; ldp x7,x8,[x5]; ldp x9,x10,[x8]; " +
        (indexed ? "cmp w3,#1; b.hi 1f; ldr x11,[x10,w3,uxtw #3]; br x11; 1: ret"
                 : "ldr x11,[x10,#8]; br x11"), big);
    const auto& entry = row.at("entry_region");
    const auto& stop = entry.at("transfers").at(0);
    const auto& load = stop.at("target_load");
    const auto& base = load.at("base_load");
    const auto& seed = entry.at("prior_loads").at(base.at("base_read").get<unsigned>());
    Require(!row.contains("source") && !stop.contains("target_va") &&
            seed.at("pair_element") == 1 && base.at("pair_element") == 1 &&
            base.contains("base_candidate") == (bytes == 16) &&
            !load.contains("dispatch_table") && load.contains("initial_dispatch_table") == indexed &&
            load.contains("slot_candidate") == (bytes == 16 && !indexed), entry.dump());
    if (bytes == 16)
      Require(base.at("base_candidate").at("requires_base") == "object_definition" &&
              (indexed || load.at("slot_candidate").at("requires_base") == "initial_data"), entry.dump());
  }
}

void FixedPointerSlot(const string& cli, const string& clang, const string& linker, bool big) {
  struct Case { string declaration, value, address, key; bool adjusted = false; };
  const string object = ".global table\n.type table,%object\n.size table,16\n";
  const string external = ".type callback,%function\n";
  const Case cases[]{
      {"", "here", "ldr x7,[x9,#8]", "initial_code_slot"},
      {object + external, "callback", "ldr x7,[x9,#8]", "slot_import"},
      {object, "action", "ldr x7,[x9,#8]", "slot_definition"},
      {external, "callback", "add x9,x9,#16; ldur x7,[x9,#-8]", "slot_import", true},
      {object + ".size table,15\n", "here", "ldr x7,[x9,#8]", ""},
      {object + ".size table,0\n", "here", "ldr x7,[x9,#8]", ""},
      {object, "here", "ldr x7,[x9,x2,lsl #3]", ""},
      {object, "here", "add x9,x9,x2; ldr x7,[x9,#8]", ""},
      {object, "here", "ldur x7,[x9,#7]", ""},
      {object, "0", "ldr x7,[x9,#8]", ""},
  };
  for (const auto& test : cases) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        "here: .pushsection .data\n.balign 8\n" + test.declaration +
        "slots: .quad 0,table\ntable: .quad 0," + test.value +
        "\n.popsection\nadr x5,slots; ldp x8,x9,[x5]; " + test.address + "; blr x7; ret", big);
    const auto& call = row.at("call_summary").at("calls").at(0);
    const auto& load = call.at("target_load");
    Require(!row.contains("source") && call.at("implementation") == "unknown" &&
            !call.contains("target_slot_import") && !call.contains("target_va") &&
            !load.contains("initial_code_slot") && !load.contains("slot_definition") &&
            load.contains("slot_candidate") == !test.key.empty(), row.dump());
    if (test.key.empty()) continue;
    const auto& candidate = load.at("slot_candidate");
    const auto& slot = candidate.at(test.key);
    const bool local = test.declaration.starts_with(object);
    Require(candidate.at("requires_base") == (local ? "object_definition" : "initial_data") &&
            slot.at("slot_va") == candidate.at("base_va").get<std::uint64_t>() + 8 &&
            !slot.at("value_known") && !load.at("value_known") &&
            call.at("target_base_source").at("pair_element") == 1, row.dump());
    if (!test.adjusted)
      Require(row.at("entry_region").at("transfers").at(0).at("target_load").at("slot_candidate") ==
              candidate, row.dump());
    const auto text = Read("out/" + row.at("reading").at("path").get<string>());
    Require(text.find("candidate if loaded base") != string::npos, text);
  }
}

void InitialBaseTable(const string& cli, const string& clang, const string& linker, bool big) {
  enum class Slot { kData, kIndexed, kCode, kImport, kObject, kUnguarded, kShort };
  for (auto kind : {Slot::kData, Slot::kIndexed, Slot::kCode, Slot::kImport, Slot::kObject,
                    Slot::kUnguarded, Slot::kShort}) {
    cli_fixture::Workspace workspace;
    string setup = ".pushsection .data\n.balign 8\nslots: .quad 0,";
    switch (kind) {
      case Slot::kData:
      case Slot::kIndexed: setup += "table"; break;
      case Slot::kCode: setup += ".text"; break;
      case Slot::kImport: setup += "external_table\n.type external_table,%object"; break;
      case Slot::kObject: setup += "table\n.global table\n.type table,%object\n.size table,24"; break;
      case Slot::kUnguarded:
      case Slot::kShort: setup += "table\n.weak table\n.type table,%object\n.size table,17"; break;
    }
    setup += "\ntable: .quad first,second,first\n.popsection\nadr x5,slots\n";
    setup += kind == Slot::kIndexed ? "ldr x9,[x5,x2,lsl #3]\n" : "ldp x8,x9,[x5]\n";
    if (kind == Slot::kUnguarded) setup += "nop; nop; ";
    else setup += kind == Slot::kShort ? "cmp w3,#8; b.hi second; " : "cmp w3,#1; b.hi second; ";
    const auto row = Export(cli, clang, linker, setup +
        "ldr x7,[x9,w3,uxtw #3]; br x7\n"
        "first: add x0,x0,#1\nsecond: ret", big);
    const auto& stop = row.at("entry_region").at("transfers").at(0);
    const auto& load = stop.at("target_load");
    const auto& base = load.at("base_load");
    const bool object = kind == Slot::kObject || kind == Slot::kUnguarded || kind == Slot::kShort;
    Require(!base.at("value_known") && base.contains("linked_address") == (kind != Slot::kIndexed) &&
            base.contains("initial_data_va") == (kind == Slot::kData) &&
            base.contains("slot_import") == (kind == Slot::kImport) &&
            base.contains("object_definition") == object && load.contains("object_dispatch_table") == object &&
            load.contains("initial_dispatch_table") == (kind == Slot::kData) &&
            !load.contains("dispatch_table") && !load.contains("slot_import") &&
            !stop.contains("target_va") && !row.contains("source"), row.dump());
    if (!object && kind != Slot::kData) continue;
    if (object) {
      const auto& index = load.at("index");
      Require(load.at("object_index_upper_examined") == 1 &&
              index.contains("upper_inclusive") == (kind != Slot::kUnguarded) &&
              (kind != Slot::kShort || index.at("upper_inclusive") == 8), row.dump());
    }
    const auto manifest = Json::parse(Read("out/manifest.json"));
    const auto id = load.at(object ? "object_dispatch_table" : "initial_dispatch_table").get<unsigned>();
    const auto& table = manifest.at("dispatch_tables").at(id);
    const auto& slots = table.at("initial_code_slots");
    const auto start = row.at("va").get<std::uint64_t>();
    const auto& address = object ? base.at("object_definition").at("definition_va") : base.at("initial_data_va");
    Require(table.at("linked_base_va") == address &&
            table.at("index_upper_examined") == 1 && slots.size() == 2 &&
            slots[0].at("linked_target_va") == start + 24 && slots[1].at("linked_target_va") == start + 28 &&
            !table.contains("entry_handoff") && !table.at("jump_lookup").at("executes_transfer"), table.dump());
  }
}

void LoadedBase(const string& cli, const string& clang, const string& linker, bool big) {
  enum class Source { kAnchored, kSecond, kUnknown };
  struct Case { string setup; Source source; };
  const Case cases[] = {
      {"adr x6,.; ldr x5,[x6,#16]; mov x9,x5", Source::kAnchored},
      {"ldp x8,x9,[x0,#8]", Source::kSecond},
      {"ldr x9,[x0]; cbz x1,1f; ldr x9,[x0]; 1:", Source::kUnknown},
      {"ldp x8,x9,[x0]; cbz x1,1f; mov x9,x8; 1:", Source::kUnknown},
      {"ldr w9,[x0]", Source::kUnknown},
  };
  for (bool relative : {false, true}) {
    for (const auto& [setup, source] : cases) {
      cli_fixture::Workspace workspace;
      const auto row = Export(cli, clang, linker, setup + "\ncmp w3,#2; b.hi 2f\n" +
          (relative ? "ldrh w4,[x9,w3,uxtw #1]; adr x7,.; add x7,x7,w4,sxth #2; br x7"
                    : "ldr x7,[x9,w3,uxtw #3]; br x7") + string("\n2: ret"), big);
      const auto& stop = row.at("entry_region").at("transfers").at(0);
      const auto& load = relative ? stop.at("relative_target").at("load") : stop.at("target_load");
      const bool anchored = source == Source::kAnchored;
      const bool unique = source != Source::kUnknown;
      Require(load.contains("base_load") == unique && !load.contains("table_base") &&
              !stop.contains("target_va") && !row.contains("relative_continuation") &&
              load.at("index").at("upper_inclusive") == 2, row.dump());
      if (!unique) continue;
      const auto& base = load.at("base_load");
      if (source == Source::kSecond)
        Require(base.at("pair_element") == 1 &&
                base.at("base_source") == Json{{"kind", "entry"}, {"register", 0}}, row.dump());
      Require(base.at("bits") == 64 && base.at("byte_offset") == (anchored ? 4 : 0) &&
              base.at("displacement") == 16 && base.contains("address_base") == anchored, row.dump());
    }
  }
}

void SharedLoadChain(const string& cli, const string& clang, const string& linker, unsigned count) {
  cli_fixture::Workspace workspace;
  string body = "ldr x6,[x0,#24]\n";
  for (unsigned i = 1; i < count; ++i) body += "ldr x6,[x6,#8]\n";
  const auto row = Export(cli, clang, linker, body +
      "ldr x5,[x6,#16]; cbz x1,1f; ldr x7,[x5]; br x7; 1: ldr x8,[x5,#8]; br x8");
  const auto& region = row.at("entry_region");
  Require(region.contains("prior_loads") && region.at("transfers").size() == 2 &&
          !row.contains("source"), row.dump());
  const auto& loads = region.at("prior_loads");
  Require(loads.size() == count, region.dump());
  for (const auto& stop : region.at("transfers")) {
    const auto& base = stop.at("target_load").at("base_load");
    Require(base.at("byte_offset") == count * 4 && base.at("base_read") == 0 &&
            !base.at("value_known") && !stop.contains("target_va"), stop.dump());
  }
  for (unsigned i = 0; i < count; ++i) {
    const auto& load = loads.at(i);
    Require(load.at("byte_offset") == (count - i - 1) * 4 && !load.at("value_known") &&
            load.at("displacement") == (i + 1 == count ? 24 : 8), load.dump());
    if (i + 1 < count) Require(load.at("base_read") == i + 1, load.dump());
    else Require(!load.contains("base_read") && load.at("base_source").at("register") == 0, load.dump());
  }
  const auto text = Read("out/" + region.at("path").get<string>());
  Require(text.find("prior load #0") != string::npos, text);
}

void ComputedLoadChain(const string& cli, const string& clang, const string& linker, unsigned count) {
  cli_fixture::Workspace workspace;
  string body = "ldr x6,[x0]\n";
  for (unsigned i = 0; i < count; ++i) body += "add x6,x6,#8\nldr x6,[x6]\n";
  const auto row = Export(cli, clang, linker, body + "br x6");
  const auto& region = row.at("entry_region");
  const auto& nodes = region.at("target_sources");
  const auto& loads = region.at("prior_loads");
  Require(loads.size() == count && nodes.size() == 3 * count, "computed chain size");
  const Json* load = &region.at("transfers")[0].at("target_load");
  for (unsigned i = count; i; --i) {
    const auto& sum = nodes.at(load->at("base_source_index").get<unsigned>());
    Require(sum.at("operator") == "+" && load->at("byte_offset") == 8 * i &&
            nodes.at(sum.at("right").get<unsigned>()).at("expression").at("absolute") == 8,
            sum.dump());
    load = &loads.at(nodes.at(sum.at("left").get<unsigned>()).at("prior_load").get<unsigned>());
  }
  Require(load->at("base_source").at("register") == 0 && !load->contains("base_source_index"), load->dump());
}

void JoinedLoadChain(const string& cli, const string& clang, const string& linker, bool big) {
  {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        "ldr x6,[x0]; 1: add x6,x6,#8; ldr x6,[x6]; cbnz x1,1b; br x6", big);
    const auto& region = row.at("entry_region");
    const auto& stop = region.at("transfers").at(0);
    const auto root = stop.at("target_load").at("base_source_index").get<unsigned>();
    const auto& nodes = region.at("target_sources");
    const auto& loads = region.at("prior_loads");
    const auto& sum = nodes.at(root);
    const auto& choices = nodes.at(sum.at("left").get<unsigned>()).at("alternatives");
    Require(sum.at("operator") == "+" && choices.size() == 2 && loads.size() == 2 &&
            !stop.contains("target_va") && !stop.contains("target_source_index"), row.dump());
    bool initial = false;
    bool repeated = false;
    for (const auto& choice : choices) {
      const auto& read = loads.at(nodes.at(choice.get<unsigned>()).at("prior_load").get<unsigned>());
      if (read.at("byte_offset") == 0) initial = read.at("base_source").at("register") == 0;
      if (read.at("byte_offset") == 8) repeated = read.at("base_source_index") == root;
    }
    Require(initial && repeated, row.dump());
  }
  for (bool unknown : {false, true}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        string("ldr x6,[x2]; cbz x1,1f; ") + (unknown ? "adc x6,x3,x4" : "add x6,x3,#8") +
        "; 1: sub x8,x6,#16; ldr x7,[x8,#32]; blr x7; ret", big);
    const auto& region = row.at("entry_region");
    const auto& stop = region.at("transfers").at(0);
    const auto& load = stop.at("target_load");
    Require(!stop.contains("target_source_index") && !stop.contains("target_va") &&
            !load.contains("base_load") && !load.contains("base_source") &&
            load.contains("base_source_index") == !unknown && region.contains("target_sources") == !unknown &&
            region.contains("prior_loads") == !unknown && !row.contains("source"), row.dump());
    if (unknown) continue;
    const auto& nodes = region.at("target_sources");
    Require(load.at("base_source_index") == 0 && load.at("displacement") == 32 &&
            nodes[0].at("operator") == "-" && nodes[1].at("alternatives").size() == 2 &&
            nodes[2].at("expression").at("absolute") == 16 &&
            region.at("prior_loads").at(0).at("base_source").at("register") == 2, row.dump());
    const auto text = Read("out/" + region.at("path").get<string>());
    Require(text.find("base from source #0") != string::npos, text);
  }
  for (const string setup : {"mov x6,x5", "mov x6,x4", "ldr x6,[x0,#8]", "mov w6,w5"}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        "ldp x4,x5,[x0]; mov x6,x5; cbz x1,1f; " + setup +
        "; 1: ldr x7,[x6]; ldrh w4,[x7,w3,uxtw #1]; adr x8,.; add x8,x8,w4,uxtw #2; br x8", big);
    const auto& region = row.at("entry_region");
    const auto& base = region.at("transfers").at(0).at("relative_target").at("load").at("base_load");
    const bool shared = setup == "mov x6,x5";
    Require(base.contains("base_read") == shared && base.contains("base_source_index") == !shared &&
            !base.at("value_known") && !base.contains("table_base"), row.dump());
    if (shared) {
      const auto& read = region.at("prior_loads").at(0);
      Require(region.at("prior_loads").size() == 1 && read.at("pair_element") == 1 && read.at("displacement") == 8 &&
              read.at("base_source").at("register") == 0, read.dump());
    } else {
      const auto& nodes = region.at("target_sources");
      const auto& loads = region.at("prior_loads");
      const bool truncated = setup == "mov w6,w5";
      Require(nodes.at(base.at("base_source_index").get<unsigned>()).at("alternatives").size() == 2 &&
              loads.size() == (truncated ? 1 : 2), row.dump());
      if (truncated) {
        Require(std::ranges::any_of(nodes, [](const Json& n) { return n.value("bits", 0) == 32; }), row.dump());
      } else if (setup == "mov x6,x4") {
        Require(loads[0].at("pair_element") != loads[1].at("pair_element"), row.dump());
      } else {
        Require(loads[0].at("byte_offset") != loads[1].at("byte_offset") &&
                loads[0].at("displacement") == loads[1].at("displacement"), row.dump());
      }
    }
  }
}

void BaseCalculation(const string& cli, const string& clang, const string& linker, bool big) {
  const string choice = "mov x4,x3; cbz x1,1f; mov x4,x2; 1: ";
  const auto check = [&](const string& setup, Json expected, const string& note = {}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, setup + "ldr x9,[x8,#16]; blr x9; ret", big);
    const auto& call = row.at("call_summary").at("calls").back();
    const auto text = Read("out/" + row.at("reading").at("path").get<string>());
    Require(call.at("implementation") == "unknown" && !row.contains("source") &&
            !call.contains("target_base_source") && !call.contains("target_root") &&
            !call.contains("target_slot_import") && !call.contains("target_va") &&
            call.contains("target_base_calculation") == !expected.is_null(), call.dump());
    if (!expected.is_null())
      Require(call.at("target_base_calculation") == expected &&
              text.find("base calculated at " + note) != string::npos, call.dump() + text);
  };
  check(choice + "sub x8,x4,#24; mov x4,x0; ",
        {{"byte_offset",12},{"register",4},{"addend",-24}}, "+12 using reg4 -24");
  check(choice + "add x8,x4,w5,sxtw #3; mov x5,x0; ",
        {{"byte_offset",12},{"register",4},{"computed_index",ComputedIndex(5,12,32,true,8)}},
        "+12 using reg4 + i32(reg5) * 8");
  check(choice + "mov x8,x4; ", {{"byte_offset",12},{"register",4}}, "+12 using reg4");
  check(choice + "mov x8,x4; ldr x6,[x8],#16; ",
        {{"byte_offset",16},{"register",8},{"addend",16}}, "+16 using reg8 + 16");
  check(choice + "mov x8,x4; stp w6,w7,[x8,#-8]!; ",
        {{"byte_offset",16},{"register",8},{"addend",-8}}, "+16 using reg8 -8");
  check(choice + "mov x8,x4; cbz x2,2f; ldr x6,[x8],#16; 2: ", nullptr);
  check(choice + "extr x8,x8,x4,#0; ", {{"byte_offset",12},{"register",4}}, "+12 using reg4");
  check(choice + "extr x8,x2,x4,#1; ", nullptr);
  check(choice + "extr w8,w2,w4,#0; ", nullptr);
  check(choice + "add x8,x4,#8; cbz x1,2f; add x8,x4,#8; 2: ", nullptr);
  check(choice + "add w8,w4,#8; ", nullptr);
  BaseSource(cli, clang, linker, choice + "add x8,x4,#8; blr x1; ",
             {{"kind","normal_response"},{"byte_offset",16},{"register",8}},
             "reg8 after normal response at +16", big);
  for (bool conflict : {false, true}) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, choice + "sub x8,x4,#24; " +
        (conflict ? "cbz x1,2f; sub x8,x4,#24; 2: " : "") +
        "ldr x10,[x8]; add x6,x4,w5,sxtw #3; mov x7,x4; csel x6,x6,x7,eq; "
        "csel x9,x10,x6,ne; ldr x9,[x9]; blr x9; ret", big);
    const auto& summary = row.at("call_summary");
    const auto& load = summary.at("target_base_loads").at(0);
    Require(summary.at("target_base_selections").size() == 2, summary.dump());
    const auto& outer = summary.at("target_base_selections").at(0);
    const auto& inner = summary.at("target_base_selections").at(1);
    const unsigned add = conflict ? 28 : 20;
    Require(load.at("selection_input_only") && !load.contains("base_source") &&
            load.contains("base_calculation") == !conflict &&
            outer.at("true_source").at("kind") == "load" && !outer.contains("true_calculation") &&
            outer.at("false_source").at("kind") == "selection" && !outer.contains("false_calculation") &&
            !inner.contains("true_source") && !inner.contains("false_source") &&
            inner.at("true_calculation") == Json{{"byte_offset",add},{"register",4},
                {"computed_index",ComputedIndex(5,add,32,true,8)}} &&
            inner.at("false_calculation") == Json{{"byte_offset",add+4},{"register",4}} &&
            !summary.at("calls")[0].contains("target_root") && !row.contains("source"), summary.dump());
    const auto text = Read("out/" + row.at("reading").at("path").get<string>());
    Require((text.find("base calculated at +12 using reg4 -24") != string::npos) == !conflict &&
            text.find("true input calculated at +" + std::to_string(add) + " using reg4 + i32(reg5) * 8") != string::npos &&
            text.find("false input calculated at +" + std::to_string(add+4) + " using reg4") != string::npos, text);
  }
}

void AccessBase(const string& cli, const string& clang, const string& linker, bool big) {
  struct Case { string access; int displacement; bool narrow, pair = false; };
  const Case cases[] = {
      {"ldr x7,[x6,#-8]!", -8, false}, {"ldr x7,[x6],#16", 0, false},
      {"ldr x7,[x6,w3,sxtw]", 0, false},
      {"ldp x5,x7,[x6,#16]!", 24, false, true}, {"ldp x5,x7,[x6],#16", 8, false, true},
      {"ldrsw x7,[x6],#4", 0, true}, {"ldrh w7,[x6,#-2]!", -2, true},
      {"ldrb w7,[x6,#5]", 5, true}, {"ldr w7,[x6,w3,uxtw #2]", 0, true}};
  for (const auto& [access, displacement, narrow, pair] : cases) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        "ldr x4,[x0]; add x6,x4,#32; " + access + "; mov x6,xzr; br x7", big);
    const auto& region = row.at("entry_region");
    const auto& stop = region.at("transfers").at(0);
    Require(region.contains("target_sources") && region.contains("prior_loads") &&
            !stop.contains("target_va") && stop.contains("target_load") == !narrow, row.dump());
    const auto& nodes = region.at("target_sources");
    const auto& read = narrow ? nodes.at(stop.at("target_source_index").get<unsigned>()).at("scalar_read")
                              : stop.at("target_load");
    const auto& sum = nodes.at(read.at("base_source_index").get<unsigned>());
    Require(read.at("displacement") == displacement && read.at("base_register") == 6 &&
            read.at("byte_offset") == 8 && (!pair || read.at("pair_element") == 1) &&
            !read.contains("address_base") && !read.contains("slot_candidate") &&
            !read.contains("table_base") && !read.contains("dispatch_table") &&
            sum.at("operator") == "+" && nodes.at(sum.at("right").get<unsigned>()).at("expression").at("absolute") == 32 &&
            nodes.at(sum.at("left").get<unsigned>()).at("prior_load") == 0 &&
            region.at("prior_loads").at(0).at("base_source").at("register") == 0, row.dump());
  }
  {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, "ldr x6,[x1]; ldr x7,[x6],#8; br x7", big);
    const auto& region = row.at("entry_region");
    const auto& read = region.at("transfers").at(0).at("target_load");
    const auto& node = region.at("target_sources").at(read.at("base_source_index").get<unsigned>());
    Require(node.at("prior_load") == 0 && !read.contains("base_load") && !read.contains("slot_candidate") &&
            region.at("prior_loads").at(0).at("base_source").at("register") == 1, row.dump());
  }
  for (bool unknown : {false, true}) {
    for (bool indexed : {false, true}) {
      cli_fixture::Workspace workspace;
      const auto row = Export(cli, clang, linker,
          string(unknown ? "adc x6,x2,x4" : "adr x6,.") + "; cmp w3,#3; b.hi 1f; " +
          (indexed ? "ldr x7,[x6,w3,uxtw]" : "ldr x7,[x6],#8") + "; br x7; 1: ret", big);
      const auto& region = row.at("entry_region");
      const auto& stop = region.at("transfers").at(0);
      const auto& read = stop.at("target_load");
      Require(!stop.contains("target_va") && !read.contains("address_base") &&
              !read.contains("table_base") && !read.contains("slot_candidate") &&
              !read.contains("linked_address") && !read.contains("dispatch_table") &&
              read.contains("base_source_index") == !unknown && region.contains("target_sources") == !unknown &&
              (!indexed || (read.at("index").at("scale") == 1 && !read.at("index").contains("upper_inclusive"))),
              row.dump());
      if (!unknown) {
        const auto& node = region.at("target_sources").at(read.at("base_source_index").get<unsigned>());
        Require(node.at("expression").at("pc_offset") == 0 && !node.contains("target_va"), node.dump());
      }
    }
  }
}

void EntryLoadBase(const string& cli, const string& clang, const string& linker, bool big) {
  struct Case { string setup; std::optional<unsigned> input; int delta = 0; bool indexed = false; };
  const Case cases[] = {
      {"mov x6,x0", 0},
      {"extr x6,x6,x2,#0", 2},
      {"extr x6,x2,x3,#0", 3},
      {"extr x6,x2,x3,#1", {}},
      {"extr w6,w2,w3,#0", {}},
      {"sub x6,x2,#24", 2, -24},
      {"add x6,x2,w1,sxtw #3; add x6,x6,#8", 2, 8, true},
      {"cbz x4,1f; mov x6,x2; b 2f; 1: add x6,x2,#0; 2:", 2},
      {"mov x6,x2; 1: cbnz x4,1b", 2},
      {"mov w6,w2", {}},
      {"mov x6,x2; cbz x4,1f; mov x6,x1; 1:", {}},
      {"mov x6,x2; cbz x4,1f; add x6,x6,#8; 1:", {}},
      {"mov x6,x2; 1: cbz x4,2f; mov x6,x1; b 1b; 2:", {}},
  };
  for (const auto& [setup, input, delta, indexed] : cases) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker, setup +
        "\nldr x6,[x6,#16]; mov x2,xzr; cmp w3,#2; b.hi 3f; ldr x7,[x6,w3,uxtw #3]; br x7; 3: ret", big);
    const auto& stop = row.at("entry_region").at("transfers").at(0);
    const auto& target = stop.at("target_load");
    const auto& base = target.at("base_load");
    Require(base.at("base_register") == 6 && base.at("displacement") == 16 &&
            base.contains("base_source") == input.has_value() && !base.at("value_known") &&
            !target.contains("base_source") && !target.contains("dispatch_table") &&
            !stop.contains("target_va") && !row.contains("source"), setup + row.dump());
    if (!input) continue;
    Json source{{"kind", "entry"}, {"register", *input}};
    if (delta) source["addend"] = delta;
    if (indexed) source.update({{"index_register", 1}, {"index_bits", 32}, {"sign_extend", true},
                                {"subtract", false}, {"stride_bytes", 8}});
    const auto text = Read("out/" + row.at("entry_region").at("path").get<string>());
    Require(base.at("base_source") == source &&
            text.find("base from entry reg" + std::to_string(*input)) != string::npos, setup + row.dump() + text);
  }
}

void SpilledTable(const string& cli, const string& clang, const string& linker, bool big) {
  struct Case { string writes; bool proven; unsigned offset = 8; };
  const Case cases[] = {
      {"str x8,[sp,#8]", true},
      {"stp x1,x8,[sp]", true},
      {"stp x8,x1,[sp,#8]; str xzr,[sp,#16]", true},
      {"stp x8,xzr,[sp]", false},
      {"str x8,[sp,#32]", false, 32},
      {"str w8,[sp,#8]", false},
      {"str x8,[sp,#8]; stp w1,w2,[sp,#16]", true},
      {"cbz x0,1f; str x8,[sp,#8]; b 2f; 1: str x8,[sp,#8]; 2:", true},
      {"str x8,[sp,#8]; 1: cbnz x0,1b", true},
      {"cbz x0,1f; str x8,[sp,#8]; 1:", false},
      {"str x8,[sp,#8]; cbz x0,1f; str x1,[sp,#8]; 1:", false},
      {"str x8,[sp,#8]; stp w1,w2,[sp,#12]", false},
      {"str x8,[sp,#8]; strb w1,[sp,#15]", false},
      {"str x8,[sp,#8]; str x1,[x0]", false},
      {"str x8,[sp,#8]; add sp,sp,#32; sub sp,sp,#32", false},
      {"str x8,[sp,#8]; 1: cbz x0,2f; str x2,[sp,#8]; b 1b; 2:", false},
      {"str x8,[sp,#8]; sub sp,sp,#16; add sp,sp,#16", false},
  };
  for (const auto& [writes, proven, offset] : cases) {
    cli_fixture::Workspace workspace;
    const auto row = Export(cli, clang, linker,
        ".pushsection .rodata\n.balign 2\nslots: .hword 0,2,0\n.popsection\n"
        "sub sp,sp,#32; adr x8,slots\n" + writes +
        "\nmov x8,x0; cmp w3,#2; b.hi done; ldr x9,[sp,#" + std::to_string(offset) +
        "]; ldrh w6,[x9,w3,uxtw #1]\n"
        "adr x7,first; add x7,x7,w6,uxtw #2; br x7\n"
        "first: add x0,x0,#1; b done; sub x0,x0,#1; done: add sp,sp,#32; ret", big);
    Require(row.contains("entry_region"), writes + row.dump());
    const auto& stop = row.at("entry_region").at("transfers").at(0);
    const auto& target = stop.at("relative_target");
    const auto& load = target.at("load");
    const auto& reload = load.at("base_load");
    Require(reload.at("stack_base") && reload.at("displacement") == offset &&
            reload.at("byte_offset").get<unsigned>() + 4 == load.at("byte_offset") &&
            load.contains("table_base") == proven && reload.contains("value_source") == proven,
            writes + row.dump());
    Require(target.contains("table") == proven && row.contains("relative_continuation") == proven &&
            !row.contains("source") && !stop.contains("target_va"), row.dump());
    if (proven) {
      const auto& region = row.at("relative_continuation");
      Require(reload.at("value_source") == "frame_reload" && load.at("table_base").at("pc_offset") == 4 &&
              region.at("offsets").size() == 2 && region.at("instructions") == 5 &&
              !region.at("exhaustive"), row.dump());
    }
  }
}

void LoadedIndexTable(const string& cli, const string& clang, const string& linker, bool big) {
  enum class Transfer { kFull, kWord, kReload, kWrapped, kJoined };
  for (auto transfer : {Transfer::kFull, Transfer::kWord, Transfer::kReload, Transfer::kWrapped,
                        Transfer::kJoined}) {
    const bool reload = transfer == Transfer::kReload;
    const bool wrapped = transfer == Transfer::kWrapped;
    const bool joined = transfer == Transfer::kJoined;
    cli_fixture::Workspace workspace;
    const string setup = ".pushsection .rodata\n.balign 2\nslots: .hword 0,2,0\n.popsection\n"
                         "ldr w8,[x0]\n" + string(joined ? "cbz x1,1f\ncmp w8,#1\nb 2f\n1: cmp w8,#2\n2:\n"
                                                           : wrapped ? "adds w8,w8,#3\n" : "cmp w8,#2\n");
    const auto move = transfer == Transfer::kWord ? "mov w9,w8" : "mov x9,x8";
    const auto row = Export(cli, clang, linker, setup + (reload ? "ldr w8,[x0]" : move) +
        (wrapped ? "\nb.lo done\n" : "\nb.hi done\n") + "adr x5,slots\nldrh w6,[x5," + (reload ? "w8" : "w9") +
        ",uxtw #1]\nadr x7,first\nadd x7,x7,w6,uxtw #2\nbr x7\n"
        "first: add x0,x0,#1\nret\nsub x0,x0,#1\ndone: ret", big);
    const auto& stop = row.at("entry_region").at("transfers").at(0);
    const auto& target = stop.at("relative_target");
    Require(!row.contains("source") && !stop.contains("target_va") &&
            target.contains("table") == !reload && row.contains("relative_continuation") == !reload &&
            target.at("load").at("index").contains("upper_inclusive") == !reload, row.dump());
    if (reload) continue;
    const auto& region = row.at("relative_continuation");
    const auto first = joined ? 48 : 36;
    Require(target.at("load").at("index").at("upper_inclusive") == 2 &&
            region.at("offsets") == Json::array({first, first + 8}) && region.at("instructions") == 4 &&
            !region.at("exhaustive"), row.dump());
  }
}

void RelativeTable(const string& cli, const string& clang, const string& linker, bool big,
                   const string& section, bool available, bool wide = false, bool subtract = false) {
  cli_fixture::Workspace workspace;
  const string load = wide ? "ldr x4,[x5,w3,uxtw #3]" : "ldrh w4,[x5,w3,uxtw #1]";
  std::ofstream("table.s") << ".section " << section
      << (wide ? "\n.balign 8\noffsets: .quad " : "\n.balign 2\noffsets: .hword ")
      << (wide ? (subtract ? "4,-4,4,-8" : "-4,4,-4,8")
               : (subtract ? "1,-1,1,-2" : "-1,1,-1,2"))
      << R"(
.text
.global dispatch
.type dispatch,%function
dispatch:
  cmp w3,#1
  b.hi second
  adr x5,offsets
  )" << load << R"(
  adr x7,anchor
  )" << (subtract ? (wide ? "sub x7,x7,x4" : "sub x7,x7,w4,sxth #2")
                  : (wide ? "add x7,x4,x7" : "add x7,x7,w4,sxth #2")) << R"(
  br x7
done: ret
anchor: nop
  add x0,x0,#1
  b tail
second:
  cmp w3,#3
  b.hi done
  adr x5,offsets
  )" << load << R"(
  adr x9,anchor
  )" << (subtract ? "sub " : "add ") << (wide ? "x9,x9,x4" : "x9,x9,w4,sxth #2") << R"(
  br x9
tail:
  cbz x0,done
  br x11
.size dispatch,.-dispatch
)";
  RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-c", "table.s"});
  RunChecked({linker, "-shared", "table.o", "-o", "table.so"});
  RunChecked({cli, "d", "table.so", "-o", "out", "--json"}, 3);
  const auto manifest = Json::parse(Read("out/manifest.json"));
  const auto& row = manifest.at("entries").at(0);
  const auto& stop = row.at("entry_region").at("transfers").at(0);
  const auto& target = stop.at("relative_target");
  Require(!row.contains("source") && !stop.contains("target_va") &&
          target.contains("table") == available && manifest.contains("relative_jump_tables") == available &&
          row.contains("relative_continuation") == available,
          target.dump());
  if (!available) return;
  const auto& table = manifest.at("relative_jump_tables").at(target.at("table").get<unsigned>());
  const auto text = Read("out/" + row.at("entry_region").at("path").get<string>());
  Require(target.at(subtract ? "subtract_offset" : "add_offset") == 20 &&
          !target.contains(subtract ? "add_offset" : "subtract_offset") &&
          table.value("subtract", false) == subtract &&
          text.find(subtract ? " - (i" : " + (i") != string::npos, target.dump() + text);
  const auto start = row.at("va").get<std::uint64_t>();
  const auto& slots = table.at("initial_code_slots");
  Require(table.at("bits") == (wide ? 64 : 16) && table.at("stride") == (wide ? 8 : 2) &&
          table.at("signed") == true && table.at("shift") == (wide ? 0 : 2), table.dump());
  Require(!table.at("exhaustive") && table.at("index_upper_examined") == 3 &&
          slots.size() == 4 && slots[0].at("linked_target_va") == start + 28 &&
          slots[1].at("linked_target_va") == start + 36 && slots[2].at("linked_target_va") == start + 28 &&
          slots[3].at("linked_target_va") == start + 40 && table.at("jump_landings").size() == 3,
          table.dump());
  const auto& lookup = table.at("jump_lookup");
  Require(!lookup.at("executes_transfer") && lookup.at("miss") == "unknown" &&
          lookup.at("sources") == 2 && lookup.at("site_entry") == "relative_jump_table_0_at", lookup.dump());
  const auto& region = row.at("relative_continuation");
  const auto& jumps = region.at("register_jumps");
  Require(jumps.size() == 1 && jumps[0].at("target_register") == 11 &&
          jumps[0].at("byte_offset") == 76 && !jumps[0].contains("table"), region.dump());
  Require(!region.at("exhaustive") && region.at("offsets") == Json::array({28,36,40}) &&
          region.at("instructions") == 4 && region.at("stops") == Json::array({76}), region.dump());
  std::ofstream("lookup.cc") << Read("out/" + lookup.at("path").get<string>())
      << R"(
using u64 = unsigned long long;
struct State {
  u64 x0, x30;
  u64 x11 = 0, site = 0, attempts = 0;
  bool allow = false;
  bool accept_jump(u64 pc, unsigned reg, u64 target) {
    ++attempts;
    return allow && pc == site && reg == 11 && target == x11;
  }
  u64 jump_return(u64 target) { return target; }
  u64 incomplete_before(u64 offset) { return offset; }
};
u64 resume(State& s, u64 jump_offset, u64 bias, u64 address, unsigned& reads) {
  auto read_register = [&](unsigned reg) {
    ++reads;
    return reg == (jump_offset == 24 ? 7 : 9) ? address : 0ull;
  };
)" << Read("out/" + region.at("path").get<string>()) << "}\n"
      << "\nint main(){ constexpr auto pc=" << start << R"(ull, bias=0x410000ull;
  const auto lookup = [](auto value, auto upper) { return relative_jump_table_0(value,bias,upper); };
  const auto hit = lookup(pc+bias+28,0);
  unsigned reads=0;
  auto read=[&](unsigned reg){++reads; return reg==7||reg==9 ? pc+bias+40 : 0ull;};
  if(relative_jump_table_0_at(0,24,bias,read).known ||
     relative_jump_table_0_at(0,68,bias,read).byte_offset!=40 ||
     relative_jump_table_0_at(1,68,bias,read).known ||
     relative_jump_table_0_at(0,64,bias,read).known || reads!=2)return 1;
  State s{0,1234};
  if(resume(s,64,bias,pc+bias+36,reads)!=64 || reads!=2 ||
     resume(s,24,bias,pc+bias+40,reads)!=24 ||
     resume(s,68,bias,pc+bias+32,reads)!=68 || s.x0 || reads!=4)return 2;
  if(resume(s,68,bias,pc+bias+40,reads)!=1234 || s.x0 ||
     resume(s,24,bias,pc+bias+36,reads)!=76 || s.x0!=1 ||
     resume(s,68,bias,pc+bias+40,reads)!=76 || s.x0!=1 ||
     resume(s,24,bias,pc+bias+28,reads)!=1234 || reads!=8)return 3;
  s.site = pc + bias + 76;
  s.x11 = pc + bias + 32;
  if(resume(s,68,bias,pc+bias+40,reads)!=76 || s.attempts)return 4;
  s.x11 = pc + bias + 28;
  if(resume(s,68,bias,pc+bias+40,reads)!=76 || s.attempts!=1)return 5;
  s.allow = true;
  if(resume(s,68,bias,pc+bias+40,reads)!=1234 || s.attempts!=2)return 6;
  s.x11 = pc + bias + 36;
  s.x0 = 0ull - 200000;
  if(resume(s,68,bias,pc+bias+40,reads)!=1234 || s.x0 ||
     s.attempts!=200002 || reads!=12 || s.x30!=1234)return 7;
  return !hit.known || hit.function || hit.byte_offset!=28 || lookup(pc+bias+36,0).known ||
         !lookup(pc+bias+36,1).known || lookup(pc+bias+32,3).known || lookup(0,3).known;
})";
  RunChecked({"ccache", clang, "-std=c++20", "-c", "lookup.cc"});
  RunChecked({clang, "lookup.o", "-o", "lookup"});
  RunChecked({"./lookup"});
}

void RepeatedSite(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  std::ofstream("repeat.s") << R"(
.section .rodata
offsets: .byte 0,2,10,12,13,14,15
.text
.global dispatch
.type dispatch,%function
dispatch:
  cmp w1,#1
  b.hi second
  adr x4,offsets
  ldrb w5,[x4,w1,uxtw]
  adr x7,first
  add x7,x7,w5,uxtw #2
again:
  br x7
first:
  adr x7,done
  b again
done: ret
second:
  cmp w1,#6
  b.hi done
  adr x4,offsets
  ldrb w5,[x4,w1,uxtw]
  adr x8,first
  add x8,x8,w5,uxtw #2
  br x8
  adr x7,trap
  b again
trap:
  brk #123
  braa x7,x6
  udf #23
  cntd x0
  ret
.size dispatch,.-dispatch
)";
  RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-march=armv8.3-a+sve", "-c", "repeat.s"});
  RunChecked({linker, "-shared", "repeat.o", "-o", "repeat.so"});
  RunChecked({cli, "d", "repeat.so", "-o", "out", "--json"}, 3);
  const auto manifest = Json::parse(Read("out/manifest.json"));
  const auto& row = manifest.at("entries").at(0);
  const auto& region = row.at("relative_continuation");
  const auto& jumps = region.at("register_jumps");
  Require(!row.contains("source") && !region.contains("calls") &&
          jumps.size() == 1 && jumps[0].at("table") == 0 && jumps[0].at("target_register") == 7 &&
          jumps[0].at("byte_offset") == 24 && region.at("stops") == Json::array({24,80,88}), region.dump());
  const auto& boundaries = region.at("instruction_boundaries");
  Require(boundaries.back().at("byte_offset") == 88 && boundaries.back().at("reason") == "requires_sve",
          boundaries.dump());
  RunChecked({cli, "d", "repeat.so", "-o", "enabled", "--json", "--target-profile", "arm64+sve"}, 3);
  const auto enabled = Json::parse(Read("enabled/manifest.json")).at("entries").at(0).at("relative_continuation");
  Require(enabled.at("stops") == Json::array({24,80}) &&
          enabled.at("instructions") == region.at("instructions").get<unsigned>() + 2 &&
          Read("enabled/" + enabled.at("path").get<string>()).find("CountScalableElements") != string::npos,
          enabled.dump());
  const auto& lookup = manifest.at("relative_jump_tables").at(0).at("jump_lookup");
  std::ofstream("resume.cc") << Read("out/" + lookup.at("path").get<string>())
      << "\nusing u64 = unsigned long long;\nusing u32 = unsigned;\nconstexpr u64 base = "
      << row.at("va").get<std::uint64_t>() << R"(ull + 0x810000ull;
struct State {
  u64 x7 = 0, x30 = 1234;
  unsigned attempts = 0;
  bool accept_jump(u64 pc, unsigned reg, u64 target) {
    ++attempts;
    return pc == base + 24 && reg == 7 && target == base + 36;
  }
  u64 jump_return(u64 target) { return target; }
  u64 incomplete_before(u64 offset) { return offset; }
  u64 software_breakpoint(u32 immediate) { return 1000 + immediate; }
  u64 undefined_instruction(u32 immediate) { return 2000 + immediate; }
};
u64 resume(State& s, u64 jump_offset, u64 offset, unsigned& reads) {
  const u64 bias = 0x810000ull;
  auto read_register = [&](unsigned reg) {
    ++reads;
    return reg == (jump_offset == 24 ? 7 : 8) ? base + offset : 0ull;
  };
)" << Read("out/" + region.at("path").get<string>()) << R"(
}
int main() {
  State s;
  unsigned reads = 0;
  if (resume(s,24,28,reads) != 1234 || reads != 1 || s.attempts != 1 || s.x7 != base+36) return 1;
  if (resume(s,64,68,reads) != 24 || reads != 2 || s.attempts != 1 || s.x7 != base+76) return 2;
  if (resume(s,64,76,reads) != 1123 || resume(s,64,84,reads) != 2023 ||
      resume(s,64,80,reads) != 80 || reads != 5 || s.attempts != 1) return 3;
  if (resume(s,64,88,reads) != 88 || reads != 6) return 4;
})";
  RunChecked({"ccache", clang, "-std=c++20", "-c", "resume.cc"});
  RunChecked({clang, "resume.o", "-o", "resume"});
  RunChecked({"./resume"});
}

void JumpCalls(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  std::ofstream("calls.s") << R"(
.section .rodata
offsets: .byte 0,2,5,6,8,9
.text
.global dispatch
.type dispatch,%function
dispatch:
  cmp w2,#5
  b.hi done
  adr x4,offsets
  ldrb w5,[x4,w2,uxtw]
  adr x7,first
  add x7,x7,w5,uxtw #2
  br x7
first:
  blr x30
  add x0,x0,#1
  bl helper
  add x0,x0,#2
done:
  ret
  blraa x8,x9
  blr x4
  .word 0
  b helper
  )" << (big ? "blr x30" : "bl helper") << R"(
.size dispatch,.-dispatch
.type helper,%function
helper: ret
.size helper,.-helper
)";
  RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-march=armv8.3-a", "-c", "calls.s"});
  RunChecked({linker, "-shared", "calls.o", "-o", "calls.so"});
  RunChecked({cli, "d", "calls.so", "-o", "out", "--json"});
  const auto manifest = Json::parse(Read("out/manifest.json"));
  Require(manifest.at("entries").at(1).contains("source"), manifest.dump());
  const auto& row = manifest.at("entries").at(0);
  const auto start = row.at("va").get<std::uint64_t>();
  const auto& region = row.at("relative_continuation");
  const auto& calls = region.at("calls");
  const auto& jumps = region.at("jumps");
  Require(calls[0].at("target_source") == "indirect" && calls[0].at("transfer_resolution") == "unknown" &&
          calls[0].at("target_observation") == Json{{"evaluation", "landing"}, {"register", 30}} &&
          !calls[0].contains("function") && !calls[0].contains("target_location") &&
          calls[1].at("implementation") == "local_entry" && calls[1].at("function") == 1 &&
          calls[1].at("entry_symbol") == "helper" && !calls[1].at("tail") &&
          jumps[0].at("tail") && jumps[0].at("function") == 1, region.dump());
  Require(!row.contains("source") && region.at("instructions") == 7 &&
          region.at("stops") == Json::array({48,52}) && calls.size() == 3 &&
          calls[0].at("byte_offset") == 28 && calls[0].at("resume_offset") == 32 &&
          calls[0].at("target_register") == 30 && !calls[0].contains("target_va") &&
          calls[1].at("byte_offset") == 36 && calls[1].at("resume_offset") == 40 &&
          calls[1].at("target_va") == start + 68 && calls[1].at("image_relative") &&
          !calls[1].contains("resume_outside") && calls[2].at("resume_outside") &&
          calls[2].at("byte_offset") == 64 && calls[2].at("resume_offset") == 68 &&
          (big ? calls[2].at("target_register") == 30 : calls[2].at("target_va") == start + 68) &&
          jumps.size() == 1 && jumps[0].at("byte_offset") == 60 &&
          jumps[0].at("target_location").at("scope") == "physical_only" &&
          jumps[0].at("target_location").at("function") == manifest.at("entries").at(1).at("id") &&
          jumps[0].at("target_location").at("byte_offset") == 0 &&
          jumps[0].at("target_va") == start + 68 && !jumps[0].contains("resume_offset"), region.dump());
  const auto& lookup = manifest.at("relative_jump_tables").at(0).at("jump_lookup");
  std::ofstream("resume.cc") << Read("out/" + lookup.at("path").get<string>())
      << "\nconstexpr bool indirect_end = " << big << ";"
      << "\nusing u64 = unsigned long long;\nconstexpr u64 linked = " << start << R"(ull;
struct State {
  u64 x0 = 0, x30 = 123;
  u64 jump_to(u64 pc, u64 target) { return target == pc + 8 ? target : 0; }
  u64 jump_return(u64 target) { return target; }
  u64 incomplete_before(u64 offset) { return offset; }
  u64 jump_departed() { return 999; }
};
struct Environment {
  u64 base;
  unsigned mode, calls = 0, redirects = 0;
  bool bad = false;
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(State& s, u64 pc, u64 target) {
    ++calls;
    bad |= s.x30 != pc + 4;
    if (pc == base + 28) bad |= target != 123 || s.x0 != 0;
    else if (pc == base + 64) bad |= target != (indirect_end ? 123 : base + 68) || s.x0 != 0;
    else bad |= pc != base + 36 || target != base + 68 || s.x0 != (calls == 1 ? 0 : 11);
    s.x0 += 10;
    s.x30 = 321;
    return {mode != 1, mode == 2 ? pc + 8 : pc + 4};
  }
  void redirect(State& s, u64 pc, u64 destination) {
    ++redirects;
    bad |= (pc != base + 28 && pc != base + 64) ||
           destination != pc + (mode == 2 ? 8 : 4) || s.x0 != 10;
  }
};
u64 resume(State& s, Environment& env, u64 bias, u64 offset) {
  const u64 jump_offset = 24;
  auto read_register = [&](unsigned reg) { return reg == 7 ? linked + bias + offset : 0ull; };
)" << Read("out/" + region.at("path").get<string>()) << R"(
}
int main() {
  for (u64 bias : {0ull, 0x430000ull}) {
    for (unsigned mode = 0; mode < 3; ++mode) {
      State s;
      Environment env{linked + bias, mode};
      auto result = resume(s,env,bias,28);
      if (env.bad || result != (mode ? 999 : 321) || s.x0 != (mode ? 10 : 23) ||
          env.calls != (mode ? 1 : 2) || env.redirects != (mode == 2)) return 1;
      State last;
      Environment end{linked + bias, mode};
      if (resume(last,end,bias,60) != end.base + 68 || last.x30 != 123 || end.calls) return 4;
      if (resume(last,end,bias,64) != 999 || end.bad || last.x0 != 10 ||
          end.calls != 1 || end.redirects != (mode != 1)) return 5;
    }
    State s;
    Environment env{linked + bias, 0};
    if (resume(s,env,bias,48) != 48 || resume(s,env,bias,52) != 52 || env.calls || s.x30 != 123) return 2;
    if (resume(s,env,bias,36) != 321 || env.calls != 1 || env.bad || s.x0 != 12) return 3;
  }
})";
  RunChecked({"ccache", clang, "-std=c++20", "-include", "initializer_list", "-c", "resume.cc"});
  RunChecked({clang, "resume.o", "-o", "resume"});
  RunChecked({"./resume"});
}

// Identical physical transfers under ordinary and multi-entry discovery.
// The linker can select a PLT stub or resolve a public symbol directly.
void JumpBindings(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  const string transfers = R"(
  bl imported
  bl exported
  bl interior
  bl reader
  bl outputs
  b local
)";
  std::ofstream("binding.s") << R"(
.section .rodata
offsets: .byte 0,1
.text
.global dispatch
.type dispatch,%function
dispatch:
  cmp w1,#1
  b.hi done
  adr x4,offsets
  ldrb w5,[x4,w1,uxtw]
  adr x7,first
  add x7,x7,w5,uxtw #2
  br x7
done: ret
first:
)" << transfers << R"(
.size dispatch,.-dispatch
.type normal,%function
normal:
)" << transfers << R"(
.size normal,.-normal
.global exported
.type exported,%function
exported: ret
.size exported,.-exported
.type local,%function
local: add x0,x0,#2
interior: ret
.size local,.-local
.type reader,%function
reader: ldr w0,[x4,w1,sxtw #2]
  ret
.size reader,.-reader
.type outputs,%function
outputs: mov w8,#7
  mov w9,#11
  madd w0,w0,w8,w9
  ret
.size outputs,.-outputs
)";
  RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-c", "binding.s"});
  for (bool direct : {false, true}) {
    const string out = direct ? "direct" : "plt";
    std::vector<string> link{linker, "-shared", "binding.o", "-o", out + ".so"};
    if (direct) link.push_back("-Bsymbolic-functions");
    RunChecked(link);
    RunChecked({cli, "d", out + ".so", "-o", out, "--json"});
    const auto manifest = Json::parse(Read(out + "/manifest.json"));
    const auto& rows = manifest.at("entries");
    const auto& region = rows.at(0).at("relative_continuation");
    const auto& calls = region.at("calls");
    const auto& jumps = region.at("jumps");
    const auto& reference = rows.at(1).at("call_summary").at("calls");
    Require(!rows[0].contains("source") && calls.size() == 5 && jumps.size() == 1 &&
            reference.size() == 6, rows.dump());
    for (unsigned i = 0; i < reference.size(); ++i) {
      auto edge = i < calls.size() ? calls.at(i) : jumps.at(0);
      if (i < 3) {
        Require(!edge.contains("projection"), edge.dump());
      } else {
        const auto& projection = edge.at("projection");
        const auto key = i == 3 ? "reader_interface" : i == 4 ? "register_projection" : "scalar_projection";
        Require(projection.at("entry_interface") == key && !projection.contains("input_origins") &&
                rows.at(edge.at("function").get<unsigned>()).contains(key), edge.dump());
        if (i == 3) Require(projection.at("address_operands").at(0).at("register") == 4, edge.dump());
        edge.erase("projection");
      }
      Require(edge.at("byte_offset") == 32 + 4 * i && edge.at("image_relative"), edge.dump());
      if (i == 2) {
        // Only the ordinary caller has an independently verified handoff.
        // Both transfers must still describe the same physical landing.
        Require(!edge.contains("called_prefix") && !edge.contains("call_handoff"), edge.dump());
        const string name = "called_" + edge.at("target_va").dump();
        const auto& proof = manifest.at("called_prefixes").at(name);
        Require(proof.at("interior_landing") == edge.at("target_location") &&
                !proof.at("binding_verified") && !proof.at("global_dispatch"), proof.dump());
        edge["called_prefix"] = name;
        edge["call_handoff"] = true;
      }
      edge["byte_offset"] = 4 * i;
      for (auto field : {"image_relative", "resume_offset", "target_location"}) edge.erase(field);
      Require(edge == reference[i], edge.dump() + reference[i].dump());
    }
    Require(calls[0].at("link_symbol").at("name") == "imported" &&
            calls[0].at("link_symbol").at("linkage") == "external" &&
            calls[0].at("implementation") == "unknown" && !calls[0].contains("function") &&
            !calls[1].contains("function") && !calls[1].contains("link_symbol") &&
            (direct ? calls[1].at("implementation") == "preemptible" &&
                      calls[1].at("entry_symbol") == "exported"
                    : calls[1].at("implementation") == "unknown" &&
                      calls[1].at("procedure_definition").at("name") == "exported") &&
            calls[2].at("target_location").at("byte_offset") == 4 &&
            calls[2].at("implementation") == "unknown" && !calls[2].contains("function") &&
            jumps[0].at("function") == 3 && jumps[0].at("implementation") == "local_entry", region.dump());
    const auto text = Read(out + "/" + region.at("path").get<string>());
    Require(text.find("+32 call declared import \"imported\" (runtime implementation unknown)") != string::npos &&
            text.find(direct ? "+36 call preemptible entry \"exported\"" : "+36 call PLT definition \"exported\"") != string::npos &&
            text.find("+44 call function_4 \"reader\"(reg[1]:32, /* guest address */ reg[4]:64) on normal return -> reg[0]:32") != string::npos &&
            text.find("+48 call function_5 \"outputs\"(reg[0]:32) on normal return -> reg[0]:32; writes reg[8]:64 reg[9]:64") != string::npos &&
            text.find("+52 jump function_3 \"local\"(reg[0]:64) on normal return -> reg[0]:64") != string::npos, text);
  }
}

// The two landings disagree on w1. A common writer can still survive a
// diamond or a loop, but a later clobber must withdraw the earlier proof.
void JumpInputs(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  std::ofstream("inputs.s") << R"(
.section .rodata
offsets: .byte 0,1
.Lmessage: .asciz "region data"
.text
.global dispatch
.type dispatch,%function
dispatch:
  cmp w1,#1
  b.hi done
  adr x4,offsets
  ldrb w5,[x4,w1,uxtw]
  adr x7,first
  add x7,x7,w5,uxtw #2
  br x7
done: ret
first:
  mov w1,#3
  mov x4,x6
  cbz w9,join
  mov w6,#1
join:
  bl reader
  bl reader
  mov w0,#7
loop:
  cbz w7,exit_loop
  mov w0,#9
  b loop
exit_loop:
  bl scalar
  mov w0,#8
spin:
  cbnz w6,spin
  bl scalar
  mov w3,#12
  bl imported
  mov w2,#17
  mov x6,x9
  blr x5
  mov x0,x2
  str x8,[x0],#8
  bl scalar
  ldpsw x1,x0,[x3,#8]!
  bl sum
  ldp x0,x1,[sp],#16
  bl sum
  mov x0,x7
  ldr x1,[x2,x3,lsl #3]
  ldr d0,[x4]
  stp x0,x1,[sp,#16]
  bl sum
  mov x0,x6
  mov w1,#4
  str d1,[x0],#8
  bl sum
  mov x0,x6
  mov x1,x7
  ldar x0,[x2]
  bl sum
  ldr x0,[x2,#8]
  str x0,[x2,#8]
  adr x4,.Lmessage
  bl reader
  adrp x8,.Lmessage
  add x9,x8,:lo12:.Lmessage
  mov x4,x9
  mov x9,x5
  bl reader
  mov x4,x8
  bl reader
  adr x8,.Lmessage
  cbz w3,other
  mov x8,x1
other:
  add x4,x8,#1
  bl reader
  add x8,sp,#24
  sub sp,sp,#16
  sub x4,x8,#32
  mov w1,#5
  add x1,x1,#4
  bl reader
resample:
  add x8,sp,#16
  cbnz w3,resample
  mov x4,x8
  bl reader
  mov w8,#1
  sub x0,x8,#2
  bl scalar
  mov x8,#-1
  movk w8,#7,lsl #16
  and x0,x8,#0xffff0000
  bl scalar
  adr x8,first
  movk x8,#5
  mov x0,x8
  bl scalar
  mov w8,#0x12
  lsl w8,w8,#4
  rev w0,w8
  bl scalar
  b factors
product:
  madd w0,w8,w9,w10
  bl scalar
  madd x0,xzr,x9,x10
  bl scalar
  mov x8,#13
  madd x0,xzr,x9,x8
  bl scalar
  b finish
factors:
  mov w8,#7
  mov w9,#3
  add w10,w8,w9,lsl #2
  b product
finish:
  mov x8,#15
  mov x9,#4
  mul x8,x8,x9
  ldr x10,[x8]
  blr x10
  mov w8,#7
  cbz w3,merged
  mov w8,#11
merged:
  mov w9,#3
  mul w0,w8,w9
  bl scalar
  mov w0,#17
  cbz w3,same
  mov x0,#12
  add x0,x0,#5
same:
  add x1,x0,#2
  bl sum
  mov w0,#17
  cbz w3,unequal
  mov x0,#17
  movk x0,#1,lsl #32
unequal:
  bl scalar
  mov w0,#23
repeat:
  cbz w3,stable
  mov x0,#23
  b repeat
stable:
  bl scalar
  mov w8,#23
vary:
  add x0,x8,#7
  cbz w3,leave
  mov x8,#24
  b vary
leave:
  bl scalar
  mov w8,#5
  mov w9,#4
  csinc w0,w8,w9,eq
  bl scalar
  mov x8,#7
  cmp x8,#7
  csel x0,x8,x9,eq
  bl scalar
  mov x8,#7
  csel x0,x8,x9,eq
  cmp x9,#0
  bl scalar
  cmp x4,x5
  b.ne different
  cset w0,eq
  bl scalar
different:
  mov w8,#0
  subs w8,w8,#1
  csinv w0,w9,w8,cs
  bl scalar
  cmp x4,x5
  b.ne alternate
  b choose
alternate:
  nop
choose:
  cset w0,eq
  bl scalar
  cmp xzr,xzr
  adcs w0,wzr,wzr
  sbc x1,xzr,xzr
  bl sum
  tst x3,x3
  sbc w0,w8,w8
  bl scalar
  adc x0,x8,x9
  cmp x9,#0
  bl scalar
  sbcs x0,x4,x5
  bl scalar
  rev w0,w8
  bl scalar
  madd x0,x2,x3,x4
  mov x4,x5
  bl scalar
  adds x0,x8,x9,lsl #2
  cmp x9,#1
  bl scalar
  sub x1,x2,x3
  madd x0,x4,x5,x6
  mov x3,x8
  bl opaque_entry
  sub x1,x2,x3
  bl opaque_entry
  ldr x0,[x2,#8]
  str x0,[x2,#8]
  b scalar
.size dispatch,.-dispatch
.type reader,%function
reader: ldr w0,[x4,w1,sxtw #2]
  ret
.size reader,.-reader
.type scalar,%function
scalar: add x0,x0,#1
  ret
.size scalar,.-scalar
.type sum,%function
sum: add x0,x0,x1
  ret
.size sum,.-sum
.type opaque_entry,%function
opaque_entry: .inst 0xffffffff
  ret
.size opaque_entry,.-opaque_entry
)";
  RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-c", "inputs.s"});
  RunChecked({linker, "-shared", "--no-relax", "inputs.o", "-o", "inputs.so"});
  RunChecked({cli, "d", "inputs.so", "-o", "out", "--json"});
  const auto rows = Json::parse(Read("out/manifest.json")).at("entries");
  const auto& region = rows.at(0).at("relative_continuation");
  const auto& calls = region.at("calls");
  const auto& first = calls.at(0).at("projection").at("input_origins");
  const auto& wide = calls.at(3).at("projection").at("input_origins");
  const auto& loaded = region.at("jumps").at(0).at("projection").at("input_origins");
  Require(region.at("offsets") == Json::array({32, 36}) && calls.size() == 46 &&
          first.size() == 1 && first[0].at("register") == 4 && first[0].at("definition_offset") == 36 &&
          !calls[1].at("projection").contains("input_origins") &&
          !calls[2].at("projection").contains("input_origins") &&
          wide.size() == 1 && wide[0].at("definition_offset") == 76 &&
          wide[0].at("conversion") == "zero_extend64" && wide[0].at("evaluation") == "immutable" &&
          loaded.size() == 1 && loaded[0].at("definition_offset") == 744 &&
          loaded[0].at("evaluation") == "definition", region.dump());
  const auto& declared = calls[4].at("pre_transfer_values");
  const auto& indirect = calls[5].at("pre_transfer_values");
  Require(!calls[4].contains("projection") && !calls[5].contains("projection") &&
          declared.size() == 1 && declared[0].at("register") == 3 &&
          declared[0].at("expression") == "12u" && calls[5].at("target_register") == 5 &&
          indirect.size() == 2 && indirect[0].at("register") == 2 && indirect[1].at("register") == 6 &&
          !calls[6].at("projection").contains("input_origins"), region.dump());
  const auto inputs = [&](unsigned i) -> const Json& { return calls.at(i).at("projection").at("input_origins"); };
  const auto& prepared = inputs(16);
  Require(prepared.size() == 2 && prepared[0].at("expression") == "9ull" &&
          prepared[0].at("conversion") == "low32" && prepared[0].at("evaluation") == "immutable" &&
          prepared[1].at("stack_pointer_offset") == 252 && prepared[1].at("definition_offset") == 260 &&
          prepared[1].at("stack_displacement") == -8 && prepared[1].at("evaluation") == "stack_pointer" &&
          !inputs(17).back().contains("stack_pointer_offset") &&
          inputs(17).back().at("expression") == "s.x8" &&
          inputs(18).at(0).at("evaluation") == "immutable" &&
          inputs(18).at(0).at("expression") == "18446744073709551615ull", calls.dump());
  Require(inputs(19).at(0).at("expression") == "458752ull" &&
          inputs(19).at(0).at("evaluation") == "immutable" &&
          inputs(20).at(0).at("evaluation") == "definition" &&
          inputs(21).at(0).at("expression") == "536936448u" &&
          inputs(21).at(0).at("conversion") == "zero_extend64", calls.dump());
  Require(inputs(22).at(0).at("expression") == "40u" &&
          inputs(22).at(0).at("conversion") == "zero_extend64" &&
          inputs(23).at(0).at("evaluation") == "definition" &&
          inputs(24).at(0).at("expression") == "13ull" &&
          calls[25].at("target_base_source") == Json{{"kind", "constant"}, {"byte_offset", 412}, {"absolute", 60}} &&
          inputs(26).at(0).at("evaluation") == "definition", calls.dump());
  const auto& equal = inputs(27);
  Require(equal.size() == 2 && equal[0].at("evaluation") == "joined" &&
          equal[0].at("expression") == "17ull" && !equal[0].contains("definition_offset") &&
          equal[1].at("expression") == "19ull" && equal[1].at("definition_offset") == 464 &&
          !calls[28].at("projection").contains("input_origins") &&
          inputs(29).at(0).at("evaluation") == "joined" &&
          inputs(29).at(0).at("expression") == "23ull" &&
          inputs(30).at(0).at("evaluation") == "definition", calls.dump());
  Require(inputs(31).at(0).at("expression") == "5u" &&
          inputs(32).at(0).at("expression") == "7ull" &&
          inputs(33).at(0).at("evaluation") == "definition" &&
          inputs(33).at(0).at("definition_offset") == 572 &&
          inputs(33).at(0).at("expression") == "(s.z) ? s.x8 : s.x9" &&
          inputs(34).at(0).at("expression") == "1u" &&
          inputs(35).at(0).at("expression") == "0u" &&
          inputs(36).at(0).at("evaluation") == "definition" &&
          inputs(36).at(0).at("expression") == "u32((!s.z) ? 0u : 0u + 1u)", calls.dump());
  Require(inputs(37).at(0).at("expression") == "1u" &&
          inputs(37).at(1).at("expression") == "18446744073709551615ull" &&
          inputs(38).at(0).at("expression") == "4294967295u" &&
          inputs(39).at(0).at("definition_offset") == 668 &&
          inputs(39).at(0).at("expression") == "s.x8 + s.x9 + s.c" &&
          inputs(40).at(0).at("evaluation") == "definition" &&
          inputs(40).at(0).at("expression") == "s.x4 + ~s.x5 + s.c", calls.dump());
  Require(inputs(41).at(0).at("expression") == "u32(byteswap(u32(s.x8)))" &&
          inputs(42).at(0).at("definition_offset") == 696 &&
          inputs(42).at(0).at("expression") == "s.x4 + s.x2 * s.x3" &&
          inputs(43).at(0).at("evaluation") == "definition" &&
          inputs(43).at(0).at("expression") == "s.x8 + (s.x9 << 2)", calls.dump());
  const auto& opaque = calls.at(44);
  Require(opaque.contains("function") && !opaque.contains("projection") &&
          opaque.contains("pre_transfer_values") &&
          !calls.at(45).contains("pre_transfer_values"), opaque.dump() + calls.at(45).dump());
  const auto& slots = opaque.at("pre_transfer_values");
  Require(slots.at(0).at("register") == 0 && slots.at(1).at("register") == 1 &&
          slots.at(0).at("expression") == "at(+724, s.x6 + s.x4 * s.x5)" &&
          slots.at(1).at("expression") == "at(+720, s.x2 - s.x3)", slots.dump());
  for (unsigned i = 12; i < 16; ++i) {
    const auto& address = inputs(i).back();
    Require(address.at("register") == 4 && address.contains("initial_ascii") == (i < 14), address.dump());
    if (i >= 14) continue;
    const auto& note = address.at("initial_ascii");
    Require(note.at("text") == "region data" && note.at("requires_bias_multiple_of") == (i == 12 ? 1 : 4096) &&
            address.at("definition_offset") == (i == 12 ? 196 : 212), address.dump());
  }
  const auto& signed_pair = inputs(7);
  const auto& stack_pair = inputs(8);
  const auto& indexed = inputs(9);
  const auto& writeback = inputs(10);
  Require(signed_pair.size() == 2 && signed_pair[0].at("definition_offset") == 120 &&
          signed_pair[0].at("expression") == "read_s32(s.x3 + 12ull)" &&
          signed_pair[1].at("expression") == "read_s32(s.x3 + 8ull)" &&
          signed_pair[0].at("definition_bits") == 64 && !signed_pair[1].contains("conversion") &&
          stack_pair.size() == 2 && stack_pair[0].at("expression") == "read_u64(s.sp)" &&
          stack_pair[1].at("expression") == "read_u64(s.sp + 8ull)" &&
          indexed.size() == 2 && indexed[0].at("definition_offset") == 136 &&
          indexed[1].at("expression") == "read_u64(s.x2 + (s.x3 << 3))" &&
          writeback.size() == 1 && writeback[0].at("register") == 1 &&
          writeback[0].at("definition_offset") == 160 && writeback[0].at("conversion") == "zero_extend64" &&
          !calls[11].at("projection").contains("input_origins"), calls.dump());
  const auto text = Read("out/" + region.at("path").get<string>());
  Require(text.find("\"reader\"(reg[1]:32, /* guest address */ at(+36, s.x6))") != string::npos &&
          text.find("\"scalar\"(zero_extend64(8u))") != string::npos &&
          text.find("+92 pre-transfer state only: reg[3]:32=12u") != string::npos &&
          text.find("+104 pre-transfer state only: reg[2]:32=17u, reg[6]:64=at(+100, s.x9)") != string::npos &&
          text.find("\"sum\"(at(+120, read_s32(s.x3 + 12ull)), at(+120, read_s32(s.x3 + 8ull)))") != string::npos &&
          text.find("\"sum\"(reg[0]:64, zero_extend64(4u))") != string::npos &&
          text.find("reg[4] [initial ASCII \"region data\"") != string::npos &&
          text.find("\"reader\"(low32(9ull), /* guest address */ at(+252, s.sp - 8ull))") != string::npos &&
          text.find("\"scalar\"(zero_extend64(536936448u))") != string::npos &&
          text.find("\"scalar\"(zero_extend64(40u))") != string::npos &&
          text.find("\"sum\"(17ull, 19ull)") != string::npos &&
          text.find("\"scalar\"(zero_extend64(5u))") != string::npos &&
          text.find("\"scalar\"(at(+572, (s.z) ? s.x8 : s.x9))") != string::npos &&
          text.find("\"scalar\"(at(+696, s.x4 + s.x2 * s.x3))") != string::npos &&
          text.find("reg[1]:64=at(+720, s.x2 - s.x3)") != string::npos &&
          text.find("\"scalar\"(at(+744, read_u64(s.x2 + 8ull)))") != string::npos, text);
}

void JumpTargets(const string& cli, const string& clang, const string& linker, bool big, unsigned depth) {
  cli_fixture::Workspace workspace;
  std::ofstream("targets.s") << R"(
.section .rodata
offsets: .byte 0,1
.Llabel: .asciz "shared address"
.text
.type callback,%function
.global dispatch
.type dispatch,%function
dispatch:
  cmp w1,#1
  b.hi done
  adr x4,offsets
  ldrb w5,[x4,w1,uxtw]
  adr x7,first
  add x7,x7,w5,uxtw #2
  br x7
done: ret
first:
  ldr x9,[x0]
  blr x9
  ldr x9,[x0,#8]
  cbz x4,1f
  mov x10,x9
  b 2f
1: mov x10,x9
2: mov x0,xzr
  blr x10
  ldr x9,[x0]
  mov w10,w9
  blr x10
  ldr x9,[x0]
  blr x4
  blr x9
  adrp x9,:got:callback
  ldr x9,[x9,:got_lo12:callback]
  blr x9
  mov x1,#48
  ldr x9,[x1]
  blr x9
  ldr x9,[x0]
  cbz x4,3f
  ldr x9,[x0]
3: blr x9
  ldr x9,[x0]
4: mov x10,x9
  cbz w0,5f
  mov x9,x4
  b 4b
5: blr x10
  ldr x9,[x0]
6: mov x9,x9
  cbnz w1,6b
  blr x9
  ldr x8,[x3,#8]
  .rept )" << depth - 1 << R"(
  ldr x8,[x8,#24]
  .endr
  ldr x30,[x8,w2,sxtw #3]
  cbz w1,7f
  mov x8,xzr
  blr x30
  ret
7: ldr x9,[x8,#16]
  adr x0,.Llabel-)" << depth << R"(
  .rept )" << depth << R"(
  add x0,x0,#1
  .endr
  add x1,x0,#7
  mov x2,x0
  sub x0,x1,#7
  blr x9
  mov x4,x20
  .rept )" << depth << R"(
  cbz w0,8f
  mov x4,x21
8:
  .endr
  ldr x10,[x4]
  blr x10
  ret
.size dispatch,.-dispatch
)";
  RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-c", "targets.s"});
  RunChecked({linker, "-shared", "targets.o", "-o", "targets.so"});
  RunChecked({cli, "d", "targets.so", "-o", "out", "--json"}, 3);
  const auto rows = Json::parse(Read("out/manifest.json")).at("entries");
  const auto& region = rows.at(0).at("relative_continuation");
  const auto& calls = region.at("calls");
  Require(calls.size() == 13 && !rows[0].contains("source"), calls.dump());
  for (const auto& call : calls)
    Require(call.at("implementation") == "unknown" && call.at("transfer_resolution") == "unknown" &&
            !call.contains("function") && !call.contains("target_va") && !call.contains("target_input") &&
            !call.contains("link_symbol") && !call.contains("target_root"), call.dump());
  // A bypass, a narrow copy, resumption, distinct reads of one address,
  // and a backedge changing the source of a single copy all defeat proof.
  for (auto i : {0, 2, 3, 4, 7, 8}) Require(!calls[i].contains("target_load"), calls[i].dump());
  for (auto i : {0, 2, 7, 8}) Require(!calls[i].contains("target_observation"), calls[i].dump());
  Require(calls[1].at("target_load") == Json{{"byte_offset", 40}, {"bits", 64}, {"value_known", false},
              {"base_register", 0}, {"displacement", 8}} &&
          calls[1].at("target_base_source") == Json{{"kind", "normal_response"}, {"register", 0}, {"byte_offset", 36}} &&
          calls[4].at("target_observation") == Json{{"evaluation", "normal_return"}, {"register", 9},
                                                   {"definition_offset", 84}} &&
          calls[5].at("target_base_source").at("pc_offset") == 92 &&
          calls[5].at("target_slot_import").at("name") == "callback" &&
          calls[6].at("target_base_source") == Json{{"kind", "constant"}, {"byte_offset", 104}, {"absolute", 48}} &&
          calls[9].at("target_load").at("byte_offset") == 156, calls.dump());
  const auto& indexed = calls.at(10);
  const auto& other = calls.at(11);
  const auto& joins = region.at("target_base_joins");
  Require(joins.size() == depth && !calls.back().contains("target_base_source") &&
          joins.front().at("loads") == Json::array({calls.back().at("target_load").at("byte_offset")}), joins.dump());
  for (unsigned i = 0; i < depth; ++i) {
    const auto& edges = joins[i].at("incoming");
    Require(edges.size() == 2 && edges[1].at("source").at("register") == 21 &&
            (i + 1 == depth ? edges[0].at("source").at("register") == 20 : edges[0].at("join") == i + 1),
            edges.dump());
  }
  const auto& prepared = other.at("pre_transfer_values");
  Require(prepared.size() >= 3, other.dump());
  for (unsigned reg = 0; reg < 3; ++reg)
    Require(prepared[reg].at("register") == reg &&
            prepared[reg].at("initial_ascii").at("text") == (reg == 1 ? "address" : "shared address"),
            prepared.dump());
  const auto& chain = region.at("target_base_loads");
  Require(indexed.at("target_register") == 30 && indexed.at("target_load").at("byte_offset") == 172 + depth * 4 &&
          indexed.at("target_load").at("index") == Json{{"register", 2}, {"width", 32}, {"scale", 8}, {"signed", true}} &&
          indexed.at("target_base_source").at("byte_offset") == 172 + (depth - 1) * 4 &&
          other.at("target_load").at("displacement") == 16 &&
          other.at("target_base_source") == indexed.at("target_base_source") &&
          chain.size() == depth, calls.dump());
  for (unsigned i = 0; i < depth; ++i) {
    const auto& load = chain.at(depth - i - 1);
    Require(load.at("byte_offset") == 172 + i * 4 && !load.at("value_known") &&
            load.at("base_register") == (i ? 8 : 3) && load.at("displacement") == (i ? 24 : 8) &&
            (i ? load.at("base_source") == Json{{"kind", "load"}, {"byte_offset", 168 + i * 4}}
               : load.at("base_source") == Json{{"kind", "normal_response"}, {"register", 3},
                                               {"byte_offset", 168}}), load.dump());
  }
  const auto text = Read("out/" + region.at("path").get<string>());
  Require(text.find("+64 call via reg10, target loaded at +40 from [reg0 + 8]") != string::npos &&
          text.find("declared slot import \"callback\"") != string::npos &&
          text.find("from [reg8 + i32(reg2) * 8] (registers at load)") != string::npos &&
          text.find("const u64 target = s.x30;") != string::npos, text.substr(0, 1200));
}

// Both paths read the same physical pair. The selected result is part of
// the identity, even if copied into a common destination before the call.
void JumpState(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  std::ofstream("state.s") << R"(
.section .rodata
offsets: .byte 0,(cycle-first)/4,(adjust-first)/4
.text
.global dispatch
.type dispatch,%function
dispatch:
  cmp w1,#2
  b.hi done
  adr x4,offsets
  ldrb w5,[x4,w1,uxtw]
  adr x7,first
  add x7,x7,w5,uxtw #2
  br x7
done: ret
first:
  nop
  mov x9,x20
  blr x9
  mov x10,x21
  blr x10
  ldp x8,x9,[x0,#16]!
  cbz w3,1f
  mov x11,x8
  b 2f
1: mov x11,x9
2: blr x11
  ldr x30,[sp,#40]
  blr x30
  ldr x10,[x5,w4,sxtw]
  blr x10
  ldp x8,x9,[x19],#16
  cbz w2,3f
  mov x2,x9
  blr x2
  b 5f
3: cbz w4,4f
  ldr x10,[x8]
  blr x10
  ret
4: ldr x11,[x9,#8]
  blr x11
5: ldr x12,[x23]
  cbz w1,6f
  blr x22
  b 7f
6: blr x12
7: cbz w3,8f
  mov x14,x20
  b 9f
8: mov x14,x21
9: blr x14
cycle:
  mov x15,x24
  blr x15
  cbnz w1,cycle
  ret
adjust:
  sub x4,x19,#32
  ldr x4,[x4,#8]
  blr x4
  add x7,x21,#12
  ldp x5,x6,[x7]
  add x3,x6,#24
  mov x8,x3
  sub x8,x8,#8
  ldr x11,[x8,#8]
  blr x11
  add x9,x21,#16
  cbz x0,1f
  mov x9,x22
1: add x9,x9,#8
  ldr x11,[x9]
  blr x11
  ldr x6,[x1]
  add x9,x6,#8
  blr x9
  adrp x9,:got:external_slot
  add x9,x9,#8
  sub x10,x9,#8
  ldr x10,[x10,:got_lo12:external_slot]
  blr x10
  sub x4,x20,w5,sxtw #3
  add x4,x4,#24
  mov w5,w0
  ldr x11,[x4]
  blr x11
  adrp x9,:got:external_slot
  add x9,x9,x0
  ldr x10,[x9,:got_lo12:external_slot]
  blr x10
  add x9,x20,x1
  add x9,x9,x1
  ldr x10,[x9]
  blr x10
  ldr x4,[x5]
  ccmp x4,x6,#0,ne
  csel x3,x1,x2,eq
  fmov d4,x1
  fadd d4,d4,d5
  fcmp d4,d6
  blr x4
  ldr x4,[x5]
  cset w4,ne
  blr x4
  ldr x4,[x5]
  fmov x4,d4
  blr x4
  ldr x4,[x5]
  cbz w0,2f
  csel x4,x2,x3,ne
2: blr x4
  ldp x5,x6,[x0]
  mov x7,x5
  cbz w0,3f
  mov x7,x6
3: mov x8,x7
  mov x7,x1
  ldr x9,[x8]
  ldr x10,[x8,#8]
  cbz w1,4f
  blr x9
  b 5f
4: blr x10
5: cbz w2,6f
  csel x8,x5,x6,eq
6: ldr x9,[x8]
  blr x9
  mov x8,x1
  cbz w0,7f
  mov x8,x2
7: mov x6,x8
8: cbnz w0,8b
  ldr x9,[x6]
  blr x9
  cbz w1,9f
  ldp x6,x7,[x2,#16]
  add x8,x7,w3,sxtw #3
  mov w3,w0
  sub x8,x8,#24
  b 10f
9: ldr w0,[x8],#12
10: ldr x9,[x8]
  blr x9
  ldr d5,[x5,#-16]!
  mov x7,x5
  mov x5,x1
  ldr x10,[x7,#32]
  blr x10
  ldr x9,[x8],#8
  blr x8
  cbz w1,11f
  adr x7,first
  add x7,x7,#8
  b 12f
11: add x7,x20,x2
  add x7,x7,x3
12: ldr x10,[x7]
  blr x10
  ret
.type external_slot,%function
.size dispatch,.-dispatch
)";
  RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-c", "state.s"});
  RunChecked({linker, "-shared", "state.o", "-o", "state.so"});
  RunChecked({cli, "d", "state.so", "-o", "out", "--json"}, 3);
  const auto rows = Json::parse(Read("out/manifest.json")).at("entries");
  const auto& region = rows.at(0).at("relative_continuation");
  const auto& calls = region.at("calls");
  Require(calls.size() == 32 && calls[0].at("target_observation") ==
              Json{{"evaluation", "landing"}, {"register", 9}, {"source_register", 20}} &&
          calls[1].at("target_observation") == Json{{"evaluation", "normal_return"}, {"register", 10},
              {"source_register", 21}, {"definition_offset", 40}} &&
          !calls[2].contains("target_load") && !calls[2].contains("target_observation"), calls.dump());
  // Two replies agree on the slot but not on the definition offset.
  Require(calls[8].at("target_observation") ==
              Json{{"evaluation", "latest_normal_return"}, {"register", 22}} &&
          !calls[8].contains("target_load") &&
          calls[9].at("target_base_source") ==
              Json{{"kind", "latest_normal_return"}, {"register", 23}} &&
          !calls[10].contains("target_observation") && !calls[10].contains("target_load"), calls.dump());
  Require(calls[11].at("target_observation") ==
              Json{{"evaluation", "landing_or_normal_return"}, {"register", 15}, {"source_register", 24}},
          calls[11].dump());
  for (const auto& call : calls)
    Require(call.at("implementation") == "unknown" && !call.contains("target_input") &&
            !call.contains("function") && !call.contains("target_va"), call.dump());
  Require(calls[3].at("target_load") == Json{{"byte_offset", 76}, {"bits", 64}, {"value_known", false},
              {"stack_base", true}, {"displacement", 40}} && !calls[3].contains("target_base_source") &&
          calls[4].at("target_load").at("index") ==
              Json{{"register", 4}, {"width", 32}, {"scale", 1}, {"signed", true}} &&
          calls[5].at("target_load").at("pair_element") == 1 &&
          calls[5].at("target_load").at("displacement") == 8, calls.dump());
  const auto& chain = region.at("target_base_loads");
  Require(calls[12].at("target_base_source") ==
              Json{{"kind", "landing"}, {"register", 19}, {"addend", -32}} &&
          calls[13].at("target_base_source").at("kind") == "load" &&
          calls[13].at("target_base_source").at("pair_element") == 1 &&
          calls[13].at("target_base_source").at("addend") == 16 &&
          !calls[14].contains("target_base_source") &&
          !calls[15].contains("target_load") && !calls[15].contains("target_observation") &&
          calls[16].at("target_slot_import").at("name") == "external_slot" &&
          calls[16].at("target_load").at("value_known") == false, calls.dump());
  const auto after_slot = calls[16].at("byte_offset").get<unsigned>();
  Require(calls[17].at("target_base_source") ==
              Json{{"kind", "normal_response"}, {"register", 20}, {"byte_offset", after_slot},
                   {"addend", 24}, {"computed_index", ComputedIndex(5, after_slot + 4, 32, true, 8, true)}} &&
          calls[18].at("target_base_source").at("computed_index") == ComputedIndex(0, after_slot + 28) &&
          !calls[18].contains("target_slot_import") && !calls[19].contains("target_base_source"), calls.dump());
  Require(calls[20].at("target_load").at("base_register") == 5 &&
          calls[20].at("target_base_source").at("byte_offset") == calls[19].at("byte_offset"), calls[20].dump());
  for (auto i : {21, 22, 23})
    Require(!calls[i].contains("target_load") && !calls[i].contains("target_observation"), calls[i].dump());
  const auto& joins = region.at("target_base_joins");
  const auto& shared = joins.at(0);
  const auto& merged = shared.at("incoming");
  Require(shared.at("register") == 7 && shared.at("loads") ==
              Json::array({calls[24].at("target_load").at("byte_offset"), calls[25].at("target_load").at("byte_offset")}) &&
          merged.size() == 2 && merged[0].at("edge") == "taken" && merged[1].at("edge") == "fallthrough" &&
          merged[0].at("load").at("pair_element") == 0 && merged[1].at("load").at("pair_element") == 1 &&
          merged[0].at("load").at("byte_offset") == merged[1].at("load").at("byte_offset"), shared.dump());
  const auto& partial = joins.at(1).at("incoming");
  Require(partial.size() == 2 && partial[0].at("source").at("kind") == "latest_normal_return" &&
          partial[1].at("unknown") == true, joins.dump());
  const auto& back = joins.at(2).at("incoming");
  const auto& upstream = joins.at(5).at("incoming");
  Require(joins.size() == 6 && back.size() == 2 && back[0].at("join") == 5 &&
          back[1].at("join") == 2 && back[1].at("edge") == "taken" &&
          upstream[0].at("source").at("register") == 1 && upstream[1].at("source").at("register") == 2,
          joins.dump());
  const auto& adjusted = joins.at(3).at("incoming");
  const auto at = calls[27].at("byte_offset").get<unsigned>();
  Require(adjusted[0].at("load").at("byte_offset") == at + 8 &&
          adjusted[0].at("load").at("pair_element") == 1 && adjusted[0].at("load").at("displacement") == 24 &&
          adjusted[0].at("addend") == -24 && adjusted[0].at("computed_index") == ComputedIndex(3, at + 12, 32, true, 8) &&
          adjusted[1].at("calculation") == Json{{"byte_offset", at + 28}, {"register", 8}, {"addend", 12}},
          adjusted.dump());
  Require(calls[29].at("target_base_calculation") ==
              Json{{"byte_offset", at + 40}, {"register", 5}, {"addend", -16}} &&
          !calls[30].contains("target_load") && !calls[30].contains("target_observation"), calls.dump());
  const auto& mixed = joins.at(4).at("incoming");
  Require(mixed[0].at("source").at("kind") == "pc_relative" &&
          mixed[0].at("source").at("pc_offset").get<unsigned>() +
              mixed[0].at("source").at("addend").get<int>() == 40 &&
          mixed[1].at("unknown") == true, mixed.dump());
  for (auto i : {24, 25, 26, 27, 28, 29, 31})
    Require(!calls[i].contains("target_base_source") && calls[i].at("target_load").at("value_known") == false,
            calls[i].dump());
  Require(chain.size() == 3 && chain[2].at("byte_offset") == calls[13].at("target_base_source").at("byte_offset") &&
          chain[2].at("pair_element") == 1 && chain[2].at("base_source") ==
              Json{{"kind", "normal_response"}, {"register", 21}, {"addend", 12},
                   {"byte_offset", calls[12].at("byte_offset")}}, chain.dump());
  for (unsigned i = 0; i < 2; ++i) {
    Require(calls[6 + i].at("target_base_source") ==
                Json{{"kind", "load"}, {"byte_offset", 92}, {"pair_element", i}} &&
            chain[i].at("byte_offset") == 92 && chain[i].at("pair_element") == i &&
            chain[i].at("base_register") == 19 && chain[i].at("displacement") == i * 8 &&
            chain[i].at("base_source") ==
                Json{{"kind", "normal_response"}, {"register", 19}, {"byte_offset", 88}}, region.dump());
  }
  const auto text = Read("out/" + region.at("path").get<string>());
  Require(text.find("target from reg20 at latest landing") != string::npos &&
          text.find("Base join at +") != string::npos &&
          text.find("base from landing reg19 -32") != string::npos &&
          text.find("target from reg21 after normal response at +40") != string::npos &&
          text.find("target loaded at +76 from [sp + 40]") != string::npos &&
          text.find("base from load at +92 element 1") != string::npos &&
          text.find("target from reg22 after latest normal response") != string::npos &&
          text.find("base from reg23 after latest normal response") != string::npos &&
          text.find("target from reg24 at latest landing or normal response") != string::npos, text);
}

// Every landing shares the remaining suffix. Replaying discovery per slot
// would expand this linear function into a quadratic number of statements.
void SharedSuffix(const string& cli, const string& clang, const string& linker, unsigned count,
                  bool transfer, bool intermediate = false) {
  cli_fixture::Workspace workspace;
  std::ofstream assembly("suffix.s");
  assembly << ".section .rodata\n.balign 2\noffsets:\n";
  for (unsigned i = 0; i < count; ++i) assembly << ".hword " << i << "\n";
  assembly << ".text\n.global dispatch\n.type dispatch,%function\ndispatch:\n"
           << "cmp w1,#" << count - 1 << "\n  b.hi end\n" << (intermediate ? "  cbz x0,end" : "") << R"(
  adr x4,offsets
  ldrh w5,[x4,w1,uxtw #1]
  adr x6,first
  add x6,x6,w5,uxtw #2
  br x6
first:
  .rept )" << count << R"(
  add x2,x2,#1
  .endr
)" << (transfer ? "  b consume\n" : "") << R"(
end: ret
.size dispatch,.-dispatch
)";
  if (transfer) assembly << ".type consume,%function\nconsume: add x0,x2,#1\nret\n.size consume,.-consume\n";
  assembly.close();
  RunChecked({"ccache", clang, "--target=aarch64-linux-gnu", "-c", "suffix.s"});
  RunChecked({linker, "-shared", "suffix.o", "-o", "suffix.so"});
  RunChecked({cli, "d", "suffix.so", "-o", "out", "--json"}, transfer ? 0 : 3);
  const auto manifest = Json::parse(Read("out/manifest.json"));
  const auto& region = manifest.at("entries").at(0).at("relative_continuation");
  Require(region.at("instructions") == count + 1 && region.at("stops").empty() &&
          region.at("offsets").size() == count, region.dump());
  const auto body = Read("out/" + region.at("path").get<string>());
  std::size_t assignments = 0;
  for (auto pos = body.find("s.x2 ="); pos != string::npos; pos = body.find("s.x2 =", pos + 1))
    ++assignments;
  Require(assignments == count, "shared suffix was omitted or duplicated");
  if (transfer) {
    const auto& jumps = region.at("jumps");
    const auto& inputs = jumps.at(0).at("projection").at("input_origins");
    Require(jumps.size() == 1 && inputs.size() == 1 && inputs[0].at("register") == 2 &&
            inputs[0].at("definition_offset") == (intermediate ? 32 : 28) + 4 * (count - 1), jumps.dump());
  }
}

void RelativeCoordinates(const string& cli, const string& clang, const string& linker) {
  cli_fixture::Workspace workspace;
  const auto row = Export(cli, clang, linker,
      "adr x5,.; and w3,w3,#15; ldrh w5,[x5,w3,uxtw #1]; mov x3,x0; adr x7,.; "
      "add x7,x7,w5,sxth #2; mov x5,x1; br x7");
  const auto& target = row.at("entry_region").at("transfers").at(0).at("relative_target");
  const auto& load = target.at("load");
  Require(load.at("table_base").at("pc_offset") == 0 && load.at("byte_offset") == 8 &&
          load.at("index").at("upper_inclusive") == 15 && load.at("index").at("scale") == 2 &&
          target.at("base").at("pc_offset") == 16 && target.at("add_offset") == 20 &&
          !load.contains("dispatch_table") && !load.contains("slot_import"), target.dump());
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "expected abcd, clang and ld.lld");
  for (bool big : {false, true}) JoinedBaseAddresses(argv[1], argv[2], argv[3], big);
  for (unsigned count : {200u, 201u, 400u, 800u}) {
    string body = "ldr x8,[x0]; ";
    for (unsigned i = 0; i < count; ++i)
      body += "cbz x2,1f; add x8,x8,#8; b 2f; 1: add x8,x8,#8; 2: ";
    BaseSource(argv[1], argv[2], argv[3], body,
               {{"kind","load"},{"byte_offset",0},{"addend",8 * count}},
               "load at +0 + " + std::to_string(8 * count));
  }
  for (bool big : {false, true}) {
    BaseSource(argv[1], argv[2], argv[3], "ldp x4,x5,[x0],#16; mov x8,x0; ",
               {{"kind", "entry"}, {"register", 0}, {"addend", 16}}, "entry reg0 + 16", big);
    BaseSource(argv[1], argv[2], argv[3], "ldr x4,[x0,#8]!; mov x8,x0; ",
               {{"kind", "entry"}, {"register", 0}, {"addend", 8}}, "entry reg0 + 8", big);
    BaseSource(argv[1], argv[2], argv[3], "ldr x8,[x0]; str q8,[x8],#16; sub x8,x8,#24; ",
               {{"kind", "load"}, {"byte_offset", 0}, {"addend", -8}}, "load at +0 -8", big);
    BaseSource(argv[1], argv[2], argv[3], "blr x1; str w4,[x0],#4; mov x8,x0; ",
               {{"kind", "normal_response"}, {"byte_offset", 0}, {"register", 0}, {"addend", 4}},
               "reg0 after normal response at +0 + 4", big);
    for (auto setup : {"mov x8,x0; 1: ldr w4,[x8],#4; cbnz x2,1b; ",
                       "mov x8,x0; cbz x2,1f; str w4,[x8],#4; 1: ",
                       "mov x8,x0; ld1 {v1.16b},[x8],x2; "})
      BaseSource(argv[1], argv[2], argv[3], setup, nullptr, {}, big);
    BaseSource(argv[1], argv[2], argv[3], "mov x8,x0; str w4,[x8],#4; blr x1; ",
               {{"kind","normal_response"},{"byte_offset",8},{"register",8}},
               "reg8 after normal response at +8", big);
  }
  SharedSuffix(argv[1], argv[2], argv[3], 201, true, true);
  for (unsigned count : {200, 201, 400, 800})
    for (bool transfer : {false, true}) SharedSuffix(argv[1], argv[2], argv[3], count, transfer);
  for (unsigned depth : {200, 201, 400, 800}) JumpTargets(argv[1], argv[2], argv[3], false, depth);
  JumpTargets(argv[1], argv[2], argv[3], true, 2);
  for (bool big : {false, true}) {
    RepeatedSite(argv[1], argv[2], argv[3], big);
    JumpCalls(argv[1], argv[2], argv[3], big);
    JumpBindings(argv[1], argv[2], argv[3], big);
    JumpInputs(argv[1], argv[2], argv[3], big);
    JumpState(argv[1], argv[2], argv[3], big);
    JoinedLoadChain(argv[1], argv[2], argv[3], big);
    BaseCalculation(argv[1], argv[2], argv[3], big);
    AccessBase(argv[1], argv[2], argv[3], big);
    EntryLoadBase(argv[1], argv[2], argv[3], big);
    SpilledTable(argv[1], argv[2], argv[3], big);
    LoadedIndexTable(argv[1], argv[2], argv[3], big);
    LoadedBase(argv[1], argv[2], argv[3], big);
    InitialBaseTable(argv[1], argv[2], argv[3], big);
    FixedPointerSlot(argv[1], argv[2], argv[3], big);
    ResponseRoot(argv[1], argv[2], argv[3], big);
    RetainedPointers(argv[1], argv[2], argv[3], big);
    PointerChain(argv[1], argv[2], argv[3], big, 2);
    PointerChain(argv[1], argv[2], argv[3], big, 3, true);
    PairedPointerChain(argv[1], argv[2], argv[3], big);
    ComputedTargets(argv[1], argv[2], argv[3], big);
    EntryChoices(argv[1], argv[2], argv[3], big);
    EntryLocations(argv[1], argv[2], argv[3], big);
    EntryAddress(argv[1], argv[2], argv[3], big);
    RelativeTable(argv[1], argv[2], argv[3], big, ".rodata", true);
    RelativeTable(argv[1], argv[2], argv[3], big, ".data", false);
    RelativeTable(argv[1], argv[2], argv[3], big, ".rodata", true, true);
    RelativeTable(argv[1], argv[2], argv[3], big, ".data", false, true);
    RelativeTable(argv[1], argv[2], argv[3], big, ".rodata", true, false, true);
    RelativeTable(argv[1], argv[2], argv[3], big, ".rodata", true, true, true);
    RelativeTable(argv[1], argv[2], argv[3], big, ".data", false, false, true);
  }
  RelativeCoordinates(argv[1], argv[2], argv[3]);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp x0,#0; cset w3,ne", 1);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp x0,#0; cset x3,eq; lsl x3,x3,#4", 16, true);
  GuardedIndex(argv[1], argv[2], argv[3],
      "and w1,w1,#3; mov w2,#4; cmp x0,#0; csel w3,w1,w2,ne", 7);
  GuardedIndex(argv[1], argv[2], argv[3],
      "and w2,w2,#3; cmp x0,#0; csinc w3,wzr,w2,eq", 7);
  GuardedIndex(argv[1], argv[2], argv[3],
      "mov w2,#-6; cmp x0,#0; csinv w3,wzr,w2,eq", 5);
  GuardedIndex(argv[1], argv[2], argv[3],
      "mov x2,#-9; cmp x0,#0; csneg x3,xzr,x2,eq", 9, true);
  GuardedIndex(argv[1], argv[2], argv[3],
      "mov w2,#-1; cmp x0,#0; csinc w3,wzr,w2,eq", 0, true);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp x0,#0; csetm w3,ne", {});
  GuardedIndex(argv[1], argv[2], argv[3], "cmp x0,#0; csel w3,wzr,w1,ne", {});
  GuardedIndex(argv[1], argv[2], argv[3],
      "mov w1,#3; 1: cmp x0,#0; csel w3,wzr,w1,ne; mov w1,w2; cbnz x0,1b", {});
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#86; b.hi 3f", 86);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#14; b.gt 3f; ldr x1,[x0]; b.hi 3f", 14);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp x3,#23; cbz x1,3f; b.hs 3f", 22, true);
  GuardedIndex(argv[1], argv[2], argv[3], "adds w3,w1,#13; cbnz x0,3f; b.lo 3f", 12);
  GuardedIndex(argv[1], argv[2], argv[3],
      "cbz x0,1f; cmp w3,#8; b 4f; 1: cmp w3,#27; 4: b.hi 3f", 27);
  GuardedIndex(argv[1], argv[2], argv[3],
      "cbz x0,1f; mov w3,w1; cmp w1,#23; b 4f; 1: mov w3,w2; cmp w2,#5; 4: b.hs 3f", 22);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#7; 1: cbnz x0,1b; b.hi 3f", 7);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#8; cbz x0,3f; csel w2,w1,w0,eq; b.hi 3f", 8);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#8; b.hi 3f; cmp w2,#5; cbz x0,3f; b.hi 3f", 8);
  GuardedIndex(argv[1], argv[2], argv[3],
      "cmp w3,#9; cbz x1,1f; b.hs 3f; b 2f; 1: b.hi 3f", 9);
  for (const auto* guard : {"cmp w3,#7; cbz x0,3f; cmp w1,#7; b.hi 3f",
                            "cmp w3,#7; cbz x0,3f; msr nzcv,x1; b.hi 3f",
                            "cmp w3,#7; cbz x0,3f; mov w3,w1; b.hi 3f",
                            "cbz x0,1f; cmp w3,#7; 1: b.hi 3f",
                            "cbz x0,1f; cmp w3,#7; b 4f; 1: cmp w2,#7; 4: b.hi 3f",
                            "cmp w3,#7; 1: cbz x0,4f; cmp w1,#7; b 1b; 4: b.hi 3f",
                            "cmp w3,#7; cbz x0,1f; b.hi 3f; b 2f; 1: b.ls 3f"})
    GuardedIndex(argv[1], argv[2], argv[3], guard, std::nullopt);
  GuardedIndex(argv[1], argv[2], argv[3], "adds w3,w1,#15; b.lo 3f", 14);
  GuardedIndex(argv[1], argv[2], argv[3], "adds x3,x3,#1; b.hs 2f; ret", 0, true);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w2,#13; adds w3,w2,w1; b.ls 3f", 12);
  GuardedIndex(argv[1], argv[2], argv[3], "mov x2,#-17; subs x3,x1,x2; b.lo 3f", 16, true);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w2,#21; subs w3,w2,w1; b.lo 3f", 21);
  GuardedIndex(argv[1], argv[2], argv[3], "adds w2,w1,#8; mov w3,w2; b.lo 3f", 7);
  GuardedIndex(argv[1], argv[2], argv[3], "subs w3,w1,#11; b.ne 3f", 0);
  GuardedIndex(argv[1], argv[2], argv[3], "adds w3,w1,#5; b.vc 3f", 0x80000004u);
  GuardedIndex(argv[1], argv[2], argv[3], "subs w3,w1,#5; b.vc 3f", 0x7fffffffu);
  GuardedIndex(argv[1], argv[2], argv[3], "adds w3,w1,#13; b.mi 3f", 0x7fffffffu);
  for (const auto* guard : {"adds w3,w1,#7; b.hs 3f", "adds w3,w1,#8; mov w3,w2; b.lo 3f",
                            "adds w3,w1,#5; cmp w2,#5; b.lo 3f", "adds w3,w1,w2; b.lo 3f",
                            "cbz x0,2f; adds w3,w1,#9; b.lo 3f",
                            "adds w3,w1,#6; b.lo 3f; 1: cbz x0,2f; mov w3,w4; b 1b"})
    GuardedIndex(argv[1], argv[2], argv[3], guard, std::nullopt);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w3,w1; cmp w1,#18; b.hi 3f", 18);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w1,w3; cmp w1,#17; b.hi 3f", 17);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w1,#8; mov w3,w1; b.hs 3f", 7);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w1,#7; b.hi 3f; mov w3,w1", 7, true);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w1,w3; cmp x1,#8; b.hi 3f", std::nullopt, true);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w1,#9; b.hi 3f; mov w2,w1; cbz x0,3f; mov w3,w2", 9);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w2,w1; mov w3,w1; cmp w2,#5; b.hi 3f", 5);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w3,w1; cbz x0,3f; cmp w1,#27; b.hi 3f", 27);
  GuardedIndex(argv[1], argv[2], argv[3], "mov x3,x1; cbz x0,3f; cmp x1,#19; b.hs 3f", 18, true);
  GuardedIndex(argv[1], argv[2], argv[3],
      "mov w3,w1; cmp w1,#17; b.ls 2f; cmp w1,#41; b.hi 3f", 41);
  GuardedIndex(argv[1], argv[2], argv[3],
      "ldr w2,[x0]; mov w3,w2; cbz x0,3f; mov w1,w2; cbz x4,3f; cmp w1,#8; b.hi 3f", 8);
  for (const auto* guard : {"mov w3,w1; cbz x0,3f; add w1,w1,#1; cmp w1,#6; b.hi 3f",
                            "mov w3,w1; cbz x0,1f; mov w3,w2; 1: cmp w1,#8; b.hi 3f",
                            "mov w3,w1; 1: cbz x0,4f; mov w1,w2; b 1b; 4: cmp w1,#7; b.hi 3f",
                            "ldr w3,[x0]; cbz x0,3f; ldr w1,[x0]; cmp w1,#4; b.hi 3f"})
    GuardedIndex(argv[1], argv[2], argv[3], guard, std::nullopt);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w1,w3; cbz x0,3f; cmp x1,#9; b.hi 3f",
               std::nullopt, true);
  GuardedIndex(argv[1], argv[2], argv[3], "movz x2,#12; mov w3,w1; cmp w2,w1; b.lo 3f", 12);
  GuardedIndex(argv[1], argv[2], argv[3], "orr x3,x1,#0x100000000; cmp w1,#11; b.hi 3f", 11);
  GuardedIndex(argv[1], argv[2], argv[3], "orr x3,x1,#0x100000000; cmp x1,#11; b.hi 3f",
               std::nullopt, true);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w3,w1; cmp w1,#7; b.hi 3f; cbz x0,3f", 7, true);
  GuardedIndex(argv[1], argv[2], argv[3],
      "cmp w1,#9; b.hi 3f; mov w3,w1; 1: cbz x0,2f; mov w3,w3; b 1b", 9);
  for (const auto* guard : {"mov w3,w1; add w1,w1,#1; cmp w1,#8; b.hi 3f",
                            "cmp w1,#8; b.hi 3f; mov w3,w1; add w3,w3,#1",
                            "orr x3,x1,#0x80000000; cmp w1,#11; b.hi 3f",
                            "mov w3,w1; cmp w1,#8; b.hi 3f; 1: cbz x0,2f; mov w3,w2; b 1b"})
    GuardedIndex(argv[1], argv[2], argv[3], guard, std::nullopt);
  GuardedIndex(argv[1], argv[2], argv[3], "ldr w3,[x0]; cmp w3,#15; b.hi 3f", 15);
  GuardedIndex(argv[1], argv[2], argv[3], "ldp w2,w3,[x0]; cmp w3,#11; b.hi 3f; cbz x1,3f", 11);
  GuardedIndex(argv[1], argv[2], argv[3], "ldr w2,[x0]; mov x3,x2; cmp w2,#9; b.hi 3f", 9);
  GuardedIndex(argv[1], argv[2], argv[3], "ldr w3,[x0]; cmp w3,#6; ldr w1,[x0]; b.hi 3f", 6);
  for (const auto* guard : {"ldr w3,[x0]; cmp w3,#7; ldr w3,[x0]; b.hi 3f",
                            "ldp w2,w3,[x0]; cmp w2,#7; b.hi 3f",
                            "ldr w2,[x0]; ldr w3,[x0]; cmp w2,#7; b.hi 3f",
                            "ldr w3,[x0]; cmp w3,#7; b.hi 3f; ldr w3,[x0]; b 2f",
                            "ldr w3,[x0]; cmp w3,#7; b.hi 3f; 1: cbz w0,2f; ldr w3,[x0]; b 1b"})
    GuardedIndex(argv[1], argv[2], argv[3], guard, std::nullopt);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#8; b.hi 3f; cbz x0,3f", std::nullopt, true);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp x3,#25; b.hi 3f; cmp w3,#8; b.hi 3f", 8, true);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#8; b.hi 3f; cmp x3,#25; b.hi 3f", 8, true);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#13; b.hi 3f; cbz x0,3f", 13);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#7; b.hi 3f; cmp w3,#19; b.hi 3f", 7);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w2,#6; cmp w2,w3; b.lo 3f", 6);
  GuardedIndex(argv[1], argv[2], argv[3], "mov x2,#6; cmp x2,x3; b.ls 3f", 5);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#0; b.ne 3f; cbnz x4,3f", 0);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp w3,#7; b.hi 3f; 1: cbnz w0,1b", 7);
  GuardedIndex(argv[1], argv[2], argv[3],
      "cbz x0,1f; cmp w3,#13; b.hi 3f; b 2f; 1: cmp w3,#21; b.hi 3f; cbz x1,3f", 21);
  GuardedIndex(argv[1], argv[2], argv[3], "cmp x3,#27; b.lo 2f; ret", 26);
  GuardedIndex(argv[1], argv[2], argv[3], "mov w2,#9; cmp w3,w2; mov x2,x1; b.hs 3f", 8);
  GuardedIndex(argv[1], argv[2], argv[3],
      "cbz x0,1f; cmp w3,#11; b.ls 2f; ret; 1: cmp w3,#25; b.hi 3f", 25);
  for (const auto* guard : {"cmp w3,#12; b.gt 3f", "cmp w3,#12; b.hi 2f",
                            "cmp w3,#12; mov x3,x1; b.hi 3f", "cmp w3,#12; cmp w1,#3; b.hi 3f",
                            "cbz x1,2f; cmp w3,#12; b.hi 3f",
                            "mov w2,#6; cmp w2,w3; b.hs 3f",
                            "cmp w3,#7; b.hi 3f; 1: cbz w0,2f; mov x3,x1; b 1b",
                            "cmp w3,#5; b.hi 2f; b 2f"})
    GuardedIndex(argv[1], argv[2], argv[3], guard, std::nullopt);
  RelativeJump(argv[1], argv[2], argv[3],
      "ldrb w3,[x5,w3,uxtw]; adr x5,.; add x11,x5,w3,sxtb #2", 8, true, 2);
  RelativeJump(argv[1], argv[2], argv[3],
      "adr x8,.; ldrh w9,[x5,x3,lsl #1]; mov x7,x9; add x9,x8,w7,uxth #1; mov x11,x9", 16, false, 1);
  RelativeJump(argv[1], argv[2], argv[3],
      "ldrsw x9,[x5,x3,lsl #2]; adr x6,.; add x11,x6,x9", 32, true);
  RelativeJump(argv[1], argv[2], argv[3],
      "ldrsw x9,[x5,x3,lsl #2]; adr x6,.; add x11,x9,x6", 32, true);
  RelativeJump(argv[1], argv[2], argv[3],
      "ldrh w9,[x5,x3,lsl #1]; cbz x0,1f; mov x4,x9; b 2f; 1: mov x4,x9; 2: adr x6,.; add x11,x4,x6", 16);
  RelativeJump(argv[1], argv[2], argv[3],
      "ldr x9,[x5,x3,lsl #3]; adr x6,.; add x11,x6,x9,lsl #2", 64, true, 2);
  RelativeJump(argv[1], argv[2], argv[3],
      "ldrb w9,[x5,x3]; cbz x0,1f; mov x4,x9; b 2f; 1: mov x4,x9; 2: adr x6,.; add x11,x6,x4", 8);
  RelativeJump(argv[1], argv[2], argv[3],
      "ldrsb w9,[x5,x3]; adr x6,.; add x11,x6,w9,sxtw #1", 8, true, 1);
  for (auto body : {"ldrb w9,[x5,x3]; add x11,x6,w9,sxtb #2",
                    "ldrsw x9,[x5,x3,lsl #2]; adr x6,.; sub x11,x9,x6",
                    "ldrb w9,[x5,x3]; adr x6,.; sub x11,x6,x9,lsr #2",
                    "ldrb w9,[x5,x3]; adr x6,.; add x11,x9,x6,lsl #2",
                    "ldrb w9,[x5,x3]; adr x6,.; add x11,x9,w6,uxtw",
                    "ldrsb w9,[x5,x3]; adr x6,.; add x11,x9,x6",
                    "ldr x9,[x5,x3,lsl #3]; adr x6,.; add x11,x6,w9,sxtw",
                    "ldrsb w9,[x5,x3]; adr x6,.; add x11,x6,x9",
                    "ldrb w9,[x5,x3]; adr x6,.; add x11,x6,x9,lsr #2",
                    "ldrb w9,[x5,x3]; adr x6,.; cbz x0,1f; adr x6,.; 1: add x11,x6,w9,sxtb #2",
                    "ldrh w9,[x5,x3]; adr x6,.; add x11,x6,w9,sxtb #2",
                    "ldrb w9,[x5,x3]; adr x6,.; mov w9,w1; add x11,x6,w9,sxtb #2",
                    "ldrb w9,[x5,x3]; adr x6,.; add x11,x6,w9,sxtb #2; mov w11,w11",
                    "cbz x0,1f; ldrb w9,[x5,x3]; b 2f; 1: ldrb w9,[x5,x3]; 2: adr x6,.; add x11,x6,w9,sxtb #2"})
    RelativeJump(argv[1], argv[2], argv[3], body);
  TransferRoot(argv[1], argv[2], argv[3], "ldr x9,[x2,#8]", {2});
  TransferRoot(argv[1], argv[2], argv[3], "add x4,x2,#24; ldr x9,[x4]", {2});
  TransferRoot(argv[1], argv[2], argv[3], "add x2,x2,#24; ldr x9,[x2]", {});
  TransferRoot(argv[1], argv[2], argv[3], "mov x4,x2; ldr x9,[x4]; mov x2,x1", {4});
  TransferRoot(argv[1], argv[2], argv[3], "ldr x8,[x2]; mov x3,x2; ldr x9,[x8]", {2,3});
  TransferRoot(argv[1], argv[2], argv[3], "ldr x9,[x2]; mov w2,w2", {});
  TransferRoot(argv[1], argv[2], argv[3], "ldr x8,[x2]; ldr x9,[x8]; mov x2,x8", {});
  TransferRoot(argv[1], argv[2], argv[3], "ldr x9,[x2]; ldr x2,[x2]", {});
  TransferRoot(argv[1], argv[2], argv[3], "mov x8,x2; cbz x1,1f; mov x8,x0; 1: ldr x9,[x8]", {});
  TransferRoot(argv[1], argv[2], argv[3], "ldr x9,[x2]; cbz x1,1f; mov x2,x0; 1: nop", {});
  TransferRoot(argv[1], argv[2], argv[3], "ldr x9,[x2]; cbz x1,1f; mov x2,x2; 1: nop", {2});
  TransferRoot(argv[1], argv[2], argv[3], "cbz x0,1f; blr x11; 1: ldr x9,[x2]", {});
  SingleSlot(argv[1], argv[2], argv[3], "mov w3,#37; ldr x9,[x0]; blr x9", 32);
  SingleSlot(argv[1], argv[2], argv[3], "eor w3,w4,w5; ldr x9,[x0]; blr x9", 32);
  SingleSlot(argv[1], argv[2], argv[3], "eor w3,w4,w5; blr x9", 0);
  SingleSlot(argv[1], argv[2], argv[3], "ldr x11,[x2,x8,lsl #3]; mov x3,#47; blr x11", 64, 4);
  SingleSlot(argv[1], argv[2], argv[3], "mov w3,#37; blr x9", 0);
  SingleSlot(argv[1], argv[2], argv[3], "ldr x3,[x0]; blr x3", 0);
  SingleSlot(argv[1], argv[2], argv[3], "mov w3,#37; blr x10; ldr x9,[x0]; blr x9", 0);
  RetryLoads(argv[1], argv[2], argv[3]);
  PointeeAfterCall(argv[1], argv[2], argv[3]);
  for (bool mixed : {false, true}) IndexedPointee(argv[1], argv[2], argv[3], mixed);
  const auto target = Field(16, 64);
  Pointee(argv[1], argv[2], argv[3],
          "cbz x2,1f; add x5,x8,#8; b 2f; 1: add x5,x8,#8; 2: ldr w3,[x5,#4]",
          Json::array({Field(12, 32), target}));
  for (auto setup : {"mov x5,x8", "mov x5,x8; cbz x3,1f; mov x5,x8; 1: nop"})
    Pointee(argv[1], argv[2], argv[3], string(setup) + "\nldur w4,[x5,#-4]\nstur w6,[x8,#-4]",
            Json::array({Field(-4, 32, true, true), target}));
  Pointee(argv[1], argv[2], argv[3], "ldp w4,w5,[x8,#4]; strh w6,[x8,#12]",
          Json::array({Field(4, 32), Field(8, 32), Field(12, 16, false, true), target}));
  // Only the call's actual reaching load owns the field. Same register,
  // same source address and a conflicting merge cannot establish identity.
  for (auto setup : {"ldr w4,[x8]; ldr x8,[x0]", "mov w4,w8; ldr w5,[x4]",
                     "mov x5,x8; cbz x1,1f; ldr x5,[x0]; 1: ldr w4,[x5]",
                     "ldr x4,[x8,x1,lsl #3]", "ldr w4,[x8,#4] ; ldr x8,[x1]"})
    Pointee(argv[1], argv[2], argv[3], setup, Json::array({target}));
  for (auto overlap : {"ldr w4,[x8,#16]", "ldr w4,[x8,#20]"})
    Pointee(argv[1], argv[2], argv[3], overlap, nullptr, 2);
  Pointee(argv[1], argv[2], argv[3], "add x5,x8,#12; ldr w4,[x5,#8]", nullptr, 2);
  // A copy advances independently. Subsequent offsets include the
  // successful update, while the call still uses the original pointer.
  Pointee(argv[1], argv[2], argv[3], "mov x5,x8; ldr w4,[x5,#-4]!; ldr w6,[x5,#32]",
          Json::array({Field(-4, 32), target, Field(28, 32)}));
  Pointee(argv[1], argv[2], argv[3], "mov x5,x8; str w4,[x5],#12; str w6,[x5,#32]",
          Json::array({Field(0, 32, false, true), target, Field(44, 32, false, true)}));
  Pointee(argv[1], argv[2], argv[3], "mov x5,x8; str w4,[x5],#12; str w6,[x5,#8]", nullptr, 3);
  Pointee(argv[1], argv[2], argv[3], "mov x5,x8; ldp w4,w6,[x5,#-8]!",
          Json::array({Field(-8, 32), Field(-4, 32), target}));
  Pointee(argv[1], argv[2], argv[3], "mov x5,x8; stp w4,w6,[x5],#16",
          Json::array({Field(0, 32, false, true), Field(4, 32, false, true), target}));
  Pointee(argv[1], argv[2], argv[3], "mov x5,x8; ldr q4,[x5],#16",
          Json::array({Field(0, 128), target}));
  Pointee(argv[1], argv[2], argv[3], "mov x5,x8; str w4,[x5,#20]!", nullptr, 2);
  Pointee(argv[1], argv[2], argv[3], "ldp x4,x5,[x8,#8]; strh w3,[x8,#10]", nullptr, 4);
  for (bool scaled : {false, true}) IndexedBase(argv[1], argv[2], argv[3], scaled);
  for (bool big : {false, true}) {
    PreparedHistory(argv[1], argv[2], argv[3], big);
    PhysicalTargets(argv[1], argv[2], argv[3], big);
  }
  for (bool big : {false, true}) PairBases(argv[1], argv[2], argv[3], big);
  for (bool big : {false, true}) AdjustedPointer(argv[1], argv[2], argv[3], big);
  for (unsigned part : {0u, 1u}) NestedPair(argv[1], argv[2], argv[3], part);
  for (bool big : {false, true}) UpdatingChain(argv[1], argv[2], argv[3], big);
  for (bool big : {false, true}) ReadingExtensions(argv[1], argv[2], argv[3], big);
  LoadBoundary(argv[1], argv[2], argv[3], "mov x4,#4096; ",
               {{"kind", "constant"}, {"byte_offset", 0}, {"absolute", 4096}});
  LoadBoundary(argv[1], argv[2], argv[3], "ldr x4,[x0]; cbz x3,1f; ldr x4,[x0]; 1: ", nullptr);
  LoadBoundary(argv[1], argv[2], argv[3], "ldr x4,[x0]; mov w4,w4; ", nullptr);
  LoadBoundary(argv[1], argv[2], argv[3], "ldr x4,[x0]; blr x1; mov x4,x0; ",
               {{"kind", "normal_response"}, {"byte_offset", 4}, {"register", 0}});
  LoadBoundary(argv[1], argv[2], argv[3], "adr x4,.+32; mov x3,x4; mov x4,x3; ",
               {{"kind", "pc_relative"}, {"pc_offset", 0}, {"alignment", 1}, {"addend", 32}});
  for (auto setup : {"adr x8, .+32; ", "adr x3, .+32; mov x8,x3; mov x3,x1; ",
                     "adr x3, .+32; mov x8,x3; cbz x2,1f; mov x8,x3; 1: "})
    BaseSource(argv[1], argv[2], argv[3], setup,
               {{"kind", "pc_relative"}, {"pc_offset", 0}, {"alignment", 1}, {"addend", 32}},
               "pc(+0) + 32");
  BaseSource(argv[1], argv[2], argv[3], "blr x1; adrp x8, -4096; ",
             {{"kind", "pc_relative"}, {"pc_offset", 4}, {"alignment", 4096}, {"addend", -4096}},
             "align_down(pc(+4), 4096) -4096");
  BaseSource(argv[1], argv[2], argv[3], "mov x8,#0x4000; ",
             {{"kind", "constant"}, {"byte_offset", 0}, {"absolute", 16384}}, "constant 16384 at +0");
  for (bool big : {false, true}) {
    const auto stack_base = [&](const string& setup, unsigned site, int delta) {
      Json stack{{"kind", "stack_pointer"}, {"byte_offset", site}};
      auto text = "sp at +" + std::to_string(site);
      if (delta) {
        stack["addend"] = delta;
        text += (delta > 0 ? " + " : " ") + std::to_string(delta);
      }
      BaseSource(argv[1], argv[2], argv[3], setup, stack, text, big);
    };
    stack_base("mov x8,sp; ", 0, 0);
    stack_base("sub sp,sp,#64; add x8,sp,#24; add sp,sp,#16; ", 4, 24);
    stack_base("sub x7,sp,#32; mov x8,x7; add x8,x8,#8; ", 0, -24);
    stack_base("mov x7,sp; mov x8,x7; cbz x1,1f; mov x8,x7; 1: ", 0, 0);
    BaseSource(argv[1], argv[2], argv[3], "add x8,sp,#32; sub x8,x8,w3,sxtw #3; mov x3,x0; ",
               {{"kind", "stack_pointer"}, {"byte_offset", 0}, {"addend", 32},
                {"computed_index", ComputedIndex(3, 4, 32, true, 8, true)}},
               "sp at +0 + 32 - i32(reg3) * 8 (index at +4)", big);
    for (auto setup : {"mov w8,wsp; ", "mov x8,sp; mov w8,w8; ",
                       "mov x8,sp; cbz x1,1f; mov x8,sp; 1: "})
      BaseSource(argv[1], argv[2], argv[3], setup, nullptr, {}, big);
    BaseSource(argv[1], argv[2], argv[3], "mov x8,sp; blr x1; ",
               {{"kind","normal_response"},{"byte_offset",4},{"register",8}},
               "reg8 after normal response at +4", big);
    const auto constant = [&](const string& setup, unsigned offset, std::uint64_t value) {
      BaseSource(argv[1], argv[2], argv[3], setup,
                 {{"kind", "constant"}, {"byte_offset", offset}, {"absolute", value}},
                 "constant " + std::to_string(value) + " at +" + std::to_string(offset), big);
    };
    constant("mov w8,#-1; ", 0, UINT32_MAX);
    constant("mov x8,#-8; str w5,[x8],#16; ", 4, 8);
    constant("mov x8,#-1; movk w8,#7,lsl #16; movk x8,#12,lsl #48; ", 8, 0x000c00000007ffffull);
    constant("mov w7,#-1; add w6,w7,#9; lsl x8,x6,#5; ", 8, 256);
    constant("mov w8,#0x1234; movk w8,#0xabcd,lsl #16; and x8,x8,#0xffff0000; ", 8, 0xabcd0000);
    constant("mov x8,#0x1000; cbz x3,1f; mov x7,x8; b 2f; 1: mov x7,x8; 2: rev w8,w7; ", 20, 0x100000);
    for (auto setup : {"movk x8,#7; ", "adr x8,.+16; movk x8,#2; ",
                       "mov x8,#1; add x8,x8,x3; movk x8,#3,lsl #16; ",
                       "mov x8,#1; cbz x3,1f; mov x8,#2; 1: movk x8,#7,lsl #16; ",
                       "mov x8,#1; 1: add w8,w8,#1; cbnz x3,1b; "})
      BaseSource(argv[1], argv[2], argv[3], setup, nullptr, {}, big);
  }
  for (bool big : {false, true}) AdjustedAddress(argv[1], argv[2], argv[3], big);
  BaseSource(argv[1], argv[2], argv[3], "mov x8,#0; sub x8,x8,#4; add x8,x8,#12; ",
             {{"kind", "constant"}, {"byte_offset", 8}, {"absolute", 8}}, "constant 8 at +8");
  LoadBoundary(argv[1], argv[2], argv[3], "adr x4,.+44; sub x4,x4,#12; ",
               {{"kind", "pc_relative"}, {"pc_offset", 0}, {"alignment", 1}, {"addend", 32}});
  for (unsigned count : {2u, 200u, 201u, 400u, 800u}) {
    string body = "adr x8, .+32; ";
    for (unsigned i = 0; i < count; ++i) body += "add x8,x8,#8; ";
    BaseSource(argv[1], argv[2], argv[3], body,
               {{"kind", "pc_relative"}, {"pc_offset", 0}, {"alignment", 1}, {"addend", 32 + count * 8}},
               "pc(+0) + " + std::to_string(32 + count * 8));
    string cursor = "ldr x8,[x0]; ";
    for (unsigned i = 0; i < count; ++i) cursor += "str w3,[x8],#4; ";
    BaseSource(argv[1], argv[2], argv[3], cursor,
               {{"kind", "load"}, {"byte_offset", 0}, {"addend", 4 * count}},
               "load at +0 + " + std::to_string(4 * count));
  }
  for (bool big : {false, true}) ComputedPointer(argv[1], argv[2], argv[3], big);
  for (bool big : {false, true}) SelectedPointer(argv[1], argv[2], argv[3], big);
  for (bool big : {false, true}) SelectionInputs(argv[1], argv[2], argv[3], big);
  PartialSelection(argv[1], argv[2], argv[3]);
  for (bool big : {false, true}) {
    SelectionFlags(argv[1], argv[2], argv[3], "cmp x2,x2; ", 0, true, big);
    SelectionFlags(argv[1], argv[2], argv[3], "nop; cmp x2,x3; b.eq 2f; ", 4, false, big);
    SelectionFlags(argv[1], argv[2], argv[3], "cmp x2,x3; b.ne 2f; ", 0, true, big);
  }
  SelectionFlags(argv[1], argv[2], argv[3], "cmp x2,x3; ", 0, {});
  SelectionFlags(argv[1], argv[2], argv[3], "cmp x2,x2; blr x4; ", {}, {});
  SelectionFlags(argv[1], argv[2], argv[3], "cmp x2,x2; cbz x1,1f; cmp x3,x3; 1: ", {}, true);
  SelectionFlags(argv[1], argv[2], argv[3], "cmp x2,x2; cbz x1,1f; cmp x3,x4; 1: ", {}, {});
  SelectionFlags(argv[1], argv[2], argv[3], "cmp x2,x2; b 1f; 3: cmp x3,x4; 1: cbnz x5,3b; ", {}, {});
  SelectionFlags(argv[1], argv[2], argv[3], "cmp x2,x2; b 1f; 3: cmp x3,x3; 1: cbnz x5,3b; ", {}, true);
  SelectionFlags(argv[1], argv[2], argv[3], "cmp x2,x2; b.eq 2f; ", {}, {});
  SelectionFlags(argv[1], argv[2], argv[3], "cmp x2,x3; b.eq 1f; 1: ", 0, {});
  RetrySelection(argv[1], argv[2], argv[3]);
  BaseSource(argv[1], argv[2], argv[3], "csinc x8,xzr,x2,ne; ",
             {{"kind","selection"},{"byte_offset",0},{"nzcv_mask",0x0f0f},{"true_constant",0},
              {"false_register",2},{"false_action","increment"}}, "selection at +0 (NZCV mask 3855 ? 0 : reg2 + 1)");
  BaseSource(argv[1], argv[2], argv[3], "csinv x8,x1,xzr,eq; ",
             {{"kind","selection"},{"byte_offset",0},{"nzcv_mask",0xf0f0},{"true_register",1},
              {"false_constant",0},{"false_action","invert"}}, "selection at +0 (NZCV mask 61680 ? reg1 : ~0)");
  LoadBoundary(argv[1], argv[2], argv[3], "csneg x4,x1,x5,eq; ",
               {{"kind","selection"},{"byte_offset",0},{"nzcv_mask",0xf0f0},{"true_register",1},
                {"false_register",5},{"false_action","negate"}});
  for (auto setup : {"csel w8,w1,w2,eq; ",
                     "csel x8,x1,x2,eq; cbz x3,1f; csel x8,x1,x2,eq; 1: "})
    BaseSource(argv[1], argv[2], argv[3], setup, nullptr);
  for (bool first : {false, true}) SharedIndex(argv[1], argv[2], argv[3], first);
  BaseSource(argv[1], argv[2], argv[3], "mov x8,#64; add x8,x8,x2,lsl #3; sub x8,x8,#8; ",
             {{"kind", "constant_term"}, {"byte_offset", 8}, {"value", 56},
              {"computed_index", ComputedIndex(2, 4, 64, false, 8)}},
             "constant term 56 at +8 + u64(reg2) * 8 (index at +4)");
  BaseSource(argv[1], argv[2], argv[3], "adr x8,.+32; add x8,x8,x2; ",
             {{"kind", "pc_relative"}, {"pc_offset", 0}, {"alignment", 1}, {"addend", 32},
              {"computed_index", ComputedIndex(2, 4)}}, "pc(+0) + 32 + u64(reg2) * 1 (index at +4)");
  LoadBoundary(argv[1], argv[2], argv[3], "adr x4,.+32; add x4,x4,x2; ",
               {{"kind", "pc_relative"}, {"pc_offset", 0}, {"alignment", 1}, {"addend", 32},
                {"computed_index", ComputedIndex(2, 4)}});
  BaseSource(argv[1], argv[2], argv[3], "add x8,x3,x1; ",
             {{"kind", "entry"}, {"register", 3}, {"computed_index", ComputedIndex(1, 0)}},
             "entry reg3 + u64(reg1) * 1 (index at +0)");
  BaseSource(argv[1], argv[2], argv[3], "ldr x8,[x0]; add x8,x8,x2; ",
             {{"kind", "load"}, {"byte_offset", 0}, {"computed_index", ComputedIndex(2, 4)}},
             "load at +0 + u64(reg2) * 1 (index at +4)");
  for (auto setup : {"adr x8,.+32; add w8,w8,#4; ", "adr x8,.+32; add x8,x8,x2,lsr #3; ",
                     "adr x8,.+32; 1: add x8,x8,#8; cbnz x2,1b; ",
                     "adr x8,.+32; cbz x2,1f; sub x8,x8,#8; 1: add x8,x8,#8; "})
    BaseSource(argv[1], argv[2], argv[3], setup, nullptr);
  for (auto setup : {"adr x8, .+32; blr x1; ", "csel x8,x1,x2,eq; blr x4; "})
    BaseSource(argv[1], argv[2], argv[3], setup,
               {{"kind","normal_response"},{"byte_offset",4},{"register",8}},
               "reg8 after normal response at +4");
  BaseSource(argv[1], argv[2], argv[3], "adr x8,.+32; blr x1; add x8,x8,#8; ",
             {{"kind","normal_response"},{"byte_offset",4},{"register",8},{"addend",8}},
             "reg8 after normal response at +4 + 8");
  for (auto setup : {"adr x8, .+32; cbz x2,1f; adr x8, .+32; 1: ",
                     "adr x3, .+32; mov w8,w3; ",
                     "mov x8,#0x4000; cbz x2,1f; mov x8,#0x4000; 1: "})
    BaseSource(argv[1], argv[2], argv[3], setup, nullptr);
  for (auto setup : {"ldr x8,[x0]; ", "ldr x8,[sp,#16]; ", "ldr x8,[x0],#8; ",
                     "ldr x8,[x0,#16]!; ", "ldr x4,[x0]; mov x8,x4; mov x4,x1; ",
                     "ldr x4,[x0]; mov x8,x4; cbz x2,1f; mov x8,x4; 1: ",
                     "ldr x8,[x0]; 1: subs x2,x2,#1; b.ne 1b; "})
    BaseSource(argv[1], argv[2], argv[3], setup, {{"kind", "load"}, {"byte_offset", 0}}, "load at +0");
  BaseSource(argv[1], argv[2], argv[3], "mov x8,x3; ",
             {{"kind", "entry"}, {"register", 3}}, "entry reg3");
  BaseSource(argv[1], argv[2], argv[3], "sub x4,x3,#64; cbz w1,1f; mov x8,x4; b 2f; "
             "1: mov x8,x4; 2: add x8,x8,#8; ",
             {{"kind", "entry"}, {"register", 3}, {"addend", -56}}, "entry reg3 -56");
  BaseSource(argv[1], argv[2], argv[3], "add x8,x3,#8; sub x8,x8,#8; ",
             {{"kind", "entry"}, {"register", 3}}, "entry reg3");
  BaseSource(argv[1], argv[2], argv[3], "mov x10,x5; add x8,x10,#48; ",
             {{"kind", "entry"}, {"register", 5}, {"addend", 48}}, "entry reg5 + 48");
  BaseSource(argv[1], argv[2], argv[3], "blr x1; add x8,x0,#16; ",
             {{"kind", "normal_response"}, {"byte_offset", 0}, {"register", 0}, {"addend", 16}},
             "reg0 after normal response at +0 + 16");
  for (auto setup : {"mov x4,x3; cbz x1,1f; mov x4,x2; 1: add x8,x4,#8; ",
                     "mov w4,w3; add x8,x4,#8; ", "add x8,x3,x1; add x8,x8,x2; ",
                     "mov x4,x3; 1: add x4,x4,#8; cbnz x1,1b; mov x8,x4; "})
    BaseSource(argv[1], argv[2], argv[3], setup, nullptr);
  BaseSource(argv[1], argv[2], argv[3], "blr x1; mov x8,x0; ",
             {{"kind", "normal_response"}, {"byte_offset", 0}, {"register", 0}},
             "reg0 after normal response at +0");
  // The old x19 load cannot establish the base after an opaque call.
  // Observe the register in the new state even if a copy outlives it.
  for (auto setup : {"ldr x19,[x0]; blr x1; mov x8,x19; ",
                     "ldr x19,[x0]; blr x1; ldr x2,[x19]; mov x8,x19; mov x19,x0; ",
                     "ldr x19,[x0]; blr x1; ldr x2,[x19]; mov x8,x19; cbz x2,1f; mov x8,x19; 1: "})
    BaseSource(argv[1], argv[2], argv[3], setup,
               {{"kind", "normal_response"}, {"byte_offset", 4}, {"register", 19}},
               "reg19 after normal response at +4");
  BaseSource(argv[1], argv[2], argv[3],
             "ldr x20,[x0]; blr x1; ldr x2,[x20]; blr x3; ldr x4,[x20]; mov x8,x20; ",
             {{"kind", "normal_response"}, {"byte_offset", 12}, {"register", 20}},
             "reg20 after normal response at +12");
  for (auto setup : {
           "blr x1; ldr x2,[x19]; ldr x3,[x20]; mov x8,x19; cbz x2,1f; mov x8,x20; 1: ",
           "blr x1; ldr x2,[x19]; cbz x2,1f; blr x3; 1: mov x8,x19; ",
           "blr x1; ldr x2,[x19]; mov w8,w19; "})
    BaseSource(argv[1], argv[2], argv[3], setup, nullptr);
  for (auto setup : {"ldp x4,x5,[x0]; mov x8,x4; cbz x1,1f; mov x8,x5; 1: ",
                     "ldr x4,[x0]; mov w8,w4; ", "ldr x8,[x0]; cbz x2,1f; ldr x8,[x0]; 1: ",
                     "ldr x19,[x0]; blr x1; mov w8,w19; ", "ldr x8,[x0]; add w8,w8,#8; ",
                     "ldr x8,[x0]; add x8,x8,x2; sub x8,x8,x3; ", "ldr x8,[x0]; 1: add x8,x8,#8; cbnz x1,1b; ",
                     "ldp x4,x5,[x0]; mov x8,x4; cbz x1,1f; mov x8,x5; 1: add x8,x8,#8; "})
    BaseSource(argv[1], argv[2], argv[3], setup, nullptr);
  BaseSource(argv[1], argv[2], argv[3], "ldr x8,[x0]; add x8,x8,#8; ",
             {{"kind", "load"}, {"byte_offset", 0}, {"addend", 8}}, "load at +0 + 8");
  for (auto body : {"blr x1; ldr x19,[x3]; blr x19; ret",
                    "blr x1; ldr x19,[x3,w2,uxtw]; blr x19; ret",
                    "svc #0; ldr x19,[x3]; blr x19; ret",
                    "blr x1; ldr x8,[x3]; mov x19,x8; blr x19; ret",
                    "blr x1; ldr x19,[x3]; cbz x2,1f; mov x0,x1; 1: blr x19; ret",
                    "blr x1; ldr x19,[x3]; 1: subs x2,x2,#1; b.ne 1b; blr x19; ret",
                    "blr x1; 1: ldr x19,[x3]; blr x19; cbnz x2,1b; ret"})
    Resumption(argv[1], argv[2], argv[3], body, 4);
  Resumption(argv[1], argv[2], argv[3],
             "cbz x2,1f; blr x1; 1: blr x4; ldr x19,[x3]; b 2f; 2: blr x19; ret", 12);
  for (auto body : {"ldr x19,[x3]; blr x1; blr x19; ret",
                    "ldr x19,[x3,w2,uxtw]; blr x1; blr x19; ret",
                    "ldr x19,[x3]; svc #0; blr x19; ret",
                    "blr x1; ldr x19,[x3]; blr x2; blr x19; ret",
                    "ldr x19,[x3]; 1: cbz x2,2f; blr x1; b 1b; 2: blr x19; ret",
                    "ldr x19,[x3]; cbz x2,1f; blr x1; 1: blr x19; ret",
                    "ldr x19,[x3]; 1: blr x19; cbnz x2,1b; ret",
                    "ldr x19,[x3]; b 1f; 1: blr x1; mov x20,x19; b 2f; 2: mov x19,x20; blr x19; ret",
                    "blr x1; cbz x2,1f; ldr x19,[x3]; b 2f; 1: ldr x19,[x3]; 2: blr x19; ret",
                    "blr x1; ldr x19,[x3]; mov w19,w19; blr x19; ret"})
    Resumption(argv[1], argv[2], argv[3], body, std::nullopt);
  for (unsigned count : {2u, 200u, 201u, 400u, 800u}) {
    SharedLoadChain(argv[1], argv[2], argv[3], count);
    ComputedLoadChain(argv[1], argv[2], argv[3], count);
    PointerChain(argv[1], argv[2], argv[3], false, count);
    string guards;
    for (unsigned i = 1; i <= count; ++i)
      guards += "cmp w3,#" + std::to_string(i) + "; b.ls 2f\n";
    GuardedIndex(argv[1], argv[2], argv[3], guards + "ret", count);
    GuardedIndex(argv[1], argv[2], argv[3], guards + "b 2f", std::nullopt);
    string chain = "cmp w3,#10; b.hi 3f\n";
    for (unsigned i = 0; i < count; ++i) chain += "cbz x0,3f\n";
    GuardedIndex(argv[1], argv[2], argv[3], chain, 10);
    string delayed = "cmp w3,#12\n";
    for (unsigned i = 0; i < count; ++i) delayed += "cbnz x0,3f\n";
    GuardedIndex(argv[1], argv[2], argv[3], delayed + "b.hi 3f", 12);
    GuardedIndex(argv[1], argv[2], argv[3], "mov w3,w1; " + chain + "cmp w1,#6; b.hi 3f", 6);
    string copies = "cmp w3,#9; b.hi 3f\n";
    for (unsigned i = 0; i < count; ++i) copies += "mov w3,w3\n";
    GuardedIndex(argv[1], argv[2], argv[3], copies, 9);
    LoadChain(argv[1], argv[2], argv[3], count);
    AdjustedChain(argv[1], argv[2], argv[3], count);
    SelectionChain(argv[1], argv[2], argv[3], count);
    ManyPaths(argv[1], argv[2], argv[3], count);
    RepeatedResponses(argv[1], argv[2], argv[3], count);
    SharedConditionalBase(argv[1], argv[2], argv[3], count);
    RepeatedBases(argv[1], argv[2], argv[3], count);
    RepeatedRoots(argv[1], argv[2], argv[3], count);
    RetainedChain(argv[1], argv[2], argv[3], count);
  }
  for (auto setup : {"ldr x9,[x0,#16]", "ldr x8,[x0,#16]; mov x9,x8"})
    Verify(argv[1], argv[2], argv[3], setup, 4, 0, 16);
  Verify(argv[1], argv[2], argv[3], "ldr x9,[x9]; mov x0,x1", 4, 9);
  Verify(argv[1], argv[2], argv[3], "ldr x3,[x3]; mov x9,x3", 4, 3);
  Verify(argv[1], argv[2], argv[3], "ldur x9,[x3,#-8]; mov x3,x0", 4, 3, -8);
  Verify(argv[1], argv[2], argv[3], "ldr x9,[x0,x1,lsl #3]; str x2,[x0]", 4, 0, 0,
         {{"register", 1}, {"width", 64}, {"signed", false}, {"scale", 8}});
  Verify(argv[1], argv[2], argv[3], "ldr x9,[x4,w2,sxtw #3]; mov w2,w0", 4, 4, 0,
         {{"register", 2}, {"width", 32}, {"signed", true}, {"scale", 8}});
  Verify(argv[1], argv[2], argv[3], "ldr x8,[x4,w2,sxtw]; mov x9,x8; mov w2,w0", 4, 4, 0,
         {{"register", 2}, {"width", 32}, {"signed", true}, {"scale", 1}});
  Verify(argv[1], argv[2], argv[3], "ldr x9,[x0,x1]; mov x0,x2", 4, 0, 0,
         {{"register", 1}, {"width", 64}, {"signed", false}, {"scale", 1}});
  Verify(argv[1], argv[2], argv[3], "mov x8,#4096; ldr x9,[x8,w2,uxtw]", 8, 8, 0,
         {{"register", 2}, {"width", 32}, {"signed", false}, {"scale", 1}});
  Verify(argv[1], argv[2], argv[3], "ldr x8,[x4,w2,sxtw]; mov w9,w8", std::nullopt);
  for (auto setup : {"ldr x8,[x0]; mov w9,w8", "cbz x1,1f; ldr x9,[x0]; b 2f; 1: ldr x9,[x0]; 2: nop",
                     "ldr x9,[x0]; mov x9,x1", "ldr x19,[x0]; blr x1; mov x9,x19"})
    Verify(argv[1], argv[2], argv[3], setup, std::nullopt);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

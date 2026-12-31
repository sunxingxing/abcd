// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <initializer_list>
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
    {"field_base_direct", "add x0,x3,#8\nmov x1,x0\nb direct_field_pair"},
    {"direct_field_pair", "ldr w8,[x0]\nldr w0,[x1,#4]\nadd w0,w8,w0\nret"},
    {"field_base_shared", "add x0,x3,#8\nmov x1,x0\nb same_field_pair"},
    {"field_base_conflict", "add x0,x3,#8\nmov x1,x0\nb different_field_pair"},
    {"same_field_pair", "ldr w8,[x0,#4]\nldr w0,[x1,#4]\nadd w0,w8,w0\nret"},
    {"different_field_pair", "ldr w8,[x0,#4]\nldr w0,[x1,#12]\nadd w0,w8,w0\nret"},
    // Discover the two callees from the outermost caller before exporting them.
    {"outer", "add x0,x0,#16\nb middle"},
    {"middle", "add x0,x0,#8\nb inner"},
    {"inner", "ldr w1,[x0]\nldr x0,[x0,#8]\nret"},
    {"type_parent", "ldr x8,[x0]\nldr w9,[x0,#8]\nldr w10,[x0,#12]\nldr x12,[x0,#24]\n"
                    "add x0,x0,#8\nb type_middle"},
    {"type_middle", "mov x3,x0\nb type_child"},
    {"type_child", "ldr w8,[x3]\nldr x0,[x3,#8]\nret"},
    // Both views end at byte 32. The inner argument is passed first.
    {"type_nested", "ldr x8,[x0]\nadd x1,x0,#8\nadd x0,x0,#16\nb pair_reader"},
    // Reverse the argument order relative to the view order. Neither
    // forwarding function performs a local access through the guest base.
    {"forward_nested", "add x0,x3,#16\nadd x1,x3,#8\nb pair_reader"},
    // A 32-byte stride needs a separate zero extension and shifted add.
    {"indexed_nested", "mov w8,w2\nadd x8,x3,x8,lsl #5\nadd x1,x8,#8\nadd x0,x8,#16\nb pair_reader"},
    {"reloaded_nested", "sub sp,sp,#16\nstr x3,[sp,#8]\nldr x8,[sp,#8]\n"
                        "add x0,x8,#16\nadd x1,x8,#8\nadd sp,sp,#16\nb pair_reader"},
    {"repeated_view", "ldr x9,[x3]\nsub sp,sp,#16\nstr x3,[sp,#8]\nldr x8,[sp,#8]\n"
                      "add x0,x8,#8\nadd x1,x8,#8\nadd sp,sp,#16\nb twin_reader"},
    // The record can supply the first argument. The second has the
    // identical window but must consume a separately loaded value.
    {"mixed_origin", "ldr x9,[x3]\nsub sp,sp,#16\nstr x3,[sp,#8]\nadd x0,x3,#8\n"
                     "ldr x8,[sp,#8]\nadd x1,x8,#8\nadd sp,sp,#16\nb twin_reader"},
    {"twin_reader", "ldr x2,[x1]\nldr x3,[x1,#8]\nldr x4,[x0]\nldr x5,[x0,#8]\n"
                    "add x0,x4,x5\nret"},
    {"pair_reader", "ldr x2,[x1]\nldr x3,[x1,#16]\nldr x4,[x0]\nldr x5,[x0,#8]\n"
                    "add x0,x4,x5\nret"},
    {"offset_argument", "add x3,x0,#8\nb single_read"},
    {"negative_argument", "sub x3,x1,#8\nb single_read"},
    {"single_read", "ldr w0,[x3,#12]\nret"},
    {"write_tail", "b single_write"},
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
    // Argument zero violates the stride constraint. Argument one still
    // indexes the original argument list, not the surviving step list.
    {"selective", "cbz x4,1f\nadd x0,x1,x2,lsl #3\nb inner\n1: add x3,x5,#8\nb single_read"},
    {"relay_combined", "add x0,x0,#16\nb combined_read"},
    {"combined_read", "ldr w8,[x0]\nldr w9,[x0]\nadd x3,x0,#4\nb single_read"},
    {"combined_update", "ldrh w8,[x2,#6]\nb single_write"},
    {"mixed_overlap", "ldr x8,[x0,#8]\nmov x3,x0\nb single_read"},
    {"relay_reads", "add x1,x5,#16\nb separate_reads"},
    // The later call reads the earlier field. Member sorting must not
    // reorder the argument list or its references to the two callees.
    {"separate_reads", "stp x19,x30,[sp,#-16]!\nmov x19,x1\nadd x3,x19,#16\nbl single_read\n"
                       "add x3,x19,#8\nbl wide_read\nldp x19,x30,[sp],#16\nret"},
    {"overlap_reads", "stp x19,x30,[sp,#-16]!\nmov x19,x1\nadd x3,x19,#8\nbl single_read\n"
                      "add x3,x19,#16\nbl wide_read\nldp x19,x30,[sp],#16\nret"},
    // The origin moves with the argument, independent of the stride.
    {"outer_elements", "mov x6,x5\nb relay_elements"},
    {"relay_elements", "mov x1,x6\nb independent_reads"},
    {"shifted_elements", "add x6,x5,#8\nb relay_elements"},
    {"backward_header", "ldr w8,[x5]\nadd x6,x5,#8\nb relay_elements"},
    {"header_outer", "ldr x8,[x5]\nadd x6,x5,#8\nb header_inner"},
    {"header_inner", "ldr w8,[x6,#4]\nadd x1,x6,#8\nb forward_reads"},
    {"forward_reads", "stp x19,x20,[sp,#-32]!\nstr x30,[sp,#16]\nmov x19,x1\nmov w20,w4\n"
                      "add x3,x19,w2,uxtw #4\nbl single_read\nadd x3,x19,w20,uxtw #4\n"
                      "bl wide_read\nldr x30,[sp,#16]\nldp x19,x20,[sp],#32\nret"},
    {"independent_reads", "stp x19,x20,[sp,#-32]!\nstr x30,[sp,#16]\nmov x19,x1\nmov w20,w4\n"
                          "add x3,x19,w2,uxtw #4\nbl single_read\nsub x3,x19,w20,sxtw #4\n"
                          "bl wide_read\nldr x30,[sp,#16]\nldp x19,x20,[sp],#32\nret"},
    {"wide_read", "ldr x0,[x3]\nret"},
    {"indexed_relay", "add x1,x5,#16\nb indexed_children"},
    {"indexed_common", "cbz x0,1f\nb indexed_siblings\n1: b indexed_children"},
    {"indexed_private", "cbz x0,1f\nb indexed_children\n1: add x8,x1,x6,lsl #5\nadd x0,x8,#24\nb last_pair"},
    {"indexed_shared", "cbz x0,1f\nb indexed_children\n1: add x8,x1,x6,lsl #5\nadd x0,x8,#8\nb inner"},
    {"indexed_siblings", "stp x19,x20,[sp,#-32]!\nstr x30,[sp,#16]\nmov x19,x1\nmov x20,x4\n"
                         "add x8,x19,x2,lsl #5\nadd x0,x8,#24\nbl last_pair\n"
                         "sub x8,x19,x20,lsl #5\nadd x0,x8,#8\nbl inner\n"
                         "ldr x30,[sp,#16]\nldp x19,x20,[sp],#32\nret"},
    {"last_pair", "ldr w8,[x0]\nldr w0,[x0,#4]\nret"},
    {"indexed_children", "stp x19,x20,[sp,#-32]!\nstr x30,[sp,#16]\nmov x19,x1\nmov x20,x4\n"
                         "add x8,x19,x2,lsl #5\nadd x0,x8,#8\nbl inner\n"
                         "sub x8,x19,x20,lsl #5\nadd x0,x8,#8\nbl inner\n"
                         "ldr x30,[sp,#16]\nldp x19,x20,[sp],#32\nret"},
    {"arithmetic", "add x0,x0,x1\nret"},
    {"field_transfers", "ldrsh w8,[x3,#8]\nadd w8,w8,#1\nstrh w8,[x3,#8]\n"
                        "ldrb w9,[x3]\neor w0,w9,w1\nstrb w0,[x3]\nret"},
    {"field_cancel", "ldrsw x8,[x3]\neor x8,x8,x8\nstr w8,[x3]\nldr w0,[x3,#8]\nret"},
    {"one_interval", "ldrh w8,[x3,#6]\nldrsh x9,[x3,#6]\nadd x0,x9,#1\nstrh w0,[x3,#6]\nret"},
    {"paired_load", "ldp x1,x2,[x0,#8]\nadd x0,x1,x2\nret"},
    {"separate_loads", "ldr x1,[x0,#8]\nldr x2,[x0,#16]\nadd x0,x1,x2\nret"},
    {"paired_tail", "add x0,x3,#16\nb paired_load"},
    {"paired_store", "stp w1,w2,[x0,#4]\nret"},
    {"paired_signed", "ldpsw x1,x2,[x0,#4]\nadd x0,x1,x2\nret"},
    {"signed_elements", "ldrsw x1,[x0,#4]\nldrsw x2,[x0,#8]\nadd x0,x1,x2\nret"},
    {"signed_overlap", "ldpsw x1,x2,[x0,#4]\nldrh w0,[x0,#10]\nret"},
    {"signed_mixed", "ldrsw x4,[x0,#8]\nldpsw x1,x2,[x0,#4]\nldrh w0,[x0,#12]\nret"},
    {"paired_overlap", "ldp x1,x2,[x0]\nldr w0,[x0,#4]\nret"},
    {"paired_merge", "ldp x1,x2,[x0]\nstr x1,[x0,#8]\nret"},
    {"pair_update", "ldp x8,x9,[x3]\nadd x8,x8,#1\nsub x9,x9,#1\nstp x8,x9,[x3]\nret"},
    {"pair_right", "ldp w8,w9,[x3]\neor w0,w9,w1\nstr w0,[x3,#4]\nret"},
    {"pair_left", "ldr x8,[x3]\nadd x8,x8,#1\nstp x8,x1,[x3],#16\nret"},
    {"pair_split", "ldr x8,[x3]\nldr x9,[x3,#8]\nadd x8,x8,#1\nadd x9,x9,#2\nstp x8,x9,[x3]\nret"},
    {"pair_swap", "ldp x8,x9,[x3]\nadd x8,x8,#1\nsub x9,x9,#1\nstp x9,x8,[x3]\nret"},
    {"pair_kill", "ldr x9,[x3]\nldp x8,x9,[x3,#8]\nadd x9,x9,#1\nstr x9,[x3]\nret"},
    {"pair_cancel", "ldp x8,x9,[x3]\neor x8,x8,x8\nstp x8,x9,[x3]\nret"},
    {"paired_stream", "ldnp x1,x2,[x0]\nret"},
    {"paired_post", "ldp x1,x2,[x0],#16\nret"},
    {"paired_pre_negative", "ldp x1,x2,[x0,#-8]!\nret"},
    {"paired_index", "add x8,x0,x1,lsl #4\nldp x2,x3,[x8]\nret"},
    {"paired_cross", "add x8,x0,x1,lsl #4\nldp x2,x3,[x8,#8]\nret"},
    {"signed_half", "ldrsh x0,[x3,#6]\nret"},
    {"unsigned_half", "ldrh w0,[x3,#6]\nret"},
    {"signed_child", "add x3,x1,#8\nb signed_half"},
    {"half_elements", "cbz x5,1f\nadd x3,x1,w2,uxtw #4\nb unsigned_half\n"
                      "1: add x3,x1,w4,sxtw #4\nb signed_half"},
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

Json Member(std::int64_t displacement, unsigned bits, bool read, bool write,
            std::initializer_list<const char*> uses = {}) {
  Json member = {{"displacement", displacement}, {"bits", bits}, {"read", read}, {"write", write}};
  for (const auto* use : uses) member["uses"][use] = true;
  return member;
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
  std::map<string, std::size_t> targets;
  for (auto& row : entries) {
    const auto name = row.at("symbol").get<string>();
    Require(row.at("id") == "function_" + std::to_string(targets.size()), row.dump());
    targets.emplace(name, targets.size());
    Require(row.contains("source") && rows.emplace(name, std::move(row)).second, name);
  }

  auto step = [&](const char* caller, std::size_t index, const char* callee,
                  unsigned offset, unsigned argument) {
    const auto& row = rows.at(caller);
    const auto& address = row.at("address_arguments").at(index);
    const auto expected = Json::array({{{"argument_index", index}, {"target", targets.at(callee)}}});
    Require(row.at("address_steps") == expected && address.at("offset") == offset &&
                address.at("argument_register") == argument, row.dump());
  };
  step("outer", 0, "middle", 4, 0);
  step("paired_tail", 0, "paired_load", 4, 0);
  step("middle", 0, "inner", 4, 0);
  step("offset_argument", 0, "single_read", 4, 3);
  step("negative_argument", 0, "single_read", 4, 3);
  step("write_tail", 0, "single_write", 0, 2);
  step("relay_combined", 0, "combined_read", 4, 0);
  step("combined_read", 0, "single_read", 12, 3);
  step("combined_update", 0, "single_write", 4, 2);
  step("relay_reads", 0, "separate_reads", 4, 1);
  step("scaled", 0, "inner", 4, 0);
  step("selective", 1, "single_read", 16, 3);
  auto view = [&](unsigned index, const char* callee, std::int64_t displacement, unsigned first,
                  unsigned count, unsigned observed, bool elements = false,
                  std::int64_t first_displacement = 0) -> Json {
    return {{"argument_index", index}, {"target", targets.at(callee)}, {"displacement", displacement},
            {"first_member", first}, {"member_count", count}, {"observed_members", observed},
            {"elements", elements}, {"first_displacement", first_displacement}};
  };
  auto views = [&](const char* name, std::initializer_list<Json> items) {
    auto expected = Json::array();
    for (const auto& item : items) expected.push_back(item);
    const auto& row = rows.at(name);
    Require(row.value("argument_layouts", Json::array()) == expected,
            string(name) + " expected " + expected.dump() + " got " + row.dump());
  };
  views("outer", {view(0, "middle", 8, 0, 2, 2)});
  views("middle", {view(0, "inner", 0, 0, 2, 2)});
  views("negative_argument", {view(0, "single_read", 0, 0, 1, 1, false, 12)});
  views("selective", {view(1, "single_read", 0, 0, 1, 1, false, 12)});
  views("type_parent", {view(0, "type_middle", 0, 1, 3, 2)});
  const auto nested = Json::array({{{"base", 0}, {"displacement", 8}, {"first_member", 1},
                                    {"member_count", 3}, {"rendered", true}}});
  Require(rows.at("type_parent").at("subobjects") == nested, rows.at("type_parent").dump());
  const auto pair = Json::array({
      {{"base", 0}, {"displacement", 8}, {"first_member", 1}, {"member_count", 3}, {"rendered", true}},
      {{"base", 0}, {"displacement", 16}, {"first_member", 2}, {"member_count", 2}, {"parent", 0},
       {"rendered", true}}});
  Require(rows.at("type_nested").at("subobjects") == pair, rows.at("type_nested").dump());
  const auto forwarded = Json::array({
      {{"base", 3}, {"displacement", 8}, {"first_member", 0}, {"member_count", 3}, {"rendered", false}},
      {{"base", 3}, {"displacement", 16}, {"first_member", 1}, {"member_count", 2}, {"parent", 0},
       {"rendered", false}}});
  auto instance = [](unsigned offset, unsigned index, bool reloaded) -> Json {
    return {{"offset", offset}, {"view", index}, {"reloaded", reloaded}};
  };
  const std::map<string, Json> instances{
      {"forward_nested", Json::array({instance(0, 1, false), instance(4, 0, false)})},
      {"indexed_nested", Json::array({instance(8, 0, false), instance(12, 1, false)})},
      {"reloaded_nested", Json::array({instance(12, 1, true), instance(16, 0, true)})},
      {"repeated_view", Json::array({instance(16, 0, true), instance(20, 0, true)})},
      {"mixed_origin", Json::array({instance(20, 0, true)})},
  };
  for (const auto& [name, row] : rows) {
    if (name == "negative_argument") {
      const auto text = cli_fixture::Read(std::filesystem::path("out") / row.at("source").get<string>());
      Require(text.find("FieldBase<-8, 12, 32>") != string::npos, text);
    }
    if (name == "field_base_shared" || name == "field_base_conflict" || name == "field_base_direct") {
      const auto text = cli_fixture::Read(std::filesystem::path("out") / row.at("source").get<string>());
      Require(row.at("argument_layouts").size() == 2, row.dump());
      if (name == "field_base_shared")
        Require(text.find("FieldBase<8, 4, 32>") != string::npos &&
                    text.find("FieldBase<") == text.rfind("FieldBase<"), text);
      else Require(text.find("FieldBase<") == string::npos, text);
      continue;
    }
    if (name == "indexed_private" || name == "indexed_shared") {
      const bool shared = name == "indexed_shared";
      const auto& layout = row.at("element_layouts").at(0);
      Require(layout.at("members").size() == (shared ? 2u : 4u) &&
                  row.at("subobjects").at(0).at("displacement") == (shared ? 8 : 24) &&
                  row.at("subobject_instances") == Json::array({instance(12, 0, false)}) &&
                  !row.contains("address_steps"), row.dump());
      if (shared)
        Require(layout.at("subobjects") == Json::array({
                    {{"displacement", 8}, {"first_member", 0}, {"member_count", 2}}}), row.dump());
      else Require(!layout.contains("subobjects"), row.dump());
      continue;
    }
    if (name == "indexed_common" || name == "indexed_siblings") {
      const bool local = name == "indexed_siblings";
      const auto& layout = row.at("element_layouts").at(0);
      auto shared = Json::array({{{"displacement", 8}, {"first_member", 0}, {"member_count", 2}}});
      if (local) shared.push_back({{"displacement", 24}, {"first_member", 2}, {"member_count", 2}});
      Require(layout.at("subobjects") == shared && layout.at("stride_bytes") == 32 &&
                  layout.at("members") == Json::array({Member(8, 32, true, false), Member(16, 64, true, false),
                                                       Member(24, 32, true, false), Member(28, 32, true, false)}) &&
                  !row.contains("address_steps") && !row.contains("parameter_layouts"), row.dump());
      if (local)
        Require(row.at("subobjects").size() == 2 &&
                    row.at("subobject_instances") == Json::array({instance(20, 1, false), instance(32, 0, false)}),
                row.dump());
      else
        Require(!row.contains("subobjects") && !row.contains("subobject_instances"), row.dump());
      continue;
    }
    if (name == "indexed_children" || name == "indexed_relay") {
      const auto& layout = row.at("element_layouts").at(0);
      Require(layout.at("subobjects") == Json::array({
                  {{"displacement", 8}, {"first_member", 0}, {"member_count", 2}}}), row.dump());
      if (name == "indexed_relay")
        Require(layout.at("base_register") == 5 && layout.at("displacement") == 16 &&
                    !row.contains("subobjects") && !row.contains("subobject_instances") &&
                    !row.contains("address_steps"), row.dump());
    }
    if (name == "indexed_children") {
      const Json child{{"base", 1}, {"displacement", 8}, {"first_member", 0},
                       {"member_count", 2}, {"rendered", false}, {"element_relative", true}};
      Require(row.at("subobjects") == Json::array({child}) &&
                  row.at("element_layouts").at(0).at("stride_bytes") == 32 &&
                  !row.contains("parameter_layouts") && !row.contains("address_steps") &&
                  row.at("subobject_instances") == Json::array({
                      {{"offset", 20}, {"view", 0}, {"reloaded", false}},
                      {{"offset", 32}, {"view", 0}, {"reloaded", false}}}), row.dump());
      continue;
    }
    if (name == "outer" || name == "middle" || name == "relay_combined" || name == "relay_reads" ||
        name == "paired_tail") {
      // The outer argument is +16 even though the first load is at +24.
      const unsigned hop = name == "middle" ? 8 : 16;
      const unsigned base = name == "relay_reads" ? 5 : name == "paired_tail" ? 3 : 0;
      const auto window = Json::array({{{"base", base}, {"displacement", hop},
                                        {"first_member", 0}, {"member_count", 2}, {"rendered", false}}});
      Require(row.at("subobjects") == window &&
                  row.at("subobject_instances") == Json::array({instance(0, 0, false)}), row.dump());
      const auto text = cli_fixture::Read(std::filesystem::path("out") / row.at("source").get<string>());
      Require(text.find("GuestSubobject<" + std::to_string(hop) + "> child1{address" +
                        std::to_string(base) + "};") != string::npos &&
                  text.find(base == 5 ? "s.x1 = child1.address;" : "s.x0 = child1.address;") != string::npos, text);
      continue;
    }
    const auto expected = instances.find(name);
    if (expected == instances.end()) {
      Require(!row.contains("subobject_instances"), row.dump());
      continue;
    }
    Require(row.at("subobject_instances") == expected->second &&
                row.at("address_steps").size() == 2, row.dump());
    auto text = cli_fixture::Read(std::filesystem::path("out") / row.at("source").get<string>());
    std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
    const auto header = text.find("#include\"abcd/native/guest_subobject.h\"");
    Require(header != string::npos, text);
    if (name == "repeated_view" || name == "mixed_origin") {
      const auto twin = Json::array({{{"base", 3}, {"displacement", 8}, {"first_member", 1},
                                      {"member_count", 2}, {"rendered", name == "mixed_origin"}}});
      Require(row.at("subobjects") == twin && row.at("address_fields").size() == 1 &&
                  text.find("#include\"abcd/native/guest_field.h\"") < header, row.dump());
      views(name.c_str(), {view(0, "twin_reader", 0, 1, 2, 2), view(1, "twin_reader", 0, 1, 2, 2)});
      if (name == "mixed_origin") {
        const auto direct = text.find("member_8_address4=record3.child_8.address;");
        const auto load = text.find("stack_8_value5=s.load_le<64>(");
        const auto child = text.find("constabcd::native::GuestSubobject<8>child6{stack_8_value5};");
        const auto call = text.find("(s,member_8_address4,child6.address)");
        Require(header < direct && direct < load && load < child && child < call &&
                    call != string::npos, text);
        continue;
      }
    } else {
      Require(row.at("subobjects") == forwarded && !row.contains("address_fields"), row.dump());
      views(name.c_str(), {view(0, "pair_reader", 0, 1, 2, 2), view(1, "pair_reader", 0, 0, 3, 2)});
    }
    const bool indexed = name == "indexed_nested";
    if (indexed)
      Require(text.find("#include\"abcd/native/address_array.h\"") < header &&
                  text.find("AddressArray<32>array3{address3};") < text.find("element2_address=array3[") &&
                  text.find("element2_address=array3[") != string::npos &&
                  text.find("InputElement") == string::npos, text);
    const string base = indexed ? "element2_address" : name == "reloaded_nested" ? "stack_8_value3" :
                        name == "repeated_view" ? "stack_8_value4" : "address3";
    auto previous = header;
    if (indexed || name == "reloaded_nested" || name == "repeated_view") {
      previous = text.find(base + (indexed ? "=array3[" : "=s.load_le<64>("));
      Require(header < previous && previous != string::npos, text);
    }
    unsigned reg = indexed ? 1 : 0;
    string operands[2];
    for (const auto& item : expected->second) {
      const auto id = item.at("offset").get<unsigned>() / 4 + 1;
      const string child = "child" + std::to_string(id);
      const string path = item.at("view") == 1 ? "8,8" : "8";
      const string declaration = "constabcd::native::GuestSubobject<" + path + ">" +
                                 child + "{" + base + "};";
      const auto site = text.find(declaration);
      operands[reg] = child + ".address";
      const auto write = text.find("s.x" + std::to_string(reg) + "=" + operands[reg] + ";");
      Require(previous < site && site < write && write != string::npos, text);
      previous = write;
      reg = 1 - reg;
    }
    const auto target = targets.at(name == "repeated_view" ? "twin_reader" : "pair_reader");
    const auto call = "effect_" + std::to_string(target) + "(s," + operands[0] + "," + operands[1] + ")";
    Require(text.find(call, previous) != string::npos, text);
  }
  for (const auto* name : {"type_middle", "shifted_elements",
                           "independent_reads", "negative_argument", "mixed_overlap"})
    Require(!rows.at(name).contains("subobjects"), rows.at(name).dump());
  views("type_middle", {view(0, "type_child", 0, 0, 2, 2)});
  views("shifted_elements", {view(0, "relay_elements", 0, 0, 2, 2, true)});
  views("independent_reads", {view(0, "single_read", 0, 1, 1, 1, false, 12),
                              view(1, "wide_read", 0, 0, 1, 1)});
  for (const auto* name : {"type_child", "mixed_overlap", "overlap_reads", "crosses_element",
                           "two_indices", "unknown_base"})
    Require(!rows.at(name).contains("argument_layouts"), rows.at(name).dump());
  for (const auto* name : {"inner", "single_read", "single_write", "two_bases", "arithmetic",
                           "unknown_base", "conflict", "two_indices", "crosses_element",
                           "mixed_overlap"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("address_steps"), row.dump());
  }

  auto check = [&](const char* name, const Json& expected) {
    const auto& row = rows.at(name);
    Require(row.contains("parameter_layouts") && row.at("parameter_layouts") == expected, row.dump());
  };
  const auto pair_reads = Json::array({Member(8, 64, true, false), Member(16, 64, true, false)});
  check("paired_load", Json::array({Layout(0, 0, false, pair_reads)}));
  check("separate_loads", Json::array({Layout(0, 0, false, pair_reads)}));
  check("paired_tail", Json::array({Layout(3, 16, true, pair_reads)}));
  Require(rows.at("paired_load").at("address_fields") == rows.at("separate_loads").at("address_fields"),
          rows.at("paired_load").dump());
  check("paired_store", Json::array({Layout(0, 0, false, Json::array({
      Member(4, 32, false, true), Member(8, 32, false, true)}))}));
  check("paired_signed", Json::array({Layout(0, 0, false, Json::array({
      Member(4, 32, true, false, {"sign_to_64"}), Member(8, 32, true, false, {"sign_to_64"})}))}));
  const Json word_site{{"offset", 0}, {"bits", 32}, {"result_bits", 64}, {"sign", true}};
  auto pair_site = word_site;
  pair_site["elements"] = 2;
  const auto& signed_pair = rows.at("paired_signed");
  Require(signed_pair.contains("field_extensions") &&
          signed_pair.at("field_extensions") == Json::array({pair_site}), signed_pair.dump());
  auto second_site = word_site;
  second_site["offset"] = 4;
  const auto& separate_sites = rows.at("signed_elements");
  Require(separate_sites.at("field_extensions") == Json::array({word_site, second_site}) &&
          separate_sites.at("parameter_layouts") == signed_pair.at("parameter_layouts") &&
          separate_sites.at("address_fields") == signed_pair.at("address_fields"), separate_sites.dump());
  pair_site["offset"] = 4;
  const Json half_site{{"offset", 8}, {"bits", 16}, {"result_bits", 32}, {"sign", false}};
  const auto& mixed_sites = rows.at("signed_mixed");
  Require(mixed_sites.at("field_extensions") == Json::array({word_site, pair_site, half_site}), mixed_sites.dump());
  for (auto name : {"signed_overlap", "paired_load", "paired_store", "paired_post"})
    Require(!rows.at(name).contains("field_extensions"), rows.at(name).dump());
  check("paired_merge", Json::array({Layout(0, 0, false, Json::array({
      Member(0, 64, true, false), Member(8, 64, true, true)}))}));
  const auto updated_pair = Json::array({Layout(3, 0, false, Json::array({
      Member(0, 64, true, true, {"update"}), Member(8, 64, true, true, {"update"})}))});
  check("pair_update", updated_pair);
  check("pair_split", updated_pair);
  check("pair_right", Json::array({Layout(3, 0, false, Json::array({
      Member(0, 32, true, false), Member(4, 32, true, true, {"update"})}))}));
  check("pair_left", Json::array({Layout(3, 0, false, Json::array({
      Member(0, 64, true, true, {"update"}), Member(8, 64, false, true)}))}));
  for (auto name : {"pair_update", "pair_right", "pair_left", "pair_split"}) {
    const auto& row = rows.at(name);
    const string key = name;
    const unsigned store = key == "pair_split" ? 16 : key == "pair_update" ? 12 : 8;
    Json sites = Json::array({{{"load_offset", 0}, {"store_offset", store}}});
    if (key == "pair_split") sites.push_back({{"load_offset", 4}, {"store_offset", store}});
    Require(row.at("field_updates") == sites, row.dump());
  }
  for (auto name : {"pair_swap", "pair_kill", "pair_cancel"}) {
    const auto& row = rows.at(name);
    Require(row.contains("address_fields") && !row.contains("field_updates"), row.dump());
  }
  check("paired_post", Json::array({Layout(0, 0, false, Json::array({
      Member(0, 64, true, false), Member(8, 64, true, false)}))}));
  for (auto name : {"paired_overlap", "signed_overlap", "paired_stream", "paired_pre_negative", "paired_cross"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("address_fields") && !row.contains("parameter_layouts"), row.dump());
  }
  for (auto name : {"paired_load", "paired_signed", "paired_store", "paired_index"}) {
    const auto& row = rows.at(name);
    const auto code = cli_fixture::Read(std::filesystem::path("out") / row.at("source").get<string>());
    Require(row.at("address_fields").size() == 2 && code.find("_pair_le<") != string::npos &&
                code.find("_pair_le<") == code.rfind("_pair_le<") &&
                code.find(">(record0.field_") != string::npos, code);
  }
  const auto fields = Json::array({Member(0, 32, true, false), Member(8, 64, true, false)});
  check("inner", Json::array({Layout(0, 0, false, fields)}));
  check("middle", Json::array({Layout(0, 8, true, fields)}));
  check("outer", Json::array({Layout(0, 24, true, fields)}));
  Require(rows.at("inner").at("address_fields").size() == 2, rows.at("inner").dump());

  // A member's own offset stays relative to the anchor, including after a base rename.
  const auto word = Json::array({Member(12, 32, true, false)});
  check("single_read", Json::array({Layout(3, 0, false, word)}));
  check("offset_argument", Json::array({Layout(0, 8, true, word)}));
  check("selective", Json::array({Layout(5, 8, true, word)}));
  check("negative_argument", Json::array({Layout(1, -8, true, word)}));
  const auto half = Json::array({Member(6, 16, false, true)});
  check("write_tail", Json::array({Layout(2, 0, true, half)}));
  check("single_write", Json::array({Layout(2, 0, false, half)}));
  const auto mixed = Json::array({Member(0, 64, true, false), Member(8, 32, true, true)});
  const auto words = Json::array({Member(0, 32, true, false), Member(4, 32, true, false)});
  check("two_bases", Json::array({Layout(3, 0, false, mixed), Layout(4, 0, false, words)}));

  const auto imported = Json::array({Member(8, 64, true, false), Member(28, 32, true, false)});
  check("separate_reads", Json::array({Layout(1, 0, true, imported)}));
  check("relay_reads", Json::array({Layout(5, 16, true, imported)}));
  auto argument = [](unsigned offset, unsigned displacement) -> Json {
    return {{"offset", offset}, {"argument_register", 3}, {"base_register", 1},
            {"displacement", displacement}, {"callee_read", true}, {"callee_write", false},
            {"callee_indexed", false}};
  };
  const auto& separate = rows.at("separate_reads");
  const auto steps = Json::array({{{"argument_index", 0}, {"target", targets.at("single_read")}},
                                  {{"argument_index", 1}, {"target", targets.at("wide_read")}}});
  Require(separate.at("address_steps") == steps &&
              separate.at("address_arguments") == Json::array({argument(12, 16), argument(20, 8)}),
          separate.dump());
  const auto& rejected = rows.at("overlap_reads");
  Require(!rejected.contains("parameter_layouts") && !rejected.contains("address_steps") &&
              rejected.at("address_arguments") == Json::array({argument(12, 8), argument(20, 16)}),
          rejected.dump());
  // Coordinates are shared. Input slots, signed extension, subtraction
  // and physical call sites belong only to the individual arguments.
  const auto& independent = rows.at("independent_reads");
  const auto fields_by_element = Json::array({Member(0, 64, true, false), Member(12, 32, true, false)});
  const auto elements = Json::array({{{"base_register", 1}, {"stride_bytes", 16},
                                     {"members", fields_by_element}}});
  auto first = argument(20, 0), second = argument(28, 0);
  first.update({{"index_register", 2}, {"index_bits", 32}, {"sign_extend", false},
                {"subtract", false}, {"stride_bytes", 16}});
  second.update({{"index_register", 4}, {"index_bits", 32}, {"sign_extend", true},
                 {"subtract", true}, {"stride_bytes", 16}});
  Require(!independent.contains("parameter_layouts") && !independent.contains("address_steps") &&
              independent.value("element_layouts", Json::array()) == elements &&
              independent.at("address_arguments") == Json::array({first, second}), independent.dump());
  auto relay = [&](const char* name, unsigned slot, unsigned base, unsigned displacement) {
    const auto& row = rows.at(name);
    auto actual = argument(4, displacement);
    actual.update({{"argument_register", slot}, {"base_register", base}, {"callee_indexed", true}});
    Require(row.at("address_arguments") == Json::array({actual}) &&
                !row.contains("parameter_layouts") && !row.contains("address_steps") &&
                !row.contains("address_fields") && !row.contains("indexed_accesses"), row.dump());
    auto expected = elements;
    expected[0]["base_register"] = base;
    if (displacement) expected[0]["displacement"] = displacement;
    Require(row.value("element_layouts", Json::array()) == expected, row.dump());
  };
  relay("outer_elements", 6, 5, 0);
  relay("relay_elements", 1, 6, 0);
  relay("shifted_elements", 6, 5, 8);
  Require(rows.at("forward_reads").at("element_layouts") == elements, "forward element coordinates");
  auto header = [&](const char* name, unsigned base, std::int64_t origin, const Json& prefix) {
    const auto& row = rows.at(name);
    auto expected = elements;
    expected[0].update({{"base_register", base}, {"displacement", origin}, {"prefix", prefix}});
    Require(row.value("element_layouts", Json::array()) == expected &&
                row.at("address_fields").size() == 1 &&
                row.at("address_arguments").at(0).at("displacement") == 8 &&
                !row.contains("parameter_layouts") && !row.contains("address_steps") &&
                !row.contains("indexed_accesses"), row.dump());
  };
  header("header_inner", 6, 8, Json::array({Member(4, 32, true, false)}));
  header("header_outer", 5, 16, fields_by_element);
  const auto mixed_half = Member(6, 16, true, false, {"sign_to_64", "zero_to_32"});
  const auto& indexed = rows.at("half_elements");
  Require(indexed.at("element_layouts") == Json::array({{{"base_register", 1}, {"stride_bytes", 16},
                                                         {"members", Json::array({mixed_half})}}}) &&
              !indexed.contains("parameter_layouts") && !indexed.contains("address_steps"),
          indexed.dump());
  for (const auto& [name, row] : rows)
    if (name != "independent_reads" && name != "outer_elements" && name != "relay_elements" &&
        name != "shifted_elements" && name != "forward_reads" && name != "indexed_children" &&
        name != "header_outer" && name != "header_inner" && name != "half_elements" &&
        name != "indexed_relay" && name != "indexed_common" && name != "indexed_siblings" &&
        name != "indexed_private" && name != "indexed_shared")
      Require(!row.contains("element_layouts"), row.dump());

  // Only the layer that combines its own observations with a call emits
  // combined. Its caller shares the shape but has no local field counts.
  const auto joined = Json::array({Member(0, 32, true, false), Member(16, 32, true, false)});
  auto combined = Layout(0, 0, true, joined);
  combined["combined"] = true;
  check("combined_read", Json::array({combined}));
  check("relay_combined", Json::array({Layout(0, 16, true, joined)}));
  const auto& local = rows.at("combined_read");
  const Json field = {{"base_register", 0}, {"displacement", 0}, {"bits", 32},
                      {"loads", 2}, {"stores", 0}};
  Require(local.at("address_fields") == Json::array({field}), local.dump());

  // Physical fields stay in displacement order. Evidence follows instruction sites.
  const auto& transfers = rows.at("field_transfers");
  check("field_transfers", Json::array({Layout(3, 0, false, Json::array({
      Member(0, 8, true, true, {"zero_to_32", "update"}),
      Member(8, 16, true, true, {"sign_to_32", "update"})}))}));
  const Json physical = Json::array({
      {{"base_register", 3}, {"displacement", 0}, {"bits", 8}, {"loads", 1}, {"stores", 1}},
      {{"base_register", 3}, {"displacement", 8}, {"bits", 16}, {"loads", 1}, {"stores", 1}}});
  const Json extensions = Json::array({
      {{"offset", 0}, {"bits", 16}, {"result_bits", 32}, {"sign", true}},
      {{"offset", 12}, {"bits", 8}, {"result_bits", 32}, {"sign", false}}});
  const Json updates = Json::array({{{"load_offset", 0}, {"store_offset", 8}},
                                    {{"load_offset", 12}, {"store_offset", 20}}});
  Require(transfers.at("address_fields") == physical &&
              transfers.at("field_extensions") == extensions &&
              transfers.at("field_updates") == updates, transfers.dump());
  const auto& cancel = rows.at("field_cancel");
  check("field_cancel", Json::array({Layout(3, 0, false, Json::array({
      Member(0, 32, true, true, {"sign_to_64"}), Member(8, 32, true, false)}))}));
  Require(cancel.at("field_extensions") == Json::array({
              {{"offset", 0}, {"bits", 32}, {"result_bits", 64}, {"sign", true}}}) &&
              !cancel.contains("field_updates"), cancel.dump());
  for (const auto* name : {"inner", "combined_update", "arithmetic"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("field_extensions") && !row.contains("field_updates"), row.dump());
  }

  const auto signed_half = Json::array({Member(6, 16, true, false, {"sign_to_64"})});
  check("signed_half", Json::array({Layout(3, 0, false, signed_half)}));
  check("signed_child", Json::array({Layout(1, 8, true, signed_half)}));
  check("unsigned_half", Json::array({Layout(3, 0, false, Json::array({
      Member(6, 16, true, false, {"zero_to_32"})}))}));
  check("one_interval", Json::array({Layout(3, 0, false, Json::array({
      Member(6, 16, true, true, {"sign_to_64", "zero_to_32", "update"})}))}));
  for (const auto* name : {"one_interval", "signed_half", "unsigned_half", "signed_child",
                           "half_elements"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("address_fields") && !row.contains("field_extensions") &&
                !row.contains("field_updates"), row.dump());
  }
  auto updated = Layout(2, 0, true, Json::array({Member(6, 16, true, true, {"zero_to_32"})}));
  updated["combined"] = true;
  check("combined_update", Json::array({updated}));
  Require(!rows.at("combined_update").contains("address_fields"), rows.at("combined_update").dump());
  const auto& overlap = rows.at("mixed_overlap");
  Require(overlap.at("address_arguments").size() == 1 && overlap.contains("address_inputs") &&
              !overlap.contains("address_fields"), overlap.dump());

  auto scaled = Layout(0, 0, true, fields);
  scaled.update({{"index_register", 2}, {"index_bits", 32}, {"sign_extend", true},
                 {"subtract", true}, {"stride_bytes", 16}});
  check("scaled", Json::array({scaled}));
  for (const auto* name : {"middle", "outer", "offset_argument", "negative_argument", "scaled",
                           "relay_combined", "relay_reads", "separate_reads", "overlap_reads"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("address_inputs") && !row.contains("address_fields") &&
                !row.contains("indexed_accesses"), row.dump());
  }
  for (const auto* name : {"arithmetic", "unknown_base", "conflict", "two_indices", "crosses_element",
                           "mixed_overlap"}) {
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

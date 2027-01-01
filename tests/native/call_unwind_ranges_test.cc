// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Export;
using floating_guest::Source;
using floating_guest::Tools;
using floating_guest::Write;
using Json = nlohmann::json;
using std::string;
using std::string_view;
using std::uint64_t;

void Build(const string& stem, const string& program, const string& path, bool big, bool indexed, bool strip) {
  Write(stem + ".S", program);
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", stem + ".S", "-o", stem + ".o"});
  std::vector<string> link{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL",
                           indexed ? "--eh-frame-hdr" : "--no-eh-frame-hdr"};
  if (strip) link.push_back("-s");
  link.insert(link.end(), {"-o", path, stem + ".o"});
  RunChecked(link);
}

constexpr string_view invalid = "unverified_exception_table";
constexpr string_view cleanup = "unmodeled_exception_cleanup";
constexpr string_view unverified = "unverified_unwind_frame";

struct Site {
  string name;
  std::vector<unsigned> data;
  string_view reason;
};

bool JoinedFrame(const string& name) {
  return name == "frame_join" || name == "frame_revoke";
}

bool ExtraHelper(const string& name) {
  return name.starts_with("forward") || name.starts_with("cycle");
}

string FrameRules(const Site& site) {
  const auto& name = site.name;
  if ((site.reason != cleanup && site.reason != unverified) || name == "frame_missing") return {};
  string rules = name == "frame_depth" ? ".cfi_def_cfa_offset 32\n" : ".cfi_def_cfa_offset 16\n";
  if (name == "frame_pair")
    rules += ".cfi_offset 29,-16\n.cfi_offset 30,-8\n";
  else if (name == "frame_slot" || JoinedFrame(name))
    rules += ".cfi_offset 30,-8\n";
  else
    rules += ".cfi_offset 30,-16\n";
  if (name == "frame_swap") rules += ".cfi_offset 29,-8\n";
  if (name == "frame_base") rules += ".cfi_def_cfa_register 29\n";
  if (name == "frame_signed") rules += ".cfi_escape 0x2d\n";
  if (name == "frame_restore") rules += ".cfi_remember_state\n.cfi_restore 30\n.cfi_restore_state\n";
  if (name == "frame_extended")
    rules += ".cfi_restore 30\n.cfi_escape 5,30,2\n";
  if (name == "frame_vector")
    rules += ".cfi_escape 5,64,3,5,95,1,5,64,129,1\n";
  if (name == "frame_extended_restore")
    rules += ".cfi_escape 5,72,1,6,72\n";
  if (name == "frame_extended_link_restore") rules += ".cfi_escape 6,30\n";
  if (name == "frame_extended_state")
    rules += ".cfi_escape 5,73,1,10,6,73,5,74,2,11\n";
  if (name == "frame_bad_column") rules += ".cfi_escape 5,96,1\n";
  if (name == "frame_bad_restore") rules += ".cfi_escape 6,128,1\n";
  if (name == "frame_bad_factor") rules += ".cfi_escape 5,72,128,128,128,128,128,128,128,128,16\n";
  return rules;
}

string SiteProgram(const Site& site) {
  const auto& name = site.name;
  const string personality = name == "unknown" ? "other_personality" : "__gxx_personality_v0";
  string program = ".text\n.global _start\n.type _start,%function\n_start:\n.cfi_startproc\n";
  if (name.starts_with("key_b")) program += ".cfi_b_key_frame\n";
  const bool indirect = name.starts_with("indirect_");
  const string encoding = name.ends_with("_wide") || indirect ? "0x1c" : "0x1b";
  program += ".cfi_personality " + (indirect ? "0x9c,.Lslot" : encoding + "," + personality) +
             "\n.cfi_lsda " + encoding + ",.Ltable\n";
  const bool pair = name == "frame_pair" || name == "frame_swap";
  if (name == "tail") {
    program += "nop\nb helper\n";
  } else {
    program += pair ? "stp x29,x30,[sp,#-16]!\n" : "str x30,[sp,#-16]!\n";
    if (JoinedFrame(name)) {
      // The return reloads the first copy, but the unwind rule names the second.
      program += "str x30,[sp,#8]\ncbz x1,1f\n";
      program += name == "frame_revoke" ? "str w0,[sp,#8]\n" : "nop\n";
      program += "1: ";
    }
    const auto rules = FrameRules(site);
    if (name != "frame_late") program += rules;
    program += "bl helper\n";
    if (name == "frame_late") program += rules;
  }
  const string restore = pair ? "ldp x29,x30,[sp],#16\nret\n" : "ldr x30,[sp],#16\nret\n";
  program += restore + ".Lcleanup:\n";
  if (name == "indirect_last") program += "bl helper\n";
  else if (name == "indirect_loop") program += "1: bl helper\ncbnz x0,1b\n";
  else if (name == "indirect_split") program += "cbz x0,.+4\n";
  else if (name == "indirect_edges") program += "cbz x0,.+12\ncbnz x1,.-24\nbl helper\n";
  else if (name == "indirect_jump") program += "add x0,x0,#1\nbr x2\n";
  else program += restore;
  program += ".cfi_endproc\n.size _start,.-_start\n.type helper,%function\nhelper:\n";
  if (ExtraHelper(name)) {
    // Both members can reach a return. A fault in the second invalidates both.
    program += "cbz x0,1f\nb second\n1: ret\n.size helper,.-helper\n.type second,%function\nsecond:\n";
    program += name.ends_with("_load") ? "ldr x0,[x0]\n" : "sub x0,x0,#1\n";
    program += name.starts_with("cycle") ? "b helper\n" : "ret\n";
    program += ".size second,.-second\n";
  } else {
    if (name.starts_with("frame_") || name == "load")
      program += "ldr x0,[x0]\n";
    else if (name == "floating")
      program += "fadd d0,d0,d1\n";
    else if (name == "branch_load")
      program += "cbz x1,1f\nldr x0,[x0]\n1: nop\n";
    else
      program += "add x0,x0,#7\n";
    program += "ret\n.size helper,.-helper\n";
  }
  program += ".type " + personality + ",%function\n";
  if (name == "variant_personality") program += ".variant_pcs " + personality + "\n";
  program += personality + ":\n";
  if (name == "variant_alias") program += ".type alias,%function\n.variant_pcs alias\nalias:\n";
  program += "ret\n.size " + personality + ",.-" + personality + "\n";
  if (indirect)
    program += ".data\n.balign 8\n.Lslot:\n.xword __gxx_personality_v0\n";
  program += ".section .gcc_except_table,\"a\",%progbits\n.Ltable:\n";
  const bool typed = name == "indirect_typed" || name == "indirect_catch";
  program += typed ? ".byte 255,156,16,1\n.byte " : ".byte 255,255,1\n.byte ";
  program += std::to_string(site.data.size());
  for (auto byte : site.data) program += "," + std::to_string(byte);
  if (typed) program += name == "indirect_typed" ? "\n.byte 1,0\n.xword .Lslot - ."
                                                : "\n.byte 1,0\n.xword 0";
  return program + "\n";
}

void SharedLayout(const Tools& tools, bool big) {
  const string path = big ? "shared-be" : "shared-le";
  string program = ".text\n.global _start\n";
  // The middle owner ends exactly at the landing offset. It must neither
  // inherit the first owner's candidate nor invalidate the last owner's.
  for (string name : {"_start", "short_owner", "other_owner"}) {
    const auto depth = name == "other_owner" ? "32" : "16";
    program += ".type " + name + ",%function\n" + name + ":\n.cfi_startproc\n"
               ".cfi_personality 0x1b,__gxx_personality_v0\n.cfi_lsda 0x1b,.Ltable\n"
               "str x30,[sp,#-" + depth + "]!\n.cfi_def_cfa_offset " + depth +
               "\n.cfi_offset 30,-" + depth + "\nbl helper\nldr x30,[sp],#" + depth +
               "\n.cfi_restore 30\n.cfi_def_cfa_offset 0\nret\n";
    if (name != "short_owner") program += string("ldr x30,[sp],#") + depth + "\nret\n";
    program += ".cfi_endproc\n.size " + name + ",.-" + name + "\n";
  }
  program += ".type helper,%function\nhelper: ret\n.size helper,.-helper\n"
             ".type __gxx_personality_v0,%function\n__gxx_personality_v0: ret\n"
             ".size __gxx_personality_v0,.-__gxx_personality_v0\n"
             ".section .gcc_except_table,\"a\",%progbits\n.Ltable: .byte 255,255,1,4,4,4,16,0\n";
  Build(path, program, path, big, true, false);
  const auto rows = Export(tools, path, path + "-out", 3);
  unsigned checked = 0;
  for (const auto& row : rows) {
    const auto& name = row.at("symbol");
    if (name != "_start" && name != "short_owner" && name != "other_owner") continue;
    const auto& edge = row.at("reading").at("calls").at(0);
    Require(row.at("refused") == string(invalid) && !row.contains("open_adapter") &&
            edge.contains("candidate_exception_route") == (name != "short_owner"), row.dump());
    const auto& boundary = row.at("reading").at("exception_boundary");
    Require(boundary.contains("frame_rows") == (name != "short_owner"), boundary.dump());
    if (name != "short_owner") {
      const auto& frames = boundary.at("frame_rows");
      const int depth = name == "other_owner" ? 32 : 16;
      const auto& frame = frames.at(0);
      Require(frames.size() == 1 && edge.at("candidate_exception_route").at("frame_begin") == 4 &&
              frame.at("begin") == 4 && frame.at("end") == 12 && !frame.at("state_verified") &&
              frame.at("base_column") == 31 && frame.at("displacement") == depth &&
              frame.at("saves") == Json::array({Json{{"column", 30}, {"offset", -depth}}}), frame.dump());
      const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") /
                                          row.at("reading").at("path").get<string>());
      Require(text.find("column 30 at CFA-" + std::to_string(depth)) != string::npos &&
              text.find("Call +4 uses frame rule +4") != string::npos, text);
    }
    ++checked;
  }
  Require(checked == 3, rows.dump());
}

void ExceptionSpecifications(const Tools& tools, bool big) {
  // Use a bound, direct personality to ensure the filter alone prevents
  // publication of a verified route. Two actions can share a list suffix.
  struct Example {
    string name, actions, types, lists;
    bool valid;
  };
  const string type = ".word helper - .\n";
  std::vector<Example> examples{
      {"empty", "127,0", "", "0", true},
      {"typed", "127,0", type, "1,0", true},
      {"suffix", "126,1,127,0", type, "1,1,0", true},
      {"reverse_suffix", "127,1,126,0", type, "1,1,0", true},
      {"wide", "127,0", type + ".zero 508\n", "128,1,0", true},
      {"indirect", "127,0", type, "1,0", true},
      {"cleanup_first", "0,1,127,0", type, "1,0", true},
      {"bad_slot", "127,0", type, "2,0", false},
      {"null_type", "127,0", ".word 0\n", "1,0", false},
      {"bad_start", "125,0", type, "1,0", false},
      {"unterminated", "127,0", type, "1", false},
      {"split", "127,1,126,0", type, "129,0,0", false},
      {"reverse_split", "126,1,127,0", type, "129,0,0", false},
      {"minimum", "128,128,128,128,128,128,128,128,128,127,0", type, "0", false},
  };
  for (unsigned size : {200u, 201u, 402u, 804u}) {
    string list;
    for (unsigned i = 0; i < size; ++i) list += "1,";
    examples.push_back({"long_" + std::to_string(size), "126,1,127,0", type, list + "0", true});
  }
  for (const auto& example : examples) {
    const auto path = (big ? "spec-be-" : "spec-le-") + example.name;
    auto program = SiteProgram({"spec", {}, invalid});
    program.resize(program.find(".Ltable:\n"));
    program += ".Ltable:\n.byte 255," + string(example.name == "indirect" ? "155" : "27") +
               "\n.uleb128 .Ltypes-.Lpayload\n"
               ".Lpayload:\n.byte 1,4,4,4,16,1\n.byte " + example.actions + "\n" +
               example.types + ".Ltypes:\n.byte " + example.lists + "\n";
    Build(path, program, path, big, true, false);
    const auto rows = Export(tools, path, path + "-out", 3);
    const auto root = std::find_if(rows.begin(), rows.end(), [](const Json& row) {
      return row.at("symbol") == "_start";
    });
    Require(root != rows.end() && root->at("refused") == string(invalid) &&
            !root->contains("open_adapter") && !root->contains("source"), path + rows.dump());
    const auto& view = root->at("reading");
    const auto& edge = view.at("calls").at(0);
    Require(edge.contains("candidate_exception_route") == example.valid &&
            view.at("exception_boundary").contains("candidate_layout") == example.valid,
            path + root->dump());
    Require(view.at("exception_boundary").contains("specification_entries") == example.valid,
            root->dump());
    if (example.valid) {
      const auto& hint = edge.at("candidate_exception_route");
      const auto& actions = view.at("exception_boundary").at("actions");
      Require(actions.at(0).at("kind") == "exception_specification" &&
              actions.at(0).contains("list_offset") && !actions.at(0).contains("selector") &&
              !view.at("exception_boundary").contains("selection"), actions.dump());
      const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") /
                                          view.at("path").get<string>());
      const auto& entries = view.at("exception_boundary").at("specification_entries");
      const bool suffix = example.name.ends_with("suffix") || example.name.starts_with("long_");
      const bool slot = example.name == "indirect";
      const bool wide = example.name == "wide";
      const auto count = wide ? 2u : 1u + std::ranges::count(example.lists, ',');
      Require(entries.size() == count &&
              entries.back().at("end") == true && !entries.back().contains("type_index") &&
              entries.back().at("offset") == (wide ? 3 : entries.size()) &&
              text.find("Specification +1") != string::npos, entries.dump() + text);
      for (std::size_t i = 0; i + 1 < entries.size(); ++i) {
        const auto& item = entries.at(i);
        Require(item.at("offset") == i + 1 && item.at("type_index") == (wide ? 128 : 1) &&
                item.at("next_offset") == entries.at(i + 1).at("offset") &&
                item.at(slot ? "slot_va" : "type_va") == rows.at(1).at("va") &&
                !item.contains("selector"), item.dump());
      }
      if (suffix)
        Require(actions.size() == 2 && actions.at(0).at("list_offset") == (example.name == "reverse_suffix" ? 2 : 1) &&
                actions.at(1).at("list_offset") == (example.name == "reverse_suffix" ? 1 : 2), actions.dump());
      Require(hint.at("first_action") == (example.name == "cleanup_first"
                                            ? "cleanup" : "exception_specification") &&
              hint.at("exception_specification") == "unverified" &&
              hint.at("landing_offset") == 16 &&
              text.find("unverified exception specification") != string::npos, path + text);
    }
  }
}

void LandingPaths(const Tools& tools, bool big, bool nested, bool verified = false) {
  // Two entries share a call and a store. The loop targets the physical
  // second entry, not the selector. The final branch joins normal control.
  const string path = string(big ? "landing-be" : "landing-le") + (nested ? "-nested" : "") +
                      (verified ? "-verified" : "");
  string program = R"asm(.text
.global _start
.type _start,%function
_start:
.cfi_startproc
.cfi_b_key_frame
.cfi_personality 0x1b,__gxx_personality_v0
.cfi_lsda 0x1b,.Ltable
str x30,[sp,#-16]!
bl helper
bl helper
bl helper
.Lnormal:
ldr x30,[sp],#16
ret
.Lfirst:
add x0,x0,#3
b .Lshared
.Lsecond:
sub x1,x1,#1
cbnz x1,.Lsecond
.Lshared:
str x0,[x2]
blr x30
b .Lnormal
.cfi_endproc
.size _start,.-_start
.type helper,%function
helper: ret
.size helper,.-helper
.type __gxx_personality_v0,%function
__gxx_personality_v0: ret
.size __gxx_personality_v0,.-__gxx_personality_v0
.section .gcc_except_table,"a",%progbits
.Ltable: .byte 255,255,1,12,4,4,24,0,8,4,32,0,12,4,24,0
)asm";
  if (nested) {
    // +44 -> +52 -> +68 -> +52. Only +56 observes the constant at
    // +52. The separate entry at +68 cannot inherit it. Only handlers
    // refer to the last function, so the exporter has to defer the body.
    program.insert(program.find(".cfi_endproc"),
                   "mov x0,#9\nbl increment\nblr x8\nret\nbl increment\nb helper\n");
    program.insert(program.find(".section .gcc_except_table"),
                   ".type increment,%function\nincrement: add x0,x0,#1\nret\n.size increment,.-increment\n");
    program.replace(program.find("1,12,4,4"), 4, "1,32");
    program += ".byte 44,4,52,0,56,4,68,0,60,4,0,0,68,4,52,0,72,4,64,0\n";
  }
  if (verified) {
    const string key = ".cfi_b_key_frame\n";
    program.erase(program.find(key), key.size());
    program.insert(program.find(".Lfirst:"), ".cfi_def_cfa 29,32\n.cfi_offset 30,-8\n");
    program.insert(program.find("helper: ret") + 8, "ldr x0,[x0]\n");
  }
  Build(path, program, path, big, true, false);
  const auto rows = Export(tools, path, path + "-out", 3);
  const auto root = std::find_if(rows.begin(), rows.end(), [](const Json& row) {
    return row.at("symbol") == "_start";
  });
  Require(root != rows.end() && root->at("refused") == string(verified ? unverified : invalid) &&
          !root->contains("open_adapter") && !root->contains("source") &&
          root->at("recovery_level") == "partial", rows.dump());
  const auto& view = root->at("reading");
  const auto& region = view.at("exception_boundary").at(verified ? "landing_paths" : "candidate_handlers");
  const auto& calls = region.at("calls");
  Require(view.at("exception_boundary").contains("frame_rows") == verified, view.dump());
  if (nested) {
    Require(view.at("calls").size() == 3 && root->at("call_summary").at("calls").size() == 3 &&
            region.at("entry_offsets") == Json::array({24, 32, 52, 68}) &&
            region.at("instructions") == 15 && calls.size() == 5 &&
            region.at("verified") == false && region.at("executable") == false, root->dump());
    const auto at = [&](unsigned offset) -> const Json& {
      const auto it = std::find_if(calls.begin(), calls.end(), [&](const Json& edge) {
        return edge.at("byte_offset") == offset;
      });
      Require(it != calls.end(), calls.dump());
      return *it;
    };
    const auto* route_key = verified ? "table_exception_route" : "candidate_exception_route";
    if (verified) {
      const auto& frames = view.at("exception_boundary").at("frame_rows");
      Require(frames.size() == 2 && frames.at(0).at("begin") == 0 && frames.at(0).at("end") == 24 &&
              frames.at(1).at("base_column") == 29 && frames.at(1).at("displacement") == 32 &&
              at(44).at(route_key).at("frame_begin") == 24 && at(60).at(route_key).at("frame_begin") == 24 &&
              view.at("calls").at(0).at(route_key).at("frame_begin") == 0, frames.dump());
    }
    Require(at(44).at("target_source") == "indirect" && at(44).at("target_evidence") == "unresolved" &&
            at(44).at(route_key).at("landing_offset") == 52 &&
            at(56).at("transfer_resolution") == "exact" && at(56).at("target_source") == "direct" &&
            at(56).at(route_key).at("landing_offset") == 68 &&
            at(60).at(route_key).at("no_local_landing") == true &&
            at(68).at(route_key).at("landing_offset") == 52 &&
            at(72).at("tail") == true && !at(72).contains(route_key), calls.dump());
    Require(at(56).contains("input_origins") &&
            at(56).at("input_origins").at(0).at("definition_offset") == 52 &&
            at(68).contains("entry_interface") && !at(68).contains("input_origins") &&
            !at(44).contains("entry_interface"), calls.dump());
    const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") /
                                        view.at("path").get<string>());
    const string kind = verified ? "table" : "candidate";
    Require(text.find("Call +56 has " + kind + " landing +68") != string::npos &&
            text.find("Call +68 has " + kind + " landing +52") != string::npos, text);
    if (verified)
      Require(text.find("Call +60 has no local landing in the table") != string::npos, text);
    return;
  }
  Require(calls.at(0).at("candidate_exception_route").at("coverage") == "gap", calls.dump());
  Require(view.at("calls").size() == 3 && root->at("call_summary").at("calls").size() == 3 &&
          region.at("entry_offsets") == Json::array({24, 32}) &&
          region.at("instructions") == 9 && region.at("verified") == false &&
          region.at("executable") == false && region.at("calls").size() == 1 &&
          region.at("calls").at(0).at("byte_offset") == 44 &&
          region.at("calls").at(0).at("target_register") == 30 &&
          region.at("stops").empty() && region.at("shared_code").size() == 1 &&
          region.at("shared_code").at(0).at("begin") == 16 &&
          region.at("shared_code").at(0).at("end") == 24, root->dump());
  const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") /
                                      view.at("path").get<string>());
  const auto section = text.find("candidate_handlers(landing, s)");
  const auto call = text.find("site=+44)");
  Require(section < call && call != string::npos && text.find("site=+44)", call + 1) == string::npos &&
          text.find("landing ", section) < call && text.find("s.incomplete_before(16)", section) == string::npos &&
          text.find("return_to(", section) != string::npos && text.find("[+16, +24)") != string::npos,
          text);
}

void SharedLandingTarget(const Tools& tools, bool big) {
  // Only the ordinary path executes ADR. Starting at the call must still
  // consult the register in the incoming exception state.
  const string path = big ? "shared-target-be" : "shared-target-le";
  auto program = SiteProgram({"indirect_target", {8, 4, 8, 0}, invalid});
  const string direct = "bl helper\n";
  program.replace(program.find(direct), direct.size(), "adr x8,helper\nblr x8\n");
  Build(path, program, path, big, true, false);
  const auto rows = Export(tools, path, path + "-out", 3);
  const auto root = std::find_if(rows.begin(), rows.end(), [](const Json& row) {
    return row.at("symbol") == "_start";
  });
  Require(root != rows.end() && root->at("refused") == string(invalid) &&
          !root->contains("open_adapter") && !root->contains("source"), rows.dump());
  const auto& view = root->at("reading");
  const auto& region = view.at("exception_boundary").at("candidate_handlers");
  const auto& edge = region.at("calls").at(0);
  Require(view.at("calls").at(0).contains("function") && edge.at("target_register") == 8 &&
          !edge.contains("target_va") && !edge.contains("function") &&
          edge.at("transfer_resolution") == "unknown" && edge.at("target_source") == "indirect" &&
          edge.at("candidate_exception_route").at("landing_offset") == 8 &&
          region.at("entry_offsets") == Json::array({8}) && region.at("instructions") == 3 &&
          region.at("shared_code").at(0).at("end") == 20, root->dump());
  const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") /
                                      view.at("path").get<string>());
  const auto start = text.find("candidate_handlers(landing, s)");
  Require(start != string::npos && text.find("normal_return_of(s.x8, s, site=+8)", start) != string::npos,
          text);
}

void ExceptionSites(const Tools& tools, bool big) {
  SharedLandingTarget(tools, big);
  LandingPaths(tools, big, false);
  LandingPaths(tools, big, true);
  LandingPaths(tools, big, true, true);
  ExceptionSpecifications(tools, big);
  SharedLayout(tools, big);
  const Site cases[]{
      {"protected", {4, 4, 16, 0}, {}},
      {"inside", {0, 8, 16, 0}, {}},
      {"load", {4, 4, 16, 0}, cleanup},
      {"frame_missing", {4, 4, 16, 0}, unverified},
      {"frame_slot", {4, 4, 16, 0}, unverified},
      {"frame_base", {4, 4, 16, 0}, unverified},
      {"frame_depth", {4, 4, 16, 0}, unverified},
      {"frame_late", {4, 4, 16, 0}, unverified},
      {"frame_signed", {4, 4, 16, 0}, unverified},
      {"frame_restore", {4, 4, 16, 0}, cleanup},
      {"frame_extended", {4, 4, 16, 0}, cleanup},
      {"frame_vector", {4, 4, 16, 0}, unverified},
      {"frame_extended_restore", {4, 4, 16, 0}, cleanup},
      {"frame_extended_link_restore", {4, 4, 16, 0}, unverified},
      {"frame_extended_state", {4, 4, 16, 0}, unverified},
      {"frame_bad_column", {4, 4, 16, 0}, unverified},
      {"frame_bad_restore", {4, 4, 16, 0}, unverified},
      {"frame_bad_factor", {4, 4, 16, 0}, unverified},
      {"frame_pair", {4, 4, 16, 0}, cleanup},
      {"frame_swap", {4, 4, 16, 0}, unverified},
      {"frame_join", {16, 4, 28, 0}, cleanup},
      {"frame_revoke", {16, 4, 28, 0}, unverified},
      {"floating", {4, 4, 16, 0}, cleanup},
      {"branch_load", {4, 4, 16, 0}, cleanup},
      {"forward", {4, 4, 16, 0}, {}},
      {"forward_load", {4, 4, 16, 0}, cleanup},
      {"cycle", {4, 4, 16, 0}, {}},
      {"cycle_load", {4, 4, 16, 0}, cleanup},
      {"boundary", {0, 4, 16, 0, 4, 4, 0, 0, 8, 4, 16, 0}, {}},
      {"gap", {0, 4, 16, 0, 8, 4, 16, 0}, "uncovered_exception_call"},
      {"truncated", {4, 4, 16}, invalid},
      {"overlap", {0, 8, 0, 0, 4, 4, 16, 0}, invalid},
      {"overflow", {255, 255, 255, 255, 255, 255, 255, 255, 255, 2, 4, 16, 0}, invalid},
      {"misaligned", {4, 4, 17, 0}, invalid},
      {"outside", {4, 4, 24, 0}, invalid},
      {"action", {4, 4, 16, 1}, invalid},
      {"unknown", {4, 4, 0, 0}, invalid},
      {"variant_personality", {4, 4, 16, 0}, invalid},
      {"variant_alias", {4, 4, 16, 0}, invalid},
      {"key_b", {4, 4, 16, 0}, invalid},
      {"key_b_wide", {4, 4, 16, 0}, invalid},
      {"direct_wide", {4, 4, 16, 0}, {}},
      {"indirect_typed", {4, 4, 16, 1}, invalid},
      {"indirect_catch", {4, 4, 16, 1}, invalid},
      {"indirect_overlap", {4, 4, 4, 0}, invalid},
      {"indirect_last", {4, 4, 16, 0}, invalid},
      {"indirect_jump", {4, 4, 16, 0}, invalid},
      {"indirect_edges", {4, 4, 16, 0}, invalid},
      {"indirect_loop", {4, 4, 16, 0}, invalid},
      {"indirect_split", {4, 4, 16, 0}, invalid},
      {"indirect_gap", {0, 4, 16, 0}, invalid},
      {"indirect_zero", {4, 4, 0, 0}, invalid},
      {"indirect_bad", {4, 4, 16}, invalid},
      {"tail", {4, 4, 16, 0}, {}},
  };
  for (const auto& site : cases) {
    const auto path = (big ? "cleanup-be-" : "cleanup-le-") + site.name;
    Build("cleanup", SiteProgram(site), path, big, true, false);
    const auto rows = Export(tools, path, path + "-out", site.reason.empty() ? 0 : 3);
    const auto root = std::find_if(rows.begin(), rows.end(), [](const Json& row) {
      return row.at("symbol") == "_start";
    });
    const Json expected = site.reason.empty() ? Json(nullptr) : Json(string(site.reason));
    Require(rows.size() == (ExtraHelper(site.name) ? 4u : 3u) && root != rows.end() &&
                root->value("refused", Json(nullptr)) == expected,
            path + ": " + rows.dump());
    if (site.reason.empty()) {
      Require(root->contains("source") && !root->contains("reading"), root->dump());
    } else if (site.name.starts_with("indirect_") || site.name.starts_with("key_b")) {
      const auto& view = root->at("reading");
      const auto& boundary = view.at("exception_boundary");
      const auto& edge = view.at("calls").at(0);
      Require(!root->contains("open_adapter") && root->at("recovery_level") == "partial" &&
              !root->at("call_summary").at("calls").at(0).contains("candidate_exception_route"),
              root->dump());
      const bool separate = site.name != "indirect_bad" && site.name != "indirect_gap" &&
                            site.name != "indirect_zero";
      Require(boundary.contains("candidate_handlers") == separate && !boundary.contains("selection"),
              root->dump());
      if (site.name == "indirect_loop" || site.name == "indirect_split") {
        const bool loop = site.name == "indirect_loop";
        const auto& region = boundary.at("candidate_handlers");
        const auto& stops = region.at("stops");
        Require(region.at("instructions") == (loop ? 2 : 1) &&
                stops.size() == (loop ? 1u : 2u) && stops.back().at("reason") == "end_of_range" &&
                stops.back().at("byte_offset") == (loop ? 24 : 20), root->dump());
        const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") /
                                            view.at("path").get<string>());
        const auto section = text.find("candidate_handlers(landing, s)");
        const auto body = text.substr(section);
        if (loop) {
          Require(region.at("calls").size() == 1 && region.at("calls").at(0).at("byte_offset") == 16 &&
                  body.find("do {") < body.find("site=+16)") &&
                  body.find("site=+16)") < body.find("while (s.x0 != 0)") &&
                  body.find("while (s.x0 != 0)") < body.find("s.incomplete_before(24)") &&
                  body.find("s.incomplete_before(24)") != string::npos, body);
        } else {
          Require(region.at("calls").empty() && stops.at(0).at("taken_displacement") == 4 &&
                  body.find("s.incomplete_taken_edge(16, 4)") != string::npos &&
                  body.find("s.incomplete_before(20)") != string::npos, body);
        }
      }
      if (site.name == "indirect_edges") {
        const auto& region = boundary.at("candidate_handlers");
        const auto& stops = region.at("stops");
        Require(region.at("instructions") == 3 && stops.size() == 3 &&
                stops.at(0).at("byte_offset") == 16 && stops.at(0).at("taken_displacement") == 12 &&
                stops.at(1).at("byte_offset") == 20 && stops.at(1).at("taken_displacement") == -24 &&
                stops.at(2).at("byte_offset") == 28 && !stops.at(2).contains("taken_displacement") &&
                region.at("calls").size() == 1 && region.at("calls").at(0).at("byte_offset") == 24,
                root->dump());
        const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") /
                                            view.at("path").get<string>());
        const auto section = text.find("candidate_handlers(landing, s)");
        Require(text.find("s.incomplete_taken_edge(16, 12)", section) != string::npos &&
                text.find("s.incomplete_taken_edge(20, -24)", section) != string::npos &&
                text.find("site=+24)", section) < text.find("s.incomplete_before(28)", section) &&
                text.find("s.incomplete_before(28)", section) != string::npos, text);
      }
      if (site.name == "indirect_last" || site.name == "indirect_jump") {
        const bool last = site.name == "indirect_last";
        const auto& region = boundary.at("candidate_handlers");
        const auto& stops = region.at("stops");
        const auto& calls = region.at("calls");
        Require(region.at("instructions") == 1 && stops.size() == 1 &&
                stops.at(0).at("byte_offset") == 20 &&
                stops.at(0).at("reason") == (last ? "end_of_range" : "register_jump") &&
                (last ? calls.size() == 1 && calls.at(0).at("byte_offset") == 16 : calls.empty()),
                root->dump());
        const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") /
                                            view.at("path").get<string>());
        const auto section = text.find("candidate_handlers(landing, s)");
        const auto stop = text.find("s.incomplete_before(20)", section);
        Require(section < stop && stop != string::npos &&
                (!last || text.find("site=+16)", section) < stop), text);
      }
      if (site.name == "indirect_bad") {
        Require(!boundary.contains("candidate_layout") && !edge.contains("candidate_exception_route"),
                root->dump());
      } else {
        const auto& layout = boundary.at("candidate_layout");
        const auto& hint = edge.at("candidate_exception_route");
        Require(layout.at("verified") == false &&
                layout.contains(site.name.starts_with("key_b") ? "personality_va" : "personality_slot_va"),
                root->dump());
        if (site.name == "indirect_overlap") {
          const auto& region = boundary.at("candidate_handlers");
          Require(hint.at("landing_offset") == 4 && region.at("entry_offsets") == Json::array({4}) &&
                  region.at("calls").size() == 1 && region.at("calls").at(0).at("byte_offset") == 4 &&
                  region.at("shared_code").at(0).at("begin") == 4 &&
                  region.at("shared_code").at(0).at("end") == 16, root->dump());
        } else if (site.name == "indirect_gap")
          Require(hint.at("coverage") == "gap" && !hint.contains("landing_offset") &&
                  hint.at("frame_begin") == 0 && boundary.at("frame_rows").at(0).at("saves").empty(),
                  root->dump());
        else if (site.name == "indirect_zero")
          Require(hint.at("no_local_landing") == true && !hint.contains("landing_offset"), root->dump());
        else {
          const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") /
                                              view.at("path").get<string>());
          const string action = site.name == "indirect_typed" ? "type_slot"
                              : site.name == "indirect_catch" ? "catch_all" : "implicit_cleanup";
          Require(hint.at("landing_offset") == 16 && hint.at("first_action") == action &&
                  text.find("first action " + action) != string::npos &&
                  text.find("Call +4 has candidate landing +16") != string::npos, root->dump());
        }
      }
    } else if (site.name == "frame_vector" || site.name.starts_with("frame_extended")) {
      const auto& boundary = root->at("reading").at("exception_boundary");
      const auto& frame = boundary.at("frame_rows").at(0);
      Json saves = Json::array();
      if (site.name != "frame_extended_link_restore")
        saves.push_back({{"column", 30}, {"offset", -16}});
      if (site.name == "frame_vector") {
        saves.push_back({{"column", 64}, {"offset", -1032}});
        saves.push_back({{"column", 95}, {"offset", -8}});
      }
      if (site.name == "frame_extended_state") saves.push_back({{"column", 73}, {"offset", -8}});
      Require(frame.at("saves") == saves && !frame.at("state_verified"), frame.dump());
    } else if (site.name == "frame_signed" || site.name.starts_with("frame_bad_")) {
      const auto& view = root->at("reading");
      Require(!view.at("exception_boundary").contains("frame_rows") &&
              !view.at("calls").at(0).at("table_exception_route").contains("frame_begin"), view.dump());
    } else if (site.name == "gap") {
      const auto& view = root->at("reading");
      const auto& route = view.at("calls").at(0).at("table_exception_route");
      Require(route.at("coverage") == "gap" && !route.contains("no_local_landing") &&
              !view.at("exception_boundary").contains("landing_paths"), root->dump());
    } else if (site.name == "load" || site.name == "unknown" || site.name == "frame_missing") {
      // A rejected cleanup, missing frame or unknown personality cannot
      // turn the landing's copy of the epilogue into a second normal exit.
      const auto& view = root->at("reading");
      Require(root->at("recovery_level") == "partial" && !root->contains("open_adapter") &&
              !root->at("call_summary").at("calls").at(0).contains("table_exception_route") &&
              view.at("calls").size() == 1 && view.at("calls").at(0).at("byte_offset") == 4,
              root->dump());
      const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") /
                                          view.at("path").get<string>());
      const auto resume = text.find("normal_return_of(");
      const auto end = text.find("return_to(");
      const auto& boundary = view.at("exception_boundary");
      const auto section = text.find("landing_paths(landing, s)");
      Require(resume < end && end < section && text.find("return_to(", end + 1) >= section, text);
      if (site.name == "unknown") {
        Require(section == string::npos && !boundary.contains("verified_layout") &&
                !view.at("calls").at(0).contains("table_exception_route"), root->dump());
      } else {
        const auto& paths = boundary.at("landing_paths");
        const auto& route = view.at("calls").at(0).at("table_exception_route");
        Require(boundary.at("verified_layout").at("scope") == "table_only" &&
                !boundary.contains("candidate_layout") && paths.at("entry_offsets") == Json::array({16}) &&
                paths.at("executable") == false && paths.at("verified") == false &&
                route.at("action_scope") == "cleanup_only" && route.at("landing_offset") == 16 &&
                text.find("Call +4 has table landing +16") != string::npos &&
                section != string::npos && text.find("return_to(", section) != string::npos, root->dump());
      }
    }
    if (!site.reason.empty())
      Require(root->at("byte_offset") == (JoinedFrame(site.name) ? 16 : 4) && !root->contains("source"),
              path + ": " + root->dump());
    for (auto row = rows.begin(); row != rows.end(); ++row) {
      if (row == root) continue;
      if (site.name.starts_with("variant_") && row->at("symbol") == "__gxx_personality_v0")
        Require(row->at("refused") == "unsupported_variant_pcs", path + ": " + rows.dump());
      else
        Require(row->contains("source"), path + ": " + rows.dump());
    }
  }
}

// The linker supplies ELF64 metadata. Read it independently of the exporter's ranges.
struct Image {
  string bytes;
  bool big;

  uint64_t Get(std::size_t offset, unsigned width = 8) const {
    uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) {
      const auto byte = static_cast<unsigned char>(bytes.at(offset + (big ? i : width - 1 - i)));
      value = (value << 8) | byte;
    }
    return value;
  }

  void Set(std::size_t offset, uint64_t value, unsigned width = 4) {
    for (unsigned i = 0; i < width; ++i) {
      bytes.at(offset + (big ? width - 1 - i : i)) = static_cast<char>(value & 255);
      value >>= 8;
    }
    Require(value == 0, "ELF field overflow");
  }

  uint64_t Relative(uint64_t base, uint64_t position) const {
    const auto word = static_cast<std::uint32_t>(Get(position, 4));
    const auto target = static_cast<std::int64_t>(base) + std::bit_cast<std::int32_t>(word);
    Require(target >= 0 && static_cast<uint64_t>(target) < bytes.size(), "invalid relative frame pointer");
    return static_cast<uint64_t>(target);
  }

  void SetRelative(uint64_t position, uint64_t base, uint64_t target) {
    const auto delta = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(base);
    Require(delta >= INT32_MIN && delta <= INT32_MAX, "frame displacement overflow");
    Set(position, static_cast<std::uint32_t>(delta));
  }

  void RemoveSections() {
    Set(40, 0, 8);
    Set(58, 0, 6);
  }

  template<class Predicate>
  uint64_t Section(Predicate matches) const {
    const auto first = Get(40);
    const auto end = first + 64 * Get(60, 2);
    for (auto p = first; p < end; p += 64)
      if (matches(p)) return p;
    throw std::runtime_error("missing frame section");
  }

  uint64_t FrameTable() const {
    const auto first = Get(32);
    const auto end = first + 56 * Get(56, 2);
    for (auto p = first; p < end; p += 56)
      if (Get(p, 4) == 0x6474e550) return Get(p + 8);
    throw std::runtime_error("missing PT_GNU_EH_FRAME");
  }
};

using Sources = std::array<string, 2>;

void CheckSizes(const Json& rows, const string& path) {
  Require(rows.size() == 2 && rows.at(0).at("size") == 16 && rows.at(1).at("size") == 8,
          path + ": " + rows.dump());
}

Sources ReadSources(const string& output, const Json& rows) {
  return {Source(output, rows.at(0)), Source(output, rows.at(1))};
}

struct Variants {
  Image full;
  Sources expected;
  Image stripped;
};

Variants LinkVariants(const Tools& tools, const string& prefix, bool big, bool indexed) {
  const string program = R"(.text
.global _start
.type _start,%function
_start:
.cfi_startproc
str x30,[sp,#-16]!
bl helper
ldr x30,[sp],#16
ret
.cfi_endproc
.size _start,.-_start
.balign 64
.type helper,%function
helper:
.cfi_startproc
add x0,x0,#7
ret
.cfi_endproc
)";
  Variants result{{{}, big}, {}, {{}, big}};
  for (const string variant : {"full", "zero", "stripped"}) {
    const auto path = prefix + "-" + variant;
    const auto source = program + (variant == "zero" ? ".size helper,0\n" : ".size helper,.-helper\n");
    Build("unwind", source, path, big, indexed, variant == "stripped");
    const auto rows = Export(tools, path, path + "-out", 0);
    CheckSizes(rows, path);
    const auto sources = ReadSources(path + "-out", rows);
    if (variant == "full") {
      result.expected = sources;
      result.full.bytes = cli_fixture::Read(path);
    } else {
      Require(sources == result.expected && rows.at(1).at("evidence") == "frame_range" &&
                  rows.at(1).at("symbol") == (variant == "zero" ? "helper" : ""),
              path + ": " + rows.dump());
      if (variant == "stripped") result.stripped.bytes = cli_fixture::Read(path);
    }
  }
  return result;
}

Json Inspect(const Tools& tools, const string& name, const string& tag, const Image& image, int status) {
  Write(name, image.bytes);
  return Export(tools, name, name + "-" + tag, status);
}

struct Mutation {
  const char* tag;
  uint64_t offset;
  uint64_t value;
  unsigned width = 4;
};

void Reject(const Tools& tools, const string& name, Image image, const Mutation& change) {
  image.Set(change.offset, change.value, change.width);
  const auto rows = Inspect(tools, name, change.tag, image, 3);
  Require(rows.empty(), name + "-" + change.tag + ": " + rows.dump());
}

void Unresolved(const Tools& tools, const string& name, const string& tag, const Image& image) {
  const auto rows = Inspect(tools, name, tag, image, 3);
  Require(rows.size() == 1 && rows.at(0).at("refused") == "unresolved_call_target",
          name + "-" + tag + ": " + rows.dump());
}

void PlainFrames(const Tools& tools, const string& name, const Image& raw) {
  const auto strings = raw.Get(raw.Get(40) + 64 * raw.Get(62, 2) + 24);
  const auto section = raw.Section([&](uint64_t p) {
    constexpr string_view label(".eh_frame\0", 10);
    return string_view(raw.bytes).substr(strings + raw.Get(p, 4)).starts_with(label);
  });
  const auto start = raw.Get(section + 24);
  const auto size = raw.Get(section + 32);
  const auto first = start + 4 + raw.Get(start, 4);
  const auto last = first + 4 + raw.Get(first, 4);
  Require(last + 4 + raw.Get(last, 4) <= start + size && start + size <= raw.bytes.size(),
          name + ": frame record exceeds section");
  const Mutation changes[]{
      {"plain-flags", section + 8, 3, 8},
      {"plain-short", section + 32, last - start + 8, 8},
      {"plain-broken", last + 4, 1},
      {"plain-early-end", last, 0},
  };
  for (const auto& change : changes) Reject(tools, name, raw, change);

  // A clean terminator preserves the first frame but removes its callee.
  auto terminated = raw;
  std::fill(terminated.bytes.begin() + last, terminated.bytes.begin() + start + size, '\0');
  Unresolved(tools, name, "plain-terminator", terminated);
  for (bool bare : {true, false}) {
    auto image = raw;
    if (bare)
      image.RemoveSections();
    else
      image.Set(section, 0);
    const auto rows = Inspect(tools, name, bare ? "no-metadata" : "unnamed", image, 0);
    CheckSizes(rows, name);
    Require(rows.at(0).at("evidence") == "entry" && rows.at(1).at("evidence") == "direct_call",
            name + ": " + rows.dump());
  }
}

void IndexedFrames(const Tools& tools, const string& name, const Variants& variants) {
  const auto& indexed = variants.stripped;
  auto raw = indexed;
  raw.RemoveSections();
  const auto rows = Inspect(tools, name, "out", raw, 0);
  CheckSizes(rows, name);
  Require(rows.at(0).at("evidence") == "frame_range" && rows.at(1).at("evidence") == "frame_range" &&
              ReadSources(name + "-out", rows) == variants.expected,
          name + ": " + rows.dump());

  const auto table = raw.FrameTable();
  const auto start = raw.Relative(table + 4, table + 4);
  const auto section = indexed.Section([&](uint64_t p) { return indexed.Get(p + 24) == start; });
  const auto second = raw.Relative(table, table + 24);
  Reject(tools, name, indexed, {"index-outside-section", section + 32, second - start, 8});
  Reject(tools, name, indexed, {"invalid-index", table + 8, 0xffffffff});

  // A broken record or mismatched lookup key must invalidate the whole index.
  const auto frame = raw.Relative(table, table + 16);
  const Mutation changes[]{
      {"count", table + 8, 0xffffffff},
      {"pointer", table + 16, raw.Get(table + 16, 4) + 4},
      {"start", table + 20, raw.Get(table + 20, 4) + 4},
      {"link", frame + 4, 0xfffffffc},
      {"length", frame, 0xfffffffc},
  };
  for (const auto& change : changes) Reject(tools, name, raw, change);

  // Neither the header nor the common information entry can serve as code.
  for (bool header : {true, false}) {
    const auto target = header ? table : start;
    auto alias = raw;
    alias.SetRelative(table + 20, table, target);
    alias.SetRelative(second + 8, second + 8, target);
    Unresolved(tools, name, header ? "header-alias" : "cie-alias", alias);
  }

  auto conflict = variants.full;
  conflict.Set(frame + 12, 12);
  const auto refused = Inspect(tools, name, "conflict", conflict, 3);
  Require(refused.at(0).at("refused") == "function_range" && refused.at(1).contains("source"),
          name + ": " + refused.dump());
  // Retain the conflicting frame when invalidating the index to test symbol fallback.
  conflict.Set(table + 8, 0xffffffff);
  CheckSizes(Inspect(tools, name, "fallback", conflict, 0), name);
}

void KeyFrames(const Tools& tools, const string& stem, bool big) {
  const auto service = stem + "-resumption";
  Build(service, R"(.text
.global _start
_start:
.cfi_startproc
mov x19,x0
svc #0
mov x0,x19
hvc #7
smc #5
svc #37
bl helper
ret
.cfi_endproc
helper:
ret
)", service, big, true, true);
  const auto rows = Inspect(tools, service, "mixed", Image{cli_fixture::Read(service), big}, 3);
  Require(rows.size() == 1, rows.dump());
  const auto& item = rows.at(0);
  const auto& view = item.at("reading");
  Require(item.at("recovery_level") == "partial" && !item.contains("open_adapter") &&
          !item.contains("source") && !view.at("executable") && view.at("calls").size() == 1 &&
          view.at("environment_boundary").at("state") == "unconstrained", item.dump());
  const auto fragment = cli_fixture::Read(std::filesystem::path(service + "-mixed") /
                                           view.at("path").get<string>());
  const auto first_request = fragment.find("normal_resume_of(supervisor_call, s, immediate=0, pc=+4)");
  const auto hypervisor = fragment.find("normal_resume_of(hypervisor_call, s, immediate=7, pc=+12)");
  const auto monitor = fragment.find("normal_resume_of(monitor_call, s, immediate=5, pc=+16)");
  const auto last_request = fragment.find("normal_resume_of(supervisor_call, s, immediate=37, pc=+20)");
  Require(fragment.find("next instruction") < first_request && first_request < hypervisor &&
          hypervisor < monitor && monitor < last_request && last_request < fragment.find("normal_return_of(") &&
          fragment.find("normal_return_of(") != string::npos, fragment);

  const auto name = stem + "-key";
  Build(name, R"(.text
.global _start
_start:
.cfi_startproc
.cfi_b_key_frame
add x0,x0,#9
ret
.cfi_endproc
)", name, big, true, true);
  Image image{cli_fixture::Read(name), big};
  const auto table = image.FrameTable();
  const auto cie = image.Relative(table + 4, table + 4);
  Require(image.bytes.substr(cie + 9, 3) == "zRB", "expected a key B frame");
  auto check = [&](const Image& input, const string& tag) {
    const auto rows = Inspect(tools, name, tag, input, 0);
    Require(rows.size() == 1 && rows.at(0).at("size") == 8 &&
            rows.at(0).at("evidence") == "frame_range" && rows.at(0).contains("source"),
            tag + ": " + rows.dump());
  };
  check(image, "indexed");
  auto raw = image;
  raw.RemoveSections();
  check(raw, "bare");
  std::swap(raw.bytes.at(cie + 10), raw.bytes.at(cie + 11));
  check(raw, "leading-marker");
  Reject(tools, name, image, {"unknown-marker", cie + 11, 'X', 1});
  Reject(tools, name, image, {"duplicate-marker", cie + 12, 'B', 1});
  Reject(tools, name, image, {"bad-payload-size", cie + 16, 2, 1});
  Reject(tools, name, image, {"wrong-pc-format", cie + 17, 0x1c, 1});
  Reject(tools, name, image, {"key-alternate-column", cie + 15, 9, 1});

  const auto language = stem + "-language-column";
  Build(language, SiteProgram({"frame_pair", {4, 4, 16, 0}, invalid}), language, big, true, true);
  const Image plain{cli_fixture::Read(language), big};
  const auto pointer = plain.FrameTable() + 4;
  const auto format = plain.Relative(pointer, pointer);
  Require(plain.bytes.substr(format + 9, 4) == "zPLR" && plain.Get(format + 16, 1) == 30, language);
  Reject(tools, language, plain, {"alternate-column", format + 16, 11, 1});

  // Without symbols, the CIE/FDE alone must establish the code extent,
  // even though the language-specific unwind action is not proved.
  for (const string kind : {"key_b", "key_b_wide"}) {
    const auto path = stem + "-" + kind;
    Build(path, SiteProgram({kind, {4, 4, 16, 0}, invalid}), path, big, true, true);
    Image stripped{cli_fixture::Read(path), big};
    const auto rows = Inspect(tools, path, "stripped", stripped, 3);
    Require(rows.size() == 1 && rows.at(0).at("evidence") == "frame_range" &&
            rows.at(0).at("size") == 24 && !rows.at(0).contains("source"), rows.dump());
    const auto& root = rows.at(0);
    const auto& reading = root.at("reading");
    Require(root.at("recovery_level") == "partial" && !root.contains("open_adapter") &&
            !root.contains("checked_return") && root.at("call_summary").at("open_control") &&
            root.at("source_recovery").at("representation") == "fragment" &&
            !reading.at("executable") && reading.at("calls").size() == 1 &&
            reading.at("exception_boundary").at("on_throw_or_fault") == "stop", root.dump());
    const auto text = cli_fixture::Read(std::filesystem::path(path + "-stripped") /
                                        reading.at("path").get<string>());
    Require(text.find("Partial normal paths only") < text.find("normal_return_of(") &&
            text.find("normal_return_of(") < text.find("return_to(") &&
            text.find("return_to(") != string::npos, text);
    const auto header = stripped.FrameTable();
    const auto common = stripped.Relative(header + 4, header + 4);
    const auto frame = stripped.Relative(header, header + 16);
    const bool wide = kind == "key_b_wide";
    Require(stripped.bytes.substr(common + 9, 5) == "zPLRB" &&
            stripped.Get(frame + 16, 1) == (wide ? 8 : 4), "unexpected pointer encoding");
    Reject(tools, path, stripped, {"bad-personality", common + 19, wide ? 0x1bu : 0x1cu, 1});
    Reject(tools, path, stripped, {"bad-table", frame + 16, wide ? 4u : 8u, 1});
  }
}

void PersonalitySlots(const Tools& tools, bool big) {
  const string stem = big ? "personality-be" : "personality-le";
  const string library = stem + ".so";
  const auto link = [&](const string& path, const string& program, bool consumer) {
    Write(path + ".S", program);
    RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
                "-c", path + ".S", "-o", path + ".o"});
    std::vector<string> args{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-soname",
                             path, path + ".o", "-o", path};
    if (consumer) args.push_back(library);
    RunChecked(args);
  };
  for (const string kind : {"function", "untyped", "object", "offset", "local", "exported"}) {
    auto program = SiteProgram({"indirect_slot", {4, 4, 16, 0}, invalid});
    if (kind == "exported") {
      program += ".global __gxx_personality_v0\n";
    } else if (kind != "local") {
      const string declaration = kind == "untyped" ? "" : kind == "object" ?
          ".type routine,%object\n" : ".type routine,%function\n";
      const string pointer = ".xword __gxx_personality_v0";
      program.replace(program.find(pointer), pointer.size(), ".weak routine\n" + declaration +
                      ".xword routine" + (kind == "offset" ? "+8" : ""));
    }
    link(library, program, false);
    if (kind == "function")
      link(stem, ".text\n.global invoke\n.type invoke,%function\ninvoke: b _start\n.size invoke,.-invoke\n", true);
    const auto out = stem + "-" + kind;
    const auto rows = Export(tools, library, out, 3);
    const auto& reading = rows.at(0).at("reading");
    const auto& boundary = reading.at("exception_boundary");
    const auto& layout = boundary.at("candidate_layout");
    Require(!layout.at("verified") && !boundary.contains("selection") &&
            layout.contains("personality_slot_va"), layout.dump());
    const auto text = cli_fixture::Read(std::filesystem::path(out) / reading.at("path").get<string>());
    if (kind == "offset" || kind == "object") {
      Require(!layout.contains("slot_import") && !layout.contains("untyped_import") &&
              !layout.contains("slot_definition") && !layout.contains("initial_code_slot") &&
              text.find("routine") == string::npos, layout.dump());
    } else {
      const auto& slot = layout.at(kind == "local" ? "initial_code_slot" :
                                  kind == "exported" ? "slot_definition" :
                                  kind == "untyped" ? "untyped_import" : "slot_import");
      Require(slot.at("slot_va") == layout.at("personality_slot_va") && !slot.at("value_known") &&
              text.find("Personality") != string::npos, text);
      if (kind == "local") {
        Require(slot.at("linked_target_va") == rows.at(2).at("va"), slot.dump());
      } else if (kind == "exported") {
        Require(slot.at("definition_va") == rows.at(2).at("va") &&
                slot.at("name") == "__gxx_personality_v0", slot.dump());
      } else {
        Require(slot.at("weak") && slot.at("name") == "routine" &&
                text.find("routine") != string::npos, slot.dump());
      }
    }
    if (kind == "function") {
      const auto dir = out + "-provider";
      RunChecked({tools.engine, "d", stem, "--json", "-o", dir, "--elf-provider", library}, 3);
      const auto manifest = Json::parse(cli_fixture::Read(dir + "/manifest.json"));
      const auto& view = manifest.at("provider_sources").at(0).at("readings").at(0);
      Require(view.at("exception_boundary").at("candidate_layout") == layout &&
              view.at("exception_boundary").at("frame_rows") == boundary.at("frame_rows") &&
              cli_fixture::Read(dir + "/" + view.at("path").get<string>()).find("routine") != string::npos,
              view.dump());
    }
  }
  // Only the frame pointer and a call in its landing path use the provider.
  // An addend invalidates the former without disturbing the latter.
  link(library, ".text\n.global dispatch,finish\n.type dispatch,%function\n"
                "dispatch: ret\n.size dispatch,.-dispatch\n.type finish,%function\n"
                "finish: ret\n.size finish,.-finish\n", false);
  for (bool offset : {false, true}) {
    auto program = SiteProgram({"indirect_last", {4, 4, 16, 0}, invalid});
    program.replace(program.rfind("bl helper"), 9, "bl finish");
    const string pointer = ".xword __gxx_personality_v0";
    program.replace(program.find(pointer), pointer.size(), offset ? ".xword dispatch+8" : ".xword dispatch");
    link(stem, program, true);
    const auto dir = stem + (offset ? "-addend" : "-joined");
    RunChecked({tools.engine, "d", stem, "--json", "-o", dir, "--elf-provider", library});
    const auto manifest = Json::parse(cli_fixture::Read(dir + "/manifest.json"));
    const auto& owner = manifest.at("entries").at(0);
    Require(owner.at("refused") == "unverified_exception_table" &&
            !owner.at("semantic_verification").at("strict"), owner.dump());
    const auto& boundary = owner.at("reading").at("exception_boundary");
    const auto& layout = boundary.at("candidate_layout");
    const auto& call = boundary.at("candidate_handlers").at("calls").at(0);
    const auto& groups = manifest.at("provider_links");
    Require(groups.size() == (offset ? 1u : 2u) && !layout.at("verified") &&
            !boundary.contains("selection") && layout.contains("slot_import") != offset, boundary.dump());
    for (const auto& group : groups) {
      Require(!group.at("binding_verified") && group.at("sites").empty() &&
              group.at("references").size() == 1, group.dump());
      const bool frame = group.contains("personality_uses");
      const auto& slot = frame ? layout.at("slot_import") : call.at("link_symbol");
      const auto& uses = group.at(frame ? "personality_uses" : "landing_sites");
      const auto& use = uses.at(0);
      Require(uses.size() == 1 && group.at("import_index") == slot.at("index") &&
              use.at("function") == 0 && use.at("slot_va") == slot.at("slot_va"), group.dump());
      if (frame)
        Require(!use.contains("byte_offset") && !use.contains("kind") &&
                use.at("requires_bias_multiple_of") == 1 && slot.at("name") == "dispatch", group.dump());
      else
        Require(use.at("byte_offset") == 16 && use.at("kind") == "call" &&
                use.at("evidence") == "procedure_linkage_table" && slot.at("name") == "finish", group.dump());
    }
  }
  // An imported type behind a slot must retain its own symbol when the
  // shared object is projected through a consumer with a different module.
  auto program = SiteProgram({"indirect_slot", {}, invalid});
  program.resize(program.find(".section .gcc_except_table"));
  program += R"asm(.weak type_record
.type type_record,%object
.Ltype_slot: .xword type_record
.section .gcc_except_table,"a",%progbits
.Ltable: .byte 255,155
.uleb128 .Ltypes-.Lpayload
.Lpayload: .byte 1,4,4,4,16,1,127,0
.word .Ltype_slot - .
.Ltypes: .byte 1,0
)asm";
  link(library, program, false);
  const auto consumer = stem + "-spec-client";
  link(consumer, ".text\n.global caller\n.type caller,%function\ncaller: b _start\n.size caller,.-caller\n", true);
  const auto rows = Export(tools, library, stem + "-spec", 3);
  const auto& boundary = rows.at(0).at("reading").at("exception_boundary");
  const auto& entries = boundary.at("specification_entries");
  const auto& symbol = entries.at(0).at("slot_import");
  Require(entries.size() == 2 && symbol.at("name") == "type_record" && symbol.at("weak") &&
          entries.at(0).at("slot_va") != boundary.at("candidate_layout").at("personality_slot_va") &&
          !boundary.contains("selection"), boundary.dump());
  const auto dir = stem + "-spec-provider";
  RunChecked({tools.engine, "d", consumer, "--json", "-o", dir, "--elf-provider", library}, 3);
  const auto manifest = Json::parse(cli_fixture::Read(dir + "/manifest.json"));
  const auto& view = manifest.at("provider_sources").at(0).at("readings").at(0);
  Require(view.at("exception_boundary").at("specification_entries") == entries &&
          !view.at("exception_boundary").contains("selection") &&
          cli_fixture::Read(dir + "/" + view.at("path").get<string>()).find("type_record") != string::npos,
          view.dump());
}

void SharedHandlerActions(const Tools& tools, bool big) {
  const string stem = big ? "actions-be" : "actions-le";
  for (const string kind : {"import", "definition", "initial", "function", "offset"}) {
    const auto path = stem + "-" + kind;
    auto program = SiteProgram({"indirect_last", {}, invalid});
    program.resize(program.find(".section .gcc_except_table"));
    if (kind == "definition" || kind == "initial")
      program += ".type descriptor,%object\ndescriptor: .xword 0\n.size descriptor,8\n" +
                 string(kind == "definition" ? ".global descriptor\n" : "");
    else
      program += kind == "function" ? ".type descriptor,%function\n" : ".type descriptor,%object\n";
    // The ordinary call tries the type slot before the catch-all. A call
    // on the landing path starts directly at the shared catch-all.
    program += ".Ltype: .xword descriptor" + string(kind == "offset" ? "+8" : "") + R"asm(
.section .gcc_except_table,"a",%progbits
.Ltable: .byte 255,155
.uleb128 .Lend-.Lstart
.Lstart: .byte 1,8,4,4,16,1,16,4,16,3
.byte 1,1,2,0
.word 0
.word .Ltype - .
.Lend:
)asm";
    Write(path + ".S", program);
    RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
                "-c", path + ".S", "-o", path + ".o"});
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", path + ".o", "-o", path});
    const auto rows = Export(tools, path, path + "-out", 3);
    const auto& view = rows.at(0).at("reading");
    const auto& boundary = view.at("exception_boundary");
    const auto& actions = boundary.at("actions");
    const auto& entry = view.at("calls").at(0).at("candidate_exception_route");
    const auto& nested = boundary.at("candidate_handlers").at("calls").at(0).at("candidate_exception_route");
    const auto& typed = actions.at(1);
    Require(actions.size() == 2 && entry.at("action_head") == typed.at("id") &&
            typed.at("kind") == "type_slot" && typed.at("selector") == 1 &&
            typed.at("next") == nested.at("action_head") && typed.at("next") == actions.at(0).at("id") &&
            actions.at(0).at("kind") == "catch_all" && actions.at(0).at("selector") == 2 &&
            !actions.at(0).contains("next") && !boundary.contains("selection"), boundary.dump());
    const auto text = cli_fixture::Read(std::filesystem::path(path + "-out") / view.at("path").get<string>());
    Require(typed.contains("slot_import") == (kind == "import") &&
            typed.contains("object_definition") == (kind == "definition") &&
            typed.contains("initial_data_va") == (kind == "initial") &&
            (text.find("descriptor") != string::npos) == (kind == "import" || kind == "definition") &&
            text.find("next #1") != string::npos, typed.dump() + text);
  }
}

void AlternateReturnColumn(const Tools& tools, const string& name, bool big) {
  Write(name + ".S", R"(.text
.global caller
.type caller,%function
caller:
blr x2
.size caller,.-caller
nop
nop
.cfi_startproc
.cfi_return_column 12
add x0,x0,#1
ret x12
.cfi_endproc
)");
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", name + ".S", "-o", name + ".o"});
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "--eh-frame-hdr",
              "-shared", "-s", "-o", name, name + ".o"});
  const Image raw{cli_fixture::Read(name), big};
  const auto header = raw.FrameTable();
  const auto common = raw.Relative(header + 4, header + 4);
  Require(raw.bytes.substr(common + 9, 2) == "zR" && raw.Get(common + 14, 1) == 12, name);
  for (unsigned column : {0u, 12u, 29u, 31u, 128u}) {
    auto image = raw;
    image.Set(common + 14, column, 1);
    const auto rows = Inspect(tools, name, "column-" + std::to_string(column), image, 3);
    Require(rows.at(0).at("refused") == "fallthrough_outside", rows.dump());
    if (column >= 31) {
      Require(rows.size() == 1 && !rows.at(0).contains("extent_handoff"), rows.dump());
      continue;
    }
    Require(rows.size() == 2 && rows.at(1).at("evidence") == "frame_range" &&
            rows.at(1).at("size") == 8 && rows.at(1).at("refused") == "nonstandard_return" &&
            !rows.at(1).contains("source") &&
            rows.at(0).at("extent_handoff").at("inert_span").at("instructions") == 2, rows.dump());
  }
}

void FrameRanges(const Tools& tools, bool big) {
  const string name = big ? "frame-be" : "frame-le";
  AlternateReturnColumn(tools, name + "-column", big);
  KeyFrames(tools, name, big);
  PlainFrames(tools, name, LinkVariants(tools, name + "-plain", big, false).stripped);
  IndexedFrames(tools, name, LinkVariants(tools, name, big, true));
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: native_call_unwind_ranges_test abcd");
  const Tools tools{std::filesystem::absolute(argv[1]).string(), {}, {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) SharedHandlerActions(tools, big);
  for (bool big : {false, true}) PersonalitySlots(tools, big);
  for (bool big : {false, true}) FrameRanges(tools, big);
  for (bool big : {false, true}) ExceptionSites(tools, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

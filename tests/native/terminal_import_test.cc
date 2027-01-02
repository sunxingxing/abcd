// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

enum class SideExit { kNone, kRegister, kDisabled, kTaken };

struct Case {
  string symbol;
  string provider = "libc.so", version = "LIBC";
  bool weak = false, branch = false, resume = false, bti = false, expected = false;
  bool handlers = false;
  bool landing = false;
  SideExit side = SideExit::kNone;
  int jump_count = 1;
  bool sibling = false;
  bool addresses = false;
  bool adjacent = false;
  bool interior = false;
  bool service = false;
};

void Check(const Case& test, const string& cli, const string& clang, const string& linker) {
  cli_fixture::Workspace workspace;
  const auto assemble = [&](const string& name, const string& body) {
    std::ofstream(name + ".s") << ".text\n" << body << '\n';
    RunChecked({"ccache", clang, "--target=aarch64-linux-gnu", "-c", name + ".s", "-o", name + ".o"});
  };
  // Even a provider that violates the ABI must not result in a strict claim.
  const auto& symbol = test.symbol;
  assemble("provider", ".global " + symbol + "\n.type " + symbol + ",%function\n" + symbol +
                       ":\nret\n.size " + symbol + ",.-" + symbol);
  std::ofstream("exports") << test.version << " { global: " << symbol << "; };\n";
  RunChecked({linker, "-shared", "provider.o", "-soname", test.provider,
              "--version-script=exports", "-o", "provider.so"});
  const string frame = test.handlers ?
      ".cfi_startproc\n.cfi_personality 0x1b,action\n.cfi_lsda 0x1b,.Ltable\n" : "";
  const string table = test.handlers ?
      string(".cfi_endproc\n.protected action\n.section .gcc_except_table,\"a\",%progbits\n"
             ".Ltable: .byte 255,255,1,4,0,4,") + (test.landing ? "8,0\n" : "0,0\n") : "";
  string side;
  int side_bytes = 0;
  const int base = (test.bti ? 4 : 0) + (test.addresses ? 16 : 0) + (test.service ? 8 : 0);
  Json jumps = Json::array();
  switch (test.side) {
    case SideExit::kNone: break;
    case SideExit::kRegister:
      for (int i = 0; i < test.jump_count; ++i) {
        side += i % 2 ? "cbnz w5,3f\nbr x16\n3:\n" : "cbz x1,4f\nbr x7\n4:\n";
        jumps.push_back({{"byte_offset", base + side_bytes + 4}, {"target_register", i % 2 ? 16 : 7}});
        side_bytes += 8;
      }
      break;
    case SideExit::kDisabled:
      side = "cbz x2,5f\n.inst 0xd503245f\n5:\n";
      side_bytes = 8;
      break;
    case SideExit::kTaken:
      side = test.interior ? "cbz x2,.+12\n" : "cbz x2,.+8\n";
      side_bytes = 4;
      break;
  }
  assemble("caller", ".global action\n.type action,%function\n" +
                     (test.weak ? ".weak " + symbol + "\n" : "") + "action:\n" +
                     frame + (test.bti ? ".inst 0xd503245f\n" : "") +
                     (test.service ? "svc #17\nmov x3,x1\n" : "") +
                     (test.addresses ? "ldr w8,[x0]\nstr w8,[x0,#4]\nldrh w9,[x1,#2]\nldr x10,[x2,x3,lsl #3]\n" : "") + side +
                     (test.landing ? "blr x3\nb 2f\nret\n2:\n" : "") +
                     (test.sibling ? "b 2f\n1: bl observer\nret\n2: cbz w0,1b\n" : "") +
                     (test.branch ? "cbnz w0,1f\nret\n1:\n" : "") + "bl " + symbol +
                     (test.resume ? "\nbrk #1" : "") + "\n.size action,.-action\n" + table +
                     (test.adjacent ? ".global next\n.type next,%function\nnext: mov x0,x1\nret\n.size next,.-next\n" : ""));
  RunChecked({linker, "-shared", "caller.o", "provider.so", "-o", "caller.so"});
  std::vector<string> args{cli, "d", "caller.so", "-o", "out", "--json"};
  if (test.side == SideExit::kDisabled) args.insert(args.end(), {"--target-profile", "arm64"});
  const auto result = cli_fixture::RunSeparate(args);
  Require(result.status == 0 || result.status == 3, result.output + result.error);
  const auto entries = Json::parse(Read("out/manifest.json")).at("entries");
  Require(entries.size() == (test.adjacent ? 2 : 1), entries.dump());
  const auto& row = entries.at(0);
  const auto conditional = row.value("conditional_reading", Json::object());
  const bool partial = test.handlers || side_bytes || test.service;
  Require(!row.contains("source") && conditional.contains("requires_no_normal_return") == test.expected,
          row.dump());
  if (test.addresses) {
    Require(conditional.contains("entry_bases"), row.dump());
    const auto& bases = conditional.at("entry_bases");
    Require(bases.size() == 3 && bases.at(0).at("register") == 0 &&
            bases.at(0).at("members") == Json::array({
                {{"displacement", 0}, {"bits", 32}, {"read", true}, {"write", false}},
                {{"displacement", 4}, {"bits", 32}, {"read", false}, {"write", true}}}) &&
            bases.at(1).at("register") == 1 && bases.at(1).at("fixed_access").at("displacement") == 2 &&
            bases.at(1).at("fixed_access").at("bits") == 16 &&
            bases.at(1).at("fixed_access").at("uses") == Json{{"zero_to_32", true}} &&
            bases.at(2).at("register") == 2 &&
            bases.at(2).at("indexed") && bases.at(2).at("strides_bytes") == Json::array({8}) &&
            !row.contains("address_inputs") &&
            (!row.contains("call_summary") || !row.at("call_summary").contains("entry_bases")), row.dump());
    if (!test.bti) Require(row.at("reading").at("entry_bases") == bases, row.dump());
    else Require(!row.contains("reading") || !row.at("reading").contains("entry_bases"), row.dump());
  } else {
    Require(!conditional.contains("entry_bases"), row.dump());
  }
  if (test.bti) {
    Require(!conditional.at("observed_extensions").empty() && row.at("refused") == "requires_bti" &&
            conditional.at("fragment") == (!test.expected || partial), row.dump());
    const auto& verification = row.at("semantic_verification");
    const auto& retry = verification.at("extension_retry");
    Require(verification.at("feature_disabled") == true && retry.at("feature_disabled") == false &&
            retry.at("refused") == "fallthrough_outside", row.dump());
  }
  if (!test.expected) {
    if (test.bti) Require(conditional.contains("exception_boundary") == test.handlers, row.dump());
    return;
  }
  const int offset = (test.branch ? 8 : 0) + base + (test.landing ? 12 : 0) +
                     (test.sibling ? 16 : 0) + side_bytes;
  if (!test.bti) {
    const auto& reading = row.at("reading");
    const auto original = Read("out/" + reading.at("path").get<string>());
    Require(((test.side == SideExit::kDisabled && row.at("refused") == "requires_bti") || row.at("refused") ==
                (test.side == SideExit::kTaken ? "external_target" : "fallthrough_outside")) &&
            reading.at("incomplete_before") == offset + 4 &&
            original.find("incomplete_before(" + std::to_string(offset + 4) + ")") != string::npos &&
            original.find("unexpected_normal_return") == string::npos,
            row.dump());
    for (const auto* key : {"jump_boundaries", "instruction_boundaries"})
      Require(reading.value(key, Json::array()) == conditional.value(key, Json::array()), row.dump());
  }
  Require(conditional.contains("exception_boundary") == test.handlers, row.dump());
  if (test.handlers) {
    Require(row.at("recovery_level") == "partial", row.dump());
    const auto& boundary = conditional.at("exception_boundary");
    Require(boundary.at("scope") == "normal_paths_only" && boundary.at("handlers") == "not_projected" &&
            boundary.at("on_throw_or_fault") == "stop", row.dump());
    if (!test.bti) Require(row.at("reading").contains("exception_boundary"), row.dump());
  }
  Require(conditional.at("fragment") == partial && conditional.at("executable") == false &&
          conditional.at("requires_no_normal_return") == Json{{"byte_offset", offset}, {"binding_verified", false}},
          conditional.dump());
  const auto text = Read("out/" + conditional.at("path").get<string>());
  Require((text.find("Exception handlers are not projected") != string::npos) == test.handlers, text);
  const auto stop = text.find("unexpected_normal_return");
  if (test.service) {
    Require(row.at("recovery_level") == "partial" &&
            conditional.at("environment_boundary").at("state") == "unconstrained" &&
            text.find("supervisor_call") < stop && text.find("unconstrained state") != string::npos, text);
    if (!test.bti)
      Require(row.at("reading").at("environment_boundary") == conditional.at("environment_boundary"), row.dump());
  }
  if (test.sibling) {
    // The earlier physical block is emitted after the edited reply.
    const auto note = text.find("site=+4); // declared import \"observer\"");
    Require(note != string::npos && stop < note, text);
  }
  Require(conditional.value("jump_boundaries", Json::array()) == jumps, row.dump());
  if (side_bytes)
    Require(row.at("recovery_level") == "partial" && conditional.at("continuation") == "bounded_paths",
            row.dump());
  std::size_t cursor = 0;
  for (const auto& jump : jumps) {
    cursor = text.find("incomplete_before(" + jump.at("byte_offset").dump() + ")", cursor);
    Require(cursor != string::npos, text);
    ++cursor;
  }
  if (test.side == SideExit::kDisabled)
    Require(text.find("incomplete_before(4)") != string::npos &&
            conditional.at("instruction_boundaries").at(0).at("reason") == "requires_bti", row.dump());
  if (test.side == SideExit::kTaken) {
    const int displacement = test.interior ? 12 : 8;
    const auto& reading = row.at("reading");
    const auto& boundary = conditional.at("instruction_boundaries").at(0);
    Require(text.find("incomplete_taken_edge(0, " + std::to_string(displacement) + ")") != string::npos &&
            boundary.at("taken_displacement") == displacement &&
            boundary == reading.at("instruction_boundaries").at(0) &&
            boundary.contains("taken_location") == test.adjacent &&
            reading.contains("resume_location") == test.adjacent &&
            !conditional.contains("resume_location"), row.dump());
    if (test.adjacent) {
      const auto& next = entries.at(1);
      const auto landing = [&](int offset) {
        return Json{{"function", next.at("id")}, {"byte_offset", offset}, {"scope", "physical_only"},
                    {"linked_target_va", next.at("va").get<std::uint64_t>() + offset}};
      };
      Require(next.at("symbol") == "next" && reading.at("resume_location") == landing(0) &&
              boundary.at("taken_location") == landing(displacement - 8), entries.dump());
    }
  }
  Require((side_bytes || text.find("incomplete_before") == string::npos) &&
          text.find("incomplete_before(" + std::to_string(offset + 4) + ")") == string::npos &&
          stop != string::npos &&
          text.find("unexpected_normal_return", stop + 1) == string::npos &&
          text.find("normal_return_of") < stop &&
          (text.find("return_to(") != string::npos) == (test.branch || test.sibling), text);
}
void CheckSlot(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  const auto assemble = [&](const string& name, const string& body) {
    std::ofstream(name + ".s") << ".text\n" << body;
    RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
                "-c", name + ".s", "-o", name + ".o"});
  };
  // These definitions deliberately return. A relocation cannot bind the loaded word.
  assemble("provider", ".global abort,observer,exit\n.type abort,%function\n.type observer,%function\n"
                       ".type exit,%function\nabort: ret\nobserver: ret\nexit: ret\n");
  std::ofstream("exports") << "LIBC { global: abort; observer; exit; };\n";
  RunChecked({linker, "-shared", "provider.o", "-soname", "libc.so",
              "--version-script=exports", "-o", "provider.so"});
  const auto load = [](string symbol) {
    return "adrp x11,:got:" + symbol + "\nldr x19,[x11,:got_lo12:" + symbol + "]\n";
  };
  string code = ".weak exit\n";
  const auto emit = [&](string name, string body) {
    code += ".global " + name + "\n.type " + name + ",%function\n" + name + ":\n" +
            body + "\n.size " + name + ",.-" + name + "\n";
  };
  emit("via_slot", load("abort") + "mov x11,x0\nblr x19");
  emit("via_copy", "cbz x1,1f\nret\n1: " + load("abort") + "mov x8,x19\nblr x8");
  emit("ordinary", load("observer") + "blr x19");
  emit("weak_import", load("exit") + "blr x19");
  emit("overwritten", load("abort") + "mov x19,x0\nblr x19");
  emit("after_reply", load("abort") + "blr x1\nblr x19");
  emit("resumes", load("abort") + "blr x19\nret");
  emit("indexed", "adrp x11,:got:abort\nadd x11,x11,x1\nldr x19,[x11,:got_lo12:abort]\nblr x19");
  assemble("caller", code);
  RunChecked({linker, "-shared", "caller.o", "provider.so", "-o", "caller.so"});
  const auto result = cli_fixture::RunSeparate({cli, "d", "caller.so", "-o", "out", "--json"});
  Require(result.status == 0 || result.status == 3, result.output + result.error);
  const auto rows = Json::parse(Read("out/manifest.json")).at("entries");
  Require(rows.size() == 8, rows.dump());
  for (const auto& row : rows) {
    const bool copy = row.at("symbol") == "via_copy";
    const bool expected = copy || row.at("symbol") == "via_slot";
    const auto view = row.value("conditional_reading", Json::object());
    Require(!row.contains("source") && view.contains("requires_no_normal_return") == expected, row.dump());
    if (!expected) continue;
    const auto& call = row.at("call_summary").at("calls").back();
    const auto& slot = call.at("target_slot_import");
    const auto& condition = view.at("requires_no_normal_return");
    Require(!view.at("executable") && !condition.at("binding_verified") &&
            condition.at("byte_offset") == (copy ? 20 : 12) &&
            condition.at("requires_loaded_import") == slot && slot.at("name") == "abort" &&
            slot.at("requires_bias_multiple_of") == 4096 && !slot.at("value_known") &&
            call.at("implementation") == "unknown" && !call.contains("target_va") &&
            !call.contains("import") && call.at("target_load").at("byte_offset") == (copy ? 12 : 4), row.dump());
    const auto text = Read("out/" + view.at("path").get<string>());
    const auto original = Read("out/" + row.at("reading").at("path").get<string>());
    Require(text.find("loaded word") != string::npos && text.find("unexpected_normal_return") != string::npos &&
            original.find("incomplete_before") != string::npos &&
            original.find("unexpected_normal_return") == string::npos, text);
  }
}

void CheckChains(const string& cli, const string& clang, const string& linker, bool imported) {
  cli_fixture::Workspace workspace;
  const auto assemble = [&](const string& stem) {
    RunChecked({"ccache", clang, "--target=aarch64-linux-gnu", "-c", stem + ".s", "-o", stem + ".o"});
  };
  std::ofstream("exports") << "LIBC { global: abort; exit; };\n";
  const string definition = ".global abort\n.type abort,%function\nabort: ret\n.size abort,.-abort\n"
                            ".global exit\n.type exit,%function\nexit: ret\n.size exit,.-exit\n";
  std::ofstream code("chain.s");
  const auto emit = [&](const string& name, const string& body) {
    code << ".type " << name << ",%function\n" << name << ":\n" << body
         << "\n.size " << name << ",.-" << name << "\n";
  };
  code << ".text\n.global root\n";
  emit("root", "bl step0");
  constexpr int depth = 800;
  for (int i = 0; i < depth; ++i)
    emit("step" + std::to_string(i), i + 1 == depth ? "cbz w1,1f\nmov x0,x3\n1: bl abort"
                                                   : "bl step" + std::to_string(i + 1));
  emit("shared", "bl step0");
  emit("register_entry", "adr x9,step0\nblr x9");
  emit("register_merge", "adr x11,step0\ncbz x1,1f\nadr x11,step0\n1: blr x11");
  emit("register_split", "adr x9,step0\ncbz x1,1f\nadr x9,step1\n1: blr x9");
  emit("register_changed", "adr x9,step0\nmov x9,x1\nblr x9");
  emit("register_saved", "adr x19,step0\nbl observer\nblr x19");
  emit("register_fresh", "bl observer\nadr x19,step0\nblr x19");
  code << ".global exposed, relay_export, returning_export, cyclic_export\n";
  emit("exposed_root", "bl exposed");
  emit("exposed", ".Lexposed:\ncbz x1,1f\nnop\n1: bl abort\nret");
  emit("direct_export_root", "bl .Lexposed");
  emit("via_interior", "bl .Lexposed+4");
  emit("relay_export", imported ? "b exposed" : "b .Lexposed");
  emit("relay_root", "bl relay_export");
  emit("internal_relay", "bl relay_export\nret");
  emit("internal_root", "bl internal_relay");
  emit("exposed_again", "bl exposed");
  // A longer path with no interposition assumption is preferable.
  emit("prefer_root", "bl prefer");
  emit("prefer", "bl exposed\nbl nested\nbl landing_end\nret");
  emit("tie_root", "bl tie");
  emit("tie", "bl first_choice\nbl second_choice\nret");
  // Reverse function order while keeping the caller's physical order.
  if (imported) emit("first_choice", "bl joined\nret");
  emit("second_choice", "bl joined\nret");
  if (!imported) emit("first_choice", "bl joined\nret");
  emit("returning_export", "cbz x1,1f\nbl abort\n1: ret");
  emit("cyclic_export", "bl cyclic_export\nret");
  emit("via_returning_export", "bl returning_export");
  emit("via_cyclic_export", "bl cyclic_export");
  emit("forward", "bl relay");
  emit("again", "bl relay");
  emit("relay", "b final_tail");
  // The ordinary call comes later in the file, but resumes at the branch
  // back to the sole tail transfer. The other path stops abruptly.
  emit("final_tail", "cbz w2,2f\nbrk #1\n1: b abort\n2: bl observer\nb 1b");
  emit("abrupt_root", "bl abrupt_side");
  emit("abrupt_side", "cbz w0,1f\nbrk #0\n1: bl abort");
  emit("joined_root", "bl joined");
  emit("joined", "cbz w1,1f\nmov w0,w1\n1: bl abort\ncbz w2,2f\nbl observer\nret\n2: ret");
  emit("loop_root", "bl loop");
  emit("loop", "1: cbz w1,1b\nnop\nbl abort\nret");
  emit("nested_root", "bl nested");
  emit("nested", "bl joined\nret");
  emit("callback_root", "bl callback");
  emit("callback_again", "bl callback");
  emit("callback", "cbz x2,1f\nblr x2\n1: bl abort");
  emit("callback_tail_root", "bl callback_tail");
  emit("callback_tail", "blr x30\nblr x9\nb abort");
  emit("callback_after_root", "bl callback_after");
  emit("callback_after", "mov x1,x2\nmov x3,x4\nbl abort\nblr x3\nret");
  emit("indirect_root", "bl indirect_after");
  emit("indirect_after", "nop\nmov x1,x2\nbl abort\nbr x9");
  emit("service_root", "bl service_after");
  emit("service_after", "mov x3,x4\nnop\nbl abort\nsvc #0\nret");
  emit("explicit_root", "bl explicit_after");
  emit("explicit_after", "mov x7,x30\nnop\nbl abort\nret x7");
  emit("mixed_root", "bl mixed_after");
  emit("mixed_after", "1: cbz w1,1b\nnop\nbl abort\ncbnz x0,2f\nbr x6\n2: svc #0\nret x2");
  emit("fallthrough_root", "bl fallthrough_after");
  emit("fallthrough_after", "nop\nmov x0,x1\nbl abort\nmov x1,x2");
  emit("disabled_root", "bl disabled_after");
  emit("disabled_after", "nop\nmov x0,x1\nbl abort\n.inst 0xd503245f");
  emit("outside_root", "bl outside_after");
  emit("outside_again", "bl outside_after");
  // Both successors of the last conditional leave the physical range.
  emit("outside_after", "cbz x1,1f\nnop\n1: bl abort\ncbnz x3,.+12");
  emit("cuts_root", "bl cuts_after");
  emit("cuts_after", "1: cbz x2,1b\nnop\nbl abort\ncbz x3,.+16\ncbnz x4,.+16\n.inst 0xd503245f");
  emit("disabled_before", "cbz x1,1f\n.inst 0xd503245f\n1: bl abort\nret");
  emit("outside_before", "cbnz x0,.+16\nnop\nbl abort\nret");
  emit("fallthrough_before", "cbz x0,1f\nnop\nbl abort\n1: nop");
  emit("cuts_before", "cbz x1,.+20\nnop\nbl abort\ncbnz x3,.+8");
  emit("service_before", "svc #0\nbl abort\nret");
  emit("service_bypass", "cbz x1,1f\nbl abort\nret\n1: svc #0\nbrk #0");
  emit("explicit_bypass", "cbz x1,1f\nbl abort\nret\n1: ret x4");
  emit("indirect_bypass", "cbz x1,1f\nbl abort\nret\n1: br x6");
  emit("callback_join_root", "bl callback_join");
  emit("callback_join", "cbz x7,1f\nblr x7\n1: bl abort\nret");
  emit("after_root", "bl after_observer");
  emit("after_observer", "bl observer\nnop\nbl abort\nret");
  emit("rejoin_root", "bl rejoin");
  emit("rejoin", "cbz w2,1f\nbl observer\n1: bl abort\ncbz w3,2f\nret\n2: b observer");
  emit("late_root", "bl late");
  emit("late", "bl ordinary\nbl joined\nret");
  emit("ordinary", "ret");
  // Reverse the first demand on a cycle with an independent witness.
  if (imported) emit("pair_root", "bl feedback_pair");
  emit("feedback_root", "bl feedback");
  emit("feedback", "bl feedback_pair\nbl joined\nret");
  if (!imported) emit("pair_root", "bl feedback_pair");
  emit("feedback_pair", "bl feedback\nret");
  emit("short_root", "bl shortest");
  emit("shortest", "bl step0\nbl joined\nret");
  emit("direct_root", "bl direct");
  emit("direct", "bl joined\nnop\nbl abort\nret");
  emit("earlier_root", "bl earlier");
  emit("earlier", "bl observer\nnop\nbl abort\ncbz x0,1f\nb observer\n1: blr x1");
  emit("early_reply", "bl observer\ncbz w2,1f\nbl abort\n1: ret");
  emit("separate", "cbz x2,1f\nbl abort\nret\n1: bl abort\nret");
  emit("separate_again", "bl separate");
  emit("split_root", "bl split");
  emit("split", "cbz x2,1f\nbl abort\nbl exit\nret\n1: b exit");
  emit("split_bypass", "cbz x3,2f\ncbz x2,1f\nbl abort\nret\n1: b exit\n2: ret");
  emit("via_split_bypass", "bl split_bypass");
  emit("nested_split", "cbz x2,1f\nbl separate\nret\n1: b two_tails");
  emit("branch_root", "bl nested_split");
  emit("branch_again", "bl nested_split");
  emit("branch_cycle", "cbz x0,1f\nb joined\n1: bl branch_cycle\nret");
  emit("via_branch_cycle", "bl branch_cycle");
  emit("branch_return", "cbz x0,1f\nb joined\n1: b ordinary");
  emit("via_branch_return", "bl branch_return");
  emit("later_root", "bl later");
  emit("later", "cbz x0,1f\nbl ordinary\ncbz x1,2f\nnop\n2: bl joined\nret\n1: b separate");
  emit("later_shared_root", "bl later_shared");
  emit("later_shared", "cbz x0,1f\ncbz x1,2f\nbl ordinary\nb 3f\n2: bl ordinary\n3: b joined\n1: b separate");
  emit("later_direct_root", "bl later_direct");
  emit("later_direct", "cbz x0,1f\nbl ordinary\nbl abort\nret\n1: b joined");
  emit("later_bypass_root", "bl later_bypass");
  emit("later_bypass", "cbz x0,1f\nbl ordinary\ncbz x1,2f\nbl joined\n2: ret\n1: b separate");
  emit("later_escape_root", "bl later_escape");
  emit("later_escape", "cbz x0,1f\nbl ordinary\nsvc #0\nbl joined\nret\n1: b separate");
  emit("later_cost_root", "bl later_cost");
  emit("later_cost", "cbz x0,1f\nbl step0\nbl short_path\nret\n1: b joined");
  emit("short_path", "bl abort\nret");
  emit("later_cycle_root", "bl later_cycle");
  emit("later_cycle", "cbz x0,1f\nbl ordinary\nbl later_cycle\nret\n1: b joined");
  emit("branch_guard", "cbz x0,1f\nb landing_end\n1: b exposed");
  emit("branch_guard_root", "bl branch_guard");
  constexpr unsigned counts[]{200, 201, 400, 800};
  for (unsigned count : counts) {
    const auto target = "fan" + std::to_string(count);
    emit("root_" + target, "bl " + target);
    string body;
    for (unsigned i = 1; i < count; ++i)
      body += "cmp x2,#" + std::to_string(i) + "\nb.ne 1f\nb abort\n1: ";
    emit(target, body + "b exit");
    const auto local = "local_" + target;
    emit("root_" + local, "bl " + local);
    body.clear();
    for (unsigned i = 1; i < count; ++i)
      body += "cmp x2,#" + std::to_string(i) + "\nb.ne 1f\nb joined\n1: ";
    emit(local, body + "b separate");
    const auto merging = "merging_" + target;
    emit("root_" + merging, "bl " + merging);
    body = "cbz x0,2f\n";
    for (unsigned i = 1; i < count; ++i)
      body += "cmp x2,#" + std::to_string(i) + "\nb.ne 1f\nbl ordinary\nb 3f\n1: ";
    emit(merging, body + "bl ordinary\n3: b joined\n2: b separate");
  }
  emit("callback_bypass", "cbz x0,1f\nbl abort\nret\n1: blr x3");
  emit("callback_exit", "bl observer\nblr x2");
  emit("callback_escape", "blr x2\ncbz x1,1f\nret\n1: bl abort");
  emit("callback_split", "cbz x1,1f\nblr x2\nret\n1: bl abort");
  emit("bypass", "cbz w1,1f\nbl abort\n1: ret");
  emit("alternate", "cbz w1,1f\nbl abort\nret\n1: bl observer\nret");
  emit("escape", "cbz w1,1f\nbl abort\nret\n1: b observer");
  emit("two_tails", "cbz w1,1f\nb abort\n1: b step0");
  emit("tail_return", "cbz w1,1f\nb abort\n1: ret");
  emit("tail_cycle", "b relay_cycle");
  emit("relay_cycle", "b tail_cycle");
  emit("tail_missing", "cbz w0,1f\nb abort\n1: .inst 0xffffffff");
  emit("tail_indirect", "cbz w0,1f\nb abort\n1: br x0");
  emit("returning", "cbz w3,1f\nret\n1: bl abort");
  emit("jumping", "cbz w3,1f\nbr x9\n1: bl abort");
  emit("tail", "cbz w3,1f\nb step0\n1: bl abort");
  emit("unknown", "bl observer");
  emit("cycle_a", "bl cycle_b");
  emit("cycle_b", "bl cycle_a");
  emit("handler", ".cfi_startproc\n.cfi_personality 0x1b,handler\n.cfi_lsda 0x1b,.Ltable\n"
                  "bl abort\n.cfi_endproc\n.pushsection .gcc_except_table,\"a\",%progbits\n"
                  ".Ltable: .byte 255,255,1,4,0,4,0,0\n.popsection");
  // A local landing can return. A missing route is not propagation.
  // Neither case may escape the explicit normal-path restriction.
  // Keep distinct relocation targets for the valid and unknown personalities.
  code << ".pushsection .text.personality,\"ax\",%progbits\n";
  emit("__gxx_personality_v0", "ret");
  code << ".popsection\n";
  code << ".pushsection .data\n.balign 8\n.Lpersonality: .quad __gxx_personality_v0\n.popsection\n";
  const auto guarded = [&](string name, string body, string route, bool indirect) {
    const auto personality = indirect ? "0x9c,.Lpersonality" : "0x1b,__gxx_personality_v0";
    emit(name, string(".cfi_startproc\n.cfi_personality ") + personality + "\n.cfi_lsda 0x1b,.L" + name +
               "\n" + body + "\n.cfi_endproc\n.pushsection .gcc_except_table,\"a\",%progbits\n.L" + name +
               ": .byte 255,255,1,4," + route + "\n.popsection");
  };
  guarded("landing_end", "bl abort\nret\nret", "0,4,8,0", false);
  guarded("gap_relay", "nop\nbl landing_end\nret", "0,4,0,0", true);
  guarded("landing_bypass", "cbz x2,1f\nbl abort\n1: ret", "4,4,8,0", true);
  emit("guard_root", "bl gap_relay");
  emit("guard_again", "bl gap_relay");
  emit("guard_direct", "bl landing_end");
  emit("guard_bypass", "bl landing_bypass");
  for (string target : {"bypass", "alternate", "escape", "returning", "jumping", "tail", "unknown", "cycle_a", "handler",
                        "two_tails", "tail_return", "tail_cycle", "tail_missing", "tail_indirect",
                        "callback_exit", "callback_escape", "callback_split", "callback_bypass",
                        "early_reply", "separate", "service_before", "service_bypass",
                        "explicit_bypass", "indirect_bypass", "disabled_before", "outside_before",
                        "fallthrough_before", "cuts_before"})
    emit("via_" + target, "bl " + target);
  std::vector<string> link{linker, "-shared", "chain.o", "-o", "chain.so"};
  if (imported) {
    std::ofstream("provider.s") << ".text\n" << definition;
    assemble("provider");
    RunChecked({linker, "-shared", "provider.o", "-soname", "libc.so", "--version-script=exports", "-o", "provider.so"});
    link.push_back("provider.so");
  } else {
    code << definition;
    link.insert(link.end(), {"-soname", "libc.so", "--version-script=exports"});
  }
  code.close();
  assemble("chain");
  RunChecked(link);
  const auto result = cli_fixture::RunSeparate({cli, "d", "chain.so", "-o", "out", "--json"});
  Require(result.status == 0 || result.status == 3, result.error);
  const auto manifest = Json::parse(Read("out/manifest.json"));
  const auto& rows = manifest.at("entries");
  const auto& steps = manifest.at("required_call_steps");
  std::map<string, string> ids;
  for (const auto& row : rows) ids.emplace(row.at("symbol").get<string>(), row.at("id").get<string>());
  auto step = [&](const string& from, unsigned offset, const string& to, bool tail, const string& binding) {
    const auto& edge = steps.at(ids.at(from));
    Require(edge == Json{{"byte_offset", offset}, {"target_function", ids.at(to)},
                         {"tail", tail}, {"binding", binding}}, edge.dump());
  };
  step("tie", 0, "first_choice", false, "local_entry");
  step("first_choice", 0, "joined", false, "local_entry");
  step("prefer", 4, "nested", false, "local_entry");
  step("relay_export", 0, "exposed", true, imported ? "procedure_definition" : "preemptible");
  step("internal_relay", 0, "relay_export", false, "procedure_definition");
  step("relay", 0, "final_tail", true, "local_entry");
  step("nested", 0, "joined", false, "local_entry");
  step("late", 4, "joined", false, "local_entry");
  step("feedback", 4, "joined", false, "local_entry");
  step("feedback_pair", 0, "feedback", false, "local_entry");
  step("shortest", 4, "joined", false, "local_entry");
  Require(!steps.contains(ids.at("second_choice")) && !steps.contains(ids.at("cyclic_export")) &&
          !steps.contains(ids.at("exposed")) && !steps.contains(ids.at("returning_export")),
          "unused, terminal or rejected suffix published");
  for (int i = 0; i + 1 < depth; ++i)
    step("step" + std::to_string(i), 0, "step" + std::to_string(i + 1), false, "local_entry");
  const Json boundary{{"scope", "normal_paths_only"}, {"on_throw_or_fault", "stop"}, {"handlers", "not_projected"}};
  Require(steps.contains(ids.at("gap_relay")), "missing guarded relay");
  const auto& relay_step = steps.at(ids.at("gap_relay"));
  Require(relay_step.at("exception_boundary") == boundary && relay_step.at("byte_offset") == 4 &&
          relay_step.at("target_function") == ids.at("landing_end"), relay_step.dump());
  Require(!steps.contains(ids.at("step" + std::to_string(depth - 1))) && steps.size() == depth - 1 + 12,
          "suffixes not shared");
  const auto& sets = manifest.at("required_call_sets");
  Require(sets.size() == 2 + std::size(counts), "unexpected number of terminal sets");
  for (unsigned count : counts) {
    const auto& sites = sets.at(ids.at("fan" + std::to_string(count)));
    Require(sites.size() == count, "incomplete terminal set");
    for (unsigned i = 0; i < count; ++i) {
      const bool last = i + 1 == count;
      const auto& site = sites.at(i);
      Require(site.at("byte_offset") == i * 12 + (last ? 0 : 8) && site.at("tail") &&
              site.at(imported ? "import" : "definition").at("name") == (last ? "exit" : "abort"),
              site.dump());
    }
  }
  const auto& branches = manifest.at("required_call_branches");
  const auto& cost = branches.at(ids.at("later_cost")).at("calls");
  Require(cost.size() == 2 && cost[0].at("byte_offset") == 8 &&
          cost[0].at("target_function") == ids.at("short_path"), cost.dump());
  for (string name : {"later", "later_shared", "later_direct"}) {
    Require(branches.contains(ids.at(name)), name);
    const auto& sites = branches.at(ids.at(name)).at("calls");
    const bool direct = name == "later_direct";
    const bool shared = name == "later_shared";
    Require(sites.size() == 2 && sites[0].at("byte_offset") == (direct ? 8 : shared ? 20 : 16) &&
            sites[0].at("tail") == shared &&
            (direct ? sites[0].at(imported ? "import" : "definition").at("name") == "abort"
                    : sites[0].at("target_function") == ids.at("joined")) &&
            sites[1].at("target_function") == ids.at(direct ? "joined" : "separate"), sites.dump());
  }
  Require(!branches.contains(ids.at("branch_cycle")) && !branches.contains(ids.at("branch_return")),
          "unproved alternatives");
  const auto& fork = branches.at(ids.at("nested_split")).at("calls");
  Require(fork.size() == 2 && fork.at(0).at("byte_offset") == 4 && !fork.at(0).at("tail") &&
          fork.at(0).at("target_function") == ids.at("separate") &&
          fork.at(1).at("target_function") == ids.at("two_tails") && fork.at(1).at("tail") &&
          fork.at(1).at("binding") == "local_entry", fork.dump());
  const auto& mixed = branches.at(ids.at("two_tails")).at("calls");
  Require(mixed.size() == 2 && mixed.at(0).at(imported ? "import" : "definition").at("name") == "abort" &&
          mixed.at(1).at("target_function") == ids.at("step0") &&
          branches.at(ids.at("step" + std::to_string(depth - 1))).at("calls").size() == 1 &&
          branches.at(ids.at("separate")).at("calls").size() == 2, mixed.dump());
  for (unsigned count : counts) {
    const auto& sites = branches.at(ids.at("local_fan" + std::to_string(count))).at("calls");
    const auto& merged = branches.at(ids.at("merging_fan" + std::to_string(count))).at("calls");
    Require(merged.size() == 2 && merged[0].at("byte_offset") == 16 * (count - 1) + 8 &&
            merged[0].at("target_function") == ids.at("joined") &&
            merged[1].at("target_function") == ids.at("separate"), merged.dump());
    Require(sites.size() == count, "missing local branch");
    for (unsigned i = 0; i < count; ++i) {
      const bool last = i + 1 == count;
      const auto& site = sites.at(i);
      Require(site.at("byte_offset") == i * 12 + (last ? 0 : 8) && site.at("tail") &&
              site.at("target_function") == ids.at(last ? "separate" : "joined") &&
              site.at("binding") == "local_entry", site.dump());
    }
  }
  int accepted = 0, rejected = 0, additional = 0, grouped = 0, branched = 0;
  unsigned register_cases = 0;
  for (const auto& row : rows) {
    const auto name = row.at("symbol").get<string>();
    const auto view = row.value("conditional_reading", Json::object());
    if (name.starts_with("register_")) {
      ++register_cases;
      const bool merge = name == "register_merge";
      const bool saved = name == "register_saved", fresh = name == "register_fresh";
      const bool exact = merge || fresh || name == "register_entry";
      const auto& call = row.at("call_summary").at("calls").back();
      Require(!row.contains("source") && row.at("refused") == "fallthrough_outside" &&
              call.at("target_register") == (merge ? 11 : saved || fresh ? 19 : 9) &&
              call.contains("conditional_transfer") == saved &&
              call.contains("target_va") == exact &&
              view.contains("requires_no_normal_return") == exact, row.dump());
      if (exact) {
        const auto& proof = view.at("requires_no_normal_return");
        Require(!view.at("executable") && !proof.at("binding_verified") &&
                proof.at("byte_offset") == (merge ? 12 : fresh ? 8 : 4) &&
                proof.at("local_chain").at("entry_function") == ids.at("step0") &&
                proof.at("local_chain").at("hops") == depth, row.dump());
      }
      continue;
    }
    if (name == "later_root" || name == "later_shared_root" || name == "later_direct_root") {
      const auto& condition = view.at("requires_no_normal_return");
      Require(!row.contains("source") && !view.at("executable") && !condition.at("binding_verified") &&
              row.at("refused") == "fallthrough_outside" &&
              condition.at("local_chain").at("branch_root") == ids.at(name.substr(0, name.size() - 5)), row.dump());
    }
    if (name == "later_bypass_root" || name == "later_escape_root" || name == "later_cycle_root")
      Require(!view.contains("requires_no_normal_return"), row.dump());
    if (name == "guard_bypass") Require(!view.contains("requires_no_normal_return"), row.dump());
    if (name == "guard_root" || name == "guard_again" || name == "guard_direct") {
      const auto& condition = view.at("requires_no_normal_return");
      const auto& chain = condition.at("local_chain");
      const int hops = name == "guard_direct" ? 1 : 2;
      Require(view.at("fragment") && !view.at("executable") && !view.contains("exception_boundary") &&
              !row.contains("source") && !condition.at("binding_verified") &&
              chain.at("hops") == hops && chain.at("exception_boundaries") == hops &&
              chain.at("endpoint_exception_boundary") == boundary &&
              chain.at("endpoint_function") == ids.at("landing_end") &&
              row.at("reading").at("incomplete_before") == 4, row.dump());
      const auto text = Read("out/" + view.at("path").get<string>());
      Require(text.find("Stop on throw or fault in the local chain") != string::npos &&
              text.find("unexpected_normal_return(0)") != string::npos, text);
    }
    if (name == "exposed_root" || name == "exposed_again" || name == "direct_export_root" || name == "relay_root" ||
        name == "internal_root" || name == "prefer_root" || name == "tie_root") {
      const bool prefer = name == "prefer_root" || name == "tie_root";
      const bool relay = name == "relay_root" || name == "internal_root";
      Require(!row.contains("source") && row.at("refused") == "fallthrough_outside" &&
              view.contains("requires_no_normal_return") && !view.at("executable").get<bool>() &&
              view.value("requires_local_definitions", false) == !prefer, row.dump());
      const auto& condition = view.at("requires_no_normal_return");
      const auto& chain = condition.at("local_chain");
      const auto text = Read("out/" + view.at("path").get<string>());
      const auto& edge = view.at("calls").at(0);
      const auto first = name == "internal_root" ? "internal_relay" : name == "tie_root" ? "tie" :
                         prefer ? "prefer" : relay ? "relay_export" : "exposed";
      Require(!chain.contains("exception_boundaries") && chain.at("entry_function") == ids.at(first) &&
              chain.at("entry_binding") == (prefer || name == "internal_root" ? "local_entry" :
                  name == "direct_export_root" ? "preemptible" : "procedure_definition"), chain.dump());
      if (name == "direct_export_root")
        Require(!edge.contains("procedure_definition") && edge.at("implementation") == "preemptible", edge.dump());
      if (name == "exposed_root" || name == "exposed_again")
        Require(edge.at("procedure_definition").at("name") == "exposed", edge.dump());
      const auto original = Read("out/" + row.at("reading").at("path").get<string>());
      Require(original.find("incomplete_before(4)") != string::npos &&
              original.find("unexpected_normal_return") == string::npos, original);
      Require(!condition.at("binding_verified") && chain.at("endpoint_offset") == 8 &&
              chain.at("hops") == (prefer || name == "internal_root" ? 3 : relay ? 2 : 1) &&
              chain.value("local_tail_hops", 0) == int(relay) &&
              chain.value("assumed_local_bindings", 0) == (prefer ? 0 : relay ? 2 : 1) &&
              chain.at(imported ? "import" : "definition").at("name") == "abort" &&
              (text.find("this image's definitions") != string::npos) == !prefer &&
              text.find("unexpected_normal_return(0)") != string::npos, row.dump());
      ++additional;
      continue;
    }
    if (name == "forward" || name == "again" || name == "abrupt_root" ||
        name == "fallthrough_root" || name == "disabled_root" || name == "outside_root" ||
        name == "outside_again" || name == "cuts_root" ||
        name == "indirect_root" || name == "service_root" || name == "explicit_root" || name == "mixed_root" ||
        name == "joined_root" || name == "loop_root" || name == "nested_root" ||
        name == "callback_root" || name == "callback_again" ||
        name == "callback_tail_root" || name == "callback_after_root" || name == "callback_join_root" ||
        name == "after_root" || name == "rejoin_root" || name == "late_root" || name == "feedback_root" ||
        name == "pair_root" || name == "earlier_root" || name == "short_root" || name == "direct_root") {
      const bool tail = name == "forward" || name == "again";
      const bool nested = tail || name == "nested_root" || name == "late_root" ||
                          name == "feedback_root" || name == "short_root";
      const auto& condition = view.at("requires_no_normal_return");
      const auto& chain = condition.at("local_chain");
      Require(!row.contains("source") && condition.at("binding_verified") == false &&
              chain.at("hops") == (name == "pair_root" ? 3 : nested ? 2 : 1) &&
              chain.value("local_tail_hops", 0) == int(tail) &&
              chain.value("endpoint_tail", false) == (tail || name == "callback_tail_root") &&
              chain.at("endpoint_offset") == 8 &&
              chain.at(imported ? "import" : "definition").at("name") == "abort" &&
              Read("out/" + view.at("path").get<string>()).find("unexpected_normal_return(0)") != string::npos,
              row.dump());
      ++additional;
      continue;
    }
    if (name == "via_separate" || name == "separate_again" || name == "split_root") {
      const bool split = name == "split_root";
      const auto& owner = ids.at(split ? "split" : "separate");
      const auto& condition = view.at("requires_no_normal_return");
      const auto& chain = condition.at("local_chain");
      Require(!row.contains("source") && row.at("refused") == "fallthrough_outside" &&
              !view.at("executable").get<bool>() && condition.at("binding_verified") == false &&
              chain.at("endpoint_function") == owner && chain.at("endpoint_set") == owner &&
              !chain.contains("endpoint_offset") && chain.at("normal_paths_only"), row.dump());
      const auto& sites = sets.at(owner);
      Require(sites.size() == 2, sites.dump());
      for (unsigned i : {0u, 1u}) {
        const auto& site = sites.at(i);
        Require(site.at("byte_offset") == (i ? (split ? 16 : 12) : 4) &&
                site.at("tail") == (split && i) &&
                site.at(imported ? "import" : "definition").at("name") == (split && i ? "exit" : "abort"),
                site.dump());
      }
      const auto text = Read("out/" + view.at("path").get<string>());
      Require(text.find("unexpected_normal_return(0)") != string::npos &&
              text.find("2 alternative calls") != string::npos, text);
      ++grouped;
      continue;
    }
    if (name == "via_two_tails" || name == "via_tail" || name == "branch_root" ||
        name == "branch_again" || name == "branch_guard_root") {
      const auto& evidence = view.at("requires_no_normal_return");
      const auto& chain = evidence.at("local_chain");
      const bool guard = name == "branch_guard_root";
      const bool nested = name == "branch_root" || name == "branch_again";
      Require(!evidence.at("binding_verified") && !view.at("executable") && !row.contains("source") &&
              chain.at("branch_root") == ids.at(guard ? "branch_guard" : nested ? "nested_split" :
                  name == "via_tail" ? "tail" : "two_tails") &&
              chain.at("maximum_hops") == (guard ? 2 : depth + (nested ? 2 : 1)) &&
              !chain.contains("endpoint_offset") && !chain.contains("hops"), chain.dump());
      if (guard)
        Require(view.at("fragment") && view.at("requires_local_definitions") &&
                chain.at("maximum_exception_boundaries") == 1 && chain.at("maximum_assumed_local_bindings") == 1 &&
                branches.at(ids.at("landing_end")).at("exception_boundary") == boundary, view.dump());
      Require(Read("out/" + view.at("path").get<string>()).find("unexpected_normal_return(0)") != string::npos &&
              Read("out/" + row.at("reading").at("path").get<string>()).find("incomplete_before(4)") != string::npos,
              row.dump());
      ++branched;
      continue;
    }
    if (name.starts_with("via_") || name.starts_with("cycle_")) {
      Require(!view.contains("requires_no_normal_return"), row.dump());
      ++rejected;
      continue;
    }
    if (name != "root" && name != "shared" && !name.starts_with("step")) continue;
    const auto hops = name.starts_with("step") ? depth - 1 - std::stoi(name.substr(4)) : depth;
    const auto& condition = view.at("requires_no_normal_return");
    if (!hops) {
      Require(!condition.contains("local_chain"), row.dump());
      continue;
    }
    const auto& chain = condition.at("local_chain");
    Require(!row.contains("source") && row.at("refused") == "fallthrough_outside" &&
            row.at("reading").at("incomplete_before") == 4 && condition.at("binding_verified") == false &&
            condition.at("byte_offset") == 0 && chain.at("hops") == hops &&
            chain.at("entry_function") == rows.at(depth + 1 - hops).at("id") &&
            chain.at("entry_binding") == "local_entry" &&
            chain.at("endpoint_function") == rows.at(depth).at("id") && chain.at("endpoint_offset") == 8 &&
            chain.at("normal_paths_only") && chain.at(imported ? "import" : "definition").at("name") == "abort",
            row.dump());
    if (imported)
      Require(chain.at("import").at("required_version").at("dependency") == "libc.so", row.dump());
    else Require(chain.at("soname") == "libc.so", row.dump());
    ++accepted;
  }
  Require(register_cases == 6 && accepted == depth + 1 && rejected == 33 && additional == 35 &&
          grouped == 3 && branched == 5, "missing chain cases");
}

void CheckDefinition(const string& cli, const string& clang, const string& linker) {
  cli_fixture::Workspace workspace;
  for (bool direct : {false, true}) {
    for (const string mode : {"valid", "fortran", "fortify", "wrong_provider", "wrong_version", "weak", "alias",
                              "other_alias", "unversioned", "extension", "no_soname"}) {
      const auto stem = string(direct ? "direct-" : "plt-") + mode;
      const bool alias = mode == "alias" || mode == "other_alias";
      const bool extension = mode == "extension";
      const string name = mode == "fortran" ? "_gfortran_runtime_error_at" :
                          mode == "fortify" ? "__chk_fail" : "abort";
      const string provider = mode == "fortran" ? "libgfortran.so.5" : "libc.so.6";
      const string version = mode == "fortran" ? "GFORTRAN_8" : "GLIBC_2.17";
      const string target = mode == "other_alias" ? "observer" : name;
      // The actual definition returns. A declaration can support an explicit
      // assumption in the reading only, never a closed call contract.
      std::ofstream(stem + ".s") << ".text\n.global caller\n.type caller,%function\ncaller:\n"
          << (extension ? ".inst 0xd503245f\n" : "") << "bl " << target << "\n.size caller,.-caller\n"
          << (mode == "weak" ? ".weak " : ".global ") << name << "\n.type " << name << ",%function\n"
          << name << ":\nret\n.size " << name << ",.-" << name << "\n"
          << (alias ? ".global observer\n.type observer,%function\n.set observer,abort\n" : "");
      RunChecked({"ccache", clang, "--target=aarch64-linux-gnu", "-c", stem + ".s", "-o", stem + ".o"});
      std::vector<string> args{linker, "-shared", stem + ".o", "-o", stem + ".so"};
      if (direct) args.push_back("-Bsymbolic-functions");
      if (mode != "no_soname") args.insert(args.end(), {"-soname", mode == "wrong_provider" ? "other.so" : provider});
      if (mode != "unversioned") {
        std::ofstream(stem + ".map") << (mode == "wrong_version" ? "GLIBC_2.24" : version)
            << " { global: " << name << ";" << (alias ? " observer;" : "") << " };\n";
        args.push_back("--version-script=" + stem + ".map");
      }
      RunChecked(args);
      const auto result = cli_fixture::RunSeparate({cli, "d", stem + ".so", "-o", stem, "--json"});
      Require(result.status == 0 || result.status == 3, result.output + result.error);
      const auto rows = Json::parse(Read(stem + "/manifest.json")).at("entries");
      Require(rows.size() == 2 && rows[0].at("symbol") == "caller" && rows[1].contains("source"), rows.dump());
      const auto& row = rows[0];
      const auto view = row.value("conditional_reading", Json::object());
      const bool expected = mode == "valid" || mode == "fortran" || mode == "fortify" ||
                            extension || (mode == "alias" && !direct);
      Require(!row.contains("source") && row.at("refused") ==
              (extension ? "requires_bti" : "fallthrough_outside") &&
              view.contains("requires_no_normal_return") == expected, stem + row.dump());
      if (!expected) continue;
      const auto& condition = view.at("requires_no_normal_return");
      const auto& symbol = condition.at("definition");
      const auto& edge = view.at("calls").at(0);
      Require(condition.at("byte_offset") == (extension ? 4 : 0) && condition.at("binding_verified") == false &&
              condition.at("soname") == provider && symbol.at("name") == name &&
              symbol.at("version") == version && symbol.at("weak") == false &&
              !edge.contains("link_symbol") && edge.contains("procedure_definition") == !direct &&
              view.at("executable") == false && view.at("fragment") == false, stem + row.dump());
      if (!direct) Require(symbol.at("index") == edge.at("procedure_definition").at("index"), edge.dump());
      const auto text = Read(stem + "/" + view.at("path").get<string>());
      Require(text.find("unexpected_normal_return") != string::npos &&
              text.find("imported call") == string::npos, text);
      if (!extension) {
        const auto original = Read(stem + "/" + row.at("reading").at("path").get<string>());
        Require(original.find("incomplete_before(4)") != string::npos &&
                original.find("unexpected_normal_return") == string::npos, original);
      }
    }
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "expected abcd, clang and ld.lld");
  for (bool big : {false, true}) CheckSlot(argv[1], argv[2], argv[3], big);
  for (bool imported : {true, false}) CheckChains(argv[1], argv[2], argv[3], imported);
  CheckDefinition(argv[1], argv[2], argv[3]);
  for (const string symbol : {"runtime_error", "runtime_error_at", "os_error", "stop_numeric",
                              "stop_string", "error_stop_numeric", "error_stop_string"}) {
    Check({.symbol = "_gfortran_" + symbol, .provider = "libgfortran.so.5",
           .version = "GFORTRAN_8", .expected = true}, argv[1], argv[2], argv[3]);
  }
  const Case cases[]{
      {.symbol = "abort", .expected = true, .service = true},
      {.symbol = "abort", .branch = true, .expected = true, .service = true},
      {.symbol = "abort", .bti = true, .expected = true, .service = true},
      {.symbol = "abort", .weak = true, .service = true},
      {.symbol = "abort", .resume = true, .service = true},
      {.symbol = "abort", .expected = true, .addresses = true},
      {.symbol = "abort", .bti = true, .expected = true, .addresses = true},
      {.symbol = "observer", .bti = true, .addresses = true},
      {.symbol = "abort", .expected = true, .sibling = true},
      {.symbol = "abort", .expected = true, .side = SideExit::kRegister},
      {.symbol = "abort", .expected = true, .side = SideExit::kDisabled},
      {.symbol = "abort", .expected = true, .side = SideExit::kTaken},
      {.symbol = "abort", .expected = true, .side = SideExit::kTaken, .adjacent = true},
      {.symbol = "abort", .expected = true, .side = SideExit::kTaken, .adjacent = true, .interior = true},
      {.symbol = "abort", .bti = true, .expected = true, .side = SideExit::kRegister},
      {.symbol = "abort", .expected = true, .handlers = true, .side = SideExit::kRegister},
      {.symbol = "abort", .weak = true, .side = SideExit::kRegister},
      {.symbol = "abort", .expected = true},
      {.symbol = "__stack_chk_fail", .branch = true, .expected = true},
      {.symbol = "abort", .bti = true, .expected = true},
      {.symbol = "__stack_chk_fail", .branch = true, .bti = true, .expected = true},
      {.symbol = "abort", .weak = true, .bti = true},
      {.symbol = "exit", .branch = true, .expected = true},
      {.symbol = "_exit", .expected = true},
      {.symbol = "_Exit", .expected = true},
      {.symbol = "abort", .provider = "other.so"},
      {.symbol = "abort", .version = "OTHER"},
      {.symbol = "abort", .weak = true},
      {.symbol = "abort", .resume = true},
      {.symbol = "other", .branch = true},
  };
  for (const auto& test : cases) Check(test, argv[1], argv[2], argv[3]);
  for (int count : {2, 200, 201, 400, 800})
    Check({.symbol = "exit", .expected = true, .side = SideExit::kRegister, .jump_count = count},
          argv[1], argv[2], argv[3]);
  for (const auto* name : {"abort", "exit", "_Exit", "_exit", "quick_exit", "__stack_chk_fail",
                           "__assert_fail", "__assert_perror_fail", "err", "errx", "verr", "verrx",
                           "pthread_exit", "longjmp", "_longjmp", "siglongjmp", "__longjmp_chk"})
    Check({.symbol = name, .provider = "libc.so.6", .version = "GLIBC_2.17", .branch = true, .expected = true},
          argv[1], argv[2], argv[3]);
  const Case versions[]{
      {.symbol = "_Unwind_Resume", .provider = "libgcc_s.so.1", .version = "GCC_3.0",
       .expected = true, .handlers = true},
      {.symbol = "_Unwind_Resume", .provider = "libgcc_s.so.1", .version = "GCC_3.0",
       .expected = true, .handlers = true, .landing = true},
      {.symbol = "_Unwind_Resume", .provider = "libgcc_s.so.1", .version = "GCC_3.3",
       .bti = true, .handlers = true},
      {.symbol = "_Unwind_Resume", .provider = "libgcc_s.so.1", .version = "GCC_3.0", .expected = true},
      {.symbol = "_gfortran_os_error_at", .provider = "libgfortran.so.5", .version = "GFORTRAN_10", .expected = true},
      {.symbol = "_gfortran_os_error_at", .provider = "libgfortran.so.5", .version = "GFORTRAN_8"},
      {.symbol = "_gfortran_os_error", .provider = "libgfortran.so.5", .version = "GFORTRAN_10"},
      {.symbol = "_gfortran_runtime_warning_at", .provider = "libgfortran.so.5", .version = "GFORTRAN_8"},
      {.symbol = "_gfortran_runtime_error", .provider = "libgfortran.so.4", .version = "GFORTRAN_8"},
      {.symbol = "_gfortran_runtime_error", .provider = "libgfortran.so.5", .version = "GFORTRAN_8", .weak = true},
      {.symbol = "__chk_fail", .provider = "libc.so.6", .version = "GLIBC_2.17", .expected = true},
      {.symbol = "__chk_fail", .provider = "libc.so.6", .version = "GLIBC_PRIVATE"},
      {.symbol = "__chk_fail", .provider = "libc.so", .version = "LIBC"},
      {.symbol = "_Unwind_Resume_or_Rethrow", .provider = "libgcc_s.so.1", .version = "GCC_3.3", .handlers = true},
      {.symbol = "_Unwind_RaiseException", .provider = "libgcc_s.so.1", .version = "GCC_3.0"},
      {.symbol = "__cxa_throw", .provider = "libstdc++.so.6", .version = "CXXABI_1.3",
       .branch = true, .expected = true, .handlers = true},
      {.symbol = "__cxa_rethrow", .provider = "libstdc++.so.6", .version = "CXXABI_1.3",
       .bti = true, .expected = true, .handlers = true},
      {.symbol = "__cxa_throw_bad_array_new_length", .provider = "libstdc++.so.6", .version = "CXXABI_1.3.8", .expected = true},
      {.symbol = "__cxa_begin_catch", .provider = "libstdc++.so.6", .version = "CXXABI_1.3"},
      {.symbol = "__cxa_throw", .provider = "libstdc++.so.6", .version = "CXXABI_1.3.8"},
      {.symbol = "_ZSt20__throw_length_errorPKc", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4", .expected = true},
      {.symbol = "_ZSt19__throw_ios_failurePKci", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4"},
      {.symbol = "_ZSt19__throw_ios_failurePKci", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4.26", .expected = true},
      {.symbol = "_ZSt20__throw_system_errori", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4.11", .expected = true},
      {.symbol = "_ZSt20__throw_future_errori", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4.14", .expected = true},
      {.symbol = "_ZSt24__throw_out_of_range_fmtPKcz", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4.20", .expected = true},
      {.symbol = "_ZSt28__throw_bad_array_new_lengthv", .provider = "libstdc++.so.6", .version = "GLIBCXX_3.4.29", .expected = true},
      {.symbol = "abort", .expected = true, .handlers = true},
      {.symbol = "quick_exit", .provider = "libc.so.6", .version = "GLIBC_2.24", .expected = true},
      {.symbol = "abort", .provider = "libc.so.6", .version = "GLIBC_2.17", .bti = true, .expected = true},
      {.symbol = "abort", .provider = "libc.so.6", .version = "GLIBC_2.24"},
      {.symbol = "abort", .provider = "libc.so.6"},
      {.symbol = "exit", .version = "GLIBC_2.17"},
      {.symbol = "exit", .provider = "other.so", .version = "GLIBC_2.17"},
      {.symbol = "__stack_chk_fail", .provider = "libc.so.6", .version = "GLIBC_2.17", .weak = true},
      {.symbol = "__assert_fail", .provider = "libc.so.6", .version = "GLIBC_2.17", .resume = true},
      {.symbol = "__assert_fail", .provider = "libc.so.6", .version = "GLIBC_PRIVATE"},
      {.symbol = "error", .provider = "libc.so.6", .version = "GLIBC_2.17"},
      {.symbol = "warn", .provider = "libc.so.6", .version = "GLIBC_2.17"},
      {.symbol = "setjmp", .provider = "libc.so.6", .version = "GLIBC_2.17"},
  };
  for (const auto& test : versions) Check(test, argv[1], argv[2], argv[3]);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <string>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

void Check(const string& cli, const string& clang, const string& linker, bool big) {
  cli_fixture::Workspace workspace;
  std::ofstream input("exits.s");
  input << ".text\n";
  auto function = [&](string name, string body) {
    input << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
          << body << "\n.size " << name << ",.-" << name << "\n";
  };
  function("service", "blr x1; mov w8,#17; svc #0");
  function("next_entry", "mov w0,#19; ret");
  function("monitor", "cbnz x0,1f; ret; 1: smc #3");
  function("retry", ".inst 0xd503245f; hvc #1");
  function("relative", ".inst 0xd503245f; adr x0,.; ret");
  function("spin", "1: str w2,[x1]; add w2,w2,#1; b 1b");
  function("ordinary", "1: bl external; str w0,[x2]; b 1b");
  function("returning", "1: sub x0,x0,#1; cbnz x0,1b; ret");
  function("computed", "cbz x0,1f; ret; 1: nop; ret x7");
  function("loaded_end", "ldr x8,[x3,#16]; mov x30,x8; blr x30");
  function("loaded_again", "blr x1; ldp x8,x9,[x3]; blr x9");
  function("single_base", "blr x1; ldr x9,[x19,#16]; blr x9");
  function("volatile_base", "blr x1; ldr x9,[x3,#16]; blr x9");
  function("volatile_replaced", "ldr x3,[x4]; blr x1; ldr x9,[x3,#16]; blr x9");
  function("volatile_bypass", "cbz w0,1f; blr x1; 1: ldr x9,[x3]; blr x9");
  function("volatile_mixed", "blr x1; cbz x0,1f; mov x3,x5; 1: ldr x9,[x3]; blr x9");
  function("volatile_loop", "blr x1; 1: ldr x9,[x12]; blr x9; cbnz w0,1b; ret");
  function("primary_loop", "blr x1; 1: ldr x9,[x0]; blr x9; cbnz w0,1b; ret");
  function("stack_entry", "sub sp,sp,#32; ldr x9,[sp,#16]; blr x9");
  function("stack_reply", "sub sp,sp,#32; blr x1; ldr x9,[sp,#16]; blr x9");
  function("stack_join", "cbz x0,1f; blr x2; sub sp,sp,#16; b 2f; 1: blr x3; stp x4,x5,[sp,#-16]!; 2: ldr x9,[sp,#8]; blr x9");
  function("stack_mixed", "cbz x0,1f; blr x2; 1: ldr x9,[sp]; blr x9");
  function("stack_split", "blr x2; cbz x0,1f; sub sp,sp,#16; 1: ldr x9,[sp]; blr x9");
  function("stack_changed", "blr x1; mov sp,x4; ldr x9,[sp]; blr x9");
  function("stack_narrow", "blr x1; sub wsp,wsp,#16; ldr x9,[sp]; blr x9");
  function("stack_loop", "blr x1; 1: ldr x9,[sp],#16; blr x9; cbnz x0,1b; ret");
  function("stack_drift", "blr x1; 1: sub sp,sp,#16; cbnz x2,1b; ldr x9,[sp]; blr x9");
  function("stack_dynamic", "blr x1; add sp,sp,x3; ldr x9,[sp]; blr x9");
  function("stack_restart", "mov sp,x4; blr x1; ldp x5,x6,[sp],#16; ldr x9,[sp,#-8]!; blr x9");
  function("stack_chain", "blr x1; ldr x8,[sp,#16]; ldr x9,[x8,#8]; blr x9");
  function("stack_history", "blr x1; ldr x20,[sp,#8]; blr x2; blr x20");
  constexpr int lengths[]{200, 201, 402, 804};
  for (int count : lengths) {
    string body = "blr x1\n";
    for (int i = 0; i < count; ++i) body += "sub sp,sp,#16\n";
    function("stack_steps_" + std::to_string(count), body + "ldr x9,[sp]; blr x9");
  }
  function("historical_base", "blr x1; ldr x20,[x24,#8]; blr x2; blr x20");
  function("second_reply", "blr x1; blr x2; ldr x10,[x25]; blr x10; ret");
  function("split_base", "cbz w0,1f; blr x1; 1: ldr x9,[x19]; blr x9");
  function("changed_base", "blr x1; mov x19,#64; ldr x9,[x19]; blr x9");
  function("other_reply", "cbz w0,1f; blr x1; b 2f; 1: blr x2; 2: ldr x9,[x19]; blr x9");
  function("mixed_reply", "cbz w0,1f; blr x1; b 2f; 1: blr x2; mov x19,x20; 2: ldr x9,[x19]; blr x9");
  function("loop_reply", "blr x1; 1: ldr x9,[x22]; blr x9; cbnz w0,1b; ret");
  function("changed_end", "ldr x19,[x3]; blr x1; blr x19");
  function("carried_pair", "ldp x9,x20,[x4]; blr x1; mov x8,x20; blr x8; ret");
  function("carried_join", "ldr x20,[x4]; cbz x2,1f; blr x1; 1: blr x20; ret");
  function("carried_loop", "ldr x20,[x4]; 1: blr x20; cbnz w1,1b; ret");
  function("carried_chain", "ldp x8,x9,[x2]; ldr x20,[x9,#16]; blr x1; blr x20; ret");
  function("carried_response", "blr x1; ldr x20,[x0]; blr x2; blr x20; ret");
  function("carried_ambiguous", "cbz x0,1f; mov x8,x2; b 2f; 1: mov x8,x3; 2: ldr x20,[x8]; blr x1; blr x20; ret");
  function("carried_adjustment", "mov x4,x3; cbz x0,1f; mov x4,x2; 1: add x8,x4,#16; "
                                 "ldr x20,[x8]; blr x1; blr x20; ret");
  function("volatile_copy", "ldr x9,[x4]; blr x1; mov x20,x9; blr x20; ret");
  function("lost_width", "ldr x20,[x4]; blr x1; mov w9,w20; blr x9; ret");
  function("mixed_load", "ldr x20,[x4]; blr x1; cbz w1,1f; ldr x20,[x4]; 1: blr x20; ret");
  function("system_reply", "ldr x20,[x4]; svc #0; blr x20; ret");
  function("input_end", "mov x19,x2; blr x1; blr x19");
  function("split_end", "cbz x0,1f; ldr x9,[x3]; b 2f; 1: ldr x9,[x4]; 2: blr x9");
  function("address_end", "adr x9,.+4; blr x9");
  function("dependent_end", "adr x19,.+4; blr x1; blr x19");
  function("service_end", "ldr x9,[x3]; svc #0; blr x9");
  function("cut_load", "ldr x10,[x4]; blr x10; .inst 0x0420e3e0; blr x7");
  function("jump_load", "ldr x10,[x4]; blr x10; br x9");
  function("cut_input", "cbz x0,.+16; mov x10,x3; blr x10; ret");
  function("both", "blr x3; cbnz w1,1f; ret x5; 1: ret x9");
  function("indirect", ".cfi_startproc\n.cfi_personality 0x1b,cycle\n.cfi_lsda 0x1b,.Ltable\n"
                       "1: blr x3; str w0,[x2]; b 1b\n.cfi_endproc");
  function("unwind_end", ".cfi_startproc\n.cfi_personality 0x9b,.Lslot\n.cfi_lsda 0x1b,.Lshared\n"
                         "ldr x9,[x2,#24]; blr x9\n.cfi_endproc");
  function("unwind_loop", ".cfi_startproc\n.cfi_personality 0x9b,.Lslot\n.cfi_lsda 0x1b,.Lshared\n"
                          "1: ldr x9,[x2,#24]; blr x9; b 1b\n.cfi_endproc");
  function("after_call", "ldr x9,[x2,#24]; blr x9; add x1,x0,#1");
  function("cycle", ".cfi_startproc\n.cfi_personality 0x1b,cycle\n.cfi_lsda 0x1b,.Ltable\n"
                    "1: bl external; str w0,[x2]; b 1b\n.cfi_endproc");
  input << ".protected cycle\n.section .gcc_except_table,\"a\",%progbits\n.Ltable: .byte 255,255,1,4,0,4,0,0\n";
  input << ".Lshared: .byte 255,255,1,4,4,4,4,0\n";
  input << ".data\n.balign 8\n.Lslot: .xword cycle\n";
  input.close();
  RunChecked({"ccache", clang, big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-c", "exits.s", "-o", "exits.o"});
  RunChecked({linker, "-shared", "--eh-frame-hdr", "exits.o", "-o", "exits.so"});
  RunChecked({cli, "d", "exits.so", "-o", "out", "--json"});
  const auto entries = Json::parse(Read("out/manifest.json")).at("entries");
  std::map<string, Json> rows;
  for (const auto& entry : entries)
    if (entry.contains("symbol")) rows.emplace(entry.at("symbol").get<string>(), entry);
  auto body = [&](const string& name, const string& key = "reading") {
    const auto& row = rows.at(name);
    Require(!row.contains("source") && !row.contains("open_adapter") && row.contains(key) &&
            !row.at(key).at("executable").get<bool>(), row.dump());
    return Read("out/" + row.at(key).at("path").get<string>());
  };
  for (const auto* name : {"service", "monitor"}) {
    const auto text = body(name);
    const auto& row = rows.at(name);
    const auto& view = row.at("reading");
    const auto resume = text.find("normal_resume_of(");
    const auto stop = text.find("s.incomplete_before(12)");
    Require(row.at("refused") == "fallthrough_outside" && view.at("continuation") == "bounded_paths" &&
            view.at("incomplete_before") == 12 && view.at("environment_boundary").at("state") == "unconstrained" &&
            resume < stop && stop != string::npos, row.dump() + text);
  }
  const auto service = body("service");
  for (const string name : {"volatile_base", "volatile_replaced", "volatile_bypass", "volatile_mixed",
                            "volatile_loop", "primary_loop"}) {
    const auto& row = rows.at(name);
    Json expected;
    const bool exact = name == "volatile_base" || name == "volatile_replaced";
    if (exact) {
      expected = {{"kind", "normal_response"}, {"register", 3}, {"byte_offset", name == "volatile_base" ? 0 : 4}};
      const auto text = Read("out/" + row.at("reading").at("path").get<string>());
      Require(text.find("if x3 preserved") == string::npos &&
              text.find("base from reg3 after normal response") != string::npos, text);
    }
    if (name == "volatile_loop" || name == "primary_loop")
      expected = {{"kind", "latest_normal_return"}, {"register", name == "primary_loop" ? 0 : 12}};
    for (const auto* view : {"reading", "call_summary"}) {
      const auto& call = row.at(view).at("calls").back();
      Require(call.value("target_base_source", Json()) == expected && !call.contains("target_va") &&
              !call.contains("function") && !call.at("target_load").at("value_known") &&
              (exact || !call.contains("target_root")), name + call.dump());
    }
  }
  for (int count : lengths) {
    const auto& row = rows.at("stack_steps_" + std::to_string(count));
    const auto& call = row.at("call_summary").at("calls").back();
    Require(call.at("target_base_source") == Json{{"kind", "response_stack_pointer"},
                {"byte_offset", 0}, {"addend", -16 * count}} &&
            call.at("target_load").at("byte_offset") == 4 * (count + 1), call.dump());
  }
  for (const string name : {"stack_entry", "stack_reply", "stack_join", "stack_mixed", "stack_split",
                            "stack_changed", "stack_narrow", "stack_loop", "stack_drift", "stack_dynamic",
                            "stack_restart"}) {
    const auto& row = rows.at(name);
    Json expected;
    if (name == "stack_entry") expected = {{"kind","stack_pointer"},{"byte_offset",0},{"addend",-32}};
    if (name == "stack_reply") expected = {{"kind","response_stack_pointer"},{"byte_offset",4}};
    if (name == "stack_restart")
      expected = {{"kind","response_stack_pointer"},{"byte_offset",4},{"addend",16}};
    if (name == "stack_join") expected = {{"kind","latest_response_stack_pointer"},{"addend",-16}};
    if (name == "stack_loop") expected = {{"kind","latest_response_stack_pointer"}};
    for (const auto* view : {"reading", "call_summary"}) {
      const auto& call = row.at(view).at("calls").back();
      const auto& load = call.at("target_load");
      if (name == "stack_restart") Require(load.at("displacement") == -8, load.dump());
      Require(load.at("stack_base") && !load.at("value_known") && !call.contains("target_va") &&
              !call.contains("target_root") && !row.contains("source") &&
              call.value("target_base_source", Json()) == expected, name + call.dump());
    }
    const auto text = Read("out/" + row.at("reading").at("path").get<string>());
    if (name == "stack_reply") Require(text.find("sp after normal response at +4") != string::npos, text);
    if (name == "stack_join") Require(text.find("sp after latest normal response -16") != string::npos, text);
  }
  const auto& chain = rows.at("stack_chain").at("call_summary");
  const Json reply_stack{{"kind","response_stack_pointer"},{"byte_offset",0}};
  Require(chain.at("calls").back().at("target_base_source") == Json{{"kind","load"},{"byte_offset",4}} &&
          chain.at("target_base_loads").at(0).at("base_source") == reply_stack, chain.dump());
  const auto& saved = rows.at("stack_history").at("call_summary").at("calls").back();
  Require(saved.at("conditional_target_load").at("base_source") == reply_stack &&
          !saved.contains("target_base_source") && !saved.contains("target_va"), saved.dump());
  const auto& historical = rows.at("historical_base");
  for (const auto* view : {"reading", "call_summary"}) {
    const auto& call = historical.at(view).at("calls").back();
    const auto& load = call.at("conditional_target_load");
    Require(load.at("base_source") == Json{{"kind", "normal_response"}, {"register", 24}, {"byte_offset", 0}} &&
            load.at("byte_offset") == 4 && !load.at("value_known") && !call.contains("target_base_source") &&
            !call.contains("target_root") && !call.contains("target_load"), call.dump());
  }
  for (const string name : {"single_base", "second_reply", "split_base", "changed_base", "other_reply",
                            "mixed_reply", "loop_reply"}) {
    const auto& row = rows.at(name);
    const bool second = name == "second_reply";
    const auto text = Read("out/" + row.at("reading").at("path").get<string>());
    if (name == "single_base" || second)
      Require(text.find(second ? "base from reg25 after normal response at +4" :
                                 "base from reg19 after normal response at +0") != string::npos, text);
    for (const auto* view : {"reading", "call_summary"}) {
      const auto& call = row.at(view).at("calls").back();
      Require(!row.contains("source") && !call.contains("target_va") && !call.contains("function") &&
              !call.at("target_load").at("value_known") && !call.contains("target_slot_import"), row.dump());
      if (name == "single_base" || second) {
        Require(call.contains("target_base_source") &&
                call.at("target_base_source") == Json{{"kind", "normal_response"},
                    {"register", second ? 25 : 19}, {"byte_offset", second ? 4 : 0}}, call.dump());
      } else if (name == "other_reply" || name == "loop_reply") {
        Require(call.at("target_base_source") == Json{{"kind", "latest_normal_return"},
                    {"register", name == "loop_reply" ? 22 : 19}} && !call.contains("target_root") &&
                text.find("after latest normal response") != string::npos, call.dump() + text);
      } else if (name == "changed_base") {
        Require(call.at("target_base_source").at("kind") == "constant", call.dump());
      } else {
        Require(!call.contains("target_base_source"), call.dump());
      }
    }
  }
  for (const string name : {"carried_chain", "carried_response", "carried_ambiguous", "carried_pair",
                            "carried_adjustment"}) {
    const auto& row = rows.at(name);
    const auto text = Read("out/" + row.at("reading").at("path").get<string>());
    for (const auto* view : {"reading", "call_summary"}) {
      const auto& info = row.at(view);
      const auto& call = info.at("calls").back();
      const auto& load = call.at("conditional_target_load");
      Require(!call.contains("target_base_source") && !call.contains("target_root") &&
              !call.contains("target_slot_import") && !call.contains("target_load") &&
              !call.contains("function") && !load.at("value_known"), call.dump());
      if (name == "carried_ambiguous") {
        Require(!load.contains("base_source") && !load.contains("base_calculation"), load.dump());
      } else if (name == "carried_adjustment") {
        Require(!load.contains("base_source") && !call.contains("target_base_calculation") &&
                load.at("requires") == "preceding_normal_returns_preserve_abi_state" &&
                load.at("base_calculation") == Json{{"register",4},{"byte_offset",12},{"addend",16}} &&
                text.find("base calculated at +12 using reg4 + 16") != string::npos, call.dump() + text);
      } else if (name == "carried_chain") {
        Require(load.at("base_source") == Json{{"kind","load"},{"byte_offset",0},{"pair_element",1}} &&
                text.find("base from load at +0 element 1") != string::npos, load.dump() + text);
        const auto& history = row.at("call_summary").at("target_base_loads");
        Require(!row.at("reading").contains("target_base_loads"), row.dump());
        Require(history.size() == 1 && history[0].at("displacement") == 8 &&
                history[0].at("base_source") == Json{{"kind","entry"},{"register",2}}, history.dump());
      } else if (name == "carried_response") {
        Require(load.at("base_source") == Json{{"kind","normal_response"},{"byte_offset",0},{"register",0}} &&
                text.find("base from reg0 after normal response at +0") != string::npos, load.dump() + text);
      } else {
        Require(load.at("base_source") == Json{{"kind","entry"},{"register",4}} &&
                text.find("base from entry reg4") != string::npos, load.dump() + text);
      }
    }
  }
  for (const string name : {"changed_end", "carried_pair", "carried_join", "carried_loop",
                            "volatile_copy", "lost_width", "mixed_load", "system_reply", "loaded_again"}) {
    const auto& row = rows.at(name);
    const bool carried = name == "changed_end" || name.starts_with("carried_");
    const auto text = Read("out/" + row.at("reading").at("path").get<string>());
    Require((text.find("Target comes from load at +0 if preceding returns preserve ABI state") !=
             string::npos) == carried, name + text);
    for (const auto* view : {"reading", "call_summary"}) {
      const auto& call = row.at(view).at("calls").back();
      Require(call.contains("conditional_target_load") == carried, name + call.dump());
      if (!carried) continue;
      const auto& load = call.at("conditional_target_load");
      Require(load.at("requires") == "preceding_normal_returns_preserve_abi_state" &&
              !load.at("value_known") && load.at("byte_offset") == 0 &&
              load.at("base_register") == (name == "changed_end" ? 3 : 4) &&
              !call.contains("target_load") && !call.contains("target_input") &&
              !call.contains("target_va") && !call.contains("function") &&
              !call.contains("entry_transfer") && !call.contains("target_slot_import") &&
              text.find("target_from_load_") == string::npos, call.dump() + text);
      if (name == "carried_pair")
        Require(load.at("pair_element") == 1 && load.at("displacement") == 8, load.dump());
    }
  }
  for (const string name : {"unwind_end", "unwind_loop", "after_call"}) {
    const auto& row = rows.at(name);
    const auto& reading = row.at("reading");
    Require(!row.contains("source") &&
            row.at("refused") == (name == "unwind_loop" ? "no_proven_return" : "fallthrough_outside"),
            row.dump());
    for (const auto* view : {"reading", "call_summary"}) {
      const auto& call = row.at(view).at("calls").at(0);
      Require(call.at("target_load").at("byte_offset") == 0 &&
              call.at("target_load").at("displacement") == 24 &&
              !call.at("target_load").at("value_known") && !call.contains("function"), call.dump());
    }
    if (name == "after_call") continue;
    const auto& boundary = reading.at("exception_boundary");
    Require(boundary.contains("candidate_handlers"), name + reading.dump());
    const auto& landing = boundary.at("candidate_handlers");
    const auto& call = landing.at("calls").at(0);
    Require(landing.at("entry_offsets") == Json::array({4}) && call.at("target_register") == 9 &&
            !call.contains("target_load") && !call.contains("target_input") && !call.contains("function"),
            landing.dump());
  }
  for (const string name : {"cut_load", "jump_load", "cut_input"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("source") && !row.contains("frame_callback_candidate") &&
            !row.contains("indirect_call_origin"), row.dump());
    for (const auto* view : {"reading", "call_summary"}) {
      const auto& calls = row.at(view).at("calls");
      Require(calls.size() == 1, row.dump());
      const auto& call = calls.front();
      Require(call.at("target_register") == 10 && !call.contains("target_va") &&
              !call.contains("function"), call.dump());
      if (name == "cut_input")
        Require(call.at("target_input") == Json{{"entry_register", 3}}, call.dump());
      else
        Require(call.at("target_load").at("base_register") == 4 &&
                call.at("target_load").at("byte_offset") == 0 &&
                !call.at("target_load").at("value_known"), call.dump());
    }
  }
  for (const string name : {"loaded_end", "loaded_again", "changed_end", "input_end", "split_end", "service_end"}) {
    const auto& row = rows.at(name);
    const auto& reading = row.at("reading");
    const auto& call = row.at("call_summary").at("calls").back();
    const auto text = Read("out/" + reading.at("path").get<string>());
    Require(row.at("refused") == "fallthrough_outside" && !row.contains("source") &&
            !row.contains("indirect_call_origin") && !row.contains("frame_callback_candidate") &&
            !call.contains("function") && call.at("implementation") == "unknown" &&
            reading.at("incomplete_before") == call.at("byte_offset").get<unsigned>() + 4 &&
            text.find("incomplete_before(") != string::npos, row.dump());
    const bool loaded = name == "loaded_end" || name == "loaded_again";
    Require((text.find("normal_return_of(target_from_load_") != string::npos) == loaded, text);
    if (name == "input_end")
      Require(text.find("if preceding returns preserve ABI state") != string::npos &&
              text.find("callback_from_x2") == string::npos, text);
    for (const auto* view : {"reading", "call_summary"}) {
      const auto& calls = row.at(view).at("calls");
      const auto& last = calls.back();
      Require(last.contains("target_load") == loaded, last.dump());
      if (loaded) {
        const auto& load = last.at("target_load");
        Require(!load.at("value_known") && load.at("base_register") == 3 &&
                load.at("byte_offset") == (name == "loaded_end" ? 0 : 4) &&
                load.at("displacement") == (name == "loaded_end" ? 16 : 8) &&
                (name == "loaded_end" ? last.at("target_register") == 30 : load.at("pair_element") == 1),
                last.dump());
      }
      if (name == "input_end")
        Require(calls.front().at("target_input") == Json{{"entry_register", 1}} &&
                last.at("target_input") == Json{{"entry_register", 2},
                    {"requires", "preceding_normal_returns_preserve_abi_state"}}, calls.dump());
    }
  }
  for (const string name : {"address_end", "dependent_end"}) {
    const auto& row = rows.at(name);
    const bool dependent = name == "dependent_end";
    Require(!row.contains("source") && row.at("refused") == "fallthrough_outside", row.dump());
    for (const auto* view : {"reading", "call_summary"}) {
      const auto& last = row.at(view).at("calls").back();
      Require(last.contains("conditional_transfer") == dependent && last.contains("target_va") != dependent &&
              !last.contains("function") && last.at("target_register") == (dependent ? 19 : 9), last.dump());
      const auto& transfer = dependent ? last.at("conditional_transfer") : last;
      Require(transfer.at("target_va") == row.at("va").get<std::uint64_t>() + 4 &&
              transfer.at("address_domain") == "image" &&
              (!dependent || transfer.at("requires") == "preceding_normal_returns_preserve_abi_state"),
              last.dump());
    }
  }
  Require(service.find("normal_return_of(") < service.find("normal_resume_of(supervisor_call") &&
          rows.at("service").at("reading").at("resume_location").at("scope") == "physical_only" &&
          rows.at("next_entry").contains("source"), service);
  const auto retry = body("retry", "conditional_reading");
  const auto& relative = rows.at("relative");
  const auto& proof = relative.at("semantic_verification");
  Require(!relative.contains("source") && proof.contains("profile_leaf") &&
          proof.at("profile_leaf").at("target_profile") == "arm64+bti" &&
          !rows.at("retry").at("semantic_verification").contains("profile_leaf"), relative.dump());
  const auto definition = Read("out/" + proof.at("profile_leaf").at("path").get<string>());
  RunChecked({cli, "d", "exits.so", "-o", "explicit", "--json", "--target-profile", "arm64+bti"});
  const auto replay = Json::parse(Read("explicit/manifest.json")).at("entries");
  bool matched = false;
  for (std::size_t i = 0; i < replay.size(); ++i) {
    const auto& row = replay.at(i);
    if (row.value("symbol", "") != "relative") continue;
    matched = i && row.contains("source") &&
              definition.find("s.function_address(" + std::to_string(i) + ")") != string::npos &&
              definition.ends_with(Read("explicit/" + row.at("source").get<string>()));
  }
  Require(matched, definition);
  Require(rows.at("retry").at("refused") == "requires_bti" &&
          rows.at("retry").at("conditional_reading").contains("environment_boundary") &&
          retry.find("normal_resume_of(hypervisor_call") < retry.find("incomplete_before(8)") &&
          retry.find("incomplete_before(8)") != string::npos, retry);
  for (const auto* name : {"spin", "cycle", "indirect"}) {
    const auto text = body(name);
    const auto& row = rows.at(name);
    const auto& proof = row.at("semantic_verification");
    const auto scope = row.at("reading").contains("exception_boundary") ? "unwind_prefix" : "state_prefix";
    Require(proof.contains(scope) && proof.at(scope).at("continuation") == "no_local_exit" &&
            !proof.at(scope).at("global_dispatch").get<bool>() &&
            row.at("refused") == "no_proven_return" && row.at("reading").at("continuation") == "no_local_exit" &&
            !row.at("call_summary").at("has_return_site").get<bool>() &&
            text.find("return_to(") == string::npos && text.find("incomplete_before(") == string::npos &&
            text.find("for (;;)") < text.find(".store_") && text.find(".store_") != string::npos,
            row.dump() + text);
  }
  const auto& ordinary = rows.at("ordinary");
  Require(ordinary.at("refused") == "unresolved_call_target" &&
          ordinary.at("reading").at("continuation") == "no_local_exit" &&
          !ordinary.contains("source"), ordinary.dump());
  Require(rows.at("cycle").at("reading").contains("exception_boundary") &&
          body("cycle").find("normal_return_of(") != string::npos &&
          rows.at("returning").contains("source"), rows.at("cycle").dump());
  const auto computed = body("computed");
  const auto both = body("both");
  for (const string name : {"computed", "both"}) {
    const auto& proof = rows.at(name).at("semantic_verification");
    Require(proof.contains("state_prefix") &&
            proof.at("state_prefix").at("explicit_return_sites") == (name == "both" ? 2 : 1) &&
            proof.at("state_prefix").at("return_sites") == 2, rows.at(name).dump());
  }
  Require(computed.find("return_to(s.x7, s)") != string::npos && computed.find("return_to(s.x30, s)") != string::npos &&
          both.find("return_to(s.x5, s)") != string::npos && both.find("return_to(s.x9, s)") != string::npos &&
          both.find("return_to(s.x30, s)") == string::npos, computed + both);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "expected abcd, clang and ld.lld");
  for (bool big : {false, true}) Check(argv[1], argv[2], argv[3], big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <algorithm>
#include <array>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using floating_guest::Function;
using floating_guest::Source;
using floating_guest::Tools;
using Json = nlohmann::json;
using std::string;

void Link(const string& name, const string& program, bool big) {
  floating_guest::Assemble(name, program, big);
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static",
                           "-Ttext=0x400000", "-o", name, name + ".o"});
}

std::map<string, Json> Entries(const Tools& tools, const string& input, const string& output) {
  std::map<string, Json> entries;
  for (const auto& row : floating_guest::Export(tools, input, output, 3)) {
    const auto name = row.at("symbol").get<string>();
    Require(entries.emplace(name, row).second, output + ": duplicate symbol " + name);
  }
  return entries;
}

constexpr auto unknown_target = "unproven_register_target";

void Check(const Json& row, const char* refusal, const string& output) {
  const Json expected = refusal ? Json(refusal) : Json(nullptr);
  Require(row.value("refused", Json(nullptr)) == expected && row.contains("source") == !refusal,
          output + ": expected refusal " + expected.dump() + ", got " + row.dump());
}

// One static producer, two dynamic results. Run both emitted views against
// the same changing environment, including an abrupt second invocation.
void ReplayTargetLoop(const Tools& tools, const Json& row, const string& output) {
  const auto& calls = row.at("reading").at("calls");
  const Json expected{{"evaluation", "normal_return"}, {"register", 9},
                      {"source_register", 0}, {"definition_offset", 0}};
  Require(calls.size() == 2 && calls.back().at("byte_offset") == 12 &&
          calls.back().contains("target_observation") &&
          calls.back().at("target_observation") == expected &&
          !row.at("call_summary").at("calls").back().contains("target_observation") &&
          row.contains("open_adapter") && !row.at("semantic_verification").at("strict").get<bool>(),
          calls.dump());
  auto read = [&](const char* key) {
    return cli_fixture::Read(fs::path(output) / row.at(key).at("path").get<string>());
  };
  const auto reading = read("reading");
  const auto adapter = read("open_adapter");
  floating_guest::Write("reply_target_loop.cc",
      "using u64 = unsigned long long; using u32 = unsigned;\nconstexpr u64 base = " +
      row.at("va").dump() + "ull;\n" + R"(
struct State { u64 x0=0, x1=0, x2=13, x3=41, x9=0, x30=7; };
static unsigned events, returns, abrupt, mutation;
static u64 saved;
struct WrongTarget {};
struct Stop {};
void request(State& s, unsigned offset, u64 target) {
  const unsigned event = events++;
  const u64 next = event < 2 ? 0x100000040ull : 0x200000040ull;
  if (event >= 4 || offset != (event % 2 ? 12 : 0)) throw 1;
  if (event % 2 == 0) {
    if (target != 41 || s.x0 != 0) throw 2;
    s.x0 = next;
  } else {
    if (s.x0 != 13 || s.x9 != next) throw 3;
    if (target != next) throw WrongTarget{};
    s.x9 = 0;
    s.x0 = 0;
    s.x1 = event == 1;
  }
  if (events == abrupt) throw Stop{};
  s.x30 = 7;
}
// Fault injection at the request boundary, independent of the state oracle.
void deliver(State& s, unsigned offset, u64 target) {
  if (events == 1) saved = target;
  if (events == 3 && mutation == 1) target = saved;
  if (events == 3 && mutation == 2) target = u32(target);
  request(s, offset, target);
}
void finish(u64 target, const State& s) {
  if (events != 4 || target != 7 || s.x0 || s.x1 || s.x9 || ++returns != 1) throw 4;
}
struct Env {
  bool call(State& s, u64 pc, u64 target) {
    if (s.x30 != pc + 4 || pc < base || pc > base + 12) throw 5;
    deliver(s, unsigned(pc - base), target);
    return true;
  }
  void return_to(State& s, u64 target) { finish(target, s); }
};
State normal_return_of(u64 target, State s, unsigned offset) {
  deliver(s, offset, target);
  return s;
}
void return_to(u64 target, State s) { finish(target, s); }
void run_reading(State s) {
  unsigned site;
)" + reading + R"(
}
void run_adapter(State s) {
  Env env;
)" + adapter + R"(
}
int main() {
  for (unsigned mode=0; mode<2; ++mode) {
    for (abrupt=0; abrupt<=4; ++abrupt) {
      events=returns=0;
      try {
        if (mode) run_adapter({}); else run_reading({});
        if (abrupt || returns != 1) return 1;
      } catch (Stop) {
        if (!abrupt || events != abrupt || returns) return 2;
      } catch (...) { return 3; }
    }
    abrupt = 0;
    for (mutation = 1; mutation <= 2; ++mutation) {
      events = returns = 0;
      try {
        if (mode) run_adapter({}); else run_reading({});
        return 4;
      } catch (WrongTarget) {
        if (events != 4 || returns) return 5;
      } catch (...) { return 6; }
    }
    mutation = 0;
  }
}
)");
  cli_fixture::RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "reply_target_loop.cc",
                           "-o", "reply_target_loop.o"});
  cli_fixture::RunChecked({tools.compiler, "reply_target_loop.o", "-o", "reply_target_loop"});
  cli_fixture::RunChecked({"./reply_target_loop"});
}

void VectorBases(const Tools& tools, bool big) {
  const string name = big ? "vectors-be" : "vectors-le";
  const string output = name + "-out";
  Link(name,
       Function("wide", "ldr q1,[x1]\nstr q1,[x1,#16]\nstr q1,[x2,x4,lsl #4]\nblr x5\nret") +
       Function("pair", "ldp d1,d2,[x1,#-16]\nblr x5\nret") +
       Function("copied", "mov x9,x6\nstr s9,[x9,#12]\nblr x5\nret") +
       Function("loaded", "ldr x9,[x1]\nldr q0,[x9,x2,lsl #4]\nstr q0,[x9,x3,lsl #4]\nblr x5\nret") +
       Function("slot", "ldr x9,[x1]\nldr q9,[x9,#16]\nstr q9,[x9,#16]\nblr x5\nret") +
       Function("reply", "blr x5\nldr q0,[x0]\nstr q0,[x0,#16]\nret") +
       Function("reply_pair", "blr x5\nldp q0,q1,[x0,#-32]\nret") +
       Function("other_reply", "blr x5\nldr q19,[x19]\nstr x2,[x19,#16]\nret") +
       Function("reply_split", "blr x5\nldr q0,[x0]\nblr x5\nstr q0,[x0,#16]\nret") +
       Function("slot_lane", "ldr x9,[x1]\nldr x2,[x9,#24]\nstr x2,[x9,#24]\nldp q0,q1,[x9]\nblr x5\nret") +
       Function("reply_overlap", "blr x5\nldr q0,[x0]\nstr x2,[x0,#8]\nldr x3,[x0,#16]\nret") +
       Function("slot_overlap", "ldr x9,[x1]\nldr x2,[x9,#8]\nstr x2,[x9,#8]\nldr q9,[x9]\nblr x5\nret") +
       Function("mixed", "ldr q1,[x2]\nstr w3,[x2,#8]\nblr x5\nret") +
       Function("expired", "blr x5\nldr d0,[x1]\nret") +
       Function("updated", "ldr q0,[x2],#16\nstr q0,[x2]\nblr x5\nret") +
       Function("dynamic_update", "ld1 {v0.16b},[x2],x4\nstr q0,[x2]\nblr x5\nret") +
       Function("narrow", "mov w9,w6\nstr s9,[x9,#12]\nblr x5\nret") +
       Function("interleaved", "st2 {v0.2d,v1.2d},[x2]\nblr x5\nret"), big);
  const auto rows = Entries(tools, name, output);
  auto reading = [&](const string& symbol) -> const Json& {
    const auto& row = rows.at(symbol);
    Require(row.contains("refused") && !row.contains("address_inputs"), row.dump());
    return row.at("reading");
  };
  auto bases = [&](const string& symbol) -> const Json& {
    const auto& view = reading(symbol);
    Require(view.contains("entry_bases"), view.dump());
    return view.at("entry_bases");
  };
  const auto& wide = bases("wide");
  Require(wide.size() == 2 && wide[0].at("register") == 1 &&
          wide[0].at("members") == Json::array({
              {{"displacement", 0}, {"bits", 128}, {"read", true}, {"write", false}},
              {{"displacement", 16}, {"bits", 128}, {"read", false}, {"write", true}}}) &&
          wide[1].at("register") == 2 && wide[1].at("indexed") && wide[1].at("write") &&
          wide[1].at("strides_bytes") == Json::array({16}), wide.dump());
  const auto& pair = bases("pair").front().at("members");
  Require(pair.size() == 2 && pair[0].at("displacement") == -16 && pair[1].at("displacement") == -8 &&
          pair[0].at("bits") == 64 && pair[1].at("bits") == 64, pair.dump());
  const auto& copied = bases("copied").front();
  Require(copied.at("register") == 6 && copied.at("fixed_access").at("bits") == 32 &&
          copied.at("fixed_access").at("displacement") == 12, copied.dump());
  const auto& mixed = bases("mixed").front();
  Require(mixed.at("read") && mixed.at("write") && !mixed.contains("members") &&
          !mixed.contains("fixed_access"), mixed.dump());
  const auto& advanced = bases("updated").front();
  Require(advanced.at("register") == 2 && advanced.at("members") == Json::array({
              {{"bits", 128}, {"displacement", 0}, {"read", true}, {"write", false}},
              {{"bits", 128}, {"displacement", 16}, {"read", false}, {"write", true}}}),
          advanced.dump());
  for (auto symbol : {"expired", "dynamic_update", "narrow", "interleaved"})
    Require(!reading(symbol).contains("entry_bases"), reading(symbol).dump());
  const auto code = cli_fixture::Read(fs::path(output) / reading("wide").at("path").get<string>());
  Require(code.find("object1.field_0.load_") != string::npos &&
          code.find("entry2_elements128[") != string::npos, code);
  const auto& loaded = bases("loaded");
  Require(loaded.size() == 1 && loaded[0].at("register") == 1 &&
          loaded[0].at("fixed_access").at("uses").at("address"), loaded.dump());
  const auto indirect = cli_fixture::Read(fs::path(output) / reading("loaded").at("path").get<string>());
  Require(indirect.find("GuestArray<128>") != string::npos, indirect);
  auto body = [&](const string& symbol) {
    return cli_fixture::Read(fs::path(output) / reading(symbol).at("path").get<string>());
  };
  const auto slot = body("slot"), reply = body("reply"), pair_reply = body("reply_pair");
  Require(slot.find("GuestField<128>") != string::npos &&
          reply.find("GuestField<128>") != string::npos &&
          pair_reply.find("GuestField<128>") != string::npos, slot + reply + pair_reply);
  const auto other = body("other_reply");
  Require(other.find("GuestField<128>") != string::npos && other.find("GuestField<64>") != string::npos, other);
  for (auto symbol : {"reply_overlap", "slot_overlap", "slot_lane", "reply_split"}) {
    const auto text = body(symbol);
    Require(text.find("GuestField<") == string::npos, text);
  }
  floating_guest::Write("wide.cc", cli_fixture::Read(tools.include) + R"(
#include "abcd/native/guest_field.h"
RegisterState normal_return_of(u64 target, RegisterState s, unsigned offset) {
  if (target == 42 && offset == 0 && !s.accesses) {
    s.x0 = 64;
    s.x19 = 32;
    return s;
  }
  if (target != 42 || offset != 12 || s.accesses != 3) throw 2;
  return s;
}
void return_to(u64, const RegisterState&) {}
void run(RegisterState& s) {
  unsigned site;
)" + code + R"(
}
void run_loaded(RegisterState& s) {
  unsigned site;
)" + indirect + R"(
}
void run_slot(RegisterState& s) {
  unsigned site;
)" + slot + R"(
}
void run_reply(RegisterState& s) {
  unsigned site;
)" + reply + R"(
}
void run_pair(RegisterState& s) {
  unsigned site;
)" + pair_reply + R"(
}
void run_other(RegisterState& s) {
  unsigned site;
)" + other + R"(
}
int main() {
  RegisterState address;
  address.x1 = 8; address.x2 = 1; address.x3 = 2; address.x5 = 42;
  address.memory[)" + std::to_string(big ? 15 : 8) + R"(] = 32;
  for (unsigned i = 0; i < 16; ++i) address.memory[48+i] = i + 1;
  auto cell = address;
  run_slot(cell);
  if (cell.x9 != 32 || cell.memory != address.memory || cell.accesses != 3) return 7;
  run_loaded(address);
  for (unsigned i = 0; i < 16; ++i) if (address.memory[64+i] != i + 1) return 6;
  for (int fault = -1; fault < 2; ++fault) {
    RegisterState s;
    s.x5 = 42; s.fault = fault;
    for (unsigned i = 0; i < 48; ++i) s.memory[32+i] = i / 16 + 1;
    auto pair = s;
    try { run_pair(pair); if (fault >= 0) return 8; }
    catch (int error) { if (error != 1 || fault < 0 || pair.accesses != unsigned(fault + 1)) return 9; }
    for (unsigned j = 0; j < 2; ++j)
      for (auto word : pair.vectors[j])
        if (word != (fault < 0 ? 0x0101010101010101ull * (j + 1) : 0)) return 10;
    auto other = s;
    other.x2 = 0x0404040404040404ull;
    try { run_other(other); if (fault >= 0) return 11; }
    catch (int error) { if (error != 1 || fault < 0 || other.accesses != unsigned(fault + 1)) return 12; }
    if (other.x19 != 32 || other.memory[48] != (fault < 0 ? 4 : 2)) return 13;
    try { run_reply(s); if (fault >= 0) return 14; }
    catch (int error) { if (error != 1 || fault < 0 || s.accesses != unsigned(fault + 1)) return 15; }
    if (s.x0 != 64 || s.memory[80] != (fault < 0 ? 3 : 0)) return 16;
  }
  for (int fault = -1; fault < 3; ++fault) {
    RegisterState s;
    s.x1 = 16; s.x2 = 48; s.x4 = 2; s.x5 = 42; s.fault = fault;
    for (unsigned i = 0; i < 16; ++i) s.memory[16+i] = i + 1;
    try { run(s); if (fault >= 0) return 1; }
    catch (int error) { if (error != 1 || fault < 0 || s.accesses != unsigned(fault + 1)) return 2; }
    if (s.x1 != 16 || s.x2 != 48 || s.x4 != 2) return 3;
    for (unsigned i = 0; i < 16; ++i) {
      if (s.memory[32+i] != (fault == -1 || fault == 2 ? i + 1 : 0)) return 4;
      if (s.memory[80+i] != (fault == -1 ? i + 1 : 0)) return 5;
    }
  }
}
)");
  const auto include = fs::path(tools.include).parent_path().parent_path().parent_path() / "include";
  cli_fixture::RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", include.string(),
                           "-c", "wide.cc", "-o", "wide.o"});
  cli_fixture::RunChecked({tools.compiler, "wide.o", "-o", "wide"});
  cli_fixture::RunChecked({"./wide"});
}

void ReplayEntryField(const Tools& tools, const string& reading) {
  floating_guest::Write("entry_field.cc", cli_fixture::Read(tools.include) + R"(
#include "abcd/native/guest_field.h"
RegisterState normal_return_of(u64 target, RegisterState s, unsigned offset) {
  if (target != 16 || offset != 20 || s.accesses != 4) throw 2;
  s.x0 = 99;
  return s;
}
void return_to(u64, const RegisterState&) {}
void run(RegisterState& s) {
  unsigned site;
)" + reading + R"(
}
int main() {
  for (int fault = -1; fault < 4; ++fault) {
    RegisterState s;
    s.x0 = 34;
    s.x1 = 8;
    s.fault = fault;
    for (unsigned i = 8; i < 12; ++i) s.memory[i] = 0x34;
    s.memory[32] = s.memory[33] = 0x81;
    try { run(s); if (fault >= 0) return 1; }
    catch (int error) { if (error != 1 || fault < 0) return 2; }
    if (s.accesses != unsigned(fault < 0 ? 4 : fault + 1) || s.x0 != (fault < 0 ? 99 : 34)) return 3;
    if (s.x6 != (fault < 0 || fault > 1 ? 0xffffffffffff8181ull : 0)) return 4;
    if (s.x7 != (fault < 0 || fault > 2 ? 0x8181u : 0)) return 5;
    if (s.memory[32] != (fault < 0 ? 0x34 : 0x81) || s.memory[33] != s.memory[32]) return 6;
  }
}
)");
  const auto include = fs::path(tools.include).parent_path().parent_path().parent_path() / "include";
  cli_fixture::RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", include.string(),
                           "-c", "entry_field.cc", "-o", "entry_field.o"});
  cli_fixture::RunChecked({tools.compiler, "entry_field.o", "-o", "entry_field"});
  cli_fixture::RunChecked({"./entry_field"});
}

void ImageBases(const Tools& tools, bool big) {
  const string name = big ? "image-bases-be" : "image-bases-le";
  const string output = name + "-out";
  const string slots = "adrp x8,.Lslots\nadd x8,x8,:lo12:.Lslots\n";
  floating_guest::Assemble(name,
      Function("route", "add x0,sp,#32\nbl open_reader\nret") +
      Function("indirect", slots + "ldr x9,[x8]\nblr x9\nret") +
      Function("interior", slots + "ldr x9,[x8,#8]\nblr x9\nret") +
      Function("open_reader", ".Lopen: ldr w8,[x0,#12]\nstrh w8,[x1,#2]\nblr x3\nret") +
      Function("reader", "ldr w0,[x3]\nret") +
      Function("tail", "b reader") +
      ".hidden load_word\n" +
      Function("load_word", "ldr x0,[x3]\nret") +
      Function("forward", "mov x3,x1\nb load_word") +
      Function("derive", "add x3,x1,x2,lsl #3\nb load_word") +
      Function("through", "bl forward\nb derive") +
      Function("external", "b unknown_reader") +
      Function("repeat", "ldr w8,[x1]\nmov x9,x0\nldursh x6,[x9,#-2]\nldurh w7,[x0,#-2]\nsturh w8,[x0,#-2]\nblr x3\nret") +
      Function("repeat_route", "add x0,sp,#16\nbl repeat\nret") +
      Function("conflict", "ldr w8,[x0]\nstr w8,[x0]\nstrh w7,[x0]\nblr x3\nret") +
      Function("choice", "cbz x2,1f\nldr w8,[x0]\nb 2f\n1: str w7,[x0]\n2: blr x3\nret") +
      Function("expired", "ldr w8,[x0]\nblr x3\nstr w7,[x0]\nret") +
      Function("shifted", "add x9,x0,#16\nmov x10,x9\nsub x11,x10,#24\nldr w8,[x11,#4]\n"
                          "stur w8,[x0,#-4]\nblr x3\nret") +
      Function("shifted_pair", "sub x9,x2,#32\nldp w6,w7,[x9,#16]\nblr x3\nret") +
      Function("pair_call", "ldp x6,x7,[x2,#8]\nblr x7\nret") +
      Function("pair_data", "ldp x6,x7,[x2,#8]\nldr w9,[x6]\nblr x3\nret") +
      Function("pair_adjusted", "ldp x6,x7,[x2,#8]\nadd x10,x6,#16\nldr w9,[x10]\nblr x3\nret") +
      Function("pair_cursor", "ldp x6,x7,[x2,#8]\nsub x10,x7,#4\nldr w9,[x10],#8\nblr x3\nret") +
      Function("pair_unscaled", "ldp x6,x7,[x2,#8]\nldr w9,[x6,x7]\nblr x3\nret") +
      Function("pair_sum", "ldp x6,x7,[x2,#8]\nadd x10,x6,x7\nldr w9,[x10]\nblr x3\nret") +
      Function("pair_reverse_sum", "ldp x6,x7,[x2,#8]\nadd x10,x7,x6\nldr w9,[x10]\nblr x3\nret") +
      Function("pair_preserved", "ldp x19,x20,[x2,#8]\nblr x3\nblr x19\nret") +
      Function("pair_both", "ldp x6,x7,[x2,#8]\nldr w9,[x7]\nblr x6\nret") +
      Function("pair_killed", "ldp x6,x7,[x2,#8]\nmov x6,x1\nblr x6\nret") +
      Function("shifted_single", "add x8,x4,#16\nldr w2,[x8,#8]\nblr x3\nret") +
      Function("cursor_chain", "ldr w8,[x0],#8\nldrh w7,[x0,#-2]!\nldr w6,[x0,#4]\nblr x3\nret") +
      Function("cursor_pair", "ldp x8,x9,[x1],#16\nldr w6,[x1,#8]\nblr x3\nret") +
      Function("cursor_pair_pre", "ldp x8,x9,[x1,#-16]!\nldr w6,[x1,#24]\nblr x3\nret") +
      Function("cursor_repeat", "ldr w8,[x1,#8]!\nstr w8,[x1],#-4\nblr x3\nret") +
      Function("cursor_vector", "ldr q1,[x1,#16]!\nldr w6,[x1,#8]\nblr x3\nret") +
      Function("cursor_store", "str x7,[x1],#16\nldr w6,[x1,#8]\nblr x3\nret") +
      Function("cursor_join", "cbz x2,1f\nldr x8,[x1],#16\nb 2f\n1: add x1,x1,#16\n"
                              "2: ldr w6,[x1,#8]\nblr x3\nret") +
      Function("cursor_conflict", "cbz x2,1f\nldr x8,[x1],#16\n1: ldr w6,[x1,#8]\nblr x3\nret") +
      Function("cursor_loop", "1: ldr x8,[x1],#16\nldr w6,[x1,#8]\ncbnz x2,1b\nblr x3\nret") +
      Function("cursor_call", "ldr x8,[x1],#16\nblr x3\nldr w6,[x1,#8]\nret") +
      Function("cursor_data", "ldr x8,[x1],#16\nldr w6,[x8,#8]\nblr x3\nret") +
      Function("cursor_array", "ldr x8,[x1],#8\nldr w6,[x1,x2,lsl #2]\nblr x3\nret") +
      Function("cursor_overlap", "ldr w6,[x1,#8]\nldr x8,[x1],#10\nstrh w6,[x1]\nblr x3\nret") +
      Function("rebased_single", "mov x10,x1\nsub x0,x0,#8\nmov x1,x2\nldrsh x6,[x0,#6]\n"
                                 "strh w6,[x10,#4]\nblr x3\nret") +
      Function("shifted_replay", "ldr w8,[x1]\nadd x9,x0,#8\nldursh x6,[x9,#-10]\n"
                                 "ldurh w7,[x0,#-2]\nsturh w8,[x9,#-10]\nblr x3\nret") +
      Function("shifted_conflict", "ldr w8,[x0]\nadd x9,x0,#2\nstrh w8,[x9]\nblr x3\nret") +
      Function("shifted_join", "add x9,x0,#16\ncbz x2,1f\nadd x9,x1,#16\n1: ldr w8,[x9]\nblr x3\nret") +
      Function("equal_origin", "cbz x2,1f\nadd x9,x0,#16\nb 2f\n1: add x9,x0,#24\nsub x9,x9,#8\n"
                               "2: mov x0,x1\nldr x6,[x9,#8]\nblr x6\nret") +
      Function("equal_loop", "add x9,x0,#16\n1: ldr x6,[x9,#8]\nadd x9,x0,#16\ncbnz x2,1b\nblr x6\nret") +
      Function("adjust_join", "add x9,x0,#16\ncbz x2,1f\nadd x9,x0,#16\n1: sub x10,x9,#8\n"
                              "cbz x1,2f\nadd x10,x0,#8\n2: add x11,x10,#12\nldr w6,[x11,#4]\nblr x3\nret") +
      Function("adjust_narrow", "add x9,x0,#16\ncbz x2,1f\nadd x9,x0,#16\n"
                                "1: sub w10,w9,#8\nldr w6,[x10,#4]\nblr x3\nret") +
      Function("equal_array", "add x9,x0,#16\ncbz x2,1f\nadd x9,x0,#16\n"
                              "1: mov x10,x9\nldr w6,[x10,x1,lsl #2]\nblr x3\nret") +
      Function("different_delta", "add x9,x0,#16\ncbz x2,1f\nadd x9,x0,#24\n1: ldr x6,[x9,#8]\nblr x6\nret") +
      Function("different_epoch", "add x9,x0,#16\ncbz x2,1f\nblr x3\nadd x9,x0,#16\n"
                                  "1: ldr x6,[x9,#8]\nblr x6\nret") +
      Function("changing_loop", "add x9,x0,#16\n1: ldr x6,[x9,#8]\nadd x9,x9,#8\ncbnz x2,1b\nblr x6\nret") +
      Function("shifted_narrow", "add w9,w2,#16\nldr w8,[x9]\nblr x3\nret") +
      Function("shifted_expired", "add x9,x2,#16\nblr x3\nldr w8,[x9]\nret") +
      ".data\n.balign 8\n.Lslots: .quad .Lopen,.Lopen+4\n", big);
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "--no-relax",
                           "-o", name, name + ".o"});
  const auto rows = Entries(tools, name, output);
  const auto& through = rows.at("through").at("reading");
  const auto bases_of = [&](const string& symbol) -> const Json& {
    return rows.at(symbol).at("reading").at("entry_bases");
  };
  const auto& repeated = bases_of("repeat");
  const auto reading_text = [&](const string& symbol) {
    return cli_fixture::Read(fs::path(output) / rows.at(symbol).at("reading").at("path").get<string>());
  };
  const auto repeat_text = reading_text("repeat");
  const auto& shifted = bases_of("shifted").front();
  Require(shifted.at("register") == 0 && shifted.contains("repeated_access") &&
          shifted.at("repeated_access").at("displacement") == -4 &&
          reading_text("shifted").find("entry0_field_minus_4.store_") != string::npos, shifted.dump());
  const auto& pair = bases_of("shifted_pair").front();
  for (const string symbol : {"pair_call", "pair_data", "pair_adjusted", "pair_both",
                              "pair_killed", "pair_preserved", "pair_sum", "pair_reverse_sum",
                              "pair_cursor", "pair_unscaled"}) {
    const auto& fields = bases_of(symbol).front().at("members");
    const auto text = reading_text(symbol);
    Require(fields.size() == 2, fields.dump());
    for (unsigned lane = 0; lane < 2; ++lane) {
      const bool address = symbol == "pair_both" ||
          (lane ? symbol == "pair_call" || symbol == "pair_cursor"
                : symbol == "pair_data" || symbol == "pair_adjusted" || symbol == "pair_unscaled");
      const auto& field = fields.at(lane);
      Require(field.at("displacement") == 8 + lane * 8 &&
              (field.contains("uses") && field.at("uses").value("address", false)) == address &&
              (text.find("GuestAddressField field_" + std::to_string(8 + lane * 8) + "{") != string::npos) ==
                  address, symbol + fields.dump() + text);
    }
  }
  const auto pair_text = reading_text("shifted_pair");
  Require(pair.at("register") == 2 && pair.at("members")[0].at("displacement") == -16 &&
          pair.at("members")[1].at("displacement") == -12 &&
          pair_text.find("object2.field_minus_16.address") != string::npos &&
          pair_text.find("/* field_minus_12 */") != string::npos, pair_text);
  const auto& single = bases_of("shifted_single").front();
  for (auto symbol : {"cursor_pair", "cursor_store", "cursor_join"}) {
    const auto text = reading_text(symbol);
    Require(text.find("GuestField<32> field_24{address + 24ull}") != string::npos &&
            text.find("object1.field_24.load_") != string::npos &&
            text.find("s.x1 = object1.field_0.address + 16ull;") != string::npos, string(symbol) + text);
  }
  const auto pre = reading_text("cursor_pair_pre");
  Require(pre.find("s.x1 = object1.field_minus_16.address;") != string::npos &&
          pre.find("/* field_minus_8 */") != string::npos &&
          pre.find("object1.field_8.load_") != string::npos, pre);
  const auto repeated_cursor = reading_text("cursor_repeat");
  Require(repeated_cursor.find("entry1_field_8.load_") != string::npos &&
          repeated_cursor.find("entry1_field_8.store_") != string::npos &&
          repeated_cursor.find("s.x1 = entry1_field_8.address - 4ull;") != string::npos, repeated_cursor);
  const auto& vector_overlap = bases_of("cursor_vector").front();
  Require(vector_overlap.at("read") && !vector_overlap.contains("members") &&
          !vector_overlap.contains("fixed_access") && !vector_overlap.contains("repeated_access"), vector_overlap.dump());
  const auto cursor_chain = reading_text("cursor_chain");
  Require(cursor_chain.find("object0.field_0.load_") != string::npos &&
          cursor_chain.find("object0.field_6.load_") != string::npos &&
          cursor_chain.find("object0.field_10.load_") != string::npos, cursor_chain);
  const auto cursor_array = reading_text("cursor_array");
  Require(cursor_array.find("entry1_plus_8_elements32{s.x1 + 8ull}") != string::npos &&
          cursor_array.find("entry1_plus_8_elements32[") != string::npos, cursor_array);
  const auto& cursor_overlap = bases_of("cursor_overlap").front();
  Require(cursor_overlap.at("read") && cursor_overlap.at("write") && !cursor_overlap.contains("members") &&
          !cursor_overlap.contains("fixed_access") && !cursor_overlap.contains("repeated_access"), cursor_overlap.dump());
  Require(!rows.at("cursor_loop").at("reading").contains("entry_bases"), reading_text("cursor_loop"));
  for (auto symbol : {"cursor_conflict", "cursor_call", "cursor_data"}) {
    const auto& initial = bases_of(symbol);
    Require(initial.size() == 1 && initial.front().at("register") == 1 &&
            initial.front().at("fixed_access").at("displacement") == 0 &&
            initial.front().at("fixed_access").at("bits") == 64, string(symbol) + initial.dump());
  }
  Require(single.at("register") == 4 && single.at("fixed_access").at("displacement") == 24, single.dump());
  const auto& overlap = bases_of("shifted_conflict").front();
  Require(overlap.at("read") && overlap.at("write") && !overlap.contains("fixed_access") &&
          !overlap.contains("repeated_access") && !overlap.contains("members"), overlap.dump());
  for (auto symbol : {"shifted_join", "shifted_narrow", "shifted_expired", "different_delta",
                      "different_epoch", "changing_loop", "adjust_narrow"})
    Require(!rows.at(symbol).at("reading").contains("entry_bases"), reading_text(symbol));
  const auto joined = reading_text("equal_origin");
  const auto& adjusted_join = bases_of("adjust_join").front();
  Require(adjusted_join.at("register") == 0 && adjusted_join.at("fixed_access").at("displacement") == 24,
          adjusted_join.dump());
  Require(reading_text("adjust_join").find("entry0_field_24.load_") != string::npos, reading_text("adjust_join"));
  Require(reading_text("shifted_single").find("entry4_field_24.load_") != string::npos, reading_text("shifted_single"));
  Require(reading_text("open_reader").find("GuestField<") == string::npos, reading_text("open_reader"));
  const auto rebased = reading_text("rebased_single");
  Require(rebased.find("GuestField<16> entry0_field_minus_2{s.x0 - 2ull}") != string::npos &&
          rebased.find("entry0_field_minus_2.load_signed_") != string::npos &&
          rebased.find("GuestField<16> entry1_field_4{s.x1 + 4ull}") != string::npos &&
          rebased.find("entry1_field_4.store_") != string::npos, rebased);
  Require(reading_text("equal_loop").find("entry0_field_24.load_") != string::npos, reading_text("equal_loop"));
  Require(reading_text("equal_array").find("entry0_plus_16_elements32") != string::npos, reading_text("equal_array"));
  Require(joined.find("GuestAddressField entry0_field_24{s.x0 + 24ull}") != string::npos &&
          joined.find("entry0_field_24.load_") != string::npos, joined);
  const auto& origin = bases_of("equal_origin").front();
  Require(origin.at("register") == 0 && origin.at("fixed_access").at("displacement") == 24 &&
          origin.at("fixed_access").at("uses").at("address") == true, origin.dump());
  floating_guest::Write("joined.cc", "#define ABCD_TEST_ACCESS_TRACE\n" + cli_fixture::Read(tools.include) + R"(
#include "abcd/native/guest_field.h"
struct Trace : RegisterState::AccessObserver {
  unsigned events = 0;
  void Before(const RegisterState& s, u64 address, unsigned bytes, bool write, std::array<u64, 2>) override {
    if (events++ || address != 56 || bytes != 8 || write || s.x0 != 88 || s.x9 != 48) throw 2;
  }
};
RegisterState normal_return_of(u64 target, RegisterState s, unsigned offset) {
  if (target != 72 || offset != 28 || s.x6 != target || s.accesses != 1) throw 3;
  s.x0 = 99;
  return s;
}
void return_to(u64, const RegisterState&) {}
void run(RegisterState& s) {
  unsigned site;
)" + joined + R"(
}
int main() {
  for (unsigned arm : {0u, 1u}) for (int fault : {-1, 0}) {
    RegisterState s;
    Trace trace;
    s.observer = &trace;
    s.x0 = 32; s.x1 = 88; s.x2 = arm; s.fault = fault;
    s.memory[)" + std::to_string(big ? 63 : 56) + R"(] = 72;
    try { run(s); if (fault >= 0) return 1; }
    catch (int error) { if (error != 1 || fault < 0) return 2; }
    if (trace.events != 1 || s.accesses != 1 || s.x9 != 48 ||
        s.x6 != (fault < 0 ? 72 : 0) || s.x0 != (fault < 0 ? 99 : 88)) return 3;
  }
}
)");
  const auto include = fs::path(tools.include).parent_path().parent_path().parent_path() / "include";
  cli_fixture::RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", include.string(),
                           "-c", "joined.cc", "-o", "joined.o"});
  cli_fixture::RunChecked({tools.compiler, "joined.o", "-o", "joined"});
  cli_fixture::RunChecked({"./joined"});
  floating_guest::Write("rebased.cc", cli_fixture::Read(tools.include) + R"(
#include "abcd/native/guest_field.h"
RegisterState normal_return_of(u64 target, RegisterState s, unsigned offset) {
  if (target != 16 || offset != 20 || s.accesses != 2) throw 2;
  s.x0 = 99;
  return s;
}
void return_to(u64, const RegisterState&) {}
void run(RegisterState& s) {
  unsigned site;
)" + rebased + R"(
}
struct Cursor {
static RegisterState normal_return_of(u64 target, RegisterState s, unsigned offset) {
  if (target != 16 || offset != 12 || s.accesses != 3 || s.x10 != 76) throw 2;
  s.x0 = 99;
  return s;
}
static void run(RegisterState& s) {
  unsigned site;
)" + reading_text("pair_cursor") + R"(
}
};
struct Chain {
static RegisterState normal_return_of(u64 target, RegisterState s, unsigned offset) {
  if (target != 16 || offset != 12 || s.accesses != 3 || s.x0 != 38) throw 2;
  s.x0 = 99;
  return s;
}
static void run(RegisterState& s) {
  unsigned site;
)" + cursor_chain + R"(
}
};
struct PairUpdate {
static RegisterState normal_return_of(u64 target, RegisterState s, unsigned offset) {
  if (target != 16 || offset != 8 || s.accesses != 3) throw 2;
  s.x0 = 99;
  return s;
}
static void pre(RegisterState& s) {
  unsigned site;
)" + pre + R"(
}
static void post(RegisterState& s) {
  unsigned site;
)" + reading_text("cursor_pair") + R"(
}
};
int main() {
  for (bool pre : {false, true}) for (int fault : {-1, 0, 1, 2}) {
    RegisterState s;
    const u64 old_base = pre ? 64 : 48;
    const u64 new_base = pre ? 48 : 64;
    s.x0 = 0; s.x1 = old_base; s.fault = fault;
    constexpr unsigned low = )" + std::to_string(big ? 7 : 0) + R"(;
    s.memory[48 + low] = 41;
    s.memory[56 + low] = 52;
    s.memory[72 + low / 2] = 63;
    try { (pre ? PairUpdate::pre : PairUpdate::post)(s); if (fault >= 0) return 12; }
    catch (int error) { if (error != 1 || fault < 0) return 13; }
    const bool pair_done = fault < 0 || fault == 2;
    if (s.accesses != unsigned(fault < 0 ? 3 : fault + 1) ||
        s.x1 != (pair_done ? new_base : old_base) || s.x8 != (pair_done ? 41 : 0) ||
        s.x9 != (pair_done ? 52 : 0) || s.x6 != (fault < 0 ? 63 : 0) ||
        s.x0 != (fault < 0 ? 99 : 0)) return 14;
  }
  for (int fault : {-1, 0, 1, 2}) {
    RegisterState s;
    s.x0 = 32; s.fault = fault;
    constexpr bool big = )" + string(big ? "true" : "false") + R"(;
    s.memory[32 + (big ? 3 : 0)] = 11;
    s.memory[38 + (big ? 1 : 0)] = 22;
    s.memory[42 + (big ? 3 : 0)] = 33;
    try { Chain::run(s); if (fault >= 0) return 9; }
    catch (int error) { if (error != 1 || fault < 0) return 10; }
    if (s.accesses != unsigned(fault < 0 ? 3 : fault + 1) ||
        s.x0 != (fault < 0 ? 99 : fault == 0 ? 32 : fault == 1 ? 40 : 38) ||
        s.x8 != (fault == 0 ? 0 : 11) || s.x7 != (fault == 0 || fault == 1 ? 0 : 22) ||
        s.x6 != (fault < 0 ? 33 : 0)) return 11;
  }
  for (int fault : {-1, 0, 1, 2}) {
    RegisterState s;
    s.x0 = 0; s.x2 = 16; s.fault = fault;
    constexpr unsigned low = )" + std::to_string(big ? 7 : 0) + R"(;
    s.memory[24 + low] = 44;
    s.memory[32 + low] = 72;
    s.memory[68 + low / 2] = 57;
    try { Cursor::run(s); if (fault >= 0) return 6; }
    catch (int error) { if (error != 1 || fault < 0) return 7; }
    const bool pair_done = fault < 0 || fault == 2;
    if (s.accesses != unsigned(fault < 0 ? 3 : fault + 1) ||
        s.x6 != (pair_done ? 44 : 0) || s.x7 != (pair_done ? 72 : 0) ||
        s.x9 != (fault < 0 ? 57 : 0) || s.x10 != (fault < 0 ? 76 : pair_done ? 68 : 0) ||
        s.x0 != (fault < 0 ? 99 : 0)) return 8;
  }
  for (int fault : {-1, 0, 1}) {
    RegisterState s;
    s.x0 = 34; s.x1 = 64; s.x2 = 92; s.fault = fault;
    s.memory[32] = 0x83; s.memory[33] = 0x91;
    try { run(s); if (fault >= 0) return 1; }
    catch (int error) { if (error != 1 || fault < 0) return 2; }
    if (s.x0 != (fault < 0 ? 99 : 26) || s.x1 != 92 || s.x10 != 64 ||
        s.accesses != (fault == 0 ? 1u : 2u)) return 3;
    if (s.x6 != (fault == 0 ? 0 : )" + string(big ? "0xffffffffffff8391ull" : "0xffffffffffff9183ull") + R"()) return 4;
    if (s.memory[68] != (fault < 0 ? 0x83 : 0) || s.memory[69] != (fault < 0 ? 0x91 : 0) ||
        s.memory[96] || s.memory[97]) return 5;
  }
}
)");
  cli_fixture::RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", include.string(),
                           "-c", "rebased.cc", "-o", "rebased.o"});
  cli_fixture::RunChecked({tools.compiler, "rebased.o", "-o", "rebased"});
  cli_fixture::RunChecked({"./rebased"});
  ReplayEntryField(tools, repeat_text);
  const auto adjusted = reading_text("shifted_replay");
  Require(adjusted.find("entry0_field_minus_2.load_signed_") != string::npos &&
          adjusted.find("entry0_field_minus_2.store_") != string::npos, adjusted);
  ReplayEntryField(tools, adjusted);
  const string order = big ? "be" : "le";
  const string field = "entry0_field_minus_2";
  const auto declaration = repeat_text.find("const abcd::native::GuestField<16> " + field + "{s.x0 - 2ull};");
  const auto signed_read = repeat_text.find(field + ".load_signed_" + order + "<64>(s)");
  const auto unsigned_read = repeat_text.find(field + ".load_" + order + "(s)");
  const auto store = repeat_text.find(field + ".store_" + order + "(s, ");
  Require(declaration < signed_read && signed_read < unsigned_read && unsigned_read < store &&
          store != string::npos && repeat_text.find("entry1_field_0") == string::npos, repeat_text);
  for (auto symbol : {"expired", "conflict"})
    Require(reading_text(symbol).find("entry0_field_0") == string::npos, reading_text(symbol));
  const auto branch = reading_text("choice");
  Require(branch.find("const abcd::native::GuestField<32> entry0_field_0{s.x0};") != string::npos &&
          branch.find("entry0_field_0.load_" + order) != string::npos &&
          branch.find("entry0_field_0.store_" + order) != string::npos, branch);
  Require(repeated.size() == 2 && repeated[0].at("register") == 0 && !repeated[0].contains("members") &&
          repeated[0].contains("repeated_access") &&
          repeated[0].at("repeated_access") == Json{{"bits", 16}, {"displacement", -2}, {"sites", 3},
              {"read", true}, {"write", true}, {"uses", {{"sign_to_64", true}, {"zero_to_32", true}}}} &&
          repeated[1].at("fixed_access").at("bits") == 32, repeated.dump());
  const auto& choice = bases_of("choice").front().at("repeated_access");
  Require(choice.at("sites") == 2 && choice.at("read") && choice.at("write") &&
          !choice.contains("uses"), choice.dump());
  const auto& conflict = bases_of("conflict").front();
  Require(!conflict.contains("repeated_access") && !conflict.contains("fixed_access") &&
          !conflict.contains("members"), conflict.dump());
  const auto& expired = bases_of("expired").front();
  Require(expired.at("fixed_access").at("read") && !expired.at("write") &&
          !expired.contains("repeated_access"), expired.dump());
  const auto& route = rows.at("repeat_route").at("reading");
  const auto route_text = cli_fixture::Read(std::filesystem::path(output) / route.at("path").get<string>());
  Require(route_text.find("3 sites {-2:16RW (sign-extend to 64, zero-extend to 32)}") != string::npos &&
          route_text.find("at SP(") == string::npos, route_text);
  const auto body = cli_fixture::Read(std::filesystem::path(output) / through.at("path").get<string>());
  for (unsigned i = 0; i < 2; ++i) {
    const auto& site = through.at("calls").at(i);
    const auto& uses = site.at("image_address_uses");
    Require(uses.at("entry") == rows.at(i ? "derive" : "forward").at("id") &&
            !uses.contains("callee_base_evidence") && !site.contains("address_operands") &&
            uses.at(i ? "callee_derived_evidence" : "callee_forwarded_evidence") ==
                (i ? "derived_address_inputs" : "forwarded_address_inputs") &&
            body.find(i ? "derived reg[1] (indexed read)" : "forwarded reg[1] (read)") != string::npos,
            body + site.dump());
  }
  for (const string symbol : {"route", "indirect", "interior", "tail", "external"}) {
    const auto& row = rows.at(symbol);
    const auto& view = row.at("reading");
    const auto& call = view.at("calls").front();
    const auto text = cli_fixture::Read(std::filesystem::path(output) / view.at("path").get<string>());
    const bool expected = symbol != "interior" && symbol != "external";
    Require(!call.contains("entry_interface") && !call.contains("callee_base_evidence") &&
            !call.contains("address_operands") && call.contains("image_address_uses") == expected &&
            !row.at("call_summary").at("calls").front().contains("image_address_uses") &&
            (text.find("image implementation bases only") != string::npos) == expected, call.dump() + text);
    if (!expected) continue;
    const auto& bases = call.at("image_address_uses");
    const bool tail = symbol == "tail";
    Require(bases.at("entry") == rows.at(tail ? "reader" : "open_reader").at("id") &&
            !bases.at("binding_verified") &&
            bases.at("callee_base_evidence") == (tail ? "address_inputs" : "reading.entry_bases") &&
            call.contains("image_interface") == tail, call.dump() + text);
    Require(text.find(tail ? "reg[3] (read)" : "reg[0] (read) fixed access {+12:32R}, reg[1] (write) fixed access {+2:16W}") !=
                string::npos && text.find("fixed access at SP") == string::npos, text);
  }
}

void ShiftedArrays(const Tools& tools, bool big) {
  const string name = big ? "arrays-be" : "arrays-le";
  const string output = name + "-out";
  floating_guest::Assemble(name,
      Function("multiple", "add x9,x0,#13\nsub x10,x0,#8\nmov x11,x9\n"
               "ldr w6,[x9,w1,sxtw #2]\nstr w6,[x10,x2,lsl #2]\n"
               "ldr w7,[x11,w1,uxtw #2]\nstr w7,[x0,x2,lsl #2]\nblr x3\nret") +
      Function("adjusted", "add x9,x4,#16\nldr w0,[x9,w1,uxtw #2]\nblr x3\nret") +
      Function("variable", "add x9,x4,x2\nldr w0,[x9,w1,uxtw #2]\nblr x3\nret") +
      Function("expired", "sub x9,x4,#16\nblr x3\nldr w0,[x9,w1,uxtw #2]\nret") +
      Function("narrow", "add w9,w4,#16\nldr w0,[x9,w1,uxtw #2]\nblr x3\nret") +
      Function("unnatural", "add x9,x4,#16\nldr w0,[x9,x1]\nblr x3\nret") +
      Function("mixed_steps", "ldr w0,[x4,x1]\nldr w2,[x4,x1,lsl #2]\n"
               "str w0,[x4,x2]\nblr x3\nret") +
      Function("loaded_steps", "ldr x8,[x6,#8]\nldrsw x0,[x8,w1,sxtw]\nldr w2,[x8,x3,lsl #2]\n"
               "strh w2,[x8,x4]\nblr x5\nldr x8,[x6,#8]\nldr w7,[x8,x4]\nret") +
      Function("loaded_widths", "ldr x8,[x6,#8]\nldr w0,[x8,x3,lsl #2]\n"
               "ldr x2,[x8,x4,lsl #3]\nblr x5\nret") +
      Function("killed_pointer", "ldr x8,[x6,#8]\nblr x5\nldr w7,[x8,x4]\nret") +
      Function("moving_base", "blr x5\nmov x9,x0\n1: ldrsw x10,[x9,w1,sxtw]\n"
               "str w10,[x9,x2,lsl #2]\nadd x9,x9,#16\nsub x3,x3,#1\ncbnz x3,1b\nret") +
      Function("reply_index", "blr x5\nldr w9,[x19,#4]\nldr w10,[x19,#8]\n"
               "str w10,[x19,w2,uxtw #2]\nret") +
      Function("pair_store", "ldp x8,x9,[x6]\nstr w0,[x9,x8,lsl #2]\nblr x5\nret") +
      Function("byte_offsets", "sub x9,x4,#8\nmov x10,x9\nmov x4,x5\n"
               "str x0,[x10,w1,sxtw]\nldr w2,[x9,w3,uxtw]\nblr x6\nret") +
      Function("byte_conflict", "cbz x2,1f\nadd x9,x4,#8\nb 2f\n1: add x9,x5,#8\n"
               "2: ldr w0,[x9,x1]\nblr x3\nret"), big);
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "--no-relax",
                           "-o", name, name + ".o"});
  const auto rows = Entries(tools, name, output);
  const auto body = [&](const string& symbol) {
    return cli_fixture::Read(fs::path(output) / rows.at(symbol).at("reading").at("path").get<string>());
  };
  const auto text = body("multiple");
  const string positive = "GuestArray<32> entry0_plus_13_elements32{s.x0 + 13ull}";
  Require(text.find(positive) != string::npos && text.find(positive) == text.rfind(positive) &&
          text.find("GuestArray<32> entry0_minus_8_elements32{s.x0 - 8ull}") != string::npos &&
          text.find("GuestArray<32> entry0_elements32{s.x0}") != string::npos, text);
  const auto& base = rows.at("multiple").at("reading").at("entry_bases").front();
  Require(base.at("register") == 0 && base.at("read") && base.at("write") && base.at("indexed") &&
          base.at("strides_bytes") == Json::array({4}) && !base.contains("members"), base.dump());
  const auto single = body("adjusted");
  Require(single.find("entry4_plus_16_elements32[u32(s.x1)].load_") != string::npos &&
          single.find("at(+4, read_u32(entry4_plus_16_elements32[u32(s.x1)]))") != string::npos &&
          single.find("entry4_elements32") == string::npos, single);
  for (auto symbol : {"variable", "expired", "narrow", "unnatural", "byte_offsets", "byte_conflict"})
    Require(body(symbol).find("_elements32") == string::npos, body(symbol));
  for (auto symbol : {"unnatural", "byte_offsets"}) {
    const auto& reading = rows.at(symbol).at("reading");
    Require(reading.contains("entry_bases"), reading.dump());
    const auto& bases = reading.at("entry_bases");
    const auto& input = bases.front();
    Require(bases.size() == 1 && input.at("register") == 4 && input.at("read") &&
            input.at("write") == (string(symbol) == "byte_offsets") && input.at("indexed") &&
            !input.contains("strides_bytes") && !input.contains("fixed_access") &&
            !input.contains("members") && body(symbol).find("GuestArray<") == string::npos,
            reading.dump());
  }
  for (auto symbol : {"variable", "expired", "narrow", "byte_conflict"})
    Require(!rows.at(symbol).at("reading").contains("entry_bases"), rows.at(symbol).dump());
  const auto mixed = body("mixed_steps");
  const string byte_view = "AddressArray<1, abcd::native::GuestField<32>> entry4_byte_offsets32{s.x4}";
  Require(mixed.find(byte_view) != string::npos && mixed.find(byte_view) == mixed.rfind(byte_view) &&
          mixed.find("GuestArray<32> entry4_elements32{s.x4}") != string::npos &&
          rows.at("mixed_steps").at("reading").at("entry_bases").front().at("strides_bytes") ==
              Json::array({4}), mixed);
  const auto bytes = body("byte_offsets");
  Require(bytes.find("entry4_minus_8_byte_offsets64{s.x4 - 8ull}") != string::npos &&
          bytes.find("entry4_minus_8_byte_offsets32[u32(s.x3)].load_") != string::npos, bytes);
  const auto shifted = body("unnatural");
  Require(shifted.find("at(+4, read_u32(entry4_plus_16_byte_offsets32[") != string::npos, shifted);
  const auto loaded = body("loaded_steps");
  Require(loaded.find("elements1_byte_offsets32[") != string::npos &&
          loaded.find("elements1_byte_offsets16[") != string::npos &&
          loaded.find("elements1[") != string::npos &&
          loaded.find("elements6_byte_offsets32[") != string::npos, loaded);
  const auto widths = body("loaded_widths");
  Require(widths.find("elements1_u32[") != string::npos &&
          widths.find("elements1_u64[") != string::npos, widths);
  Require(body("killed_pointer").find("elements1_byte_offsets") == string::npos, body("killed_pointer"));
  const auto moving = body("moving_base");
  Require(moving.find("AddressArray<1, abcd::native::GuestField<32>>{") != string::npos &&
          moving.find("].load_signed_") != string::npos &&
          moving.find("GuestArray<32>{") != string::npos && moving.find("].store_") != string::npos &&
          !rows.at("moving_base").at("reading").contains("entry_bases"), moving);
  const auto reply = body("reply_index");
  Require(reply.find("GuestArray<32>{base_x19_after_call1.address}[") != string::npos, reply);
  const auto pair_store = body("pair_store");
  Require(pair_store.find("GuestArray<32>{u64(pair_at_1[1])}[u64(pair_at_1[0])].store_") !=
              string::npos, pair_store);
  floating_guest::Write("arrays.cc", "#define ABCD_TEST_ACCESS_TRACE\n" + cli_fixture::Read(tools.include) + R"(
#include "abcd/native/guest_field.h"
struct Trace : RegisterState::AccessObserver {
  unsigned events = 0;
  void Before(const RegisterState& s, u64 address, unsigned bytes, bool write, std::array<u64, 2>) override {
    // The two loads extend the same low word in different ways.
    const u64 expected[]{s.x1 == 1 ? 49ull : 41ull, 36, s.x1 == 1 ? 49ull : 45ull + 4 * 0xffffffffull, 44};
    if (events >= 4 || expected[events] != address || bytes != 4 || write != bool(events % 2)) throw 2;
    ++events;
  }
};
constexpr bool big = )" + (big ? "true" : "false") + R"(;
RegisterState normal_return_of(u64 target, RegisterState s, unsigned at) {
  if (at == 0 && target == 16 && !s.accesses) {
    s.x0 = 25; s.x1 = 0xffffffffull; s.x2 = 2; s.x3 = 2;
    return s;
  }
  if (at == 16 && target == 16 && s.accesses == 4) {
    s.memory[16 + (big ? 7 : 0)] = 69;
    s.x8 = 0;
    return s;
  }
  if (at == 20 && target == 16 && s.accesses == 2) {
    s.x6 = 99;
    return s;
  }
  if (target != 16 || at != 28 || s.accesses != 4) throw 3;
  s.x3 = 99;
  return s;
}
void return_to(u64, const RegisterState&) {}
void run(RegisterState& s) {
  unsigned site;
)" + text + R"(
}
void byte_access(RegisterState& s) {
  unsigned site;
)" + bytes + R"(
}
void loaded_access(RegisterState& s) {
  unsigned site;
)" + loaded + R"(
}
void moving_access(RegisterState& s) {
  unsigned site;
)" + moving + R"(
}
struct MovingTrace : RegisterState::AccessObserver {
  unsigned events = 0;
  void Before(const RegisterState&, u64 address, unsigned width, bool write, std::array<u64, 2>) override {
    const u64 addresses[]{24, 33, 40, 49};
    if (events >= 4 || address != addresses[events] || width != 4 || write != bool(events % 2))
      throw 6;
    ++events;
  }
};
struct PointerTrace : RegisterState::AccessObserver {
  unsigned events = 0;
  void Before(const RegisterState&, u64 address, unsigned width, bool write, std::array<u64, 2>) override {
    const u64 addresses[]{16, 40, 45, 52, 16, 80};
    const unsigned widths[]{8, 4, 4, 2, 8, 4};
    if (events >= 6 || address != addresses[events] || width != widths[events] ||
        write != (events == 3)) throw 5;
    ++events;
  }
};
struct ByteTrace : RegisterState::AccessObserver {
  unsigned events = 0;
  void Before(const RegisterState& s, u64 address, unsigned width, bool write, std::array<u64, 2>) override {
    if (s.x4 != s.x5 || events >= 2 || write != (events == 0) ||
        address != (write ? 40 : 42) || width != (write ? 8 : 4)) throw 4;
    ++events;
  }
};
int main() {
  for (int fault = -1; fault < 4; ++fault) {
    RegisterState s;
    MovingTrace trace;
    s.observer = &trace;
    s.x5 = 16;
    s.memory[24] = 23; s.memory[40] = 37;
    s.fault = fault;
    try { moving_access(s); if (fault >= 0) return 12; }
    catch (int error) { if (error != 1 || fault < 0) return 13; }
    if (s.accesses != trace.events || trace.events != unsigned(fault < 0 ? 4 : fault + 1) ||
        s.memory[33] != (fault < 0 || fault > 1 ? 23 : 0) ||
        s.memory[49] != (fault < 0 ? 37 : 0)) return 14;
  }
  for (int fault = -1; fault < 6; ++fault) {
    RegisterState s;
    PointerTrace trace;
    s.observer = &trace;
    s.x6 = 8; s.x1 = 0xffffffffull; s.x3 = 1; s.x4 = 11; s.x5 = 16; s.x7 = 0;
    s.memory[16 + (big ? 7 : 0)] = 41;
    s.memory[40 + (big ? 0 : 3)] = 128;
    s.memory[45 + (big ? 3 : 0)] = 23;
    s.memory[80 + (big ? 3 : 0)] = 37;
    s.fault = fault;
    try { loaded_access(s); if (fault >= 0) return 9; }
    catch (int error) { if (error != 1 || fault < 0) return 10; }
    if (s.accesses != trace.events || trace.events != unsigned(fault < 0 ? 6 : fault + 1) ||
        s.x7 != (fault < 0 ? 37 : 0) || s.memory[52 + big] != (fault < 0 || fault > 3 ? 23 : 0) ||
        ((fault < 0 || fault > 1) && s.x0 != 0xffffffff80000000ull)) return 11;
  }
  for (bool wrap : {false, true}) for (int fault : {-1, 0, 1}) {
    RegisterState s;
    ByteTrace trace;
    s.observer = &trace;
    s.x4 = wrap ? 4 : 49;
    s.x1 = wrap ? 44 : 0xffffffffull;
    s.x3 = (1ull << 32) + (wrap ? 46 : 1);
    s.x6 = 16;
    s.x0 = 0x1122334455667788ull;
    s.x2 = 93;
    s.fault = fault;
    try { byte_access(s); if (fault >= 0) return 6; }
    catch (int error) { if (error != 1 || fault < 0) return 7; }
    if (s.accesses != trace.events || trace.events != (fault == 0 ? 1u : 2u) ||
        s.x2 != (fault < 0 ? 0x33445566ull : 93) || s.x6 != (fault < 0 ? 99 : 16) ||
        (s.memory[40] == 0) != (fault == 0)) return 8;
  }
  for (int fault = -1; fault < 4; ++fault) {
    RegisterState s;
    Trace trace;
    s.observer = &trace;
    s.x0 = 32; s.x1 = fault == 2 ? 0xffffffffull : 1; s.x2 = 3;
    s.memory[49] = 17; s.memory[41] = 29; s.fault = fault;
    try { run(s); if (fault >= 0) return 1; }
    catch (int error) { if (error != 1 || fault < 0) return 2; }
    if (trace.events != unsigned(fault < 0 ? 4 : fault + 1) || s.accesses != trace.events) return 3;
    if (s.memory[36] != (fault == 2 ? 29 : fault < 0 || fault > 1 ? 17 : 0)) return 4;
    if (s.memory[44] != (fault < 0 ? 17 : 0) || s.x3 != (fault < 0 ? 99 : 16)) return 5;
  }
}
)");
  const auto include = fs::path(tools.include).parent_path().parent_path().parent_path() / "include";
  cli_fixture::RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", include.string(),
                           "-c", "arrays.cc", "-o", "arrays.o"});
  cli_fixture::RunChecked({tools.compiler, "arrays.o", "-o", "arrays"});
  cli_fixture::RunChecked({"./arrays"});
}

void RepeatedFieldScale(const Tools& tools, bool big) {
  const string name = big ? "repeat-be" : "repeat-le";
  const string output = name + "-out";
  constexpr unsigned counts[] = {2, 200, 201, 400, 800};
  string program;
  for (auto count : counts) {
    const auto id = std::to_string(count);
    const string reads = ".rept " + id + "\nldr w8,[x2,#12]\n.endr\n";
    const string joins = ".rept " + id + "\ncbz x1,1f\nadd x9,x2,#8\n1: ldr w8,[x9,#4]\n.endr\nblr x3\nret";
    const string adjusted = ".rept " + id + "\ncbz x1,1f\nadd x9,x2,#8\n1: add x9,x9,#4\n"
                            "ldr w8,[x9]\nsub x9,x9,#4\n.endr\nblr x3\nret";
    string arrays;
    for (unsigned i = 1; i <= count; ++i)
      arrays += "add x9,x4,#" + std::to_string(i) + "\nldr w8,[x9,x1,lsl #2]\nstr w8,[x9,x2,lsl #2]\n";
    program += ".hidden reads" + id + "\n" +
               Function("joins" + id, "add x9,x2,#8\n" + joins) +
               Function("diverging" + id, "add x9,x2,#16\n" + joins) +
               Function("adjusted" + id, "add x9,x2,#8\n" + adjusted) +
               Function("conflicting" + id, "add x9,x2,#16\n" + adjusted) +
               Function("arrays" + id, arrays + "blr x3\nret") +
               Function("cursors" + id, ".rept " + id +
                        "\nldrb w8,[x2],#1\n.endr\nldr w6,[x2,#4]\nblr x3\nret") +
               Function("steps" + id, "mov x9,x2\n.rept " + id +
                        "\nadd x9,x9,#8\n.endr\nldr x8,[x9,#8]\nblr x3\nret") +
               Function("reads" + id, reads + "blr x3\nret") +
               Function("caller" + id, "add x2,sp,#16\nbl reads" + id + "\nret") +
               Function("overlap" + id, reads + "strh w8,[x2,#14]\nblr x3\nret");
  }
  floating_guest::Assemble(name, program, big);
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "--no-relax",
                           "-o", name, name + ".o"});
  const auto rows = Entries(tools, name, output);
  for (auto count : counts) {
    const auto id = std::to_string(count);
    const auto& base = rows.at("reads" + id).at("reading").at("entry_bases").front();
    const auto& joined = rows.at("joins" + id).at("reading").at("entry_bases").front();
    const auto& adjusted = rows.at("adjusted" + id).at("reading").at("entry_bases").front();
    Require(adjusted == joined && !rows.at("conflicting" + id).at("reading").contains("entry_bases"),
            adjusted.dump());
    Require(joined.at("register") == 2 && joined.at("repeated_access").at("sites") == count &&
            joined.at("repeated_access").at("displacement") == 12 &&
            !rows.at("diverging" + id).at("reading").contains("entry_bases"), joined.dump());
    const auto& steps = rows.at("steps" + id).at("reading").at("entry_bases").front();
    const auto& cursor_base = rows.at("cursors" + id).at("reading").at("entry_bases").front();
    const auto& fields = cursor_base.at("members");
    Require(cursor_base.at("register") == 2 && fields.size() == count + 1 &&
            fields.back().at("displacement") == count + 4, cursor_base.dump());
    for (unsigned i = 0; i < count; ++i)
      Require(fields[i].at("displacement") == i && fields[i].at("bits") == 8, fields[i].dump());
    const auto& array_view = rows.at("arrays" + id).at("reading");
    const auto array_text = cli_fixture::Read(fs::path(output) / array_view.at("path").get<string>());
    const auto& arrays = array_view.at("entry_bases").front();
    Require(arrays.at("register") == 4 && arrays.at("strides_bytes") == Json::array({4}), arrays.dump());
    const string prefix = "GuestArray<32> entry4_plus_";
    std::size_t cursor = 0;
    for (unsigned i = 1; i <= count; ++i) {
      const auto position = array_text.find(prefix, cursor);
      const string expected = prefix + std::to_string(i) + "_elements32{s.x4 + " + std::to_string(i) + "ull}";
      Require(position != string::npos && array_text.compare(position, expected.size(), expected) == 0, expected);
      cursor = position + expected.size();
    }
    Require(array_text.find(prefix, cursor) == string::npos, id);
    Require(steps.at("register") == 2 && steps.at("fixed_access").at("displacement") == (count + 1) * 8,
            steps.dump());
    const auto loads = cli_fixture::Read(fs::path(output) /
        rows.at("reads" + id).at("reading").at("path").get<string>());
    const string load = big ? "entry2_field_12.load_be(s)" : "entry2_field_12.load_le(s)";
    unsigned events = 0;
    for (auto pos = loads.find(load); pos != string::npos; pos = loads.find(load, pos + load.size())) ++events;
    Require(events == count && loads.find("GuestField<32> entry2_field_12") != string::npos &&
            loads.find("GuestField<32> entry2_field_12") ==
            loads.rfind("GuestField<32> entry2_field_12"), loads);
    const auto& conflict = rows.at("overlap" + id).at("reading").at("entry_bases").front();
    const auto& view = rows.at("caller" + id).at("reading");
    const auto text = cli_fixture::Read(fs::path(output) / view.at("path").get<string>());
    Require(base.at("repeated_access").at("sites") == count &&
            !conflict.contains("repeated_access") && !conflict.contains("members") &&
            !conflict.contains("fixed_access") &&
            text.find(id + " sites at SP(+0) {+28:32R}") != string::npos, base.dump() + conflict.dump() + text);
  }
}

void LocalText(const Tools& tools, bool big) {
  const string name = big ? "local-text-be" : "local-text-le";
  const string output = name + "-out";
  const auto caller = [](const string& symbol, const string& prepare, const string& target) {
    return Function(symbol, "blr x6\n" + prepare + "\nbl " + target + "\nret");
  };
  floating_guest::Assemble(name,
      caller("direct", "adr x2,.Ltext", "reader") +
      caller("page", "adrp x8,.Ltext\nadd x2,x8,:lo12:.Ltext", "reader") +
      caller("copied", "adr x9,.Ltext+3\nmov x2,x9\nmov x9,x1", "reader") +
      caller("mutable_data", "adr x2,.Lmutable", "reader") +
      caller("integer", "adr x2,.Ltext", "number") +
      caller("dynamic", "adr x9,.Ltext\nadd x2,x9,x1", "reader") +
      caller("local_code", "adr x2,.Lservice", "reader") +
      caller("page_code", "adrp x8,.Lservice\nadd x2,x8,:lo12:.Lservice", "number") +
      Function("service", ".Lservice: nop\nadd x0,x0,#1\nret") +
      Function("inside_call", "bl .Lservice+4\nret") +
      Function("inside_tail", "mov x1,x0\nb .Lservice+8") +
      Function("inside_data", "bl .Lliteral\nret") +
      Function("with_data", "ret\n.Lliteral: .word 0") +
      Function("external_code", "adr x9,.Lservice\nmov x2,x9\nmov x9,x1\nbl observer\nret") +
      Function("tail_code", "adrp x9,.Lservice+4\nadd x2,x9,:lo12:.Lservice+4\nb observer") +
      Function("unaligned", "adr x2,.Lservice+1\nbl observer\nret") +
      Function("replaced", "adr x2,.Lservice\nmov w2,w1\nbl observer\nret") +
      Function("product_input", "madd x2,x8,x9,x10\nmov x10,x11\nbl number\nret") +
      Function("select_site", "cbz x6,2f\n1: add x7,x7,#1\n2: cbnz x7,1b\n"
               "cmp x8,#0\ncsel x2,x9,x10,eq\ncmp x11,#1\nbl number\nret") +
      Function("carry_site", "cbz x6,2f\n1: add x7,x7,#1\n2: cbnz x7,1b\n"
               "cmp x8,#0\nadc w2,w9,w10\ncmp x11,#1\nbl number\nret") +
      ".hidden reader,number\n" +
      Function("reader", "ldr w8,[x2]\nldr w9,[x2,#4]\nadd w0,w8,w9\nret") +
      Function("number", "eor x0,x2,#3\nret") +
      ".section .rodata\n.Ltext: .byte 228,184,173,97,98,99,100,101,102,10,0\n"
      ".data\n.Lmutable: .asciz \"mutable\"\n", big);
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "--no-relax",
              "-o", name, name + ".o"});
  const auto rows = Entries(tools, name, output);
  const auto& product = rows.at("product_input").at("reading").at("calls").back();
  for (const auto* symbol : {"select_site", "carry_site"}) {
    const auto& view = rows.at(symbol).at("reading");
    const auto& slot = view.at("calls").back().at("input_origins").front();
    const auto text = cli_fixture::Read(std::filesystem::path(output) / view.at("path").get<string>());
    const string expression = string(symbol) == "select_site" ? "(s.z) ? s.x9 : s.x10"
                                                             : "u32(u32(s.x9) + u32(s.x10) + s.c)";
    Require(slot.at("register") == 2 && slot.at("definition_offset") == 16 &&
            slot.at("evaluation") == "definition" && slot.value("expression", "") == expression &&
            text.find("at(+16, " + expression + ")") != string::npos, slot.dump() + text);
  }
  const auto& value = product.at("input_origins").front();
  Require(value.at("register") == 2 && value.at("definition_offset") == 0 &&
          value.at("evaluation") == "definition" &&
          value.at("expression") == "s.x10 + s.x8 * s.x9", product.dump());
  for (const string symbol : {"inside_call", "inside_tail", "inside_data"}) {
    const auto& row = rows.at(symbol);
    const auto& view = row.at("reading");
    const auto& call = view.at("calls").back();
    const auto& edge = row.at("call_summary").at("calls").back();
    const auto text = cli_fixture::Read(std::filesystem::path(output) / view.at("path").get<string>());
    const bool code = symbol != "inside_data";
    Require(!row.contains("source") && !edge.contains("function") && edge.at("implementation") == "unknown" &&
            !call.contains("entry_interface") && call.contains("target_location") == code &&
            (text.find("physical location function_") != string::npos) == code, row.dump() + text);
    if (!code) continue;
    const auto& location = call.at("target_location");
    const auto offset = symbol == "inside_call" ? 4 : 8;
    Require(location.at("scope") == "physical_only" && location.at("function") == rows.at("service").at("id") &&
            location.at("byte_offset") == offset && location.at("linked_target_va") == edge.at("target_va") &&
            text.find("physical location " + rows.at("service").at("id").get<string>() + " +" +
                      std::to_string(offset) + " (binding unknown)") != string::npos, text);
  }
  for (const string symbol : {"local_code", "page_code", "external_code", "tail_code", "unaligned", "replaced"}) {
    const auto& row = rows.at(symbol);
    const auto& view = row.at("reading");
    const auto& call = view.at("calls").back();
    const auto text = cli_fixture::Read(std::filesystem::path(output) / view.at("path").get<string>());
    const bool expected = symbol != "unaligned" && symbol != "replaced";
    Require((text.find("physical location function_") != string::npos) == expected &&
            row.at("call_summary").dump().find("code_location") == string::npos, call.dump() + text);
    if (!expected) {
      Require(call.dump().find("code_location") == string::npos, call.dump());
      continue;
    }
    const bool local = symbol == "local_code" || symbol == "page_code";
    const bool interior = symbol == "tail_code";
    const bool page = interior || symbol == "page_code";
    const auto& values = call.at(local ? "input_origins" : "pre_transfer_values");
    const auto& location = values.front().at("code_location");
    Require(values.front().at("register") == 2 && location.at("scope") == "physical_only" &&
            location.at("function") == rows.at("service").at("id") &&
            location.at("byte_offset") == (interior ? 4 : 0) &&
            location.at("linked_target_va") == rows.at("service").at("va").get<uint64_t>() + (interior ? 4 : 0) &&
            location.at("requires_bias_multiple_of") == (page ? 4096 : 1) &&
            (local || !call.contains("function")), call.dump() + text);
  }
  for (const string symbol : {"direct", "page", "copied", "mutable_data", "integer", "dynamic"}) {
    const auto& row = rows.at(symbol);
    const auto& view = row.at("reading");
    const auto& call = view.at("calls").back();
    const auto text = cli_fixture::Read(std::filesystem::path(output) / view.at("path").get<string>());
    Require(call.contains("input_origins") && call.at("input_origins").size() == 1 &&
            !row.at("call_summary").at("calls").back().contains("input_origins"), call.dump() + text);
    const auto& origin = call.at("input_origins").front();
    const bool ascii = symbol == "copied", utf8 = symbol == "direct" || symbol == "page";
    Require(origin.at("register") == 2 && origin.contains("initial_ascii") == ascii &&
            origin.contains("initial_utf8") == utf8 &&
            (text.find("reg[2] [initial ") != string::npos) == (ascii || utf8), call.dump() + text);
    if (!ascii && !utf8) continue;
    const auto& note = origin.at(ascii ? "initial_ascii" : "initial_utf8");
    Require(note.at("text") == (ascii ? "abcdef\n" : "中abcdef\n") &&
            note.at("requires_bias_multiple_of") == (symbol == "page" ? 4096 : 1) &&
            origin.at("definition_offset") == (symbol == "direct" ? 4 : 8) &&
            text.find(note.at("text").dump()) != string::npos, text);
  }
}

void ReadingControl(const Tools& tools, bool big) {
  const auto program =
      Function("register_local", "adr x9,open_base\nadd x0,sp,#16\nblr x9\nret") +
      Function("register_replaced", "adr x9,open_base\nmov x9,x6\nadd x0,sp,#16\nblr x9\nret") +
      Function("before_base", "mov x0,x5\nbl open_base\nret") +
      Function("open_base", "ldr w7,[x0]\nstr w7,[x0,#4]\nblr x3\nret") +
      Function("after_base", "blr x2\nb open_base") +
      Function("narrow_base", "mov w0,w5\nbl open_base\nret") +
      Function("expired_base", "mov x0,x5\nblr x4\nbl open_base\nret") +
      Function("offset_base", "add x0,x5,#24\nbl open_base\nret") +
      Function("stack_base", "add x0,sp,#16\nsub sp,sp,#32\nbl open_base\nadd sp,sp,#32\nret") +
      Function("moved_stack", "add x0,sp,#16\nsub sp,sp,#32\nbl open_base\nadd sp,sp,#32\nadd x0,sp,#8\nbl reversed_fields\nret") +
      Function("branch_stack", "add x0,sp,#8\ncbz w1,1f\nmov w2,#4\n1: bl open_base\nadd x0,sp,#24\nbl reversed_fields\nret") +
      Function("dual_stack", "add x2,sp,#24\nadd x0,sp,#8\nbl two_fields\nret") +
      Function("two_fields", "ldr w8,[x0]\nldr w9,[x0,#4]\nstr w8,[x2]\nstr w9,[x2,#4]\nblr x3\nret") +
      Function("shared_stack", "add x0,sp,#8\nbl open_base\nadd x0,sp,#24\nbl reversed_fields\nret") +
      Function("reversed_fields", "str w7,[x0]\nldr w7,[x0,#4]\nblr x3\nret") +
      Function("dense_fields", "ldr w7,[x0]\nldr w8,[x0,#4]\nstr w8,[x0,#8]\nblr x3\nret") +
      Function("subset_first", "add x0,sp,#16\nbl other_fields\nadd x0,sp,#32\nbl dense_fields\nret") +
      Function("subset_last", "add x0,sp,#16\nbl dense_fields\nadd x0,sp,#32\nbl other_fields\nret") +
      Function("middle_word", "ldr w7,[x0]\nldr w8,[x0,#4]\nstr w8,[x0,#12]\nblr x3\nret") +
      Function("middle_half", "ldr w7,[x0]\nldrh w8,[x0,#4]\nstr w8,[x0,#12]\nblr x3\nret") +
      Function("all_words", "ldr w7,[x0]\nldr w8,[x0,#4]\nldr w9,[x0,#8]\nstr w8,[x0,#12]\nblr x3\nret") +
      Function("late_conflict", "add x0,sp,#16\nbl middle_word\nadd x0,sp,#32\nbl all_words\nadd x0,sp,#48\nbl middle_half\nret") +
      Function("reuse_exact", "add x0,sp,#16\nbl other_fields\nadd x0,sp,#32\nbl dense_fields\nadd x0,sp,#48\nbl dense_fields\nret") +
      Function("width_conflict", "add x0,sp,#16\nbl middle_word\nadd x0,sp,#32\nbl middle_half\nret") +
      Function("different_stack", "add x0,sp,#8\nbl open_base\nadd x0,sp,#8\nbl other_fields\nret") +
      Function("other_fields", "ldr w7,[x0]\nstr w7,[x0,#8]\nblr x3\nret") +
      Function("below_stack", "sub x0,sp,#16\nbl open_base\nret") +
      Function("stack_pair", "blr x5\nadd x1,sp,#32\nadd x2,sp,#48\nbl copy_fields\nret") +
      Function("stack_reader", "blr x6\nadd x2,sp,#32\nbl address_reader\nret") +
      Function("stack_copy", "add x8,sp,#24\nsub sp,sp,#32\nmov x0,x8\nmov x8,x3\nbl open_base\nadd sp,sp,#32\nret") +
      Function("stack_adjust", "blr x6\nadd x8,sp,#16\nsub sp,sp,#32\nsub x2,x8,#24\nbl address_reader\nadd sp,sp,#32\nret") +
      Function("stack_truncate", "add x8,sp,#24\nmov w0,w8\nbl open_base\nret") +
      Function("stack_dynamic", "add x8,sp,#24\nadd x0,x8,x3\nbl open_base\nret") +
      Function("stack_conflict", "add x8,sp,#24\ncbz x1,1f\nadd x8,sp,#24\n1: mov x0,x8\nbl open_base\nret") +
      Function("stack_loop", "1: add x8,sp,#24\ncbnz x1,1b\nmov x0,x8\nbl open_base\nret") +
      Function("stack_saved", "add x19,sp,#24\nsub x19,x19,#8\nblr x3\nadd x0,x19,x2\nret") +
      Function("loaded_target", "ldr x9,[x0,#8]\nblr x9\nret") +
      Function("loaded_copy", "ldr x9,[x0,#8]\nmov x10,x9\nblr x10\nret") +
      Function("loaded_saved_base", "mov x19,x0\nmov x0,x2\nldr x9,[x19,#8]\nmov x10,x9\nblr x10\nret") +
      Function("loaded_lost_base", "mov x19,x0\nblr x3\nldr x9,[x19,#8]\nmov x10,x9\nblr x10\nret") +
      Function("loaded_offset", "ldr x9,[x0,#8]\nsub x10,x9,#24\nldr w8,[x10,#4]\nblr x3\nret") +
      Function("loaded_post", "ldr x9,[x0,#8]\nldr w8,[x9],#4\nblr x3\nret") +
      Function("loaded_post_jump", "ldr x9,[x0,#8]\nldr w8,[x9],#4\nbr x3") +
      Function("cursor_pre_jump", "ldr x9,[x0,#8]!\nmov x12,x9\nbr x12") +
      Function("cursor_post_jump", "mov x8,x0\nldr x10,[x8],#16\nbr x10") +
      Function("cursor_base_jump", "mov x8,x0\nldr x10,[x8],#16\nbr x8") +
      Function("cursor_narrow_jump", "mov x8,x0\nldr w10,[x8],#16\nbr x10") +
      Function("cursor_kill_jump", "mov x8,x0\nldr x10,[x8],#16\nmov x10,x2\nbr x10") +
      Function("loaded_pre", "ldr x9,[x0,#8]\nmov x10,x9\nstrh w8,[x10,#-2]!\nblr x3\nret") +
      Function("loaded_vector", "ldr x9,[x0,#8]\nldr q9,[x9],#16\nblr x3\nret") +
      Function("loaded_pair", "ldr x9,[x0,#8]\nldp x6,x7,[x9,#16]!\nblr x3\nret") +
      Function("loaded_unscaled", "ldr x9,[x0,#8]\nmov x10,x9\nldr w8,[x10,x1]\nblr x3\nret") +
      Function("loaded_index", "ldr x9,[x0,#8]\nldr w8,[x1,x9]\nblr x3\nret") +
      Function("loaded_post_sum", "ldr x9,[x0,#8]\nadd x10,x9,x1\nldr w8,[x10],#4\nblr x3\nret") +
      Function("loaded_post_kill", "ldr x9,[x0,#8]\nmov x9,x1\nldr w8,[x9],#4\nblr x3\nret") +
      Function("loaded_sum", "ldr x9,[x0,#8]\nadd x10,x9,x1\nldr w8,[x10]\nblr x3\nret") +
      Function("loaded_narrow", "ldr x9,[x0,#8]\nadd w10,w9,#8\nldr w8,[x10]\nblr x3\nret") +
      Function("loaded_changed", "ldr x9,[x0,#8]\ncbz x1,1f\nmov x9,x2\n1: ldr w8,[x9]\nblr x3\nret") +
      Function("loaded_data", "ldr x9,[x0,#8]\nmov x1,x9\nblr x3\nret") +
      Function("loaded_replaced", "ldr x9,[x0,#8]\nmov x9,x1\nblr x9\nret") +
      Function("single_fixed", "ldr w8,[x0,#12]\nstrh w8,[x1,#2]\nblr x3\nret") +
      Function("stack_fixed", "sub x1,sp,#16\nadd x0,sp,#32\nbl single_fixed\nret") +
      Function("fixed_index", "ldur x8,[x0,#-8]\nstr w8,[x0,x2,lsl #2]\nblr x3\nret") +
      Function("stack_index", "add x0,sp,#8\nbl fixed_index\nret") +
      Function("expired_fixed", "blr x3\nldr w8,[x0,#12]\nret") +
      Function("single_index", "str w8,[x5,x2,lsl #2]\nblr x3\nret") +
      Function("copied_index", "mov x9,x5\nstr w8,[x9,x2,lsl #2]\nblr x3\nret") +
      Function("ordered_index", "mov x9,x5\ndmb ish\nstr w8,[x9,x2,lsl #2]\nblr x3\nret") +
      Function("copied_fixed", "mov x9,x5\nldr w8,[x9,#12]\nblr x3\nret") +
      Function("expired_index", "blr x3\nstr w8,[x5,x2,lsl #2]\nret") +
      Function("narrow_index", "mov w9,w5\nstr w8,[x9,x2,lsl #2]\nblr x3\nret") +
      Function("mixed_index", "cbz x1,1f\nmov x5,x4\n1: str w8,[x5,x2,lsl #2]\nblr x3\nret") +
      Function("stack_mixed", "add x0,sp,#16\nbl mixed_fields\nret") +
      Function("mixed_fields", "ldr w8,[x0]\nstr w8,[x0,#4]\nldr x7,[x0,x2,lsl #3]\nblr x3\nret") +
      Function("stack_word", "add w0,wsp,#16\nbl open_base\nret") +
      Function("dynamic_base", "add x0,sp,x5\nbl open_base\nret") +
      Function("stride_base", "ldr w7,[x0,x1,lsl #2]\nstr x6,[x0,x2,lsl #3]\nblr x3\nret") +
      Function("stride_caller", "blr x2\nb stride_base") +
      Function("overlap_base", "ldr x7,[x0]\nstr w7,[x0,#4]\nblr x3\nret") +
      Function("one_pair", "stp x6,x7,[x1,#-8]\nblr x3\nret") +
      Function("read_pair", "ldp w6,w7,[x1,#8]\nblr x3\nret") +
      Function("reply_fields", "mov x19,x1\nblr x3\nstp w6,w7,[x19,#8]\nret") +
      Function("pair_reply_target", "blr x3\nldp x6,x7,[x0,#8]\nblr x7\nret") +
      Function("pair_reply_use", "mov x19,x1\nblr x3\nldp x6,x7,[x19,#8]\nldr w9,[x6]\nret") +
      Function("pair_reply_killed", "blr x3\nldp x6,x7,[x0,#8]\nmov x7,x2\nblr x7\nret") +
      Function("pair_reply_overlap", "blr x3\nldp x6,x7,[x0,#8]\nldr w9,[x0,#20]\nblr x7\nret") +
      Function("slot_target", "str x0,[sp,#8]\nldr x8,[sp,#8]\nldp x6,x7,[x8,#8]\nblr x7\n"
                              "ldr x9,[sp,#8]\nldr w0,[x9,#24]\nret") +
      Function("local_target", "ldr x8,[x2]\nstr x1,[x8,#8]\nldr x6,[x8,#8]\nblr x6\nret") +
      Function("local_data", "ldr x8,[x2]\nstr x1,[x8,#8]\nldr x6,[x8,#8]\nblr x3\nret") +
      Function("pair_conflict", "stp x6,x7,[x1]\nldr w4,[x1,#12]\nblr x3\nret") +
      Function("pair_writeback", "stp x6,x7,[x1],#16\nblr x3\nret") +
      Function("pair_writeback_overlap", "stp x6,x7,[x1],#16\nldur w4,[x1,#-4]\nblr x3\nret") +
      Function("replaced_base", "blr x3\nldr w7,[x0]\nstr w7,[x0,#4]\nret") +
      Function("mixed_base", "cbz x1,1f\nmov x0,x2\n1: ldr w7,[x0]\nstr w7,[x0,#4]\nblr x3\nret") +
      Function("opaque", "blr x1\nstr w0,[x2]\nret") +
      Function("caller", "bl opaque\ncbz w0,1f\nstr w0,[x3]\n1: ret") +
      Function("prepared", "blr x3\nmov x0,x19\nmov w2,#7\nbl opaque\nret") +
      Function("caller_base", "mov x0,x1\nldr w12,[x1]\nblr x9\nblr x9\nret") +
      Function("base_chain", "mov x10,x1\nldr w12,[x1]\nmov x0,x10\nblr x9\nret") +
      Function("base_narrow", "mov w0,w1\nldr w12,[x1]\nblr x9\nret") +
      Function("base_changed", "ldr w12,[x1]\nmov x1,x8\nmov x0,x1\nblr x9\nret") +
      Function("base_conflict", "ldr w12,[x1]\nmov x10,x1\ncbz x7,1f\nmov x10,x2\n1: mov x0,x10\nblr x9\nret") +
      Function("base_target", "mov x0,x1\nldr w12,[x1]\nblr x0\nret") +
      Function("dynamic_slots", "mov w0,#5\nmov x2,#7\nblr x4\nblr x5\nret") +
      Function("one_load", "ldr x0,[sp,#8]\nstr x7,[sp,#8]\nblr x9\nblr x9\nret") +
      Function("one_target", "ldr x0,[sp,#8]\nblr x0\nret") +
      Function("one_replaced", "ldr x0,[sp,#8]\nmov w0,#4\nblr x9\nret") +
      Function("one_join", "cbz x7,1f\nldr x0,[sp,#8]\n1: blr x9\nret") +
      Function("memory_slots", "ldr w0,[sp,#8]\nstr w7,[sp,#8]\nldr w1,[sp,#8]\nblr x9\nblr x9\nret") +
      Function("direct_slots", "ldrsw x0,[x8,#4]\nmov x8,#1\nmov w2,#7\nbl opaque\nret") +
      Function("merged_slots", "cbz w3,1f\nldr w0,[sp,#8]\nb 2f\n1: ldr w0,[sp,#8]\n2: mov w2,#9\nblr x9\nret") +
      Function("dynamic_mix", "blr x3\nadd x0,x19,#24\nmov w2,#7\nblr x30\nmov w2,#9\nbl sum_leaf\nret") +
      Function("dynamic_merge", "cbz w1,1f\nmov w2,#7\nb 2f\n1: mov w2,#9\n2: mov x0,#8\nblr x3\nret") +
      Function("loaded_inputs", "ldr w8,[sp,#12]\nmov w9,#7\nmul w0,w8,w9\nstr w2,[sp,#12]\n"
               "ldr x8,[sp,#16]\nadd x1,x8,#4\nmov x8,#9\nblr x3\nblr x4\nret") +
      Function("slot_publish", "blr x4\nldr w8,[sp,#12]\nstr w1,[x2]\nstr w8,[sp,#8]\n"
               "ldr w8,[sp,#12]\nsubs w8,w8,#1\nmov w9,#2\nudiv w8,w8,w9\nstr w8,[sp,#4]\nret") +
      Function("flags_input", "ldr w8,[x6]\nldr w9,[x7]\nsubs w2,w8,w9\nmov w0,#3\nblr x4\nret") +
      Function("flags_carry", "adcs x1,x8,x9\nmov w0,#3\nblr x4\nret") +
      Function("flags_at_write", "cbz w6,2f\n1: sub w7,w7,#1\n2: cbnz w7,1b\n"
               "cmp x8,#5\ncsinv x0,x9,x10,ne\nsbcs x1,x12,x13\ncmp x14,#1\nblr x4\nret") +
      Function("flags_alternatives", "cbz x6,1f\ncsel x0,x8,x9,eq\nb 2f\n1: adc x0,x10,x11\n"
               "2: mov w2,#7\nblr x4\nret") +
      Function("flags_mask", "ands w1,w8,w9\nmov w0,#3\nblr x4\nret") +
      Function("flags_replace", "adds w1,w8,w9\nmov w1,#4\ncmp w8,w9\nmov w0,#3\nblr x4\nret") +
      Function("selected_input", "cmp w8,#0\ncsel w0,w9,w10,eq\ncmp w11,#1\nmov w1,#12\nblr x4\nret") +
      Function("carry_input", "cmp w8,#0\nadc w0,w9,w10\ncmp w11,#1\nmov w1,#12\nblr x4\nret") +
      Function("loaded_kill", "ldr w8,[sp,#12]\nmov w9,#7\nmul w0,w8,w9\nmov w0,#4\n"
               "mov w1,#8\nblr x3\nret") +
      Function("prepared_offset", "blr x3\nadd x0,x19,#24\nmov x19,#1\nmov w2,#7\nbl opaque\nret") +
      Function("mixed_offset", "blr x3\nadd x0,x19,x5\nmov w2,#7\nbl opaque\nret") +
      Function("physical_product", "madd x0,x8,x9,x10\nmov x10,x11\nmov w2,#7\nbl opaque\nret") +
      Function("old_register", "mov w0,w8\nsub x1,x9,#16\nmov x8,#9\nmov x9,#4\nblr x10\nret") +
      Function("joined_register", "cbz w3,1f\nmov w0,w8\nb 2f\n1: mov w0,w9\n2: mov w2,#7\nblr x10\nret") +
      Function("mutable_offset", "cbz w1,1f\nblr x3\nb 2f\n1: blr x4\n2: add x0,x19,#24\nmov w2,#7\nbl opaque\nret") +
      Function("mutable_flags", "cbz w1,1f\nblr x3\nb 2f\n1: blr x4\n2: subs x0,x19,x20\nmov w2,#7\nbl opaque\nret") +
      Function("expired", "mov x0,#9\nmov w2,#7\nblr x3\nbl opaque\nret") +
      Function("ambiguous", "cbz w1,1f\nmov w2,#7\nb 2f\n1: mov w2,#9\n2: mov x0,#8\nbl opaque\nret") +
      Function("wrapper", "b caller") +
      Function("cycle", "bl cycle\nbl opaque\nret") +
      Function("outside", "bl unnamed\nret") +
      Function("jump", "br x1") +
      Function("derived_caller", "blr x4\nmov x1,#48\nmov x2,#3\nbl derived_reader\nret") +
      Function("derived_reader", "add x3,x1,x2,lsl #3\nb address_leaf") +
      Function("address_leaf", "ldr x0,[x3]\nret") +
      Function("writer_caller", "blr x4\nmov x3,#64\nbl writer_forward\nret") +
      Function("writer_forward", "b writer_leaf") +
      Function("writer_leaf", "str x0,[x3]\nret") +
      Function("offset_reader", "sub x3,x1,#16\nb address_leaf") +
      Function("unchanged_reader", "mov x3,x1\nb address_leaf") +
      Function("narrow_reader", "mov w3,w1\nb address_leaf") +
      Function("copy_caller", "blr x4\nmov x1,#48\nmov x2,#96\nbl copy_fields\nret") +
      Function("copy_fields", "ldr w8,[x1]\nldr w9,[x1,#8]\nstr w8,[x2]\nstr w9,[x2,#8]\nret") +
      Function("other_width", "ldr w8,[x1]\nldr w9,[x1,#8]\nstr w8,[x2]\nstr x9,[x2,#8]\nret") +
      Function("indexed_writer_caller", "blr x5\nbl indexed_writer\nret") +
      Function("indexed_writer", "add x8,x3,x2,lsl #3\nstr w0,[x8]\nstr w1,[x8,#4]\nret") +
      Function("different_caller", "blr x5\nbl other_offset\nret") +
      Function("other_offset", "ldr w8,[x1]\nldr w9,[x1,#8]\nstr w8,[x2]\nstr w9,[x2,#12]\nret") +
      Function("wide_leaf", "add x0,x0,x2\nret") +
      Function("wide_input", "blr x3\nmov w2,#7\nbl wide_leaf\nret") +
      Function("byte_product", "mul w0,w0,w1\nand w0,w0,#255\nret") +
      Function("word_product", "mul w0,w0,w1\nret") +
      Function("typed_product", "blr x3\nmov w0,#257\nmov w1,#258\nbl byte_product\nbl word_product\nret") +
      Function("reply_slots", "blr x3\nmov x2,x0\nmov w1,#5\nblr x4\nret") +
      Function("copy_input", "blr x3\nmov w2,w0\nldr w0,[sp,#8]\nbl sum_leaf\nret") +
      Function("computed_input", "blr x3\nldr w0,[x4,#8]\nadd w2,w5,#3\nbl sum_leaf\nret") +
      Function("kill_input", "mov w2,#5\nblr x3\nbl sum_leaf\nret") +
      Function("merge_input", "blr x3\ncbz w1,1f\nmov w2,#3\nb 2f\n1: mov w2,#7\n2: bl sum_leaf\nret") +
      Function("join_local", "blr x3\ncbz w1,1f\nmov w2,#3\nb 2f\n1: mov w2,#7\n2: add w8,w2,#1\nsub w9,w2,#2\nbl wide_leaf\nret") +
      Function("join_state", "cbz w1,1f\nmov w2,#3\nb 2f\n1: mov x2,#-1\n2: add x8,x2,#1\nsub x9,x2,#2\nblr x3\nret") +
      Function("join_missing", "cbz w1,1f\nmov w2,#3\n1: add x8,x2,#1\nsub x9,x2,#2\nblr x3\nret") +
      Function("join_loop", "mov w2,#3\n1: add w2,w2,#1\nsub w1,w1,#1\ncbnz w1,1b\nadd w8,w2,#1\nsub w9,w2,#2\nblr x3\nret") +
      Function("join_loop_exit", "mov w2,#3\n1: cbz w1,2f\nadd w2,w2,#1\nsub w1,w1,#1\nb 1b\n2: add w8,w2,#1\nsub w9,w2,#2\nblr x3\nret") +
      Function("join_clobber", "mov w2,#3\ncbz w1,1f\nblr x3\n1: add x8,x2,#1\nsub x9,x2,#2\nblr x4\nret") +
      Function("shared_input", "blr x3\nmov w2,#11\ncbz w1,1f\nmov w8,#2\n1: bl sum_leaf\nret") +
      Function("loop_input", "blr x3\nmov w2,#13\n1: sub w1,w1,#1\ncbnz w1,1b\nbl sum_leaf\nret") +
      Function("killed_arm", "mov w2,#11\ncbz w1,1f\nblr x3\n1: bl sum_leaf\nret") +
      Function("loop_change", "blr x3\nmov w2,#13\n1: cbz w1,2f\nmov w2,#3\nsub w1,w1,#1\nb 1b\n2: bl sum_leaf\nret") +
      Function("shared_load", "ldr w0,[sp,#8]\ncbz w3,1f\nstr w7,[sp,#8]\n1: blr x9\nret") +
      Function("forward_input", "blr x3\nmov w2,w19\nbl sum_leaf\nret") +
      Function("offset_input", "blr x3\nadd w2,w19,#7\nbl sum_leaf\nret") +
      Function("latest_offset", "blr x3\nblr x4\nsub x2,x20,x21\nbl wide_leaf\nret") +
      Function("replace_offset", "blr x3\nmov x19,#11\nadd w2,w19,#7\nbl sum_leaf\nret") +
      Function("merge_offset", "cbz w6,1f\nblr x3\nb 2f\n1: blr x4\n2: add w2,w19,#7\nbl sum_leaf\nret") +
      Function("replace_input", "blr x3\nmov x19,#11\nmov w2,w19\nbl sum_leaf\nret") +
      Function("repeat_input", "blr x3\nblr x4\nmov w2,w19\nbl sum_leaf\nret") +
      Function("join_input", "cbz w6,1f\nblr x3\nb 2f\n1: blr x4\n2: mov w2,w19\nbl sum_leaf\nret") +
      Function("twice_input", "blr x3\nmov w2,#3\nbl sum_leaf\nmov w2,#5\nbl sum_leaf\nret") +
      Function("index_caller", "blr x3\nmov w1,#5\nmov x4,#48\nbl index_reader\nret") +
      Function("index_reader", "ldr w0,[x4,w1,sxtw #2]\nret") +
      Function("array_caller", "blr x6\nmov w2,#1\nmov x3,#48\nbl array_dispatch\nret") +
      Function("array_dispatch", "tbz w2,#0,1f\nadd x3,x3,w2,uxtw #3\nb pair_reader\n1: b array_reader") +
      Function("pair_reader", "ldr w0,[x3]\nldr w8,[x3,#4]\nadd w0,w0,w8\nret") +
      Function("array_reader", "add x9,x3,w5,uxtw #3\nldr w0,[x9]\nldr w8,[x9,#4]\nadd w0,w0,w8\nret") +
      Function("address_caller", "blr x3\nmov w2,#32\nbl address_reader\nret") +
      Function("address_reader", "ldr w8,[x2]\nldr w9,[x2,#4]\nadd w0,w8,w9\nret") +
      Function("before_leaf", "blr x3\nbl sum_leaf\nret") +
      Function("sum_leaf", "add w0,w0,w2\nret") +
      Function("after_leaf", "blr x3\nbl sum_leaf\nret") +
      Function("reply_target", "blr x3\nblr x0\nret") +
      Function("reply_target_loop", "1: blr x3\nmov x9,x0\nmov x0,x2\nblr x9\ncbnz x1,1b\nret") +
      Function("reply_copy", "blr x3\nmov x9,x0\nmov x0,x1\nblr x9\nret") +
      Function("reply_chain", "blr x3\nmov x8,x0\nmov x2,x8\nblr x2\nret") +
      Function("reply_phi", "blr x3\ncbz w1,1f\nmov x9,x0\nb 2f\n1: mov x9,x0\n2: blr x9\nret") +
      Function("reply_backward", "b 2f\n1: blr x9\nret\n2: blr x3\nmov x9,x0\nb 1b") +
      Function("reply_loop", "blr x3\nmov x9,x0\n1: mov x10,x9\nmov x9,x10\ncbnz w2,1b\nblr x9\nret") +
      Function("reply_partial", "blr x3\nmov w9,w0\nblr x9\nret") +
      Function("reply_conflict", "blr x3\ncbz w1,1f\nmov x9,x0\nb 2f\n1: mov x9,x4\n2: blr x9\nret") +
      Function("reply_clobbered", "blr x3\nmov x9,x0\nblr x4\nblr x9\nret") +
      Function("reply_killed", "blr x3\nmov x0,x2\nblr x0\nret") +
      Function("reply_join", "cbz w1,1f\nblr x3\nb 2f\n1: blr x4\n2: blr x0\nret") +
      Function("callback_inputs", "mov x19,x0\nblr x3\nblr x19\nblr x0\nret") +
      Function("callback_loop", "1: blr x19\ncbnz w0,1b\nret") +
      Function("tail_leaf", "blr x3\nb sum_leaf") +
      Function("many_call", "blr x3\nbl many_outputs\nret") +
      Function("many_outputs", "mov w8,#7\nmov w9,#11\nmadd w0,w0,w8,w9\nret") +
      Function("many_tail", "blr x3\nb many_outputs") +
      Function("ordinary", "mov w0,#7\nret") +
      "unnamed:\n  ret\n";
  Link("reading", program, big);
  const string output = big ? "reading-be" : "reading-le";
  const auto rows = Entries(tools, "reading", output);
  auto body = [&](const char* name) {
    const auto& row = rows.at(name);
    Require(row.contains("refused") && !row.contains("source") &&
            row.at("recovery_level") == "conservative", row.dump());
    const auto& reading = row.at("reading");
    Require(!reading.at("executable").get<bool>() && reading.at("effects") == "unknown" &&
            reading.at("continuation") == "normal_return_only", reading.dump());
    return cli_fixture::Read(fs::path(output) / reading.at("path").get<string>());
  };
  // The first physical call may be reached again after its own return.
  // Only the acyclic origin is independent of preceding ABI preservation.
  for (const auto* name : {"callback_inputs", "callback_loop"}) {
    const auto& row = rows.at(name);
    Require(row.at("indirect_call_origin").at("requires_abi_normal_returns") ==
                (std::string_view(name) == "callback_loop"), row.dump());
  }
  // Same encoded transfer, but only the first reaching target is exact.
  for (const auto* view : {"reading", "call_summary"}) {
    const auto& sites = rows.at("callback_inputs").at(view).at("calls");
    const Json preserved{{"entry_register", 0}, {"requires", "preceding_normal_returns_preserve_abi_state"}};
    Require(sites.size() == 3 && sites[0].at("target_input") == Json{{"entry_register", 3}} &&
            sites[1].at("target_input") == preserved && !sites[2].contains("target_input"), sites.dump());
    for (const auto& site : sites)
      Require(site.at("transfer_resolution") == "unknown" && !site.contains("function"), site.dump());
    const auto& loop = rows.at("callback_loop").at(view).at("calls").front();
    Require(loop.at("target_input").contains("requires"), loop.dump());
  }
  for (const auto* name : {"reply_target", "callback_inputs", "reply_killed", "reply_join"}) {
    const auto& row = rows.at(name);
    const auto& edge = row.at("reading").at("calls").back();
    const auto& summary = row.at("call_summary").at("calls").back();
    Require(edge.at("target_register") == 0 && edge.at("transfer_resolution") == "unknown" &&
            !summary.contains("target_observation") && !summary.contains("function"), edge.dump());
    if (name == std::string_view("reply_killed") || name == std::string_view("reply_join")) {
      Require(!edge.contains("target_observation"), edge.dump());
      continue;
    }
    const auto offset = name == std::string_view("reply_target") ? 0u : 8u;
    const Json observation{{"evaluation", "normal_return"}, {"register", 0}, {"definition_offset", offset}};
    Require(edge.contains("target_observation") && edge.at("target_observation") == observation,
            edge.dump() + body(name));
  }
  ReplayTargetLoop(tools, rows.at("reply_target_loop"), output);
  const auto& backward = rows.at("reply_backward").at("reading").at("calls").front();
  const Json expected_backward{{"evaluation", "normal_return"}, {"definition_offset", 12},
                               {"register", 9}, {"source_register", 0}};
  Require(backward.contains("target_observation") && backward.at("target_observation") == expected_backward,
          backward.dump() + body("reply_backward"));
  for (const auto* name : {"reply_copy", "reply_chain", "reply_phi", "reply_loop", "reply_partial",
                           "reply_conflict", "reply_clobbered"}) {
    const auto& row = rows.at(name);
    const auto& edge = row.at("reading").at("calls").back();
    const auto& summary = row.at("call_summary").at("calls").back();
    Require(!summary.contains("target_observation") && !summary.contains("function") &&
            summary.at("transfer_resolution") == "unknown", edge.dump());
    const auto key = std::string_view(name);
    if (key == "reply_partial" || key == "reply_conflict" || key == "reply_clobbered") {
      Require(!edge.contains("target_observation"), string(name) + edge.dump());
      continue;
    }
    const Json expected{{"evaluation", "normal_return"}, {"definition_offset", 0},
                        {"register", key == "reply_chain" ? 2 : 9}, {"source_register", 0}};
    Require(edge.contains("target_observation") && edge.at("target_observation") == expected,
            string(name) + edge.dump() + body(name));
  }
  const auto callbacks = body("callback_inputs");
  Require(callbacks.find("const u64 callback_from_x3_at_4 = s.x3;") <
              callbacks.find("normal_return_of(callback_from_x3_at_4,") &&
          callbacks.find("Target comes from entry x0 if preceding returns preserve ABI state.") != string::npos &&
          callbacks.find("callback_from_x0") == string::npos, callbacks);
  const auto& bound = rows.at("register_local").at("reading").at("calls").front();
  const auto& replaced = rows.at("register_replaced").at("reading").at("calls").front();
  const auto bound_text = body("register_local");
  Require(bound.at("target_source") == "indirect" && bound.at("target_register") == 9 &&
          bound.at("target_evidence") == "register_dataflow" &&
          bound.at("implementation") == "local_entry" &&
          bound.at("callee_base_evidence") == "reading.entry_bases" &&
          bound_text.find("[open_base]") == string::npos &&
          bound_text.find("2 fields at SP(+4) {+16:32R, +20:32W}") != string::npos,
          bound.dump() + bound_text);
  Require(replaced.at("target_source") == "indirect" && replaced.at("target_register") == 9 &&
          !replaced.contains("function") && !replaced.contains("callee_base_evidence") &&
          body("register_replaced").find("observed callee bases") == string::npos, replaced.dump());
  const auto indexed_text = body("index_caller");
  const auto& indexed_edge = rows.at("index_caller").at("reading").at("calls").back();
  const auto& indexed_entry = rows.at("index_reader");
  Require(indexed_edge.value("entry_interface", "") == "reader_interface" &&
          indexed_edge.at("address_operands").size() == 1 &&
          indexed_edge.at("address_operands").front().at("register") == 4 &&
          !indexed_edge.at("address_operands").front().contains("element_layouts") &&
          indexed_text.find("[index_reader](5u, /* guest address */ 48ull)") != string::npos,
          indexed_text + indexed_entry.dump());
  const auto& base = rows.at("open_base");
  Require(base.contains("refused") && !base.contains("source") &&
          base.at("reading").at("entry_bases") == Json::array({
            {{"register", 0}, {"read", true}, {"write", true}, {"indexed", false},
             {"members", Json::array({
                 {{"displacement", 0}, {"bits", 32}, {"read", true}, {"write", false}},
                 {{"displacement", 4}, {"bits", 32}, {"read", false}, {"write", true}}})}}}), base.dump());
  for (const string name : {"pair_reply_target", "pair_reply_use", "pair_reply_killed", "slot_target"}) {
    const auto text = body(name.c_str());
    const auto transfer = string("s.load_pair_") + (big ? "be" : "le") + "<64>(";
    const auto view = name == "slot_target" ? "View_sp_slot_8" :
                      name == "pair_reply_use" ? "ResponseRecord" : "LocalRecord1{x0_after_call1}";
    Require(text.find(transfer) != string::npos && text.find(transfer) == text.rfind(transfer) &&
            text.find(view) != string::npos &&
            !rows.at(name).at("reading").contains("entry_bases") &&
            (text.find("GuestAddressField field_8{") != string::npos) == (name == "pair_reply_use") &&
            (text.find("GuestAddressField field_16{") != string::npos) ==
                (name == "pair_reply_target" || name == "slot_target"), name + text);
  }
  const auto conflict = body("pair_reply_overlap");
  Require(conflict.find("ResponseRecord") == string::npos &&
          conflict.find("LocalRecord") == string::npos && conflict.find("s.load_pair_") != string::npos, conflict);
  for (const string name : {"local_target", "local_data"}) {
    const auto text = body(name.c_str());
    Require(text.find("read1_field_8.store_") < text.find("read1_field_8.load_") &&
            text.find("read1_field_8.load_") != string::npos &&
            (text.find("GuestAddressField read1_field_8{") != string::npos) ==
                (name == "local_target"), name + text);
  }
  for (auto name : {"one_pair", "read_pair", "reply_fields"}) {
    const auto text = body(name);
    const bool load = string(name) == "read_pair", reply = string(name) == "reply_fields";
    const bool wide = !load && !reply;
    const auto transfer = string(load ? "load_pair_" : "store_pair_") + (big ? "be" : "le") +
                          (wide ? "<64>(" : "<32>(");
    Require(text.find(transfer) != string::npos && text.find(transfer) == text.rfind(transfer) &&
            text.find(wide ? ".field_minus_8.address" : ".field_8.address") != string::npos &&
            text.find(wide ? "/* field_0 */" : "/* field_12 */") != string::npos, text);
    const auto& reading = rows.at(name).at("reading");
    if (reply) {
      Require(!reading.contains("entry_bases") && text.find("ResponseRecord") != string::npos &&
              text.find("{s.x19}; // if x19 preserved across all calls from +4: x1 at +0") != string::npos,
              text);
      continue;
    }
    const auto& members = reading.at("entry_bases").front().at("members");
    Require(members.size() == 2 && members.front().at("displacement") == (wide ? -8 : 8) &&
            members.back().at("displacement") == (wide ? 0 : 12) &&
            members.front().at("read") == load && members.back().at("write") == !load, members.dump());
  }
  for (auto name : {"pair_conflict", "pair_writeback_overlap"})
    Require(body(name).find("EntryRecord") == string::npos, body(name));
  const auto pair_update = body("pair_writeback");
  Require(pair_update.find("(object1.field_0.address, ") != string::npos &&
          pair_update.find("/* field_8 */") != string::npos &&
          pair_update.find("s.x1 = object1.field_0.address + 16ull;") != string::npos, pair_update);
  Require(!rows.at("loaded_lost_base").at("reading").contains("entry_bases") &&
          body("loaded_lost_base").find("entry0_field_8") == string::npos, body("loaded_lost_base"));
  const auto& cursor_jump = rows.at("loaded_post_jump");
  for (string name : {"cursor_pre_jump", "cursor_post_jump", "cursor_base_jump",
                      "cursor_narrow_jump", "cursor_kill_jump"}) {
    const auto& row = rows.at(name);
    Require(row.contains("reading"), name + row.dump());
    const auto& view = row.at("reading");
    const auto& field = view.at("entry_bases").front().at("fixed_access");
    const auto code = cli_fixture::Read(fs::path(output) / view.at("path").get<string>());
    const bool address = name == "cursor_pre_jump" || name == "cursor_post_jump";
    Require(!row.contains("source") && row.at("refused") == "unproven_register_target" &&
            !view.at("executable").get<bool>() && field.at("read") && !field.at("write") &&
            field.at("displacement") == (name == "cursor_pre_jump" ? 8 : 0) &&
            field.at("bits") == (name == "cursor_narrow_jump" ? 32 : 64) &&
            (field.contains("uses") && field.at("uses").value("address", false)) == address &&
            (code.find("GuestAddressField entry0_field_") != string::npos) == address,
            name + row.dump() + code);
  }
  const auto& cursor_view = cursor_jump.at("reading");
  const auto cursor_text = cli_fixture::Read(fs::path(output) / cursor_view.at("path").get<string>());
  const auto& cursor_field = cursor_view.at("entry_bases").front().at("fixed_access");
  Require(cursor_jump.at("recovery_level") == "partial" && !cursor_jump.contains("source") &&
          cursor_jump.at("refused") == "unproven_register_target" &&
          cursor_view.at("continuation") == "bounded_paths" && !cursor_view.at("executable").get<bool>() &&
          cursor_field.at("uses").at("address") && cursor_field.at("displacement") == 8 &&
          cursor_field.at("bits") == 64 && cursor_field.at("read") && !cursor_field.at("write") &&
          cursor_text.find("GuestAddressField entry0_field_8{s.x0 + 8ull}") != string::npos &&
          cursor_text.find("entry0_field_8.load_") != string::npos, cursor_jump.dump() + cursor_text);
  for (auto name : {"loaded_target", "loaded_data", "loaded_replaced", "loaded_copy", "loaded_offset",
                    "loaded_saved_base", "loaded_post", "loaded_pre", "loaded_vector", "loaded_pair",
                    "loaded_unscaled", "loaded_index", "loaded_post_sum", "loaded_post_kill",
                    "loaded_sum", "loaded_narrow", "loaded_changed"}) {
    const auto code = body(name);
    const bool address = string(name) == "loaded_target" || string(name) == "loaded_copy" ||
                         string(name) == "loaded_offset" || string(name) == "loaded_saved_base" ||
                         string(name) == "loaded_post" || string(name) == "loaded_pre" ||
                         string(name) == "loaded_vector" || string(name) == "loaded_pair" ||
                         string(name) == "loaded_unscaled";
    Require((code.find("GuestAddressField entry0_field_8{s.x0 + 8ull}") != string::npos) == address &&
            (code.find("entry0_field_8.load_") != string::npos) == address, code);
    const auto& access = rows.at(name).at("reading").at("entry_bases").front().at("fixed_access");
    Require(access.at("bits") == 64 && access.at("displacement") == 8 &&
            access.at("read") && !access.at("write") &&
            (access.contains("uses") && access.at("uses").value("address", false)) ==
                address, string(name) + access.dump() + code);
  }
  const auto& fixed = rows.at("single_fixed").at("reading").at("entry_bases");
  Require(fixed.size() == 2 && !fixed.front().contains("members") &&
          fixed.front().at("fixed_access") == Json{{"bits", 32}, {"displacement", 12},
                                                   {"read", true}, {"write", false}} &&
          fixed.back().at("fixed_access") == Json{{"bits", 16}, {"displacement", 2},
                                                  {"read", false}, {"write", true}}, fixed.dump());
  const auto fixed_call = body("stack_fixed");
  Require(fixed_call.find("fixed access at SP(+4) {+44:32R}") != string::npos &&
          fixed_call.find("fixed access at SP(+0) {-14:16W}") != string::npos &&
          fixed_call.find("StackRecord") == string::npos, fixed_call);
  const auto indexed_call = body("stack_index");
  Require(indexed_call.find("fixed access at SP(+0) {+0:64R} stride 4B") != string::npos, indexed_call);
  Require(!rows.at("expired_fixed").at("reading").contains("entry_bases"), body("expired_fixed"));
  for (auto name : {"single_index", "copied_index", "ordered_index"}) {
    const auto& bases = rows.at(name).at("reading").at("entry_bases");
    Require(bases == Json::array({{{"register", 5}, {"read", false}, {"write", true},
                                  {"indexed", true}, {"strides_bytes", Json::array({4})}}}), bases.dump());
  }
  const auto& copied = rows.at("copied_fixed").at("reading").at("entry_bases");
  const auto ordered = body("ordered_index");
  const auto barrier = ordered.find("data_memory_barrier(");
  Require(barrier != string::npos && ordered.find("entry5_elements32[", barrier) != string::npos, ordered);
  Require(copied.size() == 1 && copied.front().at("register") == 5 &&
          copied.front().at("fixed_access").at("displacement") == 12, copied.dump());
  const auto& overlap = rows.at("overlap_base").at("reading").at("entry_bases").front();
  Require(!overlap.contains("members") && !overlap.contains("fixed_access") && overlap.at("read") && overlap.at("write"), overlap.dump());
  const auto& strides = rows.at("stride_base").at("reading").at("entry_bases").front();
  Require(strides.at("strides_bytes") == Json::array({4, 8}) && !strides.contains("members") &&
          !strides.contains("fixed_access") &&
          body("stride_caller").find("stride 4B stride 8B") != string::npos, strides.dump());
  for (auto name : {"before_base", "after_base"}) {
    const auto& caller = rows.at(name);
    const auto& edge = caller.at("reading").at("calls").back();
    Require(edge.at("callee_base_evidence") == "reading.entry_bases" &&
            !edge.contains("entry_interface") &&
            !caller.at("call_summary").at("calls").back().contains("callee_base_evidence") &&
            body(name).find("observed callee bases: reg[0] (read/write) 2 fields") != string::npos, caller.dump());
  }
  for (auto name : {"before_base", "offset_base"}) {
    const auto& call = rows.at(name).at("reading").at("calls").back();
    Require(call.contains("pre_transfer_values") &&
            call.at("pre_transfer_values").front().value("callee_base", false) &&
            body(name).find("base reg[0]:64=at(+0, s.x5") != string::npos, body(name));
  }
  const auto shared = body("shared_stack");
  const auto& shared_calls = rows.at("shared_stack").at("reading").at("calls");
  Require(shared.find("struct StackRecord1 {") != string::npos &&
          shared.find("struct StackRecord1 {") == shared.rfind("struct StackRecord1 {") &&
          shared.find("const StackRecord1 stack_at_4_x0{s.sp + 8ull};\n  s.x0 = stack_at_4_x0.address;") <
              shared.find("[open_base]") &&
          shared.find("[open_base]") < shared.find("const StackRecord1 stack_at_12_x0{s.sp + 24ull};\n  s.x0 = stack_at_12_x0.address;") &&
          shared.find("const StackRecord1 stack_at_12_x0") < shared.find("[reversed_fields]") &&
          shared.find("base reg[0]:64=stack_at_4_x0.address") != string::npos &&
          shared.find("base reg[0]:64=stack_at_12_x0.address") != string::npos &&
          shared.find("{+8:32R, +12:32W}") != string::npos &&
          shared.find("{+24:32W, +28:32R}") != string::npos &&
          shared_calls.at(0).at("pre_transfer_values").front().at("stack_record") == 1 &&
          shared_calls.at(1).at("pre_transfer_values").front().at("stack_record") == 1, shared);
  Require(shared_calls.at(0).at("pre_transfer_values").front().at("stack_at_definition") == true, shared);
  const auto moved = body("moved_stack");
  Require(moved.find("stack_at_8_x0{s.sp + 16ull}") < moved.find("s.x0 = stack_at_8_x0.address;") &&
          moved.find("s.x0 = stack_at_8_x0.address;") < moved.find("s.sp = s.sp - 32ull;") &&
          moved.find("s.sp = s.sp - 32ull;") < moved.find("[open_base]"), moved);
  const auto branch = body("branch_stack");
  Require(branch.find("s.x0 = stack_at_12_x0.address;") == string::npos, branch);
  const auto dual = body("dual_stack");
  Require(dual.find("s.x2 = stack_at_8_x2.address;") < dual.find("s.x0 = stack_at_8_x0.address;") &&
          dual.find("s.x0 = stack_at_8_x0.address;") < dual.find("[two_fields]"), dual);
  for (auto name : {"subset_first", "subset_last"}) {
    const auto text = body(name);
    const auto& calls = rows.at(name).at("reading").at("calls");
    Require(text.find("struct StackRecord1 {") != string::npos &&
            text.find("field_8{address + 8ull}") != string::npos &&
            text.find("field_4{") == string::npos &&
            text.find("s.x0 = stack_at_4_x0.address;") < text.find("s.x0 = stack_at_12_x0.address;") &&
            text.find("s.x0 = stack_at_12_x0.address;") != string::npos &&
            text.find("3 fields at SP(") != string::npos && text.find("2 fields at SP(") != string::npos, text);
    for (std::size_t i = 0; i < 2; ++i) {
      const auto& input = calls.at(i).at("pre_transfer_values").front();
      const bool larger = i == (string(name) == "subset_first" ? 1u : 0u);
      Require(input.at("stack_record") == 1 && input.value("stack_common_fields", false) == larger, text);
    }
  }
  Require(body("late_conflict").find("StackRecord") == string::npos, body("late_conflict"));
  const auto exact = body("reuse_exact");
  Require(exact.find("field_4{address + 4ull}") != string::npos &&
          exact.find("stack_at_4_x0") == string::npos &&
          exact.find("stack_at_12_x0") != string::npos &&
          exact.find("stack_at_20_x0") != string::npos, exact);
  Require(body("width_conflict").find("StackRecord") == string::npos, body("width_conflict"));
  Require(body("different_stack").find("StackRecord") == string::npos, body("different_stack"));
  const auto stack_text = body("stack_base");
  Require(stack_text.find("base reg[0]:64=at(+0, s.sp + 16ull)") != string::npos &&
          stack_text.find("2 fields at SP(+0) {+16:32R, +20:32W}") != string::npos, stack_text);
  const auto& stack_call = rows.at("stack_base").at("reading").at("calls").back();
  Require(stack_call.at("pre_transfer_values").front().at("stack_displacement") == 16,
          stack_call.dump());
  Require(body("below_stack").find("fields at SP(+0) {-16:32R, -12:32W}") != string::npos,
          body("below_stack"));
  const auto mixed_fields = body("stack_mixed");
  Require(mixed_fields.find("2 fields at SP(+0) {+16:32R, +20:32W} stride 8B") != string::npos,
          mixed_fields);
  const auto pair_body = body("stack_pair");
  Require(pair_body.find("reg[1] observed fields at SP(+4) {+32:32R, +40:32R}") != string::npos &&
          pair_body.find("reg[2] observed fields at SP(+8) {+48:32W, +56:32W}") != string::npos,
          pair_body);
  const auto& stack_reader = rows.at("stack_reader").at("reading").at("calls").back();
  Require(stack_reader.at("input_origins").front().at("stack_displacement") == 32 &&
          stack_reader.at("input_origins").front().at("definition_offset") == 4, stack_reader.dump());
  const auto& stack_copy = rows.at("stack_copy").at("reading").at("calls").back().at("pre_transfer_values").front();
  Require(stack_copy.at("evaluation") == "stack_pointer" &&
          stack_copy.at("definition_offset") == 8 && stack_copy.at("stack_pointer_offset") == 0 &&
          stack_copy.at("stack_displacement") == 24 && stack_copy.at("expression") == "at(+0, s.sp + 24ull)" &&
          body("stack_copy").find("2 fields at SP(+0) {+24:32R, +28:32W}") != string::npos, body("stack_copy"));
  const auto& adjusted = rows.at("stack_adjust").at("reading").at("calls").back().at("input_origins").front();
  Require(adjusted.at("evaluation") == "stack_pointer" &&
          adjusted.at("definition_offset") == 12 && adjusted.at("stack_pointer_offset") == 4 &&
          adjusted.at("stack_displacement") == -8 && adjusted.at("expression") == "s.sp - 8ull" &&
          body("stack_adjust").find("at(+4, s.sp - 8ull)") != string::npos, body("stack_adjust"));
  Require(body("stack_saved").find("if x19 preserved across all calls from +8: at(+0, s.sp + 16ull)") !=
          string::npos, body("stack_saved"));
  for (auto name : {"stack_word", "dynamic_base", "offset_base", "expired_base", "stack_truncate",
                    "stack_dynamic", "stack_conflict", "stack_loop"})
    Require(body(name).find("fields at SP(") == string::npos, body(name));
  for (auto name : {"narrow_base", "expired_base", "after_base", "dynamic_base"}) {
    const auto& call = rows.at(name).at("reading").at("calls").back();
    Require(!call.contains("pre_transfer_values"), call.dump());
  }
  for (auto name : {"replaced_base", "mixed_base", "expired_index", "narrow_index", "mixed_index"}) {
    const auto& row = rows.at(name);
    Require(!row.at("reading").contains("entry_bases"), row.dump());
  }
  const auto& reader = indexed_entry.at("reader_interface");
  Require(reader.at("base_register") == 4 && reader.at("index_register") == 1 &&
          reader.at("index_bits") == 32 && reader.at("signed_index") == true &&
          reader.at("result_register") == 0 && reader.at("result_bits") == 32 &&
          reader.at("inputs").size() == 2 && reader.at("inputs").front().at("bits") == 32 &&
          reader.at("inputs").back().at("bits") == 64, reader.dump());
  const auto& array_edge = rows.at("array_caller").at("reading").at("calls").back();
  const auto& dispatch = rows.at("array_dispatch");
  Require(array_edge.contains("address_operands") && array_edge.at("address_operands").size() == 1 &&
          array_edge.at("address_operands").front().at("register") == 3 &&
          array_edge.at("address_operands").front().value("element_layouts", Json::array()) == Json::array({0}) &&
          dispatch.at("element_layouts").front().at("stride_bytes") == 8,
          array_edge.dump() + dispatch.dump());
  const auto address_caller = body("address_caller");
  const auto& address_edges = rows.at("address_caller").at("reading").at("calls");
  Require(!address_edges.front().contains("address_operands") &&
          address_edges.back().contains("address_operands") &&
          address_edges.back().at("address_operands").size() == 1 &&
          address_edges.back().at("address_operands").front().at("register") == 2 &&
          address_edges.back().at("address_operands").front().value("parameter_layouts", Json::array()) == Json::array({0}) &&
          rows.at("address_reader").at("parameter_layouts").front().at("members").size() == 2 &&
          address_edges.back().at("address_operands").front().at("local") == true &&
          address_edges.back().at("address_operands").front().at("forwarded") == false &&
          address_caller.find("[address_reader](/* guest address */ zero_extend64(32u))") != string::npos &&
          !rows.at("address_caller").at("call_summary").at("calls").back().contains("address_operands"),
          address_caller + address_edges.dump() + rows.at("address_reader").dump());
  for (auto name : {"derived_reader", "offset_reader"}) {
    const auto& target = rows.at(name);
    Require(target.contains("derived_address_inputs") &&
            target.at("derived_address_inputs") == Json::array({
                {{"register", 1}, {"read", true}, {"write", false},
                 {"indexed", string(name) == "derived_reader"}}}) &&
            !target.contains("address_inputs") && !target.contains("forwarded_address_inputs"), target.dump());
  }
  Require(rows.at("unchanged_reader").contains("forwarded_address_inputs") &&
          !rows.at("unchanged_reader").contains("derived_address_inputs") &&
          !rows.at("narrow_reader").contains("derived_address_inputs"), "forwarding identity");
  const auto& derived_call = rows.at("derived_caller").at("reading").at("calls").back();
  Require(derived_call.contains("address_operands") && derived_call.at("address_operands").size() == 1 &&
          derived_call.at("address_operands").front().at("register") == 1 &&
          derived_call.at("address_operands").front().value("derived", false) &&
          body("derived_caller").find("/* guest address */ 48ull") != string::npos,
          derived_call.dump() + rows.at("derived_reader").dump());
  const auto& writer = rows.at("writer_caller").at("reading").at("calls").back();
  Require(writer.value("callee_forwarded_evidence", "") == "forwarded_address_inputs" &&
          !writer.contains("callee_derived_evidence") &&
          body("writer_caller").find("forwarded reg[3] (write)") != string::npos,
          writer.dump() + rows.at("writer_forward").dump());
  const auto& copy_calls = rows.at("copy_caller").at("reading").at("calls");
  const auto& indexed_write = rows.at("indexed_writer_caller").at("reading").at("calls").back();
  Require(indexed_write.contains("base_layouts") &&
          indexed_write.at("base_layouts").at("parameter_layouts") == Json::array({0}) &&
          rows.at("indexed_writer").at("parameter_layouts").at(0).at("index_register") == 2 &&
          rows.at("indexed_writer").at("parameter_layouts").at(0).at("stride_bytes") == 8 &&
          body("indexed_writer_caller").find("observed fields") == string::npos,
          indexed_write.dump() + rows.at("indexed_writer").dump());
  const auto& different = rows.at("different_caller").at("reading").at("calls");
  Require(!different.front().contains("base_layouts") &&
          !different.back().contains("entry_interface") &&
          !different.back().contains("callee_record_interface") &&
          different.back().at("base_layouts").at("parameter_layouts") == Json::array({0, 1}) &&
          body("different_caller").find("reg[1] observed fields {+0:32R, +8:32R}; "
                                        "reg[2] observed fields {+0:32W, +12:32W}") != string::npos,
          different.dump());
  Require(!copy_calls.front().contains("base_layouts") &&
          copy_calls.back().at("base_layouts").at("parameter_layouts") == Json::array({0, 1}) &&
          !copy_calls.front().contains("callee_record_interface") &&
          copy_calls.back().at("callee_record_interface") == "record_interface" &&
          !copy_calls.back().contains("entry_interface") &&
          body("copy_caller").find("reg[1] (read) as InputRecord1, reg[2] (write) as InputRecord1") !=
              string::npos, copy_calls.dump());
  for (auto name : {"copy_fields", "other_width", "other_offset"}) {
    const auto& row = rows.at(name);
    const auto source = cli_fixture::Read(fs::path(output) / row.at("source").get<string>());
    Require(row.at("parameter_layouts").size() == 2, row.dump());
    if (string(name) == "copy_fields") {
      const auto declaration = source.find("struct InputRecord1 {");
      Require(declaration != string::npos && declaration == source.rfind("struct InputRecord1 {") &&
              row.at("record_interface").at("requires_register_state") == true &&
              row.at("address_inputs").at(0).at("record_type_slot") == 1 &&
              row.at("address_inputs").at(1).at("record_type_slot") == 1 &&
              source.find("[](RegisterState& s, const InputRecord1 record1, const InputRecord1 record2)") != string::npos &&
              source.find("apply_records(s, InputRecord1{address1}, InputRecord1{address2});") != string::npos &&
              source.find("record1.field_8.load_") < source.find("record2.field_0.store_") &&
              source.find("record2.field_8.store_") != string::npos, source);
    } else {
      Require(!row.contains("record_interface") && source.find("InputRecord") == string::npos, source);
    }
  }
  const auto child = body("opaque");
  const auto& leaf = rows.at("sum_leaf");
  Require(leaf.contains("source") && leaf.contains("scalar_projection"), leaf.dump());
  for (auto name : {"before_leaf", "after_leaf", "tail_leaf"}) {
    const auto& row = rows.at(name);
    const auto& edges = row.at("reading").at("calls");
    Require(edges.size() == 2 && !edges.front().contains("entry_interface") &&
            edges.back().value("entry_interface", "") == "scalar_projection" &&
            !row.at("call_summary").at("calls").back().contains("entry_interface"), row.dump());
    const auto text = body(name);
    Require(text.find(leaf.at("id").get<string>() +
                      "[sum_leaf](low32(after_return(+0, s.x0)), reg[2]:32), s, site=+4);"
                      " // on normal return -> reg[0]:32") != string::npos, text);
  }
  const auto& many = rows.at("many_outputs");
  Require(many.contains("register_projection") && !many.contains("scalar_projection"), many.dump());
  const auto& shape = many.at("register_projection");
  Require(shape.at("inputs") == Json::array({Json{{"register", 0}, {"bits", 32}}}) &&
          shape.at("additional_writes") == Json::array({Json{{"register", 8}, {"bits", 64}},
                                                         Json{{"register", 9}, {"bits", 64}}}),
          shape.dump());
  for (auto name : {"many_call", "many_tail"}) {
    const auto& row = rows.at(name);
    const auto& calls = row.at("reading").at("calls");
    Require(!calls.front().contains("entry_interface") &&
            calls.back().at("entry_interface") == "register_projection" &&
            !row.at("call_summary").at("calls").back().contains("entry_interface"), row.dump());
    const auto text = body(name);
    Require(text.find("[many_outputs](low32(after_return(+0, s.x0))), s, site=+4);"
                      " // on normal return -> reg[0]:32; writes reg[8]:64 reg[9]:64") != string::npos, text);
  }
  const auto forwarded = body("forward_input");
  const auto prepared = body("prepared");
  for (auto name : {"caller_base", "base_chain"}) {
    const auto& row = rows.at(name);
    const auto& calls = row.at("reading").at("calls");
    Require(calls.front().contains("pre_transfer_values"), string(name) + ": " + body(name));
    const auto& slot = calls.front().at("pre_transfer_values").front();
    Require(slot.at("caller_entry_base") == 1 && slot.at("register") == 0 &&
            slot.at("evaluation") == "entry" && !slot.contains("callee_base") &&
            !calls.front().contains("entry_interface") && !calls.front().contains("input_origins") &&
            !row.at("call_summary").at("calls").front().contains("pre_transfer_values") &&
            body(name).find("reg[0]:64=entry_base(x1)") != string::npos, body(name));
    if (calls.size() > 1) Require(!calls.back().contains("pre_transfer_values"), body(name));
  }
  for (auto name : {"base_narrow", "base_changed", "base_conflict", "base_target"})
    Require(body(name).find("entry_base(") == string::npos, body(name));
  const auto dynamic = body("dynamic_slots");
  const auto& dynamic_calls = rows.at("dynamic_slots").at("reading").at("calls");
  Require(dynamic.find("const u64 callback_from_x4_at_8 = s.x4;") != string::npos &&
          dynamic.find("normal_return_of(callback_from_x4_at_8, s, site=+8); // pre-transfer state only: "
                       "reg[0]:32=5u, reg[2]:64=7ull") != string::npos, dynamic);
  Require(!dynamic_calls.front().contains("function") &&
          !dynamic_calls.front().contains("entry_interface") &&
          !dynamic_calls.front().contains("input_origins") &&
          dynamic_calls.front().at("pre_transfer_values").size() == 2 &&
          !dynamic_calls.back().contains("pre_transfer_values") &&
          !rows.at("dynamic_slots").at("call_summary").at("calls").front().contains("pre_transfer_values"),
          dynamic_calls.dump());
  const auto mixed = body("dynamic_mix");
  const auto one = body("one_load");
  const auto& events = rows.at("one_load").at("reading").at("calls");
  Require(one.find("site=+8); // pre-transfer state only: reg[0]:64=at(+0, read_u64(s.sp + 8ull))") !=
              string::npos && events.front().at("pre_transfer_values").size() == 1 &&
          !events.front().contains("entry_interface") && !events.front().contains("input_origins") &&
          !events.back().contains("pre_transfer_values") &&
          !rows.at("one_load").at("call_summary").at("calls").front().contains("pre_transfer_values"), one);
  for (auto name : {"one_target", "one_replaced", "one_join"})
    Require(body(name).find("pre-transfer state") == string::npos, body(name));
  const auto memory = body("memory_slots");
  const auto& loads = rows.at("memory_slots").at("reading").at("calls");
  Require(memory.find("reg[0]:32=at(+0, read_u32(sp_slot_8)), "
                      "reg[1]:32=at(+8, read_u32(sp_slot_8))") != string::npos &&
          loads.front().at("pre_transfer_values").back().at("definition_offset") == 8 &&
          !loads.front().contains("entry_interface") && !loads.back().contains("pre_transfer_values") &&
          !rows.at("memory_slots").at("call_summary").at("calls").front().contains("pre_transfer_values"),
          memory);
  const auto direct = body("direct_slots");
  Require(direct.find("reg[0]:64=at(+0, read_s32(s.x8 + 4ull)), reg[2]:32=7u") != string::npos, direct);
  Require(body("merged_slots").find("pre-transfer state") == string::npos, body("merged_slots"));
  Require(mixed.find("normal_return_of(s.x30, s, site=+12); // pre-transfer state only: "
                     "reg[0]:64=x19_after_call1 + 24ull, reg[2]:32=7u") != string::npos &&
          mixed.find("[sum_leaf](low32(after_return(+12, s.x0)), 9u)") != string::npos, mixed);
  Require(body("dynamic_merge").find("pre-transfer state") == string::npos, body("dynamic_merge"));
  const auto& prepared_row = rows.at("prepared");
  const auto& entry = prepared_row.at("reading").at("calls").back();
  Require(prepared.find("[opaque], s, site=+12); // pre-transfer state only: "
                        "reg[0]:64=x19_after_call1, reg[2]:32=7u") != string::npos, prepared);
  Require(!entry.contains("input_origins") && !entry.contains("entry_interface") &&
          entry.at("pre_transfer_values").size() == 2 &&
          entry.at("pre_transfer_values").front().at("definition_offset") == 4 &&
          !prepared_row.at("call_summary").at("calls").back().contains("pre_transfer_values"),
          entry.dump());
  const auto prepared_offset = body("prepared_offset");
  Require(prepared_offset.find("reg[0]:64=x19_after_call1 + 24ull, reg[2]:32=7u") != string::npos &&
          rows.at("prepared_offset").at("reading").at("calls").back()
              .at("pre_transfer_values").front().at("definition_offset") == 4, prepared_offset);
  const auto expired = body("expired");
  const auto& expired_calls = rows.at("expired").at("reading").at("calls");
  Require(expired.find("site=+8); // pre-transfer state only: reg[0]:64=9ull, reg[2]:32=7u") != string::npos &&
          expired.find("[opaque], s, site=+12);\n") != string::npos &&
          expired_calls.front().at("pre_transfer_values").size() == 2 &&
          !expired_calls.back().contains("pre_transfer_values"), expired);
  const auto published = body("slot_publish");
  Require(published.find("sp_plus_12_read2") != string::npos &&
          published.find("sp_plus_12_read5") != string::npos &&
          published.find("s.sp + 8ull, sp_plus_12_read2, true, false") <
              published.find("sp_plus_12_read5") &&
          published.find("value6 = sp_plus_12_read5 - 1u") != string::npos &&
          published.find("value6 / 2u") != string::npos &&
          published.find("s.sp + 4ull, unsigned_quotient8, true, false") != string::npos, published);
  const auto flags_input = body("flags_input");
  const auto& flags_edge = rows.at("flags_input").at("reading").at("calls").front();
  Require(flags_input.find("reg[0]:32=3u, reg[2]:32=value3") != string::npos &&
          flags_edge.at("pre_transfer_values").back().at("definition_offset") == 8 &&
          !flags_edge.contains("input_origins") && !flags_edge.contains("entry_interface"), flags_input);
  for (const auto* name : {"flags_carry", "flags_mask"}) {
    const auto text = body(name);
    const auto helper = text.find("add_carry_flags(") == string::npos ? "logical_flags(" : "add_carry_flags(";
    const auto at = text.find(helper);
    Require(at < text.find("normal_return_of(") && text.find(helper, at + 1) == string::npos &&
            text.find("=value1", text.find("pre-transfer state only")) != string::npos, text);
  }
  const auto history = body("flags_at_write");
  const auto helper = history.find("add_carry_flags(");
  const auto& historical_call = rows.at("flags_at_write").at("reading").at("calls").front();
  Require(helper != string::npos && history.find("add_carry_flags(", helper + 1) == string::npos &&
          !historical_call.contains("entry_interface") && !historical_call.contains("input_origins") &&
          history.find("reg[0]:64=at(+16, (!s.z) ? s.x9 : ~s.x10)") != string::npos &&
          history.find("reg[1]:64=at(+20, s.x12 + ~s.x13 + s.c)") != string::npos, history);
  const auto alternatives = body("flags_alternatives");
  Require(alternatives.find("reg[0]:64=at(") == string::npos, alternatives);
  const auto replaced_flags = body("flags_replace");
  Require(replaced_flags.find("reg[0]:32=3u, reg[1]:32=4u") != string::npos &&
          replaced_flags.find("add_flags(") < replaced_flags.find("sub_flags(") &&
          replaced_flags.find("sub_flags(") < replaced_flags.find("normal_return_of("), replaced_flags);
  const auto loaded = body("loaded_inputs");
  const auto& loaded_calls = rows.at("loaded_inputs").at("reading").at("calls");
  Require(loaded.find("sp_plus_12_read1") != string::npos &&
          loaded.find("sp_plus_16_read5") != string::npos &&
          loaded.find("reg[0]:32=value3, reg[1]:64=value6") != string::npos &&
          loaded_calls.size() == 2 && !loaded_calls.back().contains("pre_transfer_values") &&
          !loaded_calls.front().contains("input_origins") &&
          loaded_calls.front().at("pre_transfer_values").at(0).at("definition_offset") == 8 &&
          loaded_calls.front().at("pre_transfer_values").at(1).at("definition_offset") == 20, loaded);
  for (const auto* name : {"selected_input", "carry_input"}) {
    const auto text = body(name);
    const auto assigned = text.find("const u32 value2 = ");
    const auto changed_flags = text.find("sub_flags", assigned);
    Require(assigned < changed_flags && changed_flags < text.find("normal_return_of(") &&
            text.find("reg[0]:32=value2, reg[1]:32=12u") != string::npos &&
            rows.at(name).at("reading").at("calls").front().at("pre_transfer_values")
                .front().at("definition_offset") == 4, text);
  }
  const auto killed = body("loaded_kill");
  Require(killed.find("reg[0]:32=4u, reg[1]:32=8u") != string::npos &&
          killed.find("reg[0]:32=value3") == string::npos, killed);
  const auto old = body("old_register");
  Require(old.find("reg[0]:32=at(+0, u32(s.x8)), reg[1]:64=at(+4, s.x9 - 16ull)") != string::npos, old);
  const auto after_join = body("mutable_offset");
  const auto product_state = body("physical_product");
  const auto& product_call = rows.at("physical_product").at("reading").at("calls").front();
  Require(product_state.find("reg[0]:64=at(+0, s.x10 + s.x8 * s.x9), reg[2]:32=7u") != string::npos &&
          !product_call.contains("entry_interface") && !product_call.contains("input_origins") &&
          product_call.at("pre_transfer_values").front().at("definition_offset") == 0, product_state);
  Require(after_join.find("reg[0]:64=at(+16, s.x19 + 24ull), reg[2]:32=7u") != string::npos, after_join);
  const auto flags_join = body("mutable_flags");
  const auto subtraction = flags_join.find("sub_flags(");
  const auto snapshot = flags_join.find("const u64 value5 = s.x19 - s.x20;");
  const auto use = flags_join.find("reg[0]:64=value5, reg[2]:32=7u");
  Require(subtraction < snapshot && snapshot < use && use != string::npos &&
          flags_join.find("sub_flags(", subtraction + 1) == string::npos, flags_join);
  for (const auto* name : {"ambiguous", "mixed_offset", "joined_register"})
    Require(body(name).find("pre-transfer state") == string::npos, body(name));
  Require(forwarded.find("const u64 x19_after_call1 = s.x19;") != string::npos &&
          forwarded.find("s.x2 = u32(x19_after_call1);") != string::npos &&
          forwarded.find(", u32(x19_after_call1)), s, site=+8);") != string::npos, forwarded);
  const auto repeated = body("repeat_input");
  const auto offset = body("offset_input");
  Require(offset.find("const u64 x19_after_call1 = s.x19;") != string::npos &&
          offset.find("u32(x19_after_call1) + 7u") != string::npos, offset);
  const auto latest = body("latest_offset");
  Require(rows.at("latest_offset").at("reading").at("calls").back()
              .at("input_origins").back().at("evaluation") == "immutable", latest);
  Require(latest.find("x20_after_call2 - x21_after_call2") != string::npos &&
          latest.find("x20_after_call1") == string::npos &&
          latest.find("x21_after_call1") == string::npos, latest);
  Require(repeated.find("x19_after_call1") == string::npos &&
          repeated.find(", u32(x19_after_call2)), s, site=+12);") != string::npos, repeated);
  for (const auto name : {"replace_input", "join_input", "replace_offset", "merge_offset"}) {
    const auto text = body(name);
    Require(text.find("x19_after_call") == string::npos, text);
  }
  const auto twice = body("twice_input");
  const auto second = twice.find(", 5u), s, site=+16);");
  Require(second != string::npos && twice.find(", 3u), s, site=+8);") < second, twice);
  Require(body("before_leaf") == body("after_leaf"), "callee order affected reading");
  const auto copy = body("copy_input");
  const auto check_reply = [&](const char* name, unsigned site, unsigned reg) {
    const auto& edge = rows.at(name).at("reading").at("calls").back();
    const auto& origin = edge.at("input_origins").back();
    Require(origin.at("register") == 2 && origin.at("definition_bits") == 32 &&
            origin.contains("normal_reply") &&
            origin.at("normal_reply") == Json{{"byte_offset", site}, {"register", reg}},
            edge.dump());
  };
  check_reply("copy_input", 0, 0);
  check_reply("forward_input", 0, 19);
  check_reply("repeat_input", 4, 19);
  const auto& reply_slots = rows.at("reply_slots");
  const auto& indirect = reply_slots.at("reading").at("calls").back();
  Require(indirect.contains("pre_transfer_values") && !indirect.contains("input_origins") &&
          !reply_slots.at("call_summary").at("calls").back().contains("pre_transfer_values"),
          indirect.dump());
  const auto& slot = indirect.at("pre_transfer_values").back();
  Require(slot.at("register") == 2 && slot.at("definition_bits") == 64 &&
          slot.at("definition_offset") == 4 && slot.contains("normal_reply") &&
          slot.at("normal_reply") == Json{{"byte_offset", 0}, {"register", 0}}, slot.dump());
  for (const auto name : {"replace_input", "join_input", "offset_input", "latest_offset"}) {
    const auto& edge = rows.at(name).at("reading").at("calls").back();
    if (edge.contains("input_origins"))
      for (const auto& input : edge.at("input_origins"))
        Require(!input.contains("normal_reply"), edge.dump());
  }
  const auto computed = body("computed_input");
  Require(computed.find("[sum_leaf](at(+4, read_u32(s.x4 + 8ull)), "
                        "at(+8, u32(u32(s.x5) + 3u))), s, site=+12);") != string::npos, computed);
  const auto wide = body("wide_input");
  const auto typed = body("typed_product");
  const auto& products = rows.at("typed_product").at("reading").at("calls");
  Require(typed.find("[byte_product](u8(257u), u8(258u))") != string::npos &&
          products.at(1).at("helper_parameters").size() == 2 &&
          products.at(1).at("helper_parameters").front().at("storage_bits") == 32 &&
          !products.at(0).contains("helper_parameters") && !products.at(2).contains("helper_parameters") &&
          !rows.at("typed_product").at("call_summary").at("calls").at(1).contains("helper_parameters"), typed);
  Require(wide.find("[wide_leaf](after_return(+0, s.x0), zero_extend64(7u))") != string::npos, wide);
  const auto& origins = rows.at("wide_input").at("reading").at("calls").back().at("input_origins");
  Require(origins.size() == 2 && origins.at(1).at("register") == 2 &&
          origins.at(1).at("definition_offset") == 4 && origins.at(1).at("definition_bits") == 32 &&
          origins.at(1).at("conversion") == "zero_extend64", origins.dump());
  Require(copy.find("[sum_leaf](at(+8, read_u32(s.sp + 8ull)), u32(x0_after_call1)), s, site=+12)") != string::npos, copy);
  for (const auto name : {"shared_input", "loop_input"}) {
    const auto text = body(name);
    const auto& edge = rows.at(name).at("reading").at("calls").back();
    const auto literal = string(name) == "shared_input" ? "11u" : "13u";
    Require(text.find(string(", ") + literal + "), s, site=") != string::npos &&
            edge.at("input_origins").back().at("definition_offset") == 4, text);
  }
  for (const auto name : {"join_local", "join_state", "join_loop_exit"}) {
    const auto text = body(name);
    const auto& edge = rows.at(name).at("reading").at("calls").back();
    const bool projected = string(name) == "join_local";
    const auto key = projected ? "input_origins" : "pre_transfer_values";
    Require(edge.contains(key), text + edge.dump());
    const auto& value = edge.at(key).back();
    const auto local = value.at("expression").get<string>();
    const auto first_write = text.find(local + " = ");
    const auto choice = text.find(" ? ", first_write);
    Require(value.at("register") == 2 && value.value("evaluation", "") == "joined" &&
            !value.contains("definition_offset") &&
            value.at("definition_bits") == (string(name) == "join_state" ? 64 : 32) &&
            value.value("conversion", "") == (projected ? "zero_extend64" : "") &&
            !local.empty() && first_write != string::npos &&
            (text.find(local + " = ", first_write + 1) < text.rfind("normal_return_of") ||
             (choice < text.find(';', first_write) && text.find(" : ", choice) < text.find(';', first_write))) &&
            text.find(local, text.rfind("normal_return_of")) != string::npos,
            text + edge.dump());
  }
  // The loop body that always runs ends with one concrete writer.
  for (const auto name : {"join_missing", "join_clobber", "join_loop"}) {
    const auto& edge = rows.at(name).at("reading").at("calls").back();
    for (const auto& input : edge.value("pre_transfer_values", Json::array()))
      Require(input.at("register") != 2 || input.value("evaluation", "") != "joined", body(name));
  }
  const auto observed = body("shared_load");
  Require(observed.find("reg[0]:32=at(+0, read_u32(s.sp + 8ull))") != string::npos, observed);
  for (const auto name : {"kill_input", "merge_input", "killed_arm", "loop_change"}) {
    const auto text = body(name);
    Require(text.find(", reg[2]:32), s, site=") != string::npos, text);
  }
  Require(body("caller").find("[opaque], s, site=") != string::npos, "refused target projected");
  Require(child.find("const u64 callback_from_x1_at_0 = s.x1;") <
              child.find("normal_return_of(callback_from_x1_at_0,") &&
          child.find("normal_return_of(callback_from_x1_at_0,") < child.find("s.store_") &&
          child.find("s.store_") < child.find("return_to(s.x30"), child);
  const auto caller = body("caller");
  Require(caller.find("[opaque]") < caller.find("if (") && caller.find("if (") < caller.find("s.store_") &&
          caller.find("s.store_") != string::npos, caller);
  const auto tail = body("wrapper");
  Require(tail.find("tail_transfer(") != string::npos && tail.find("[caller]") != string::npos &&
          tail.find("normal_return_of(") == string::npos, tail);
  const auto recursive = body("cycle");
  Require(recursive.find("[cycle]") < recursive.find("[opaque]") &&
          recursive.find("[opaque]") != string::npos, recursive);
  const auto& calls = rows.at("outside").at("reading").at("calls");
  Require(calls.size() == 1 && calls.front().contains("target_va") &&
          !calls.front().contains("function"), calls.dump());
  Require(!rows.at("jump").contains("reading") && !rows.at("ordinary").contains("reading") &&
          rows.at("ordinary").at("recovery_level") == "strict", output);
}

void SealedReads(const Tools& tools, bool big) {
  struct Case {
    string name, body;
    const char* fixed = nullptr;
    const char* movable = fixed;
  };
  const auto masked = [](unsigned mask) {
    return "and x8,x1,#255\nand x9,x8,#" + std::to_string(mask) + "\ntst x9,x9\n"
           "adr x10,.Lleaf\nadr x11,.Lother\ncsel x10,x10,x11,eq\nblr x10";
  };
  const std::vector<Case> cases{
      {"callback_saved", "mov x19,x2\nbl .Lleaf\nblr x19", unknown_target},
      {"callback_volatile", "mov x10,x2\nbl .Lleaf\nblr x10", unknown_target},
      {"callback_loop", "mov x19,x0\n1: bl .Lleaf\nblr x19\ncbnz x0,1b", unknown_target},
      {"callback_lost", "mov x19,x0\n1: blr x19\nmov x19,x3\ncbnz x0,1b", unknown_target},
      {"callback_narrow", "mov w19,w2\nbl .Lleaf\nblr x19", unknown_target},
      {"callback_spill", "str x3,[sp,#8]\nbl .Lleaf\nldr x9,[sp,#8]\nblr x9", unknown_target},
      {"callback_partial_spill", "str x3,[sp,#8]\nbl .Lleaf\nstr w0,[sp,#12]\nldr x9,[sp,#8]\nblr x9", unknown_target},
      {"callback_alias_spill", "str x3,[sp,#8]\nbl .Lleaf\nstr x0,[x1]\nldr x9,[sp,#8]\nblr x9", unknown_target},
      {"callback_below_sp", "stur x3,[sp,#-8]\nbl .Lleaf\nldur x9,[sp,#-8]\nblr x9", unknown_target},
      {"spill", "adr x8,.Lleaf\nstr x8,[sp,#8]\nmov x8,#0\nldr x9,[sp,#8]\nblr x9"},
      {"spill_alias", "adr x8,.Lleaf\nstr x8,[sp,#8]\nadd x9,sp,#8\nldr x9,[x9]\nblr x9"},
      {"spill_join", "cbz x0,1f\nadr x8,.Lleaf\nstr x8,[sp,#8]\nb 2f\n"
                     "1: adr x9,.Lleaf\nstr x9,[sp,#8]\n2: ldr x10,[sp,#8]\nblr x10"},
      {"spill_conflict", "adr x8,.Lleaf\nstr x8,[sp,#8]\ncbz x0,1f\n"
                         "adr x8,.Lother\nstr x8,[sp,#8]\n1: ldr x8,[sp,#8]\nblr x8", unknown_target},
      {"spill_missing", "cbz x0,1f\nadr x8,.Lleaf\nstr x8,[sp,#8]\n1: ldr x8,[sp,#8]\nblr x8", unknown_target},
      {"spill_overlap", "adr x8,.Lleaf\nstr x8,[sp,#8]\nstrb w1,[sp,#15]\nldr x8,[sp,#8]\nblr x8", unknown_target},
      {"spill_word", "adr x8,.Lleaf\nstr w8,[sp,#8]\nldr w8,[sp,#8]\nblr x8", unknown_target},
      {"spill_escape", "adr x8,.Lleaf\nstr x8,[sp,#16]\nldr x8,[sp,#16]\nblr x8", unknown_target},
      {"spill_barrier", "adr x8,.Lleaf\nstr x8,[sp,#8]\nbl .Lleaf\nldr x8,[sp,#8]\nblr x8", unknown_target},
      {"spill_external", "adr x8,.Lleaf\nstr x8,[sp,#8]\nstr w1,[x0]\nldr x8,[sp,#8]\nblr x8", unknown_target},
      {"spill_loop", "adr x8,.Lleaf\nstr x8,[sp,#8]\n1: ldr x9,[sp,#8]\n"
                     "str x9,[sp,#8]\nsub x0,x0,#1\ncbnz x0,1b\nblr x9"},
      {"spill_loop_lost", "adr x8,.Lleaf\nstr x8,[sp,#8]\n1: ldr x9,[sp,#8]\n"
                          "adr x8,.Lother\nstr x8,[sp,#8]\ncbnz x0,1b\nblr x9", unknown_target},
      {"spill_released", "adr x8,.Lleaf\nstr x8,[sp,#8]\nadd sp,sp,#16\n"
                         "sub sp,sp,#16\nldr x9,[sp,#8]\nblr x9", unknown_target},
      {"spill_straddle", "adr x8,.Lleaf\nstur x8,[sp,#9]\nldur x9,[sp,#9]\nblr x9", unknown_target},
      {"spill_relative_zero", "adr x8,.Lleaf\nstr x8,[sp,#8]\ncbz x0,1f\n"
                              "mov x8,#0\nstr x8,[sp,#8]\n1: ldr x8,[sp,#8]\nblr x8", unknown_target},
      {"merged", "cbz x0,1f\nadr x8,.Lleaf+4\nsub x8,x8,#4\nb 2f\n1: adr x8,.Lleaf\n2: mov x30,x8\nblr x30"},
      {"mixed_base", "cbz x0,1f\nadr x8,.Lleaf\nb 2f\n1: mov x8,#0\n2: blr x8", unknown_target},
      {"neutral_left", "adr x8,.Lleaf\nmov x10,#1\nbic x9,x8,x10,lsr #1\nblr x9"},
      {"neutral_right", "adr x8,.Lleaf\nmov x10,#0\neor x9,x10,x8\nblr x9"},
      {"neutral_complement", "adr x8,.Lleaf\nmov x10,#-1\neon x9,x8,x10\nblr x9"},
      {"neutral_extract", "adr x8,.Lleaf\nextr x9,x0,x8,#0\nblr x9"},
      {"neutral_shift", "adr x8,.Lleaf\nmov x10,#128\nlsr x9,x8,x10\nblr x9"},
      {"neutral_low_count", "adr x8,.Lleaf\nand x10,x0,#-64\nror x9,x8,x10\nblr x9"},
      {"neutral_shift_join", "mov x10,#64\ncbz x0,1f\nmov x10,#192\n"
                             "1: adr x8,.Lleaf\nasr x9,x8,x10\nblr x9"},
      {"neutral_masked_left", "adr x8,.Lleaf\nand x10,x0,#-256\neor x9,x8,x10,lsl #56\nblr x9"},
      {"neutral_masked_right", "adr x8,.Lleaf\nand x10,x0,#255\nbic x9,x8,x10,lsr #8\nblr x9"},
      {"neutral_byte_add", "adr x8,.Lleaf-12\nand x10,x0,#-256\norr x10,x10,#3\n"
                           "add x9,x8,w10,uxtb #2\nblr x9"},
      {"neutral_byte_sub", "adr x8,.Lleaf-4\norr x10,x0,#255\nsub x9,x8,w10,sxtb #2\nblr x9"},
      {"neutral_count_loop", "mov x1,#2\nmov x10,#64\n1: adr x8,.Lleaf\nlsl x9,x8,x10\n"
                             "mov x10,#128\nsub x1,x1,#1\ncbnz x1,1b\nblr x9"},
      {"neutral_lost_sign", "adr x8,.Lleaf-4\norr x10,x0,#127\nsub x9,x8,w10,sxtb #2\nblr x9",
                            unknown_target},
      {"neutral_missing_bit", "adr x8,.Lleaf\nand x10,x0,#-32\nror x9,x8,x10\nblr x9", unknown_target},
      {"neutral_shift_revoke", "mov x10,#64\n1: adr x8,.Lleaf\nlsr x9,x8,x10\n"
                               "mov x10,#65\ncbnz x0,1b\nblr x9", unknown_target},
      {"neutral_mask_revoke", "adr x8,.Lleaf\nand x10,x0,#-128\neor x9,x8,x10,lsl #56\nblr x9",
                               unknown_target},
      {"neutral_divide", "adr x8,.Lleaf\nmov x10,#1\nudiv x9,x8,x10\nblr x9"},
      {"neutral_join", "mov x10,#0\ncbz x0,1f\nsub x10,x0,x0\n"
                       "1: adr x8,.Lleaf\norr x9,x8,x10\nblr x9"},
      {"neutral_loop", "mov x10,#0\n1: adr x8,.Lleaf\neor x9,x8,x10\n"
                       "mov x10,#4\ncbnz x0,1b\nblr x9", unknown_target},
      // Two translated operands cancel to integer zero. Only a fixed
      // image can attempt the unresolved absolute call to address zero.
      {"neutral_bias", "adr x8,.Lleaf\nadr x10,.Lleaf\neor x9,x8,x10\nblr x9",
                       "unresolved_call_target", unknown_target},
      {"as_index", "adr x8,.Lleaf\nldr x7,[sp,x8]\nblr x8", nullptr, "unproven_stack_index"},
      {"lost_base", "adr x8,.Lleaf\nmov w8,w8\nblr x8", nullptr, unknown_target},
      {"selected", "adr x8,.Lleaf\ncmp xzr,xzr\ncsel x8,x8,x0,eq\nblr x8"},
      {"carry_left", "adr x8,.Lleaf-1\ncmp xzr,xzr\nadc x9,x8,xzr\nblr x9"},
      {"carry_right", "adr x8,.Lleaf-1\ncmp xzr,xzr\nadc x9,xzr,x8\nblr x9"},
      {"carry_borrow", "adr x9,.Lleaf+1\ntst x1,x1\nsbcs x9,x9,xzr\nblr x9"},
      {"carry_difference", "adr x8,.Lleaf-1\nadr x9,.Lleaf+1\ncmp xzr,xzr\nsbc x10,x9,x8\n"
                           "adr x8,.Lleaf-2\nadd x9,x8,x10\nblr x9"},
      {"carry_uncertain", "adr x8,.Lleaf\ncmp x1,x2\nadc x9,x8,xzr\nblr x9", unknown_target},
      {"carry_narrow", "adr x8,.Lleaf\ntst x1,x1\nadc w9,w8,wzr\nblr x9", nullptr, unknown_target},
      {"carry_double_bias", "adr x8,.Lleaf\nadr x10,.Lleaf\ntst x1,x1\nadc x9,x8,x10\n"
                            "sub x9,x9,x10\nblr x9", nullptr, unknown_target},
      {"carry_negative_bias", "adr x8,.Lleaf\ncmp xzr,xzr\nsbc x9,xzr,x8\nneg x9,x9\nblr x9",
                              nullptr, unknown_target},
      {"compare_zero", "adr x8,.Lleaf\ncmp x0,#0\ncsel x8,x8,x1,cs\nblr x8"},
      {"bounded_byte", "adr x8,.Lleaf\nmov x10,#1020\ncmp x10,w0,uxtb #2\ncsel x9,x8,x1,cs\nblr x9"},
      {"bounded_byte_short", "adr x8,.Lleaf\nmov x10,#1019\ncmp x10,w0,uxtb #2\n"
                             "csel x9,x8,x1,cs\nblr x9", unknown_target},
      {"bounded_signed", "adr x8,.Lleaf\nmov x10,#127\ncmp x10,w0,sxtb\ncsel x9,x8,x1,ge\nblr x9"},
      {"bounded_negative", "adr x8,.Lleaf\nmov x10,#255\ncmp x10,w0,sxtb\n"
                           "csel x9,x8,x1,cs\nblr x9", unknown_target},
      {"bounded_stride", "adr x8,.Lleaf\nmov x10,#3\ncmp x10,x0,lsl #2\ncsel x9,x8,x1,ne\nblr x9"},
      {"bounded_stride_hit", "adr x8,.Lleaf\nmov x10,#4\ncmp x10,x0,lsl #2\n"
                             "csel x9,x8,x1,ne\nblr x9", unknown_target},
      {"bounded_right", "adr x8,.Lleaf\nmov x10,#8\ncmp x10,x0,lsr #61\ncsel x9,x8,x1,hi\nblr x9"},
      {"bounded_loop", "adr x8,.Lleaf\nmov x10,#255\n1: cmp x10,w0,uxtb\ncsel x9,x8,x1,cs\n"
                       "mov x10,#254\ncbnz x2,1b\nblr x9", unknown_target},
      {"edge_taken", "adr x8,.Lleaf\ncmp x0,x1\nb.eq 1f\nb 2f\n1: csel x8,x8,x1,eq\n2: blr x8"},
      {"edge_fallthrough", "adr x8,.Lleaf\ncmp x0,x1\nb.hi 1f\ncsel x8,x1,x8,hi\n1: blr x8"},
      {"edge_parallel", "adr x8,.Lleaf\ncmp x0,x1\nb.eq 1f\n1: csel x8,x8,x1,eq\nblr x8", unknown_target},
      {"edge_clobber", "adr x8,.Lleaf\ncmp x0,x1\nb.ne 1f\ncmp x0,#1\ncsel x8,x8,x1,eq\n1: blr x8",
       unknown_target},
      {"compare_min", "adr x8,.Lleaf\nmov x9,#0x8000000000000000\ncmp x0,x9\ncsel x8,x8,x1,ge\nblr x8"},
      {"compare_near", "adr x8,.Lleaf\nmov x9,#0x8000000000000001\ncmp x0,x9\ncsel x8,x8,x1,ge\nblr x8",
       unknown_target},
      {"compare_fallback", "adr x8,.Lleaf\ntst x1,x1\nccmp x0,#0,#2,eq\ncsel x8,x8,x1,cs\nblr x8"},
      {"compare_conflict", "adr x8,.Lleaf\ntst x1,x1\nccmp x0,#0,#0,eq\ncsel x8,x8,x1,cs\nblr x8",
       unknown_target},
      {"difference_zero", "adr x8,.Lleaf\ncmp x0,x1\nb.ne 1f\ncsel x8,x8,x1,cs\nblr x8\n1: nop"},
      {"sum_zero", "adr x8,.Lleaf\ncmn x0,x1\nb.ne 1f\ncsel x8,x8,x1,cs\nblr x8\n1: nop", unknown_target},
      {"sum_negative", "adr x8,.Lleaf\ncmn w0,w1\nb.pl 1f\ncsel x8,x8,x1,ne\nblr x8\n1: nop"},
      {"fallback_negative", "adr x8,.Lleaf\ncmp w2,#0\nccmp w0,w1,#12,eq\nb.pl 1f\n"
                            "csel x8,x8,x1,ne\nblr x8\n1: nop", unknown_target},
      {"masked_sign", "adr x8,.Lleaf\ntst x0,#255\ncsel x8,x8,x1,pl\nblr x8"},
      {"cleared_carry", "adr x8,.Lleaf\nands xzr,x0,x1\ncsel x8,x1,x8,cs\nblr x8"},
      {"forced_sign", "adr x8,.Lleaf\nmov x9,#0x8000000000000001\nbics xzr,x9,x1,lsr #1\ncsel x8,x8,x0,mi\nblr x8"},
      {"equal_relative", "adr x8,.Lleaf\nadr x9,.Lleaf\ntst x0,x1\ncsel x8,x8,x9,eq\nblr x8"},
      {"increment_relative", "adr x8,.Lleaf-1\ntst x0,#255\ncsinc x8,x1,x8,mi\nblr x8"},
      {"inverted_relative", "adr x8,.Lleaf\ntst x0,#255\ncsinv x8,x1,x8,mi\nmvn x8,x8\nblr x8",
       nullptr, unknown_target},
      {"narrow_relative", "adr x8,.Lleaf\ntst x0,#255\ncsel w8,w8,w1,pl\nblr x8", nullptr, unknown_target},
      {"mixed_select", "adr x8,.Lleaf\nmov x9,#0\ntst x0,x1\ncsel x8,x8,x9,eq\nblr x8", unknown_target},
      {"variable_sign", "adr x8,.Lleaf\nmov x9,#0x8000000000000001\nbics xzr,x9,x1,asr #1\n"
                        "csel x8,x8,x0,mi\nblr x8", unknown_target},
      {"vector", "adr x8,.Lleaf\nfmov d0,x8\nfmov x9,d0\nblr x9"},
      {"vector_upper", "adr x8,.Lleaf\nins v31.d[1],x8\nins v31.d[0],x1\numov x9,v31.d[1]\nblr x9"},
      {"vector_shuffle", "adr x8,.Lleaf\nfmov d0,x8\nzip1 v0.2d,v1.2d,v0.2d\n"
                         "ext v2.16b,v0.16b,v1.16b,#8\nfmov x9,d2\nblr x9"},
      {"vector_select", "adr x8,.Lleaf\ndup v0.2d,x8\nadr x9,.Lleaf\nins v1.d[1],x9\n"
                        "bsl v2.16b,v0.16b,v1.16b\numov x9,v2.d[1]\nblr x9"},
      {"vector_mask", "adr x8,.Lleaf\nfmov d0,x8\norr v0.2s,#0\nmov v1.8b,v0.8b\nfmov x9,d1\nblr x9"},
      {"vector_min", "adr x8,.Lleaf\ndup v0.2d,x8\nadr x9,.Lleaf\nins v31.d[1],x9\n"
                     "smin v31.16b,v0.16b,v31.16b\numov x9,v31.d[1]\nblr x9"},
      {"vector_max", "adr x8,.Lleaf\nfmov d1,x8\numax v1.4h,v1.4h,v1.4h\nfmov x9,d1\nblr x9"},
      {"vector_halving", "adr x8,.Lleaf\nfmov d0,x8\nfmov d1,x8\nshadd v0.2s,v0.2s,v1.2s\n"
                         "urhadd v2.8b,v1.8b,v0.8b\nfmov x9,d2\nblr x9"},
      {"vector_min_conflict", "adr x8,.Lleaf\ndup v0.2d,x8\nadr x9,.Lother\nins v0.d[1],x9\n"
                             "dup v1.2d,x8\numin v2.4s,v0.4s,v1.4s\numov x9,v2.d[1]\nblr x9", unknown_target},
      {"vector_pairwise", "adr x8,.Lleaf\nfmov d0,x8\nsmaxp v1.8b,v0.8b,v0.8b\nfmov x9,d1\nblr x9",
                          unknown_target},
      {"vector_halving_loop", "adr x8,.Lleaf\nfmov d0,x8\nfmov d1,x8\n1: srhadd v2.4h,v0.4h,v1.4h\n"
                              "fmov d1,x1\ncbnz x0,1b\nfmov x9,d2\nblr x9", unknown_target},
      {"vector_partial_equal", "adr x8,.Lleaf\ndup v0.2d,x8\nins v0.h[2],v0.h[6]\nfmov x9,d0\nblr x9"},
      {"vector_join", "cbz x0,1f\nadr x8,.Lleaf\nfmov d0,x8\nb 2f\n"
                      "1: adr x9,.Lleaf\ndup v0.2d,x9\n2: fmov x9,d0\nblr x9"},
      {"vector_changed", "adr x8,.Lleaf\nfmov d0,x8\nins v0.b[2],w0\nfmov x9,d0\nblr x9", unknown_target},
      {"vector_narrow", "adr x8,.Lleaf\nfmov d0,x8\numov w9,v0.s[0]\nblr x9", nullptr, unknown_target},
      {"vector_cross", "adr x8,.Lleaf\nins v0.d[0],x8\next v0.16b,v0.16b,v1.16b,#1\n"
                       "fmov x9,d0\nblr x9", unknown_target},
      {"vector_conflict", "adr x8,.Lleaf\nfmov d0,x8\nadr x9,.Lother\nfmov d1,x9\n"
                          "bsl v2.8b,v0.8b,v1.8b\nfmov x9,d2\nblr x9", unknown_target},
      {"vector_revoked", "adr x8,.Lleaf\nfmov d0,x8\n1: fmov x9,d0\nfmov d0,x1\ncbnz x0,1b\nblr x9",
                         unknown_target},
      {"vector_volatile", "adr x8,.Lleaf\nfmov d0,x8\nbl .Lleaf\nfmov x9,d0\nblr x9", unknown_target},
      {"unavailable", "adr x8,.Lleaf\nldr x8,[sp,x4]\nblr x8", unknown_target},
      {"disjoint_masks", masked(0x100)},
      {"overlapping_masks", masked(0x80), unknown_target},
  };

  // Resolve ADR locally even in ET_REL, where the first address and integer zero share bits.
  string program = Function("leaf", ".Lleaf: ret");
  for (const auto& test : cases) {
    program += Function(test.name, "str x30,[sp,#-16]!\nmov x8,#0\nldr x7,[sp,x8]\n" +
                                   test.body + "\nldr x30,[sp],#16\nret");
  }
  program += Function("other", ".Lother: nop\nret");
  Link("sealed", program, big);
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-Bsymbolic",
                           "sealed.o", "-o", "sealed.so"});
  const string shared = big ? "sealed-shared-be" : "sealed-shared-le";
  const auto linked = Entries(tools, "sealed.so", shared);
  std::ostringstream definitions, checks;
  definitions << cli_fixture::Read(tools.include) << "\n#include \"abcd/native/vector.h\"\n"
              << R"cpp(
u64 add_carry_flags(RegisterState& s, u64 a, u64 b, bool carry) {
  const auto sum = a + b;
  const auto value = sum + carry;
  s.n = value >> 63;
  s.z = value == 0;
  s.c = sum < a || value < sum;
  s.v = (~(a ^ b) & (a ^ value)) >> 63;
  return value;
}
void sub_flags(RegisterState& s, u64 a, u64 b) { add_carry_flags(s, a, ~b, true); }
void logical_flags(RegisterState& s, u64 value) {
  s.n = value >> 63;
  s.z = value == 0;
  s.c = s.v = false;
}
)cpp"
              << Source(shared, linked.at("leaf"));
  for (const auto& test : cases) {
    if (!test.name.starts_with("vector") && !test.name.starts_with("neutral") &&
        !test.name.starts_with("carry_") && !test.name.starts_with("bounded_")) continue;
    const auto& row = linked.at(test.name);
    Check(row, test.movable, shared);
    if (test.movable) continue;
    const auto& edge = row.at("call_summary").at("calls").at(0);
    Require(edge.at("target_va") == linked.at("leaf").at("va") && edge.at("address_domain") == "image" &&
            edge.at("target_evidence") == "register_dataflow" && edge.at("function") == 0, row.dump());
    definitions << '\n' << Source(shared, row);
    checks << "    run(" << row.at("id").get<string>() << ", " << row.at("va") << "ull);\n";
  }
  // Execute the emitted definitions at different biases. The upper bits
  // must survive even when the link-time address fits in a narrow lane.
  floating_guest::Write("vector_targets.cc", definitions.str() + R"cpp(
int main() {
  for (u64 bias : {0ull, 0x123456780000ull})
    for (u64 input : {0ull, 1ull, 127ull, 128ull, 255ull, ~0ull}) {
    auto run = [&](auto function, u64 address) {
      RegisterState s;
      s.literal_pc = bias + address;
      s.x0 = input;
      s.vectors[2][1] = 0x55aa55aa55aa55aaull;
      const auto sp = s.sp, link = s.x30;
      function(s);
      if (s.sp != sp || s.x30 != link || s.accesses != 3 || s.x9 != bias + )cpp" +
      linked.at("leaf").at("va").dump() + "ull) throw 1;\n    };\n" + checks.str() + "  }\n}\n");
  const auto include = fs::path(tools.include).parent_path().parent_path().parent_path() / "include";
  cli_fixture::RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", include.string(),
                           "-c", "vector_targets.cc", "-o", "vector_targets.o"});
  cli_fixture::RunChecked({tools.compiler, "vector_targets.o", "-o", "vector_targets"});
  cli_fixture::RunChecked({"./vector_targets"});
  for (bool fixed : {true, false}) {
    const string output = string(fixed ? "sealed-fixed" : "sealed-movable") + (big ? "-be" : "-le");
    const auto rows = Entries(tools, fixed ? "sealed" : "sealed.o", output);
    for (const auto& test : cases) Check(rows.at(test.name), fixed ? test.fixed : test.movable, output);
    auto check_origin = [&](const string& name, unsigned slot) {
      const auto& row = rows.at(name);
      Require(row.at("indirect_call_origin") ==
                  Json{{"target_register", 19}, {"target_entry_register", slot},
                       {"requires_abi_normal_returns", true}},
              output + ": wrong callback identity " + row.dump());
    };
    check_origin("callback_saved", 2);
    check_origin("callback_loop", 0);
    for (const auto* name : {"callback_volatile", "callback_lost", "callback_narrow", "callback_spill",
                             "callback_partial_spill", "callback_alias_spill", "callback_below_sp"}) {
      const auto& row = rows.at(name);
      Require(!row.contains("indirect_call_origin") && !row.contains("source"), row.dump());
      Require(row.contains("frame_callback_candidate") == (fixed && string(name) == "callback_spill"),
              row.dump());
    }
    if (fixed) {
      const auto& hint = rows.at("callback_spill").at("frame_callback_candidate");
      Require(hint.at("argument") == 3 && hint.at("target_register") == 9 &&
              hint.at("requires_frame_preservation") && hint.at("diagnostic_only"), hint.dump());
    }
    for (const auto* target : {"leaf", "other"}) Check(rows.at(target), nullptr, output);
    const auto source = Source(output, rows.at("disjoint_masks"));
    const auto call = [&](const string& target) { return rows.at(target).at("id").get<string>() + "(s);"; };
    Require(source.find(call("leaf")) != string::npos && source.find(call("other")) == string::npos,
            output + ": " + source);
  }
  std::cout << "Sealed register SSA: fixed and movable " << cases.size() << '\n';
}

// Replay the actual emitted body with mutable guest memory. A changed slot
// selects the loaded address, even when the index hasn't changed.
void ReplayTable(const Tools& tools, bool big, const string& output,
                 const std::map<string, Json>& rows, const Json& table) {
  const auto& overlap = rows.at("overlap_reload");
  Require(overlap.contains("callback_candidates") && !overlap.contains("guarded_dispatch"), overlap.dump());
  const auto& dirty = rows.at("tail_dirty");
  Require(dirty.contains("callback_candidates") && !dirty.contains("guarded_dispatch"), dirty.dump());
  const auto& tail = rows.at("tail_reader");
  Require(tail.contains("guarded_dispatch") && tail.at("guarded_dispatch").at("check_sp") &&
          tail.at("call_summary").at("calls")[1].at("tail") && !tail.contains("source"), tail.dump());
  const auto& checked_tail = rows.at("tail_checked");
  Require(checked_tail.contains("guarded_dispatch") && !checked_tail.contains("source") &&
          checked_tail.at("guarded_dispatch").at("checked_dependencies") ==
              Json::array({rows.at("checked_writer").at("checked_return").at("entry")}), checked_tail.dump());
  const auto& reloaded = rows.at("paired_reload");
  Require(reloaded.contains("guarded_dispatch") && !reloaded.contains("source"), reloaded.dump());
  const auto& spill = reloaded.at("guarded_dispatch");
  const auto& reload = spill.at("additional_sites").at(0);
  Require(spill.at("offset") == 8 && reload.at("offset") == 16 && reload.at("argument") == 3 &&
          reload.at("origin_scope") == "preserved_caller_frame" && reload.at("requires_frame_preservation") &&
          reload.at("requires_abi_normal_returns") && reload.at("unknown_target") == "incomplete_before" &&
          reload.at("targets").size() == 1 &&
          reload.at("targets")[0].at("address") == rows.at("first_target").at("va") &&
          reloaded.at("call_summary").at("calls")[1].at("transfer_resolution") == "unknown", reloaded.dump());
  const auto& pair = rows.at("paired_callbacks");
  Require(pair.contains("guarded_dispatch") && !pair.contains("source"), pair.dump());
  const auto& missing = rows.at("missing_group");
  Require(missing.contains("callback_candidates") && !missing.contains("guarded_dispatch"), missing.dump());
  const auto& relayed = rows.at("paired_forwarded");
  Require(relayed.contains("guarded_dispatch"), relayed.dump());
  const auto& second_site = relayed.at("guarded_dispatch").at("additional_sites").at(0);
  Require(second_site.at("argument") == 3 && second_site.at("target_register") == 19 &&
          second_site.at("targets").size() == 1 &&
          second_site.at("targets")[0].at("address") == rows.at("first_target").at("va"), relayed.dump());
  const auto& primary = pair.at("guarded_dispatch");
  const auto& extra = primary.at("additional_sites");
  Require(primary.at("target_register") == 9 && primary.at("offset") == 12 &&
          primary.at("targets").size() == 1 &&
          primary.at("targets")[0].at("address") == rows.at("first_target").at("va") &&
          extra.size() == 1 && extra[0].at("target_register") == 9 && extra[0].at("offset") == 20 &&
          extra[0].at("unknown_target") == "incomplete_before" && !extra[0].at("exhaustive").get<bool>() &&
          extra[0].at("targets").size() == 1 &&
          extra[0].at("targets")[0].at("address") == rows.at("second_target").at("va"), primary.dump());
  const auto& visits = rows.at("two_visits");
  const auto& both = visits.at("guarded_dispatch");
  const auto& writer = rows.at("checked_writer");
  const auto& adapter = writer.at("checked_return");
  const auto& arms = both.at("targets");
  Require(arms.size() == 2 && arms[0].at("address") == rows.at("first_target").at("va") &&
          !arms[0].at("on_match").empty() && !arms[0].contains("checked_entry") &&
          arms[1].at("address") == writer.at("va") && arms[1].at("on_match").empty() &&
          arms[1].at("checked_entry") == adapter.at("entry") &&
          both.at("checked_dependencies") == Json::array({adapter.at("entry")}) &&
          both.at("matched_target_guarantees").empty() && both.at("unknown_target") == "incomplete_before" &&
          !visits.contains("indirect_call_origin") && !visits.contains("source"), visits.dump());
  const auto& stack = rows.at("stack_callback");
  Require(stack.at("callback_projection").at("origin_scope") == "preserved_caller_frame" &&
          stack.at("callback_candidates")[0].at("requires_frame_preservation") &&
          !stack.contains("source") && !stack.contains("indirect_call_origin") &&
          stack.at("call_summary").at("calls")[1].at("transfer_resolution") == "unknown", stack.dump());
  const auto& guarded = stack.at("guarded_dispatch");
  Require(guarded.at("offset") == 16 && guarded.at("unknown_target") == "incomplete_before",
          guarded.dump());
  const auto& loop = rows.at("changing_target");
  Require(loop.at("callback_projection").at("origin_scope") == "entry_prefix" &&
          !loop.contains("indirect_call_origin") && !loop.contains("source"), loop.dump());
  const auto& dynamic = loop.at("guarded_dispatch");
  Require(dynamic.at("offset") == 8 && dynamic.at("target_register") == 9 &&
          dynamic.at("unknown_target") == "incomplete_before" && dynamic.at("targets").size() == 2 &&
          loop.at("callback_projection").at("observed_targets") == 1 &&
          loop.at("forwarded_callbacks").at("witnesses").at(0).at("candidate") ==
              rows.at("second_target").at("id"), loop.dump());
  const auto& forwarded = rows.at("forward_only");
  const auto& indirect = forwarded.at("guarded_dispatch");
  Require(!forwarded.contains("callback_projection") && !forwarded.contains("source") &&
          forwarded.at("forwarded_callbacks").at("observed_targets") == 2 &&
          forwarded.at("forwarded_callbacks").at("register_projection").at("result_bits") == 32 &&
          forwarded.at("forwarded_callbacks").at("witnesses").at(0).at("table_va") == table.at("base_va") &&
          indirect.at("targets") == dynamic.at("targets") && indirect.at("offset") == 4 &&
          indirect.at("unknown_target") == "incomplete_before", forwarded.dump());
  const auto& guard = rows.at("call_table").at("guarded_dispatch");
  const auto base = table.at("base_va").get<std::uint64_t>();
  const auto code = cli_fixture::Read(fs::path(output) / guard.at("path").get<string>());
  std::ostringstream host;
  host << "#define ABCD_TEST_MEMORY_BYTES " << base + 24 << "\n"
       << cli_fixture::Read(tools.include) << '\n'
       << Source(output, rows.at("first_target")) << '\n'
       << Source(output, rows.at("second_target")) << '\n'
       << Source(output, rows.at("write_only")) << '\n'
       << "struct State : RegisterState { unsigned stop = ~0u; void incomplete_return() { throw 2; }"
          " void incomplete_before(unsigned at) { stop = at; } };\n"
       << cli_fixture::Read(fs::path(output) / adapter.at("path").get<string>()) << '\n'
       << "constexpr u64 writer = " << writer.at("va") << "ull;\n"
       << "void tail_read(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / tail.at("guarded_dispatch").at("path").get<string>()) << "\n}\n"
       << "void tail_check(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / checked_tail.at("guarded_dispatch").at("path").get<string>()) << "\n}\n"
       << "void spilled(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / spill.at("path").get<string>()) << "\n}\n"
       << "constexpr u64 spill_link = " << reloaded.at("va") << "ull + 12;\n"
       << "constexpr u64 store_target = " << rows.at("write_only").at("va") << "ull;\n"
       << "void paired(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / primary.at("path").get<string>()) << "\n}\n"
       << "constexpr u64 first_resume = " << pair.at("va") << "ull + 16;\n"
       << "void twice(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / both.at("path").get<string>()) << "\n}\n"
       << "constexpr u64 jump_entry = " << rows.at("jump_table").at("va") << "ull;\n"
       << "void split_table(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / rows.at("split_jump").at("guarded_dispatch")
                            .at("path").get<string>()) << "\n}\n"
       << "void jump_input(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / rows.at("jump_input").at("guarded_dispatch")
                            .at("path").get<string>()) << "\n}\n"
       << "void tail_table(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / rows.at("jump_table").at("guarded_dispatch")
                            .at("path").get<string>()) << "\n}\n"
       << "void invoke(State& s) {\n" << code << "\n}\n"
       << "void reload(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / guarded.at("path").get<string>()) << "\n}\n"
       << "constexpr u64 after_write = " << stack.at("va") << "ull + 12;\n"
       << "void changing(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / dynamic.at("path").get<string>()) << "\n}\n"
       << "void forwarded(State& s) {\n"
       << cli_fixture::Read(fs::path(output) / indirect.at("path").get<string>()) << "\n}\n"
       << "constexpr u64 next_pc = " << loop.at("va") << "ull + 12;\n"
       << "constexpr bool big = " << big << ";\n"
       << "constexpr u64 table = " << base << ", first = " << rows.at("first_target").at("va")
       << ", second = " << rows.at("second_target").at("va") << ";\n"
       << R"cpp(
int main() {
  static State s;
  // A valid function elsewhere in the image is still outside this guard.
  for (u64 address : {first, second, u64{7}}) {
    s.x0 = 16;
    s.x2 = address;
    s.x9 = 0;
    s.sp = 128;
    s.x30 = 30;
    s.write<32, big>(16, 10, false, true);
    s.accesses = 0;
    jump_input(s);
    if (s.x9 != address || s.x2 != address || s.x30 != 30 || s.sp != 128) return 81;
    if (address == first) {
      if (s.stop != ~0u || s.x0 != 10) return 82;
    } else if (s.stop != 4 || s.x0 != 16 || s.accesses) return 83;
    s.stop = ~0u;
    s.accesses = 0;
  }
  // Replace a single slot between invocations. Internal and unknown
  // destinations must stop at BR with the original link still visible.
  for (u64 address : {first, second, jump_entry, jump_entry + 4, u64{7}}) {
    s.sp = 128;
    s.x30 = 30;
    s.x0 = 16;
    s.x1 = 3;
    s.write<64, big>(table + 8, address, false, true);
    s.write<32, big>(16, 10, false, true);
    s.write<32, big>(20, 30, false, true);
    tail_table(s);
    if (s.x30 != 30 || s.sp != 128 || s.x9 != address || s.x1 != 1) return 51;
    if (address == first || address == second) {
      if (s.stop != ~0u || s.x0 != (address == first ? 10 : 30)) return 52;
    } else if (s.stop != 16 || s.x0 != 16) return 53;
    s.stop = ~0u;
    s.accesses = 0;
    s.x0 = 16;
    s.x2 = 1;
    split_table(s);
    if (s.x30 != 30 || s.sp != 128 || s.x9 != address) return 54;
    if (address == first || address == second) {
      if (s.stop != ~0u || s.x0 != (address == first ? 10 : 30)) return 55;
    } else if (s.stop != 16 || s.x0 != 16) return 56;
    s.stop = ~0u;
    s.accesses = 0;
    s.x0 = 16;
    s.x2 = 0;
    s.x9 = 7;
    split_table(s);
    if (s.stop != ~0u || s.x0 != 10 || s.x30 != 30 || s.sp != 128 || s.x9 != 7) return 57;
    s.stop = ~0u;
    s.accesses = 0;
  }
  // Check the caller's frame before forwarding. A write to the saved
  // link must stop the transfer before the tail reader can change X0.
  for (bool alias : {false, true}) {
    s.sp = 128;
    s.x30 = 30;
    s.x0 = alias ? 116 : 16;
    s.x1 = 7;
    s.x2 = store_target;
    s.write<32, big>(s.x0, 81, false, true);
    try {
      tail_read(s);
      if (alias || s.x0 != 81 || s.x30 != 30 || s.sp != 128) return 46;
    } catch (int error) {
      if (!alias || error != 2 || s.x0 != 116 || s.sp != 128 ||
          s.x30 != (big ? (7ull << 32) + 30 : 7)) return 47;
    }
    // The tail destination itself may fail its own link check.
    s.x0 = 16;
    s.x30 = 30;
    s.x2 = first;
    s.write<32, big>(16, alias ? 112 : 32, false, true);
    try {
      tail_check(s);
      if (alias || s.x30 != 30 || s.sp != 128 || s.x0 != 32) return 48;
    } catch (int error) {
      if (!alias || error != 2 || s.x30 != 7 || s.sp != 128) return 49;
    }
  }
  // The first indirect callee may overwrite the second target. The
  // candidate only selects a guard. It must never replace the actual load.
  for (bool alias : {false, true}) {
    s.sp = 128;
    s.x30 = 30;
    s.x0 = alias ? 112 : 16;
    s.x1 = 1;
    s.x2 = store_target;
    s.x3 = first;
    s.write<32, big>(16, 81, false, true);
    spilled(s);
    if (!alias && (s.stop != ~0u || s.sp != 128 || s.x30 != 30 || s.x0 != 81)) return 44;
    if (alias && (s.stop != 16 || s.sp != 96 || s.x30 != spill_link ||
                  s.x9 != (big ? 1ull : first + (1ull << 32)))) return 45;
    s.stop = ~0u;
  }
  // Both sites read X9. Supplying the other site's valid target must
  // still stop before the mismatched call and preserve its incoming LR.
  for (unsigned test = 0; test < 3; ++test) {
    s.sp = 128;
    s.x19 = 19;
    s.x30 = 30;
    s.x0 = 16;
    s.x2 = test == 1 ? second : first;
    s.x3 = test == 2 ? first : second;
    s.write<32, big>(16, 32, false, true);
    s.write<32, big>(36, 77, false, true);
    paired(s);
    if (!test && (s.stop != ~0u || s.x0 != 77 || s.x19 != 19 || s.sp != 128 || s.x30 != 30)) return 41;
    if (test == 1 && (s.stop != 12 || s.x30 != 30 || s.x0 != 16 || s.sp != 112)) return 42;
    if (test == 2 && (s.stop != 20 || s.x30 != first_resume || s.x0 != 32 || s.sp != 112)) return 43;
    s.stop = ~0u;
  }
  // The first callback replaces the slot used by the second visit. Exercise
  // a different known target, a miss and corruption inside the checked arm.
  for (unsigned test = 0; test < 3; ++test) {
    s.sp = 128;
    s.x30 = 30;
    s.x0 = test == 2 ? 80 : 96;
    s.x1 = test == 0 ? first : 7;
    s.x2 = writer;
    try {
      twice(s);
      if (test == 2) return 31;
    } catch (int error) {
      if (error != 2 || test != 2 || s.sp != 96 || s.x30 != 7 || s.x19 != 2) return 32;
    }
    if (!test && (s.stop != ~0u || s.sp != 128 || s.x30 != 30 || s.x9 != first ||
                  s.x0 != (big ? 0ull : first))) return 33;
    if (test == 1 && (s.stop != 20 || s.x9 != 7 || s.x19 != 1 || s.sp != 96)) return 34;
    s.stop = ~0u;
  }
  s.sp = 128;
  s.x30 = 30;
  s.accesses = 0;
  s.write<32, big>(16, 10, false, true);
  s.write<32, big>(20, 30, false, true);
  // The writer can replace half of the saved callback. The guard must
  // read the changed address, even when its low word still matches.
  s.x0 = 112;
  s.x1 = 1;
  s.x2 = first;
  reload(s);
  if (s.stop != 16 || s.sp != 96 || s.x30 != after_write ||
      s.x9 != (big ? 1ull : first + (1ull << 32))) return 10;
  s.sp = 128;
  s.x30 = 30;
  s.stop = ~0u;
  s.x0 = 16;
  s.x1 = 30;
  s.x2 = first;
  reload(s);
  if (s.stop != ~0u || s.sp != 128 || s.x30 != 30 || s.x0 != 10) return 11;
  // Only the first request reads the entry argument.
  s.x0 = 16;
  s.x2 = second;
  s.accesses = 0;
  changing(s);
  if (s.stop != 8 || s.x9 != 30 || s.x0 != 30 || s.x30 != next_pc ||
      s.sp != 112 || s.accesses != 3) return 6;
  s.stop = ~0u;
  s.sp = 128;
  s.x30 = 30;
  for (auto target : {first, second, 0ull}) {
    s.x2 = target;
    s.x0 = 16;
    s.accesses = 0;
    forwarded(s);
    if (s.x30 != 30 || s.x29 != 29) return 7;
    if (target) {
      if (s.stop != ~0u || s.x0 != (target == first ? 10 : 30) ||
          s.sp != 128 || s.accesses != 5) return 8;
    } else if (s.stop != 4 || s.x0 != 16 || s.sp != 112 || s.accesses != 2) return 9;
  }
  s.stop = ~0u;
  s.sp = 128;
  for (auto target : {first, second, 0ull}) {
    s.write<64, big>(table, target, false, true);
    s.x0 = 16;
    s.x1 = 0;
    s.accesses = 0;
    invoke(s);
    if (s.x9 != target || s.x30 != 30 || s.x29 != 29) return 1;
    if (target) {
      if (s.stop != ~0u || s.x0 != (target == first ? 15 : 35) ||
          s.sp != 128 || s.accesses != 6) return 2;
    } else if (s.stop != 16 || s.x0 != 16 || s.sp != 112 || s.accesses != 3) return 3;
  }
  s.stop = ~0u;
  s.sp = 128;
  s.accesses = 0;
  s.fault = 2; // after the two frame stores, before target acquisition
  s.x9 = first;
  try { invoke(s); } catch (int) {
    return s.stop == ~0u && s.x9 == first && s.sp == 112 && s.x30 == 30 &&
           s.accesses == 3 && s.x0 == 16 ? 0 : 4;
  }
  return 5;
}
)cpp";
  floating_guest::Write("table.cc", host.str());
  cli_fixture::RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "table.cc", "-o", "table.o"});
  cli_fixture::RunChecked({tools.compiler, "table.o", "-o", "table"});
  cli_fixture::RunChecked({"./table"});
}

void CallbackArguments(const Tools& tools, bool big) {
  const auto program =
      Function("first_target", "ldr w0,[x0]\nret") + Function("second_target", "ldr w0,[x0,#4]\nret") +
      Function("wide_target", "ldr x0,[x0]\nret") + Function("unknown_shape", "ret") +
      Function("multi_a", "mov w8,#7\nmov w9,#11\nmadd w0,w0,w8,w9\nret") +
      Function("multi_b", "mov w8,#2\nmov w9,#5\nmadd w0,w0,w8,w9\nret") +
      Function("multi_c", "mov w8,#2\nmov w10,#5\nmadd w0,w0,w8,w10\nret") +
      Function("same_outputs", "blr x2\nret") + Function("other_outputs", "blr x2\nret") +
      Function("seed_same", "adr x2,multi_a\nbl same_outputs\nadr x2,multi_b\nbl same_outputs\nret") +
      Function("seed_other", "adr x2,multi_a\nbl other_outputs\nadr x2,multi_c\nbl other_outputs\nret") +
      Function("conflicting", "blr x2\nret") + Function("missing", "blr x2\nret") +
      Function("table_only", "blr x2\nret") +
      Function("checked_writer", "str x30,[sp,#-16]!\nstr x1,[x0]\nldr x30,[sp],#16\nret") +
      Function("two_visits", "sub sp,sp,#32\nstp x19,x30,[sp,#16]\nstr x2,[sp]\nmov x19,#2\n"
                             "1: ldr x9,[sp]\nblr x9\nsub x19,x19,#1\ncbnz x19,1b\n"
                             "ldp x19,x30,[sp,#16]\nadd sp,sp,#32\nret") +
      Function("seed_visits", "adr x2,checked_writer\nbl two_visits\nadr x2,first_target\nbl two_visits\nret") +
      Function("paired_reload", "stp x29,x30,[sp,#-32]!\nstr x3,[sp,#16]\nblr x2\nldr x9,[sp,#16]\n"
                                "blr x9\nldp x29,x30,[sp],#32\nret") +
      Function("seed_reload", "adr x2,write_only\nadr x3,first_target\nbl paired_reload\nret") +
      Function("tail_reader", "stp x29,x30,[sp,#-16]!\nblr x2\nldp x29,x30,[sp],#16\nb first_target") +
      Function("seed_tail_reader", "adr x2,write_only\nbl tail_reader\nret") +
      Function("tail_checked", "stp x29,x30,[sp,#-16]!\nblr x2\nldp x29,x30,[sp],#16\nb checked_writer") +
      Function("seed_tail_checked", "adr x2,first_target\nbl tail_checked\nret") +
      Function("tail_dirty", "stp x29,x30,[sp,#-16]!\nblr x2\nb first_target") +
      Function("seed_tail_dirty", "adr x2,first_target\nbl tail_dirty\nret") +
      Function("overlap_reload", "stp x29,x30,[sp,#-32]!\nstr x3,[sp,#16]\nblr x2\nstr wzr,[sp,#20]\n"
                                 "ldr x9,[sp,#16]\nblr x9\nldp x29,x30,[sp],#32\nret") +
      Function("seed_overlap", "adr x2,write_only\nadr x3,first_target\nbl overlap_reload\nret") +
      Function("paired_callbacks", "stp x19,x30,[sp,#-16]!\nmov x19,x3\nmov x9,x2\nblr x9\n"
                                   "mov x9,x19\nblr x9\nldp x19,x30,[sp],#16\nret") +
      Function("seed_pair", "adr x2,first_target\nadr x3,second_target\nbl paired_callbacks\nret") +
      Function("paired_forwarded", "stp x19,x30,[sp,#-16]!\nmov x19,x3\nblr x2\n"
                                   "blr x19\nldp x19,x30,[sp],#16\nret") +
      Function("relay_pair", "mov x3,x4\nadr x2,second_target\nbl paired_forwarded\nret") +
      Function("seed_relay_pair", "adr x4,first_target\nbl relay_pair\nret") +
      Function("missing_group", "stp x19,x30,[sp,#-16]!\nmov x19,x3\nblr x2\n"
                                "blr x19\nldp x19,x30,[sp],#16\nret") +
      Function("seed_missing_group", "adr x2,first_target\nbl missing_group\nret") +
      Function("broken_direct", "mov x19,x0\nret") +
      Function("mixed_calls", "stp x29,x30,[sp,#-16]!\nblr x2\nbl broken_direct\n"
                              "ldp x29,x30,[sp],#16\nret") +
      Function("pass_broken", "adr x2,first_target\nbl mixed_calls\nret") +
      Function("filtered", "stp x29,x30,[sp,#-16]!\nblr x2\nldp x29,x30,[sp],#16\nret") +
      Function("pass_filtered", "adr x2,write_only\nbl filtered\nadr x2,broken_direct\nbl filtered\n"
                                "adr x2,first_target\nbl filtered\nadr x2,write_only\nbl filtered\nret") +
      Function("repeat_input", "mov x9,x2\n1: blr x9\ncbnz x0,1b\nblr x3\nret") +
      Function("changing_target", "stp x29,x30,[sp,#-16]!\nmov x9,x2\n1: blr x9\nmov x9,x0\n"
                                  "cbnz x0,1b\nldp x29,x30,[sp],#16\nret") +
      Function("pass_changing", "adr x2,first_target\nbl changing_target\nret") +
      Function("relay_changing", "mov x2,x3\nbl changing_target\nret") +
      Function("seed_changing", "adr x3,second_target\nbl relay_changing\nret") +
      Function("forward_only", "stp x29,x30,[sp,#-16]!\nblr x2\nldp x29,x30,[sp],#16\nret") +
      Function("relay_table", "mov x2,x3\nbl forward_only\nret") +
      Function("relay_conflict", "mov x2,x3\nbl same_outputs\nret") +
      Function("seed_conflict", "adr x3,multi_a\nbl relay_conflict\nadr x3,multi_c\nbl relay_conflict\nret") +
      Function("jump_input", "mov x9,x2\nbr x9") +
      Function("pass_jump", "adr x2,first_target\nbl jump_input\nret") +
      Function("jump_dirty", "sub sp,sp,#16\nmov x9,x2\nbr x9") +
      Function("pass_dirty_jump", "adr x2,first_target\nbl jump_dirty\nret") +
      Function("seed_table", "adrp x8,table\nadd x8,x8,:lo12:table\nldr x3,[x8,x1,lsl #3]\nbl relay_table\nret") +
      Function("pass_repeat", "adr x2,first_target\nadr x3,second_target\nbl repeat_input\nret") +
      Function("no_prefix", "1: blr x2\ncbnz x0,1b\nblr x3\nret") +
      Function("pass_no_prefix", "adr x2,first_target\nbl no_prefix\nret") +
      Function("relay", "mov x2,x1\nbl dispatch\nret") +
      Function("relay_twice", "mov x1,x3\nbl relay\nret") +
      Function("seed_relay", "adr x3,first_target\nbl relay_twice\nret") +
      Function("narrow_relay", "mov w2,w1\nbl dispatch\nret") +
      Function("seed_narrow", "adr x1,wide_target\nbl narrow_relay\nret") +
      Function("relay_cycle", "cbz x0,1f\nbl relay_cycle\nret\n1: bl dispatch\nret") +
      Function("damaged", "sub sp,sp,#16\nstr x2,[sp]\nbl first_target\nstr w0,[sp,#4]\n"
                          "ldr x2,[sp]\nbl dispatch\nadd sp,sp,#16\nret") +
      Function("seed_damaged", "adr x2,wide_target\nbl damaged\nret") +
      Function("pass_mixed", "adr x2,first_target\nbl conflicting\nadr x2,wide_target\nbl conflicting\nret") +
      Function("pass_unknown", "adr x2,first_target\nbl missing\nadr x2,unknown_shape\nbl missing\nret") +
      Function("pass_table", "adrp x8,table\nadd x8,x8,:lo12:table\nldr x2,[x8,x1,lsl #3]\nbl table_only\nret") +
      Function("dispatch", "stp x29,x30,[sp,#-16]!\nmov x9,x2\nblr x9\nldp x29,x30,[sp],#16\nret") +
      Function("write_only", "str w1,[x0,#4]\nret") +
      Function("stack_callback", "stp x29,x30,[sp,#-32]!\nstr x2,[sp,#16]\nbl write_only\n"
                                 "ldr x9,[sp,#16]\nblr x9\nldp x29,x30,[sp],#32\nret") +
      Function("pass_stack", "adr x2,first_target\nbl stack_callback\nret") +
      Function("computed_writer", "add w2,w0,w1\nstr w2,[x3,#-4]\nret") +
      Function("indexed_writer", "add x4,x0,x1\nstr x4,[x3,w5,sxtw #3]\nret") +
      Function("computed_dispatch", "stp x29,x30,[sp,#-16]!\nblr x6\nldp x29,x30,[sp],#16\nret") +
      Function("indexed_dispatch", "stp x29,x30,[sp,#-16]!\nblr x6\nldp x29,x30,[sp],#16\nret") +
      Function("seed_computed", "adr x6,computed_writer\nbl computed_dispatch\nret") +
      Function("seed_indexed", "adr x6,indexed_writer\nbl indexed_dispatch\nret") +
      Function("forward_writer", "b write_only") +
      Function("forward_dispatch", "stp x29,x30,[sp,#-16]!\nblr x2\nldp x29,x30,[sp],#16\nret") +
      Function("seed_forward", "adr x2,forward_writer\nbl forward_dispatch\nret") +
      Function("write_dispatch", "stp x29,x30,[sp,#-16]!\nblr x2\nldp x29,x30,[sp],#16\nret") +
      Function("read_or_write", "stp x29,x30,[sp,#-16]!\nblr x2\nldp x29,x30,[sp],#16\nret") +
      Function("seed_write", "adr x2,write_only\nbl write_dispatch\nret") +
      Function("seed_either", "adr x2,write_only\nbl read_or_write\nadr x2,first_target\nbl read_or_write\nret") +
      Function("via_address", "adr x2,first_target\nbl dispatch\nadr x2,second_target\nbl dispatch\nret") +
      Function("via_data", "adrp x8,slot\nldr x2,[x8,:lo12:slot]\nbl dispatch\nret") +
      Function("wrong_input", "adr x1,first_target\nbl dispatch\nret") +
      Function("interior", "adr x2,first_target+1\nbl dispatch\nret") +
      Function("ambiguous", "adr x2,first_target\ncbz x0,1f\nadr x2,second_target\n1: bl dispatch\nret") +
      Function("partial", "adrp x8,slot\nldr w2,[x8,:lo12:slot]\nbl dispatch\nret") +
      Function("dynamic", "adrp x8,table\nadd x8,x8,:lo12:table\nldr x2,[x8,x1,lsl #3]\nbl dispatch\nret") +
      Function("extended", "adrp x8,table\nadd x8,x8,:lo12:table\nldr x2,[x8,w1,uxtw #3]\nbl dispatch\nret") +
      Function("fixed_index", "adrp x8,table\nadd x8,x8,:lo12:table\nmov x1,#1\n"
                              "ldr x2,[x8,x1,lsl #3]\nbl dispatch\nret") +
      Function("bad_scale", "adrp x8,table\nadd x8,x8,:lo12:table\nldr x2,[x8,x1]\nbl dispatch\nret") +
      Function("overlap", "adrp x8,outer\nadd x8,x8,:lo12:outer\nldr x2,[x8,x1,lsl #3]\nbl dispatch\nret") +
      Function("invalid", "adrp x8,mixed\nadd x8,x8,:lo12:mixed\nldr x2,[x8,x1,lsl #3]\nbl dispatch\nret") +
      Function("unsized", "adrp x8,slot\nadd x8,x8,:lo12:slot\nldr x2,[x8,x1,lsl #3]\nbl dispatch\nret") +
      Function("call_table", "stp x29,x30,[sp,#-16]!\nadrp x8,table\nadd x8,x8,:lo12:table\n"
                             "ldr x9,[x8,x1,lsl #3]\nblr x9\nadd w0,w0,#5\nldp x29,x30,[sp],#16\nret") +
      Function("slot_zero", "stp x29,x30,[sp,#-16]!\nadrp x8,table\nadd x8,x8,:lo12:table\n"
                            "mov x1,#0\nldr x9,[x8,x1,lsl #3]\nblr x9\nldp x29,x30,[sp],#16\nret") +
      Function("bad_frame", "adrp x8,table\nadd x8,x8,:lo12:table\nldr x9,[x8,x1,lsl #3]\nblr x9\nret") +
      Function("bad_table", "stp x29,x30,[sp,#-16]!\nadrp x8,mixed\nadd x8,x8,:lo12:mixed\n"
                            "ldr x9,[x8,x1,lsl #3]\nblr x9\nldp x29,x30,[sp],#16\nret") +
      Function("dirty_jump", "sub sp,sp,#16\nadrp x8,table\nadd x8,x8,:lo12:table\n"
                             "ldr x9,[x8,x1,lsl #3]\nbr x9") +
      Function("jump_table", "adrp x8,table\nadd x8,x8,:lo12:table\nand x1,x1,#1\n"
                             "ldr x9,[x8,x1,lsl #3]\nbr x9") +
      Function("split_jump", "cbz x2,1f\nadrp x8,table\nadd x8,x8,:lo12:table\n"
                             "ldr x9,[x8,x1,lsl #3]\nbr x9\n1: b first_target") +
      Function("other_use", "adrp x7,table\nadd x7,x7,:lo12:table\nldr x9,[x7,x2,lsl #3]\nbr x9") +
      Function("invalid_use", "adrp x7,mixed\nadd x7,x7,:lo12:mixed\nldr x9,[x7,x2,lsl #3]\nbr x9") +
      ".data\n.balign 8\nslot: .quad second_target\n"
      ".type table,%object\ntable: .quad first_target,second_target,first_target,first_target\n.size table,.-table\n"
      ".type outer,%object\nouter: .quad first_target\n.type inner,%object\ninner: .quad second_target\n"
      ".size outer,.-outer\n.size inner,.-inner\n"
      ".type mixed,%object\nmixed: .quad first_target,second_target+1\n.size mixed,.-mixed\n";
  Link("callbacks", program, big);
  const string output = big ? "callbacks-be" : "callbacks-le";
  const auto rows = Entries(tools, "callbacks", output);
  const auto& dispatch = rows.at("dispatch");
  const auto& forwarded = dispatch.at("forwarded_callbacks");
  const auto& witnesses = forwarded.at("witnesses");
  Require(forwarded.at("diagnostic_only") == true && forwarded.at("exhaustive") == false &&
          forwarded.at("observed_targets") == 1 && forwarded.at("status") == "consistent" &&
          forwarded.at("register_projection") == dispatch.at("callback_projection").at("register_projection") &&
          forwarded.at("byte_offset") == 8 && witnesses.size() == 1 &&
          witnesses[0].at("candidate") == rows.at("first_target").at("id") &&
          witnesses[0].at("caller") == rows.at("seed_relay").at("id") &&
          witnesses[0].at("via").size() == 2 &&
          witnesses[0].at("via")[0].at("input") == 3 && witnesses[0].at("via")[0].at("argument") == 1 &&
          witnesses[0].at("via")[1].at("input") == 1 && witnesses[0].at("via")[1].at("argument") == 2,
          forwarded.dump());
  const auto& repeat = rows.at("repeat_input");
  const auto& jump_input = rows.at("jump_input");
  Require(jump_input.contains("callback_projection") && jump_input.contains("guarded_dispatch"), jump_input.dump());
  const auto& arm = jump_input.at("guarded_dispatch");
  Require(jump_input.at("callback_projection").at("jump_candidate") &&
          jump_input.at("callback_projection").at("argument") == 2 &&
          jump_input.at("entry_region").at("transfers")[0].at("kind") == "jump" &&
          jump_input.contains("refused") && !jump_input.contains("source") &&
          arm.at("tail") && !arm.at("exhaustive") && arm.at("unknown_target") == "incomplete_before" &&
          arm.at("targets").size() == 1 &&
          arm.at("targets")[0].at("address") == rows.at("first_target").at("va"), jump_input.dump());
  const auto& dirty_jump = rows.at("jump_dirty");
  Require(!dirty_jump.contains("callback_projection") && !dirty_jump.contains("guarded_dispatch"),
          dirty_jump.dump());
  const auto& bare = rows.at("no_prefix");
  Require(!bare.contains("entry_region") && !bare.contains("callback_projection") &&
          !bare.at("call_summary").at("calls")[0].contains("candidate_group"), bare.dump());
  const auto& repeated_calls = repeat.at("call_summary").at("calls");
  Require(repeated_calls.size() == 2 && repeated_calls[0].value("candidate_group", "") == "callback_projection" &&
          !repeated_calls[1].contains("candidate_group") && !repeat.contains("guarded_dispatch") &&
          repeat.at("callback_projection").at("origin_scope") == "entry_prefix" &&
          repeat.at("callback_projection").at("observed_targets") == 1 &&
          repeat.at("callback_projection").at("exhaustive") == false &&
          repeat.at("callback_candidates")[0].at("candidate") == rows.at("first_target").at("id"),
          repeat.dump());
  for (const auto* name : {"same_outputs", "other_outputs"}) {
    const auto& row = rows.at(name);
    Check(row, unknown_target, output);
    const auto& group = row.at("callback_projection");
    Require(group.at("exhaustive") == false && group.at("diagnostic_only") == true &&
            group.at("projected_targets") == 2 && group.at("observed_targets") == 2, group.dump());
    const auto text = cli_fixture::Read(fs::path(output) / row.at("reading").at("path").get<string>());
    const auto direct = text.find("// 2 directly supplied candidates, not exhaustive");
    const auto call = text.find("site=+0)");
    Require(direct < call && call != string::npos &&
            text.find("site=+0)", call + 1) == string::npos &&
            !row.at("reading").at("calls").at(0).contains("entry_interface"), text);
    if (string(name) == "same_outputs") {
      const auto forwarded_note = text.find("// 2 forwarded candidates, not exhaustive");
      Require(direct < forwarded_note && forwarded_note < call &&
              text.find("writes reg[8]:64 reg[9]:64", direct) < forwarded_note &&
              text.find("conflicting register interfaces", forwarded_note) < call, text);
      const auto& indirect = row.at("forwarded_callbacks");
      Require(indirect.at("status") == "conflict" && indirect.at("observed_targets") == 2 &&
              indirect.at("projected_targets") == 2 && !indirect.contains("register_projection"), indirect.dump());
      const auto& shape = group.at("register_projection");
      Require(group.at("status") == "consistent" && shape == rows.at("multi_a").at("register_projection") &&
              shape.at("additional_writes").size() == 2, group.dump());
    } else {
      Require(group.at("status") == "conflict" && !group.contains("register_projection"), group.dump());
      Require(text.find("conflicting register interfaces", direct) < call &&
              text.find("on normal return ->") == string::npos, text);
    }
  }
  Check(dispatch, unknown_target, output);
  for (const auto* name : {"dispatch", "table_only", "conflicting", "missing"}) {
    const auto& row = rows.at(name);
    Check(row, unknown_target, output);
    const auto& projection = row.at("callback_projection");
    Require(projection.at("observed_targets") == 2 && projection.at("argument") == 2 &&
            projection.at("diagnostic_only") == true, row.dump());
    const bool missing = string(name) == "missing";
    Require(projection.contains("common_address_uses") == !missing, projection.dump());
    Require(projection.at("projected_targets") == (missing ? 1 : 2), row.dump());
    if (missing || string(name) == "conflicting") {
      Require(projection.at("status") == (missing ? "incomplete" : "conflict") &&
              !projection.contains("register_projection"), row.dump());
      continue;
    }
    const auto& shape = projection.at("register_projection");
    Require(projection.at("status") == "consistent" && shape.at("result_register") == 0 &&
            shape.at("result_bits") == 32 && shape.at("inputs").size() == 1 &&
            shape.at("inputs")[0].at("register") == 0 && shape.at("inputs")[0].at("bits") == 64 &&
            shape.at("inputs")[0].at("guest_address") == true, row.dump());
  }
  const auto& sites = dispatch.at("callback_candidates");
  const auto manifest = Json::parse(cli_fixture::Read(fs::path(output) / "manifest.json"));
  const auto& tables = manifest.at("callback_tables");
  const auto& groups = manifest.at("dispatch_tables");
  const auto load = [&](const char* name) -> const Json& {
    return rows.at(name).at("entry_region").at("transfers").at(0).at("target_load");
  };
  const auto& jump = load("jump_table");
  const auto group = jump.at("dispatch_table").get<std::size_t>();
  Require(load("other_use").at("dispatch_table") == group &&
          jump.at("index").at("upper_inclusive") == 1 &&
          !load("other_use").at("index").contains("upper_inclusive") &&
          groups.at(group).at("initial_callback_table_va") == tables[0].at("base_va") &&
          groups.at(group).at("exhaustive") == false &&
          !groups.at(load("invalid_use").at("dispatch_table").get<std::size_t>())
               .contains("initial_callback_table_va"), groups.dump());
  for (const auto* name : {"call_table", "slot_zero", "jump_table", "split_jump", "other_use"}) {
    const auto& receiver = rows.at(name);
    Require(receiver.contains("guarded_dispatch") && receiver.contains("refused") &&
            !receiver.contains("source") && !receiver.contains("callback_projection"), receiver.dump());
    const auto& guard = receiver.at("guarded_dispatch");
    const auto& arms = guard.at("targets");
    const bool is_tail = string(name) == "jump_table" || string(name) == "split_jump" || string(name) == "other_use";
    Require(guard.value("tail", false) == is_tail && guard.at("dispatch_table") == group && guard.at("exhaustive") == false &&
            guard.at("unknown_target") == "incomplete_before" &&
            arms.size() == (string(name) == "slot_zero" ? 1 : 2) &&
            arms[0].at("address") == rows.at("first_target").at("va") &&
            (arms.size() == 1 || arms[1].at("address") == rows.at("second_target").at("va")),
            guard.dump());
    const auto code = cli_fixture::Read(fs::path(output) / guard.at("path").get<string>());
    Require(code.find("switch (s.x9)") != string::npos &&
            code.find("default: return s.incomplete_before(" + std::to_string(guard.at("offset").get<unsigned>()) +
                      ")") != string::npos, code);
  }
  for (const auto* name : {"bad_frame", "bad_table", "dirty_jump", "invalid_use"})
    Require(!rows.at(name).contains("guarded_dispatch"), rows.at(name).dump());
  ReplayTable(tools, big, output, rows, tables.at(0));
  const auto& uses = dispatch.at("callback_table_uses");
  const auto& first = rows.at("first_target").at("id");
  const auto& second = rows.at("second_target").at("id");
  const auto& guarded = dispatch.at("guarded_dispatch");
  for (const auto* name : {"write_dispatch", "forward_dispatch", "read_or_write",
                           "computed_dispatch", "indexed_dispatch"}) {
    const auto& row = rows.at(name);
    Require(row.contains("guarded_dispatch"), row.dump());
    const auto& guard = row.at("guarded_dispatch");
    const auto& facts = guard.at("matched_target_guarantees");
    const bool only_writer = std::string_view(name) != "read_or_write";
    for (const auto& arm : guard.at("targets")) {
      const auto& local = arm.at("on_match");
      const bool reader = arm.at("address") == rows.at("first_target").at("va");
      Require(std::count(local.begin(), local.end(), "no_memory_read") == int(!reader) &&
              std::count(local.begin(), local.end(), "no_memory_write") == int(reader) &&
              std::count(local.begin(), local.end(), "no_fault") == 0 &&
              (!only_writer || local == facts), arm.dump());
    }
    Require(guard.at("targets").size() == (only_writer ? 1 : 2) &&
            !guard.at("exhaustive").get<bool>() && guard.at("unknown_target") == "incomplete_before" &&
            guard.at("check_sp") == true && guard.at("invalid_return") == "incomplete_return" &&
            guard.at("checked_registers") == Json::array({29, 30}) &&
            std::count(facts.begin(), facts.end(), "no_memory_read") == int(only_writer) &&
            std::count(facts.begin(), facts.end(), "no_throw") == 1 &&
            std::count(facts.begin(), facts.end(), "no_memory_write") == 0 &&
            std::count(facts.begin(), facts.end(), "no_fault") == 0 &&
            std::count(facts.begin(), facts.end(), "preserves_caller_frame") == 0, guard.dump());
  }
  const auto& guarantees = guarded.at("matched_target_guarantees");
  Require(guarded.at("exhaustive") == false && guarded.at("unknown_target") == "incomplete_before" &&
          std::count(guarantees.begin(), guarantees.end(), "return_convention") == 1 &&
          std::count(guarantees.begin(), guarantees.end(), "preserves_caller_frame") == 1 &&
          std::count(guarantees.begin(), guarantees.end(), "no_memory_read") == 0 &&
          std::count(guarantees.begin(), guarantees.end(), "no_fault") == 0, guarded.dump());
  const auto body = cli_fixture::Read(fs::path(output) / guarded.at("path").get<string>());
  Require(guarded.at("target_register") == 9 && guarded.at("offset") == 8 &&
          guarded.at("targets").size() == 2 &&
          guarded.at("targets")[0].at("address") == rows.at("first_target").at("va") &&
          guarded.at("targets")[1].at("address") == rows.at("second_target").at("va") &&
          body.find("switch (s.x9)") != string::npos &&
          body.find("default: return s.incomplete_before(8)") != string::npos, body);
  // Same complete projection, but BLR overwrites the only copy of the return address.
  Require(!rows.at("table_only").contains("guarded_dispatch"), rows.at("table_only").dump());
  // The rejected entry lies between a reader and a writer in address
  // order. Neither the rejected address nor a repeated observation may
  // give the surviving guards a stronger common contract.
  const auto& filtered = rows.at("filtered").at("guarded_dispatch");
  const auto& mixed = rows.at("read_or_write").at("guarded_dispatch");
  Require(filtered.at("targets") == mixed.at("targets") &&
          filtered.at("matched_target_guarantees") == mixed.at("matched_target_guarantees") &&
          filtered.at("unknown_target") == "incomplete_before" && filtered.at("exhaustive") == false &&
          rows.at("filtered").at("callback_candidates").size() == 4, filtered.dump());
  const auto& broken = rows.at("mixed_calls");
  Require(broken.contains("callback_projection") && !broken.contains("guarded_dispatch") &&
          !rows.at("broken_direct").contains("checked_return"), broken.dump());
  Require(tables.size() == 1 && tables[0].at("stride") == 8 &&
              tables[0].at("initial_targets") == Json::array({first, second, first, first}) &&
              uses.size() == 2, output + ": " + tables.dump() + uses.dump());
  for (unsigned i = 0; i < uses.size(); ++i) {
    const auto& use = uses[i];
    Require(use.at("table_va") == tables[0].at("base_va") &&
                use.at("caller") == rows.at(i ? "extended" : "dynamic").at("id") &&
                use.at("basis") == "indexed_file_table" && !use.contains("candidate") &&
                use.at("argument") == 2 && use.at("byte_offset") == 12, use.dump());
  }
  Require(sites.size() == 4, output + ": " + sites.dump());
  for (unsigned i = 0; i < sites.size(); ++i) {
    const auto& site = sites[i];
    Require(site.at("caller") == rows.at(i == 3 ? "fixed_index" : i == 2 ? "via_data" : "via_address").at("id") &&
                site.at("byte_offset") == std::array{4, 12, 8, 16}[i] &&
                site.at("argument") == 2 && site.at("requires_abi_normal_returns") == true &&
                site.at("candidate") == rows.at(i ? "second_target" : "first_target").at("id") &&
                site.at("basis") == (i >= 2 ? "file_initial_value" : "register_value") &&
                site.contains("slot_va") == (i >= 2), output + ": " + site.dump());
  }
}

void BranchSelections(const Tools& tools, bool big) {
  constexpr std::array names{"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
                             "hi", "ls", "ge", "lt", "gt", "le"};
  // Entry flags are unrestricted. Enumerate actual tuples independently
  // of the analysis, including combinations that CMP cannot produce.
  const auto matches = [](unsigned condition, unsigned flags) {
    const bool n = flags & 8, z = flags & 4, c = flags & 2, v = flags & 1;
    const bool predicates[]{z, c, n, v, c && !z, n == v, n == v && !z};
    return predicates[condition / 2] != bool(condition % 2);
  };
  string program;
  std::map<string, bool> expected;
  for (unsigned branch = 0; branch < names.size(); ++branch) {
    for (unsigned select = 0; select < names.size(); ++select) {
      for (bool taken : {false, true}) {
        bool yes = false, no = false;
        for (unsigned flags = 0; flags < 16; ++flags) {
          if (matches(branch, flags) != taken) continue;
          (matches(select, flags) ? yes : no) = true;
        }
        const string name = string(taken ? "taken_" : "next_") + names[branch] + "_" + names[select];
        expected.emplace(name, yes != no);
        string body = string("adr x8,2f\nb.") + names[branch] + " 1f\n";
        if (taken) body += "ret\n1:\n";
        body += string("csel x9,") + (yes ? "x8,x2," : "x2,x8,") + names[select] +
                "\nbr x9\n2: add x0,x0,#1\n";
        if (!taken) body += "1: ";
        program += Function(name, body + "ret");
      }
    }
  }
  const string input = big ? "conditions-be" : "conditions-le";
  floating_guest::Assemble(input, program, big);
  const auto rows = Entries(tools, input + ".o", input + "-out");
  Require(rows.size() == expected.size(), input);
  for (const auto& [name, resolved] : expected)
    Check(rows.at(name), resolved ? nullptr : unknown_target, name);
}

void RegisterJumps(const Tools& tools, bool big) {
  // The later edge splits a block after its fallthrough target was already proved.
  const auto split = [](const string& first, const string& other) {
    return "cbz x0,1f\nadr x8," + first + "\n2: nop\nbr x8\n1: adr x8," + other + "\nadr x9,2b\nbr x9";
  };
  struct Case {
    string name, body;
    const char* refusal = nullptr;
  };
  const std::vector<Case> cases{
      {"two_cuts", "cbz x0,1f\nadr x8,leaf\n2: nop\n3: nop\nbr x8\n"
                   "1: adr x8,leaf\nadr x9,4f\nbr x9\n4: cbz x1,3b\nb 2b"},
      {"two_cuts_conflict", "cbz x0,1f\nadr x8,leaf\n2: nop\n3: nop\nbr x8\n"
                            "1: adr x8,second\nadr x9,4f\nbr x9\n4: cbz x1,2b\nb 3b", unknown_target},
      {"split_conflict", split("leaf", "second"), unknown_target},
      {"split_same", split("leaf", "leaf")},
      {"select_same", "adr x8,.Lentry\nadr x9,.Lentry\ncsel x8,x8,x9,eq\nbr x8"},
      {"select_increment", "adr x8,.Lentry\nadr x9,.Lentry-1\ncsinc x9,x8,x9,ne\nbr x9"},
      {"select_word", "adr x8,.Lentry\nadr x9,.Lentry\ncsel w10,w8,w9,hi\nbr x10"},
      {"select_negate", "adr x8,leaf\nneg x9,x8\ncsneg x10,x8,x9,mi\nbr x10"},
      {"select_invert", "adr x8,leaf\nmvn x9,x8\ncsinv x10,x8,x9,vs\nbr x10"},
      {"select_unknown", "adr x8,leaf\ncsel x8,x8,x0,eq\nbr x8", unknown_target},
      {"select_offset", "adr x8,leaf\nadr x9,leaf\ncsinc x8,x8,x9,eq\nbr x8", unknown_target},
      {"select_equal", "adr x8,.Lentry\ncmp x0,x0\ncsel x8,x8,x1,eq\nbr x8"},
      {"edge_taken", "adr x8,.Lentry\ncmp x0,x1\nb.hi 1f\nret\n1: csel x8,x8,x1,cs\nbr x8"},
      {"edge_next", "adr x8,.Lentry-1\ncmp x0,x1\nb.lt 1f\ncsinc x8,x1,x8,lt\nbr x8\n1: ret"},
      {"edge_chain", "adr x8,.Lentry\ncmp x0,x1\nb.eq 1f\nb.cc 1f\ncsel x8,x8,x1,hi\nbr x8\n1: ret"},
      {"edge_pair", "adr x8,.Lentry\ncmp x0,x1\nb.ne 1f\ncsel x8,x8,x1,eq\nbr x8\n"
                    "1: csel x8,x1,x8,eq\nbr x8"},
      {"edge_same", "adr x8,leaf\ncmp x0,x1\nb.eq 1f\n1: csel x8,x8,x1,eq\nbr x8", unknown_target},
      {"edge_partial", "adr x8,leaf\ncmp x0,x1\nb.ls 1f\nret\n1: csel x8,x8,x1,eq\nbr x8", unknown_target},
      {"edge_reset", "adr x8,leaf\ncmp x0,x1\nb.eq 1f\ncmp x2,x3\ncsel x8,x8,x1,ne\nbr x8\n1: ret", unknown_target},
      {"edge_loop", "adr x8,1f\ncmp x0,x1\nb.ne 3f\n2: csel x10,x8,x9,eq\nbr x10\n"
                    "1: cmp x0,x2\nb.ne 2b\n3: ret", unknown_target},
      {"select_false", "adr x8,.Lentry-1\ntst x0,x1\ncsinc x8,x2,x8,vs\nbr x8"},
      {"select_mask", "adr x8,.Lentry\ntst w0,#255\ncsel x8,x8,x1,pl\nbr x8"},
      {"select_alias", "adr x8,.Lentry\nmov x9,#1\nsubs x9,x9,#1\ncsel x8,x8,x0,eq\nbr x8"},
      {"select_truncate", "adr x8,.Lentry\nmov x9,#0x100000000\ncmp w9,#0\ncsel x8,x8,x0,eq\nbr x8"},
      {"select_fallback", "adr x8,.Lentry\ncmp x0,x0\nccmp x1,x2,#0,ne\ncsel x8,x8,x1,ne\nbr x8"},
      {"select_carry", "adr x8,.Lentry\ncmp x0,x0\nsbcs xzr,x1,x1\ncsel x8,x8,x0,eq\nbr x8"},
      {"carry_adjust", "adr x8,.Lentry-1\ncmp x0,x0\nadcs x8,x8,xzr\nbr x8"},
      {"carry_borrow", "adr x8,.Lentry+1\ntst x0,x0\nsbc x8,x8,xzr\nbr x8"},
      {"carry_unknown", "adr x8,.Lentry\ncmp x0,x1\nadc x8,x8,xzr\nbr x8", unknown_target},
      {"carry_revoked", "adr x8,.Lentry\ncmp x0,x0\ncbz x1,1f\ntst x2,x2\n1: sbc x8,x8,xzr\nbr x8",
       unknown_target},
      {"select_phi", "adr x8,.Lentry\ncbz x0,1f\ncmp x1,x1\nb 2f\n1: tst x1,#7\n2: csel x8,x8,x1,ge\nbr x8"},
      {"select_lost", "adr x8,leaf\ncmp x0,x0\ncmp x1,x2\ncsel x8,x8,x0,eq\nbr x8", unknown_target},
      {"select_msr", "adr x8,leaf\ncmp x0,x0\nmsr nzcv,x1\ncsel x8,x8,x0,eq\nbr x8", unknown_target},
      {"select_fp", "adr x8,leaf\ncmp x0,x0\nfcmp d0,d1\ncsel x8,x8,x0,eq\nbr x8", unknown_target},
      {"select_call", "cmp x0,x0\nbl leaf\nadr x8,leaf\ncsel x8,x8,x0,eq\nbr x8", unknown_target},
      {"select_join_lost", "adr x8,leaf\ncbz x0,1f\ncmp x1,x1\nb 2f\n1: cmp x1,x2\n"
                           "2: csel x8,x8,x1,eq\nbr x8", unknown_target},
      {"select_flags_backedge", "adr x8,1f\ncmp x0,x0\n2: csel x10,x8,x9,eq\nbr x10\n"
                                "1: cmp x0,x1\ncbnz x1,2b\nret", unknown_target},
      {"select_backedge", "adr x8,1f\nadr x9,1f\n2: csel x10,x8,x9,eq\nbr x10\n"
                          "1: adr x9,leaf\ncbnz x1,2b\nret", unknown_target},
      // PRFM encodes the hint in Rt, leaving X8 intact.
      {"hint_target", "adr x8,leaf\nprfm plil1keep,[sp,x1]\nbr x8"},
      {"hint_unknown", "prfm plil1keep,[sp,x1]\nbr x8", unknown_target},
      {"split_invalid", split("4f", "3f") + "\n3: .inst 0xffffffff\n4: ret", unknown_target},
      {"no_exit", "adr x8,.\nbr x8", "no_proven_return"},
      {"unaligned", "adr x8,.+1\nbr x8", "misaligned_target"},
      {"unknown", "br x0", unknown_target},
      {"dirty_tail", "sub sp,sp,#16\nadr x8,leaf\nbr x8", "unbalanced_stack"},
      {"inside_leaf", "adr x8,leaf+4\nbr x8", "external_target"},
      {"revealed_bad", "adr x8,1f\nbr x8\nret\n1: .inst 0xffffffff", "unknown_encoding"},
      {"lost_loop", "adr x8,1f\n2: br x8\n1: mov x8,x0\ncbnz x1,2b\nret", unknown_target},
  };
  string program = Function("leaf", ".protected leaf\n.Lentry: nop\nret") + Function("second", "ret");
  program += Function("zero_alias", "adr x8,.Lentry\ncsel x9,x8,xzr,eq\nbr x9");
  for (const auto& test : cases) program += Function(test.name, test.body);
  Link("jumps", program, big);
  const string output = big ? "jumps-out-be" : "jumps-out-le";
  const auto rows = Entries(tools, "jumps", output);
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-Bsymbolic",
                           "jumps.o", "-o", "jumps.so"});
  for (const string suffix : {".o", ".so"}) {
    const auto movable = Entries(tools, "jumps" + suffix, output + suffix);
    for (const auto name : {"select_same", "select_increment", "select_equal", "select_false", "select_mask",
                            "select_alias", "select_truncate", "select_fallback", "select_carry", "select_phi",
                            "edge_taken", "edge_next", "edge_chain", "edge_pair", "carry_adjust", "carry_borrow"})
      Check(movable.at(name), nullptr, output + suffix);
    for (const auto name : {"select_word", "zero_alias"})
      Check(movable.at(name), unknown_target, output + suffix);
  }
  for (const auto& test : cases) Check(rows.at(test.name), test.refusal, output);
  const auto hint = Source(output, rows.at("hint_target"));
  for (const auto name : {"select_same", "select_increment", "select_word", "select_negate", "select_invert",
                          "select_equal", "select_false", "select_mask", "select_alias", "select_truncate",
                          "select_fallback", "select_carry", "select_phi", "edge_taken", "edge_next",
                          "edge_chain", "edge_pair"}) {
    const auto body = Source(output, rows.at(name));
    Require(body.find("return function_0(s);") != string::npos, output + ": " + body);
  }
  const auto tail = hint.find("return function_0(s);");
  Require(tail != string::npos && hint.find("s.prefetch(s.sp + s.x1, 8);") < tail, output + ": " + hint);
  const auto source = Source(output, rows.at("split_same"));
  Require(source.find("return function_0(s);") != string::npos, output + ": " + source);
  std::cout << "Register jumps: split joins, loop invalidation, tail and target checks " << cases.size() << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: native_call_targets_test abcd compiler memory_state");
  const Tools tools{fs::absolute(argv[1]).string(), argv[2], fs::absolute(argv[3]).string(), {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) {
    SealedReads(tools, big);
    VectorBases(tools, big);
    LocalText(tools, big);
    ImageBases(tools, big);
    RepeatedFieldScale(tools, big);
    ShiftedArrays(tools, big);
    ReadingControl(tools, big);
    CallbackArguments(tools, big);
    RegisterJumps(tools, big);
    BranchSelections(tools, big);
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../quality/contract.h"
#include "call_correspondence.h"
#include "cli_fixture.h"
#include "context_trials.h"
#include "open_trace.h"
#include "readability.h"
#include "route_reference.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using quality::Json;
using std::string;
using Word = std::uint32_t;

// Independent flat model: no guest buckets, pointers or callback table.
string Reference() {
  string expected;
  auto append = [&](Word word) {
    for (unsigned shift = 0; shift < 32; shift += 8)
      expected.push_back(static_cast<char>(word >> shift));
  };
  for (Word batch = 0; batch < 16; ++batch) {
    struct Account { Word net = 0, events = 0; };
    std::map<Word, Account> accounts;
    Word dropped = 0, state = batch * 773;
    for (Word i = 0; i < batch * 503; ++i) {
      state = 1664525u * state + 1013904223u;
      const Word id = (state >> 16) % 1021, amount = (state & 65535) + 1;
      if (!accounts.contains(id) && accounts.size() == (batch % 2 ? 73 : 1021)) {
        ++dropped;
        continue;
      }
      auto& account = accounts[id];
      ++account.events;
      account.net += state % 3 == 0 ? amount : state % 3 == 1 ? -amount : amount / 4 - amount;
    }
    Word net = 0, fingerprint = 0;
    for (auto [id, account] : accounts) {
      net += account.net;
      fingerprint += (id * 65537 + account.net) ^ (account.events * 8191);
    }
    append(1);
    append(static_cast<Word>(accounts.size()));
    append(dropped);
    append(net);
    append(fingerprint);
  }
  return expected;
}

struct Tools {
  string cli, compiler;
  fs::path include, native;
};

struct Application {
  string name;
  std::vector<string> units;
  std::set<string> functions;
  std::set<string> actions, readers, scalars;
  string reference;
};

Application Catalog(const string& name) {
  if (name == "routes")
    return {name, {"network", "frontier", "policy", "paths", "planner"},
            {"network_open", "network_close", "connect_road", "build_region", "populate",
             "frontier_open", "frontier_close", "frontier_reset", "precedes", "swap_positions",
             "rise", "sink", "improve", "take_nearest", "travel_time", "economical",
             "avoid_tolls", "next_seed", "distance_hash", "safe_sum", "preferred",
             "record_distance", "merge_summary", "relax", "shortest_paths", "summarize",
             "plan_routes", "simulate", "run"},
            {"record_distance", "merge_summary"}, {"travel_time", "economical", "avoid_tolls"},
            {"next_seed", "distance_hash", "safe_sum", "preferred"}, routes::Reference()};
  Require(name == "ledger", "unknown application");
  return {name, {"analysis", "store", "workload"},
          {"advance", "process", "run", "open_ledger", "close_ledger", "bucket_for", "lookup",
           "post", "scan", "credit", "debit", "rebate", "net", "fingerprint"},
          {"credit", "debit", "rebate"}, {"net", "fingerprint"}, {"advance", "bucket_for"},
          Reference()};
}

void Build(const Tools& tools, const Application& app, const string& language, const string& level) {
  const auto dir = tools.native / "applications";
  std::vector<string> link{"aarch64-linux-gnu-ld", "-r", "-o", "application.o"};
  for (const auto& unit : app.units) {
    RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                "-ffreestanding", "-fno-builtin", "-fno-exceptions", "-g0", level,
                "-x", language == "c17" ? "c" : "c++", "-std=" + language,
                "-c", (dir / (unit + ".inc")).string(), "-o", unit + ".o"});
    link.push_back(unit + ".o");
  }
  link.push_back("runtime.o");
  RunChecked(link);
  RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "application_start",
              "-o", app.name, "application.o"});
  Require(RunChecked({"qemu-aarch64", app.name}) == app.reference, "original " + app.name + " output");
}

unsigned Count(std::string_view text, std::string_view token) {
  unsigned count = 0;
  for (auto pos = text.find(token); pos != text.npos; pos = text.find(token, pos + token.size()))
    ++count;
  return count;
}

// Execute the complete recovered business entry against the same linked
// data and callback addresses as the original. Only the OS boundary is supplied.
void ReplayApplication(const Tools& tools, const Application& app, const fs::path& directory,
                       const Json& manifest, std::size_t image_size, Json& functions) {
  auto& run = functions.at("run");
  const auto entry = run.at("checked_return").at("entry").get<string>();
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("whole.cc");
  out << "#define ABCD_TEST_MEMORY_BYTES " << open_trace::text + image_size
      << "\n#define RegisterState GuestMemory\n"
      << quality::HostRuntime(tools.native / "memory_state.inc")
      << R"cpp(
#undef RegisterState
#include <map>
struct RegisterState : GuestMemory {
  std::map<u64, u64> active;
  u64 next = 0x10000;
  unsigned requests = 0;
  void supervisor_call(u32 imm) {
    if (imm) throw 1;
    if (x8 == 222) {
      if (x0 || !x1 || x2 != 3 || x3 != 34 || x4 != ~u64{} || x5 ||
          x1 > 0x280000 - next) throw 2;
      x0 = next;
      active.emplace(x0, x1);
      next += (x1 + 4095) & ~4095ull;
      ++requests;
    } else {
      if (x8 != 215 || active.at(x0) != x1) throw 3;
      active.erase(x0);
      x0 = 0;
    }
  }
};
)cpp";
  for (const auto& row : manifest.at("entries")) {
    if (row.contains("source"))
      out << cli_fixture::Read(directory / row.at("source").get<string>()) << '\n';
    if (row.contains("checked_return"))
      out << cli_fixture::Read(directory / row.at("checked_return").at("path").get<string>()) << '\n';
  }
  out << "constexpr auto execute_application = &" << entry << ";\n"
      << "constexpr auto image_base = " << open_trace::text << ";\n"
      << "constexpr auto requests = " << (app.name == "ledger" ? 16 : 48) << "u;\n"
      << R"cpp(
int main() {
  static RegisterState s;
  auto* file = std::fopen("linked.bin", "rb");
  const auto bytes = s.memory.size() - image_base;
  if (!file || std::fread(s.memory.data() + image_base, 1, bytes, file) != bytes) return 1;
  std::fclose(file);
  s.x0 = s.sp = 0x300000;
  if (!execute_application(s) || s.sp != 0x300000 || s.x30 != 30) return 2;
  if (!s.active.empty() || s.requests != requests) return 3;
  return std::fwrite(s.memory.data() + s.sp, 1, 320, stdout) == 320 ? 0 : 4;
}
)cpp";
  out.close();
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include.string(),
              "-c", "whole.cc", "-o", "whole.o"});
  RunChecked({tools.compiler, "whole.o", "-o", "whole"});
  Require(RunChecked({"./whole"}) == app.reference, "checked application " + app.name);
  run["checked_batches_matched"] = 16;
}

// Replay the emitted state adapter and both guards, without substituting
// the source implementation for either recovered guest function.
void ReplayMapping(const Tools& tools, const fs::path& directory, const Json& runtime,
                   Json& functions, bool ledger) {
  const auto& service = runtime.at("allocate_pages");
  const auto& release = runtime.at("release_pages");
  const auto& boundary = release.at("checked_return");
  auto& close = functions.at(ledger ? "close_ledger" : "frontier_close");
  const auto& finish = close.at("checked_return");
  Require(release.at("recovery_level") == "partial" && boundary.at("incomplete_before") == 24 &&
          finish.at("checked_dependencies") == Json::array({boundary.at("entry")}), release.dump());
  const auto& guard = service.at("checked_return");
  auto& caller = functions.at(ledger ? "open_ledger" : "frontier_open");
  const auto& checked = caller.at("checked_return");
  Require(service.at("recovery_level") == "strict" && guard.contains("state_body") &&
          cli_fixture::Read(directory / guard.at("state_body").get<string>()) == service.at("recovered_source").get_ref<const string&>() &&
          caller.at("refused") == "unproven_callee" && caller.at("recovery_level") == "interface" &&
          checked.at("checked_dependencies") == Json::array({guard.at("entry")}), caller.dump());
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("mapping.cc");
  out << "#define ABCD_TEST_MEMORY_BYTES 8192\n#define RegisterState GuestMemory\n"
      << quality::HostRuntime(tools.native / "memory_state.inc")
      << "\n#undef RegisterState\nconstexpr bool ledger = " << (ledger ? "true" : "false") << ";\n"
      << R"cpp(
struct RegisterState : GuestMemory {
  unsigned requests = 0, mode = 0;
  void supervisor_call(u32 imm) {
    if (mode >= 3) {
      // Network requests two objects, releasing the first on allocation failure.
      if (imm) throw 3;
      if (x8 == 222) {
        if (++requests > 2 || x0 || x1 != (requests == 1 ? 68 : 1632)) throw 4;
        x0 = requests == 1 ? 2048 : mode == 4 || mode == 5 ? ~u64{} : 4096;
      } else {
        if (x8 != 215 || ++requests > 4) throw 5;
        const bool roads = requests == 3 && mode != 4 && mode != 5;
        if (x0 != (roads ? 4096 : 2048) || x1 != (roads ? 1632 : 68)) throw 6;
        x0 = mode == 5 || (mode == 6 && roads) || (mode == 7 && !roads) ? ~u64{} : 0;
      }
      return;
    }
    if (x8 == 215) {
      if (imm || x0 != 2048 || x1 != (ledger ? 24 : 12) * 5 || ++requests != 1) throw 2;
      x0 = mode == 1 ? ~u64{} : 0;
      if (mode == 2) ++vectors[9][0];
      return;
    }
    if (imm || x8 != 222 || x0 || x1 != (ledger ? 24 : 12) * 5 ||
        x2 != 3 || x3 != 34 || x4 != ~u64{} || x5 || ++requests != 1) throw 1;
    x0 = mode == 1 ? ~u64{} : 2048;
    if (mode == 2) ++x19;
  }
};
)cpp"
      << service.at("recovered_source").get_ref<const string&>() << '\n'
      << cli_fixture::Read(directory / guard.at("path").get<string>()) << '\n'
      << cli_fixture::Read(directory / checked.at("path").get<string>()) << '\n'
      << "constexpr auto initialize = &" << checked.at("entry").get<string>() << ";\n"
      << cli_fixture::Read(directory / boundary.at("path").get<string>()) << '\n'
      << cli_fixture::Read(directory / finish.at("path").get<string>()) << '\n'
      << "constexpr auto finish = &" << finish.at("entry").get<string>() << ";\n"
      << R"cpp(
int replay_network();
int main() {
  for (unsigned mode = 0; mode < 3; ++mode) {
    RegisterState s;
    s.mode = mode;
    s.sp = 8192;
    s.x0 = 512;
    s.x1 = 5;
    s.memory.fill(0xa5);
    const bool accepted = initialize(s);
    if (s.requests != 1 || accepted != (mode != 2)) return 1;
    if (mode != 2 && (s.sp != 8192 || s.x30 != 30 || s.x0 != (mode == 0))) return 2;
    if (mode == 2 && (s.x0 != 2048 || s.sp == 8192)) return 3;
    auto expected = [](unsigned i) -> u64 {
      if (ledger) return i < 31 ? 0 : i == 31 ? 2048 : (5ull << 32);
      return i < 3 ? 2048 + i * 20 : (5ull << 32) | 0xa5a5a5a5u;
    };
    for (unsigned i = 0; i < (ledger ? 33u : 4u); ++i)
      if (s.load_le<64>(512 + i * 8, false, true) !=
          (mode ? 0xa5a5a5a5a5a5a5a5ull : expected(i))) return 4;
  }
  for (unsigned mode = 0; mode < 3; ++mode) {
    RegisterState s;
    s.sp = 8192;
    s.x0 = 512;
    s.x1 = 5;
    s.x30 = 30;
    if (!initialize(s)) return 5;
    s.x0 = 512;
    s.requests = 0;
    s.mode = mode;
    if (finish(s) != (mode == 0) || s.requests != 1) return 6;
    if (!mode && (s.sp != 8192 || s.x30 != 30)) return 7;
    if (mode == 1 && (s.x8 != 93 || s.x0 != 2)) return 8;
    if (mode == 2 && s.x0) return 9;
    if (s.load_le<64>(512 + (ledger ? 248 : 0), false, true) !=
        (ledger && !mode ? 0 : 2048)) return 10;
  }
  return replay_network();
}
)cpp";
  if (!ledger) {
    for (auto name : {"network_open", "network_close"}) {
      const auto& adapter = functions.at(name).at("checked_return");
      out << cli_fixture::Read(directory / adapter.at("path").get<string>())
          << "\nconstexpr auto " << name << " = &" << adapter.at("entry").get<string>() << ";\n";
    }
    out << R"cpp(
int replay_network() {
  for (unsigned mode = 3; mode <= 7; ++mode) {
    RegisterState s;
    s.x0 = 512;
    s.x1 = 17;
    s.sp = 8192;
    s.x30 = 30;
    s.mode = mode;
    if (network_open(s) != (mode != 5)) return 11;
    if (mode == 4 || mode == 5) {
      if (s.requests != 3 || (mode == 4 ? s.x0 != 0 : s.x8 != 93 || s.x0 != 2)) return 12;
      continue;
    }
    if (s.x0 != 1 || s.requests != 2 || s.sp != 8192 || s.x30 != 30) return 13;
    for (unsigned i = 0; i < 17; ++i)
      if (s.load_le<32>(2048 + i * 4, false, true) != ~0u) return 14;
    s.x0 = 512;
    if (network_close(s) != (mode == 3) || s.requests != (mode == 6 ? 3 : 4)) return 15;
    if (mode == 3 ? s.sp != 8192 || s.x30 != 30 : s.x8 != 93 || s.x0 != 2) return 16;
  }
  return 0;
}
)cpp";
  } else out << "int replay_network() { return 0; }\n";
  out.close();
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include.string(),
              "-c", "mapping.cc", "-o", "mapping.o"});
  RunChecked({tools.compiler, "mapping.o", "-o", "mapping"});
  RunChecked({"./mapping"});
  caller["checked_mapping_trials_matched"] = 3;
  close["checked_release_trials_matched"] = 3;
}

// Run both completion protocols on identical state, including the unknown
// target and corrupted-save cases. The ordinary fragment is still checked
// against the independent application model by the surrounding fixture.
string DispatchReplay(const fs::path& directory, const Json& row, string name,
                      string type = "DispatchState") {
  const auto& guard = row.at("checked_return");
  Require(guard.at("requires_target_match") && row.at("recovery_level") == "interface" &&
          !row.at("semantic_verification").at("strict").get<bool>(), row.dump());
  auto text = cli_fixture::Read(directory / guard.at("path").get<string>());
  text += "\nvoid " + name + "(" + type + "& s) {\n  RegisterState copy = s;\n";
  text += "  const auto fragment = [](" + type + "& s) {\n";
  text += cli_fixture::Read(directory / row.at("guarded_dispatch").at("path").get<string>());
  text += "\n  };\n  fragment(s);\n  if (" + guard.at("entry").get<string>() +
          "(copy) != (s.stop == ~0u && !s.invalid) ||\n";
  for (unsigned i = 0; i < 31; ++i) {
    const auto reg = "x" + std::to_string(i);
    text += "      s." + reg + " != copy." + reg + " ||\n";
  }
  return text +
      "      s.sp != copy.sp || s.n != copy.n || s.z != copy.z || s.c != copy.c || s.v != copy.v ||\n"
      "      s.memory != copy.memory || s.vectors != copy.vectors || s.accesses != copy.accesses)\n"
      "    throw \"dispatch completion mismatch: " + name + "\";\n}\n";
}

void ReplayLedger(const Tools& tools, const std::vector<quality::Translation>& code,
                  Json& functions, const fs::path& directory) {
  auto& scan = functions.at("scan");
  auto& post = functions.at("post");
  const auto lookup = std::ranges::find(code, "lookup", &quality::Translation::symbol);
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("lookup.cc");
  out << "#define ABCD_TEST_MEMORY_BYTES 32768\n"
      << quality::HostRuntime(tools.native / "memory_state.inc");
  for (const auto& item : code)
    out << "void function_" << item.index << "(RegisterState&);\n";
  for (const auto& item : code) out << item.text << '\n';
  const auto& dispatch = scan.at("guarded_dispatch");
  Require(scan.contains("refused") && dispatch.at("targets").size() == 2 &&
          dispatch.at("unknown_target") == "incomplete_before", scan.dump());
  out << "struct DispatchState : RegisterState { unsigned stop = ~0u;"
         " bool invalid = false; void incomplete_return() { invalid = true; }"
         " void incomplete_before(unsigned at) { stop = at; } };\n"
      << DispatchReplay(directory, scan, "recovered_scan")
      << "constexpr unsigned call_offset = " << dispatch.at("offset") << ";\n";
  for (const auto& target : dispatch.at("targets")) {
    const auto id = target.at("function").get<unsigned>();
    const auto found = std::ranges::find(code, id, &quality::Translation::index);
    Require(found != code.end() && (found->symbol == "net" || found->symbol == "fingerprint"),
            target.dump());
    out << "constexpr u64 " << found->symbol << "_address = " << target.at("address") << "ull;\n";
  }
  if (post.contains("guarded_dispatch")) {
    const auto& actions = post.at("guarded_dispatch");
    Require(actions.at("targets").size() == 3 && actions.at("invalid_return") == "incomplete_return",
            actions.dump());
    if (lookup == code.end()) {
      const auto& checked = functions.at("lookup").at("checked_return");
      Require(actions.at("checked_dependencies") == Json::array({checked.at("entry")}), actions.dump());
      out << cli_fixture::Read(directory / checked.at("path").get<string>()) << '\n';
    }
    out << "#define ABCD_TEST_POST\n" << DispatchReplay(directory, post, "recovered_post")
        << "constexpr unsigned post_offset = " << actions.at("offset") << ";\n"
        << "constexpr u64 post_va = " << post.at("va") << "ull;\n";
    for (const auto& action : actions.at("targets")) {
      const auto id = action.at("function").get<unsigned>();
      const auto found = std::ranges::find(code, id, &quality::Translation::index);
      Require(found != code.end(), action.dump());
      out << "constexpr u64 " << found->symbol << "_address = " << action.at("address") << "ull;\n";
    }
  }
  out << "constexpr u64 scan_site = " << scan.at("va") << "ull + call_offset;\n"
      << "template<class Environment> void open_scan(RegisterState& s, Environment& env) {\n"
      << cli_fixture::Read(directory / scan.at("open_adapter").at("path").get<string>()) << "\n}\n";
  if (lookup != code.end())
    out << "#define ABCD_TEST_LOOKUP\nconstexpr auto recovered_lookup = function_" << lookup->index << ";\n";
  out << cli_fixture::Read(tools.native / "applications/lookup_check.inc");
  out.close();
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include.string(),
              "-c", "lookup.cc", "-o", "lookup.o"});
  RunChecked({tools.compiler, "lookup.o", "-o", "lookup"});
  RunChecked({"./lookup"});
  if (lookup != code.end()) functions.at("lookup")["model_batches_matched"] = 16;
  scan["guarded_trials_matched"] = 6;
  scan["open_trials_matched"] = 5;
  if (post.contains("guarded_dispatch")) post["guarded_trials_matched"] = 5;
}

void ReplayForwardedCost(const Tools& tools, Json& functions, const fs::path& directory) {
  auto& receiver = functions.at("relax");
  const auto& dispatch = receiver.at("guarded_dispatch");
  const auto& child = functions.at("improve").at("checked_return");
  const auto& leaf = functions.at("rise").at("checked_return");
  Require(dispatch.at("checked_dependencies") == Json::array({child.at("entry")}) &&
          child.at("checked_dependencies") == Json::array({leaf.at("entry")}) &&
          dispatch.at("targets").size() == 3 && !dispatch.at("exhaustive").get<bool>() &&
          dispatch.at("unknown_target") == "incomplete_before", dispatch.dump());
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  auto& summary = functions.at("summarize");
  const auto& loop = summary.at("guarded_dispatch");
  const auto& visitor = functions.at("record_distance");
  const auto& checked = visitor.at("checked_return");
  const auto& arm = loop.at("targets").at(0);
  Require(loop.at("targets").size() == 1 && arm.at("address") == visitor.at("va") &&
          arm.at("checked_entry") == checked.at("entry") &&
          loop.at("checked_dependencies") == Json::array({checked.at("entry")}) &&
          loop.at("matched_target_guarantees").empty() && loop.at("check_sp") &&
          loop.at("invalid_return") == "incomplete_return" &&
          summary.at("frame_callback_candidate").at("requires_disjoint_field_stores") &&
          summary.at("callback_candidates").at(0).at("requires_disjoint_field_stores") &&
          !summary.contains("indirect_call_origin"), loop.dump());
  const auto& paths = functions.at("shortest_paths").at("checked_return");
  Require(paths.at("checked_dependencies") == Json::array({
              child.at("entry"), functions.at("take_nearest").at("checked_return").at("entry"),
              receiver.at("checked_return").at("entry")}), paths.dump());
  out.open("cost.cc");
  out << "#define ABCD_TEST_MEMORY_BYTES 32768\n"
      << quality::HostRuntime(tools.native / "memory_state.inc");
  for (auto name : {"precedes", "swap_positions", "travel_time", "economical", "avoid_tolls", "safe_sum"})
    out << functions.at(name).at("recovered_source").get<string>() << '\n';
  out << cli_fixture::Read(directory / leaf.at("path").get<string>()) << '\n'
      << cli_fixture::Read(directory / child.at("path").get<string>()) << '\n'
      << "constexpr u64 costs[] = {" << functions.at("travel_time").at("va") << ","
      << functions.at("economical").at("va") << "," << functions.at("avoid_tolls").at("va")
      << ",0};\nconstexpr unsigned site = " << dispatch.at("offset") << ";\n"
      << "struct CostState : RegisterState { unsigned stop = ~0u; bool invalid = false;"
         " void incomplete_before(unsigned at) { stop = at; }"
         " void incomplete_return() { invalid = true; } };\n"
      << DispatchReplay(directory, receiver, "run_cost", "CostState")
      << functions.at("frontier_reset").at("recovered_source").get<string>() << '\n';
  for (auto name : {"sink", "take_nearest", "shortest_paths"})
    out << cli_fixture::Read(directory / functions.at(name).at("checked_return").at("path").get<string>())
        << '\n';
  out << "constexpr auto run_paths = &" << paths.at("entry").get<string>() << ";\n"
      << functions.at("distance_hash").at("recovered_source").get<string>() << '\n'
      << functions.at("preferred").at("recovered_source").get<string>() << '\n'
      << cli_fixture::Read(directory / checked.at("path").get<string>()) << '\n'
      << "constexpr u64 visitor = " << visitor.at("va") << "ull;\n"
      << "constexpr unsigned visit_site = " << loop.at("offset") << ";\n"
      << DispatchReplay(directory, summary, "run_summary", "CostState")
      << cli_fixture::Read(tools.native / "applications/cost_check.inc");
  out.close();
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include.string(),
              "-c", "cost.cc", "-o", "cost.o"});
  RunChecked({tools.compiler, "cost.o", "-o", "cost"});
  RunChecked({"./cost"});
  functions.at("shortest_paths")["checked_dispatch_trials_matched"] = 3;
  receiver["guarded_trials_matched"] = 5;
  summary["guarded_trials_matched"] = 5;
}

void ReplayRoutes(const Tools& tools, Json& functions, const fs::path& directory) {
  auto& paths = functions.at("shortest_paths");
  Require(paths.contains("guarded_dispatch") && paths.contains("refused"), paths.dump());
  const auto& costs = paths.at("guarded_dispatch");
  Require(costs.at("targets").size() == 3 && costs.at("check_sp") &&
          costs.at("invalid_return") == "incomplete_return", costs.dump());
  auto& row = functions.at("summarize");
  const auto& visitor = functions.at("record_distance");
  Require(row.contains("guarded_dispatch") && row.contains("refused"), row.dump());
  const auto& dispatch = row.at("guarded_dispatch");
  Require(dispatch.at("invalid_return") == "incomplete_return" && dispatch.at("check_sp") &&
          dispatch.at("targets").size() == 1 &&
          dispatch.at("targets")[0].at("address") == visitor.at("va"), dispatch.dump());
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("summary.cc");
  out << "#define ABCD_TEST_MEMORY_BYTES 32768\n"
      << quality::HostRuntime(tools.native / "memory_state.inc")
      << visitor.at("recovered_source").get<string>() << '\n'
      << "constexpr u64 visitor = " << visitor.at("va") << "ull;\n"
      << "constexpr unsigned call_offset = " << dispatch.at("offset") << ";\n"
      << "struct DispatchState : RegisterState { unsigned stop = ~0u; bool invalid = false;"
         " void incomplete_before(unsigned at) { stop = at; }"
         " void incomplete_return() { invalid = true; } };\n"
      << DispatchReplay(directory, row, "recovered_summary")
      << "constexpr u64 summary_site = " << row.at("va") << "ull + call_offset;\n"
      << "template<class Environment> void open_summary(RegisterState& s, Environment& env) {\n"
      << cli_fixture::Read(directory / row.at("open_adapter").at("path").get<string>()) << "\n}\n";
  Json dependencies = Json::array();
  for (const auto* name : {"travel_time", "economical", "avoid_tolls", "frontier_reset",
                           "improve", "take_nearest", "safe_sum"}) {
    const auto& callee = functions.at(name);
    if (callee.contains("checked_return")) {
      const auto& checked = callee.at("checked_return");
      dependencies.push_back(checked.at("entry"));
      out << functions.at(string(name) == "improve" ? "rise" : "sink").at("recovered_source").get<string>()
          << '\n' << cli_fixture::Read(directory / checked.at("path").get<string>()) << '\n';
    } else {
      out << callee.at("recovered_source").get<string>() << '\n';
    }
    out << "constexpr u64 " << name << "_address = " << callee.at("va") << "ull;\n";
  }
  Require(costs.value("checked_dependencies", Json::array()) == dependencies, costs.dump());
  out << "constexpr unsigned path_trials = " << (dependencies.empty() ? 4 : 5) << ";\n";
  out << "constexpr unsigned cost_offset = " << costs.at("offset") << ";\n"
      << DispatchReplay(directory, paths, "recovered_paths")
      << cli_fixture::Read(tools.native / "applications/summary_check.inc");
  out.close();
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include.string(),
              "-c", "summary.cc", "-o", "summary.o"});
  RunChecked({tools.compiler, "summary.o", "-o", "summary"});
  RunChecked({"./summary"});
  row["guarded_trials_matched"] = 3;
  row["open_trials_matched"] = 6;
  paths["guarded_trials_matched"] = dependencies.empty() ? 4 : 5;
}

void Compare(const Tools& tools, const Application& app, Json& functions,
             const std::vector<quality::Translation>& code, const fs::path& directory) {
  using quality::ContextTrial;
  std::vector<ContextTrial> trials;
  for (const auto& item : code) {
    const auto& name = item.symbol;
    const bool pointer = app.actions.contains(name) || app.readers.contains(name);
    if (!pointer && !app.scalars.contains(name)) {
      application_trials::Append(trials, name);
      continue;
    }
    for (Word seed : {0u, 1u, 31u, 65535u, 0x80000000u, 0xffffffffu}) {
      ContextTrial trial{name, {seed, seed, 0}, pointer};
      if (app.name == "routes") trial.arguments = {seed, seed ^ 0xdeadbeefu, seed + 1};
      for (unsigned i = 0; i < trial.memory.size(); ++i)
        trial.memory[i] = static_cast<std::uint8_t>(seed + i * 73u);
      if (name == "avoid_tolls" && seed % 2 == 0)
        std::fill_n(trial.memory.begin() + 8, 4, 0);
      if (name == "merge_summary") {
        // Disjoint, left/output, right/output, equal inputs and full alias.
        for (auto [left, right] : {std::pair{16u, 32u}, {0u, 16u}, {16u, 0u}, {16u, 16u}, {0u, 0u}}) {
          trial.buffer_offsets = {left, right};
          trials.push_back(trial);
        }
      } else {
        trials.push_back(trial);
      }
    }
  }
  Require(!trials.empty(), "no differential targets");
  const auto guest = quality::Guest(trials, "application.o");
  const auto host = quality::Host(trials, code, tools.compiler, tools.include,
                                  tools.native / "memory_state.inc");
  std::size_t offset = 0;
  for (std::size_t i = 0; i < code.size(); ++i) {
    const auto& name = code[i].symbol;
    auto& row = functions.at(name);
    row["compiled"] = host[i].compiled;
    if (!host[i].error.empty()) row["error"] = host[i].error;
    unsigned matched = 0, total = 0;
    for (const auto& trial : trials) {
      if (trial.symbol != name) continue;
      // Void callbacks have no X0 return contract. Compare all buffer bytes.
      const auto skip = app.actions.contains(name) || application_trials::VoidQueueOperation(name) ? 8u : 0u;
      const auto bytes = ContextTrial::record_bytes - skip;
      if (host[i].ran && guest.compare(offset + skip, bytes, host[i].records,
                                       total * ContextTrial::record_bytes + skip, bytes) == 0)
        ++matched;
      offset += ContextTrial::record_bytes;
      ++total;
    }
    row["trials"] = total;
    row["matched"] = matched;
    Require(total && total == matched, name + ": " + row.dump());
  }
  Require(offset == guest.size(), "unaccounted guest records");
}

Json Assess(const Tools& tools, const Application& app, const string& language, const string& level) {
  Build(tools, app, language, level);
  const string dir = language + level;
  const auto report = Json::parse(RunChecked({tools.cli, "d", "--json", app.name, "-o", dir}));
  const auto manifest = Json::parse(cli_fixture::Read(fs::path(dir) / "manifest.json"));
  // Keep the default benchmark independent of the explicit OS projection.
  const auto linux_dir = dir + "-linux";
  RunChecked({tools.cli, "d", "--json", app.name, "-o", linux_dir, "--target-profile", "linux-arm64"});
  auto projected = Json::parse(cli_fixture::Read(fs::path(linux_dir) / "manifest.json"));
  Json mappings = Json::array();
  Json releases = Json::array();
  Json mapping_sites = Json::array();
  for (auto& entry : projected.at("entries")) {
    if (entry.contains("open_adapter")) {
      const auto path = entry.at("open_adapter").at("path").get<string>();
      Require(cli_fixture::Read(fs::path(dir) / path) == cli_fixture::Read(fs::path(linux_dir) / path),
              "environment changed open adapter " + path);
    }
    if (entry.contains("reading")) {
      const auto path = entry.at("reading").at("path").get<string>();
      auto text = cli_fixture::Read(fs::path(linux_dir) / path);
      for (auto& call : entry.at("reading").at("calls")) {
        const auto target = call.value("entry_symbol", "");
        if (target != "allocate_pages" && target != "release_pages") continue;
        const bool allocate = target == "allocate_pages";
        const string action = allocate ? "map" : "unmap";
        const auto& effect = call.at("callee_mapping");
        Require(effect == Json{{"scope", allocate ? "function" : "entry_region"},
                               {"requests", Json::array({action})}, {"diagnostic_only", true}}, call.dump());
        const auto line = "// Call +" + call.at("byte_offset").dump() + " may request " + action +
                          (allocate ? " in callee.\n" : " in callee entry region.\n");
        const auto pos = text.find(line);
        Require(pos != string::npos, text);
        text.erase(pos, line.size());
        mapping_sites.push_back({{"caller", entry.at("symbol")}, {"byte_offset", call.at("byte_offset")},
                                 {"callee", target}, {"effect", effect}});
        call.erase("callee_mapping");
      }
      Require(cli_fixture::Read(fs::path(dir) / path) == text, "environment changed reading body " + path);
    }
    if (entry.contains("guarded_dispatch")) {
      const auto path = entry.at("guarded_dispatch").at("path").get<string>();
      Require(cli_fixture::Read(fs::path(dir) / path) == cli_fixture::Read(fs::path(linux_dir) / path),
              "environment changed guarded body " + path);
    }
    if (entry.contains("entry_region")) {
      auto& region = entry.at("entry_region");
      const auto path = region.at("path").get<string>();
      Require(cli_fixture::Read(fs::path(dir) / path) == cli_fixture::Read(fs::path(linux_dir) / path),
              "environment changed entry region " + path);
      if (entry.at("symbol") == "release_pages") {
        Require(entry.at("refused") == "fallthrough_outside" && region.at("instructions") == 6,
                entry.dump());
        auto& stop = region.at("transfers").at(0);
        Require(stop.at("kind") == "supervisor_call" && stop.at("service_number") == 93 &&
                stop.at("byte_offset") == 24, stop.dump());
        stop.erase("service_number");
        releases = region.at("mapping_requests");
        region.erase("mapping_requests");
      }
    }
    if (entry.contains("mapping_requests")) {
      Require(entry.at("symbol") == "allocate_pages", entry.dump());
      mappings = entry.at("mapping_requests");
      entry.erase("mapping_requests");
    }
    if (entry.contains("source")) {
      const auto path = entry.at("source").get<string>();
      Require(cli_fixture::Read(fs::path(dir) / path) == cli_fixture::Read(fs::path(linux_dir) / path),
              "environment projection changed " + path);
    }
  }
  Require(mapping_sites.size() == (app.name == "ledger" ? 2u : 7u), mapping_sites.dump());
  Require(projected.at("entries") == manifest.at("entries"), "environment changed recovery");
  Require(releases.size() == 1 && releases[0].at("action") == "unmap" &&
          releases[0].at("on_normal_return") == "succeeded" &&
          releases[0].at("address").at("entry_register") == 0 &&
          releases[0].at("length").at("entry_register") == 1 &&
          releases[0].at("offset") == 4, releases.dump());
  Require(mappings.size() == 1 && mappings[0].at("action") == "map" &&
          mappings[0].at("length").at("entry_register") == 0 &&
          mappings[0].at("flags").at("constant") == 34 &&
          mappings[0].at("result_on_normal_return").at("register") == 0 &&
          mappings[0].at("result_on_normal_return").at("transform") == "negative_to_zero" &&
          !mappings[0].contains("on_normal_return"), mappings.dump());
  auto expected = app.functions;
  // Source-side oracle only. The exported transfer can precede the
  // callback, so measure indirect boundaries separately from refusals.
  const std::map<string, unsigned> callbacks{
      {"post", 3}, {"scan", 1}, {"relax", 3}, {"shortest_paths", 3}, {"summarize", 2}};
  unsigned indirect = 0, origins = 0;
  unsigned unresolved = 0, full_origins = 0, covered = 0;
  std::set<string> runtime{"application_start", "allocate_pages", "release_pages"};
  std::vector<quality::Translation> code;
  Json functions = Json::object(), startup = Json::object();
  string adapters, replay;
  std::map<std::uint64_t, const Json*> adapter_entries;
  unsigned tail_sites = 0, direct_tail_hits = 0;
  std::map<string, std::pair<std::uint64_t, std::uint64_t>> pending_handoffs;
  Json handoffs = Json::array();
  if (manifest.contains("open_dispatch")) {
    const auto& dispatch = manifest.at("open_dispatch");
    Require(dispatch.at("scope") == "fixed_image_exact_entry" &&
            dispatch.at("hit") == "one_open_adapter", "wrong open dispatch scope");
    Require(dispatch.at("chain").at("continues") == "redirect_to_verified_exact_entry" &&
            dispatch.at("chain").at("miss") == "handoff_before_unmatched_entry" &&
            dispatch.at("chain").at("termination") == "unproved", "wrong redirect scope");
    const auto& observation = dispatch.at("chain").at("return_observation");
    Require(observation.at("entry") == "observe_open_chain" &&
            observation.at("scope") == "single_execution" &&
            observation.at("sample") == "before_host_return_to" &&
            observation.at("strict_proof") == false &&
            observation.at("resume_observation").at("match") == "sequential_reply_only" &&
            observation.at("resume_observation").at("link_register") == "excluded" &&
            observation.at("resume_observation").at("first_changes") == "first_mismatching_reply" &&
            observation.at("resume_observation").at("all_changes") == "union_of_sequential_replies",
            "wrong return observation scope");
    const auto& chain = dispatch.at("chain").at("tail_chain");
    Require(chain.at("entry") == "open_tail_chain" &&
            chain.at("requires") == "observer_only_tail_transfer" &&
            chain.at("link") == "unchanged_on_tail", "wrong tail handoff contract");
    for (const auto& entry : manifest.at("entries"))
      if (entry.contains("open_adapter"))
        Require(adapter_entries.emplace(entry.at("va").get<std::uint64_t>(), &entry).second,
                "duplicate adapter entry");
    Require(adapter_entries.size() == dispatch.at("entries"), "incomplete application dispatch");
    std::size_t sites = 0;
    for (const auto& [address, entry] : adapter_entries) {
      const auto& boundary = entry->at("semantic_verification").at("call_boundary");
      const auto count = entry->at("call_summary").at("calls").size();
      Require(boundary.at("modular_relation").at("requests") == count, "missing module");
      sites += count;
    }
    const auto& coverage = manifest.at("open_verification");
    const auto& composition = dispatch.at("chain").at("modular_relation");
    Require(coverage.at("adapters") == adapter_entries.size() &&
            coverage.at("conditional_modules") == adapter_entries.size() &&
            coverage.at("static_sites") == sites && coverage.at("conditional_sites") == sites &&
            composition.at("entries") == adapter_entries.size() && composition.at("static_sites") == sites &&
            composition.at("scope") == "open_chain_only", "inconsistent image coverage");
    std::map<std::uint64_t, const Json*> leaf_proofs;
    std::size_t services = 0;
    for (const auto& proof : chain.at("leaf_proofs")) {
      const auto requests = proof.value("supervisor_sites", std::size_t{});
      Require(proof.at("requires_supervisor") == (requests != 0), "service protocol mismatch");
      services += requests;
      Require(proof.at("scope") == "tail_entry_machine_state" &&
              proof.at("reachable_steps").get<unsigned>() > 0 &&
              proof.at("reachable_steps") == proof.at("matched_steps") &&
              proof.at("ordered_fault_steps") == proof.at("memory_steps") &&
              leaf_proofs.emplace(proof.at("va").get<std::uint64_t>(), &proof).second,
              "incomplete or duplicate tail proof");
    }
    const auto& tail_proof = chain.at("modular_relation");
    Require(tail_proof.at("scope") == "open_tail_chain_only" &&
            tail_proof.at("entries") == adapter_entries.size() &&
            tail_proof.at("tail_only_entries") == leaf_proofs.size() &&
            tail_proof.at("supervisor_sites") == services, "incomplete tail composition");
    Require(leaf_proofs.size() == chain.at("verified_leaf_entries").size() +
            chain.at("supervisor_entries").size(), "unclaimed tail proof");
    for (const auto& address : chain.at("verified_leaf_entries")) {
      const auto& entries = manifest.at("entries");
      const auto it = std::ranges::find_if(entries, [&](const Json& item) {
        return item.at("va") == address;
      });
      const auto& proof = *leaf_proofs.at(address.get<std::uint64_t>());
      Require(it != entries.end() && !proof.at("requires_supervisor").get<bool>() &&
              proof.at("return_sites").get<unsigned>() > 0 &&
              it->at("call_summary").at("calls").empty() &&
              adapter_entries.emplace(address.get<std::uint64_t>(), &*it).second,
              "invalid tail leaf");
    }
    for (const auto& address : chain.at("supervisor_entries")) {
      const auto& entries = manifest.at("entries");
      const auto it = std::ranges::find_if(entries, [&](const Json& item) {
        return item.at("va") == address;
      });
      Require(it != entries.end() &&
              leaf_proofs.at(address.get<std::uint64_t>())->at("requires_supervisor").get<bool>() &&
              adapter_entries.emplace(address.get<std::uint64_t>(), &*it).second,
              "invalid supervisor leaf");
    }
    adapters = "#include \"" + dir + "/" + dispatch.at("chain").at("path").get<string>() + "\"\n"
               "bool dispatch(RegisterState& s, Environment& env, u64 destination) {\n"
               "#include \"" + dir + "/" + dispatch.at("path").get<string>() + "\"\n}\n";
  }
  const auto symbols = open_trace::Symbols(app.name);
  // The statically linked data includes resolved callback tables and
  // global offset table entries, not just the literal pool in .rodata.
  RunChecked({"aarch64-linux-gnu-objcopy", "-O", "binary", app.name, "linked.bin"});
  const auto bytes = cli_fixture::Read("linked.bin");
  Json levels = {{"strict", 0}, {"interface", 0}, {"conservative", 0}, {"partial", 0}, {"none", 0}};
  unsigned index = 0, recovered = 0;
  std::size_t modules = 0, module_sites = 0, reentries = 0;
  for (const auto& entry : manifest.at("entries")) {
    const auto name = entry.at("symbol").get<string>();
    const bool system = runtime.erase(name);
    Require(system || expected.erase(name), "unexpected symbol " + name);
    if (!system) open_trace::CheckTransfers(symbols, bytes, name, entry);
    Require(entry.at("id") == "function_" + std::to_string(index), "function index");
    auto& row = (system ? startup : functions)[name];
    row = entry;
    const auto level = row.at("recovery_level").get<string>();
    if (!system) levels.at(level) = levels.at(level).get<unsigned>() + 1;
    Require((level == "strict") == row.contains("source"), row.dump());
    if (row.contains("call_summary")) {
      const auto& guarantees = row.at("call_summary").at("entry_guarantees");
      Require(guarantees.is_array() && (level == "strict" || guarantees.empty()), name);
    }
    const auto& verification = row.at("semantic_verification");
    Require(verification.at("strict") == row.contains("source") &&
            verification.at("checked_return") == row.contains("checked_return") &&
            verification.at("guarded_dispatch") == row.contains("guarded_dispatch") &&
            row.at("source_recovery").at("readability") == "unassessed", row.dump());
    if (row.contains("guarded_dispatch")) {
      const auto& guard = row.at("guarded_dispatch");
      const auto& arms = guard.at("targets");
      Require(!arms.empty(), name);
      auto common = arms.front().at("on_match").get<std::set<string>>();
      for (const auto& arm : arms) {
        const auto local = arm.at("on_match").get<std::set<string>>();
        if (arm.contains("checked_entry")) {
          Require(local.empty() && arm.at("on_match").empty() &&
                  std::ranges::find(guard.at("checked_dependencies"), arm.at("checked_entry")) !=
                      guard.at("checked_dependencies").end(), arm.dump());
        } else {
          const auto& target = manifest.at("entries").at(arm.at("function").get<std::size_t>());
          Require(local.contains("return_convention") && local.size() == arm.at("on_match").size() &&
                  arm.at("on_match") == target.at("call_summary").at("entry_guarantees"), name);
        }
        std::erase_if(common, [&](const string& fact) { return !local.contains(fact); });
      }
      const auto& published = guard.at("matched_target_guarantees");
      Require(common.size() == published.size() && common == published.get<std::set<string>>(), name);
    }
    if (row.contains("refused"))
      Require(verification.at("refusal") == row.at("refused"), row.dump());
    if (row.contains("open_adapter")) {
      const auto& boundary = verification.at("call_boundary");
      Require(row.contains("refused") && boundary.at("equivalence") == "unverified" &&
              boundary.at("control_relation") == "verified_normal_edges" &&
              boundary.at("request_relation") == "verified_transfer_from_equal_state" &&
              boundary.at("sites") == row.at("call_summary").at("calls").size(), name);
      const auto wrapper = "void open_" + std::to_string(index) +
                           "(RegisterState& s, Environment& env) {\n";
      if (!system) {
        Require(manifest.contains("open_dispatch"), "missing dispatch");
        adapters += wrapper + "  constexpr u64 address = " + row.at("va").dump() +
                    "ull;\n  if (env.mode == Trial::kRedirect) {\n"
                    "    if (!dispatch(s, env, address)) throw \"missing adapter entry\";\n"
                    "    return;\n  }\n"
                    "  OpenResumeObservations resumes;\n"
                    "  const auto observation = [&]() {\n"
                    "    try {\n"
                    "      return env.continuation ? observe_open_chain<true>(s, env, address, resumes)\n"
                    "                              : observe_open_chain<false>(s, env, address, resumes);\n"
                    "    } catch (...) { env.CheckResumes(resumes); throw; }\n"
                    "  }();\n"
                    "  env.CheckResumes(resumes);\n"
                    "  if (observation.matches_entry != env.return_matches) throw \"wrong return observation\";\n"
                    "  const auto result = observation.chain;\n"
                    "  const auto expected = env.tail_target ? OpenChainEnd::Tail :\n"
                    "      (env.mode == Trial::kStop || env.mode == Trial::kReenter) ? OpenChainEnd::Stopped : OpenChainEnd::Returned;\n"
                    "  const auto target = expected == OpenChainEnd::Stopped ? 0 : env.tail_target.value_or(env.finish);\n"
                    "  if (result.missed || result.destination || result.completion != expected ||\n"
                    "      result.terminal_target != target) throw \"wrong chain completion\";\n}\n";
      } else {
        adapters += wrapper + cli_fixture::Read(fs::path(dir) /
            row.at("open_adapter").at("path").get<string>()) + "}\n";
      }
      row["open_adapter_compiled"] = true;
      if (!system) {
        const auto& paths = boundary.at("normal_paths");
        const auto& relation = boundary.at("adapter_relation");
        const auto memory_steps = paths.at("memory_steps").get<unsigned>();
        const auto& exits = boundary.at("local_exits");
        const auto& normal_requirements = relation.at("requires");
        Require(std::ranges::count(normal_requirements, "same_vector_access_check_each_visit_or_always_enabled") ==
                    (exits.at("vector_access_sites") != 0) &&
                std::ranges::count(normal_requirements, "no_unresolved_local_exit_taken") ==
                    (exits.at("unresolved_instructions") != 0), name + ": normal path premises");
        Require(boundary.contains("terminal_fault_relation"), name + ": unverified local exits " + exits.dump());
        Require(exits.at("ordered_fault_steps") == memory_steps &&
                exits.at("nonempty_store_prefixes").get<unsigned>() <= memory_steps / 2 &&
                boundary.contains("terminal_fault_relation") == (exits.at("unresolved_instructions") == 0),
                name + ": wrong fault coverage " + exits.dump());
        if (boundary.contains("terminal_fault_relation")) {
          const auto& relation = boundary.at("terminal_fault_relation");
          const auto& requirements = relation.at("requires");
          Require((std::ranges::find(requirements, "same_vector_access_check_each_visit_or_always_enabled") !=
                   requirements.end()) == (exits.at("vector_access_sites") != 0), name + ": vector premise");
          Require(relation.at("scope") == "open_adapter_only" &&
                  relation.at("kind") == "conditional_trace_with_terminal_faults" &&
                  std::ranges::find(requirements, "successful_local_memory") == requirements.end() &&
                  std::ranges::find(requirements, "same_ordered_memory_replies") != requirements.end() &&
                  boundary.at("equivalence") == "unverified", relation.dump());
        }
        Require(boundary.contains("local_fault_relation") == (memory_steps != 0),
                name + ": unexpected local memory proof scope");
        if (memory_steps) {
          const auto& faults = boundary.at("local_fault_relation");
          Require(faults.at("fault_points") == memory_steps &&
                  faults.at("kind") == "conditional_memory_prefix" &&
                  faults.at("scope") == "open_adapter_only" &&
                  faults.at("observes").at(0) == "instruction_pc" &&
                  faults.at("observes").at(1) == "access_ordinal" &&
                  !faults.at("requires").empty() && boundary.at("equivalence") == "unverified",
                  name + ": incomplete local memory proof");
        }
        const auto& sites = row.at("call_summary").at("calls");
        const bool ordinary = std::ranges::any_of(sites, [](const Json& site) {
          return !site.at("tail").get<bool>();
        });
        Require(boundary.at("resume_proof") == (ordinary ? "explicit_destination" : "tail_only"),
                name + ": wrong open resume proof");
        Require(relation.at("scope") == "open_adapter_only" &&
                relation.at("kind") == "conditional_trace_equivalence" &&
                !relation.at("requires").empty() && !relation.at("observes").empty() &&
                paths.at("tail_requests") == std::ranges::count_if(sites, [](const Json& site) {
                  return site.at("tail").get<bool>();
                }) &&
                boundary.at("completion_relation") == "conditional_shared_state_no_local_handlers" &&
                paths.at("requests") == boundary.at("sites") &&
                paths.at("matched_steps") == paths.at("reachable_steps") &&
                paths.at("reachable_steps").get<unsigned>() > 0,
                name + ": incomplete normal path evidence " + paths.dump());
        const string trace = "event-" + std::to_string(index) + ".bin";
        open_trace::Probe(symbols, bytes, row, trace);
        replay += "Replay(\"" + name + "\", \"" + trace + "\", " + row.at("va").dump() +
                  "ull, open_" + std::to_string(index) + ");\n";
        for (const auto& site : sites) {
          if (!site.at("tail").get<bool>()) continue;
          ++tail_sites;
          if (site.at("target_source") != "direct" || site.at("transfer_resolution") != "exact" ||
              !site.contains("target_va")) continue;
          const auto target = site.at("target_va").get<std::uint64_t>();
          const auto next = adapter_entries.find(target);
          if (next == adapter_entries.end()) continue;
          ++direct_tail_hits;
          // An ordinary call can reach the same target. Join only the
          // final guest edge, matching both ends against the physical site.
          std::ifstream edges(trace + ".edges");
          std::uint64_t pc = 0, destination = 0;
          while (!(edges >> std::ws).eof())
            Require(bool(edges >> pc >> destination), "bad tail edge");
          if (destination != target || pc != row.at("va").get<std::uint64_t>() +
              site.at("byte_offset").get<std::uint64_t>()) continue;
          const auto second = trace + ".next";
          open_trace::Probe(symbols, bytes, *next->second, second, trace);
          replay += "Replay(\"" + name + "\", \"" + trace + "\", " + row.at("va").dump() +
                    "ull, open_" + std::to_string(index) + ", \"" + second + "\");\n";
          Require(pending_handoffs.try_emplace(name, pc, target).second, "duplicate tail probe");
        }
      }
    }
    if (row.contains("reading")) {
      if (!system) Require(row.contains("open_adapter"), name + ": no open state adapter");
      const auto& reading = row.at("reading");
      const auto& summary = row.at("call_summary");
      // A runtime fragment containing only supervisor transfers still
      // admits machine faults, but has no language-level call to unwind.
      const bool supervisor_only = system && summary.value("incomplete_continuation", false) &&
          summary.at("calls").empty() && reading.contains("environment_boundary");
      Require(summary.at("language_throw_possible") == !supervisor_only &&
              summary.at("machine_fault_possible") == true &&
              summary.at("read_before_abrupt") == true &&
              summary.at("write_before_abrupt") == true, name);
      const auto& representation = row.at("source_recovery").at("representation");
      if (system && summary.value("incomplete_continuation", false)) {
        Require(row.at("refused") == "fallthrough_outside" && representation == "fragment" &&
                row.at("recovery_level") == "partial" && summary.at("open_control") == true &&
                reading.at("continuation") == "bounded_paths" && reading.at("incomplete_before") == row.at("size") &&
                reading.at("environment_boundary").at("resume") == "next_instruction_only",
                name + ": wrong runtime continuation");
      } else {
        Require(representation == "opaque_calls" && summary.at("open_control") == false,
                name + ": wrong reading coverage");
      }
      Require(readability::CorrespondingCalls(summary.at("calls"), reading.at("calls")),
              name + ": inconsistent reading and summary calls");
      Require(row.contains("refused") && reading.at("executable") == false &&
              reading.at("effects") == "unknown", row.dump());
      const auto text = cli_fixture::Read(fs::path(dir) / reading.at("path").get<string>());
      for (const auto& edge : reading.at("calls")) {
        const bool conditional = edge.contains("conditional_transfer");
        if (conditional) {
          Require(edge.contains("target_register") && !edge.contains("function") &&
                  !edge.contains("target_va") && !edge.contains("link_symbol") &&
                  edge.at("conditional_transfer").contains("requires"), edge.dump());
        }
        Require(edge.at("target_source") == (edge.contains("target_register") ? "indirect" : "direct") &&
                edge.at("transfer_owner") == (edge.contains("function") ? "internal" : "unknown") &&
                edge.at("transfer_resolution") == (conditional ? "conditional"
                    : edge.contains("target_va") ? "exact" : "unknown"), name);
        const auto site = "site=+" + edge.at("byte_offset").dump() + ");";
        Require(Count(text, site) == 1, name + ": missing or repeated transfer " + site);
        if (edge.contains("target_input")) {
          const auto& input = edge.at("target_input");
          const auto reg = input.at("entry_register").dump();
          const auto alias = "callback_from_x" + reg + "_at_" + edge.at("byte_offset").dump();
          if (input.contains("requires")) {
            const auto note = "// Target comes from entry x" + reg +
                              " if preceding returns preserve ABI state.";
            Require(text.find(note) < text.find(site) && text.find(alias + ",") == string::npos,
                    name + ": conditional target became unconditional");
          } else {
            const auto declaration = "const u64 " + alias + " = ";
            const auto transfer = "(" + alias + ", s, " + site;
            Require(Count(text, declaration) == 1 && Count(text, transfer) == 1 &&
                    text.find(declaration) < text.find(transfer), name + ": wrong callback capture");
          }
        }
      }
      row["reading_text"] = text;
    }
    if (entry.contains("source")) {
      Require(!entry.contains("refused"), name);
      auto source = cli_fixture::Read(fs::path(dir) / entry.at("source").get<string>());
      Require(!source.empty(), name);
      row.erase("source");
      row["recovered_source"] = source;
      row["register_tokens"] = Count(source, "s.x");
      row["gotos"] = Count(source, "goto ");
      if (!system) code.push_back({name, index, std::move(source)});
      ++recovered;
    } else {
      Require(entry.contains("refused"), entry.dump());
      const bool unresolved_call = entry.at("refused") == "unproven_register_target";
      unresolved += unresolved_call;
      bool has_origin = entry.contains("indirect_call_origin");
      if (has_origin) {
        const auto& origin = entry.at("indirect_call_origin");
        Require(unresolved_call && callbacks.contains(name) &&
                    origin.at("target_entry_register") == callbacks.at(name),
                name + ": wrong full-graph callback origin " + origin.dump());
        for (const auto* view : {"call_summary", "reading"}) {
          const auto& sites = entry.at(view).at("calls");
          const auto site = std::ranges::find_if(sites, [&](const Json& edge) {
            return edge.at("byte_offset") == entry.at("byte_offset");
          });
          Require(site != sites.end() && site->at("target_register") == origin.at("target_register") &&
                  site->at("target_input").at("entry_register") == callbacks.at(name) &&
                  origin.at("requires_abi_normal_returns") ==
                      (entry.at("call_summary").at("open_control").get<bool>() ||
                       site->at("target_input").contains("requires")) &&
                  site->at("transfer_resolution") == "unknown" && !site->contains("function"),
                  name + ": lost callback input or invented binding");
        }
        ++full_origins;
      }
      if (entry.contains("entry_region")) {
        for (const auto& stop : entry.at("entry_region").at("transfers")) {
          if (!stop.contains("target_register")) continue;
          ++indirect;
          Require(stop.contains("target_entry_register"), name + ": missing callback origin " + stop.dump());
          Require(callbacks.contains(name) && stop.at("target_entry_register") == callbacks.at(name),
                  name + ": wrong callback origin " + stop.dump());
          ++origins;
          if (unresolved_call && stop.at("byte_offset") == entry.at("byte_offset")) {
            if (entry.contains("indirect_call_origin"))
              Require(stop.at("target_register") == entry.at("indirect_call_origin").at("target_register"),
                      name + ": callback register differs between projections");
            has_origin = true;
          }
        }
      }
      covered += has_origin;
    }
    ++index;
  }
  Require(expected.empty() && runtime.empty() && report.at("written") == recovered &&
          report.at("refused") == index - recovered, report.dump());
  if (!adapters.empty()) {
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open("adapters.cc");
    out << "#define ABCD_TEST_ACCESS_TRACE\n#define ABCD_TEST_MEMORY_BYTES " << open_trace::text + bytes.size() << "\n"
        << quality::HostRuntime(tools.native / "memory_state.inc");
    for (const auto* name : {"allocate_pages", "take_nearest", "lookup", "populate"}) {
      const auto found = std::ranges::find_if(symbols, [&](const auto& pair) { return pair.second.name == name; });
      out << "\nconstexpr u64 " << name << "_entry = " << (found == symbols.end() ? 0 : found->first) << "ull;\n";
    }
    out << cli_fixture::Read(tools.native / "applications/open_trace_check.inc")
        << '\n' << adapters << "int main() {\n" << replay << "}\n";
    out.close();
    RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include.string(),
                "-c", "adapters.cc", "-o", "adapters.o"});
    RunChecked({tools.compiler, "adapters.o", "-o", "adapters"});
    std::istringstream results(RunChecked({"./adapters"}));
    string symbol;
    unsigned calls, tail, count;
    while (results >> symbol) {
      if (symbol == "handoff") {
        std::uint64_t pc, target;
        unsigned requests, accesses, stores, supervisors, matched;
        Require(bool(results >> symbol >> pc >> target >> requests >> accesses >> stores >> supervisors >> matched) &&
                matched <= 1 && stores <= accesses, "invalid handoff");
        const auto expected_edge = pending_handoffs.find(symbol);
        Require(expected_edge != pending_handoffs.end() && expected_edge->second == std::pair{pc, target},
                "unexpected handoff " + symbol);
        pending_handoffs.erase(expected_edge);
        handoffs.push_back({{"caller", symbol}, {"pc", pc}, {"target", target},
                            {"callee", adapter_entries.at(target)->at("symbol")},
                            {"successor_calls", requests}, {"successor_access_events", accesses},
                            {"successor_store_events", stores}, {"supervisor_events", supervisors},
                            {"return_matches_entry", matched != 0}});
        continue;
      }
      Require(bool(results >> calls >> tail >> count), "truncated trace " + symbol);
      auto& record = functions.at(symbol);
      Require(!record.contains("boundary_trace"), "repeated trace " + symbol);
      std::set<unsigned> observed;
      auto check_site = [&](unsigned offset, bool terminal) {
        const auto& edges = record.at("call_summary").at("calls");
        Require(observed.insert(offset).second &&
                std::ranges::any_of(edges, [&](const Json& edge) {
                  return edge.at("byte_offset") == offset && edge.at("tail") == terminal;
                }), "unexpected trace site " + symbol);
      };
      for (unsigned i = 0; i < count; ++i) {
        unsigned offset;
        Require(bool(results >> offset), "truncated event offsets");
        check_site(offset, false);
      }
      if (tail) check_site(tail - 1, true);
      unsigned matched;
      Require(bool(results >> matched) && matched <= 1 && (!tail || !matched), "invalid return witness");
      unsigned trials;
      Require(bool(results >> trials) && trials == calls + (tail != 0), "missing completion trials");
      unsigned faults, writes, seconds, denials, redirects;
      Require(bool(results >> faults >> writes >> seconds >> denials) && writes <= faults && seconds <= faults / 2,
              "invalid memory trace counts");
      Require(bool(results >> redirects) && redirects == calls, "missing redirect trials");
      const auto& adapter = record.at("open_adapter");
      const auto& boundary = record.at("semantic_verification").at("call_boundary");
      Require(boundary.contains("redirect_prefix_relation") == (calls != 0),
              symbol + ": unexpected redirect proof coverage");
      Require(boundary.contains("reply_relation") == (calls != 0), symbol + ": reply proof scope");
      const auto& module = boundary.at("modular_relation");
      Require(module.at("kind") == "conditional_open_trace_equivalence" &&
              module.at("scope") == "fixed_image_adapter_until_handoff" &&
              module.at("coverage") == "all_finite_prefixes" &&
              module.at("coupling") == "fresh_choice_per_equal_request_and_state" &&
              module.at("steps") == boundary.at("normal_paths").at("reachable_steps") &&
              module.at("requests") == observed.size() &&
              module.at("premises_and_observations") ==
                  (calls ? "redirect_prefix_relation" : "terminal_fault_relation") &&
              boundary.at("equivalence") == "unverified" && !record.contains("source"), module.dump());
      if (calls) {
        const auto& reply = boundary.at("reply_relation");
        const auto& sites = record.at("call_summary").at("calls");
        Require(reply.at("sites") == std::ranges::count_if(sites, [](const Json& site) {
                  return !site.at("tail").get<bool>();
                }) && reply.at("scope") == "call_with_resume_only" &&
                reply.at("normal") == "read_status_and_destination_once" &&
                reply.at("elsewhere") == "redirect_once_and_exit" &&
                reply.at("host_stop") == "read_status_only_and_exit" &&
                reply.at("throw_fault_or_no_return") == "no_reply_read", reply.dump());
        const auto& prefix = boundary.at("redirect_prefix_relation");
        const auto& requirements = prefix.at("requires");
        Require(prefix.at("kind") == "conditional_trace_to_redirect" &&
                prefix.at("scope") == "open_adapter_only" &&
                prefix.at("ends_before") == "execution_at_redirect_destination" &&
                std::ranges::count(requirements, "explicit_destination_on_each_resume") == 1 &&
                std::ranges::count(requirements, "faithful_redirect_handoff") == 1 &&
                std::ranges::count(requirements, "normal_resume_at_link") == 0 &&
                std::ranges::count(boundary.at("terminal_fault_relation").at("requires"),
                                   "normal_resume_at_link") == 1 &&
                boundary.at("equivalence") == "unverified", prefix.dump());
      }
      Require(adapter.contains("resume_protocol") == (calls != 0), "unexpected resume protocol");
      if (calls) {
        const auto& protocol = adapter.at("resume_protocol");
        Require(protocol.at("call_with_resume") == "check_destination_each_visit" &&
                protocol.at("call") == "assumed_link_on_true" &&
                protocol.at("mismatch") == "redirect_and_exit", symbol + ": wrong resume contract");
      }
      Require(observed.size() == record.at("call_summary").at("calls").size(),
              symbol + ": missing dynamic call site");
      ++modules;
      module_sites += observed.size();
      reentries += redirects;
      record["boundary_trace"] = {{"qemu_matched", true}, {"guest_edges_matched", true},
                                  {"return_matches_entry", matched != 0},
                                  {"vector_denials", denials},
                                  {"guest_memory_prefixes", faults},
                                  {"guest_vector_states", faults},
                                  {"ordinary_calls", calls}, {"resume_checks_matched", calls},
                                  {"redirect_trials", redirects},
                                  {"observed_offsets", observed}, {"tail", tail != 0},
                                  {"stop_trials", trials}, {"exception_trials", trials},
                                  {"fault_trials", trials}, {"memory_fault_trials", faults},
                                  {"memory_reads", faults - writes}, {"memory_writes", writes},
                                  {"second_transfers", seconds}};
    }
    Require(results.eof() && pending_handoffs.empty(), "missing handoff evidence");
    for (const auto& record : functions)
      Require(record.contains("open_adapter") == record.contains("boundary_trace"), "missing trace");
  }
  const auto tables = manifest.value("callback_tables", Json::array());
  unsigned table_sites = 0;
  const bool ledger = app.name == "ledger";
  const auto& table_user = functions.at(ledger ? "post" : "shortest_paths");
  if (table_user.contains("callback_table_uses")) {
    const auto& uses = table_user.at("callback_table_uses");
    const auto& caller = functions.at(ledger ? "process" : "plan_routes");
    const auto expected_targets = ledger ? std::array{"credit", "debit", "rebate"}
                                         : std::array{"travel_time", "economical", "avoid_tolls"};
    Require(tables.size() == 1 && tables[0].at("stride") == 8 &&
                tables[0].at("initial_targets").size() == expected_targets.size(), tables.dump());
    for (unsigned i = 0; i < expected_targets.size(); ++i)
      Require(tables[0].at("initial_targets")[i] == functions.at(expected_targets[i]).at("id"),
              "incorrect callback table order " + tables.dump());
    for (const auto& use : uses) {
      Require(use.at("caller") == caller.at("id") && use.at("argument") == 3 &&
                  use.at("byte_offset") < caller.at("size") && use.at("requires_abi_normal_returns") == true &&
                  use.at("table_va") == tables[0].at("base_va") && use.at("basis") == "indexed_file_table",
              "incorrect table projection " + use.dump());
      ++table_sites;
    }
  }
  if (level == "-O1" || level == "-Os" || (ledger && level != "-O0"))
    Require(table_sites != 0, "lost indexed callback evidence");
  unsigned candidate_sites = 0;
  for (const auto& [name, row] : functions.items()) {
    if (!row.contains("callback_candidates")) continue;
    const auto& caller = functions.at(ledger ? "process" : "plan_routes");
    const std::vector<string> targets = name == "scan" ? std::vector<string>{"net", "fingerprint"}
        : name == "shortest_paths" ? std::vector<string>{"travel_time", "economical", "avoid_tolls"}
        : name == "summarize" ? std::vector<string>{"record_distance"}
        : std::vector<string>{};
    std::size_t previous = 0, ordinal = 0;
    for (const auto& site : row.at("callback_candidates")) {
      const auto offset = site.at("byte_offset").get<std::size_t>();
      Require(!targets.empty() && site.at("caller") == caller.at("id") &&
                  offset < caller.at("size").get<std::size_t>() && (!ordinal || previous < offset) &&
                  site.at("argument") == callbacks.at(name) &&
                  site.at("candidate") == functions.at(targets.at(ordinal % targets.size())).at("id") &&
                  site.at("requires_abi_normal_returns") == true &&
                  ((site.at("basis") == "file_initial_value" && site.contains("slot_va")) ||
                   (site.at("basis") == "register_value" && !site.contains("slot_va"))),
              name + ": wrong candidate " + site.dump());
      previous = offset;
      ++ordinal;
      ++candidate_sites;
    }
  }
  if (level == "-O2" || level == "-O3")
    Require(candidate_sites >= (app.name == "ledger" ? 2u : 6u), "lost callback evidence");
  unsigned groups = 0, signatures = 0;
  if (!ledger) {
    const auto& receiver = functions.at("relax");
    Require(receiver.contains("forwarded_callbacks") == (level == "-O0"),
            "unexpected forwarding after inlining or missing wrapper");
    if (level == "-O0") {
      const auto& group = receiver.at("forwarded_callbacks");
      const auto& seed = group.at("witnesses").at(0);
      const auto& hop = seed.at("via").at(0);
      Require(group.at("exhaustive") == false && group.at("diagnostic_only") == true &&
              group.at("requires_abi_normal_returns") == true && group.at("argument") == 3 &&
              group.at("observed_targets") == 3 && group.at("projected_targets") == 3 &&
              group.at("status") == "consistent" && group.at("register_projection").at("result_bits") == 32 &&
              group.at("register_projection").at("inputs") ==
                  Json::array({{{"register", 0}, {"bits", 64}, {"guest_address", true}}}) &&
              group.at("byte_offset") == receiver.at("byte_offset") &&
              group.at("witnesses").size() == 1 && seed.at("via").size() == 1 &&
              seed.at("caller") == functions.at("plan_routes").at("id") && seed.at("argument") == 3 &&
              hop.at("caller") == functions.at("shortest_paths").at("id") &&
              hop.at("argument") == 3 && hop.at("input") == 3 && hop.at("requires_frame_preservation") == true &&
              tables.size() == 1 && seed.at("table_va") == tables[0].at("base_va") &&
              tables[0].at("initial_targets") == Json::array({functions.at("travel_time").at("id"),
                  functions.at("economical").at("id"), functions.at("avoid_tolls").at("id")}) &&
              receiver.contains("guarded_dispatch") && !receiver.contains("callback_projection"), group.dump());
      for (const auto* view : {"reading", "call_summary"}) {
        const auto& calls = receiver.at(view).at("calls");
        Require(std::ranges::count_if(calls, [&](const Json& edge) {
          return edge.value("forwarded_group", "") == "forwarded_callbacks" &&
                 edge.at("byte_offset") == group.at("byte_offset") && edge.at("transfer_resolution") == "unknown";
        }) == 1, calls.dump());
      }
    }
  }
  for (const auto& [name, row] : functions.items()) {
    const bool observed = row.contains("callback_candidates") || row.contains("callback_table_uses");
    Require(row.contains("callback_projection") == observed, name + ": missing or spurious projection");
    if (row.contains("reading")) {
      unsigned linked = 0;
      const auto& calls = row.at("call_summary").at("calls");
      for (std::size_t i = 0; i < calls.size(); ++i) {
        const auto& call = calls.at(i);
        const auto& view = row.at("reading").at("calls").at(i);
        Require(!call.contains("callee_base_evidence") && !call.contains("callee_forwarded_evidence") &&
                !call.contains("callee_derived_evidence") && !call.contains("callee_record_interface") &&
                !call.contains("entry_interface") && !call.contains("input_origins") &&
                !call.contains("address_operands") && !call.contains("base_layouts") &&
                !call.contains("pre_transfer_values"),
                "reading evidence leaked into summary");
        const auto* entry = call.contains("function")
            ? &manifest.at("entries").at(call.at("function").get<std::size_t>()) : nullptr;
        const bool projected = entry && entry->contains("source") &&
            (entry->contains("scalar_projection") || entry->contains("stateful_interface") ||
             entry->contains("reader_interface") || entry->contains("register_projection")) &&
            call.at("transfer_resolution") == "exact" && call.at("implementation") == "local_entry" &&
            !call.contains("link_symbol") && !call.contains("conditional_transfer");
        Require(projected == view.contains("entry_interface"), view.dump());
        const bool exact = !projected && entry && call.at("transfer_resolution") == "exact" &&
            call.at("implementation") == "local_entry" && !call.contains("link_symbol") &&
            !call.contains("conditional_transfer");
        const bool bases = exact && (entry->contains("address_inputs") ||
            (entry->contains("reading") && entry->at("reading").contains("entry_bases")));
        // Independently join every layout with the actual observed base
        // slots. Projections with a signature use address_operands instead.
        Json expected_layouts;
        if (exact) {
          for (const auto* key : {"parameter_layouts", "element_layouts"}) {
            if (!entry->contains(key)) continue;
            for (const auto& [index, layout] : entry->at(key).items()) {
              for (const auto* group : {"address_inputs", "forwarded_address_inputs", "derived_address_inputs"}) {
                if (!entry->contains(group)) continue;
                if (std::ranges::any_of(entry->at(group), [&](const Json& input) {
                      return input.at("register") == layout.at("base_register") &&
                             (input.at("read") == true || input.at("write") == true);
                    })) {
                  expected_layouts[key].push_back(std::stoul(index));
                  break;
                }
              }
            }
          }
        }
        Require(expected_layouts.is_null() ? !view.contains("base_layouts")
                                           : view.at("base_layouts") == expected_layouts, view.dump());
        const bool records = bases && entry->contains("record_interface");
        Require(records == view.contains("callee_record_interface"), view.dump());
        if (records) {
          const auto& contract = entry->at(view.at("callee_record_interface").get<string>());
          Require(contract.at("requires_register_state") == true &&
                  contract.at("inputs") == "address_inputs" && !contract.contains("result_register"),
                  contract.dump());
          for (const auto& base : entry->at("address_inputs"))
            Require(base.at("record_type_slot") <= base.at("register"), base.dump());
        }
        const bool forwarded = exact && entry->contains("forwarded_address_inputs");
        const bool derived = exact && entry->contains("derived_address_inputs");
        Require(bases == view.contains("callee_base_evidence") &&
                forwarded == view.contains("callee_forwarded_evidence") &&
                derived == view.contains("callee_derived_evidence"), view.dump());
        if (bases)
          Require(view.at("callee_base_evidence") == (entry->contains("address_inputs")
                  ? "address_inputs" : "reading.entry_bases"), view.dump());
        if (bases || forwarded || derived) {
          const auto& text = row.at("reading_text").get_ref<const string&>();
          const auto at = text.find("site=+" + view.at("byte_offset").dump() + ");");
          Require(at != string::npos && text.find("observed callee bases:", at) < text.find('\n', at),
                  view.dump());
        }
        Require(projected || !view.contains("input_origins"), view.dump());
        Require(projected || !view.contains("address_operands"), view.dump());
        auto joined_local = [&](const Json& value) {
          const auto local = value.at("expression").get<string>();
          const auto& text = row.at("reading_text").get_ref<const string&>();
          const auto write = text.find(local + " = ");
          if (value.contains("definition_offset") || local.empty() || write == string::npos) return false;
          const auto choice = text.find(" ? ", write);
          const auto end = text.find(';', write);
          return text.find(local + " = ", write + 1) != string::npos ||
                 (choice < end && text.find(" : ", choice) < end);
        };
        if (view.contains("pre_transfer_values")) {
          const auto& values = view.at("pre_transfer_values");
          Require(!projected && !values.empty(), view.dump());
          if (values.size() == 1) {
            const auto& load = values.front();
            const bool address = load.at("definition_bits") == 64 &&
                (load.contains("stack_displacement") ||
                 (!load.contains("evaluation") &&
                  load.at("expression").get<string>().find("s.function_address(") != string::npos));
            Require((load.value("callee_base", false) || load.contains("caller_entry_base") ||
                     address || view.contains("target_load") || load.value("evaluation", "") == "joined" ||
                     (load.value("evaluation", "") == "definition" &&
                      load.at("expression").get<string>().starts_with(
                          "at(+" + load.at("definition_offset").dump() + ", read_"))) &&
                    (!view.contains("target_register") ||
                     view.at("target_register") != load.at("register")), view.dump());
          }
          const auto& reading_text = row.at("reading_text").get_ref<const string&>();
          string expected = "site=+" + view.at("byte_offset").dump() + "); // ";
          if (view.contains("target_load")) {
            const auto prefix = expected + "target loaded at +" +
                view.at("target_load").at("byte_offset").dump() + " from ";
            const auto start = reading_text.find(prefix);
            Require(start != string::npos, view.dump());
            const auto end = reading_text.find("; pre-transfer state only: ", start);
            Require(end != string::npos && end < reading_text.find('\n', start) &&
                    reading_text.find("(registers at load)", start) < end, view.dump());
            expected = reading_text.substr(start, end - start) + "; ";
          }
          expected += "pre-transfer state only: ";
          std::set<unsigned> seen;
          for (const auto& value : values) {
            if (!seen.empty()) expected += ", ";
            Require(seen.insert(value.at("register").get<unsigned>()).second, view.dump());
            if (value.value("evaluation", "") == "joined") Require(joined_local(value), view.dump());
            if (value.contains("caller_entry_base")) {
              const auto& reg = value.at("caller_entry_base");
              Require(view.at("transfer_resolution") == "unknown" &&
                      view.at("target_register") != value.at("register") &&
                      value.at("definition_bits") == 64 && value.at("evaluation") == "entry" &&
                      value.contains("definition_offset") &&
                      value.at("expression") == "entry_base(x" + reg.dump() + ")" &&
                      std::ranges::any_of(row.at("reading").at("entry_bases"), [&](const auto& use) {
                        return use.at("register") == reg && (use.at("read") == true || use.at("write") == true);
                      }), view.dump());
            }
            bool base = false;
            if (exact && value.at("definition_bits") == 64) {
              auto names = [&](const Json& uses) {
                return std::ranges::any_of(uses, [&](const auto& use) {
                  return use.at("register") == value.at("register");
                });
              };
              base = (bases && names(entry->contains("address_inputs") ? entry->at("address_inputs")
                                      : entry->at("reading").at("entry_bases"))) ||
                     (forwarded && names(entry->at("forwarded_address_inputs"))) ||
                     (derived && names(entry->at("derived_address_inputs")));
            }
            Require(value.value("callee_base", false) == base, view.dump());
            if (value.contains("stack_displacement")) {
              const auto delta = value.at("stack_displacement").get<std::int64_t>();
              const bool sampled = value.contains("stack_pointer_offset");
              const auto& at = value.at(sampled ? "stack_pointer_offset" : "definition_offset");
              string expression = "at(+" + at.dump() + ", s.sp";
              if (delta) expression += (delta < 0 ? " - " : " + ") + std::to_string(delta < 0 ? -delta : delta) + "ull";
              Require(value.at("definition_bits") == 64 &&
                      value.at("evaluation") == (sampled ? "stack_pointer" : "definition") &&
                      (!sampled || at != value.at("definition_offset")) &&
                      value.at("expression") == expression + ")", view.dump());
            }
            if (base) expected += "base ";
            expected += "reg[" + value.at("register").dump() + "]:" +
                        value.at("definition_bits").dump() + "=";
            if (value.contains("stack_view")) {
              const auto local = "stack_at_" + view.at("byte_offset").dump() + "_x" + value.at("register").dump();
              const auto type = "StackRecord" + value.at("stack_record").dump();
              auto line = "const " + type + " " + local;
              const auto reg = value.at("register").dump();
              if (value.value("stack_at_definition", false)) {
                const auto expr = value.at("expression").get<string>();
                line += "{" + expr.substr(expr.find("s.sp"), expr.size() - expr.find("s.sp") - 1) + "};";
                const auto write = "s.x" + reg + " = " + local + ".address;";
                Require(Count(reading_text, write) == 1 && reading_text.find(line) < reading_text.find(write) &&
                        reading_text.find(write) < reading_text.find("site=+" + view.at("byte_offset").dump() + ");"),
                        view.dump());
              } else {
                line += "{s.x" + reg + "}; // " + value.at("expression").get<string>();
              }
              Require(value.at("stack_view") == local && value.contains("stack_displacement") &&
                      Count(reading_text, "struct " + type + " {") == 1 && Count(reading_text, line) == 1 &&
                      reading_text.find(line) < reading_text.find("site=+" + view.at("byte_offset").dump() + ");"),
                      view.dump());
              expected += local + ".address";
            } else {
              Require(!value.contains("stack_record"), value.dump());
              expected += value.at("expression").get<string>();
            }
            const bool utf8 = value.contains("initial_utf8");
            if (value.contains("initial_ascii") || utf8) {
              Require(!utf8 || !value.contains("initial_ascii"), value.dump());
              const auto& note = value.at(utf8 ? "initial_utf8" : "initial_ascii");
              const auto& alignment = note.at("requires_bias_multiple_of");
              const auto& literal = note.at("text").get_ref<const string&>();
              Require(value.at("definition_bits") == 64 && value.contains("definition_offset") &&
                      note.at("linked_va").is_number_unsigned() && (alignment == 1 || alignment == 4096) &&
                      !literal.empty() && std::ranges::any_of(literal, [](unsigned char c) {
                        return c >= 128;
                      }) == utf8 && std::ranges::all_of(literal, [](unsigned char c) {
                        return (c >= 32 && c != 127) || c == '\n' || c == '\r' || c == '\t';
                      }), note.dump());
              expected += (utf8 ? " [initial UTF-8 " : " [initial ASCII ") + note.at("text").dump();
              if (alignment != 1) expected += " if load bias is a multiple of " + alignment.dump();
              expected += "]";
            }
          }
          Require(Count(row.at("reading_text").get_ref<const string&>(), expected) == 1, view.dump());
        }
        if (projected) {
          const auto id = entry->at("id").get<string>();
          const auto key = entry->contains("stateful_interface") ? "stateful_interface" :
                           entry->contains("reader_interface") ? "reader_interface" :
                           entry->contains("register_projection") ? "register_projection" : "scalar_projection";
          const auto& text = row.at("reading_text").get_ref<const string&>();
          const auto marker = "site=+" + view.at("byte_offset").dump() + ");";
          const auto end = text.find(marker);
          Require(end != string::npos && Count(text, marker) == 1, view.dump());
          const auto start = text.rfind('\n', end) + 1;
          const auto line = text.substr(start, end - start);
          const auto& shape = entry->at(key);
          auto roles = Json::array();
          for (const auto& input : shape.at("inputs")) {
            if (input.at("bits") != 64 || input.value("aliases_state_slot", false)) continue;
            auto used = [&](const char* field) {
              return entry->contains(field) && std::ranges::any_of(entry->at(field), [&](const auto& use) {
                return use.at("register") == input.at("register") &&
                       (use.at("read") == true || use.at("write") == true);
              });
            };
            const bool local = used("address_inputs"), forwarded = used("forwarded_address_inputs");
            const bool derived = entry->contains("address_arguments") &&
                std::ranges::any_of(entry->at("address_arguments"), [&](const auto& arg) {
                  return arg.at("base_register") == input.at("register") &&
                         (arg.at("displacement") != 0 || arg.contains("index_register")) &&
                         (arg.at("callee_read") == true || arg.at("callee_write") == true);
                });
            Require(derived == used("derived_address_inputs"), entry->dump());
            if (!local && !forwarded && !derived) continue;
            roles.push_back({{"register", input.at("register")}, {"local", local}, {"forwarded", forwarded}});
            if (derived) roles.back()["derived"] = true;
            for (const auto* field : {"parameter_layouts", "element_layouts"}) {
              if (!entry->contains(field)) continue;
              for (const auto& [index, layout] : entry->at(field).items()) {
                if (layout.at("base_register") != input.at("register")) continue;
                Require(!layout.at("members").empty(), layout.dump());
                roles.back()[field].push_back(std::stoul(index));
              }
            }
          }
          Require(roles == view.value("address_operands", Json::array()) &&
                  Count(line, "/* guest address */") == roles.size(), line);
          auto result = " // on normal return -> reg[" + shape.at("result_register").dump() +
                        "]:" + shape.at("result_bits").dump();
          if (entry->contains("register_projection")) {
            Require(!entry->contains("scalar_projection") && shape.at("requires_register_state") &&
                    shape.at("result_on_normal_return") && !shape.at("additional_writes").empty(),
                    shape.dump());
            result += "; writes";
            unsigned previous = 0;
            for (const auto& output : shape.at("additional_writes")) {
              const auto slot = output.at("register").get<unsigned>();
              Require(slot >= previous && slot < 31 && slot != shape.at("result_register") &&
                      output.at("bits") == 64, shape.dump());
              previous = slot + 1;
              result += " reg[" + std::to_string(slot) + "]:64";
            }
          }
          Require(text.compare(end + marker.size(), result.size(), result) == 0, line);
          Require(view.at("function") == call.at("function") && view.at("entry_interface") == key &&
                  line.find(id + "[") != string::npos && line.find("](") != string::npos &&
                  line.ends_with("), s, "), line);
          if (view.contains("input_origins")) {
            std::set<unsigned> seen;
            for (const auto& origin : view.at("input_origins")) {
              const auto reg = origin.at("register").get<unsigned>();
              const auto& inputs = entry->at(key).at("inputs");
              const auto input = std::ranges::find_if(inputs, [&](const auto& item) {
                return item.at("register") == reg && !item.value("aliases_state_slot", false);
              });
              const auto evaluation = origin.at("evaluation").get<string>();
              const bool joined = evaluation == "joined";
              Require(input != inputs.end() && seen.insert(reg).second &&
                      (joined ? joined_local(origin)
                              : origin.at("definition_offset") < view.at("byte_offset")), origin.dump());
              const auto anchor = evaluation == "normal_return" ? "after_return(+" : "at(+";
              const bool sampled = evaluation == "stack_pointer";
              Require(sampled == origin.contains("stack_pointer_offset"), origin.dump());
              Require((joined || evaluation == "immutable" ||
                       ((evaluation == "normal_return" || evaluation == "definition" || sampled) &&
                        line.find(anchor + origin.at(sampled ? "stack_pointer_offset" : "definition_offset").dump()) !=
                            string::npos)) &&
                      line.find(origin.value("expression", "")) != string::npos, line);
              const auto bits = origin.at("definition_bits").get<unsigned>();
              const auto width = input->at("bits").get<unsigned>();
              if (origin.contains("stack_displacement"))
                Require(bits == 64 && width == 64 && (sampled || evaluation == "definition") &&
                        origin.at("expression").get<string>().starts_with("s.sp") &&
                        std::ranges::any_of(roles, [&](const Json& role) {
                          return role.at("register") == reg;
                        }), origin.dump());
              Require((bits == 32 || bits == 64) && origin.value("conversion", "") ==
                      (bits == width ? "" : bits > width ? "low32" : "zero_extend64"), origin.dump());
            }
          }
        }
        Require(call.value("candidate_group", "") == view.value("candidate_group", ""), name);
        if (!call.contains("candidate_group")) continue;
        ++linked;
        const auto& group = row.at("callback_projection");
        const bool conditional = row.contains("frame_callback_candidate");
        const bool prefix = !row.contains("indirect_call_origin");
        if (conditional) {
          const auto& hint = row.at("frame_callback_candidate");
          Require(prefix && hint.at("requires_frame_preservation") && hint.at("diagnostic_only") &&
                  hint.at("argument") == callbacks.at(name) &&
                  hint.at("target_register") == call.at("target_register") &&
                  hint.at("byte_offset") == call.at("byte_offset"), hint.dump());
        }
        Require(call.at("candidate_group") == "callback_projection" &&
                call.at("transfer_resolution") == "unknown" && group.at("exhaustive") == false &&
                group.at("byte_offset") == call.at("byte_offset") &&
                group.at("origin_scope") == (conditional &&
                    row.at("frame_callback_candidate").value("requires_disjoint_field_stores", false)
                                             ? "isolated_caller_frame" : conditional ? "preserved_caller_frame" :
                                             prefix ? "entry_prefix" : "abi_normal_paths"),
                name + ": " + group.dump());
        if (row.contains("guarded_dispatch")) {
          const auto& guard = row.at("guarded_dispatch");
          Require(guard.at("offset") == call.at("byte_offset") &&
                  guard.at("target_register") == call.at("target_register") &&
                  guard.at("unknown_target") == "incomplete_before" && guard.at("exhaustive") == false &&
                  !row.contains("source"), name + ": " + guard.dump());
        }
      }
      Require(linked == unsigned(observed), name + ": incorrect site count");
    }
    if (!observed) continue;
    ++groups;
    const auto& projection = row.at("callback_projection");
    const bool returns_word = name == "scan" || name == "shortest_paths";
    const auto count = name == "scan" ? 2 : name == "summarize" ? 1 : 3;
    Require(projection.at("argument") == callbacks.at(name) && projection.at("diagnostic_only") == true &&
            projection.at("observed_targets") == count && row.at("refused") == "unproven_register_target" &&
            (name == "summarize" && level == "-O0" ?
                !projection.contains("common_address_uses") && projection.at("projected_targets") == 0 :
                projection.at("common_address_uses") == Json::array({
                    {{"register", 0}, {"all_read", true}, {"all_write", !returns_word}}})), projection.dump());
    if (!returns_word) {
      Require(projection.at("status") == "incomplete" && !projection.contains("register_projection"),
              projection.dump());
      continue;
    }
    const auto& shape = projection.at("register_projection");
    Require(projection.at("status") == "consistent" && projection.at("projected_targets") == count &&
            shape.at("result_register") == 0 && shape.at("result_bits") == 32 &&
            shape.at("inputs") == Json::array({{{"register", 0}, {"bits", 64}, {"guest_address", true}}}),
            projection.dump());
    ++signatures;
  }
  if (level != "-O0") Require(groups == 2 && signatures == 1, "lost observed callback shapes");
  Require(levels.at("partial") == 0 && levels.at("none") == 0, levels.dump());
  if (!ledger && level == "-Os") {
    const auto& text = functions.at("build_region").at("reading_text").get_ref<const string&>();
    const auto leave = text.find("break loop_");
    Require(leave != string::npos, text);
    const auto label = text.substr(leave + 6, text.find(';', leave) - leave - 6);
    Require(text.find(label + ": {") < leave, text);
  }
  ReplayMapping(tools, dir, startup, functions, ledger);
  ReplayApplication(tools, app, dir, manifest, bytes.size(), functions);
  Compare(tools, app, functions, code, dir);
  // A checked callback does not depend on a separate strict lookup body.
  if (ledger) ReplayLedger(tools, code, functions, dir);
  else if (level != "-O0") ReplayRoutes(tools, functions, dir);
  else ReplayForwardedCost(tools, functions, dir);
  if (ledger)
    Require(functions.at("post").at("guarded_trials_matched") == 5, "lost action dispatch");
  for (const auto* group : {&app.scalars, &app.actions, &app.readers})
    for (const auto& name : *group)
      Require(functions.at(name).value("matched", 0) == (name == "merge_summary" ? 30 : 6) ||
              (level == "-O0" && (name == "record_distance" || name == "merge_summary") &&
               functions.at(name).value("refused", "") == "link_register_modified"),
              "lost behavior coverage: " + name + " " + functions.at(name).dump());
  if (app.name == "ledger" && level != "-O0")
    Require(functions.at("lookup").at("model_batches_matched") == 16, "lost lookup coverage");
  return {{"language", language}, {"optimization", level}, {"original_batches_matched", 16},
          {"business_levels", std::move(levels)},
          {"business_open_verification", {{"conditional_modules", modules},
                                          {"conditional_sites", module_sites},
                                          {"redirect_reentry_trials", reentries}}},
          {"static_tail_sites", tail_sites}, {"exact_direct_tail_adapter_hits", direct_tail_hits},
          {"matched_tail_handoffs", handoffs.size()}, {"tail_handoffs", std::move(handoffs)},
          {"indirect_boundaries", indirect}, {"verified_callback_origins", origins},
          {"unresolved_register_targets", unresolved}, {"abi_callback_origins", full_origins},
          {"distinct_callback_origins", covered},
          {"callback_candidate_sites", candidate_sites},
          {"callback_groups", groups}, {"consistent_callback_projections", signatures},
          {"callback_tables", tables}, {"callback_table_sites", table_sites},
          {"whole_image", report}, {"business_recovered", code.size()},
          {"business_total", functions.size()}, {"functions", functions}, {"runtime", startup},
          {"linux_mapping_requests", mappings}, {"linux_entry_mapping_requests", releases},
          {"linux_mapping_sites", std::move(mapping_sites)}};
}
}  // namespace

int main(int argc, char** argv) try {
  const bool fixtures = argc == 5 && string(argv[1]) == "--benchmark-inputs";
  Require(fixtures || argc == 7, "expected cli compiler include native report application");
  for (auto tool : {"ccache", "clang", "aarch64-linux-gnu-ld", "aarch64-linux-gnu-nm",
                    "aarch64-linux-gnu-objcopy", "qemu-aarch64"})
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  const Tools tools = fixtures ? Tools{"", "", "", fs::absolute(argv[2])}
                               : Tools{fs::absolute(argv[1]).string(), argv[2], argv[3], argv[4]};
  const auto path = fs::absolute(argv[fixtures ? 3 : 5]);
  cli_fixture::Workspace workspace;
  const auto app = Catalog(argv[fixtures ? 4 : 6]);
  Json report{{"application", app.name}, {"units", app.units}, {"target", "aarch64-linux-gnu"},
              {"compiler", RunChecked({"clang", "--version"})},
              {"linker", RunChecked({"aarch64-linux-gnu-ld", "--version"})},
              {"emulator", RunChecked({"qemu-aarch64", "--version"})}};
  RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-c",
              (tools.native / "applications/runtime.S").string(), "-o", "runtime.o"});
  for (string language : {"c17", "c++20"})
    for (string level : {"-O0", "-O1", "-O2", "-O3", "-Os"}) {
      if (fixtures) {
        Build(tools, app, language, level);
        fs::copy_file(app.name, path / (app.name + "-" + language + level));
        continue;
      }
      auto result = Assess(tools, app, language, level);
      std::cout << language << ' ' << level << " recovered " << result.at("business_recovered")
                << '/' << result.at("business_total") << std::endl;
      report["variants"].push_back(std::move(result));
    }
  if (fixtures) return 0;
  readability::Assess(report, tools.native / "applications");
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open(path);
  out << report.dump(2) << '\n';
  out.close();
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;
using Json = nlohmann::json;

void Write(const string& name, const string& data) {
  std::ofstream file(name, std::ios::binary);
  file << data;
  file.close();
  Require(file.good(), "failed to write " + name);
}

string Function(const string& name, const string& body) {
  return ".text\n.global " + name + "\n.type " + name + ", %function\n" + name +
         ":\n" + body + "\n.size " + name + ", .-" + name + "\n";
}

void Assemble(const string& name, const string& program, bool big = false,
              const string& architecture = "armv8-a") {
  Write(name + ".S", program);
  std::vector<string> args{"ccache", "aarch64-linux-gnu-gcc"};
  if (big) args.push_back("-mbig-endian");
  args.insert(args.end(), {"-Wa,-march=" + architecture, "-c", name + ".S", "-o", name + ".o"});
  RunChecked(args);
}

Json Export(const string& cli, const string& image, const string& output, int expected,
            const string& profile = {}) {
  std::vector<string> args{cli, "d", "--json", image, "-o", output, "--require-complete"};
  if (!profile.empty()) args.insert(args.end(), {"--target-profile", profile});
  const auto report = Json::parse(RunChecked(args, expected));
  const auto bytes = Read(fs::path(output) / "manifest.json");
  auto manifest = Json::parse(bytes);
  Require(bytes == manifest.dump() + "\n", output + ": noncanonical manifest encoding");
  for (const auto& [key, value] : report.items())
    Require(manifest.at(key) == value, output + ": report mismatch at " + key);
  auto entries = std::move(manifest.at("entries"));
  Require(entries.is_array(), output + ": missing entries array");
  std::size_t written = 0;
  for (const auto& row : entries) {
    if (row.contains("source")) ++written;
    if (!row.contains("reading")) continue;
    const auto& view = row.at("reading").at("calls");
    if (!row.contains("call_summary")) {
      Require(view.is_array() && view.empty(), output + ": unexpected projected call");
      continue;
    }
    const auto& summary = row.at("call_summary").at("calls");
    Require(view.is_array() && view.size() == summary.size(), output + ": missing occurrence");
    for (std::size_t i = 0; i < summary.size(); ++i) {
      const auto& transfer = summary.at(i);
      for (const auto& [key, value] : transfer.items())
        Require(view.at(i).at(key) == value, output + ": changed transfer field " + key);
      for (const char* note : {"target_refusal", "entry_interface", "input_origins",
                               "address_operands", "pre_transfer_values", "candidate_exception_route", "callee_mapping"})
        Require(!transfer.contains(note), output + ": reading evidence leaked into summary");
    }
  }
  Require(report.at("written") == written, output + ": inconsistent source count");
  if (manifest.contains("loaded_dispatch") || manifest.contains("loaded_prefixes") ||
      manifest.contains("loaded_leaves") || manifest.contains("loaded_profile_leaves") ||
      manifest.contains("loaded_profile_bodies") || manifest.contains("loaded_profile_prefixes")) {
    const Json empty{{"loaded_dispatch", 0}, {"loaded_prefixes", 0}, {"loaded_leaves", 0},
                     {"profile_only", 0}, {"none", 0}};
    Json counts{{"strict", empty}, {"refused", empty}};
    for (const auto& row : entries) {
      const auto& proofs = row.at("semantic_verification");
      const auto bound = [&](const char* name) {
        return proofs.contains(name) && proofs.at(name).contains("binding");
      };
      const bool adapter = proofs.contains("call_boundary") &&
          proofs.at("call_boundary").contains("modular_relation") &&
          proofs.at("call_boundary").at("modular_relation").contains("binding");
      const bool prefix = bound("range_prefix") || bound("jump_prefix") || bound("unwind_prefix") ||
                          bound("instruction_prefix") || bound("state_prefix");
      const bool alternate = proofs.contains("profile_body") || proofs.contains("profile_prefix") ||
          (proofs.contains("profile_leaf") && proofs.at("profile_leaf").contains("machine_state"));
      const auto key = bound("loaded_leaf") ? "loaded_leaves" :
                       adapter || bound("state_leaf") ? "loaded_dispatch" :
                       prefix ? "loaded_prefixes" : alternate ? "profile_only" : "none";
      auto& count = counts.at(row.contains("source") ? "strict" : "refused").at(key);
      count = count.get<unsigned>() + 1;
    }
    Require(report.at("loaded_entry_coverage") == counts, output + ": " + counts.dump());
    for (auto table : {"loaded_dispatch", "loaded_prefixes", "loaded_leaves"}) {
      const auto total = counts.at("strict").at(table).get<unsigned>() + counts.at("refused").at(table).get<unsigned>();
      Require(total == (manifest.contains(table) ? manifest.at(table).at("entries").get<unsigned>() : 0u),
              output + ": inconsistent table " + table);
    }
  } else {
    Require(!report.contains("loaded_entry_coverage"), output + ": no loaded table");
  }
  return entries;
}

using Entries = std::map<string, Json>;

Entries PartialExport(const string& cli, const string& image, const string& output) {
  Entries entries;
  for (const auto& row : Export(cli, image, output, 3)) {
    entries[row.at("symbol").get<string>()] = row;
  }
  return entries;
}

string PrefixTable(const string& dir, bool loaded, unsigned count) {
  const auto manifest = Json::parse(Read(fs::path(dir)/"manifest.json"));
  Require(manifest.contains("loaded_prefixes")==loaded && !manifest.contains("loaded_dispatch"),dir);
  if (!loaded) return {};
  const auto& table = manifest.at("loaded_prefixes");
  Require(table.at("entries")==count && table.at("method")=="try_prefix" &&
          table.at("type")=="LoadedPrefixes" && table.at("requires_explicit_resume"),table.dump());
  return "using RegisterState=State;\n#include \"" + dir + "/" + table.at("path").get<string>() + "\"\n";
}

void ExceptionSelection(const string& cli, const string& compiler, const string& include) {
  for (bool slot : {false, true}) {
    const string object = slot ? "select_slot" : "select_direct";
    Assemble(object, Function("covered", R"asm(.cfi_startproc
.cfi_personality 0x1b,__gxx_personality_v0
.cfi_lsda 0x1b,.Ltable
blr x3
blr x4
blr x5
blr x6
ret
blr x7
ret
.cfi_endproc)asm") + Function("__gxx_personality_v0", "ret") +
        ".hidden __gxx_personality_v0\n.data\n.balign 8\n.Ldescriptor: .xword 0\n.Lslot: .xword .Ldescriptor\n"
        ".section .gcc_except_table,\"a\",%progbits\n.Ltable: .byte 255," +
        (slot ? "155" : "27") + R"asm(
.uleb128 .Ltypes-.Lpayload
.Lpayload: .byte 1,16,0,4,20,1,4,4,20,0,8,4,0,0,20,4,20,1
.byte 1,1,2,0
.word 0
.word )asm" + (slot ? ".Lslot" : ".Ldescriptor") + " - .\n.Ltypes:\n");
    RunChecked({"aarch64-linux-gnu-ld","-e","covered",object+".o","-o",object});
    RunChecked({"aarch64-linux-gnu-ld","-shared",object+".o","-o",object+".so"});
    for (bool loaded : {false, true}) {
      const string stem = loaded ? object+".so" : object;
      const auto rows = PartialExport(cli, stem, stem+"-out");
      const auto& row = rows.at("covered");
      const auto& boundary = row.at("reading").at("exception_boundary");
      Require(boundary.contains("selection") && !row.contains("source") &&
              row.at("semantic_verification").at("strict") == false, row.dump());
      const auto& selection = boundary.at("selection");
      Require(selection.at("address_model") == (loaded ? "rebased" : "fixed") &&
              selection.contains("type_resolver") && selection.at("sites_by_projection") == 4 && selection.at("executes_handler") == false,
              row.dump());
      const auto program = Read(fs::path(stem+"-out") / selection.at("path").get<string>());
      Write(stem+".cc", "#include \"abcd/artifact/image.h\"\n#include <cassert>\n"
            "using namespace abcd::artifact;\nconstexpr HandlerKind expected=HandlerKind::" +
            string(slot ? "kIndirect" : "kDirect") + ";\nconstexpr bool loaded=" +
            (loaded ? "true" : "false") + R"cpp(;
unsigned queries=0, reads=0;
std::optional<bool> answer;
std::optional<std::uint64_t> pointer=55;
ExceptionSelection choose(unsigned call_offset,bool from_landing=false,bool forced=false) {
  auto match = [](const ExceptionAction& action) {
    assert(action.kind==expected && action.selector==1 && action.address);
    ++queries;
    constexpr auto bias = loaded ? 0x100000ull : 0ull;
    const ExceptionTypeBinding binding{loaded, bias};
    auto descriptor=binding.Resolve(action, [&](std::uint64_t address) {
      assert(address==action.address+bias);
      ++reads;
      return pointer;
    });
    if (!descriptor) return std::optional<bool>{};
    assert(*descriptor==(expected==HandlerKind::kDirect ? action.address+bias : 55));
    return answer;
  };
)cpp" + program + R"cpp(
}
int main() {
  using enum ExceptionDecision;
  auto missing=choose(0);
  assert(missing.decision==kUnknown && missing.selector==1 && !missing.landing_offset);
  answer=false;
  auto fallback=choose(0);
  assert(fallback.decision==kCatch && fallback.selector==2 && fallback.landing_offset==20);
  answer=true;
  auto direct=choose(0);
  assert(direct.decision==kCatch && direct.selector==1 && direct.landing_offset==20);
  assert(choose(20,true).selector==1 && queries==4);
  assert(choose(0,false,true).decision==kPropagate);
  assert(choose(4).decision==kCleanup && choose(4,false,true).landing_offset==20);
  assert(choose(8).decision==kPropagate && choose(12).decision==kUnknown);
  assert(choose(1).decision==kUnknown && choose(20).decision==kUnknown);
  assert(choose(0,true).decision==kUnknown && queries==4);
  assert(reads==(expected==HandlerKind::kIndirect ? 4u : 0u));
  if (expected==HandlerKind::kIndirect) {
    pointer.reset();
    answer=false;
    assert(choose(0).decision==kUnknown && reads==5);
  }
}
)cpp");
      RunChecked({"ccache",compiler,"-std=c++20","-UNDEBUG","-I",include,"-c",stem+".cc","-o",stem+"-host.o"});
      RunChecked({compiler,stem+"-host.o","-o",stem+"-host"});
      RunChecked({"./"+stem+"-host"});
    }
  }
}

void UnwindPrefixes(const string& cli, const string& compiler) {
  Assemble("prefix", Function("protected_calls", R"asm(.cfi_startproc
.cfi_b_key_frame
.cfi_personality 0x1b,personality
.cfi_lsda 0x1b,.Ltable
blr x3
blr x4
ret
.Llanding:
blr x5
ret
.cfi_endproc)asm") + Function("personality", "ret") +
      ".hidden personality\n.section .gcc_except_table,\"a\",%progbits\n"
      ".Ltable: .byte 255,255,1,4,0,8,12,0\n");
  RunChecked({"aarch64-linux-gnu-ld","-e","protected_calls","prefix.o","-o","prefix"});
  RunChecked({"aarch64-linux-gnu-ld","-shared","prefix.o","-o","prefix.so"});
  for (bool loaded : {false,true}) {
    const string output = loaded ? "loaded-prefix" : "fixed-prefix";
    const auto rows = PartialExport(cli, loaded ? "prefix.so" : "prefix", output);
    const auto& row = rows.at("protected_calls");
    const auto& proof = row.at("semantic_verification");
    Require(!row.contains("open_adapter") && !row.contains("source") && proof.at("strict") == false &&
            !proof.contains("call_boundary") && proof.contains("unwind_prefix"), row.dump());
    const auto& prefix = proof.at("unwind_prefix");
    Require(prefix.at("handlers_verified") == false && prefix.at("global_dispatch") == false &&
            prefix.at("requests") == 2 && prefix.at("steps") == 3 &&
            prefix.contains("binding") == loaded && row.at("call_summary").at("open_control") == true &&
            row.at("reading").contains("exception_boundary"), row.dump());
    const auto body = Read(fs::path(output) / prefix.at("path").get<string>());
    Write("prefix-host.cc", "using u64=unsigned long long;\nconstexpr u64 base=" +
          row.at("va").dump() + (loaded ? "ull+0x500000000ull;\n" : "ull;\n") + R"(
struct State { u64 x3=17,x4=19,x30=0; };
struct Env {
  unsigned stop, visits=0;
  u64 image_load_bias() { return 0x500000000ull; }
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(State& s,u64 pc,u64 target) {
    if (visits>=2 || pc!=base+4*visits || s.x30!=pc+4 || target!=(visits?23:17)) throw 9;
    s.x4=23;
    if (++visits==stop) throw stop;
    return {true,pc+4};
  }
  void redirect(State&,u64,u64) { throw 8; }
  void return_to(State&,u64 pc) { if (visits++!=2 || pc!=base+8) throw 7; }
};
void run(State& s,Env& env) {
)" + body + R"(
}
)" + PrefixTable(output,loaded,1) + R"(
template<class Environment>
int check() {
  for (unsigned stop=1;stop<=3;++stop) {
    State s;
    Environment env{};
    env.stop=stop;
    try {
      if constexpr (requires { env.try_prefix(s,base); }) {
        if (!env.try_prefix(s,base)) return 3;
      } else run(s,env);
      if (stop!=3 || env.visits!=3) return 1;
    }
    catch (unsigned thrown) {
      if (thrown!=stop || env.visits!=stop || s.x4!=23 || s.x30!=base+4*stop) return 2;
    }
  }
  return 0;
}
int main() {
  if (int result=check<Env>()) return result;
)" + (loaded ? "  return check<LoadedPrefixes<Env>>();\n" : "") + "}\n");
    RunChecked({"ccache",compiler,"-std=c++20","-c","prefix-host.cc","-o","prefix-host.o"});
    RunChecked({compiler,"prefix-host.o","-o","prefix-host"});
    RunChecked({"./prefix-host"});
  }
}

void MixedServiceEvents(const string& cli, const string& compiler) {
  Assemble("mixed_service", Function("mixed", "svc #37\nblr x3\nsvc #51\nret") +
                            Function("unsupported", "svc #37\nblr x3\nhvc #1\nret"));
  RunChecked({"aarch64-linux-gnu-ld", "-e", "mixed", "mixed_service.o", "-o", "mixed_service"});
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "mixed_service.o", "-o", "mixed_service.so"});
  for (const bool rebased : {false, true}) {
    const string output = rebased ? "mixed-loaded" : "mixed-out";
    const auto rows = PartialExport(cli, rebased ? "mixed_service.so" : "mixed_service", output);
    Require(!rows.at("unsupported").contains("open_adapter"), "unverified hypervisor event");
    const auto& row = rows.at("mixed");
    Require(row.contains("open_adapter"), row.dump());
    const auto& adapter = row.at("open_adapter");
    const auto& proof = row.at("semantic_verification").at("call_boundary").at("modular_relation");
    Require(adapter.at("supervisor_protocol").at("sites") == 2 && proof.at("requests") == 1 &&
            proof.at("supervisor_sites") == 2 && proof.at("global_dispatch") == false, row.dump());
    Require(proof.contains("binding") == rebased, proof.dump());
    if (rebased) {
      const auto& binding = proof.at("binding");
      Require(binding.at("extent_bytes") == 16 && binding.at("linked_entry") == row.at("va") &&
              binding.at("maximum_bias") == UINT64_MAX - row.at("va").get<std::uint64_t>() - 16,
              binding.dump());
    }
    const auto body = Read(fs::path(output) / adapter.at("path").get<string>());
    Write("mixed-host.cc", "using u64=unsigned long long; using u32=unsigned;\n"
          "constexpr u64 linked=" + row.at("va").dump() + "ull;\n"
          "constexpr bool rebased=" + (rebased ? "true" : "false") + ";\n" + R"(
struct State { u64 x3=1, x30=5; };
struct Env {
  struct Reply { bool resumed; u64 destination; };
  unsigned mode;
  u64 bias, base;
  unsigned events=0, queries=0;
  u64 image_load_bias() { ++queries; return bias; }
  Reply supervisor_with_resume(State& s, u64 pc, unsigned immediate) {
    if (events==0 && pc==base && immediate==37 && s.x30==5) s.x3=55;
    else if (events!=2 || pc!=base+8 || immediate!=51 || s.x30!=99) throw 1;
    ++events;
    if (mode==1 && events==1) return {false,0};
    if (mode==2 && events==3) throw 2;
    if ((mode==3 && events==1) || (mode==4 && events==3)) return {true,123};
    return {true,pc+4};
  }
  Reply call_with_resume(State& s, u64 pc, u64 target) {
    if (events++!=1 || pc!=base+4 || target!=55 || s.x30!=base+8) throw 3;
    s.x30=99;
    return {true,pc+4};
  }
  void redirect(State&,u64 pc,u64 target) {
    if (target!=123 || pc!=(mode==3 ? base : base+8)) throw 4;
    events+=10;
  }
  void return_to(State&,u64 target) {
    if (events++!=3 || target!=99) throw 5;
  }
};
void run(State& s, Env& env) {
)" + body + R"(
}
int main() {
  constexpr unsigned expected[]={4,1,3,11,13};
  constexpr u64 offsets[]={0,0x300000000ull,(~0ull-linked-16)&~3ull};
  for (u64 bias : offsets) {
    if (!rebased && bias) continue;
    for (unsigned mode=0;mode<5;++mode) {
      State s;
      Env env{mode,bias,linked+bias};
      try { run(s,env); if (mode==2) return 1; }
      catch (int code) { if (mode!=2 || code!=2) return 2; }
      if (env.events!=expected[mode] || env.queries!=unsigned(rebased)) return 3;
    }
  }
}
)");
    RunChecked({"ccache",compiler,"-std=c++20","-c","mixed-host.cc","-o","mixed-host.o"});
    RunChecked({compiler,"mixed-host.o","-o","mixed-host"});
    RunChecked({"./mixed-host"});
  }
}

void FoldedRegisterTransfers(const string& cli, const string& compiler) {
  Assemble("transfers", Function("transfer",
      "blr x3\nand x4,x4,x4\norr w5,w5,w5\neor x6,x4,xzr,ror #39\n"
      "add x7,x6,wzr,sxtb #4\nmsub x8,xzr,x5,x7\nlsrv x9,x8,xzr\nblr x9"));
  RunChecked({"aarch64-linux-gnu-ld","-shared","transfers.o","-o","transfers.so"});
  const auto rows = PartialExport(cli, "transfers.so", "transferred");
  const auto& row = rows.at("transfer");
  const auto& proof = row.at("semantic_verification").at("range_prefix");
  Require(proof.at("requests")==2 && proof.at("steps")==8, row.dump());
  const auto body = Read(fs::path("transferred") / proof.at("path").get<string>());
  Write("transfers.cc", "using u64=unsigned long long; using u32=unsigned;\n"
        "constexpr u64 base=4096+" + row.at("va").dump() + "ull;\n" + R"(
struct State { u64 x3=17,x4=0,x5=0,x6=0,x7=0,x8=0,x9=0,x30=0; };
struct Env {
  u64 input;
  bool resume;
  unsigned calls=0;
  u64 image_load_bias() { return 4096; }
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(State& s,u64 pc,u64 target) {
    if (s.x30!=pc+4) throw 1;
    if (++calls==1) {
      if (pc!=base || target!=17) throw 2;
      s.x4=s.x5=input;
      return {resume,pc+4};
    }
    if (calls!=2 || pc!=base+28 || target!=input || s.x4!=input ||
        s.x5!=u32(input) || s.x6!=input || s.x7!=input || s.x8!=input) throw 3;
    return {false,0};
  }
  void redirect(State&,u64,u64) { throw 4; }
};
void run(State& s,Env& env) {
)" + body + R"(
}
int main() {
  constexpr u64 inputs[]{0,1,0x8000000000000000ull,0x76543210fedcba98ull,~0ull};
  for (auto input : inputs) for (unsigned mode=0;mode<2;++mode) {
    State s;
    Env env{input,bool(mode)};
    run(s,env);
    if (env.calls!=1+mode || (!mode && (s.x5!=input || s.x9))) return 1;
  }
}
)");
  RunChecked({"ccache",compiler,"-std=c++20","-O2","-c","transfers.cc","-o","transfers-host.o"});
  RunChecked({compiler,"transfers-host.o","-o","transfers-host"});
  RunChecked({"./transfers-host"});
}

void OpenDivergence(const string& cli, const string& compiler) {
  Assemble("diverge", Function("spin", "cbz x1,2f\nblr x3\n1: b 1b\n2: blr x3") +
                      Function("chain", "cbz x1,2f\nblr x3\n1: nop\nb 1b\n2: blr x3"));
  RunChecked({"aarch64-linux-gnu-ld","-shared","diverge.o","-o","diverge.so"});
  const auto rows = PartialExport(cli, "diverge.so", "divergent");
  string code = R"(
using u64=unsigned long long;
struct State { u64 x1,x3=33,x30=0; };
struct Env {
  u64 pc;
  bool resume;
  unsigned calls=0, redirects=0;
  u64 image_load_bias() { return 4096; }
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(State& s,u64 at,u64 target) {
    if (++calls!=1 || at!=pc || target!=33 || s.x30!=pc+4) throw 1;
    return {resume,s.x1 ? 99 : pc+4};
  }
  void redirect(State& s,u64 at,u64 target) {
    if (++redirects!=1 || at!=pc || target!=(s.x1 ? 99 : pc+4)) throw 2;
  }
};
)";
  for (const string name : {"spin","chain"}) {
    const auto& row = rows.at(name);
    const auto& proof = row.at("semantic_verification").at("range_prefix");
    const auto body = Read(fs::path("divergent")/proof.at("path").get<string>());
    Require(proof.at("requests")==2 && proof.at("steps")== (name=="spin" ? 4 : 5) &&
            body.find("volatile unsigned progress")!=string::npos,row.dump());
    code += "constexpr u64 " + name + "_va=" + row.at("va").dump() + "ull;\n";
    code += "void " + name + "(State& s,Env& env){\n" + body + "}\n";
  }
  // Never enter the divergent continuation in the test process.
  Write("diverge.cc",code + R"(
int main() {
  for (unsigned i=0;i<8;++i) {
    State s{i&1u};
    Env env{4096+(i&2 ? chain_va : spin_va)+(s.x1 ? 4 : (i&2 ? 16 : 12)),bool(i&4)};
    (i&2 ? chain : spin)(s,env);
    if (env.calls!=1 || env.redirects!=unsigned(env.resume)) return 1;
  }
}
)");
  RunChecked({"ccache",compiler,"-std=c++20","-O2","-c","diverge.cc","-o","diverge-host.o"});
  RunChecked({compiler,"diverge-host.o","-o","diverge-host"});
  RunChecked({"./diverge-host"});
}

void ServiceHandoffs(const string& cli, const string& compiler) {
  Assemble("service_cuts", Function("call_end", "svc #17\nblr x30") +
                           Function("service_end", "blr x30\nsvc #17") +
                           Function("jump_end", "svc #17\nblr x30\nbr x7") +
                           Function("other_service", "hvc #17\nblr x30"));
  RunChecked({"aarch64-linux-gnu-ld","-e","call_end","service_cuts.o","-o","service_cuts"});
  RunChecked({"aarch64-linux-gnu-ld","-shared","service_cuts.o","-o","service_cuts.so"});
  for (bool loaded : {false, true}) {
    const string output = loaded ? "service-cuts-loaded" : "service-cuts-fixed";
    const auto rows = PartialExport(cli, loaded ? "service_cuts.so" : "service_cuts", output);
    Require(!rows.at("other_service").at("semantic_verification").contains("range_prefix"),
            rows.at("other_service").dump());
    string code = "using u64=unsigned long long; using u32=unsigned;\n";
    code += string("constexpr bool loaded=") + (loaded ? "true" : "false") + ";\n";
    code += R"(
struct State { u64 x7=0,x30=43; };
struct Env {
  unsigned kind,mode;
  u64 base,bias;
  unsigned visits=0,reads=0,redirects=0,jumps=0,queries=0;
  Env(unsigned k,unsigned m,u64 b,u64 slide):kind(k),mode(m),base(b),bias(slide){}
  struct Destination {
    Env& env;
    u64 target;
    operator u64() const { ++env.reads; return target; }
  };
  struct Reply { bool resumed; Destination destination; };
  u64 image_load_bias() { ++queries; return bias; }
  Reply reply(u64 pc) {
    if (visits>=2 || pc!=base+4*visits) throw 1;
    ++visits;
    if (mode==visits+4) throw 9;
    return {mode!=visits,{*this,mode==visits+2 ? 59 : pc+4}};
  }
  Reply supervisor_with_resume(State& s,u64 pc,unsigned immediate) {
    if (visits!=(kind==1) || immediate!=17 || s.x30!=(kind==1 ? 71 : 43)) throw 2;
    s.x30=89;
    return reply(pc);
  }
  Reply call_with_resume(State& s,u64 pc,u64 target) {
    if (visits!=(kind!=1) || target!=(kind==1 ? 43 : 89) || s.x30!=pc+4) throw 3;
    s.x7=77;
    s.x30=71;
    return reply(pc);
  }
  void redirect(State& s,u64 pc,u64 target) {
    if (++redirects!=1 || pc!=base+4*(visits-1) || target!=(mode ? 59 : base+8) ||
        s.x30!=((kind==1)==(visits==2) ? 89 : 71)) throw 4;
  }
  void before_jump(State& s,u64 pc,u64 target) {
    if (kind!=2 || mode || ++jumps!=1 || pc!=base+8 || target!=77 || s.x30!=71) throw 5;
  }
};
)";
    for (const string name : {"call_end","service_end","jump_end"}) {
      const auto& row = rows.at(name);
      const bool jump = name == "jump_end";
      const auto& proof = row.at("semantic_verification").at(jump ? "jump_prefix" : "range_prefix");
      const auto& requires_list = proof.at("requires");
      const unsigned bytes = jump ? 12 : 8;
      Require(!row.contains("open_adapter") && !row.contains("source") &&
              proof.at("requests")==1 && proof.at("supervisor_sites")==1 &&
              proof.at("steps")==bytes/4 && proof.at("global_dispatch")==false &&
              proof.value("terminal_supervisor",false)==(name=="service_end") &&
              std::ranges::count(requires_list,"supervisor_with_resume")==1 &&
              std::ranges::count(requires_list,"call_with_resume")==1 &&
              (jump ? proof.at("register_exits")==1 : proof.at("resume_offset")==bytes),row.dump());
      Require(proof.contains("binding")==loaded,row.dump());
      if (loaded) Require(proof.at("binding").at("maximum_bias")==
                          UINT64_MAX-row.at("va").get<std::uint64_t>()-bytes,row.dump());
      code += "constexpr u64 " + name + "_va=" + row.at("va").dump() + "ull;\n";
      code += "void " + name + "(State& s,Env& env){\n" +
              Read(fs::path(output)/proof.at("path").get<string>()) + "}\n";
    }
    code += PrefixTable(output,loaded,3);
    code += R"(
template<class Environment>
int check() {
  constexpr u64 linked[]{call_end_va,service_end_va,jump_end_va};
  void (*run[])(State&,Env&)={call_end,service_end,jump_end};
  for (unsigned kind=0;kind<3;++kind) {
    const u64 biases[]{0,0x300000000ull,(~0ull-linked[kind]-(kind==2?12:8))&~3ull};
    for (u64 bias : biases) {
      if (!loaded && bias) continue;
      for (unsigned mode=0;mode<7;++mode) {
        State s;
        Environment env{kind,mode,linked[kind]+bias,bias};
        try {
          if constexpr (requires { env.try_prefix(s,env.base); }) {
            if (env.try_prefix(s,env.base+4) || !env.try_prefix(s,env.base)) return 4;
          } else run[kind](s,env);
          if (mode>=5) return 1;
        }
        catch (int error) { if (error!=9 || mode<5) return 2; }
        const unsigned visits=mode%2 ? 1 : 2;
        if (env.visits!=visits || env.reads!=visits-(mode==1 || mode==2 || mode>=5) ||
            env.queries!=unsigned(loaded) || env.jumps!=(kind==2 && !mode) ||
            env.redirects!=(mode==3 || mode==4 || (!mode && kind!=2))) return 3;
      }
    }
  }
  return 0;
}
int main() {
  if (int result=check<Env>()) return result;
)";
    if (loaded) code += R"(
  for (u64 bias : {1ull,~3ull-call_end_va}) {
    State s;
    LoadedPrefixes<Env> env{0,0,call_end_va+bias,bias};
    if (env.try_prefix(s,env.base) || env.visits || env.reads || s.x30!=43 || env.queries!=1)return 5;
  }
  return check<LoadedPrefixes<Env>>();
)";
    Write("service-cuts.cc", "#include <initializer_list>\n" + code + "}\n");
    RunChecked({"ccache",compiler,"-std=c++20","-c","service-cuts.cc","-o","service-cuts.o"});
    RunChecked({compiler,"service-cuts.o","-o","service-cuts"});
    RunChecked({"./service-cuts"});
  }
}

void StructureEvents(const string& cli, const string& compiler, const string& include) {
  Assemble("groups", Function("probe", "blr x3\nld2 {v31.2s,v0.2s},[x1],#16\ndmb ishld\n"
                                      "yield\nsev\nsevl\nhint #6\nhint #20\ndsb ishld\nisb\n"
                                      "st2 {v31.2s,v0.2s},[x2],#16\nins v0.s[1],v31.s[0]\n"
                                      "umov w0,v0.s[1]\ncnt v2.8b,v31.8b\n"
                                      "prfm pldl1keep,[x2,#24]\nprfum pstl1keep,[x1,#-1]\n"
                                      "smax v3.2s,v31.2s,v0.2s\numaxp v3.2s,v3.2s,v31.2s\n"
                                      "mvn v4.8b,v3.8b\nmov s5,v4.s[1]\n"
                                      "tbl v6.8b,{v31.16b,v0.16b},v6.8b\n"
                                      "tbx v7.8b,{v31.16b,v0.16b},v7.8b\nret"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "groups.o", "-o", "groups.so"});
  const auto entries = Export(cli, "groups.so", "groups-out", 3);
  const auto& row = entries.at(0);
  const auto& boundary = row.at("semantic_verification").at("call_boundary");
  const auto& exits = boundary.at("local_exits");
  Require(boundary.contains("terminal_fault_relation") && exits.at("data_barriers") == 1 &&
          exits.at("execution_hints") == 3 && exits.at("other_barriers") == 4 &&
          exits.at("ordered_fault_steps") == 8 && exits.at("nonempty_store_prefixes") == 3 &&
          exits.at("vector_access_sites") == 11 && exits.at("prefetch_sites") == 2, boundary.dump());
  for (auto key : {"adapter_relation", "terminal_fault_relation"}) {
    const auto& required = boundary.at(key).at("requires");
    Require(std::ranges::count(required, "same_scheduling_and_event_delivery_each_visit") == 1 &&
            std::ranges::count(required, "same_barrier_effects_completion_and_interleaving") == 1,
            boundary.dump());
  }
  const auto body = Read(fs::path("groups-out") / row.at("open_adapter").at("path").get<string>());
  Write("groups.cc", "#include \"abcd/native/vector.h\"\nusing u64=unsigned long long; using u32=unsigned;\n"
        "constexpr u64 base = 0x300000000ull + " + row.at("va").dump() + "ull;\n" + R"(
enum class BarrierDomain { InnerShareable };
enum class BarrierAccess { Reads };
struct State {
  u64 x0=77,x1=0,x2=0,x3=99,x30=0;
  std::array<u64,2> vectors[32]{};
  unsigned stop=0, done=0, barriers=0, hints=0;
  void prefetch(u64 at, unsigned hint) {
    if (done!=8 || hints>1 || at!=(hints?47:104) || hint!=(hints?16:0)) throw 10;
    ++hints;
  }
  void data_memory_barrier(BarrierDomain, BarrierAccess) {
    if (done!=4 || x1!=48 || barriers++) throw 1;
  }
  void event(unsigned ordinal) {
    if (done!=4 || x1!=48 || barriers++!=ordinal) throw 11;
  }
  void yield_hint() { event(1); }
  void send_event() { event(2); }
  void send_local_event() { event(3); }
  void data_gathering_hint() { event(4); }
  void consumption_of_speculative_data_barrier() { event(5); }
  void data_sync_barrier(BarrierDomain, BarrierAccess) { event(6); }
  void instruction_sync_barrier() { event(7); }
  template<unsigned bits> u64 load_le(u64 address,bool stack,bool tagged) {
    static_assert(bits==32);
    if (address!=32+4*done || done>=4 || stack || !tagged || barriers) throw 2;
    if (done==stop) throw stop;
    return ++done;
  }
  template<unsigned bits> void store_le(u64 address,u64 value,bool stack,bool tagged) {
    static_assert(bits==32);
    if (address!=64+4*(done-4) || done<4 || stack || !tagged || barriers!=8 ||
        value!=done-3 || x2!=64) throw 3;
    if (done==stop) throw stop;
    ++done;
  }
};
struct Env {
  unsigned visits=0, sites=0;
  bool returned=false;
  u64 image_load_bias() { return 0x300000000ull; }
  bool call(State& s,u64 pc,u64 target) {
    if (pc!=base || target!=99) throw 4;
    s.x1=32; s.x2=64; s.vectors[31]={7,8}; s.vectors[0]={9,10};
    s.vectors[6]=s.vectors[7]={0x0f1fff2014041000ull,~0ull};
    return true;
  }
  void check_vector_access(const State&,u64 pc) {
    constexpr unsigned offsets[]{4,40,44,48,52,64,68,72,76,80,84};
    if (visits>=11 || pc!=base+offsets[visits++]) throw 5;
  }
  void observe_memory_site(u64 pc,unsigned count) {
    if (sites>=2 || pc!=base+4+36*sites++ || count!=4 || visits!=sites) throw 6;
  }
  void return_to(State&,u64 pc) { if (pc!=base+4) throw 7; returned=true; }
};
void run(State& s,Env& env) {
)" + body + R"(
}
int main() {
  for (unsigned stop=0;stop<=8;++stop) {
    State s;
    Env env;
    s.stop=stop;
    try {
      run(s,env);
      if (s.hints!=2 || s.vectors[3][0]!=0x300000003ull || s.vectors[3][1] ||
          s.vectors[4][0]!=~0x300000003ull || s.vectors[5][0]!=0xfffffffcu || s.vectors[5][1]) return 5;
      if (s.vectors[6][0]!=0x01030201ull || s.vectors[6][1] ||
          s.vectors[7][0]!=0xff2001030201ull || s.vectors[7][1]) return 6;
      if (stop!=8 || !env.returned || env.visits!=11 || s.done!=8 || s.x0!=1 ||
          s.x2!=80 || s.vectors[2][0]!=0x200000001ull || s.vectors[2][1]) return 1;
    } catch (unsigned position) {
      if (position!=stop || stop==8 || s.done!=stop || s.x2!=64 || env.returned || s.x0!=77) return 2;
      if (stop<4) {
        if (s.x1!=32 || s.barriers || s.vectors[31][0]!=7 || s.vectors[31][1]!=8 ||
            s.vectors[0][0]!=9 || s.vectors[0][1]!=10) return 3;
      } else if (s.x1!=48 || s.vectors[31][0]!=0x300000001ull || s.vectors[31][1] ||
                 s.vectors[0][0]!=0x400000002ull || s.vectors[0][1]) return 4;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "groups.cc", "-o", "groups-host.o"});
  RunChecked({compiler, "groups-host.o", "-o", "groups-host"});
  RunChecked({"./groups-host"});
}

void PackedWordEvents(const string& cli, const string& compiler) {
  for (bool big : {false, true}) {
    const string stem = big ? "words-big" : "words-little";
    Assemble(stem, Function("blend", "ldr d0,[x1]\nldr d1,[x2]\nsub v3.2s,v0.2s,v1.2s\n"
                                     "and v1.8b,v1.8b,v0.8b\nins v3.s[0],v1.s[1]\nstr d3,[x0]\nret"), big);
    const auto entries = Export(cli, stem + ".o", stem, 0);
    const auto& row = entries.at(0);
    const auto source = Read(fs::path(stem) / row.at("source").get<string>());
    Require(source.find("u64(high_and4) | (u64(high_difference3) << 32)") != string::npos, source);
    string host = R"cpp(
#include <array>
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState {
  u64 x0=0, x1=8, x2=16, output=0;
  std::array<u64,2> vectors[4]{{11,12},{21,22},{31,32},{41,42}};
  unsigned visits=0, stop;
  void visit(u64 address, bool stack, bool tagged) {
    if (stack || !tagged || address != (visits==0 ? 8 : visits==1 ? 16 : 0)) throw 4;
    if (visits++ == stop) throw stop;
  }
  template<unsigned Bits> u64 load_ORDER(u64 address, bool stack, bool tagged) {
    static_assert(Bits==64);
    visit(address,stack,tagged);
    return address==8 ? 0x300000000ull : 0x700000001ull;
  }
  template<unsigned Bits> void store_ORDER(u64 address,u64 value,bool stack,bool tagged) {
    static_assert(Bits==64);
    visit(address,stack,tagged);
    output=value;
  }
};
)cpp";
    while (host.find("_ORDER") != string::npos) host.replace(host.find("_ORDER"), 6, big ? "_be" : "_le");
    host += source + "\nint main() { auto run = " + row.at("id").get<string>() + ";\n";
    host += R"cpp(
  for (unsigned stop=0; stop<=3; ++stop) {
    RegisterState s;
    s.stop=stop;
    try { run(s); if (stop!=3 || s.visits!=3 || s.output!=0xfffffffc00000003ull) return 1; }
    catch (unsigned event) { if (event!=stop || s.visits!=stop+1 || s.output) return 2; }
    if (s.vectors[0][0]!=(stop ? 0x300000000ull : 11) || s.vectors[0][1]!=(stop ? 0 : 12)) return 3;
    if (s.vectors[1][0]!=(stop>=2 ? 0x300000000ull : 21) || s.vectors[1][1]!=(stop>=2 ? 0 : 22)) return 4;
    if (s.vectors[3][0]!=(stop>=2 ? 0xfffffffc00000003ull : 41) || s.vectors[3][1]!=(stop>=2 ? 0 : 42)) return 5;
  }
}
)cpp";
    Write("packed.cc", host);
    RunChecked({"ccache", compiler, "-std=c++20", "-c", "packed.cc", "-o", "packed.o"});
    RunChecked({compiler, "packed.o", "-o", "packed-host"});
    RunChecked({"./packed-host"});
  }
}

void StackArithmeticEvents(const string& cli, const string& compiler) {
  Assemble("stack_events", Function("probe",
      "sub sp,sp,w1,uxtw #4\nadd x2,sp,w4,sxtw #2\nblr x3\n"
      "add w5,wsp,w1,uxtb #1\nsub wsp,wsp,#32\nmov x7,sp\nadd sp,x6,xzr\n"
      "cmp sp,w4,sxtw #2\nadd sp,sp,x1,lsl #4\nblr x3\n"
      "ubfm w1,w6,#0,#31\nbfm w2,w2,#0,#9\nbfm x6,x6,#0,#11\n"
      "sbfm x4,x6,#0,#63\ncsinv x5,x4,x1,al\ncsel w7,w2,w2,ne\nret") +
      Function("handoff", "sub sp,sp,x2,lsl #4\nadd x0,sp,x2,lsl #3\nbfm x0,x0,#0,#9\n"
                          "ubfm w2,w0,#0,#31\nblr x3"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "stack_events.o", "-o", "stack_events.so"});
  const auto entries = Export(cli, "stack_events.so", "stack-out", 3);
  const auto& probe = entries.at(0);
  const auto& boundary = probe.at("semantic_verification").at("call_boundary");
  Require(boundary.at("sites") == 2 && boundary.contains("modular_relation") &&
          !probe.contains("source"), probe.dump());
  const auto& partial = entries.at(1);
  const auto& prefix = partial.at("semantic_verification").at("range_prefix");
  Require(partial.at("refused") == "fallthrough_outside" && !partial.contains("source") &&
          prefix.at("resume_offset") == 20 && prefix.at("steps") == 5, partial.dump());
  const auto body = Read(fs::path("stack-out") / probe.at("open_adapter").at("path").get<string>());
  Write("stack_events.cc", "using u64=unsigned long long; using u32=unsigned;\n"
        "constexpr u64 base=0x100000000ull+" + probe.at("va").dump() + R"(ull;
struct State {
  u64 sp=0x100000100ull,x1=0x100000003ull,x2=0,x3=37,x4=0xfffffffeu,x5=0,x6=0,x7=0,x30=0;
  bool compared=false;
};
void sub_flags(State& s,u64 a,u64 b) {
  if(a!=0x200000080ull || b!=~11ull) throw 1;
  s.compared=true;
}
struct Env {
  unsigned calls=0;
  bool returned=false;
  u64 image_load_bias() const { return 0x100000000ull; }
  bool call(State& s,u64 pc,u64 target) {
    if(target!=37 || s.x30!=pc+4) throw 2;
    if(++calls==1) {
      if(pc!=base+8 || s.sp!=0x1000000d0ull || s.x2!=s.sp-8) throw 3;
      s.sp=0x1fffffff0ull; s.x1=0x109; s.x4=0xfffffffdu; s.x6=0x200000080ull;
    } else if(calls!=2 || pc!=base+36 || s.sp!=0x200001110ull || s.x5!=2 ||
              s.x7!=0xffffffd0ull || !s.compared) throw 4;
    if(calls==2) { s.x2=0xfeedface76543210ull; s.x6=0x80000000abcdef01ull; }
    return true;
  }
  void return_to(State&,u64 pc) {
    if(pc!=base+40) throw 5;
    returned=true;
  }
};
void run(State& s,Env& env) {
)" + body + R"(
}
int main() {
  State s;
  Env env;
  run(s,env);
  return !env.returned || env.calls!=2 || s.x1!=0xabcdef01 || s.x2!=0x76543210 ||
         s.x6!=0x80000000abcdef01ull || s.x4!=s.x6 || s.x5!=s.x6 || s.x7!=s.x2;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "stack_events.cc", "-o", "stack-host.o"});
  RunChecked({compiler, "stack-host.o", "-o", "stack-host"});
  RunChecked({"./stack-host"});
}

void PairAndRootEvents(const string& cli, const string& compiler, const string& include) {
  Assemble("lanes", Function("probe", "blr x3\nand sp,x1,#-16\nuaddlp v1.4h,v0.8b\n"
                                      "eor wsp,w1,#0xff\nsadalp v0.8h,v0.16b\n"
                                      "cmge d2,d0,#0\ncmle v3.4h,v0.4h,#0\n"
                                      "fsqrt v4.2d,v4.2d\nfsqrt v5.2s,v5.2s\nret"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "lanes.o", "-o", "lanes.so"});
  const auto entries = Export(cli, "lanes.so", "lanes-out", 3);
  const auto& row = entries.at(0);
  const auto& proof = row.at("semantic_verification").at("call_boundary");
  const auto& exits = proof.at("local_exits");
  Require(exits.at("floating_sites") == 2 && exits.at("packed_floating_sites") == 2 &&
          exits.at("vector_access_sites") == 6 && exits.at("unresolved_instructions") == 0 &&
          std::ranges::count(proof.at("terminal_fault_relation").at("requires"),
              "same_low_to_high_fp_lane_traps_before_vector_commit") == 1, proof.dump());
  const auto body = Read(fs::path("lanes-out") / row.at("open_adapter").at("path").get<string>());
  Write("lanes.cc", "#include \"abcd/native/vector.h\"\n#include \"abcd/arm64/floating.h\"\n"
        "using u64=unsigned long long; using u32=unsigned;\n"
        "constexpr u64 base=0x200000000ull+" + row.at("va").dump() + "ull;\n" + R"(
struct State {
  u64 x1=0,x3=53,x30=0,sp=0;
  std::array<u64,2> vectors[32]{};
  unsigned fpcr=256,fpsr=0;
  void fp_trap(unsigned bit) { throw bit; }
};
struct Env {
  unsigned mode,sites=0;
  bool returned=false;
  u64 image_load_bias() { return 0x200000000ull; }
  bool call(State& s,u64 pc,u64 target) {
    if (pc!=base || target!=53) throw 1;
    s.x1=0x10000123full;
    s.vectors[0]=s.vectors[1]=s.vectors[2]={~0ull,~0ull};
    s.vectors[3][1]=1;
    s.vectors[4]={0x4010000000000000ull,mode==1 ? 0xbff0000000000000ull : 0x4022000000000000ull};
    s.vectors[5]={0x8000000041800000ull,~0ull};
    return true;
  }
  void check_vector_access(const State& s,u64 pc) {
    constexpr unsigned offsets[]{8,16,20,24,28,32};
    if (sites>=6 || pc!=base+offsets[sites] || s.sp!=(sites ? 0x12c0ull : 0x100001230ull)) throw 2;
    if (++sites==2 && mode==2) throw 64u;
  }
  void return_to(State&,u64 pc) {
    if (pc!=base+4) throw 3;
    returned=true;
  }
};
void run(State& s, Env& env) {
)" + body + R"(
}
int main() {
  for (unsigned mode=0;mode<3;++mode) {
    State s;
    Env env{mode};
    try {
      run(s,env);
      if (mode || !env.returned || env.sites!=6 || s.fpsr ||
          s.vectors[4][0]!=0x4000000000000000ull || s.vectors[4][1]!=0x4008000000000000ull ||
          s.vectors[5][0]!=0x8000000040800000ull || s.vectors[5][1]) return 1;
    } catch (unsigned bit) {
      if (!mode || env.returned || s.vectors[5][1]!=~0ull) return 2;
      if (mode==2) {
        if (bit!=64 || env.sites!=2 || s.vectors[0][0]!=~0ull || s.vectors[0][1]!=~0ull) return 3;
        continue;
      }
      if (bit!=1 || env.sites!=5 || s.vectors[4][0]!=0x4010000000000000ull ||
          s.vectors[4][1]!=0xbff0000000000000ull) return 4;
    }
    if (s.vectors[0][0]!=0xfffdfffdfffdfffdull || s.vectors[0][1]!=s.vectors[0][0] ||
        s.vectors[1][0]!=0x01fe01fe01fe01feull || s.vectors[1][1] ||
        s.vectors[2][0] || s.vectors[2][1] || s.vectors[3][0]!=~0ull || s.vectors[3][1]) return 5;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "lanes.cc", "-o", "lanes-host.o"});
  RunChecked({compiler, "lanes-host.o", "-o", "lanes-host"});
  RunChecked({"./lanes-host"});
}

void FloatingEvents(const string& cli, const string& compiler, const string& include) {
  Assemble("float_events", Function("probe", "blr x3\nfmul v0.4s,v0.4s,v0.s[1]\n"
                                            "ucvtf v8.2d,v8.2d\nfmul v8.2d,v8.2d,v8.2d\n"
                                            "fcvtn v8.2s,v8.2d\nfcvtl v8.2d,v8.2s\nscvtf s1,w0\nfcvt d2,s1\n"
                                            "fdiv d4,d2,d5\nfcmpe d4,d6\nfcsel d3,d4,d5,eq\n"
                                            "fccmpe d4,d7,#4,ne\nfcvtzs x0,d4\n"
                                            "fcmgt v9.4s,v0.4s,#0.0\nfcmeq v10.4s,v0.4s,v0.4s\n"
                                            "fmadd s11,s11,s12,s13\nfmsub d14,d5,d5,d5\n"
                                            "fnmadd d15,d5,d5,d5\nfnmsub d16,d5,d5,d5\n"
                                            "fmla v17.4s,v17.4s,v17.s[1]\nfmls v18.2d,v5.2d,v5.2d\n"
                                            "fabd v19.4s,v19.4s,v0.4s\nfmulx d20,d5,d5\n"
                                            "frecps s21,s0,s0\nfrsqrts v22.2d,v5.2d,v5.2d\n"
                                            "fminnm v23.2s,v0.2s,v17.2s\nfaddp v24.4s,v0.4s,v24.4s\n"
                                            "faddp d25,v8.2d\nfmaxv s26,v26.4s\n"
                                            "fminnmp v27.2s,v24.2s,v0.2s\n"
                                            "bic v28.8h,#0xf0,lsl #8\norr v28.2s,#0x81,lsl #16\n"
                                            "scvtf v29.4s,v29.4s,#2\nfcvtzs v30.4s,v30.4s,#1\n"
                                            "ucvtf d31,d31,#64\n"
                                            "fmul s12,s0,v12.s[3]\nfmulx d13,d5,v8.d[1]\n"
                                            "fmulx v7.2d,v6.2d,v12.d[1]\n"
                                            "fcvt h2,d5\nfcvt s6,h2\nfcvt h6,s6\nfcvt d2,h6\nret") +
                              Function("partial", "fmadd d5,d2,d7,d3\nfmls v0.4s,v1.4s,v2.s[3]\n"
                                                  "faddp s3,v0.2s\nblr x4"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "float_events.o", "-o", "float_events.so"});
  const auto entries = Export(cli, "float_events.so", "float-out", 3);
  const auto& partial = entries.at(1);
  const auto& prefix = partial.at("semantic_verification").at("range_prefix");
  Require(partial.at("refused") == "fallthrough_outside" && !partial.contains("source") &&
          !partial.contains("open_adapter") && prefix.at("resume_offset") == 16 &&
          !prefix.at("global_dispatch").get<bool>() && prefix.at("vector_access_sites") == 3 &&
          prefix.at("floating_sites") == 3 && prefix.at("packed_floating_sites") == 2 &&
          std::ranges::count(prefix.at("requires"), "same_terminal_fp_trap_at_vector_access_pc") == 1 &&
          std::ranges::count(prefix.at("requires"), "same_low_to_high_fp_lane_traps_before_vector_commit") == 1,
          partial.dump());
  const auto& row = entries.at(0);
  const auto& boundary = row.at("semantic_verification").at("call_boundary");
  Require(boundary.at("local_exits").at("floating_sites") == 39 &&
          boundary.at("local_exits").at("packed_floating_sites") == 19 &&
          boundary.at("local_exits").at("vector_access_sites") == 41 &&
          std::ranges::count(boundary.at("terminal_fault_relation").at("requires"),
                             "same_low_to_high_fp_lane_traps_before_vector_commit") == 1 &&
          std::ranges::count(boundary.at("terminal_fault_relation").at("requires"),
                             "same_terminal_fp_trap_at_vector_access_pc") == 1, boundary.dump());
  const auto body = Read(fs::path("float-out") / row.at("open_adapter").at("path").get<string>());
  Write("float_events.cc", "#include \"abcd/native/vector.h\"\n#include \"abcd/arm64/floating.h\"\nusing u64 = unsigned long long; using u32 = unsigned;\n"
        "constexpr u64 base = 0x200000000ull + " + row.at("va").dump() + "ull;\n" + R"(
struct State {
  u64 x0=0, x3=77, x30=0;
  std::array<u64,2> vectors[32]{};
  unsigned fpcr=0, fpsr=0;
  bool n=true, z=false, c=false, v=true;
  void fp_trap(unsigned bit) { throw bit; }
};
void set_nzcv(State& s, u32 f) { s.n=f&8; s.z=f&4; s.c=f&2; s.v=f&1; }
struct Env {
  unsigned mode, sites=0;
  bool returned=false;
  u64 image_load_bias() { return 0x200000000ull; }
  bool call(State& s, u64 pc, u64 target) {
    if (pc!=base || target!=77) throw 1;
    s.x0=mode==4 ? 16777217 : 5;
    s.vectors[8]={3,5};
    // Exact product minus one is -2^-46. Rounding the product first loses it.
    s.vectors[11]={0x3f800001,17};
    s.vectors[12][0]=0x3f7ffffe;
    s.vectors[12][1]=mode==12 ? 0x7f80000100000000ull : 0x4040000000000000ull;
    s.vectors[13][0]=0xbf800000;
    s.vectors[17]={0x400000003f800000ull,mode==7 ? 0x7f80000140400000ull : 0x4080000040400000ull};
    s.vectors[18]={0x3ff0000000000000ull,0x4000000000000000ull};
    s.vectors[19]={0x3f80000040400000ull,mode==8 ? 0x7f80000100000000ull : 0};
    s.vectors[20][1]=s.vectors[21][1]=s.vectors[23][1]=17;
    s.vectors[24]={0x400000003f800000ull,mode==9 ? 0x7f80000140400000ull : 0x4080000040400000ull};
    s.vectors[26]={0x400000003f800000ull,mode==10 ? 0x7f80000140a00000ull : 0x4080000040a00000ull};
    s.vectors[25][1]=s.vectors[27][1]=19;
    s.vectors[28]={0xfff0fff0fff0fff0ull,~0ull};
    s.vectors[29]={0x5fffffffaull,0x900000008ull};
    s.vectors[30]={0xbfe000003fa00000ull,mode==11 ? 0x7f80000140000000ull : 0xc020000040000000ull};
    s.vectors[31]={1ull<<63,17};
    s.vectors[0]={0x400000003f800000ull,mode==6 ? 0x7f80000140400000ull : 0x4080000040400000ull};
    s.vectors[4]={11,12};
    s.vectors[5][0]=mode==1 ? 0 : 0x4000000000000000ull;
    s.vectors[6][0]=mode==2 ? 0x7ff8000000000001ull : 0x4004000000000000ull;
    s.vectors[6][1]=0xfff0000000000000ull; // FMULX of negative infinity and zero gives -2.
    // With EQ, the skipped signaling comparison must neither trap nor
    // publish flags from the NaN. NE compares against zero instead.
    s.vectors[7][0]=mode==4 ? 0 : 0x7ff8000000000001ull;
    s.fpcr=mode==1 ? 512 : mode==3 ? 4352 : mode==4 ? 1u<<22 : 256;
    s.fpsr=0x8000000;
    return true;
  }
  void check_vector_access(const State&, u64 pc) {
    if (pc!=base+4*++sites) throw 2;
    if (mode==5 && sites==8) throw 64u;
  }
  void return_to(State&, u64 pc) {
    if (pc!=base+4) throw 3;
    returned=true;
  }
};
void run(State& s, Env& env) {
)" + body + R"(
}
int main() {
  for (unsigned mode=0; mode<13; ++mode) {
    State s;
    Env env{mode};
    try {
      run(s,env);
      if (s.vectors[0][0]!=0x4080000040000000ull || s.vectors[0][1]!=0x4100000040c00000ull) return 9;
      if (s.vectors[8][0]!=0x4022000000000000ull || s.vectors[8][1]!=0x4039000000000000ull) return 11;
      for (unsigned v : {9u,10u})
        if (s.vectors[v][0]!=~0ull || s.vectors[v][1]!=~0ull) return 12;
      if (!env.returned || env.sites!=41 || s.fpsr!=0x8000010 || s.vectors[4][1]) return 1;
      if (s.vectors[2][0]!=0x4000000000000000ull || s.vectors[2][1] ||
          s.vectors[6][0]!=0x4000 || s.vectors[6][1]) return 24;
      if (s.vectors[12][0]!=0x40c00000 || s.vectors[12][1] ||
          s.vectors[13][0]!=0x4049000000000000ull || s.vectors[13][1] ||
          s.vectors[7][0] || s.vectors[7][1]!=0xc000000000000000ull) return 22;
      if (s.vectors[28][0]!=0x0ff10ff00ff10ff0ull || s.vectors[28][1] ||
          s.vectors[29][0]!=0x3fa00000bfc00000ull || s.vectors[29][1]!=0x4010000040000000ull ||
          s.vectors[30][0]!=0xfffffffd00000002ull || s.vectors[30][1]!=0xfffffffb00000004ull ||
          s.vectors[31][0]!=0x3fe0000000000000ull || s.vectors[31][1]) return 20;
      if (s.vectors[24][0]!=0x4160000040c00000ull || s.vectors[24][1]!=0x40e0000040400000ull ||
          s.vectors[25][0]!=0x4041000000000000ull || s.vectors[25][1] ||
          s.vectors[26][0]!=0x40a00000 || s.vectors[26][1] ||
          s.vectors[27][0]!=0x4000000040c00000ull || s.vectors[27][1]) return 18;
      if (s.vectors[19][0]!=0x404000003f800000ull || s.vectors[19][1]!=s.vectors[0][1] ||
          s.vectors[20][0]!=0x4010000000000000ull || s.vectors[20][1] ||
          s.vectors[21][0]!=0xc0000000 || s.vectors[21][1] ||
          s.vectors[22][0]!=0xbfe0000000000000ull || s.vectors[22][1]!=0x3ff8000000000000ull ||
          s.vectors[23][0]!=s.vectors[0][0] || s.vectors[23][1]) return 16;
      if (s.vectors[11][0]!=0xa8800000 || s.vectors[11][1] ||
          s.vectors[14][0]!=0xc000000000000000ull || s.vectors[15][0]!=0xc018000000000000ull ||
          s.vectors[16][0]!=0x4000000000000000ull) return 13;
      if (s.vectors[17][0]!=0x40c0000040400000ull || s.vectors[17][1]!=0x4140000041100000ull ||
          s.vectors[18][0]!=0xc008000000000000ull || s.vectors[18][1]!=0x4000000000000000ull) return 14;
      if (!mode && (s.x0!=2 || !s.z || s.c || s.n || s.v)) return 2;
      if (mode==4 && (s.vectors[1][0]!=0x4b800001 || s.x0!=8388609 || s.z || !s.c || s.n || s.v)) return 3;
      if (mode!=0 && mode!=4) return 4;
      if (s.vectors[3][0]!=s.vectors[mode ? 5 : 4][0] || s.vectors[3][1]) return 8;
    } catch (unsigned bit) {
      constexpr unsigned expected[]{0,2,1,16,0,64,1}, sites[]{0,8,9,12,0,8,1};
      if (mode==12) {
        if (bit!=1 || env.returned || env.sites!=35 || s.vectors[12][0]!=0x3f7ffffe ||
            s.vectors[12][1]!=0x7f80000100000000ull || s.vectors[13][0]!=0xbf800000) return 23;
        continue;
      }
      if (mode==11) {
        if (bit!=1 || env.returned || env.sites!=33 || s.vectors[30][0]!=0xbfe000003fa00000ull ||
            s.vectors[30][1]!=0x7f80000140000000ull || s.vectors[31][1]!=17) return 21;
        continue;
      }
      if (mode==9 || mode==10) {
        const unsigned dst=mode==9 ? 24 : 26;
        if (bit!=1 || env.returned || env.sites!=dst+2 || s.vectors[dst][0]!=0x400000003f800000ull ||
            s.vectors[dst][1]!=(mode==9 ? 0x7f80000140400000ull : 0x7f80000140a00000ull) ||
            s.vectors[dst+1][1]!=19) return 19;
        continue;
      }
      if (mode==8) {
        if (bit!=1 || env.returned || env.sites!=21 || s.vectors[19][0]!=0x3f80000040400000ull ||
            s.vectors[19][1]!=0x7f80000100000000ull || s.vectors[20][1]!=17) return 17;
        continue;
      }
      if (mode==7) {
        if (bit!=1 || env.returned || env.sites!=19 || s.vectors[17][0]!=0x400000003f800000ull ||
            s.vectors[17][1]!=0x7f80000140400000ull || s.vectors[18][0]!=0x3ff0000000000000ull) return 15;
        continue;
      }
      if (mode==6 && (s.vectors[0][0]!=0x400000003f800000ull ||
                      s.vectors[0][1]!=0x7f80000140400000ull)) return 10;
      if (!bit || bit!=expected[mode] || env.sites!=sites[mode] || env.returned ||
          s.x0!=5 || s.fpsr!=0x8000000) return 5;
      if (mode==3 ? (!s.z || s.c || s.n || s.v) : (s.z || s.c || !s.n || !s.v)) return 6;
      if (env.sites==8 && (s.vectors[4][0]!=11 || s.vectors[4][1]!=12)) return 7;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "float_events.cc", "-o", "float-events.o"});
  RunChecked({compiler, "float-events.o", "-o", "float-events"});
  RunChecked({"./float-events"});
}

void AtomicEvents(const string& cli, const string& compiler) {
  for (bool big : {false, true}) {
    const string stem = big ? "updates_big" : "updates_little";
    Assemble(stem, Function("adjust", "ldadd x2,x1,[x1]\nblr x3\nswpal w4,w4,[x5]\n"
                                      "staddl x6,[sp]\nret"), big, "armv8.1-a+lse");
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                stem + ".o", "-o", stem + ".so"});
    const auto row = Export(cli, stem + ".so", stem, 3, "arm64+lse").at(0);
    const auto& proof = row.at("semantic_verification").at("call_boundary");
    const auto& exits = proof.at("local_exits");
    Require(proof.contains("modular_relation") && exits.at("atomic_updates") == 3 &&
            exits.at("ordered_fault_steps") == 3 && exits.at("ordered_accesses") == 2 &&
            exits.at("nonempty_store_prefixes") == 0 && !exits.contains("monitor_steps"),
            proof.dump());
    const auto body = Read(fs::path(stem) / row.at("open_adapter").at("path").get<string>());
    const string suffix = big ? "_be" : "_le";
    Require(body.find("s.atomic" + suffix + "<64>") != string::npos &&
            body.find("s.atomic_acquire_release" + suffix + "<32>") != string::npos &&
            body.find("s.atomic_release" + suffix + "<64>") != string::npos, body);
    if (big) continue;
    Write("updates.cc", "using u64=unsigned long long; using u32=unsigned;\n"
          "constexpr u64 base=0x400000000ull+" + row.at("va").dump() + "ull;\n" + R"(
enum class AtomicAction { Add, Exchange };
struct State {
  u64 x1=8,x2=10,x3=64,x4=0,x5=0,x6=7,x30=0,sp=32;
  u64 cell=15,stack=50;
  unsigned issued=0, fault=0;
  void request(unsigned i) {
    if (++issued!=i) throw 80;
    if (fault==i) throw i;
  }
  template<unsigned bits> u64 atomic_le(u64 at,AtomicAction action,u64 input,bool sp,bool tag) {
    if (bits!=64 || at!=8 || action!=AtomicAction::Add || input!=10 || sp || !tag) throw 81;
    request(1);
    auto prior=cell;
    cell+=input;
    return prior;
  }
  template<unsigned bits> u64 atomic_acquire_release_le(u64 at,AtomicAction action,u64 input,bool sp,bool tag) {
    if (bits!=32 || at!=8 || action!=AtomicAction::Exchange || input!=9 || sp || !tag) throw 82;
    request(2);
    auto prior=cell;
    cell=input;
    return prior;
  }
  template<unsigned bits> u64 atomic_release_le(u64 at,AtomicAction action,u64 input,bool sp,bool tag) {
    if (bits!=64 || at!=32 || action!=AtomicAction::Add || input!=7 || !sp || tag) throw 83;
    request(3);
    auto prior=stack;
    stack+=input;
    return prior;
  }
};
struct Env {
  unsigned sites=0;
  bool returned=false;
  u64 image_load_bias() { return 0x400000000ull; }
  void observe_memory_site(u64 pc,unsigned count) {
    constexpr unsigned offsets[]{0,8,12};
    if (sites>=3 || count!=1 || pc!=base+offsets[sites++]) throw 84;
  }
  bool call(State& s,u64 pc,u64 target) {
    if (s.x1!=15 || s.cell!=25 || pc!=base+4 || target!=64 || s.issued!=1) throw 85;
    s.cell=42; s.x4=0x100000009ull; s.x5=8;
    return true;
  }
  void return_to(State& s,u64 pc) {
    if (pc!=base+8 || s.issued!=3) throw 86;
    returned=true;
  }
};
void run(State& s,Env& env) {
)" + body + R"(
}
int main() {
  for (unsigned i=0;i<=3;++i) {
    State s;
    Env env;
    s.fault=i;
    try {
      run(s,env);
      if (i || !env.returned || env.sites!=3 || s.cell!=9 || s.x4!=42 || s.stack!=57) return 1;
    } catch (unsigned n) {
      if (n!=i || s.issued!=i || env.sites!=i || env.returned || s.stack!=50 ||
          s.cell!=(i==1?15:i==2?42:9) || s.x1!=(i==1?8:15) ||
          s.x4!=(i==1?0:i==2?0x100000009ull:42)) return 2;
    }
  }
}
)");
    RunChecked({"ccache", compiler, "-std=c++20", "-c", "updates.cc", "-o", "updates.o"});
    RunChecked({compiler, "updates.o", "-o", "updates"});
    RunChecked({"./updates"});
  }
}

void MonitorEvents(const string& cli, const string& compiler, const string& include) {
  Assemble("monitor", Function("probe", "ldar w5,[x1]\nldaxr x0,[x1]\nblr x3\n"
                                       "stlxr w4,x0,[x1]\nclrex\nstlr w4,[x2]\n"
                                       "smulh x7,x0,x6\numulh x0,x0,x6\nret"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "monitor.o", "-o", "monitor.so"});
  const auto entries = Export(cli, "monitor.so", "monitor-out", 3);
  const auto& row = entries.at(0);
  const auto& boundary = row.at("semantic_verification").at("call_boundary");
  Require(boundary.contains("terminal_fault_relation") &&
          boundary.at("local_exits").at("monitor_steps") == 3 &&
          boundary.at("local_exits").at("ordered_accesses") == 4 &&
          boundary.at("local_exits").at("ordered_fault_steps") == 4, boundary.dump());
  const auto body = Read(fs::path("monitor-out") / row.at("open_adapter").at("path").get<string>());
  Write("monitor.cc", "using u64 = unsigned long long; using u32 = unsigned;\n"
        "constexpr u64 base = 0x100000000ull + " + row.at("va").dump() + "ull;\n" + R"(
#include "abcd/native/product.h"
u64 signed_multiply_high(u64 x, u64 y) { return abcd::native::ProductHigh(x, y, true); }
u64 unsigned_multiply_high(u64 x, u64 y) { return abcd::native::ProductHigh(x, y, false); }
struct State {
  u64 x0=77,x1=8,x2=16,x3=32,x4=99,x5=0,x6=0,x7=0,x30=0;
  u64 value=41, result=88;
  unsigned mode=0, cleared=0;
  bool reserved=false;
  template<unsigned bits> u64 load_acquire_le(u64 at, bool, bool) {
    if (bits != 32 || at != 8) throw 1;
    return value;
  }
  template<unsigned bits> u64 load_exclusive_acquire_le(u64 at, bool, bool) {
    if (bits != 64 || at != 8 || x5 != 41) throw 2;
    if (mode == 2) throw 12;
    reserved=true;
    return value;
  }
  template<unsigned bits> unsigned store_exclusive_release_le(u64 at, u64 input, bool, bool) {
    if (bits != 64 || at != 8 || input != 42 || x4 != 99) throw 3;
    if (mode == 3) throw 13;
    const bool success=reserved;
    reserved=false;
    if (success) value=input;
    return !success;
  }
  void clear_exclusive(unsigned imm) {
    if (imm != 15 || x4 != mode || ++cleared != 1) throw 4;
    reserved=false;
  }
  template<unsigned bits> void store_release_le(u64 at, u64 input, bool, bool) {
    if (bits != 32 || at != 16 || input != mode || cleared != 1) throw 5;
    result=input;
  }
};
struct Env {
  unsigned sites=0, calls=0;
  bool returned=false;
  u64 image_load_bias() { return 0x100000000ull; }
  void observe_memory_site(u64 pc, unsigned count) {
    constexpr unsigned offsets[]{0,4,12,20};
    if (sites >= 4 || pc != base+offsets[sites++] || count != 1) throw 6;
  }
  bool call(State& s, u64 pc, u64 target) {
    if (pc != base+8 || target != 32 || !s.reserved || s.x0 != 41 || ++calls != 1) throw 7;
    ++s.x0;
    s.x6=~0ull;
    if (s.mode == 1) { s.value=123; s.reserved=false; }
    return true;
  }
  void return_to(State&, u64 pc) {
    if (pc != base+12) throw 8;
    returned=true;
  }
};
void run(State& s, Env& env) {
)" + body + R"(
}
int main() {
  for (unsigned mode=0; mode<4; ++mode) {
    State s;
    Env env;
    s.mode=mode;
    try {
      run(s,env);
      if (mode>1 || !env.returned || env.sites!=4 || s.result!=mode ||
          s.value!=(mode ? 123u : 42u) || s.reserved || s.x7!=~0ull || s.x0!=41) return 1;
    } catch (int code) {
      if (mode<2 || code!=int(mode)+10 || env.returned || s.result!=88 || s.x4!=99 ||
          s.cleared || s.value!=41 || env.sites!=mode || env.calls!=mode-2 ||
          s.x0!=(mode==2 ? 77u : 42u)) return 2;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "monitor.cc", "-o", "monitor-host.o"});
  RunChecked({compiler, "monitor-host.o", "-o", "monitor-host"});
  RunChecked({"./monitor-host"});
}

void PairMonitorEvents(const string& cli, const string& compiler) {
  struct Probe {
    bool narrow, ordered, discard;
    const char *load, *store;
  };
  constexpr Probe probes[] = {
      {false, true, false, "ldaxp x0,x2,[x1]", "stlxp w4,x2,x0,[x1]"},
      {true, false, false, "ldxp w0,w2,[x1]", "stxp w4,w2,w0,[x1]"},
      {true, true, true, "ldaxp w0,wzr,[x1]", "stlxp wzr,w2,w0,[x1]"},
  };
  const auto check = [&](const Probe& probe, bool big) {
    const string name = string(big ? "monitor_be" : "monitor_le") +
                        (probe.discard ? "_discard" : probe.narrow ? "_32" : "_64");
    Assemble(name, Function("probe", string(probe.load) + "\nblr x3\n" + probe.store + "\nmov x30,x5\nret"), big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
    const auto entries = Export(cli, name + ".so", name, 3);
    const auto& row = entries.at(0);
    const auto& boundary = row.at("semantic_verification").at("call_boundary");
    Require(boundary.contains("terminal_fault_relation") &&
            boundary.at("local_exits").at("monitor_steps") == 2 &&
            boundary.at("local_exits").value("ordered_accesses", 0) == (probe.ordered ? 2 : 0) &&
            boundary.at("local_exits").at("ordered_fault_steps") == 3, boundary.dump());
    const auto body = Read(fs::path(name) / row.at("open_adapter").at("path").get<string>());
    const string suffix = big ? "_be" : "_le";
    Write(name + ".cc", "using u64 = unsigned long long; using u32 = unsigned;\n"
          "constexpr unsigned width = " + (probe.narrow ? string("32") : string("64")) + ";\n" +
          "constexpr bool discard = " + (probe.discard ? "true" : "false") + ";\n" +
          "constexpr u64 base = 0x100000000ull + " + row.at("va").dump() + "ull;\n" + R"(
#include <array>
#include <iostream>
constexpr u64 old_second=(1ull<<32)+91;
constexpr u64 loaded_second=discard ? old_second : 22;
constexpr u64 high=width==32 ? 1ull<<32 : 0;
constexpr u64 stored_first=discard ? 93 : 24;
struct State {
  u64 x0=~0ull,x1=16,x2=old_second,x3=64,x4=~0ull,x5=80,x30=0;
  std::array<u64,2> memory{11,22};
  unsigned mode=0;
  bool reserved=false;
  template<unsigned bits> auto load_exclusive_pair)" + (probe.ordered ? "_acquire" : "") + suffix + R"((u64 address,bool stack,bool) {
    if (bits!=width || address!=16 || stack || reserved) throw 1;
    const auto first=memory[0];
    if (mode==2) throw 12; // Second read fails before either register is published.
    reserved=true;
    return std::array<u64,2>{first,memory[1]};
  }
  template<unsigned bits> unsigned store_exclusive_pair)" + (probe.ordered ? "_release" : "") + suffix + R"((u64 address,u64 a,u64 b,bool stack,bool) {
    if (bits!=width || address!=16 || stack || a!=stored_first || b!=12 || x4!=~0ull) throw 2;
    if (mode==3) throw 13;
    const bool success=reserved;
    reserved=false;
    if (success) memory={a,b};
    return !success;
  }
};
struct Env {
  unsigned sites=0,calls=0;
  bool returned=false;
  u64 image_load_bias() { return 0x100000000ull; }
  void observe_memory_site(u64 pc,unsigned count) {
    if (sites>=2 || pc!=base+8*sites || count!=2-sites) throw 3;
    ++sites;
  }
  bool call(State& s,u64 pc,u64 target) {
    if (pc!=base+4 || target!=64 || s.x30!=base+8 || !s.reserved ||
        s.x0!=11 || s.x2!=loaded_second || ++calls!=1) throw 4;
    s.x0=(s.x0+1)|high;
    s.x2+=2;
    if (s.mode==1) { s.reserved=false; s.memory={33,44}; }
    return true;
  }
  void return_to(State&,u64 pc) {
    if (pc!=80) throw 5;
    returned=true;
  }
};
void run(State& s,Env& env) {
)" + body + R"(
}
int main() {
  for (unsigned mode=0; mode<4; ++mode) {
    State s;
    Env env;
    s.mode=mode;
    try {
      run(s,env);
      if (mode>1 || !env.returned || env.sites!=2 || s.x4!=(discard ? ~0ull : mode) || s.reserved ||
          s.memory[0]!=(mode ? 33u : stored_first) || s.memory[1]!=(mode ? 44u : 12u)) return 1;
      for (auto value : {s.x0,s.x2,s.x4,s.memory[0],s.memory[1]})
        for (unsigned i=0; i<8; ++i) std::cout.put(char(value >> (8*i)));
    } catch (int code) {
      if (mode<2 || code!=int(10+mode) || env.returned || s.x4!=~0ull ||
          s.memory[0]!=11 || s.memory[1]!=22 || env.sites!=mode-1 || env.calls!=mode-2 ||
          s.x0!=(mode==2 ? ~0ull : (12ull|high)) || s.x2!=(mode==2 ? old_second : loaded_second+2)) return 2;
    }
  }
}
)");
    RunChecked({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
    RunChecked({compiler, name + "-host.o", "-o", name + "-host"});
    const auto host = RunChecked({"./" + name + "-host"});
    const string emulator = big ? "qemu-aarch64_be" : "qemu-aarch64";
    if (!cli_fixture::Available(emulator.c_str())) {
      std::cout << "pair monitor guest skipped: missing " << emulator << '\n';
      return;
    }
    // Link the same probe object into the guest. The callback either
    // preserves the reservation or clears it and replaces both words.
    Assemble("driver", string(".set narrow,") + (probe.narrow ? "1" : "0") + R"(
.text
.global _start
_start:
  ldr x7,[sp]
  sub x7,x7,#1
  sub sp,sp,#64
  mov x1,sp
  mov x0,#11
  mov x2,#22
  .if narrow
  stp w0,w2,[x1]
  .else
  stp x0,x2,[x1]
  .endif
  mov x0,#-1
  mov x2,#91
  movk x2,#1,lsl #32
  mov x4,#-1
  adr x3,callback
  adr x5,done
  b probe
callback:
  add x0,x0,#1
  .if narrow
  orr x0,x0,#0x100000000
  .endif
  add x2,x2,#2
  cbz x7,1f
  clrex
  mov x8,#33
  mov x9,#44
  .if narrow
  stp w8,w9,[x1]
  .else
  stp x8,x9,[x1]
  .endif
1:
  ret
done:
  .if narrow
  ldp w8,w9,[x1]
  .else
  ldp x8,x9,[x1]
  .endif
  stp x0,x2,[sp,#16]
  stp x4,x8,[sp,#32]
  str x9,[sp,#48]
  mov x0,#1
  add x1,sp,#16
  mov x2,#40
  mov x8,#64
  svc #0
  mov x0,#0
  mov x8,#93
  svc #0
)", big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "driver.o", name + ".o", "-o", "guest"});
    auto guest = RunChecked({emulator, "./guest"}) + RunChecked({emulator, "./guest", "clear"});
    Require(guest.size() == 80, "incomplete pair monitor observations");
    if (big)
      for (unsigned i = 0; i < guest.size(); i += 8)
        std::reverse(guest.begin() + i, guest.begin() + i + 8);
    Require(guest == host, "pair monitor register or memory disagreement");
    std::cout << name << " pair monitor matched both outcomes\n";
  };
  for (const auto& probe : probes)
    for (bool big : {false, true}) check(probe, big);
}

void RebasedEvents(const string& cli, const string& compiler) {
  Assemble("slide", Function("probe", ".inst 0xd503245f\nadr x4,1f\nadrp x5,1f\n"
                                      "ldr x6,1f\nbl helper\nblr x30\nret") +
                       "1: .quad 42\n.hidden helper\n" + Function("helper", "ret") +
                       Function("trap", "blr x30\nbrk #4660\nblr x30\nret") +
                       Function("zero_target", "blr xzr\nblr xzr\nret"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "--no-relax", "slide.o", "-o", "slide.so"});
  const auto entries = Export(cli, "slide.so", "slide-out", 3, "arm64+bti");
  Entries rows;
  for (const auto& entry : entries) rows[entry.at("symbol").get<string>()] = entry;
  const auto& zero = rows.at("zero_target");
  const auto& zero_proof = zero.at("semantic_verification").at("call_boundary");
  Require(zero.contains("refused") && !zero.contains("source") && zero_proof.at("sites") == 2 &&
          zero_proof.contains("modular_relation"), zero.dump());
  const auto zero_body = Read(fs::path("slide-out") / zero.at("open_adapter").at("path").get<string>());
  const auto& trap = rows.at("trap");
  const auto& terminal = trap.at("semantic_verification").at("call_boundary");
  Require(terminal.at("sites") == 1 && terminal.contains("terminal_fault_relation") &&
          terminal.at("local_exits").at("terminal_traps") == 1 &&
          terminal.at("normal_paths").at("return_sites") == 0, terminal.dump());
  const auto stop = Read(fs::path("slide-out") / trap.at("open_adapter").at("path").get<string>());
  const auto& probe = rows.at("probe");
  const auto& proof = probe.at("semantic_verification").at("call_boundary");
  const auto& requirements = proof.at("terminal_fault_relation").at("requires");
  const auto& module = proof.at("modular_relation");
  const auto& binding = module.at("binding");
  Require(module.at("scope") == "loaded_instance_adapter_until_handoff" &&
          binding.at("linked_entry") == probe.at("va") && binding.at("extent_bytes") == 28 &&
          binding.at("bias_alignment") == 4 && binding.at("global_dispatch") == false &&
          binding.at("maximum_bias") == UINT64_MAX - rows.at("helper").at("va").get<std::uint64_t>() &&
          proof.at("equivalence") == "unverified" &&
          terminal.at("modular_relation").at("binding").at("linked_entry") == trap.at("va"),
          proof.dump());
  const auto manifest = Json::parse(Read("slide-out/manifest.json"));
  Require(!manifest.contains("open_dispatch"), "a loaded instance cannot authorize global dispatch");
  Require(proof.at("sites") == 2 && proof.at("local_exits").at("landing_checks") == 1 &&
          std::ranges::count(requirements, "same_image_and_valid_load_bias") == 1 &&
          std::ranges::count(requirements, "fixed_image") == 0 &&
          probe.contains("refused") && !probe.contains("source"), proof.dump());
  const auto body = Read(fs::path("slide-out") / probe.at("open_adapter").at("path").get<string>());
  Write("slide.cc", "using u64 = unsigned long long; using u32 = unsigned;\n"
        "constexpr u64 entry = " + probe.at("va").dump() + "ull, helper = " +
        rows.at("helper").at("va").dump() + "ull, trap_entry = " + trap.at("va").dump() +
        "ull, zero_entry = " + zero.at("va").dump() + "ull;\n" + R"(
struct State {
  u64 base, x4=0, x5=0, x6=0, x30=0;
  [[noreturn]] void synchronous_trap_at(u64 pc, unsigned word) {
    if (pc != base+4 || word != 0xd4224680u || x30 != 0x7890) throw 9;
    throw 10;
  }
  bool fault=false;
  unsigned checks=0;
  void branch_target_identification_at(u64 pc, unsigned option) {
    if (pc != base || option != 1 || ++checks != 1) throw 1;
  }
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool) {
    if (bits != 64 || stack || address != base+28 || x4 != address ||
        x5 != (address & ~4095ull)) throw 2;
    if (fault) throw 3;
    return 42;
  }
};
struct Env {
  u64 bias;
  unsigned queries=0, calls=0, memory=0;
  bool returned=false;
  u64 image_load_bias() {
    if (++queries != 1) throw 4;
    return bias;
  }
  void observe_memory_site(u64 pc, unsigned count) {
    if (pc != bias+entry+12 || count != 1 || ++memory != 1) throw 5;
  }
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(State& s, u64 pc, u64 target) {
    if (s.base == bias+zero_entry) {
      if (pc != s.base+4*calls || target || s.x30 != pc+4 || ++calls > 2) throw 12;
      s.x30 = calls == 1 ? 0x1234 : 0xabc0;
      return {!s.fault, pc+4};
    }
    if (s.base == bias+trap_entry) {
      if (pc != s.base || s.x30 != pc+4 || target != 0x4560 || ++calls != 1) throw 11;
      s.x30 = 0x7890;
      return {true, pc+4};
    }
    if (s.x6 != 42 || pc != s.base+16+4*calls || s.x30 != pc+4 ||
        target != (calls ? 0xabc0ull : bias+helper)) throw 6;
    ++calls;
    s.x30 = 0xabc0;
    return {true, pc+4};
  }
  void redirect(State&, u64, u64) { throw 7; }
  void return_to(State&, u64 target) {
    if (target != 0xabc0 || calls != 2) throw 8;
    returned=true;
  }
};
void run(State& s, Env& env) {
)" + body + R"(
}
void zero_calls(State& s, Env& env) {
)" + zero_body + R"(
}
void stopped(State& s, Env& env) {
)" + stop + R"(
}
int main() {
  const u64 biases[] = {0, 0x123450000ull, 0x700000000000ull};
  for (auto bias : biases) for (int halt=0; halt<2; ++halt) {
    State s{bias+zero_entry};
    s.fault = halt;
    Env env{bias};
    zero_calls(s,env);
    if (env.calls != (halt ? 1 : 2) || env.returned == halt ||
        s.x30 != (halt ? 0x1234 : 0xabc0) || env.queries != 1) return 6;
  }
  for (auto bias : biases) {
    State s{bias+trap_entry};
    s.x30=0x4560;
    Env env{bias};
    try { stopped(s,env); return 4; }
    catch (int code) {
      if (code != 10 || env.queries != 1 || env.calls != 1 || env.returned) return 5;
    }
  }
  for (auto bias : biases) for (int fault=0; fault<2; ++fault) {
    State s{bias+entry};
    Env env{bias};
    s.fault=fault;
    try {
      run(s,env);
      if (fault || !env.returned) return 1;
    } catch (int code) {
      if (!fault || code != 3 || env.calls || env.returned || s.x6) return 2;
    }
    if (env.queries != 1 || env.memory != 1 || s.checks != 1) return 3;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "slide.cc", "-o", "slide-host.o"});
  RunChecked({compiler, "slide-host.o", "-o", "slide-host"});
  RunChecked({"./slide-host"});
}

void ScalableCounts(const string& cli, const string& compiler, const string& include) {
  Assemble("counts", Function("probe", "1: blr x3\ncntd x7,all,mul #3\naddpl x8,x7,#-1\n"
                                      "decb x8\nrdvl x9,#-2\nincd x10\nrdvl xzr,#0\ncbnz x0,1b\nret"),
           false, "armv8.2-a+sve");
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "counts.o", "-o", "counts.so"});
  const auto entries = Export(cli, "counts.so", "counts-out", 3, "arm64+sve");
  const auto& row = entries.at(0);
  const auto& proof = row.at("semantic_verification").at("call_boundary");
  const auto& exits = proof.at("local_exits");
  Require(exits.at("scalable_count_sites") == 6 && exits.at("unresolved_instructions") == 0 &&
          exits.at("vector_access_sites") == 0 && !exits.contains("supervisor_sites"), proof.dump());
  for (auto key : {"adapter_relation", "terminal_fault_relation", "redirect_prefix_relation"})
    Require(std::ranges::count(proof.at(key).at("requires"),
              "same_scalable_length_or_access_trap_each_visit") == 1, proof.dump());
  Require(std::ranges::count(proof.at("terminal_fault_relation").at("observes"),
              "scalable_count_pc_word_and_access_before_destination") == 1, proof.dump());
  const auto body = Read(fs::path("counts-out") / row.at("open_adapter").at("path").get<string>());
  Write("counts.cc", "#include \"abcd/arm64/scalable_vector_length.h\"\n"
        "using u64=unsigned long long; using u32=unsigned;\n"
        "constexpr u64 base=0x300000000ull+" + row.at("va").dump() + "ull;\n" + R"(
struct State {
  u64 x0=0,x3=13,x7=0,x8=0,x9=0,x10=0,x30=0;
  unsigned calls=0,reads=0,stop=0,observed=0;
  unsigned sve_vector_bits() {
    if (observed!=reads+1 || calls!=1+reads/6) throw 1;
    if (reads==stop) throw stop;
    ++reads;
    return calls==1 ? 128 : 2048;
  }
  void check(unsigned done) const {
    const u64 lanes=calls==1 ? 2 : 32;
    if (x7!=(done>=1 ? 3*lanes : 71) ||
        x8!=(done>=3 ? 0-6*lanes : done>=2 ? 2*lanes : 82) ||
        x9!=(done>=4 ? 0-16*lanes : 93) || x10!=(done>=5 ? 104+lanes : 104)) throw 2;
  }
};
struct Env {
  State& state;
  bool returned=false;
  u64 image_load_bias() { return 0x300000000ull; }
  bool call(State& s,u64 pc,u64 target) {
    if (pc!=base || target!=13 || s.reads!=6*s.calls || s.calls>=2) throw 3;
    if (s.calls) s.check(6);
    s.x7=71; s.x8=82; s.x9=93; s.x10=104;
    s.x0=++s.calls==1;
    return true;
  }
  void observe_scalable_count_site(u64 pc,unsigned word) {
    constexpr unsigned words[]{0x04e2e3e7,0x046757e8,0x0430e7e8,0x04bf57c9,0x04f0e3ea,0x04bf501f};
    const unsigned index=state.reads%6;
    if (state.observed++!=state.reads || pc!=base+4+4*index || word!=words[index]) throw 4;
    state.check(index);
  }
  void return_to(State& s,u64 target) {
    if (target!=base+4 || s.reads!=12 || s.calls!=2) throw 5;
    s.check(6);
    returned=true;
  }
};
void run(State& s,Env& env) {
)" + body + R"(
}
int main() {
  for (unsigned stop=0;stop<=12;++stop) {
    State s;
    s.stop=stop;
    Env env{s};
    try {
      run(s,env);
      if (stop!=12 || !env.returned || s.observed!=12) return 1;
    } catch (unsigned trap) {
      if (trap!=stop || stop==12 || env.returned || s.reads!=stop || s.observed!=stop+1) return 2;
      s.check(stop%6);
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "counts.cc", "-o", "counts-host.o"});
  RunChecked({compiler, "counts-host.o", "-o", "counts-host"});
  RunChecked({"./counts-host"});
}

void WaitEvents(const string& cli, const string& compiler) {
  Assemble("waits", Function("probe", "1: blr x3\nsevl\nwfe\nwfi\n.inst 0xd5031007\n"
                                     ".inst 0xd503103f\ncbnz x0,1b\nret"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "waits.o", "-o", "waits.so"});
  const auto entries = Export(cli, "waits.so", "waits-out", 3, "arm64+wfxt");
  const auto& row = entries.at(0);
  const auto& proof = row.at("semantic_verification").at("call_boundary");
  const auto& exits = proof.at("local_exits");
  Require(exits.at("wait_sites") == 4 && exits.at("execution_hints") == 1 &&
          exits.at("unresolved_instructions") == 0 && !exits.contains("supervisor_sites"),
          proof.dump());
  for (auto key : {"adapter_relation", "terminal_fault_relation", "redirect_prefix_relation"})
    Require(std::ranges::count(proof.at(key).at("requires"),
              "same_wait_state_deadline_block_wakeup_or_trap_each_visit") == 1, proof.dump());
  Require(std::ranges::count(proof.at("terminal_fault_relation").at("observes"),
              "wait_pc_word_and_completion_before_successor") == 1, proof.dump());
  const auto body = Read(fs::path("waits-out") / row.at("open_adapter").at("path").get<string>());
  Write("waits.cc", "using u64 = unsigned long long; using u32 = unsigned;\n"
        "constexpr u64 base = 0x200000000ull + " + row.at("va").dump() + "ull;\n" + R"(
struct State {
  u64 x0=0, x3=77, x7=0, x30=0;
  unsigned calls=0, completed=0, events=0, stop=0, observed=0;
  void send_local_event() {
    if (completed!=4*events || ++events!=calls) throw 1;
  }
  void wait(unsigned kind) {
    if (completed%4!=kind || observed!=completed+1 || events!=calls) throw 2;
    if (completed==stop) throw stop;
    ++completed;
  }
  void wait_for_event() { wait(0); }
  void wait_for_interrupt() { wait(1); }
  void wait_for_event_until(u64 time) {
    if (time!=0xa000000000000000ull+calls) throw 3;
    wait(2);
  }
  void wait_for_interrupt_until(u64 time) {
    if (time) throw 4;
    wait(3);
  }
};
struct Env {
  State& state;
  bool returned=false;
  u64 image_load_bias() { return 0x200000000ull; }
  bool call(State& s,u64 pc,u64 target) {
    if (pc!=base || target!=77 || s.completed!=4*s.calls || ++s.calls>2) throw 5;
    s.x0=s.calls==1;
    s.x7=0xa000000000000000ull+s.calls;
    return true;
  }
  void observe_wait_site(u64 pc,unsigned word) {
    constexpr unsigned words[]{0xd503205f,0xd503207f,0xd5031007,0xd503103f};
    unsigned kind=state.completed%4;
    if (state.observed++!=state.completed || pc!=base+8+4*kind || word!=words[kind]) throw 6;
  }
  void return_to(State&,u64 target) {
    if (target!=base+4) throw 7;
    returned=true;
  }
};
void run(State& s,Env& env) {
)" + body + R"(
}
int main() {
  for (unsigned stop=0;stop<=8;++stop) {
    State s;
    s.stop=stop;
    Env env{s};
    try {
      run(s,env);
      if (stop!=8 || !env.returned || s.completed!=8 || s.observed!=8) return 1;
    } catch (unsigned trap) {
      if (trap!=stop || stop==8 || env.returned || s.completed!=stop || s.observed!=stop+1 ||
          s.calls!=stop/4+1 || s.events!=s.calls || s.x30!=base+4) return 2;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "waits.cc", "-o", "waits-host.o"});
  RunChecked({compiler, "waits-host.o", "-o", "waits-host"});
  RunChecked({"./waits-host"});
}

void LandingPolicy(const string& cli, const string& compiler) {
  Assemble("landing", Function("probe", "1: .inst 0xd503245f\nblr x3\ncbnz x0,1b\nret"));
  RunChecked({"aarch64-linux-gnu-ld", "-e", "probe", "landing.o", "-o", "landing"});
  const auto entries = Export(cli, "landing", "landing-out", 3, "arm64+bti");
  const auto& row = entries.at(0);
  const auto& proof = row.at("semantic_verification").at("call_boundary");
  Require(proof.at("local_exits").at("landing_checks") == 1 &&
          proof.at("local_exits").at("unresolved_instructions") == 0 &&
          std::ranges::count(proof.at("terminal_fault_relation").at("requires"),
                             "same_landing_policy_and_branch_state_each_visit") == 1, proof.dump());
  const auto body = Read(fs::path("landing-out") / row.at("open_adapter").at("path").get<string>());
  Write("landing.cc", "using u64 = unsigned long long; using u32 = unsigned;\n"
        "constexpr u64 base = " + row.at("va").dump() + "ull;\n" + R"(
struct State {
  u64 x0=0, x3=17, x30=0;
  unsigned checks=0, calls=0;
  bool deny=false;
  void branch_target_identification_at(u64 pc, unsigned option) {
    if (pc != base || option != 1 || checks != calls) throw 1;
    if (++checks == 2 && deny) throw 2;
  }
};
struct Env {
  bool returned=false;
  bool call(State& s, u64 pc, u64 target) {
    if (pc != base+4 || target != 17+s.calls || s.x30 != base+8 ||
        ++s.calls != s.checks || s.calls > 2) throw 3;
    ++s.x3;
    s.x0 = s.calls == 1;
    s.deny = deny;
    return true;
  }
  bool deny=false;
  void return_to(State& s, u64 target) {
    if (target != base+8 || s.calls != 2) throw 4;
    returned=true;
  }
};
void run(State& s, Env& env) {
)" + body + R"(
}
int main() {
  for (int deny=0; deny<=1; ++deny) {
    State s;
    Env env;
    env.deny=deny;
    try {
      run(s, env);
      if (deny || !env.returned || s.checks != 2) return 1;
    } catch (int code) {
      if (!deny || code != 2 || env.returned || s.calls != 1 || s.x3 != 18) return 2;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "landing.cc", "-o", "landing-host.o"});
  RunChecked({compiler, "landing-host.o", "-o", "landing-host"});
  RunChecked({"./landing-host"});
}

void ProfileRegisterEffects(const string& cli, const string& compiler, bool big) {
  const string name = big ? "register_be" : "register_le";
  Assemble(name, Function("effects", "aesmc v1.16b,v3.16b\ncrc32x w0,w1,x2\nret"),
           big, "armv8-a+crypto+crc");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto dir = name + "-out";
  const auto row = Export(cli, name + ".so", dir, 3).at(0);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const auto& machine = row.at("semantic_verification").at("profile_leaf").at("machine_state");
  const auto profile = machine.at("target_profile").get<string>();
  const auto& table = manifest.at("loaded_profile_leaves").at(profile);
  Require(row.at("refused") == "requires_aes" && !row.contains("source") &&
          machine.at("vector_access_sites") == 1 && table.at("entries") == 1, row.dump());
  const auto exact = Export(cli, name + ".so", name + "-exact", 0, profile);
  const auto& selected = exact.at(0).at("semantic_verification").at("loaded_leaf");
  Require(Read(fs::path(dir) / machine.at("path").get<string>()) ==
          Read(fs::path(name + "-exact") / selected.at("path").get<string>()), name);
  // Probe the physical operands and execution order at the host boundary.
  Write(name + ".cc", "#include <string_view>\nusing u64=unsigned long long;\nusing u32=unsigned;\n"
        "constexpr u64 entry=" + row.at("va").dump() + "ull;\nconstexpr std::string_view profile=\"" +
        profile + R"cpp(";
unsigned phase;
template<unsigned Bits> u32 crc32_update(u32 accumulator,u64 data){
  if(Bits!=64 || accumulator!=9 || data!=0x100000001ull || phase++!=2)throw 2;
  return 77;
}
struct RegisterState {
  u64 x0=5,x1=0x100000009ull,x2=0x100000001ull,x30=72,vectors[32]={0,1,2,3};
  u64 aesmc(u64 source){
    if(source!=3 || phase++!=1)throw 1;
    return 19;
  }
};
struct Host {
  bool enabled=false,fault=false;
  u64 returned=0;
  u64 image_load_bias(){return 0x40000;}
  bool supports_target_profile(std::string_view p)const{return enabled && p==profile;}
  void check_vector_access(const RegisterState&,u64 pc){
    if(pc!=entry+image_load_bias() || phase++!=0)throw 3;
    if(fault)throw 4;
  }
  void return_to(RegisterState&,u64 pc){returned=pc;}
};
)cpp" + "#include \"" + dir + "/" + table.at("path").get<string>() + "\"\nusing Image=" +
        table.at("type").get<string>() + R"cpp(<Host>;
int main(){
  Image env;
  RegisterState s;
  const auto pc=entry+env.image_load_bias();
  if(env.try_leaf(s,pc) || phase)return 1;
  env.enabled=env.fault=true;
  try {env.try_leaf(s,pc);return 2;}
  catch(int code){if(code!=4 || phase!=1 || s.vectors[1]!=1 || s.x0!=5 || env.returned)return 3;}
  phase=0;
  env.fault=false;
  if(!env.try_leaf(s,pc) || phase!=3 || s.vectors[1]!=19 || s.x0!=77 || env.returned!=72)return 4;
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void PlatformMachineLeaves(const string& cli, const string& compiler, bool big) {
  const string name = big ? "platform_be" : "platform_le";
  Assemble(name, Function("use_platform", "add x18,x0,x1\nmov x0,x18\nret") +
                 Function("clobber_saved", "mov x18,x0\nmov x19,x1\nret"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto dir = name + "-out";
  const auto rows = Export(cli, name + ".so", dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const auto& proof = rows.at(0).at("semantic_verification");
  const auto& machine = proof.at("profile_leaf").at("machine_state");
  const string profile = "arm64+x18-scratch";
  const auto& table = manifest.at("loaded_profile_leaves").at(profile);
  Require(table.at("entries") == 1 && machine.at("target_profile") == profile &&
          machine.at("requires_caller_saved_platform_register") == 18 &&
          machine.at("path") == proof.at("state_leaf").at("path") &&
          !proof.at("strict").get<bool>() && !rows.at(0).contains("source") &&
          !rows.at(1).at("semantic_verification").contains("profile_leaf") &&
          manifest.at("loaded_entry_coverage").at("refused").at("profile_only") == 0, manifest.dump());
  const auto exact = Export(cli, name + ".so", name + "-exact", 3, profile);
  const auto& selected = exact.at(0).at("semantic_verification").at("loaded_leaf");
  Require(Read(fs::path(dir) / machine.at("path").get<string>()).ends_with(
              Read(fs::path(name + "-exact") / selected.at("path").get<string>())), name);
  const auto limited = Export(cli, name + ".so", name + "-base", 3, "arm64");
  Require(!limited.at(0).at("semantic_verification").contains("profile_leaf"), name);
  Write(name + ".cc", "#include <string_view>\nusing u64=unsigned long long;\nconstexpr u64 entry=" +
        rows.at(0).at("va").dump() + R"cpp(ull;
struct RegisterState { u64 x0=5,x1=7,x18=42,x30=81; };
struct Host {
  std::string_view allowed="arm64";
  u64 returned=0;
  u64 image_load_bias(){return 0x20000;}
  bool supports_target_profile(std::string_view p)const{return p==allowed;}
  void return_to(RegisterState&,u64 pc){returned=pc;}
};
)cpp" + "#include \"" + dir + "/" + table.at("path").get<string>() + "\"\nusing Image=" +
        table.at("type").get<string>() + R"cpp(<Host>;
int main(){
  Image env;
  RegisterState s;
  const auto pc=entry+env.image_load_bias();
  if(env.try_leaf(s,pc) || s.x0!=5 || s.x18!=42 || env.returned)return 1;
  env.allowed="arm64+x18-scratch";
  if(env.try_leaf(s,pc+4) || s.x0!=5 || s.x18!=42 || env.returned)return 2;
  if(!env.try_leaf(s,pc) || s.x0!=12 || s.x18!=12 || env.returned!=81)return 3;
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void ProfileMachineLeaves(const string& cli, const string& compiler, bool big) {
  const string name = big ? "profile_be" : "profile_le";
  Assemble(name, Function("replace", "bti c\ncasal x0,x1,[x2]\nret") +
                 Function("other", "bti c\nadd x0,x0,#1\nret"), big, "armv8.5-a+lse");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto dir = name + "-out";
  const auto rows = Export(cli, name + ".so", dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const auto& tables = manifest.at("loaded_profile_leaves");
  Require(manifest.at("loaded_entry_coverage").at("refused").at("profile_only") == 2, manifest.dump());
  const string profile = "arm64+lse+bti";
  const auto& table = tables.at(profile);
  const auto& other = tables.at("arm64+bti");
  const auto& proof = rows.at(0).at("semantic_verification");
  const auto& machine = proof.at("profile_leaf").at("machine_state");
  Require(!rows.at(0).contains("source") && !proof.at("strict").get<bool>() &&
          !proof.contains("loaded_leaf") && !manifest.contains("loaded_leaves") &&
          !manifest.contains("loaded_dispatch") && tables.size()==2 && table.at("entries")==1 &&
          other.at("entries")==1 && !table.at("global_dispatch").get<bool>() &&
          machine.at("target_profile")==profile && machine.at("compare_exchanges")==1 &&
          machine.at("atomic_updates")==1 && machine.at("ordered_memory_steps")==1, manifest.dump());
  const auto selected = Export(cli, name + ".so", name + "-explicit", 0, profile);
  const auto& exact = selected.at(0).at("semantic_verification").at("loaded_leaf");
  Require(Read(fs::path(dir) / machine.at("path").get<string>()) ==
          Read(fs::path(name + "-explicit") / exact.at("path").get<string>()), name);
  const auto limited = Export(cli, name + ".so", name + "-base", 3, "arm64");
  Require(!limited.at(0).at("semantic_verification").contains("profile_leaf") &&
          !Json::parse(Read(name + "-base/manifest.json")).contains("loaded_profile_leaves"), name);
  const auto include = [&](const Json& item) {
    return "#include \"" + dir + "/" + item.at("path").get<string>() + "\"\n";
  };
  Write(name + ".cc", "#include <string_view>\nusing u64=unsigned long long;\nconstexpr u64 entry=" +
      rows.at(0).at("va").dump() + "ull, second=" + rows.at(1).at("va").dump() + R"cpp(ull;
enum class AtomicAction { CompareExchange };
struct RegisterState {
  u64 x0=7,x1=42,x2=128,x30=88,cell=7,pc=0;
  unsigned accesses=0;
  bool fault=false;
  void branch_target_identification_at(u64 address,unsigned option){
    if(option!=1 || pc)throw 1;
    pc=address;
  }
  template<unsigned Bits> u64 atomic_acquire_release_)cpp" + (big ? "be" : "le") + R"cpp((
      u64 address,AtomicAction action,u64 replacement,u64 expected,bool stack,bool tagged){
    if(Bits!=64 || address!=128 || action!=AtomicAction::CompareExchange ||
       replacement!=42 || expected!=7 || stack || !tagged || ++accesses!=1)throw 2;
    if(fault)throw 3;
    auto old=cell;
    if(old==expected)cell=replacement;
    return old;
  }
};
struct Host {
  std::string_view profile;
  u64 bias,returned=0;
  Host(std::string_view p,u64 b):profile(p),bias(b){}
  u64 image_load_bias(){return bias;}
  bool supports_target_profile(std::string_view required)const{return required==profile;}
  void return_to(RegisterState&,u64 pc){returned=pc;}
};
)cpp" + include(table) + include(other) + "using Replace=" + table.at("type").get<string>() +
      "<Host>;\nusing Other=" + other.at("type").get<string>() + R"cpp(<Host>;
int main(){
  constexpr u64 base=0x300000000ull;
  RegisterState s;
  Replace denied{"arm64+bti",base};
  if(denied.try_leaf(s,base+entry) || s.pc || s.accesses || denied.returned)return 1;
  Other other{"arm64+bti",base};
  if(other.try_leaf(s,base+entry) || !other.try_leaf(s,base+second) || s.x0!=8 || other.returned!=88)return 2;
  for(unsigned mode=0;mode<3;++mode){
    RegisterState t;
    t.cell=mode?9:7;
    t.fault=mode==2;
    Replace env{"arm64+lse+bti",base};
    if(env.try_leaf(t,base+second) || env.try_leaf(t,base+entry+4))return 3;
    try {
      if(!env.try_leaf(t,base+entry) || t.fault || env.returned!=88 ||
         t.x0!=(mode?9:7) || t.cell!=(mode?9:42))return 4;
    }catch(int reason){
      if(reason!=3 || !t.fault || env.returned || t.cell!=9 || t.x0!=7)return 5;
    }
    if(t.pc!=base+entry || t.accesses!=1)return 6;
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void LoadedObservation(const string& cli, const string& compiler, bool big) {
  const string name = big ? "observed_be" : "observed_le";
  Assemble(name, Function("invoke", "mov x9,x30\nblr x3\nmov x30,x9\nret") +
                 Function("alternate", "mov x30,x4\nret"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto dir = name + "-out";
  const auto rows = Export(cli, name + ".so", dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const auto& table = manifest.at("loaded_dispatch");
  const auto& observer = table.at("return_observation");
  Require(!observer.at("strict_proof").get<bool>() && table.at("entries") == 2, table.dump());
  Write(name + ".cc", "using u64=unsigned long long;\nconstexpr u64 entry=" + rows.at(0).at("va").dump() +
      "ull, alternate=" + rows.at(1).at("va").dump() + R"cpp(ull;
struct RegisterState {
  u64 x3=91,x4=55,x9=0,x18=0,x19=0,x20=0,x21=0,x22=0,x23=0,x24=0,x25=0,x26=0,x27=0,x28=0,x29=0,x30=72;
  u64 sp=64,vectors[32][2]{};
};
struct Host {
  u64 base;
  unsigned mode=0,returns=0;
  void (*nested)(Host&)=nullptr;
  explicit Host(u64 bias):base(bias){}
  u64 image_load_bias() const {return base;}
  struct Reply {bool resumed; u64 destination;};
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target) {
    if(pc!=base+entry+4 || target!=91 || s.x30!=pc+4)throw 1;
    if(nested)nested(*this);
    if(mode==1){++s.x19; ++s.sp; ++s.vectors[8][0];}
    if(mode==2)throw 2;
    s.x30=1;
    return {mode!=3,mode==4?37:pc+4};
  }
  void redirect(RegisterState&,u64,u64 target){if(target!=37)throw 3;}
  void return_to(RegisterState& s,u64){++returns; s.x19=9; s.x30=0;}
};
)cpp" + "#include \"" + dir + "/" + table.at("path").get<string>() + "\"\n#include \"" +
      dir + "/" + observer.at("path").get<string>() + R"cpp("
using namespace loaded_observation;
using Image=LoadedInstance<ObservedHost<Host>>;
int main(){
  for(u64 base=0;base<=0x30000;base+=0x30000){
    Image image(base);
    RegisterState untouched;
    auto miss=observe_entry(image,untouched,base+entry+4);
    if(miss.hit || miss.returned || miss.matches_entry || untouched.x30!=72 || miss.resumes.requests)return 1;
    image.nested=[](Host& host){
      RegisterState other;
      auto nested=observe_entry(static_cast<Image&>(host),other,host.base+alternate);
      if(!nested.hit || !nested.returned || nested.matches_entry || nested.target!=55 || nested.resumes.requests)throw 4;
    };
    for(unsigned i=0;i<6;++i){
      image.mode=i%5;
      RegisterState s;
      try {
        auto result=observe_entry(image,s,base+entry);
        const auto& trace=result.resumes;
        if(!result.hit || trace.requests!=1 || image.mode==2)return 2;
        if(image.mode>=3){
          if(result.returned || result.matches_entry || trace.resumed || trace.mismatches)return 3;
        }else{
          if(!result.returned || result.target!=72 || result.matches_entry!=(image.mode==0) ||
             s.x30 || s.x19!=9 || trace.resumed!=1 || trace.mismatches!=image.mode)return 4;
          if(image.mode && (trace.first_pc!=base+entry+4 || trace.first_target!=91 || trace.first_request!=1 ||
             trace.first_changes.general!=(1u<<19) || trace.all_changes.vector_low64!=256 ||
             !trace.first_changes.stack_pointer))return 5;
        }
      }catch(int e){if(e!=2 || image.mode!=2)return 6;}
      if(image.observe_return.active)return 7;
    }
    if(image.returns!=9)return 8;
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void ProfileMachineBodies(const string& cli, const string& compiler, bool big) {
  const string name = big ? "body_be" : "body_le";
  Assemble(name, Function("invoke", "add x0,x0,#1\nbti c\nblr x3\nret") +
                 Function("partial", "add x0,x0,#2\nbti c\nblr x4\n.word 0xffffffff\nret") +
                 Function("landing", "bti c\nadd x0,x0,#1\nblr x3\nret") +
                 Function("clobber", "bti c\nadd x19,x0,#2\nret"),
           big, "armv8.5-a");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto dir = name + "-out";
  const auto rows = Export(cli, name + ".so", dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const string profile = "arm64+bti";
  const auto& table = manifest.at("loaded_profile_bodies").at(profile);
  const auto& proof = rows.at(0).at("semantic_verification");
  const auto& body = proof.at("profile_body");
  Require(proof.contains("instruction_prefix") && rows.at(0).at("refused") == "requires_bti" &&
          !rows.at(0).contains("source") && !manifest.contains("loaded_dispatch") &&
          !rows.at(1).at("semantic_verification").contains("profile_body") &&
          table.at("entries") == 3 && table.at("requires_explicit_resume") &&
          table.at("state_leaves") == 1 && table.at("open_adapters") == 2 &&
          !table.at("global_dispatch").get<bool>() && body.at("target_profile") == profile, manifest.dump());
  const auto exact = Export(cli, name + ".so", name + "-exact", 3, profile);
  const auto& state = rows.at(3).at("semantic_verification").at("profile_body");
  Require(rows.at(3).at("refused") == "requires_bti" && !rows.at(3).contains("source") &&
          exact.at(3).at("refused") == "preserved_register_modified" &&
          !state.contains("open_adapter") && state.at("target_profile") == profile &&
          state.at("state_leaf").at("scope") == "leaf_machine_state" &&
          Read(fs::path(dir) / state.at("state_leaf").at("path").get<string>()) ==
          Read(fs::path(name + "-exact") / exact.at(3).at("semantic_verification").at("state_leaf")
                                              .at("path").get<string>()), state.dump());
  const auto& landing = rows.at(2).at("semantic_verification");
  Require(rows.at(2).at("refused") == "requires_bti" && !rows.at(2).contains("source") &&
          !landing.contains("instruction_prefix") && landing.at("feature_disabled") &&
          landing.at("profile_body").at("target_profile") == profile &&
          manifest.at("loaded_entry_coverage").at("refused").at("profile_only") == 2 &&
          Read(fs::path(dir) / landing.at("profile_body").at("open_adapter").at("path").get<string>()) ==
          Read(fs::path(name + "-exact") / exact.at(2).at("open_adapter").at("path").get<string>()), landing.dump());
  Require(Read(fs::path(dir) / body.at("open_adapter").at("path").get<string>()) ==
              Read(fs::path(name + "-exact") / exact.at(0).at("open_adapter").at("path").get<string>()) &&
          body.at("semantic_verification").at("call_boundary") ==
              exact.at(0).at("semantic_verification").at("call_boundary"), body.dump());
  Export(cli, name + ".so", name + "-limited", 3, "arm64");
  Require(!Json::parse(Read(name + "-limited/manifest.json")).contains("loaded_profile_bodies"), name);
  Write(name + ".cc", "#include <string_view>\nusing u64=unsigned long long;\nconstexpr u64 entry=" +
      rows.at(0).at("va").dump() + "ull, landing_entry=" + rows.at(2).at("va").dump() +
      "ull, state_entry=" + rows.at(3).at("va").dump() + R"cpp(ull;
struct RegisterState {
  u64 x0=4,x3=91,x19=11,x30=72,landing=0;
  void branch_target_identification_at(u64 pc,unsigned option) {
    if(option!=1 || landing)throw 1;
    landing=pc;
  }
};
struct Host {
  u64 base=0,returned=0,redirected=0;
  bool enabled=false,redirect_reply=false;
  explicit Host(u64 bias):base(bias){}
  u64 image_load_bias() const {return base;}
  bool supports_target_profile(std::string_view profile) const {return enabled && profile=="arm64+bti";}
  struct Reply {bool resumed; u64 destination;};
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(pc!=base+(s.landing==base+landing_entry?landing_entry:entry)+8 ||
       target!=91 || s.x0!=5 || s.x30!=pc+4)throw 2;
    s.x0=6;
    return {true,redirect_reply?37:pc+4};
  }
  void redirect(RegisterState&,u64,u64 target){redirected=target;}
  void return_to(RegisterState&,u64 target){returned=target;}
};
)cpp" + "#include \"" + dir + "/" + table.at("path").get<string>() + "\"\nusing Image=" +
      table.at("type").get<string>() + R"cpp(<Host>;
int main(){
  for(u64 base:{0ull,0x30000ull})for(bool redirect:{false,true}){
    Image image(base);
    RegisterState s;
    if(image.try_entry(s,base+entry))return 1;
    image.enabled=true;
    if(image.try_entry(s,base+entry+4) || s.x0!=4 || s.x30!=72 || s.landing)return 2;
    image.redirect_reply=redirect;
    if(!image.try_entry(s,base+entry) || s.x0!=6 || s.landing!=base+entry+4)return 3;
    if(image.returned!=(redirect?0:base+entry+12) || image.redirected!=(redirect?37:0))return 4;
    Image other(base);
    RegisterState first;
    if(other.try_entry(first,base+landing_entry) || first.landing || first.x0!=4 || first.x30!=72)return 5;
    other.enabled=true;
    other.redirect_reply=redirect;
    if(!other.try_entry(first,base+landing_entry) || first.landing!=base+landing_entry || first.x0!=6)return 6;
    if(other.returned!=(redirect?0:base+landing_entry+12) || other.redirected!=(redirect?37:0))return 7;
    Image leaf(base);
    RegisterState local;
    if(leaf.try_entry(local,base+state_entry) || local.landing || local.x19!=11 || leaf.returned)return 10;
    leaf.enabled=true;
    if(!leaf.try_entry(local,base+state_entry) || local.landing!=base+state_entry ||
       local.x19!=6 || local.x30!=72 || leaf.returned!=72)return 11;
    leaf.returned=0;
    local.x19=11;
    try {
      leaf.try_entry(local,base+state_entry);
      return 12;
    } catch(int code) {
      if(code!=1 || local.x19!=11 || leaf.returned)return 13;
    }
    RegisterState fault;
    fault.landing=1;
    try {
      other.try_entry(fault,base+landing_entry);
      return 8;
    } catch(int code) {
      if(code!=1 || fault.x0!=4 || fault.x30!=72)return 9;
    }
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void IndexedProfileCalls(const string& cli, const string& compiler, bool big) {
  const string name = big ? "indexed_call_be" : "indexed_call_le";
  const string dir = name + "-out", profile = "arm64+bti";
  Assemble(name, ".hidden local_leaf\n" +
      Function("invoke", "add x0,x0,#1\nbl local_leaf\nbl local_leaf\nret") +
      Function("forward", "b local_leaf") + Function("local_leaf", "bti c\nadd x0,x0,#9\nret") +
      Function("indirect", "adr x3,local_leaf\nbr x3") + Function("external", "b public_leaf") +
      Function("public_leaf", "bti c\nret") + Function("last_call", "bl local_leaf"), big, "armv8.5-a");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto rows = Export(cli, name + ".so", dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  Require(rows.size() == 7 && manifest.contains("loaded_profile_call_handoffs"), rows.dump());
  const auto& table = manifest.at("loaded_profile_call_handoffs").at(profile);
  Require(table.at("entries") == 4 && table.at("indexed_requests") == 4 &&
          table.at("destinations") == 1 && !table.at("automatic") &&
          !table.at("binding_verified") && !table.at("global_dispatch"), table.dump());
  for (unsigned i : {0u, 1u, 6u}) {
    const auto& calls = rows[i].at("call_summary").at("calls");
    Require(calls.size() == (i ? 1u : 2u), calls.dump());
    for (const auto& edge : calls)
      Require(edge.at("function") == 2 && edge.at("profile_call_handoff") == profile &&
              edge.at("profile_call_table") == "loaded_profile_leaves" &&
              !edge.contains("profile_called_prefix") && !edge.contains("call_handoff"), edge.dump());
  }
  for (unsigned i : {3u, 4u})
    Require(!rows[i].at("call_summary").at("calls").at(0).contains("profile_call_handoff"), rows[i].dump());
  const auto base = Export(cli, name + ".so", name + "-base", 3, "arm64");
  Require(!base[0].at("call_summary").at("calls")[0].contains("profile_call_handoff"), base.dump());
  Write(name + ".cc", "#include <string_view>\nusing u64=unsigned long long;\n"
      "constexpr u64 caller=" + rows[0].at("va").dump() + "ull,forward=" + rows[1].at("va").dump() +
      "ull,entry=" + rows[2].at("va").dump() + "ull,last=" + rows[6].at("va").dump() + R"cpp(ull;
struct RegisterState {
  u64 x0=5,x30=71,landing=0;
  void branch_target_identification_at(u64 pc,unsigned kind){
    if(kind!=1||landing)throw 1;
    landing=pc;
  }
};
struct Host {
  u64 bias,returned=0;
  bool enabled=false,confirmed=false;
  explicit Host(u64 base):bias(base){}
  u64 image_load_bias()const{return bias;}
  bool supports_target_profile(std::string_view p)const{return enabled&&p=="arm64+bti";}
  bool confirm_call_handoff(const RegisterState&,u64 pc,u64 to,bool tail){
    return confirmed&&to==bias+entry&&tail==(pc==bias+forward);
  }
  void return_to(RegisterState&,u64 pc){returned=pc;}
};
)cpp" + "#include \"" + dir + "/" + table.at("path").get<string>() +
      "\"\nusing Calls=" + table.at("type").get<string>() + R"cpp(<Host>;
int main(){
  for(u64 bias:{0ull,0x20000ull})for(u64 pc:{caller+4,caller+8,forward,last}){
    Calls env(bias);
    RegisterState s;
    bool tail=pc==forward;
    auto go=[&]{return env.try_call_handoff(s,bias+pc,bias+entry,tail);};
    if(go())return 1;
    env.enabled=true;
    if(go())return 2;
    env.confirmed=true;
    if(env.try_call_handoff(s,bias+pc,bias+entry,!tail)||
       env.try_call_handoff(s,bias+pc,bias+entry+4,tail)||
       env.try_call_handoff(s,bias+caller,bias+entry,false)||s.x0!=5||s.landing||env.returned)return 3;
    if(!go()||s.x0!=14||s.landing!=bias+entry||env.returned!=71)return 4;
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void SharedProfileDestinations(const string& cli, unsigned count) {
  const auto name = "shared_profile_" + std::to_string(count);
  const auto dir = name + "-out";
  Assemble(name, ".hidden callee,partial\n" +
      Function("many", ".rept " + std::to_string(count) + "\nbl callee\n.endr\nb partial") +
      Function("callee", "bti c\nblr x3\nret") + Function("partial", "bti c\nblr x4") +
      Function("unbound", "b .Lother") + ".Lother:\nbti c\nadd x0,x0,#1\nret\n",
      false, "armv8.5-a");
  RunChecked({"aarch64-linux-gnu-ld", "-shared", name + ".o", "-o", name + ".so"});
  const auto rows = Export(cli, name + ".so", dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const auto& table = manifest.at("loaded_profile_call_handoffs").at("arm64+bti");
  Require(table.at("entries") == count + 2 && table.at("destinations") == 3 &&
          table.at("indexed_requests") == count + 1 && table.at("requires_explicit_resume"), table.dump());
  const auto& sites = rows[0].at("call_summary").at("calls");
  Require(sites.size() == count + 1, name);
  for (unsigned i = 0; i <= count; ++i) {
    const auto& site = sites.at(i);
    Require(site.at("byte_offset") == i * 4 && site.at("tail") == (i == count) &&
            site.at("profile_call_handoff") == "arm64+bti" &&
            site.at("profile_call_table") == (i == count ? "loaded_profile_prefixes" : "loaded_profile_bodies"),
            site.dump());
  }
  const auto& physical = rows[3].at("call_summary").at("calls").at(0);
  Require(physical.contains("profile_called_prefix") && !physical.contains("profile_call_table"), physical.dump());
  const auto source = Read(dir + "/" + table.at("path").get<string>());
  const auto& body = rows[1].at("semantic_verification").at("profile_body").at("open_adapter");
  const auto include = "#include \"" + body.at("path").get<string>() + "\"";
  Require(source.find(include) != string::npos && source.find(include) == source.rfind(include), name);
}

void IndexedProfileEnds(const string& cli, const string& compiler, bool big) {
  const string name = big ? "indexed_end_be" : "indexed_end_le";
  const string dir = name + "-out", profile = "arm64+bti";
  Assemble(name, Function("first", "blr x4") + Function("adjacent", "bti c\nadd x0,x0,#1\nret") +
                 Function("second", "blr x4") + ".rept 201\nnop\n.endr\n" +
                 Function("distant", "bti c\nadd x0,x0,#7\nret") +
                 Function("blocked", "blr x4") + "nop\nadd x0,x0,#1\n" +
                 Function("unreachable_leaf", "bti c\nret"), big, "armv8.5-a");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto rows = Export(cli, name + ".so", dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  Require(rows.size() == 6 && rows[0].contains("profile_extent_handoff") &&
          rows[2].contains("profile_extent_handoff") && !rows[4].contains("profile_extent_handoff") &&
          !manifest.contains("loaded_extent_handoffs"), rows.dump());
  const auto& table = manifest.at("loaded_profile_extent_handoffs").at(profile);
  Require(table.at("entries") == 2 && table.at("inert_spans") == 1 && !table.at("automatic") &&
          !table.at("binding_verified") && !table.at("global_dispatch"), table.dump());
  for (unsigned i : {0u, 2u}) {
    const auto& edge = rows[i].at("profile_extent_handoff");
    Require(edge.at("table") == "loaded_profile_leaves" && edge.at("target_profile") == profile &&
            edge.at("function") == i + 1 && edge.contains("inert_span") == bool(i) &&
            edge.at("linked_destination") == rows[i].at("va").get<uint64_t>() + 4 &&
            (!i || edge.at("inert_span").at("instructions") == 201), edge.dump());
  }
  const auto base = Export(cli, name + ".so", name + "-base", 3, "arm64");
  Require(!base[0].contains("profile_extent_handoff") && !base[2].contains("profile_extent_handoff"), base.dump());
  const auto mixed = name + "-mixed";
  Assemble(mixed, Function("before_body", "blr x4") + Function("body", "bti c\nblr x3\nret") +
                  Function("before_prefix", "blr x4") + Function("prefix", "bti c\nblr x3") +
                  Function("before_both", "blr x4") + Function("both", "add x0,x0,#1\nbti c\nblr x3\nret"),
           big, "armv8.5-a");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", mixed + ".o", "-o", mixed + ".so"});
  const auto other = Export(cli, mixed + ".so", mixed + "-out", 3);
  Require(other[0].at("profile_extent_handoff").at("table") == "loaded_profile_bodies" &&
          other[2].at("profile_extent_handoff").at("table") == "loaded_profile_prefixes" &&
          other[4].at("profile_extent_handoff").at("table") == "loaded_profile_bodies" &&
          other[4].at("extent_handoff").at("table") == "loaded_prefixes", other.dump());
  Write(name + ".cc", "#include <string_view>\nusing u64=unsigned long long;\n"
      "constexpr u64 first=" + rows[0].at("va").dump() + "ull,second=" + rows[2].at("va").dump() +
      "ull,last=" + rows[3].at("va").dump() + R"cpp(ull;
struct RegisterState {
  u64 x0=5,x30=71,landing=0;
  void branch_target_identification_at(u64 pc,unsigned kind){
    if(kind!=1||landing)throw 1;
    landing=pc;
  }
};
struct Host {
  u64 bias,returned=0;
  bool enabled=false,confirmed=false,skip=false;
  explicit Host(u64 base):bias(base){}
  u64 image_load_bias()const{return bias;}
  bool supports_target_profile(std::string_view p)const{return enabled&&p=="arm64+bti";}
  bool confirm_extent_handoff(const RegisterState&,u64 pc,u64 to){return confirmed&&to==pc+4;}
  bool confirm_inert_span(const RegisterState&,u64 from,u64 to){
    return skip&&from==bias+second+4&&to==bias+last;
  }
  void return_to(RegisterState&,u64 pc){returned=pc;}
};
)cpp" + "#include \"" + dir + "/" + table.at("path").get<string>() +
      "\"\nusing Ends=" + table.at("type").get<string>() + R"cpp(<Host>;
int main(){
  for(u64 bias:{0ull,0x20000ull}){
    Ends env(bias);
    RegisterState s;
    auto go=[&](u64 pc){return env.try_handoff(s,bias+pc,bias+pc+4);};
    if(go(first)||go(second))return 1;
    env.enabled=true;
    if(go(first)||go(second))return 2;
    env.confirmed=true;
    if(go(second)||env.try_handoff(s,bias+second,bias+last)||s.landing||s.x0!=5||env.returned)return 3;
    if(!go(first)||s.x0!=6||s.landing!=bias+first+4||env.returned!=71)return 4;
    s={};
    env.returned=0;
    env.skip=true;
    if(!go(second)||s.x0!=12||s.landing!=bias+last||env.returned!=71)return 5;
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void ProfileMachinePrefixes(const string& cli, const string& compiler, bool big, unsigned count) {
  const string name = (big ? "prefix_be" : "prefix_le") + std::to_string(count);
  Assemble(name, Function("invoke", "add x0,x0,#1\nbti c\ncbz x1,1f\nbr x3\n1: blr x4") +
                 ".rept " + std::to_string(count) + "\nnop\n.endr\n" +
                 Function("next", "add x0,x0,#7\nret") +
                 Function("missing", "add x0,x0,#2\nbti c\nblr x4") + ".inst 0xffffffff\n" +
                 Function("gated", "bti c\nadd x0,x0,#3\nblr x4") + ".inst 0xffffffff\n",
           big, "armv8.5-a");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const string dir = name + "-out", profile = "arm64+bti";
  const auto rows = Export(cli, name + ".so", dir, 3);
  const auto manifest = Json::parse(Read(dir + "/manifest.json"));
  const auto& table = manifest.at("loaded_profile_prefixes").at(profile);
  const auto& handoffs = manifest.at("loaded_profile_handoffs").at(profile);
  const auto& proof = rows.at(0).at("semantic_verification");
  const auto& prefix = proof.at("profile_prefix");
  const auto& edge = prefix.at("extent_handoff");
  Require(proof.contains("instruction_prefix") && !proof.contains("profile_body") &&
          prefix.at("resume_offset") == 20 && prefix.at("register_exits") == 1 &&
          prefix.at("jump_boundaries").at(0).at("target_register") == 3 &&
          edge.at("linked_destination").get<uint64_t>() + count * 4 == rows.at(1).at("va") &&
          edge.contains("inert_span") == bool(count) && !edge.at("automatic") &&
          !rows.at(2).at("semantic_verification").at("profile_prefix").contains("extent_handoff") &&
          table.at("entries") == 3 && handoffs.at("entries") == 1 &&
          !manifest.contains("loaded_profile_bodies"), manifest.dump());
  const auto exact = Export(cli, name + ".so", name + "-exact", 3, profile);
  const auto& gated = rows.at(3).at("semantic_verification");
  const auto& retry = gated.at("profile_prefix");
  Require(!gated.contains("instruction_prefix") && !gated.contains("profile_body") &&
          !retry.contains("extent_handoff") && retry.at("resume_offset") == 12 &&
          manifest.at("loaded_entry_coverage").at("refused").at("profile_only") == 1 &&
          Read(fs::path(dir) / retry.at("path").get<string>()) ==
              Read(fs::path(name + "-exact") /
                   exact.at(3).at("semantic_verification").at("range_prefix").at("path").get<string>()),
          gated.dump());
  const auto& selected = exact.at(0).at("extent_handoff");
  Require(selected.at("linked_destination") == edge.at("linked_destination") &&
          selected.contains("inert_span") == bool(count), selected.dump());
  if (count) {
    const auto& span = edge.at("inert_span");
    Require(span == selected.at("inert_span") && span.at("instructions") == count &&
            span.at("linked_start") == edge.at("linked_destination") &&
            span.at("linked_successor") == rows.at(1).at("va") &&
            handoffs.at("inert_spans") == 1, edge.dump());
  }
  const auto& original = exact.at(0).at("semantic_verification").at("range_prefix");
  Require(Read(fs::path(dir) / prefix.at("path").get<string>()) ==
              Read(fs::path(name + "-exact") / original.at("path").get<string>()) &&
          prefix.at("jump_boundaries") == original.at("jump_boundaries"), original.dump());
  Export(cli, name + ".so", name + "-limited", 3, "arm64");
  const auto limited = Json::parse(Read(name + "-limited/manifest.json"));
  Require(!limited.contains("loaded_profile_prefixes") && !limited.contains("loaded_profile_handoffs"), name);
  const auto include = [&](const Json& item) {
    return "#include \"" + dir + "/" + item.at("path").get<string>() + "\"\n";
  };
  Write(name + ".cc", "#include <string_view>\nusing u64=unsigned long long;\nconstexpr u64 entry=" +
      rows.at(0).at("va").dump() + "ull,span_bytes=" + std::to_string(count * 4) + R"cpp(ull;
struct RegisterState {
  u64 x0=1,x1=0,x3=44,x4=55,x30=99,landing=0;
  void branch_target_identification_at(u64 pc,unsigned option){
    if(option!=1 || landing)throw 1;
    landing=pc;
  }
};
struct Host {
  u64 base,redirected=0,jumped=0,returned=0;
  bool enabled=false,accept=false;
  unsigned checks=0;
  explicit Host(u64 bias):base(bias){}
  u64 image_load_bias() const {return base;}
  bool supports_target_profile(std::string_view p) const {return enabled && p=="arm64+bti";}
  void before_jump(RegisterState&,u64 pc,u64 target){
    if(pc!=base+entry+12)throw 2;
    jumped=target;
  }
  struct Reply {bool resumed;u64 destination;};
  Reply call_with_resume(RegisterState& s,u64 pc,u64 target){
    if(pc!=base+entry+16 || target!=55 || s.x30!=pc+4)throw 3;
    s.x30=99;
    return {true,pc+4};
  }
  void redirect(RegisterState&,u64,u64 destination){redirected=destination;}
  bool confirm_extent_handoff(const RegisterState& s,u64 from,u64 to){
    if(s.x0!=2 || from!=base+entry || to!=from+20)throw 4;
    ++checks;
    return accept;
  }
  void return_to(RegisterState&,u64 target){returned=target;}
};
struct SpanHost : Host {
  using Host::Host;
  bool allow=false;
  unsigned spans=0;
  bool confirm_inert_span(const RegisterState& s,u64 from,u64 to){
    if(s.x0!=2 || from!=base+entry+20 || to!=from+span_bytes)throw 5;
    ++spans;
    return allow;
  }
};
)cpp" + include(table) + include(handoffs) + "using Prefix=" + table.at("type").get<string>() +
      "<Host>;\nusing Legacy=" + handoffs.at("type").get<string>() + "<Host>;\nusing Handoff=" +
      handoffs.at("type").get<string>() + R"cpp(<SpanHost>;
int main(){
  for(u64 base:{0ull,0x100000000ull})for(bool jump:{false,true}){
    Prefix prefix(base);
    Handoff handoff(base);
    RegisterState s;
    s.x1=jump;
    const auto pc=base+entry,end=pc+20;
    if(prefix.try_prefix(s,pc) || s.x0!=1 || s.landing)return 1;
    prefix.enabled=true;
    if(!prefix.try_prefix(s,pc) || s.x0!=2 || s.landing!=pc+4)return 2;
    if(jump){
      if(prefix.jumped!=44 || prefix.redirected || s.x30!=99)return 3;
      continue;
    }
    if(prefix.jumped || prefix.redirected!=end || handoff.try_handoff(s,pc,end))return 4;
    handoff.enabled=true;
    if(handoff.try_handoff(s,pc+4,end) || handoff.try_handoff(s,pc,end+4) || handoff.checks)return 5;
    if(handoff.try_handoff(s,pc,end) || handoff.checks!=1 || s.x0!=2)return 6;
    handoff.accept=true;
    if(span_bytes){
      Legacy legacy(base);
      legacy.enabled=legacy.accept=true;
      if(legacy.try_handoff(s,pc,end) || s.x0!=2 || legacy.returned)return 8;
      if(handoff.try_handoff(s,pc,end+span_bytes) || handoff.checks!=1 || handoff.spans)return 9;
      if(handoff.try_handoff(s,pc,end) || handoff.spans!=1 || handoff.returned || s.x0!=2)return 10;
      handoff.allow=true;
    }
    if(!handoff.try_handoff(s,pc,end) || s.x0!=9 || handoff.returned!=99 ||
       handoff.checks!=(span_bytes?3:2) || handoff.spans!=(span_bytes?2:0))return 7;
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunChecked({compiler, name + "-host.o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void EffectfulGaps(const string& cli, bool big) {
  const string name = big ? "effects_be" : "effects_le";
  string text;
  unsigned index = 0;
  for (const string instruction : {"add x0,x0,#1", "mov w0,w0", "cmp x0,x1", "ldr xzr,[x1]",
                                   "yield", "bti c", "b 1f", ".word 0xd503201f"}) {
    text += Function("caller_" + std::to_string(index++), "blr x3") + ".rept 100\nnop\n.endr\n" +
            instruction + "\n1: .rept 100\nnop\n.endr\n";
  }
  Assemble(name, text + Function("finish", "ret"), big, "armv8.5-a");
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto rows = Export(cli, name + ".so", name + "-out", 3, "arm64+bti");
  Require(rows.size() == index + 1 && rows.at(index).contains("source"), rows.dump());
  for (unsigned i = 0; i < index; ++i)
    Require(rows.at(i).at("semantic_verification").contains("range_prefix") &&
            !rows.at(i).contains("extent_handoff"), rows.at(i).dump());
}

void Profile(const string& cli, const string& compiler) {
  Assemble("probe", Function("probe", "cnt x0,x1\nret"), false, "armv8-a+cssc");
  fs::rename("probe.o", "probe.abc");
  const string profile = "arm64+cssc";
  const auto report = Json::parse(RunChecked({cli, "i", "--json", "probe.abc", "--target-profile", profile}));
  Require(report.at("profile") == profile && report.at("profile_origin") == "explicit" &&
              report.at("functions") == 1, "probe profile");
  const auto rows = Export(cli, "probe.abc", "probe-source", 0, profile);
  Require(rows.size() == 1 && rows.at(0).contains("source"), "expected one probe source");
  const auto automatic = Json::parse(RunChecked({cli, "d", "--json", "probe.abc", "-o", "probe-auto"}));
  Require(automatic.at("strict_written") == 0 && automatic.at("conditional_readings") == 1 &&
          automatic.at("recovery_levels").at("conservative") == 1, automatic.dump());
  const auto inferred = Export(cli, "probe.abc", "probe-strict", 3);
  const auto& conditional = inferred.at(0).at("conditional_reading");
  Require(!conditional.at("fragment").get<bool>() && !conditional.at("executable").get<bool>() &&
          conditional.at("observed_extensions") == Json::array({"cssc"}) &&
          conditional.at("suggested_target_profile") == profile &&
          inferred.at(0).at("refused") == "requires_cssc", inferred.dump());
  const auto constrained = Export(cli, "probe.abc", "probe-base", 3, "arm64");
  Require(!constrained.at(0).contains("conditional_reading") &&
          !constrained.at(0).at("semantic_verification").contains("profile_leaf"), constrained.dump());
  Assemble("profile_leaf", Function("entry", "bti c\ncnt x0,x1\nret"), false, "armv8.5-a+cssc");
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "profile_leaf.o", "-o", "profile_leaf.so"});
  const auto automatic_leaf = Export(cli, "profile_leaf.so", "leaf-auto", 3);
  const auto& entry = automatic_leaf.at(0);
  const auto& proof = entry.at("semantic_verification");
  Require(!entry.contains("source") && !entry.contains("open_adapter") && !proof.at("strict").get<bool>() &&
          proof.contains("profile_leaf"), entry.dump());
  const auto& leaf = proof.at("profile_leaf");
  Require(leaf.at("target_profile") == "arm64+cssc+bti" && !leaf.at("global_dispatch").get<bool>(),
          leaf.dump());
  const auto explicit_leaf = Export(cli, "profile_leaf.so", "leaf-explicit", 0,
                                    leaf.at("target_profile").get<string>());
  const auto definition = Read(fs::path("leaf-auto") / leaf.at("path").get<string>());
  Require(definition.ends_with(Read(fs::path("leaf-explicit") / explicit_leaf.at(0).at("source").get<string>())),
          definition);
  Write("profile-host.cc", R"cpp(
#include <bit>
using u64=unsigned long long;
using u32=unsigned;
using std::popcount;
struct RegisterState {
  u64 x0=55,x1=0x8000000000000003ull;
  unsigned checks=0;
  bool deny=false;
  void branch_target_identification(unsigned option) {
    if (option!=1 || ++checks!=1) throw 1;
    if (deny) throw 2;
  }
};
)cpp" + definition + R"cpp(
int main(){
  RegisterState s;
  function_0(s);
  if (s.x0!=3 || s.checks!=1) return 1;
  RegisterState t;
  t.deny=true;
  try { function_0(t); return 2; }
  catch (int error) { return error!=2 || t.x0!=55 || t.checks!=1; }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-O2", "-c", "profile-host.cc", "-o", "profile-host.o"});
  RunChecked({compiler, "profile-host.o", "-o", "profile-host"});
  RunChecked({"./profile-host"});
  Assemble("profile_call", Function("call", "bti c\nblr x3\nret"), false, "armv8.5-a");
  const auto calls = Export(cli, "profile_call.o", "leaf-call", 3);
  Require(!calls.at(0).at("semantic_verification").contains("profile_leaf"), calls.dump());
  Assemble("retry_call", Function("call", "add x0,x0,#1\ncnt x0,x1\nblr x3\nret"), false, "armv8.5-a+cssc");
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "retry_call.o", "-o", "retry_call.so"});
  const auto shared = Export(cli, "retry_call.so", "call-auto", 3);
  const auto& suggestion = shared.at(0).at("conditional_reading");
  Require(!suggestion.at("executable").get<bool>() &&
          shared.at(0).at("refused") == "requires_cssc" &&
          suggestion.at("suggested_target_profile") == profile, shared.dump());
  const auto retried = Export(cli, "retry_call.so", "call-explicit", 3,
                              suggestion.at("suggested_target_profile").get<string>());
  Require(retried.at(0).at("refused") == "unproven_register_target" &&
          !retried.at(0).contains("source") && !retried.at(0).contains("conditional_reading"), retried.dump());
  Assemble("hints", Function("entry", "add w0,w0,#1\npaciasp\nadd w0,w0,#2\nautiasp\nret\nbti c"),
           false, "armv8.5-a");
  const auto hints = Export(cli, "hints.o", "hint-out", 3);
  const auto& view = hints.at(0).at("conditional_reading");
  const auto text = Read(fs::path("hint-out") / view.at("path").get<string>());
  Require(view.at("observed_extensions") == Json::array({"pauth"}) &&
          text.find("sign_link") != string::npos && text.find("authenticate_link") != string::npos &&
          text.find(" + 2u") != string::npos, text);
  RunChecked({"aarch64-linux-gnu-ld", "-s", "-e", "entry", "hints.o", "-o", "stripped-hints"});
  const auto discovered = Export(cli, "stripped-hints", "discovered-hints", 3);
  Require(discovered.size() == 1 && discovered.at(0).at("conditional_reading").at("inferred_ranges") &&
          !discovered.at(0).at("conditional_reading").contains("suggested_target_profile") &&
          !discovered.at(0).contains("source"), discovered.dump());
  RunChecked({cli, "i", "--target-profile=arm64", "--target-profile", profile, "probe.abc"}, 2);
}

void PlatformRegister(const string& cli, const string& compiler, const string& include) {
  for (bool big : {false, true}) {
    const string stem = big ? "scratch-big" : "scratch-little";
    const auto writers = stem + "-writers";
    const string save = "str x30,[sp,#-16]!\n";
    const string restore = "ldr x30,[sp],#16\nret";
    Assemble(writers,
        Function("dependent", save + "bl .Lplatform_writer\n" + restore) +
        Function("ordinary", save + "bl .Lordinary_writer\n" + restore) +
        Function("platform_writer", ".Lplatform_writer:\nmov x18,x1\nstr x18,[x0]\nstr x1,[x0,#8]\nret") +
        Function("ordinary_writer", ".Lordinary_writer:\nstr x1,[x0]\nstr x1,[x0,#8]\nret") +
        Function("shared", save + "bl .Lplatform_writer\n" + restore), big);
    const auto selected = Export(cli, writers + ".o", writers + "-selected", 3);
    const auto explicit_rows = Export(cli, writers + ".o", writers + "-scratch", 3, "arm64+x18-scratch");
    const auto& dependent = selected.at(0);
    Require(dependent.at("refused") == "unproven_callee" && !dependent.contains("checked_return") &&
            !dependent.at("semantic_verification").contains("profile_checked_leaf") &&
            dependent.contains("conditional_reading") && selected.at(1).contains("checked_return") &&
            !selected.at(1).contains("conditional_reading"), selected.dump());
    const auto& conditional_writer = dependent.at("conditional_reading");
    Require(conditional_writer.at("requires_caller_saved_platform_register") == 18 &&
            conditional_writer.at("requires_checked_return").at("registers") == Json::array({30}) &&
            Read(fs::path(writers + "-selected") / conditional_writer.at("path").get<string>()).ends_with(
                Read(fs::path(writers + "-scratch") /
                     explicit_rows.at(0).at("checked_return").at("path").get<string>())), dependent.dump());
    const auto directory = fs::path(writers + "-selected");
    const auto report = Json::parse(Read(directory / "manifest.json"));
    Require(report.contains("profile_dependencies"), selected.dump());
    const auto& module = report.at("profile_dependencies");
    Require(module.at("definitions").size() == 1 && module.at("definitions")[0].at("function") == 2 &&
            module.at("definitions")[0].at("targets").empty() &&
            module.at("target_profile") == "arm64+x18-scratch" && !module.at("global_dispatch").get<bool>(),
            module.dump());
    Require(Read(directory / module.at("path").get<string>()).find(
                Read(fs::path(writers + "-scratch") / explicit_rows.at(2).at("source").get<string>())) != string::npos,
            module.dump());
    string program = R"cpp(
using u64 = unsigned long long;
using u32 = unsigned;
struct RegisterState {
  u64 x0=0,x1=7,x18=0,x30=71,sp=32,slot=0;
  unsigned writes=0;
  u64 function_address(unsigned i) { return 256+i*64; }
  template<unsigned Bits> void store_ORDER(u64 addr,u64 value,bool,bool) {
    static_assert(Bits==64);
    if (++writes>3) throw 1;
    if (addr==16) slot=value;
  }
  template<unsigned Bits> u64 load_ORDER(u64 addr,bool,bool) {
    static_assert(Bits==64);
    if (addr!=16) throw 2;
    return slot;
  }
};
)cpp";
    while (program.find("_ORDER") != string::npos)
      program.replace(program.find("_ORDER"), 6, big ? "_be" : "_le");
    for (unsigned i : {0u, 4u}) {
      const auto& row = selected.at(i);
      const auto& checked = row.at("semantic_verification").at("profile_checked_call");
      Require(!row.contains("source") && !row.contains("checked_return") &&
              checked.at("targets") == Json::array({2}) && checked.at("on_false") == "stop_with_actual_state" &&
              checked.at("requires_checked_return") == conditional_writer.at("requires_checked_return") &&
              checked.at("entry") == "checked_function_" + std::to_string(i) &&
              !checked.at("global_dispatch").get<bool>(), row.dump());
      const auto path = directory / checked.at("path").get<string>();
      Require(Read(path).ends_with(Read(fs::path(writers + "-scratch") /
          explicit_rows.at(i).at("checked_return").at("path").get<string>())), row.dump());
      program += "#include \"" + path.string() + "\"\n";
    }
    Write(writers + ".cc", program + R"cpp(
int main() {
  RegisterState s;
  if (!checked_function_0(s) || s.x30!=71 || s.x18!=7 || s.sp!=32 || s.writes!=3) return 1;
  RegisterState t;
  t.x0=8;
  if (checked_function_4(t) || t.x30!=7 || t.x18!=7 || t.sp!=32 || t.writes!=3) return 2;
}
)cpp");
    RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", writers + ".cc", "-o", writers + "-host.o"});
    RunChecked({compiler, writers + "-host.o", "-o", writers + "-host"});
    RunChecked({"./" + writers + "-host"});
    std::map<string, string> alternatives, profile_leaves, guarded_leaves;
    string call_module;
    Assemble(stem, Function("wide", ".Lwide:\nadd x18,x0,x1\nmov x0,x18\nret") +
                   Function("narrow", "mov w18,w0\nmov x0,x18\nret") +
                   Function("preserved", "mov x19,x0\nret") +
                   Function("both", "mov x18,x0\nmov x19,x1\nret") +
                   Function("after", "mov x18,x0\neor x0,x18,x1\nret") +
                   Function("early", "mov x18,x1\nstr x30,[sp,#-16]!\nstr x1,[x0]\nldr x30,[sp],#16\nret") +
                   Function("late", "str x30,[sp,#-16]!\nstr x1,[x0]\nldr x30,[sp],#16\nmov w18,w1\nret") +
                   Function("lane", "str d9,[sp,#-16]!\nstr x1,[x0]\nldr d9,[sp],#16\nmov x18,x0\nret") +
                   Function("damaged", "mov x18,x1\nstr x30,[sp,#-16]!\nstr x1,[sp]\nldr x30,[sp],#16\nret") +
                   Function("caller", "str x30,[sp,#-16]!\nmov x18,x0\nbl .Lwide\n"
                                      "mov x0,x18\nldr x30,[sp],#16\nret") + ".hidden wide\n", big);
    for (const string profile : {"", "linux-arm64", "arm64+x18-scratch", "linux-arm64+cssc+x18-scratch"}) {
      const bool scratch = profile.ends_with("+x18-scratch");
      const auto dir = stem + "-" + profile;
      const auto rows = Export(cli, stem + ".o", dir, 3, profile);
      const auto manifest = Json::parse(Read(fs::path(dir) / "manifest.json"));
      Require(manifest.at("profile") == (profile.empty() ? "arm64" : profile), dir);
      Require(rows.size() == 10, dir);
      std::map<string, string> ids;
      string bodies;
      for (const auto& row : rows) {
        const auto symbol = row.at("symbol").get<string>();
        const bool guarded = symbol == "early" || symbol == "late" || symbol == "lane";
        const bool conditional = profile.empty() && symbol != "both" && symbol != "preserved" &&
                                 symbol != "damaged";
        Require(row.contains("conditional_reading") == conditional, row.dump());
        const auto& verification = row.at("semantic_verification");
        const bool independent = conditional && !guarded && symbol != "caller";
        Require(verification.contains("profile_call") == (conditional && symbol == "caller"), row.dump());
        if (verification.contains("profile_call")) {
          const auto& call = verification.at("profile_call");
          const auto& module = manifest.at("profile_dependencies");
          Require(call.at("path") == module.at("path") && call.at("entry") == row.at("id") &&
                  call.at("target_profile") == "arm64+x18-scratch" && call.at("targets") == Json::array({0}) &&
                  call.at("requires_caller_saved_platform_register") == 18 &&
                  !call.at("global_dispatch").get<bool>() && !verification.at("strict").get<bool>() &&
                  module.at("definitions").size() == 2, row.dump());
          call_module = Read(fs::path(dir) / call.at("path").get<string>());
        }
        Require(verification.contains("profile_leaf") == independent, row.dump());
        Require(verification.contains("profile_checked_leaf") == (conditional && guarded), row.dump());
        if (independent) {
          const auto& leaf = verification.at("profile_leaf");
          const auto definition = Read(fs::path(dir) / leaf.at("path").get<string>());
          Require(leaf.at("target_profile") == "arm64+x18-scratch" &&
                  leaf.at("requires_caller_saved_platform_register") == 18 &&
                  !verification.at("strict").get<bool>() && !leaf.at("global_dispatch").get<bool>() &&
                  definition.find("Requires caller-saved platform register 18") != string::npos, row.dump());
          profile_leaves.emplace(symbol, definition);
        }
        if (conditional) {
          const auto& view = row.at("conditional_reading");
          const auto text = Read(fs::path(dir) / view.at("path").get<string>());
          Require(view.at("requires_caller_saved_platform_register") == 18 &&
                  !view.contains("observed_extensions") && !view.at("fragment").get<bool>() &&
                  !view.at("executable").get<bool>() && !row.contains("source") &&
                  text.find("Assumes register 18 is caller-saved") != string::npos, row.dump() + text);
          Require(view.contains("requires_checked_return") == guarded, row.dump());
          if (guarded) {
            const auto& check = view.at("requires_checked_return");
            const auto& leaf = verification.at("profile_checked_leaf");
            Require(leaf.at("target_profile") == "arm64+x18-scratch" &&
                    leaf.at("requires_caller_saved_platform_register") == 18 &&
                    leaf.at("entry") == "checked_" + row.at("id").get<string>() &&
                    leaf.at("requires_checked_return") == check && leaf.at("on_false") == "stop_with_actual_state" &&
                    !leaf.at("global_dispatch").get<bool>() && !verification.at("strict").get<bool>(), row.dump());
            guarded_leaves.emplace(symbol, Read(fs::path(dir) / leaf.at("path").get<string>()));
            Require(check.at("stack_pointer") && check.at("registers") == Json::array({30}) &&
                    check.value("vector_low64", Json::array()) ==
                        (symbol == "lane" ? Json::array({9}) : Json::array()) &&
                    text.find("Do not resume") != string::npos, row.dump());
          }
          alternatives.emplace(symbol, text);
        }
        if (guarded || symbol == "damaged") {
          const bool early = symbol == "early" || symbol == "damaged";
          Require(!row.contains("source") && row.contains("checked_return") == (guarded && scratch) &&
                  row.at("refused") == (early && !scratch ? "platform_register_modified" :
                      symbol == "lane" ? "preserved_register_modified" : "link_register_modified"), row.dump());
          if (guarded && scratch) {
            const auto text = Read(fs::path(dir) / row.at("checked_return").at("path").get<string>());
            Require(!text.empty() && alternatives.at(symbol).ends_with(text), row.dump());
            Require(guarded_leaves.at(symbol).ends_with(text), row.dump());
            if (symbol != "lane") {
              bodies += guarded_leaves.at(symbol) + "\n";
              ids.emplace(symbol, row.at("checked_return").at("entry").get<string>());
            }
          }
          continue;
        }
        if (symbol == "preserved" || (scratch && symbol == "both")) {
          Require(row.at("refused") == "preserved_register_modified", row.dump());
        } else if (scratch) {
          Require(row.contains("source"), row.dump());
          ids.emplace(row.at("symbol").get<string>(), row.at("id").get<string>());
          const auto body = Read(fs::path(dir) / row.at("source").get<string>());
          Require(!body.empty() && alternatives.at(symbol).ends_with(body), row.dump());
          if (symbol != "caller") Require(profile_leaves.at(symbol).ends_with(body), row.dump());
          if (symbol == "caller" || symbol == "wide")
            Require(call_module.find(body) != string::npos, row.dump());
          bodies += body + "\n";
        } else if (row.at("symbol") != "caller") {
          Require(row.at("refused") == "platform_register_modified", row.dump());
        } else {
          Require(!row.contains("source"), row.dump());
        }
      }
      if (!scratch || profile.starts_with("linux-")) continue;
      string host = R"cpp(
using u64 = unsigned long long;
using u32 = unsigned;
struct RegisterState {
  u64 x0=9, x1=7, x18=99, x30=100, sp=32, slot=0;
  u64 function_address(unsigned) { return 200; }
  template<unsigned Bits> void store_ORDER(u64 addr,u64 v,bool,bool) {
    static_assert(Bits == 64);
    if (addr == 8) return;
    if (addr != 16) throw 1;
    slot=v;
  }
  template<unsigned Bits> u64 load_ORDER(u64 addr,bool,bool) {
    static_assert(Bits == 64);
    if (addr != 16) throw 2;
    return slot;
  }
};
)cpp";
      while (host.find("_ORDER") != string::npos) host.replace(host.find("_ORDER"), 6, big ? "_be" : "_le");
      Write(stem + "-module.cc", host + "#include \"" + stem + "-/profile-dependencies.inc\"\n"
            "int main(){ RegisterState s; " + ids.at("caller") + "(s);\n"
            "return s.x0!=16 || s.x18!=16 || s.x30!=100 || s.sp!=32; }\n");
      RunChecked({"ccache", compiler, "-std=c++20", "-c", stem + "-module.cc", "-o", stem + "-module.o"});
      RunChecked({compiler, stem + "-module.o", "-o", stem + "-module"});
      RunChecked({"./" + stem + "-module"});
      host += bodies + "int main(){ RegisterState s; " + ids.at("caller") + "(s);\n"
              "if (s.x0!=16 || s.x18!=16 || s.x30!=100 || s.sp!=32) return 1;\n"
              "s.x0=8; if (!" + ids.at("early") + "(s) || !" + ids.at("late") +
              "(s) || s.x18!=7 || s.sp!=32 || s.x30!=100) return 3;\n"
              "s.x0=16; if (" + ids.at("early") + "(s) || s.x30!=7) return 4;\n"
              "s.x30=100; if (" + ids.at("late") + "(s) || s.x30!=7) return 5;\n"
              "s.x0=0x100000003ull; " + ids.at("narrow") + "(s);\n"
              "return s.x18!=3 || s.x0!=3; }\n";
      Write(stem + ".cc", host);
      RunChecked({"ccache", compiler, "-std=c++20", "-c", stem + ".cc", "-o", stem + "-host.o"});
      RunChecked({compiler, stem + "-host.o", "-o", stem + "-host"});
      RunChecked({"./" + stem + "-host"});
    }
  }
}

void MappingRequests(const string& cli) {
  Assemble("mapping",
      Function("reserve", "mov x1,x0\nmov x0,#0\nmov x2,#3\nmov x3,#34\nmov x4,#-1\n"
                          "mov x5,#0\nmov x8,#222\nsvc #0\nsvc #0\nret") +
      Function("raw_map", "mov x8,#222\nsvc #0\nret") +
      Function("normalized", "mov x8,#222\nsvc #0\ncmp x0,#0\ncsel x0,x0,xzr,ge\nret") +
      Function("reverse_map", "mov x8,#222\nsvc #0\nmov x9,x0\ncmp x9,#0\ncsel x0,xzr,x9,mi\nret") +
      Function("split_map", "mov x8,#222\nsvc #0\ntbz x0,#63,1f\nmov x0,#0\n1: ret") +
      Function("two_returns", "mov x8,#222\nsvc #0\ncmp x0,#0\nb.lt 1f\nret\n1: mov x0,#0\nret") +
      Function("stale_flags", "mov x8,#222\nsvc #0\ncmp x0,#0\ncmp x1,#0\ncsel x0,x0,xzr,ge\nret") +
      Function("wrong_sign", "mov x8,#222\nsvc #0\ncmp x0,#0\ncsel x0,x0,xzr,lt\nret") +
      Function("narrow_map", "mov x8,#222\nsvc #0\ncmp w0,#0\ncsel x0,x0,xzr,ge\nret") +
      Function("map_bypass", "cbz x1,1f\nmov x8,#222\nsvc #0\n1: ret") +
      Function("map_loop", "mov x8,#222\nsvc #0\n1: cbz x1,2f\nmov x0,#7\nb 1b\n2: ret") +
      Function("discard", "cbz x2,1f\nmov w8,#215\nb 2f\n1: mov x8,#215\n2: svc #0\nret") +
      Function("copy_status", "mov x8,#215\nsvc #0\nmov x9,x0\nmov x0,#7\ncbz x9,1f\nudf #1\n1: ret") +
      Function("negative", "mov x8,#215\nsvc #0\ncbz x0,1f\nret\n1: udf #1") +
      Function("same_edge", "mov x8,#215\nsvc #0\ncbz x0,1f\n1: ret") +
      Function("both_return", "mov x8,#215\nsvc #0\ncbnz x0,1f\nret\n1: mov x0,#0\nret") +
      Function("bypass", "cbz x2,1f\nmov x8,#215\nsvc #0\ncbnz x0,2f\n1: ret\n2: udf #1") +
      Function("narrow_check", "mov x8,#215\nsvc #0\ncbz w0,1f\nudf #1\n1: ret") +
      Function("lost_status", "mov x8,#215\nsvc #0\nmov x0,#0\ncbz x0,1f\nudf #1\n1: ret") +
      Function("repeat_check", "1: mov x8,#215\nsvc #0\ncbnz x0,1b\nret") +
      Function("backedge", "mov x8,#215\nsvc #0\n1: cbz x2,2f\nmov x0,#0\nmov x2,#0\nb 1b\n"
                           "2: cbnz x0,3f\nret\n3: udf #1") +
      Function("stale", "mov x8,#215\nsvc #0\nmov x9,x0\nmov x8,#215\nsvc #0\ncbz x9,1f\nudf #1\n1: ret") +
      Function("ambiguous", "mov x8,#215\ncbz x2,1f\nmov x8,#222\n1: svc #0\nret") +
      Function("other", "mov x8,#222\nsvc #1\nret") +
      Function("unknown", "mov x8,x2\nsvc #0\nret"));
  for (const auto& row : Export(cli, "mapping.o", "ordinary", 0))
    Require(!row.contains("mapping_requests"), "ELF does not imply Linux");
  Entries entries;
  for (const auto& row : Export(cli, "mapping.o", "linux", 0, "linux-arm64+cssc"))
    entries.emplace(row.at("symbol").get<string>(), row);
  const auto& maps = entries.at("reserve").at("mapping_requests");
  Require(maps.size() == 1 && maps[0].at("offset") == 28 && maps[0].at("action") == "map" &&
          maps[0].at("address").at("constant") == 0 && maps[0].at("length").at("entry_register") == 0 &&
          maps[0].at("flags").at("constant") == 34 && maps[0].at("protection").at("constant") == 3 &&
          maps[0].at("descriptor").at("constant") == UINT64_MAX &&
          maps[0].at("file_offset").at("constant") == 0, maps.dump());
  for (auto name : {"raw_map", "normalized", "reverse_map", "split_map", "two_returns"}) {
    const auto& request = entries.at(name).at("mapping_requests").at(0);
    const auto& result = request.at("result_on_normal_return");
    Require(result.at("register") == 0 && result.at("bits") == 64 &&
            result.at("transform") == (string(name) == "raw_map" ? "identity" : "negative_to_zero") &&
            !request.contains("on_normal_return"), request.dump());
  }
  for (auto name : {"stale_flags", "wrong_sign", "narrow_map", "map_bypass", "map_loop", "reserve"})
    Require(!entries.at(name).at("mapping_requests").at(0).contains("result_on_normal_return"), name);
  const auto& releases = entries.at("discard").at("mapping_requests");
  Require(releases.size() == 1 && releases[0].at("action") == "unmap" &&
          releases[0].at("address").at("entry_register") == 0 &&
          releases[0].at("length").at("entry_register") == 1 &&
          !releases[0].contains("flags"), releases.dump());
  for (const auto* name : {"ambiguous", "other", "unknown"})
    Require(!entries.at(name).contains("mapping_requests"), name);
  for (const auto* name : {"copy_status", "repeat_check", "negative"}) {
    const auto& request = entries.at(name).at("mapping_requests").at(0);
    Require(request.at("on_normal_return") == (string(name) == "negative" ? "failed" : "succeeded"),
            entries.at(name).dump());
  }
  for (const auto* name : {"discard", "same_edge", "both_return", "bypass", "narrow_check",
                            "lost_status", "backedge", "stale", "reserve"}) {
    for (const auto& request : entries.at(name).at("mapping_requests"))
      Require(!request.contains("on_normal_return"), entries.at(name).dump());
  }
}

void ForwardedMappings(const string& cli, const string& compiler) {
  // Reverse the address order to exercise both first-use and published proofs.
  const auto leaf = Function("dispose", "mov x8,#215\nsvc #0\ncbz x0,1f\nudf #1\n1: ret") +
      Function("map_raw", "mov x8,#222\nsvc #0\nret") +
      Function("map_adjust", "mov x8,#222\nsvc #0\ncmp x0,#0\ncsel x0,x0,xzr,ge\nret") +
      Function("map_lost", "mov x8,#222\nsvc #0\nmov x0,x1\nret");
  const auto wrappers =
      Function("map_outer", "mov x6,x7\nb map_adapter") +
      Function("map_adapter", "mov x0,#0\nmov x1,x6\nmov x2,#3\nmov x3,#34\n"
                              "mov x4,#-1\nmov x5,x2\nb map_raw") +
      Function("map_tail", "mov x5,x6\nmov x4,x3\nmov w2,w1\nb map_adjust") +
      Function("map_bypass", "cbz x1,1f\nb map_raw\n1: ret") +
      Function("map_frame", "sub sp,sp,#16\nb map_raw") +
      Function("map_call", "stp x29,x30,[sp,#-16]!\nbl map_raw\nldp x29,x30,[sp],#16\nret") +
      Function("mapping_sequence", "stp x29,x30,[sp,#-16]!\nbl map_raw\nbl dispose\nbl map_raw\n"
                                   "ldp x29,x30,[sp],#16\nret") +
      Function("mapping_unknown", "stp x29,x30,[sp,#-16]!\nblr x6\nbl map_raw\n"
                                  "ldp x29,x30,[sp],#16\nret") +
      Function("map_no_result", "b map_lost") +
      Function("outer", "mov x2,x4\nb adapter") +
      Function("adapter", "mov x0,x2\nmov x1,#4096\nb dispose") +
      Function("identity", "b dispose") +
      Function("truncate", "mov w0,w2\nb dispose") +
      Function("different", "cbz x4,1f\nmov x0,x2\nb 2f\n1: mov x0,x3\n2: b dispose") +
      Function("bypass_tail", "cbz x2,1f\nb dispose\n1: ret") +
      Function("ordinary_call", "stp x29,x30,[sp,#-16]!\nbl adapter\nldp x29,x30,[sp],#16\nret") +
      Function("bad_frame", "sub sp,sp,#16\nb dispose") +
      Function("unchecked_tail", "b unchecked") +
      Function("unchecked", "mov x8,#215\nsvc #0\nret") +
      Function("fragment_tail", "b fragment") +
      Function("fragment", "mov x8,#215\nsvc #0\ncbnz x0,1f\nret\n1: mov x8,#93\nsvc #0");
  for (const bool first : {false, true}) {
    const string stem = first ? "first_leaf" : "first_caller";
    Assemble(stem, first ? leaf + wrappers : wrappers + leaf);
    RunChecked({"aarch64-linux-gnu-ld", "-e", "outer", stem + ".o", "-o", stem});
    Entries entries;
    for (const auto& item : Export(cli, stem, stem + "-out", 3, "linux-arm64"))
      entries.emplace(item.at("symbol").get<string>(), item);
    for (const auto* name : {"map_outer", "map_adapter", "map_tail"}) {
      const auto& row = entries.at(name);
      Require(row.contains("source") && row.at("mapping_requests").size() == 1, row.dump());
      const auto& map = row.at("mapping_requests").at(0);
      const bool adjusted = string(name) == "map_tail";
      Require(map.at("action") == "map" && !map.contains("on_normal_return") &&
              map.at("forwarded_from").at("function") == entries.at(adjusted ? "map_adjust" : "map_raw").at("id") &&
              map.at("forwarded_from").at("offset") == 4 &&
              map.at("result_on_normal_return").at("transform") ==
                  (adjusted ? "negative_to_zero" : "identity"), map.dump());
      if (adjusted) {
        Require(map.at("file_offset").at("entry_register") == 6 &&
                map.at("descriptor").at("entry_register") == 3 && !map.contains("protection"), map.dump());
      } else {
        Require(map.at("length").at("entry_register") == (string(name) == "map_outer" ? 7 : 6) &&
                map.at("address").at("constant") == 0 && map.at("protection").at("constant") == 3 &&
                map.at("flags").at("constant") == 34 && map.at("descriptor").at("constant") == UINT64_MAX &&
                map.at("file_offset").at("constant") == 3, map.dump());
      }
    }
    for (auto name : {"map_call", "map_frame", "map_bypass", "map_no_result"})
      Require(entries.at(name).contains("refused") && !entries.at(name).contains("mapping_requests"),
              entries.at(name).dump());
    const auto& target = entries.at("dispose");
    Require(!target.at("mapping_requests").at(0).contains("forwarded_from"), target.dump());
    for (const auto* name : {"outer", "adapter", "identity", "truncate", "different"}) {
      const auto& entry = entries.at(name);
      Require(entry.contains("source") && entry.at("mapping_requests").size() == 1, entry.dump());
      const auto& request = entry.at("mapping_requests").at(0);
      Require(request.at("forwarded_from").at("function") == target.at("id") &&
              request.at("forwarded_from").at("offset") == 4 &&
              request.at("on_normal_return") == "succeeded", entry.dump());
      const string caller = name;
      if (caller == "outer" || caller == "adapter") {
        Require(request.at("offset") == (caller == "outer" ? 4 : 8) &&
                request.at("address").at("entry_register") == (caller == "outer" ? 4 : 2) &&
                request.at("length").at("constant") == 4096, entry.dump());
      } else {
        Require(request.at("length").at("entry_register") == 1, entry.dump());
        if (caller == "identity")
          Require(request.at("address").at("entry_register") == 0 && request.at("offset") == 0,
                  entry.dump());
        else
          Require(!request.contains("address"), entry.dump());
      }
    }
    for (const auto* name : {"bypass_tail", "ordinary_call", "bad_frame", "unchecked_tail", "fragment_tail"}) {
      const auto& entry = entries.at(name);
      Require(entry.contains("refused") && !entry.contains("mapping_requests"), entry.dump());
    }
    const auto ordinary = PartialExport(cli, stem, stem + "-ordinary");
    for (const auto* name : {"mapping_sequence", "mapping_unknown", "ordinary_call", "map_call"}) {
      const auto& entry = entries.at(name);
      const auto& base = ordinary.at(name);
      const auto& calls = entry.at("reading").at("calls");
      const auto path = entry.at("reading").at("path").get<string>();
      auto text = Read(fs::path(stem + "-out") / path);
      Require(!entry.contains("mapping_requests") && entry.at("call_summary") == base.at("call_summary") &&
              entry.at("refused") == base.at("refused"), entry.dump());
      std::size_t observed = 0;
      for (const auto& call : calls) {
        if (call.contains("target_register")) {
          Require(!call.contains("callee_mapping"), call.dump());
          continue;
        }
        const auto target = call.at("entry_symbol").get<string>();
        const string action = target == "map_raw" ? "map" : "unmap";
        Require(call.at("callee_mapping") == Json{{"scope", "function"}, {"diagnostic_only", true},
                {"requests", Json::array({action})}}, call.dump());
        const auto line = "// Call +" + call.at("byte_offset").dump() + " may request " + action + " in callee.\n";
        const auto where = text.find(line);
        Require(where != string::npos, text);
        text.erase(where, line.size());
        ++observed;
      }
      Require(observed == (string(name) == "mapping_sequence" ? 3u : 1u) &&
              text == Read(fs::path(stem + "-ordinary") / path), text);
    }
    Require(ordinary.at("identity").contains("refused"), "unexpected implicit disposal contract");
    for (const auto* name : {"map_raw", "map_adapter", "map_outer"}) {
      const auto& generic = ordinary.at(name);
      Require(generic.contains("source") && !generic.contains("mapping_requests") &&
              generic.at("call_summary").at("entry_guarantees").empty() &&
              Read(fs::path(stem + "-ordinary") / generic.at("source").get<string>()) ==
                  Read(fs::path(stem + "-out") / entries.at(name).at("source").get<string>()),
              "generic state transfer must not depend on Linux mapping semantics: " + generic.dump());
    }
    string host = R"cpp(
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState {
  u64 x0 = 0, x1 = 0, x2 = 0, x4 = 0x100002000ull, x8 = 0, result = 0;
  u64 x3 = 0, x5 = 0, x6 = 0, x7 = 8192;
  unsigned calls = 0;
  void supervisor_call(u32 imm) {
    if (x8 == 222) {
      if (imm || x0 || x1 != 8192 || x2 != 3 || x3 != 34 || x4 != ~u64{0} || x5 != 3) throw 3u;
      ++calls;
      x0 = result;
      return;
    }
    if (imm || x8 != 215 || x0 != 0x100002000ull || x1 != 4096) throw 2u;
    ++calls;
    x0 = result;
  }
  [[noreturn]] void undefined_instruction(u32 imm) { throw imm; }
};
)cpp";
    for (const auto* name : {"dispose", "adapter", "outer", "map_raw", "map_adapter", "map_outer"})
      host += Read(fs::path(stem + "-out") / entries.at(name).at("source").get<string>()) + "\n";
    host += "int main() {\n  auto run = " + entries.at("outer").at("id").get<string>() + ";\n";
    host += "  auto allocate = " + entries.at("map_outer").at("id").get<string>() + ";\n";
    host += R"cpp(
  RegisterState mapped, failed;
  mapped.result = 0x100002000ull;
  failed.result = ~u64{0};
  allocate(mapped);
  allocate(failed);
  if (mapped.calls != 1 || failed.calls != 1 || mapped.x0 != mapped.result || failed.x0 != failed.result)
    return 4;
  RegisterState ok, error;
  run(ok);
  if (ok.calls != 1 || ok.x0) return 1;
  error.result = ~u64{0};
  try { run(error); return 2; }
  catch (unsigned code) { return code != 1 || error.calls != 1 || error.x0 != error.result; }
}
)cpp";
    Write("forward.cc", host);
    RunChecked({"ccache", compiler, "-std=c++20", "-c", "forward.cc", "-o", "forward.o"});
    RunChecked({compiler, "forward.o", "-o", "execute-forward"});
    RunChecked({"./execute-forward"});
  }
}

void TruncatedFormat(const string& cli) {
  const string magic = "\x7f" "ELF";
  for (std::size_t size = 1; size <= magic.size(); ++size) {
    Write("truncated.abc", magic.substr(0, size));
    for (const auto& args : {std::vector<string>{cli, "i", "--json", "truncated.abc"},
                             std::vector<string>{cli, "d", "-o", "unused", "--json", "truncated.abc"}}) {
      const auto report = Json::parse(RunChecked(args, 1));
      const auto context = args[1] + " truncated ELF size " + std::to_string(size);
      Require(report.at("format") == "elf" && report.at("error") == "truncated_elf", context);
      Require(!fs::exists("unused"), context + ": unexpected output");
    }
  }
}

void CheckCall(const Entries& entries, const string& output, const string& name, const Json& reason) {
  const auto& row = entries.at(name);
  Require(row.value("refused", Json(nullptr)) == reason, output + ": wrong refusal for " + name);
  Require(row.contains("source") == reason.is_null(), output + ": wrong source presence for " + name);
}

void IndirectCalls(const string& cli) {
  // Equality implies carry for CMP. CMN can produce zero with either carry.
  // Even a resolved call must restore the saved register on every return path.
  struct Case {
    string name, compare, restored;
    Json reason;
  };
  const Case cases[] = {{"resolved", "cmp", "x19", nullptr},
                        {"ambiguous", "cmn", "x19", "unproven_register_target"},
                        {"clobbered", "cmp", "x9", "unrestored_register"}};
  string program = Function("leaf", ".Lcallee: ret");
  // Strong and weak evidence coexist in one graph. A callback may
  // clobber X8; X19 only survives under the normal-return ABI premise.
  program += Function("mixed", "adr x19,.Lcallee\nadr x8,.Lcallee\nblr x3\n"
                              "blr x19\nblr x8\nadr x9,.Lcallee\nblr x9\nbl .Lcallee\nret");
  program += Function("reversed", "adr x8,.Lcallee\nblr x8\nblr x4\nret");
  program += Function("unaligned", "mov x8,#3\nblr x8\nadr x9,.Lcallee\nblr x9\nret");
  // A same-section label gives the object and linked image the same first
  // call without an unresolved interposable symbol in the object file.
  program += Function("terminal", ".Lterminal: udf #17");
  program += Function("bypass_overflow", "cbz x0,1f\nbl .Lterminal\n1: .inst 0x96000000\nret");
  program += Function("bypass_terminal", "cbz x0,1f\nbl terminal\n1: mov x8,#3\nblr x8\nret");
  program += Function("dependent", "adr x19,.Lcallee\nbl .Lopaque\nmov x8,x19\nblr x8\nret");
  program += Function("opaque_target", ".Lopaque: blr x7\nret");
  // One static BLR can consume the previous invocation's X19 on a backedge.
  program += Function("revisited", "adr x19,.Lcallee\n1: blr x19\ncbnz x0,1b\nret");
  program += Function("reloaded", "1: adr x19,.Lcallee\nblr x19\ncbnz x0,1b\nret");
  // Neither the other arm nor a physically later call can reach this BLR.
  program += Function("separate", "adr x19,.Lcallee\ncbz x0,1f\nblr x3\nret\n1: blr x19\nret");
  program += Function("merged", "adr x19,.Lcallee\ncbz x0,1f\nblr x3\n1: blr x19\nret");
  // The value at the join is identical in all cases. Only the source of
  // the incoming copy determines whether normal-return preservation matters.
  program += Function("refreshed", "blr x3\ncbz x0,1f\nadr x19,.Lcallee\nb 2f\n"
                      "1: adr x19,.Lcallee\n2: mov x8,x19\nb 3f\n3: blr x8\nret");
  program += Function("inherited", "adr x19,.Lcallee\nblr x3\ncbz x0,1f\nadr x19,.Lcallee\n"
                      "1: mov x8,x19\nb 2f\n2: blr x8\nret");
  program += Function("loop_reload", "1: adr x19,.Lcallee\nb 2f\n2: blr x19\ncbnz x0,1b\nret");
  program += Function("loop_copy", "adr x19,.Lcallee\n1: mov x8,x19\nb 2f\n"
                      "2: blr x8\ncbnz x0,1b\nret");
  // A new arithmetic result can still depend on an inherited operand.
  program += Function("offset_local", "blr x3\nadr x8,.Lcallee+8\nsub x8,x8,#8\nblr x8\nret");
  program += Function("offset_old", "adr x19,.Lcallee+8\nblr x3\nsub x8,x19,#8\nblr x8\nret");
  program += Function("offset_join", "blr x3\ncbz x0,1f\nadr x19,.Lcallee+8\nb 2f\n"
                      "1: adr x19,.Lcallee+8\n2: sub x8,x19,#4\nb 3f\n3: sub x8,x8,#4\nblr x8\nret");
  program += Function("offset_mixed", "adr x19,.Lcallee+8\nblr x3\ncbz x0,1f\n"
                      "adr x19,.Lcallee+8\n1: sub x8,x19,#8\nb 2f\n2: blr x8\nret");
  program += Function("sum_local", "blr x3\nadr x8,.Lcallee+8\nmov x19,#8\nsub x8,x8,x19\nblr x8\nret");
  program += Function("sum_old", "mov x19,#8\nblr x3\nadr x8,.Lcallee+8\nsub x8,x8,x19\nblr x8\nret");
  program += Function("sum_unknown", "blr x3\nadr x8,.Lcallee+8\nsub x8,x8,x0\nblr x8\nret");
  program += Function("difference_old", "adr x19,.Lcallee+8\nblr x3\nadr x9,.Lcallee\n"
                      "sub x10,x19,x9\nadr x8,.Lcallee+8\nsub x8,x8,x10\nblr x8\nret");
  // A sealed flags join is not a GPR join. Its exact bits may still
  // originate in a register that crossed the earlier call.
  program += Function("old_flags", "mov x19,#0\nblr x3\nmsr nzcv,x19\nb 1f\n"
                      "1: mrs x9,nzcv\nadr x8,.Lcallee\nadd x8,x8,x9\nblr x8\nret");
  const auto spill = [&](const char* name, const char* body) {
    program += Function(name, string("sub sp,sp,#32\n") + body +
                        "\nldr x8,[sp]\nblr x8\nadd sp,sp,#32\nret");
  };
  spill("slot_fresh", "blr x3\nadr x19,.Lcallee\nstr x19,[sp]");
  spill("slot_old", "adr x19,.Lcallee\nblr x3\nstr x19,[sp]");
  spill("slot_join", "blr x3\ncbz x0,1f\nadr x8,.Lcallee\nstr x8,[sp]\nb 2f\n"
                     "1: adr x9,.Lcallee\nstr x9,[sp]\n2: nop");
  spill("slot_mixed", "adr x19,.Lcallee\nblr x3\ncbz x0,1f\nadr x8,.Lcallee\nstr x8,[sp]\nb 2f\n"
                      "1: str x19,[sp]\n2: nop");
  spill("slot_replaced", "adr x19,.Lcallee\nblr x3\nstr x19,[sp]\nadr x8,.Lcallee\nstr x8,[sp]");
  spill("slot_partial", "blr x3\nadr x8,.Lcallee\nstr x8,[sp]\nstr w9,[sp,#4]");
  spill("slot_call", "adr x8,.Lcallee\nstr x8,[sp]\nblr x3");
  spill("slot_alias", "add x19,sp,#16\nblr x3\nadr x8,.Lcallee\nstr x8,[sp]\nstr x9,[x19]");
  spill("slot_disjoint", "adr x19,.Lcallee\nblr x3\nadr x8,.Lcallee\nstr x8,[sp]\nstr x19,[sp,#8]");
  for (const auto& test : cases) {
    program += Function(test.name, test.compare + " x0,x1\nb.ne 1f\nstp x19,x30,[sp,#-16]!\n"
                        "adr x19,.Lcallee\ncsel x8,x19,x1,cs\nblr x8\nldp " +
                        test.restored + ",x30,[sp],#16\n1: ret");
  }
  for (bool big : {false, true}) {
    Assemble("paths", program, big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-e", "resolved", "paths.o", "-o", "paths"});
    for (const string image : {"paths.o", "paths"}) {
      const auto output = (big ? "paths-be-" : "paths-le-") + image;
      const auto entries = PartialExport(cli, image, output);
      Require(entries.size() == 35 + std::size(cases), output + ": unexpected symbol set");
      Require(entries.at("leaf").contains("source"), output + ": missing leaf source");
      const auto conditional = [&](const Json& edge, unsigned reg) {
        Require(edge.at("target_register") == reg && edge.at("target_source") == "indirect" &&
                edge.at("transfer_resolution") == "conditional" && !edge.contains("function") &&
                !edge.contains("target_va") && !edge.contains("target_section") &&
                !edge.contains("link_symbol") && edge.at("implementation") == "unknown", edge.dump());
        const auto& value = edge.at("conditional_transfer");
        Require(value.at("requires") == "preceding_normal_returns_preserve_abi_state", value.dump());
        if (image == "paths.o")
          Require(value.at("address_domain") == "section" && value.at("target_offset") == 0, value.dump());
        else
          Require(value.at("address_domain") == "fixed" &&
                  value.at("target_va") == entries.at("leaf").at("va"), value.dump());
      };
      const auto& mixed = entries.at("mixed");
      const auto& dependent = entries.at("dependent");
      Require(dependent.at("refused") == "unproven_callee" && !dependent.contains("source"),
              dependent.dump());
      conditional(dependent.at("call_summary").at("calls").at(1), 8);
      const auto& calls = mixed.at("call_summary").at("calls");
      Require(calls.size() == 5 && mixed.at("refused") == "unproven_register_target" &&
              mixed.at("byte_offset") == 8 && !mixed.contains("source") &&
              mixed.at("indirect_call_origin").at("target_entry_register") == 3, mixed.dump());
      conditional(calls.at(1), 19);
      const auto local = [&](const Json& edge, unsigned reg) {
        Require(edge.at("transfer_resolution") == "exact" && edge.at("target_register") == reg &&
                edge.at("target_source") == "indirect" && edge.at("entry_symbol") == "leaf" &&
                !edge.contains("conditional_transfer"), edge.dump());
      };
      local(calls.at(3), 9);
      const auto site = [&](const char* name, unsigned index) -> const Json& {
        const auto& row = entries.at(name);
        Require(row.contains("refused") && !row.contains("source"), row.dump());
        return row.at("call_summary").at("calls").at(index);
      };
      conditional(site("revisited", 0), 19);
      local(site("reloaded", 0), 19);
      local(site("separate", 1), 19);
      conditional(site("merged", 1), 19);
      local(site("refreshed", 1), 8);
      conditional(site("inherited", 1), 8);
      local(site("loop_reload", 0), 19);
      conditional(site("loop_copy", 0), 8);
      for (auto name : {"slot_fresh", "slot_join", "slot_replaced", "slot_disjoint"})
        local(site(name, 1), 8);
      for (auto name : {"slot_old", "slot_mixed", "slot_alias"})
        conditional(site(name, 1), 8);
      for (auto name : {"slot_partial", "slot_call"})
        Require(site(name, 1).at("transfer_resolution") == "unknown", site(name, 1).dump());
      local(site("offset_local", 1), 8);
      conditional(site("offset_old", 1), 8);
      local(site("offset_join", 1), 8);
      conditional(site("offset_mixed", 1), 8);
      local(site("sum_local", 1), 8);
      conditional(site("sum_old", 1), 8);
      conditional(site("old_flags", 1), 8);
      // Cancelling the section base cannot cancel an ABI dependency.
      conditional(site("difference_old", 1), 8);
      const auto& unknown_sum = site("sum_unknown", 1);
      Require(unknown_sum.at("transfer_resolution") == "unknown" &&
              !unknown_sum.contains("conditional_transfer"), unknown_sum.dump());
      for (const auto i : {0, 2})
        Require(calls.at(i).at("transfer_resolution") == "unknown" &&
                !calls.at(i).contains("conditional_transfer"), calls.at(i).dump());
      Require(calls.at(4).at("transfer_resolution") == "exact" &&
              calls.at(4).contains("function"), calls.at(4).dump());
      const auto& overflow = entries.at("bypass_overflow");
      Require(overflow.at("refused") == "call_address_overflow" && overflow.at("byte_offset") == 8 &&
              !overflow.contains("source") && !overflow.contains("open_adapter"), overflow.dump());
      const auto& unbound = overflow.at("call_summary").at("calls").at(1);
      Require(unbound.at("target_source") == "direct" && unbound.at("transfer_resolution") == "unknown" &&
              !unbound.contains("target_va") && !unbound.contains("target_offset") &&
              !unbound.contains("function"), unbound.dump());
      const auto& reversed = entries.at("reversed");
      Require(reversed.at("byte_offset") == 8 && !reversed.contains("source"), reversed.dump());
      local(reversed.at("call_summary").at("calls").at(0), 8);
      if (image == "paths") {
        const auto& bypass = entries.at("bypass_terminal");
        Require(bypass.at("refused") == "misaligned_target" && bypass.at("byte_offset") == 12 &&
                !bypass.contains("source") && bypass.at("call_summary").at("has_return_site"), bypass.dump());
        const auto& reachable = bypass.at("call_summary").at("calls");
        Require(reachable.size() == 2 && reachable[1].at("target_register") == 8 &&
                reachable[1].at("transfer_resolution") == "unknown" && !reachable[1].contains("function"),
                bypass.dump());
        const auto& unaligned = entries.at("unaligned");
        Require(unaligned.at("refused") == "misaligned_target" &&
                unaligned.at("byte_offset") == 4, unaligned.dump());
        local(unaligned.at("call_summary").at("calls").at(1), 9);
        const auto adapter = Read(fs::path(output) / mixed.at("open_adapter").at("path").get<string>());
        Require(adapter.find("target = s.x19;") != string::npos &&
                adapter.find("target = s.x9;") != string::npos, adapter);
      }
      for (const auto& test : cases) CheckCall(entries, output, test.name, test.reason);
    }
  }
}

void ExclusiveSave(const string& cli) {
  // Equal addends make carry imply signed LT. An exclusive store may preserve
  // the prior X19 save, but cannot establish a save or replace it with another value.
  struct Case {
    string name, addend, saved;
    Json reason;
  };
  const Case cases[] = {{"same", "x0", "x19", nullptr},
                        {"other_value", "x0", "x1", "preserved_register_modified"},
                        {"other_addend", "x1", "x19", "unproven_register_target"}};
  string program = Function("leaf", ".Lleaf: ret");
  for (const auto& test : cases) {
    program += Function(test.name, "cmn x0," + test.addend + "\nb.cc 1f\nstp x19,x30,[sp,#-16]!\n"
                        "ldxr x10,[sp]\nstxr w9," + test.saved + ",[sp]\nadr x19,.Lleaf\n"
                        "csel x8,x19,x1,lt\nblr x8\nldp x19,x30,[sp],#16\n1: ret");
  }
  for (bool big : {false, true}) {
    Assemble("exclusive", program, big);
    const string output = big ? "exclusive-be" : "exclusive-le";
    const auto entries = PartialExport(cli, "exclusive.o", output);
    for (const auto& test : cases) CheckCall(entries, output, test.name, test.reason);
  }
}

void RecordOptions(const string& cli) {
  Assemble("leaf", Function("leaf", "ret"));
  Write("ids", "1\n");
  for (const string option : {"--shard=0/2", "--entities=ids", "--performance-method=0", "-j2",
                              "--cpu-policy=auto", "--debug-artifacts", "--performance-summary",
                              "--bundle-anonymous-buffer", "--language-source", "--value-source"}) {
    const auto report = Json::parse(RunChecked({cli, "d", "--json", "leaf.o", option, "-o", "unused"}, 2));
    Require(report.at("error") == "option_requires_abc_input", option);
    Require(!fs::exists("unused"), option + ": unexpected output");
  }
}

void VariantCallingConvention(const string& cli) {
  // The variant alias has no size. Identical bytes in a separate section
  // remain eligible for recovery under the standard procedure call convention.
  const string variant = ".global alt\n.type alt,%function\n.variant_pcs alt\nalt:\n";
  const string normal = ".global plain\n.type plain,%function\nplain:\n";
  for (bool first : {true, false}) {
    string program = ".text\n" + (first ? variant + normal : normal + variant);
    program += ".Ltarget:\nadd x0,x0,#1\nret\n.size plain,.-plain\n";
    program += Function("caller", "stp x29,x30,[sp,#-16]!\nbl .Ltarget\nldp x29,x30,[sp],#16\nret");
    program += Function("tail", "b .Ltarget");
    program += ".section .text.other,\"ax\"\n.type other,%function\nother:\n"
               "add x0,x0,#1\nret\n.size other,.-other\n";
    for (bool big : {false, true}) {
      Assemble("alias", program, big);
      RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-e", "caller", "alias.o", "-o", "linked"});
      for (const string image : {"alias.o", "linked"}) {
        const string output = string(first ? "variant-first-" : "plain-first-") +
                              (big ? "be-" : "le-") + image;
        const auto entries = PartialExport(cli, image, output);
        Require(entries.at("plain").at("refused") == "unsupported_variant_pcs", output + ": plain");
        Require(entries.at("plain").at("aliases") == Json::array({"alt"}),
                output + ": variant alias lost");
        Require(entries.at("caller").at("refused") == "unresolved_call_target", output + ": caller");
        Require(entries.at("tail").at("refused") == "external_target", output + ": tail");
        Require(entries.at("other").contains("source"), output + ": other");
      }
    }
  }
}

void RedirectedCalls(const string& cli, const string& compiler) {
  // The first callback transfers to a different function with the link
  // intact. The second resumes normally after destroying that register.
  Assemble("redirect", Function("origin", "mov x5,x30\nblr x3\nmov x0,#99\nret") +
      Function("divert", "mov x19,#23\nstr x19,[x1]\nadr x3,reply\nadr x8,landing\nbr x8") +
      Function("landing", "mov x6,x30\nblr x3\nmov x7,x30\nldr x0,[x2]\nadd x0,x0,x19\n"
               "bfi x0,x19,#8,#8\nsbfx w0,w0,#0,#13\nsbfiz x0,x0,#2,#13\n"
               "ldr x8,.Ldelta\nadd x0,x0,x8\nmov x30,x5\nret") +
      ".balign 8\n.Ldelta:\n.quad 37\n" +
      Function("reply", "mov x8,x30\nmov x30,#123\nadd x19,x19,#4\nbr x8") +
      Function("unchecked", "blr x3\nmrs x0,nzcv\nret") +
      Function("bridge", "b origin") +
      Function("outside", "b unchecked") +
      Function("handoff", "blr x3\nb increment") +
      Function("increment", "add x0,x0,#3\nret") +
      Function("to_writer", "b writer_leaf") +
      Function("writer_leaf", "mov x19,#45\nldr x0,[x1]\nadd x0,x0,x19\nret") +
      Function("to_register_leaf", "adr x8,register_leaf\nbr x8") +
      Function("register_leaf", "mov x30,x5\nret") +
      Function("to_unmatched", "b unmatched_leaf") +
      Function("unmatched_leaf", "mov x19,#13\nmrs x0,nzcv\nret") +
      Function("to_service", "b service_body") +
      Function("service_body", "mov x8,#9\nsvc #37\ncbnz x0,1f\nret\n1: svc #21") +
      "nop\n" +  // Preserve the out-of-dispatch sequential handoff.
      Function("to_terminal", "b terminal_service") +
      Function("terminal_service", "svc #65535") +
      "nop\n" +  // The sequential address is outside every function.
      Function("to_prefixed", "b prefixed_service") +
      Function("prefixed_service", "mov x8,#19\nsvc #0") +
      Function("local_jump", "adr x8,1f\nbr x8\n1: b origin") +
      Function("unknown_jump", "cbz x0,1f\nbr x8\n1: b origin") +
      Function("entry", "sub sp,sp,#80\nmov x1,sp\nmov x2,sp\nadr x3,divert\n"
                        "bl bridge\nstr x0,[sp,#8]\nstp x6,x7,[sp,#16]\nstp x19,x30,[sp,#32]\n"
                        "mov x0,#17\nstr x0,[sp,#48]\nadd x1,sp,#48\nbl to_writer\nstp x0,x19,[sp,#48]\n"
                        "adr x5,1f\nbl to_register_leaf\nbrk #0\n1: stp x8,x30,[sp,#64]\n"
                           "mov x0,#1\nmov x1,sp\nmov x2,#80\nmov x8,#64\nsvc #0\n"
                           "mov x0,#0\nmov x8,#93\nsvc #0"));
  RunChecked({"aarch64-linux-gnu-ld", "-e", "entry", "redirect.o", "-o", "redirect"});
  const auto rows = PartialExport(cli, "redirect", "redirect-out");
  const auto manifest = Json::parse(Read("redirect-out/manifest.json"));
  const auto& dispatch = manifest.at("open_dispatch");
  const auto& entry_boundary = rows.at("entry").at("semantic_verification").at("call_boundary");
  Require(dispatch.at("entries") == 13 && dispatch.at("miss") == "unchanged_state" &&
          entry_boundary.at("local_exits").at("terminal_traps") == 1 &&
          entry_boundary.at("sites") == 3 && entry_boundary.contains("terminal_fault_relation"),
          dispatch.dump());
  for (const auto* name : {"local_jump", "unknown_jump"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("open_adapter") && row.at("call_summary").at("open_control") == true,
            row.dump());
  }
  for (const auto* name : {"divert", "to_register_leaf"}) {
    const auto& row = rows.at(name);
    const auto& tail = row.at("call_summary").at("calls").at(0);
    Require(row.contains("open_adapter") && tail.at("tail") == true &&
            tail.at("target_source") == "indirect" && tail.at("target_register") == 8 &&
            tail.at("transfer_resolution") == "exact", row.dump());
  }
  Require(!rows.at("terminal_service").contains("entry_region") &&
          !rows.at("terminal_service").contains("source") &&
          !rows.at("prefixed_service").contains("source"), dispatch.dump());
  Require(!rows.at("service_body").contains("source") &&
          dispatch.at("chain").at("tail_chain").at("supervisor_entries") ==
              Json::array({rows.at("service_body").at("va"), rows.at("terminal_service").at("va"),
                           rows.at("prefixed_service").at("va")}), dispatch.dump());
  Require(rows.at("increment").contains("source") &&
          rows.at("writer_leaf").at("refused") == "preserved_register_modified" &&
          rows.at("register_leaf").at("refused") == "link_register_modified" &&
          !rows.at("writer_leaf").contains("source") && !rows.at("register_leaf").contains("source") &&
          dispatch.at("chain").at("tail_chain").at("verified_leaf_entries") ==
              Json::array({rows.at("increment").at("va"), rows.at("writer_leaf").at("va"),
                           rows.at("register_leaf").at("va")}), dispatch.dump());
  for (const auto* name : {"writer_leaf", "register_leaf"}) {
    const auto& row = rows.at(name);
    const auto& reading = row.at("reading");
    Require(row.at("source_recovery").at("representation") == "machine_state" &&
            reading.at("calls").empty() && reading.at("executable") == false &&
            reading.at("continuation") == "machine_return" && !row.contains("open_adapter"),
            row.dump());
    const auto text = Read(fs::path("redirect-out") / reading.at("path").get<string>());
    const auto write = text.find(string(name) == "writer_leaf" ? "s.x19 =" : "s.x30 =");
    const auto transfer = text.find("return_to(s.x30, s);");
    Require(write < transfer && transfer != string::npos && text.find("normal_return_of(") == string::npos,
            text);
  }
  Require(!rows.at("increment").contains("reading") && !rows.at("local_jump").contains("reading"),
          "closed or expanded control cannot acquire a leaf fallback");
  const auto& unknown = rows.at("unknown_jump");
  Require(unknown.at("recovery_level") == "partial" &&
          unknown.at("source_recovery").at("representation") == "fragment" &&
          unknown.at("reading").at("jump_boundaries").at(0).at("byte_offset") == 4 &&
          unknown.at("reading").at("calls").size() == 1, unknown.dump());
  const auto& writer = dispatch.at("chain").at("tail_chain").at("leaf_proofs").at(1);
  Require(writer.at("va") == rows.at("writer_leaf").at("va") &&
          writer.at("reachable_steps") == 4 && writer.at("matched_steps") == 4 &&
          writer.at("ordered_fault_steps") == 1 && writer.at("memory_steps") == 1 &&
          writer.at("return_sites") == 1 && !writer.at("requires_supervisor").get<bool>(), writer.dump());
  const auto& tails = dispatch.at("chain").at("tail_chain");
  const auto& proof = tails.at("modular_relation");
  Require(proof.at("scope") == "open_tail_chain_only" && proof.at("entries") == 13 &&
          proof.at("tail_only_entries") == 6 && proof.at("supervisor_sites") == 4 &&
          proof.at("termination") == "unproved" &&
          proof.at("terminal_service_resume") == "redirect_even_if_sequential", proof.dump());
  Require(tails.at("entry") == "open_tail_chain", dispatch.dump());
  Require(dispatch.at("chain").at("path") == "open_chain.inc" &&
          dispatch.at("chain").at("completion") == Json::array({"miss", "stopped", "returned", "tail"}) &&
          dispatch.at("chain").at("terminal_target") == "return_or_tail_only" &&
          dispatch.at("chain").at("abrupt") == "propagate" &&
          dispatch.at("chain").at("termination") == "unproved", dispatch.dump());
  Require(rows.at("unchecked").contains("open_adapter"), "negative control missing");
  for (const auto* name : {"origin", "landing", "unchecked"}) {
    const auto& boundary = rows.at(name).at("semantic_verification").at("call_boundary");
    Require(boundary.contains("redirect_prefix_relation") == (std::string_view(name) != "unchecked"),
            boundary.dump());
  }
  string addresses;
  for (const auto* name : {"origin", "divert", "landing", "reply", "entry", "unchecked", "bridge",
                           "outside", "handoff", "increment", "to_service", "service_body",
                           "to_writer", "writer_leaf", "to_register_leaf", "register_leaf",
                           "to_unmatched", "unmatched_leaf",
                           "to_terminal", "terminal_service", "to_prefixed", "prefixed_service"})
    addresses += string("constexpr u64 ") + name + " = " + rows.at(name).at("va").dump() + "ull;\n";
  Write("redirect.cc", "#include <cstdio>\n#include <initializer_list>\nusing u32 = unsigned;\nusing u64 = unsigned long long;\n" + addresses + R"(
constexpr u64 complete = entry + 20;
struct State {
  u64 x0=0, x1=8, x2=8, x3=divert, x5=0, x6=0, x7=0, x8=0, x19=0, x30=complete, memory=0;
  bool fail_literal=false;
  u64 x18=0, x20=0, x21=0, x22=0, x23=0, x24=0, x25=0, x26=0, x27=0, x28=0, x29=0;
  u64 vectors[32][2]{};
  u64 sp=80;
  unsigned writes=0;
  [[noreturn]] void synchronous_trap_at(u64 pc, unsigned word) {
    if (pc != entry+60 || word != 0xd4200000 || sp || writes != 5 || x5 != entry+64) throw 60;
    throw 61;
  }
  template<unsigned bits> void store_pair_le(u64 address, u64, u64, bool stack, bool) {
    if (bits != 64 || !stack || !((writes==1 && address==16) ||
        (writes==2 && address==32) || (writes==4 && address==48))) throw 62;
    ++writes;
  }
  template<unsigned bits> void store_le(u64 address, u64 value, bool stack, bool tagged) {
    if (stack && bits==64 && ((!writes && address==8) || (writes==3 && address==48))) {
      ++writes;
      return;
    }
    if (bits != 64 || stack || !tagged || address != x1) throw 48;
    memory = value;
  }
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool tagged) {
    if (bits != 64 || stack) throw 1;
    if (address == reply-8 && !tagged) {
      if (fail_literal) throw 12;
      return 37;
    }
    if (address != x1 || !tagged || !address) throw 1;
    return memory;
  }
  bool operator==(const State&) const = default;
};
struct Environment {
  unsigned calls=0, redirects=0, returns=0;
  u64 next=origin;
  unsigned reads=0;
  struct Destination {
    u64 value;
    unsigned& reads;
    operator u64() const { ++reads; return value; }
  };
  struct Reply { bool resumed; Destination destination; };
  Reply call_with_resume(State& s, u64 pc, u64 target) {
    if (s.x30 != pc+4 || next || returns) throw 2;
    if (++calls == 1 && pc == origin+4 && target == divert) {
      s.memory = s.x19 = 23;
      s.x3 = reply;
      return {true, {landing, reads}};
    }
    if (calls != 2 || pc != landing+4 || target != reply || s.x6 != origin+8) throw 3;
    s.x30 = 123;
    s.x19 += 4;
    return {true, {pc+4, reads}};
  }
  void redirect(State&, u64 pc, u64 dest) {
    if (++redirects != 1 || pc != origin+4 || dest != landing) throw 4;
    next = dest;
  }
  void return_to(State&, u64 dest) {
    if (++returns != 1 || dest != complete || calls != 2) throw 5;
  }
  void tail(State&, u64, u64) { throw 14; }
};
template<class Host>
bool dispatch(State& s, Host& env, u64 destination) {
#include "redirect-out/open_dispatch.inc"
}
using RegisterState = State;
#include "redirect-out/open_chain.inc"
struct Trials {
  unsigned limit, calls=0, redirects=0;
  u64 final=0;
  u64 repeat=origin;
  bool fail=false, stop=false;
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(State& s, u64 pc, u64 target) {
    if (pc != origin+4 || s.x30 != pc+4 || target != divert || s.memory != calls) throw 6;
    s.memory = ++calls;
    if (calls != limit) return {true, repeat};
    if (fail) throw 7;
    if (stop) return {false, landing};
    return {true, final};
  }
  void redirect(State& s, u64 pc, u64 dest) {
    if (++redirects != calls || s.memory != calls || pc != origin+4 ||
        dest != (calls == limit ? final : repeat)) throw 8;
  }
  void return_to(State&, u64) { throw 9; }
  void tail(State&, u64, u64) { throw 15; }
};
int main() {
  State s;
  Environment env;
  struct EntryHost : Trials {
    Reply call_with_resume(State& state, u64 pc, u64 target) {
      constexpr u64 offsets[]{16,44,56};
      constexpr u64 targets[]{bridge,to_writer,to_register_leaf};
      if (calls >= 3 || pc != entry+offsets[calls] || target != targets[calls] ||
          state.x30 != pc+4) throw 63;
      ++calls;
      return {true, pc+4};
    }
  } entry_host{};
  State entry_state;
  try { dispatch(entry_state, entry_host, entry); return 64; }
  catch (int code) { if (code != 61 || entry_host.calls != 3) return 65; }
  // A const reference parameter must denote the transfer operand, never
  // the live register the host is free to overwrite on entry.
  struct Borrowed : Environment {
    u64 observed = 0;
    bool relay = false;
    Reply call_with_resume(State&, u64&, u64&) = delete;
    Reply call_with_resume(State& state, const u64& pc, const u64& target) {
      return Environment::call_with_resume(state, pc, target);
    }
    void redirect(State&, u64&, u64&) = delete;
    void redirect(State& state, const u64& pc, const u64& target) {
      Environment::redirect(state, pc, target);
      if (relay) next = 0;
    }
    void tail(State&, u64, u64&) = delete;
    void tail(State& state, u64, const u64& target) {
      state.x8 = 0;
      observed = target;
    }
    void return_to(State&, u64&) = delete;
    void return_to(State& state, const u64& target) {
      state.x30 = 0;
      observed = target;
    }
  } borrowed;
  State probe_tail;
  if (!dispatch(probe_tail, borrowed, to_register_leaf) || probe_tail.x8 ||
      borrowed.observed != register_leaf) return 49;
  State probe_return;
  borrowed.next = 0;
  if (!dispatch(probe_return, borrowed, origin) || borrowed.next != landing) return 50;
  borrowed.next = 0;
  if (!dispatch(probe_return, borrowed, landing) || probe_return.x30 ||
      borrowed.observed != complete) return 51;
  Borrowed relay;
  relay.relay = true;
  relay.next = 0;
  State indirect_state;
  const auto tail_end = open_chain(indirect_state, relay, to_register_leaf);
  if (tail_end.completion != OpenChainEnd::Tail || tail_end.terminal_target != register_leaf ||
      relay.observed != register_leaf || indirect_state.x8) return 52;
  State return_state;
  const auto return_end = open_chain(return_state, relay, origin);
  if (return_end.completion != OpenChainEnd::Returned || return_end.terminal_target != complete ||
      relay.observed != complete || return_state.x30 || relay.calls != 2 || relay.redirects != 1) return 53;
  // The second request starts with X19 = 23 after redirection. In case
  // zero the final state matches entry despite a changed call boundary.
  // The host deliberately overwrites the return state after observation.
  struct Reentry : Borrowed {
    unsigned change = 0;
    Reply call_with_resume(State& s, const u64 pc, const u64 target) {
      auto response = Borrowed::call_with_resume(s, pc, target);
      if (calls == 2) {
        s.x19 = change == 0 ? 0 : change == 1 ? 27 : 23;
        if (change == 2) ++s.sp;
        if (change == 3) ++s.x18;
        if (change == 4) ++s.vectors[8][0];
        if (change == 5) ++s.vectors[15][0];
        if (change == 6) ++s.x5;
        ++s.vectors[8][1];
      }
      return response;
    }
  };
  OpenResumeObservations resumes{};
  for (unsigned change=0; change<=7; ++change) {
    State candidate;
    if (change) candidate.x19 = 23;
    Reentry host;
    host.change = change;
    host.relay = true;
    host.next = 0;
    const auto observation = observe_open_chain<false>(candidate, host, origin, resumes);
    if (resumes.requests != 2 || resumes.resumed != 1 ||
        resumes.mismatches != (change < 6) || resumes.first_request != (change < 6 ? 2 : 0) ||
        resumes.first_pc != (change < 6 ? landing + 4 : 0) ||
        resumes.first_target != (change < 6 ? reply : 0)) return 84;
    for (const auto& changed : {resumes.first_changes, resumes.all_changes}) {
      const unsigned general = change < 2 ? 1u << 19 : change == 3 ? 1u << 18 : 0;
      const unsigned vectors = change == 4 ? 1u << 8 : change == 5 ? 1u << 15 : 0;
      if (changed.general != general || changed.vector_low64 != vectors ||
          changed.stack_pointer != (change == 2)) return 89;
    }
    if (observation.matches_entry != (change == 0 || change == 7) ||
        observation.chain.completion != OpenChainEnd::Returned ||
        observation.chain.terminal_target != complete + (change == 6) ||
        candidate.x30 || host.calls != 2 || host.redirects != 1) return 81;
  }
  {
    // The second visit restores X20, changes X21 and SP, and preserves D9.
    // A comparison against the function entry would miss the restoration.
    OpenResumeObservations trace{};
    const auto returned = [](const State&, u64) {};
    const OpenCallObserver observer{returned, trace};
    State current;
    auto first = observer.before_resume(current, origin, reply);
    current.x20 = 1;
    ++current.vectors[9][0];
    first(current);
    auto second = observer.before_resume(current, origin, reply);
    current.x20 = 0;
    ++current.x21;
    ++current.sp;
    second(current);
    if (trace.mismatches != 2 || trace.first_request != 1 ||
        trace.first_changes.general != (1u << 20) || trace.first_changes.stack_pointer ||
        trace.first_changes.vector_low64 != (1u << 9) ||
        trace.all_changes.general != (3u << 20) || !trace.all_changes.stack_pointer ||
        trace.all_changes.vector_low64 != (1u << 9)) return 90;
  }
  const u64 misses[]{0, landing+4, unchecked};
  for (auto target : misses)
    if (dispatch(s, env, target) || s != State{} || env.calls || env.next != origin) return 1;
  for (auto target : misses) {
    State probe;
    Trials trial{100000};
    trial.final = target;
    const auto observed_miss = observe_open_chain<false>(probe, trial, target);
    if (observed_miss.matches_entry) return 82;
    const auto miss = observed_miss.chain;
    if (!miss.missed || miss.completion != OpenChainEnd::Miss || miss.terminal_target ||
        miss.destination != target || probe != State{} || trial.calls) return 4;
    const auto result = observe_open_chain<false>(probe, trial, origin, resumes).chain;
    if (resumes.requests != trial.limit || resumes.resumed || resumes.mismatches) return 85;
    if (!result.missed || result.completion != OpenChainEnd::Miss || result.terminal_target ||
        result.destination != target || trial.calls != trial.limit ||
        trial.redirects != trial.calls || probe.memory != trial.calls || probe.x0) return 5;
  }
  State interrupted;
  Trials stopped{3};
  stopped.stop = true;
  State paused;
  const auto observed_stop = observe_open_chain<false>(paused, stopped, origin);
  if (observed_stop.matches_entry) return 83;
  const auto end = observed_stop.chain;
  if (end.missed || end.completion != OpenChainEnd::Stopped || end.destination ||
      end.terminal_target || stopped.redirects != 2 || paused.memory != 3) return 9;
  // The reply belongs to the environment. Copying it or even reading
  // its destination on a stop would be an extra observable operation.
  struct Loan : Trials {
    struct Response {
      Response() = default;
      Response(const Response&) = delete;
      struct Status {
        bool value = false;
        explicit operator bool() const { return value; }
        // Logical negation is not a protocol operation.
        bool operator!() const { throw 68; }
      } resumed;
      struct Address {
        mutable unsigned reads = 0;
        operator u64() const {
          if (++reads != 1) throw 54;
          return 0;
        }
      } destination;
    } response;
    const Response& call_with_resume(State& state, u64 pc, u64 target) {
      if (pc != origin+4 || target != divert || state.x30 != pc+4) throw 55;
      state.memory = ++calls;
      return response;
    }
    const Response& supervisor_with_resume(State&, u64 pc, unsigned number) {
      if (pc != terminal_service || number != 65535) throw 56;
      ++calls;
      return response;
    }
    void observe_tail_transfer(const State&, u64 pc, u64 target) {
      if (pc != to_terminal || target != terminal_service) throw 57;
    }
  } loan{{1}};
  State borrowed_reply;
  if (!dispatch(borrowed_reply, loan, origin) || loan.calls != 1 ||
      loan.response.destination.reads || borrowed_reply.x0) return 58;
  const auto paused_reply = observe_open_chain<false>(borrowed_reply, loan, origin, resumes).chain;
  if (resumes.requests != 1 || resumes.resumed || resumes.mismatches) return 86;
  if (paused_reply.completion != OpenChainEnd::Stopped || loan.calls != 2 ||
      loan.response.destination.reads || borrowed_reply.memory != 2) return 59;
  const auto service_reply = open_tail_chain(borrowed_reply, loan, to_terminal);
  if (service_reply.completion != OpenChainEnd::Stopped || loan.calls != 3 ||
      loan.response.destination.reads) return 60;
  loan.calls = 0;
  loan.response.resumed.value = true;
  const auto diverted = observe_open_chain<false>(borrowed_reply, loan, origin, resumes).chain;
  if (resumes.requests != 1 || resumes.resumed || resumes.mismatches) return 87;
  if (!diverted.missed || diverted.destination || loan.calls != 1 ||
      loan.redirects != 1 || loan.response.destination.reads != 1) return 61;
  Trials failure{3};
  failure.fail = true;
  try { (void)observe_open_chain<false>(interrupted, failure, origin, resumes); return 6; }
  catch (int e) { if (e != 7 || interrupted.memory != 3 || failure.redirects != 2) return 7; }
  if (resumes.requests != 3 || resumes.resumed || resumes.mismatches) return 88;
  while (env.next) {
    const auto destination = env.next;
    env.next = 0;
    if (!dispatch(s, env, destination)) return 2;
  }
  if (env.reads != 2 || env.redirects != 1 || env.returns != 1 || s.memory != 23 || s.x0 != u64(-4883) || s.x8 != 37 ||
      s.x6 != origin+8 || s.x7 != 123 || s.x19 != 27 || s.x30 != complete) return 3;
  struct Observer : Environment {
    unsigned loads=0;
    void observe_memory_site(u64 pc, unsigned count) {
      if (count != 1 || pc != landing + (loads++ ? 32 : 12)) throw 13;
    }
    void redirect(State&, u64 pc, u64 dest) {
      if (++redirects != 1 || pc != origin+4 || dest != landing) throw 10;
    }
  } observer;
  observer.next = 0;
  State chained;
  const auto returned = open_chain(chained, observer, origin);
  if (returned.missed || returned.completion != OpenChainEnd::Returned ||
      returned.terminal_target != complete || returned.destination || chained != s || observer.calls != 2 ||
      observer.redirects != 1 || observer.returns != 1 || observer.reads != 2 || observer.loads != 2) return 8;
  struct Follow : Observer {
    unsigned tails = 0;
    void observe_tail_transfer(const State& before, u64 pc, u64 target) {
      if (++tails != 1 || before.x30 != complete || calls || redirects ||
          !((pc == bridge && target == origin) || (pc == outside && target == unchecked))) throw 16;
    }
  } follow;
  follow.next = 0;
  State forwarded;
  const auto through = open_tail_chain(forwarded, follow, bridge);
  if (through.completion != OpenChainEnd::Returned || through.terminal_target != complete ||
      follow.tails != 1 || follow.calls != 2 || follow.redirects != 1 || forwarded != s) return 16;
  Follow missing;
  State unhandled;
  const auto miss_result = open_tail_chain(unhandled, missing, outside);
  if (!miss_result.missed || miss_result.destination != unchecked || missing.tails != 1 ||
      missing.calls || unhandled != State{}) return 17;
  struct Legacy : Observer {
    void tail(State& state, u64 pc, u64 target) {
      if (pc != bridge || target != origin || state.x30 != complete) throw 18;
      state.x30 = 0;
    }
  } legacy;
  const auto terminal = open_chain(unhandled, legacy, bridge);
  if (terminal.completion != OpenChainEnd::Tail || terminal.terminal_target != origin ||
      unhandled.x30 || legacy.calls) return 18;
  struct Cycle : Trials {
    unsigned tails = 0;
    void observe_tail_transfer(const State& state, u64 pc, u64 target) {
      if (pc != bridge || target != origin || state.memory != calls ||
          state.x30 != (calls ? origin+8 : complete) || tails++ != calls) throw 19;
    }
  } cycle{{100000}};
  cycle.repeat = bridge;
  State looping;
  const auto last = open_tail_chain(looping, cycle, bridge);
  if (!last.missed || last.destination || cycle.tails != cycle.limit ||
      cycle.redirects != cycle.limit || looping.memory != cycle.limit) return 19;
  struct Leaf : Trials {
    unsigned tails = 0;
    Reply call_with_resume(State& state, u64 pc, u64 target) {
      if (pc != handoff || target != divert || state.x30 != pc + 4) throw 20;
      state.x30 = 123;
      state.x0 = 41;
      return {true, pc + 4};
    }
    void observe_tail_transfer(const State& state, u64 pc, u64 target) {
      if (++tails != 1 || pc != handoff + 4 || target != increment ||
          state.x30 != 123 || state.x0 != 41) throw 21;
    }
    void return_to(State& state, u64 dest) {
      if (dest != 123 || state.x0 != 44) throw 22;
    }
  } leaf{{1}};
  State leaf_state;
  if (!open_tail_chain(leaf_state, leaf, increment).missed || leaf_state != State{}) return 20;
  const auto resumed = open_tail_chain(leaf_state, leaf, handoff);
  if (resumed.completion != OpenChainEnd::Returned || resumed.terminal_target != 123 ||
      leaf.tails != 1 || leaf_state.x0 != 44) return 21;
  struct Physical : Trials {
    u64 site=0, target=0, dest=0;
    u64 link=complete;
    unsigned tails=0;
    void observe_tail_transfer(const State& state, u64 pc, u64 address) {
      if (++tails != 1 || pc != site || address != target || state.x30 != link) throw 41;
    }
    void return_to(State&, u64 address) { dest = address; }
  };
  State written;
  for (int fault = 0; fault < 2; ++fault) {
    Physical host{{1}, to_writer, writer_leaf};
    State state;
    state.x30 = host.link = entry + 48;
    state.memory = 17;
    if (fault) state.x1 = 0;
    try {
      if (!open_tail_chain(state, host, writer_leaf).missed || state.x19) return 42;
      auto result = open_tail_chain(state, host, to_writer);
      if (fault || result.completion != OpenChainEnd::Returned || host.dest != host.link ||
          result.terminal_target != host.link || state.x19 != 45 || state.x0 != 62) return 43;
      written = state;
    } catch (int failure) {
      if (!fault || failure != 1 || host.dest || state.x19 != 45 || state.x0) return 44;
    }
    if (host.tails != 1) return 45;
  }
  Physical indirect{{1}, to_register_leaf+4, register_leaf};
  State changed = written;
  changed.x5 = entry + 64;
  changed.x30 = indirect.link = entry + 60;
  const auto transfer = open_tail_chain(changed, indirect, to_register_leaf);
  if (transfer.completion != OpenChainEnd::Returned || transfer.terminal_target != changed.x5 ||
      changed.x8 != register_leaf || changed.x30 != changed.x5 || indirect.dest != changed.x5) return 46;
  Physical invalid{{1}, to_unmatched, unmatched_leaf};
  State untouched_leaf;
  const auto rejected = open_tail_chain(untouched_leaf, invalid, to_unmatched);
  if (!rejected.missed || rejected.destination != unmatched_leaf || untouched_leaf != State{}) return 47;
  struct ServiceEdge : Trials {
    void observe_tail_transfer(const State& state, u64 pc, u64 target) {
      if (pc != to_service || target != service_body || state.x8) throw 23;
    }
  } unsupported{{1}};
  State untouched;
  const auto absent = open_tail_chain(untouched, unsupported, to_service);
  if (!absent.missed || absent.destination != service_body || untouched != State{}) return 24;
  struct Service : ServiceEdge {
    unsigned requests = 0;
    Reply supervisor_with_resume(State& state, u64 pc, unsigned immediate) {
      if (++requests == 1) {
        if (state.x8 != 9 || pc != service_body + 4 || immediate != 37) throw 25;
        state.x30 = 91;
        state.x0 = limit != 1;
        if (limit == 2) return {false, pc + 4};
        if (limit == 3) return {true, 0};
        if (limit == 4) throw 26;
        if (limit == 5) throw Fault{pc};
      } else if (requests != 2 || pc != service_body + 16 || immediate != 21 || state.x30 != 91)
        throw 27;
      return {true, pc + 4};
    }
    struct Fault { u64 pc; };
    void redirect(State&, u64 pc, u64 dest) {
      if (++redirects != 1 || pc != service_body + (limit == 3 ? 4 : 16) ||
          dest != (limit == 3 ? 0 : service_body + 20)) throw 28;
    }
    void return_to(State&, u64 dest) { if (limit != 1 || dest != 91) throw 29; }
  };
  for (unsigned mode = 1; mode <= 6; ++mode) {
    State state;
    Service service{{{mode}}};
    try {
      auto result = open_tail_chain(state, service, to_service);
      if (mode == 1) {
        if (result.completion != OpenChainEnd::Returned || result.terminal_target != 91) return 30;
      } else if (mode == 2) {
        if (result.completion != OpenChainEnd::Stopped) return 31;
      } else if ((mode != 3 && mode != 6) || !result.missed ||
                 result.destination != (mode == 3 ? 0 : service_body + 20)) return 32;
    } catch (int e) { if (mode != 4 || e != 26) return 33; }
    catch (Service::Fault e) { if (mode != 5 || e.pc != service_body + 4) return 34; }
    if (service.requests != (mode == 6 ? 2 : 1) || state.x30 != 91 ||
        service.redirects != (mode == 3 || mode == 6)) return 35;
  }
  struct Terminal : Trials {
    unsigned tails = 0, services = 0;
    void observe_tail_transfer(const State& state, u64 pc, u64 target) {
      if (state.x30 != complete || ++tails != 1 ||
          (limit ? pc != to_terminal || target != terminal_service
                 : pc != to_prefixed || target != prefixed_service)) throw 36;
    }
    Reply supervisor_with_resume(State& state, u64 pc, unsigned immediate) {
      if (++services != 1 || state.x30 != complete ||
          (limit ? pc != terminal_service || immediate != 65535 || state.x8
                 : pc != prefixed_service + 4 || immediate || state.x8 != 19)) throw 37;
      state.x30 = 77;
      return {limit != 0, limit == 2 ? pc + 4 : 0};
    }
    void redirect(State& state, u64 pc, u64 dest) {
      if (state.x30 != 77 || ++redirects != 1 || pc != terminal_service ||
          dest != (limit == 2 ? pc + 4 : 0)) throw 38;
    }
  };
  for (unsigned mode = 0; mode < 3; ++mode) {
    Terminal host{{mode}};
    State state;
    const auto result = open_tail_chain(state, host, mode ? to_terminal : to_prefixed);
    if (host.tails != 1 || host.services != 1 || state.x30 != 77 ||
        host.redirects != unsigned(mode != 0) || result.terminal_target) return 39;
    if (!mode && result.completion != OpenChainEnd::Stopped) return 40;
    if (mode && (!result.missed || result.destination != (mode == 2 ? terminal_service + 4 : 0)))
      return 41;
  }
  // The same service replies differently on a later visit. A redirect
  // may re-enter the dispatcher but cannot enter a tail-only leaf directly.
  struct ServiceCycle : Trials {
    unsigned notifications = 0, services = 0;
    void observe_tail_transfer(const State& state, u64 pc, u64 target) {
      if (++notifications <= 2) {
        if (pc != to_terminal || target != terminal_service ||
            state.x30 != (notifications == 1 ? complete : 71)) throw 71;
      } else if (notifications != 3 || pc != to_register_leaf + 4 ||
                 target != register_leaf || state.x30 != 72) throw 72;
    }
    Reply supervisor_with_resume(State& state, u64 pc, unsigned number) {
      if (++services > 2 || pc != terminal_service || number != 65535) throw 73;
      state.x30 = 70 + services;
      state.x5 = 93;
      return {true, services == 1 ? to_terminal : (limit ? to_register_leaf : register_leaf)};
    }
    void redirect(State& state, u64 pc, u64 target) {
      if (++redirects != services || pc != terminal_service || state.x30 != 70 + services ||
          target != (services == 1 ? to_terminal : (limit ? to_register_leaf : register_leaf))) throw 74;
    }
    void return_to(State& state, u64 target) {
      if (target != 93 || state.x30 != 93) throw 75;
    }
  };
  for (unsigned follow = 0; follow < 2; ++follow) {
    ServiceCycle host{{follow}};
    State state;
    const auto result = open_tail_chain(state, host, to_terminal);
    if (host.notifications != 2 + follow || host.services != 2 || host.redirects != 2) return 76;
    if (follow) {
      if (result.completion != OpenChainEnd::Returned || result.terminal_target != 93) return 77;
    } else if (!result.missed || result.destination != register_leaf || state.x30 != 72) return 78;
  }
  Observer faulty;
  faulty.next = 0;
  State probe;
  probe.fail_literal = true;
  probe.x8 = 91;
  try { open_chain(probe, faulty, origin); return 11; }
  catch (int error) {
    if (error != 12 || probe.x8 != 91 || probe.x0 != u64(-4920) || probe.memory != 23 ||
        probe.x30 != 123 || faulty.returns || faulty.loads != 2) return 12;
  }
  struct ZeroReturn : Observer {
    void return_to(State& state, u64 address) {
      if (address || state.x30) throw 11;
      state.x30 = complete;
    }
  } zero;
  zero.next = 0;
  State original;
  original.x30 = 0;
  const auto zero_result = open_chain(original, zero, origin);
  if (zero_result.missed || zero_result.completion != OpenChainEnd::Returned ||
      zero_result.terminal_target || original.x30 != complete) return 10;
  const u64 words[]{forwarded.memory, forwarded.x0, forwarded.x6, forwarded.x7, forwarded.x19, forwarded.x30,
                    written.x0, written.x19, changed.x8, changed.x30};
  for (auto word : words)
    for (unsigned shift = 0; shift < 64; shift += 8) std::putchar((word >> shift) & 255);
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "redirect.cc", "-o", "redirect-host.o"});
  RunChecked({compiler, "redirect-host.o", "-o", "redirect-host"});
  const auto host = RunChecked({"./redirect-host"});
  Require(host.size() == 80, "incomplete redirect observations");
  if (cli_fixture::Available("qemu-aarch64"))
    Require(host == RunChecked({"qemu-aarch64", "./redirect"}), "redirect changed state");
}

void OpenCalls(const string& cli, const string& compiler) {
  // The same BLR executes three times. The callback changes the next
  // target, writes through an alias and clobbers a saved register.
  Assemble("events", Function("drive",
      "mov x5,x30\nmov x6,#0\n1: mov x30,x3\nmov x0,#0\nblr x30\n"
      ".Lresume: rev x12,x0\nadd x6,x6,x0\nsub x4,x4,#1\ncbnz x4,1b\n"
      "ldr x0,[x2]\nadd x0,x0,x6\nadd x0,x0,x19\nmov x30,x5\n"
      "ldrsb x9,[x2,#8]\nldrsb w10,[x2,#8]\nb finish") +
      Function("finish", "cmn x9,#128\nb.ne bad\nmov w11,#-128\ncmp x10,x11\nb.ne bad\nret") +
      Function("first", "adr x3,second\nmov x7,#2\nb update") +
      Function("first_stop", "adr x3,terminate_event\nmov x7,#2\nb update") +
      Function("first_fault", "adr x3,fault_event\nmov x7,#2\nb update") +
      // Fault inside the second callback after an observable alias write.
      // The Linux signal handler exits without returning to the driver.
      Function("fault_event", "adr x8,.Lresume\ncmp x8,x30\nb.ne bad\n"
          "mov x20,x1\nmov x21,x30\nmov x7,#37\nstr x7,[x20]\nmov x19,#11\nmov x8,#0\nldr x0,[x8]\nb bad") +
      // Export individual observations, so compensating differences cannot
      // hide behind the same exit status. X21 holds the pre-signal link.
      Function("on_fault", "cmp x0,#11\nb.ne bad\nldr x8,[x1,#16]\ncbnz x8,bad\n"
          "sub sp,sp,#48\nldr x8,[x20]\nstp x8,x19,[sp]\nstp x4,x6,[sp,#16]\nstp x12,x21,[sp,#32]\n"
          "mov x0,#1\nmov x1,sp\nmov x2,#48\nmov x8,#64\nsvc #0\ncmp x0,#48\nb.ne bad\n"
          "mov x0,#0\nmov x8,#93\nsvc #0") +
      Function("terminate_event", "adr x8,.Lresume\ncmp x8,x30\nb.ne bad\n"
          "ldr x0,[x2]\nadd x0,x0,x6\nadd x0,x0,x19\nmov x8,#93\nsvc #0") +
      Function("second", "mov x7,#3\nb update") +
      Function("update", "adr x8,.Lresume\ncmp x8,x30\nb.ne bad\n"
          "ldr x8,[x1]\nadd x8,x8,x7\nstr x8,[x1]\nadd x19,x19,x7\n"
          "add x19,x19,#1\nmov x0,#4\nsub x0,x0,x4\nmov x8,#10\nmul x0,x0,x8\nret") +
      Function("bad", "mov x0,#99\nmov x8,#93\nsvc #0") +
      Function("entry", "ldr x9,[sp]\nsub sp,sp,#32\ncmp x9,#3\nb.ne 2f\n"
          "adr x10,on_fault\nmov x11,#4\nstp x10,x11,[sp]\nstp xzr,xzr,[sp,#16]\n"
          "mov x0,#11\nmov x1,sp\nmov x2,#0\nmov x3,#8\nmov x8,#134\nsvc #0\ncbnz x0,bad\n"
          "2: mov x1,sp\nmov x2,sp\nmov x7,#7\nstr x7,[x1]\n"
          "mov w10,#128\nstrb w10,[x2,#8]\n"
          "mov x19,#1\nmov x4,#3\nadr x3,first\ncmp x9,#1\nb.eq 1f\nadr x3,first_stop\n"
          "cmp x9,#3\nb.ne 1f\nadr x3,first_fault\n1: bl drive\nmov x8,#93\nsvc #0"));
  RunChecked({"aarch64-linux-gnu-ld", "-e", "entry", "events.o", "-o", "events"});
  string guest_fault;
  if (cli_fixture::Available("qemu-aarch64")) {
    RunChecked({"qemu-aarch64", "./events"}, 87);
    RunChecked({"qemu-aarch64", "./events", "stop"}, 23);
    guest_fault = RunChecked({"qemu-aarch64", "./events", "fault", "second"});
    Require(guest_fault.size() == 48, "missing guest SIGSEGV observations");
  }
  const auto rows = PartialExport(cli, "events", "events-out");
  const auto& drive = rows.at("drive");
  const auto& prefix = drive.at("semantic_verification").at("call_boundary").at("entry_prefix");
  const auto& paths = drive.at("semantic_verification").at("call_boundary").at("normal_paths");
  Require(paths.at("requests") == 2 && paths.at("tail_requests") == 1 &&
          paths.at("return_sites") == 0 && paths.at("memory_steps") == 3 &&
          paths.at("matched_steps") == 16 &&
          paths.at("reachable_steps") == 16, paths.dump());
  Require(prefix.at("bytes") == 32 && prefix.at("requests") == 1 &&
          !prefix.at("terminal").get<bool>(), prefix.dump());
  Require(drive.at("refused") == "unproven_register_target" &&
          drive.at("semantic_verification").at("call_boundary").at("control_relation") ==
              "verified_normal_edges" &&
          drive.at("semantic_verification").at("call_boundary").at("request_relation") ==
              "verified_transfer_from_equal_state" &&
          drive.at("semantic_verification").at("call_boundary").at("sites") == 2, drive.dump());
  const auto body = Read(fs::path("events-out") / drive.at("open_adapter").at("path").get<string>());
  // Negative controls for the event oracle. Changing the order of target
  // capture and link publication must fail even if event counts match.
  const auto capture = body.find("const u64 target = ");
  const auto link = body.find("s.x30 = ", capture);
  const auto invoke = body.find("if (!resume_call(env, s,", link);
  Require(capture < link && link < invoke && invoke != string::npos, body);
  auto reordered = body;
  reordered.replace(capture, invoke - capture, body.substr(link, invoke - link) +
                                               body.substr(capture, link - capture));
  auto missing = body;
  missing.erase(invoke, body.find('\n', invoke) - invoke);
  auto duplicate = body;
  duplicate.insert(invoke, body.substr(invoke, body.find('\n', invoke) - invoke + 1));
  // The final two byte loads have identical effective addresses. Swapping
  // their site identities must still be observable.
  auto moved = body;
  const auto last = moved.rfind("memory_site(env, ");
  Require(last != string::npos && last, body);
  const auto prior = moved.rfind("memory_site(env, ", last - 1);
  Require(prior != string::npos, body);
  moved.replace(last, moved.find(';', last) - last, body.substr(prior, body.find(';', prior) - prior));
  string addresses;
  for (const auto& name : {"drive", "first", "second", "finish", "first_stop", "terminate_event",
                           "first_fault", "fault_event"})
    addresses += string("constexpr u64 ") + name + " = " + rows.at(name).at("va").dump() + "ull;\n";
  Write("events.cc", "#include <cstdlib>\n#include <cstdio>\nusing u32 = unsigned;\nusing u64 = unsigned long long;\n" + addresses + R"(
u64 byteswap(u64 value) { return __builtin_bswap64(value); }
struct State {
  u64 x9=0, x10=0, x12=0;
  u64 x0=0, x1=8, x2=8, x3=first, x4=3, x5=0, x6=0, x19=1, x30=55, memory=7;
  template<unsigned bits> u64 load_le(u64 address, bool, bool) {
    if (bits == 8 && address == x2 + 8) return 128;
    if (bits != 64 || address != x1) throw 1;
    return memory;
  }
};
struct Environment {
  unsigned mode, events=0;
  bool ended=false;
  unsigned accesses=0;
  void observe_memory_site(u64 pc, unsigned count) {
    constexpr u64 offsets[] = {36, 52, 56};
    if (events != 3 || accesses >= 3 || pc != drive + offsets[accesses++] || count != 1) throw 1;
  }
  bool call(State& s, u64 pc, u64 target) {
    const auto expected = mode == 4 ? (events ? fault_event : first_fault)
                        : mode == 3 ? (events ? terminate_event : first_stop) : (events ? second : first);
    if (pc != drive+16 || s.x30 != pc+4 || target != expected ||
        s.x0 != 0 || s.x4 != 3-events || s.x1 != s.x2 || ended) throw 1;
    ++events;
    if (events == 2 && mode == 3) std::_Exit(s.memory + s.x6 + s.x19);
    if (events == 2 && mode == 4) {
      if (s.x12 != (10ull << 56) || s.x6 != 10 || s.memory != 9) throw 1;
      s.memory = 37;
      s.x19 = 11;
      throw 4;
    }
    s.x3 = mode == 4 ? fault_event : mode == 3 ? terminate_event : second;
    s.memory += events == 1 ? 2 : 3;
    s.x19 += events == 1 ? 3 : 4;
    s.x0 = events*10;
    if (events == 2 && mode == 2) throw 2;
    return events != 2 || mode != 1;
  }
  void tail(State& s, u64 pc, u64 target) {
    if (pc != drive+60 || target != finish || s.x30 != 55 || s.x0 != 87 ||
        s.x9 != 0xffffffffffffff80ull || s.x10 != 0xffffff80ull ||
        events != 3 || accesses != 3 || ended || mode) throw 1;
    ended = true;
  }
};
void adapter(State& s, Environment& env) {
)" + body + R"(
}
void wrong_order(State& s, Environment& env) {
)" + reordered + R"(
}
void deleted(State& s, Environment& env) {
)" + missing + R"(
}
void repeated(State& s, Environment& env) {
)" + duplicate + R"(
}
void moved_site(State& s, Environment& env) {
)" + moved + R"(
}
int main(int argc, char**) {
  if (argc == 3) {
    State s;
    s.x3 = first_fault;
    Environment env{4};
    try { adapter(s, env); }
    catch (int e) {
      if (e == 4 && env.events == 2 && !env.ended && s.x4 == 2 && s.x30 == drive+20 &&
          s.memory == 37 && s.x19 == 11 && s.x6 == 10 && s.x12 == (10ull << 56)) {
        const u64 words[]{s.memory, s.x19, s.x4, s.x6, s.x12, s.x30};
        for (auto word : words)
          for (unsigned shift = 0; shift != 64; shift += 8)
            std::putchar((word >> shift) & 255);
        return 0;
      }
    }
    return 7;
  }
  if (argc > 1) {
    State s;
    s.x3 = first_stop;
    Environment env{3};
    adapter(s, env);
    return 6;
  }
  void (*invalid[])(State&, Environment&) = {wrong_order, deleted, repeated, moved_site};
  for (auto run : invalid) {
    State s;
    Environment env{0};
    try { run(s, env); return 4; }
    catch (int code) { if (code != 1) return 5; }
  }
  for (unsigned mode=0; mode<3; ++mode) {
    State s;
    Environment env{mode};
    try {
      adapter(s, env);
      if (mode == 2) return 1;
    } catch (int e) { if (mode != 2 || e != 2) return 2; }
    if (env.ended != (mode == 0) || env.events != (mode ? 2 : 3) ||
        s.memory != (mode ? 12 : 15) || s.x6 != (mode ? 10 : 60)) return 3;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "events.cc", "-o", "events-host.o"});
  RunChecked({compiler, "events-host.o", "-o", "events-host"});
  RunChecked({"./events-host"});
  RunChecked({"./events-host", "stop"}, 23);
  const auto host_fault = RunChecked({"./events-host", "fault", "second"});
  Require(host_fault.size() == 48 && (guest_fault.empty() || guest_fault == host_fault),
          "callback fault changed visible memory, registers or resume address");
}

void VectorAddressing(const string& cli, const string& compiler, const string& include, bool big) {
  const string name = big ? "vector_address_be" : "vector_address_le";
  const auto dir = name + "-out";
  const auto code =
      Function("advance", "ldr d8,[x8],#16\nblr x5\nstr d8,[x4,#-8]!\nret") +
      Function("frame", "ldp d8,d31,[sp,#-16]!\nblr x5\nstp d31,d8,[sp],#16\nret") +
      Function("indexed", "ldr h8,[x2,x1,lsl #1]\nblr x5\nstr h8,[x4,x1,lsl #1]\nret") +
      Function("fixed", "ldr s8,[sp,#8]\nblr x5\nstr s8,[sp,#12]\nret") +
      Function("wide", "ldp q8,q31,[sp,#-32]!\nblr x5\nstp q31,q8,[sp],#32\nret") +
      Function("whole", "ldr q8,[x2]\nblr x5\nstr q8,[x4]\nret") +
      Function("patch_high", "ldr q8,[x2]\nblr x5\nins v8.d[1],x7\nstr q8,[x4]\nret") +
      Function("patch_low", "ldr q8,[x2]\nblr x5\nins v8.b[1],w7\nstr q8,[x4]\nret") +
      Function("split", "ldr q8,[x2]\nblr x5\nstr q8,[x4]\nldr d8,[x2]\nblr x5\nstr d8,[x4]\nstr q8,[x4]\nret") +
      Function("union_paths", "ldr q8,[x2]\ncbz x1,1f\nldr d8,[x3]\n1: blr x5\nstr q8,[x4]\nret") +
      Function("literal", "ldr d8,.Lpool\nblr x5\nstr d8,[x4]\nret") +
      Function("special", "ldnp d8,d31,[x2]\nblr x5\nstp d31,d8,[x4]\nret") +
      Function("bypassed", "cbz x1,1f\nldr d8,[x8],#8\n1: blr x5\nstr d8,[x4],#8\nret") +
      ".balign 8\n.Lpool: .quad 73\n";
  Assemble(name, code, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto rows = Export(cli, name + ".so", dir, 3);
  Require(rows.size() == 13, name);
  string bodies;
  for (const auto& row : rows) {
    const auto symbol = row.at("symbol").get<string>();
    const auto text = Read(fs::path(dir) / row.at("reading").at("path").get<string>());
    if (symbol == "special" || symbol == "bypassed") {
      Require(text.find("packed_v8") == string::npos, text);
      continue;
    }
    if (symbol == "patch_high" || symbol == "patch_low" || symbol == "union_paths") {
      Require(text.find("whole_v8") == string::npos && text.find(", s.vectors[8],") != string::npos, text);
      continue;
    }
    if (symbol == "whole" || symbol == "wide" || symbol == "split") {
      const auto refresh = text.find("whole_v8 = s.vectors[8];");
      Require(refresh != string::npos && refresh > text.find("normal_return_of(") &&
              text.find(symbol == "wide" ? ", whole_v31, whole_v8," : ", whole_v8,", refresh) != string::npos, text);
      if (symbol == "split") {
        Require(text.find(", packed_v8,") < text.rfind(", s.vectors[8],") &&
                text.rfind("whole_v8") < text.rfind("normal_return_of("), text);
        continue;
      }
      bodies += "void run_" + symbol + "(State& s){unsigned site;\n" + text + "\n}\n";
      continue;
    }
    const auto refresh = text.find("packed_v8 = s.vectors[8][0];");
    Require(refresh != string::npos && refresh > text.find("normal_return_of(") &&
            text.find("packed_v8", refresh + 9) != string::npos, text);
    if (symbol == "literal") {
      Require(text.find("s.function_address(") != string::npos, text);
      continue;
    }
    bodies += "void run_" + symbol + "(State& s){unsigned site;\n" + text + "\n}\n";
  }
  const string order = big ? "be" : "le";
  Write(name + ".cc", R"cpp(
#include <array>
#include <type_traits>
#include "abcd/native/guest_field.h"
using u64=unsigned long long;
using u32=unsigned;
using Vector=std::array<u64,2>;
enum Mode {Advance,Frame,Indexed,Fixed,Whole,Wide};
Mode mode;
unsigned step,stop;
void tick(){if(step==stop)throw 1;++step;}
struct State {
  u64 x1=3,x2=100,x4=4,x5=5,x8=32,x30=30,sp=64;
  std::array<u64,2> vectors[32]{};
  template<unsigned bits> auto load_)cpp" + order + R"cpp((u64 address,bool stack,bool tag){
    if constexpr(bits==128){
      if(step||mode!=Whole||stack||!tag||address!=100)throw 8;
      tick();return Vector{73,53};
    }else{
      if(step||stack!=(mode==Fixed)||tag==stack||
         address!=(mode==Advance?32:mode==Indexed?106:72)||bits!=(mode==Advance?64:mode==Indexed?16:32))throw 2;
      tick();return 73ull;
    }
  }
  template<unsigned bits> void store_)cpp" + order + R"cpp((u64 address,Vector value,bool stack,bool tag){
    if(step!=2||mode!=Whole||stack||!tag||address!=80||bits!=128||value!=Vector{~0ull,7})throw 9;
    tick();
  }
  template<unsigned bits> void store_)cpp" + order + R"cpp((u64 address,u64 value,bool stack,bool tag){
    if(step!=2||stack!=(mode==Fixed)||tag==stack||x4!=80||
       address!=(mode==Advance?72:mode==Indexed?90:108)||bits!=(mode==Advance?64:mode==Indexed?16:32)||
       value!=(~0ull>>(64-bits)))throw 3;
    tick();
  }
  template<unsigned bits> auto load_pair_)cpp" + order + R"cpp((u64 address,bool stack,bool tag){
    if constexpr(bits==128){
      if(step||mode!=Wide||sp!=64||!stack||!tag||address!=32)throw 10;
      tick();tick();return std::array{Vector{73,53},Vector{91,23}};
    }else{
      if(step||mode!=Frame||sp!=64||!stack||!tag||address!=48||bits!=64)throw 4;
      tick();tick();return Vector{73,91};
    }
  }
  template<unsigned bits> void store_pair_)cpp" + order + R"cpp((u64 address,Vector a,Vector b,bool stack,bool tag){
    if(step!=3||mode!=Wide||sp!=96||!stack||!tag||address!=96||bits!=128||
       a!=Vector{17,8}||b!=Vector{~0ull,7})throw 11;
    tick();tick();
  }
  template<unsigned bits> void store_pair_)cpp" + order + R"cpp((u64 address,u64 a,u64 b,bool stack,bool tag){
    if(step!=3||mode!=Frame||sp!=96||!stack||!tag||address!=96||bits!=64||a!=17||b!=~0ull)throw 5;
    tick();tick();
  }
};
State normal_return_of(u64 target,State s,unsigned at){
  if(step!=((mode==Frame||mode==Wide)?2:1)||target!=5||at!=4||s.x8!=(mode==Advance?48:32)||
     s.sp!=(mode==Wide?32:mode==Frame?48:64)||s.vectors[8][0]!=73||s.vectors[8][1]!=(mode>=Whole?53:0)||
     (mode==Wide&&s.vectors[31]!=Vector{91,23})||
     (mode==Frame&&s.vectors[31][0]!=91))throw 6;
  tick();s.x1=5;s.x4=80;s.sp=96;s.vectors[8]={~0ull,7};s.vectors[31]={17,8};return s;
}
void return_to(u64 target,State s){
  if(target!=30||step!=((mode==Frame||mode==Wide)?5:3)||s.x4!=(mode==Advance?72:80)||
     s.sp!=(mode==Wide?128:mode==Frame?112:96)||s.vectors[8][1]!=7)throw 7;
  ++step;
}
)cpp" + bodies + R"cpp(
int main(){
  void (*runs[])(State&)={run_advance,run_frame,run_indexed,run_fixed,run_whole,run_wide};
  for(auto m:{Advance,Frame,Indexed,Fixed,Whole,Wide}){
    mode=m;unsigned loads=(m==Frame||m==Wide)?2:1,total=2*loads+1;
    for(stop=0;stop<=total;++stop){
      State s;s.vectors[8]={42,13};step=0;
      try{runs[m](s);if(stop!=total||step!=total+1)return 1;}
      catch(int e){
        if(e!=1||step!=stop||stop==total)return 2;
        if(stop<loads&&(s.sp!=64||s.x8!=32||s.vectors[8][0]!=42||s.vectors[8][1]!=13))return 3;
        if(stop>loads&&(s.sp!=96||s.x4!=80||s.vectors[8][0]!=~0ull))return 4;
      }
    }
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", name + ".cc", "-o", name + ".o"});
  RunChecked({compiler, name + ".o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void VectorWords(const string& cli, const string& compiler, const string& include, bool big) {
  const string name = big ? "vector_words_be" : "vector_words_le";
  const auto dir = name + "-out";
  string code;
  for (string reg : {"b8", "h8", "s8", "d8"})
    code += Function(reg, "ldr " + reg + ",[x2]\nblr x5\nstr " + reg + ",[x4]\nret");
  auto add = [&](string symbol, string middle) {
    code += Function(symbol, "ldr d8,[x2]\nblr x5\n" + middle + "\nstr d8,[x4]\nret");
  };
  add("independent", "ldp q7,q9,[x3]");
  add("second", "ldp q7,q8,[x3]");
  add("upper_word", "ins v8.s[1],w7\nstr s8,[x3]");
  add("upper", "ins v8.d[1],x7");
  add("lower", "ins v8.b[7],w7");
  add("joined", "cbz x1,1f\nldr s8,[x3]\n1:");
  add("narrow", "str h8,[x3]");
  code += Function("mixed", "cbz x1,1f\nldr d8,[x2]\nblr x5\nstr d8,[x4]\nret\n"
                            "1: ldr s8,[x3]\nblr x6\nstr s8,[x7]\nret");
  code += Function("prior", "blr x6\nldr d8,[x2]\nblr x5\nstr d8,[x4]\nret");
  code += Function("reverse", "ldp d8,d31,[x2]\nblr x5\nstp d31,d8,[x4]\nret");
  code += Function("duplicate", "ldp s31,s8,[x2]\nblr x5\nstp s8,s8,[x4]\nret");
  code += Function("replace_first", "ldp d8,d31,[x2]\nblr x5\nins v8.b[0],w7\nstp d8,d31,[x4]\nret");
  code += Function("replace_second", "ldp d8,d31,[x2]\nblr x5\nldr s31,[x3]\nstp d8,d31,[x4]\nret");
  code += Function("bypass", "ldr d8,[x2]\ncbz x1,1f\nldr d31,[x3]\n1: blr x5\nstp d31,d8,[x4]\nret");
  code += Function("partial_refresh", "ldr d8,[x2]\nblr x5\nldr d31,[x3]\nstp d31,d8,[x4]\nret");
  code += Function("withdraw", "ldp d8,d31,[x2]\nblr x5\nstp d8,d31,[x4]\n"
                              "ins v8.b[0],w7\nstp d31,d8,[x4]\nret");
  for (unsigned count : {200u, 201u, 400u, 800u})
    code += Function("many" + std::to_string(count), "ldp d8,d31,[x2]\nblr x5\n.rept " +
                     std::to_string(count) + "\nstp d31,d8,[x4]\n.endr\nret");
  Assemble(name, code, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto rows = Export(cli, name + ".so", dir, 3);
  Require(rows.size() == 24, name);
  string bodies, runs;
  for (const auto& row : rows) {
    const auto symbol = row.at("symbol").get<string>();
    const auto text = Read(fs::path(dir) / row.at("reading").at("path").get<string>());
    const auto refresh = text.find("packed_v8 = s.vectors[8][0];");
    if (symbol.starts_with("many")) {
      const string operands = ", packed_v31, packed_v8, false, true)";
      std::size_t count = 0;
      for (auto at = text.find(operands); at != string::npos; at = text.find(operands, at + operands.size()))
        ++count;
      Require(count == std::stoul(symbol.substr(4)), symbol);
      continue;
    }
    if (symbol == "withdraw") {
      const auto prior = text.find(", packed_v8, packed_v31,");
      const auto later = text.find(", packed_v31, s.vectors[8][0],");
      Require(prior < later && later != string::npos, text);
      continue;
    }
    if (symbol == "reverse" || symbol == "duplicate") {
      const bool reverse = symbol == "reverse";
      const auto load = text.find(reverse ? "s.vectors[8] = {pair[0], 0ull};" :
                                           "s.vectors[8] = {u32(pair[1] /* field_4 */), 0ull};");
      const auto call = text.find("normal_return_of(");
      Require(load < call && call < refresh && refresh != string::npos &&
              text.find("packed_v8 = pair[") == string::npos, text);
      Require(text.find(reverse ? ", packed_v31, packed_v8, false, true)" :
                                  ", u32(packed_v8), u32(packed_v8), false, true)") != string::npos, text);
      Require((text.find("packed_v31") != string::npos) == reverse, text);
      const auto open = Read(fs::path(dir) / row.at("open_adapter").at("path").get<string>());
      Require(open.find("packed_v") == string::npos && open.find("load_pair_") != string::npos &&
              open.find("store_pair_") != string::npos, open);
      bodies += "void run_" + symbol + "(State s){unsigned site;\n" + text + "\n}\n";
      runs += "check(run_" + symbol + (reverse ? ",64,true);\n" : ",32,true);\n");
      continue;
    }
    if (symbol == "replace_first" || symbol == "replace_second" || symbol == "bypass") {
      const bool first = symbol == "replace_first";
      Require((text.find("packed_v8") == string::npos) == first &&
              (text.find("packed_v31") != string::npos) == first, text);
      Require(text.find(first ? ", s.vectors[8][0], packed_v31," :
                        symbol == "bypass" ? ", s.vectors[31][0], packed_v8," :
                                              ", packed_v8, s.vectors[31][0],") != string::npos, text);
      continue;
    }
    if (symbol == "partial_refresh")
      Require(text.find("packed_v31 = s.vectors") == string::npos &&
              text.find(", packed_v31, packed_v8,") != string::npos, text);
    if (symbol == "second") {
      const auto replacement = text.find("s.vectors[8] = pair[1]");
      Require(replacement > text.find("normal_return_of(") && refresh > replacement &&
              text.find(", packed_v8,", refresh) != string::npos, text);
      continue;
    }
    if (symbol == "upper_word") {
      Require(text.rfind(", s.vectors[8][0],") != string::npos, text);
      Require(refresh > text.find("normal_return_of(") &&
              text.find("u32(packed_v8)", refresh) < text.rfind(", s.vectors[8][0],") &&
              text.find(", packed_v8,") == string::npos, text);
      continue;
    }
    if (symbol == "lower" || symbol == "joined") {
      Require(text.find("packed_v8") == string::npos, text);
      continue;
    }
    if (symbol == "mixed") {
      Require(refresh != string::npos && refresh < text.rfind("packed_v8 = s.vectors[8][0];") &&
              text.find("u32(packed_v8), false, true)") != string::npos &&
              text.find(", packed_v8, false, true)") != string::npos, text);
      continue;
    }
    if (symbol == "narrow") Require(text.find("(u32(packed_v8) & 65535u)") != string::npos, text);
    Require(refresh != string::npos && refresh > text.rfind("normal_return_of(") &&
            text.find("packed_v8", refresh + 9) != string::npos, text);
    if (symbol.size() != 2) continue;
    const auto width = symbol == "b8" ? 8 : symbol == "h8" ? 16 : symbol == "s8" ? 32 : 64;
    bodies += "void run_" + symbol + "(State s){unsigned site;\n" + text + "\n}\n";
    runs += "check(run_" + symbol + "," + std::to_string(width) + ");\n";
  }
  const string order = big ? "be" : "le";
  Write(name + ".cc", R"cpp(
#include <array>
#include "abcd/native/guest_field.h"
using u64=unsigned long long;
using u32=unsigned;
unsigned width,step,stop;
bool paired;
void tick(){if(step==stop)throw 1; ++step;}
struct State {
  u64 x2=2,x4=4,x5=5,x30=30;
  std::array<u64,2> vectors[32]{};
  template<unsigned bits> std::array<u64,2> load_pair_)cpp" + order + R"cpp((u64 address,bool stack,bool tag){
    if(step||!paired||address!=2||width!=bits||stack||!tag)throw 7;
    tick();tick();return bits==64?std::array<u64,2>{73,19}:std::array<u64,2>{19,73};
  }
  template<unsigned bits> void store_pair_)cpp" + order + R"cpp((u64 address,u64 a,u64 b,bool stack,bool tag){
    if(step!=3||!paired||address!=41||width!=bits||stack||!tag||
       a!=(bits==64?29ull:0xffffffffull)||b!=(~0ull>>(64-bits)))throw 8;
    tick();tick();
  }
  template<unsigned bits> u64 load_)cpp" + order + R"cpp((u64 address,bool stack,bool tag){
    if(step||address!=2||width!=bits||stack||!tag)throw 2;
    tick();return 73;
  }
  template<unsigned bits> void store_)cpp" + order + R"cpp((u64 address,u64 data,bool stack,bool tag){
    if(step!=2||address!=41||width!=bits||stack||!tag||data!=(~0ull>>(64-bits)))throw 3;
    tick();
  }
};
State normal_return_of(u64 target,State s,unsigned at){
  if(step!=(paired?2:1)||target!=5||at!=4||s.vectors[8][0]!=73||s.vectors[8][1])throw 4;
  if(paired){if(s.vectors[31][0]!=19||s.vectors[31][1])throw 9;s.vectors[31]={29,31};}
  tick();s.vectors[8]={~0ull,77};s.x4=41;return s;
}
void return_to(u64 target,State s){
  if(step!=(paired?5:3)||target!=30||s.vectors[8][0]!=~0ull||s.vectors[8][1]!=77)throw 5;
  ++step;
}
void check(void (*run)(State),unsigned bits,bool pair=false){
  width=bits;paired=pair;
  unsigned total=pair?5:3;
  for(stop=0;stop<=total;++stop){
    step=0;State s;s.vectors[8][1]=55;s.vectors[31][1]=71;
    try{run(s);if(stop!=total||step!=total+1)throw 6;}
    catch(int e){if(e!=1||stop==total||step!=stop)throw;}
  }
}
)cpp" + bodies + "\nint main(){\n" + runs + "}\n");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", name + ".cc", "-o", name + ".o"});
  RunChecked({compiler, name + ".o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void RepeatedStores(const string& cli, const string& compiler, bool big) {
  const string name = big ? "stores_be" : "stores_le";
  const auto dir = name + "-out";
  string code;
  auto append = [&](const string& symbol, const string& body) {
    code += Function(symbol, "blr x3\n" + body + "\nret");
  };
  append("fields", "str q9,[x19,#16]\nstr q9,[x19,#32]\nstr q9,[x19,#48]\nstr q9,[x19,#64]");
  append("overlap", "stur x5,[x4,#-3]\nstur x5,[x4,#-1]\nstur x5,[x4,#1]\nstur x5,[x4,#3]");
  append("reuse", "ldp x5,x6,[x7]\nstp x6,x5,[x4]\nstp x6,x5,[x4,#16]\n"
                  "stp x6,x5,[x4,#32]\nstp x6,x5,[x4,#48]");
  append("descending", "stp x5,x6,[x4,#48]\nstp x5,x6,[x4,#24]\nstp x5,x6,[x4]\nstp x5,x6,[x4,#-24]");
  append("scattered", "strh w5,[x4,#2]\nstrh w5,[x4,#8]\nstrh w5,[x4,#14]\nstrh w5,[x4,#20]");
  append("join", "cbz x0,1f\nstr x5,[x4]\n1: str x5,[x4,#8]\nstr x5,[x4,#16]\nstr x5,[x4,#24]");
  append("changed", "stp x5,x6,[x4]\nstp x5,x7,[x4,#16]\nstp x5,x6,[x4,#32]\nstp x5,x6,[x4,#48]");
  append("width", "str x5,[x4]\nstr w5,[x4,#8]\nstr x5,[x4,#16]\nstr x5,[x4,#24]");
  append("update", "str x5,[x4]\nstr x5,[x4,#8]!\nstr x5,[x4,#16]\nstr x5,[x4,#24]");
  append("irregular", "str x5,[x4]\nstr x5,[x4,#8]\nstr x5,[x4,#24]\nstr x5,[x4,#32]");
  for (unsigned count : {200u, 201u, 400u, 800u})
    append("zero" + std::to_string(count), ".set displacement,0\n.rept " + std::to_string(count) +
           "\nstr xzr,[x4,#displacement]\n.set displacement,displacement+8\n.endr");
  Assemble(name, code, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  const auto rows = Export(cli, name + ".so", dir, 3);
  Require(rows.size() == 14, name);
  string pair, single, overlap, reuse;
  for (const auto& row : rows) {
    const auto symbol = row.at("symbol").get<string>();
    const auto text = Read(fs::path(dir) / row.at("reading").at("path").get<string>());
    const auto loop = text.find("for (u64 byte_offset");
    if (symbol == "fields") {
      Require(loop == string::npos, text);
      for (unsigned offset : {16u, 32u, 48u, 64u})
        Require(text.find(".field_" + std::to_string(offset) + ".store_") != string::npos, text);
    } else if (symbol == "reuse") {
      Require(loop != string::npos && text.find("byte_offset < 64ull; byte_offset += 16ull") != string::npos &&
              text.find("u64(pair_at_2[1]), u64(pair_at_2[0])", loop) != string::npos, text);
      reuse = text;
    } else if (symbol == "overlap") {
      Require(text.find("byte_offset < 8ull; byte_offset += 2ull") != string::npos, text);
      overlap = text;
    } else if (symbol == "descending" || symbol == "scattered" || symbol.starts_with("zero")) {
      const auto count = symbol.starts_with("zero") ? std::stoul(symbol.substr(4)) : 4;
      const auto stride = symbol == "descending" ? 24 : symbol == "scattered" ? 6 : 8;
      Require(loop != string::npos && loop == text.rfind("for (u64 byte_offset") &&
              text.find("byte_offset < " + std::to_string(count * stride) + "ull; byte_offset += " +
                        std::to_string(stride) + "ull") != string::npos, symbol + text);
      if (symbol == "descending") pair = text;
      if (symbol == "scattered") single = text;
      const auto executable = Read(fs::path(dir) / row.at("open_adapter").at("path").get<string>());
      Require(executable.find("byte_offset") == string::npos &&
              row.at("semantic_verification").at("call_boundary").at("normal_paths").at("memory_steps") ==
                  count * (symbol == "descending" ? 2 : 1), symbol);
    } else Require(loop == string::npos, symbol + text);
  }
  const string order = big ? "be" : "le";
  Write(name + ".cc", R"cpp(
using u64=unsigned long long;
using u32=unsigned;
unsigned done,stop,returns,total;
void step(){if(done==stop)throw 1; ++done;}
struct State {
  u64 x3=7,x4=1,x5=2,x6=3,x7=12,x30=9;
  struct Pair {u64 lanes[2];u64 operator[](unsigned i)const{return lanes[i];}};
  template<unsigned bits> Pair load_pair_)cpp" + order + R"cpp((u64 address,bool stack,bool tagged){
    static_assert(bits==64);
    if(stack||!tagged||address!=12||done)throw 6;
    step();step();return {{91,73}};
  }
  template<unsigned bits> void store_pair_)cpp" + order + R"cpp((u64 address,u64 a,u64 b,bool stack,bool tagged){
    static_assert(bits==64);
    if(stack||!tagged)throw 2;
    if(total==10){if(address!=16*(done/2)||a!=73||b!=91)throw 7;}
    else if(address!=64ull-24*(done/2)||a!=31||b!=42)throw 2;
    step();step();
  }
  template<unsigned bits> void store_)cpp" + order + R"cpp((u64 address,u64 a,bool stack,bool tagged){
    static_assert(bits==16||bits==64);
    if(stack||!tagged||address!=(bits==16?18+done*6:13+done*2)||a!=31)throw 3;
    step();
  }
};
State normal_return_of(u64 target, State s, unsigned pc){
  if(target!=7||pc)throw 4;
  s.x4=16;s.x5=31;s.x6=42;return s;
}
void return_to(u64 target, State){if(target!=9||done!=total)throw 5;++returns;}
void pairs(State s){unsigned site;
)cpp" + pair + "\n}\nvoid singles(State s){unsigned site;\n" + single +
      "\n}\nvoid overlaps(State s){unsigned site;\n" + overlap +
      "\n}\nvoid reuse(State s){unsigned site;\n" + reuse + R"cpp(
}
int main(){
  void (*runs[])(State)={pairs,singles,overlaps,reuse};
  for(auto run:runs){
    total=run==pairs?8:run==reuse?10:4;
    for(stop=0;stop<=total;++stop){
      done=returns=0;
      try{run({});if(stop!=total||returns!=1)return 1;}
      catch(int e){if(e!=1||stop==total||done!=stop||returns)return 2;}
    }
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + ".o"});
  RunChecked({compiler, name + ".o", "-o", name + "-host"});
  RunChecked({"./" + name + "-host"});
}

void ReadingLocals(const string& cli, const string& compiler, const string& include) {
  Assemble("locals", Function("observer",
      "add w9,w0,#3\nadd w10,w9,w1\nadd w9,w10,#5\nmov w10,wzr\n"
      "cbz w2,1f\nadd w9,w9,#7\n1: mov x19,x9\nblr x3\n"
      "add w9,w19,w9\nadd w0,w9,#1\nmov x9,xzr\nret") +
      // Explicit flag-register transfers are outside the current state proof.
      // A verified call followed by an unchecked step cannot seal the body.
      Function("unchecked_suffix", "blr x3\nmrs x0,nzcv\nret") +
      Function("reply_carry", "mov x8,x30\nblr x3\nadcs w2,w2,w9\nsbc w2,w2,wzr\nblr x3\n"
               "sbcs x2,x2,x9\nadc x2,x2,xzr\nmov x30,x8\nret") +
      Function("reply_conditional_compare", "mov x8,x30\nblr x3\nccmp w2,w9,#10,cs\nadc w2,w2,wzr\nblr x3\n"
               "ccmn x2,#1,#5,cc\nsbc x2,x2,xzr\nmov x30,x8\nret") +
      Function("reply_extract", "mov x8,x30\nblr x3\nextr w2,w9,w2,#31\nblr x3\n"
               "extr x2,x2,x9,#63\nror x2,x2,#9\nextr x2,xzr,x2,#0\nmov x30,x8\nret") +
      Function("signed_suffix", "blr x3\nsbfx x0,x0,#3,#9\nret") +
      Function("vector_run", "blr x3\nstp q0,q1,[x4,#16]\nstp q0,q1,[x4,#48]\n"
               "stp q0,q1,[x4,#80]\nstp q0,q1,[x4,#112]\nret") +
      Function("vector_entry", "blr x3\ncbz x0,1f\nstp q0,q1,[x4,#16]\n"
               "1: stp q0,q1,[x4,#48]\nstp q0,q1,[x4,#80]\nstp q0,q1,[x4,#112]\nret") +
      Function("vector_change", "blr x3\nstp q0,q1,[x4,#16]\nstp q0,q2,[x4,#48]\n"
               "stp q0,q1,[x4,#80]\nstp q0,q1,[x4,#112]\nret") +
      Function("vector_gap", "blr x3\nstp q0,q1,[x4,#16]\nstp q0,q1,[x4,#48]\n"
               "stp q0,q1,[x4,#96]\nstp q0,q1,[x4,#128]\nret") +
      Function("checked_suffix", "blr x3\nrev x0,x0\nret") +
      Function("word_moves", "mov w1,w0\nmov x2,x0\nblr x3\nmov w0,w0\nret") +
      Function("reply_length", "blr x3\nubfiz x1,x19,#4,#32\nstr w19,[x6]\nret") +
      Function("reply_address", "blr x3\nubfiz x1,x19,#4,#32\nstr w19,[x6]\n"
               "ldr w4,[x19]\nret") +
      Function("reply_wide", "blr x3\nubfiz x1,x19,#4,#32\nstr w19,[x6]\nmov x4,x19\nret") +
      Function("length_split", "blr x3\nubfiz x1,x19,#4,#32\nblr x3\nstr w19,[x6]\nret") +
      Function("length_reload", "blr x3\nldr w4,[x6]\nldr x0,[x6,#8]\nlsl x1,x4,#4\nret") +
      Function("length_product", "add w4,w1,w1,lsl #1\nubfiz x1,x4,#4,#32\nblr x3\nret") +
      Function("wide_product", "add x4,x1,x1,lsl #1\nlsl x1,x4,#4\nblr x3\nret") +
      Function("reply_compare", "blr x3\ncmp w21,#8\nb.hs 1f\nmov w0,w21\n1: ret") +
      Function("guarded_merge", "blr x3\ncbz w0,1f\nblr x4\n1: cbz w1,2f\nadd w20,w20,#7\n2: ret") +
      Function("guarded_unknown", "cbz w0,1f\nblr x4\n1: cbz w1,2f\nadd w20,w20,#7\n2: ret") +
      Function("guarded_update", "1: blr x3\ncbz w0,2f\nadd w20,w20,#7\nsub x21,x21,x4\ncbnz w1,1b\nret\n2: mov w1,#0\nret") +
      Function("reply_update", "1: blr x3\nadd w20,w20,#7\nsub x21,x21,x4\ncbnz w0,1b\nret") +
      Function("update_argument", "mov w20,#11\n1: mov w1,w20\nblr x3\nadd w20,w20,#7\ncbnz w0,1b\nret") +
      Function("feedback", "1: mov w0,w3\nblr x5\nmov w3,w0\nmov w0,#0\nlsr w6,w3,#8\nand w7,w3,#127\ncbnz w6,1b\nret") +
      Function("feedback_skip", "1: mov w0,w3\nblr x5\ncbz w1,2f\nmov w3,w0\n2: lsr w6,w3,#8\nand w7,w3,#127\ncbnz w6,1b\nret") +
      Function("exit_cursor", "1: add x24,x2,#1\nblr x5\ncmp x24,x6\nb.ne 1b\nret") +
      Function("exit_overwrite", "1: add x24,x2,#1\nblr x5\nmov x24,x7\ncmp x24,x6\nb.ne 1b\nret") +
      Function("word_chain", "mov w20,w2\n1: blr x5\nadd w0,w3,w20\nblr x5\nsub w0,w20,w3\ncbnz w0,1b\nret") +
      Function("word_replace", "mov w20,w2\n1: blr x5\nmov w20,w7\nadd w0,w3,w20\nblr x5\nsub w0,w20,w3\ncbnz w0,1b\nret") +
      Function("scaled_loop", "ubfiz x24,x2,#2,#32\n1: add x0,x3,x24\nblr x5\ncbnz w0,1b\nret") +
      Function("vector_cycle", "ldr d8,[x2]\n1: str d8,[x4]\nblr x5\ncbnz w0,1b\nret") +
      Function("vector_replace", "ldr d8,[x2]\nblr x5\nblr x6\nstr d8,[x4]\nret") +
      Function("vector_choice", "ldr d8,[x2]\ncbz x1,1f\nblr x5\nb 2f\n1: blr x6\n2: str d8,[x4]\nret") +
      Function("vector_skip", "cbz w1,1f\nldr d8,[x2]\n1: str d8,[x4]\nblr x5\nret") +
      Function("vector_overwrite", "ldr d8,[x2]\nldr s8,[x3]\nstr d8,[x4]\nblr x5\nret") +
      Function("flag_cycle", "mov w24,#5\n1: blr x5\nsubs w24,w24,#1\nb.ne 1b\nret") +
      Function("scalar_cycle", "mov w20,w1\nmov w21,w2\nmov w22,#99\n1: cmp x20,x0\nb.eq 2f\nadd x0,x21,x6\nstr x22,[x7]\nblr x5\nb 1b\n2: ret") +
      Function("word_seed", "mov w20,w1\n1: add w0,w20,w2\nblr x3\nsub w4,w0,w20\ncbnz w4,1b\nmov x0,x20\nret") +
      Function("word_seed_target", "mov w20,w1\n1: add w0,w20,w2\nblr x20\nsub w4,w0,w20\ncbnz w4,1b\nret") +
      Function("guarded_pointer", "cbz w1,2f\n1: ldr x9,[x2]\nstr w1,[x9]\nldr w0,[x9,#4]\ncbz w0,3f\n2: blr x3\ncbnz w0,1b\n3: ret") +
      Function("through_guard", "mov x19,x1\nblr x3\ncbz w0,1f\nblr x4\nstr x2,[x19]\n1: ret") +
      Function("changed_guard", "mov x19,x1\nblr x3\ncbz w0,1f\nadd x19,x19,#8\n1: blr x4\nstr x2,[x19]\nret") +
      Function("cleanup_result", "blr x3\ncbz w0,1f\nmov w19,w0\nb 2f\n1: mov w19,#0\n2: blr x4\nmov w0,w19\nret") +
      Function("saved_chain", "mov w19,w1\nldr x20,[x2]\nblr x3\nblr x4\nadd x0,x0,x19\nadd x0,x0,x20\neor x0,x0,x20\nret") +
      Function("indexed_chain", "ldrsh x19,[x2,x1,lsl #1]\nmov x2,x0\nblr x3\nadd x0,x0,x19\nret") +
      Function("stack_chain", "ldrsb w19,[sp,#7]\nblr x3\nadd x0,x0,x19\nret") +
      Function("post_chain", "ldr x19,[x2],#8\nblr x3\nadd x0,x0,x19\nret") +
      Function("repeated_chain", "mov x19,x1\nblr x3\nadd x0,x0,x19\nblr x4\nadd x0,x0,x19\nret") +
      Function("changed_chain", "mov x19,x1\nblr x3\nadd x0,x0,x19\nadd x19,x19,#1\nblr x4\nadd x0,x0,x19\nret") +
      Function("result_join", "cbz w1,1f\nblr x3\nb 2f\n1: mov w19,#5\n2: mov w0,w19\nret") +
      Function("wide_join", "cbnz w1,1f\nmov w19,#5\nb 2f\n1: blr x3\n2: mov x0,x19\nret") +
      Function("result_unknown", "cbz w1,1f\nblr x3\n1: mov w0,w19\nret") +
      Function("result_replies", "cbz w1,1f\nblr x3\nb 2f\n1: blr x4\nadd x20,x20,#4\n2: mov w0,w19\nret") +
      Function("optional_update", "mov x22,#0\nmov x5,#3\n1: cbz x22,2f\ncbz w1,2f\n"
               "blr x3\n2: add x22,x22,#1\nsub x5,x5,#1\ncbnz x5,1b\nmov x0,x22\nret") +
      Function("update_overwrite", "blr x3\nmov x20,x4\nadd x20,x20,#7\nret") +
      Function("update_bypass", "cbz w0,1f\nblr x3\n1: add x20,x20,#7\nret") +
      Function("update_merge", "cbz w0,1f\nblr x3\nb 2f\n1: blr x4\n2: add x20,x20,#7\nret") +
      Function("reply_range", "blr x3\ncbz w0,1f\nmov w1,w21\nsub x2,x8,x21\n1: ret") +
      Function("reply_range_split", "blr x3\nmov w1,w21\nblr x4\nsub x2,x8,x21\nret") +
      Function("reply_range_merge", "cbz w0,1f\nblr x3\nb 2f\n1: blr x4\n"
               "2: mov w1,w21\nsub x2,x8,x21\nret") +
      Function("reply_join_compare", "cbz w0,1f\nblr x3\nb 2f\n1: blr x4\n"
               "2: cmp w21,#7\nb.eq 3f\nmov x1,x21\n3: ret") +
      Function("reply_range_bypass", "cbz w0,1f\nblr x3\n1: mov w1,w21\nsub x2,x8,x21\nret") +
      Function("reply_bases", "1: blr x3\nstr x0,[x19]\nstr x1,[x20]\n"
               "str x0,[x19,#8]\nstr x1,[x20,#16]\ncbnz w2,1b\nret") +
      Function("reply_changed", "blr x3\nstr x0,[x19],#8\nstr x1,[x19]\nret") +
      Function("vector_base", "blr x3\nmovi v19.16b,#0\nstr x0,[x19]\n"
               "ldr q19,[x19,#16]\nstp q19,q20,[x19,#32]\nstr q19,[x19,#64]\nret") +
      Function("vector_writeback", "blr x3\nstr q1,[x19],#16\nstr q1,[x19]\nret") +
      Function("vector_replaced", "blr x3\nstr q19,[x19]\numov x19,v2.d[0]\nstr q19,[x19]\nret") +
      Function("vector_split", "blr x3\nstr q19,[x19]\nblr x4\nstr q19,[x19]\nret") +
      Function("response_object", "ldr w8,[x1,#4]\nmov x19,x1\nldr w9,[x1,#8]\nblr x3\n"
               "fmov d19,xzr\nfmov d19,d19\nstur q19,[x19,#4]\nret") +
      Function("callback_slots", "mov x19,x3\nmov w20,w2\nblr x4\nmov w1,w20\nblr x19\nret") +
      Function("callback_overwrite", "mov x19,x3\nblr x4\nmov x19,x2\nblr x19\nret") +
      Function("callback_latest", "blr x4\nblr x5\nblr x19\nret") +
      Function("pair_before", "ldp w8,w9,[x1]\nadd x0,x8,x9\nblr x3\nret") +
      Function("pair_after", "blr x3\nldp x8,x9,[x1]\nadd x0,x8,x9\nret") +
      Function("pair_kill", "ldp x19,x20,[x1]\nblr x3\nadd x0,x19,x20\nret") +
      Function("single_history", "ldrsw x20,[x1,#8]\nblr x3\nblr x4\nadd x0,x2,x20\nret") +
      Function("single_pair_history", "ldpsw x20,x19,[x1]\nblr x3\nadd x0,x2,x20\nret") +
      Function("pair_history", "ldpsw x20,x19,[x1]\nblr x3\nadd x0,x0,x19\nadd x0,x0,x20\neor x0,x0,x20\nret") +
      Function("pair_history_post", "ldp w19,w20,[sp],#16\nblr x3\nblr x4\nadd x0,x0,x19\nadd x0,x0,x20\neor x0,x0,x20\nret") +
      Function("pair_history_kill", "ldp x19,x20,[x1,#8]!\nmov w19,#5\nblr x3\nadd x0,x0,x19\nadd x0,x0,x20\neor x0,x0,x20\nret") +
      Function("pair_history_merge", "ldp x19,x20,[x1]\ncbz x5,1f\nldp x19,x20,[x1]\n1: blr x3\n"
                                     "add x0,x0,x19\nadd x0,x0,x20\neor x0,x0,x20\nret") +
      Function("pair_join", "ldp x8,x9,[x1]\ncbz x2,1f\nblr x3\n1: add x0,x8,x9\nret") +
      Function("pair_replace", "blr x3\nldp x8,x9,[x1]\nmov w8,w4\nadd x0,x8,x9\nret") +
      Function("pair_local", "1: ldp x8,x9,[x1]\nadd x0,x8,x9\nblr x3\ncbnz x2,1b\nret") +
      Function("pair_outer_jump", "cbz x2,2f\n1: ldp x8,x9,[x1]\nadd x0,x8,x9\n"
               "cbz x4,3f\nblr x3\ncbnz x2,1b\n2: ret\n3: mov x0,x5\nret") +
      Function("pair_escape", "1: ldp x8,x9,[x1]\ncbnz x2,1b\nadd x0,x8,x9\nblr x3\nret") +
      Function("pair_latch", "1: ldp x8,x9,[x1]\ncmp x8,x9\nb.ne 1b\nblr x3\nret") +
      Function("pair_index", "ldp x8,x9,[x1]\nldr x0,[x2,x9,lsl #3]\nblr x3\nret") +
      Function("load_index", "ldr w19,[x1]\nstr w2,[x0,x19,lsl #2]\nblr x3\nmov w0,w19\nret") +
      Function("load_index_kill", "ldr w19,[x1]\nblr x3\nstr w2,[x0,x19,lsl #2]\nret") +
      Function("computed_index", "mul w8,w1,w2\nsub w9,w3,w8\nldr x4,[x5,w9,uxtw #3]\n"
               "and w9,w6,#255\nadd w0,w9,#1\nbl observer\nret") +
      Function("computed_kill", "sub w8,w1,w2\nblr x3\nadd w0,w8,#1\nbl observer\nret") +
      Function("computed_merge", "cbz x4,1f\nsub w8,w1,w2\nb 2f\n1: add w8,w1,w2\n"
               "2: add w0,w8,#1\nbl observer\nret") +
      Function("callback_guard", "mov x19,x3\nblr x4\ncbz x0,1f\nblr x19\n1: ret") +
      Function("callback_bypass", "cbz x0,1f\nblr x4\n1: blr x19\nret") +
      Function("callback_merge", "cbz w2,1f\nblr x4\nb 2f\n1: blr x5\n2: blr x19\nret") +
      Function("offset_reply", "blr x4\nldr x8,[x1,#8]\nadd x9,x8,x24\nldr w0,[x9,#12]\nret") +
      Function("offset_left", "blr x4\nldr x8,[x1,#8]\nadd x9,x24,x8\nldr w0,[x9,#12]\nret") +
      Function("offset_value", "blr x4\nldr x8,[x1,#8]\nadd x9,x8,x24\nret") +
      Function("offset_kill", "blr x4\nldr x8,[x1,#8]\nmov x24,x3\nadd x9,x8,x24\nldr w0,[x9,#12]\nret") +
      Function("callback_mixed", "cbz w2,1f\nblr x4\nb 2f\n1: mov x19,x5\n2: blr x19\nret") +
      Function("callback_replies", "blr x4\n1: ldr x1,[x20]\nldr x2,[x20,#8]\nblr x19\ncbnz w0,1b\nret") +
      Function("counted_store", "ldr x7,[x21,#16]\nblr x3\nstp x4,x5,[x21]\nmov x10,x0\ncbz x10,2f\n1: subs x10,x10,#1\nstr w4,[x6],#4\nb.ne 1b\n2: ret") +
      Function("indexed_callback", "blr x5\nadd x24,x6,#32\n1: ldr x3,[x24,x7,lsl #3]\nudiv w9,w21,w8\nmsub w2,w9,w8,w21\nblr x3\nadd w21,w21,#97\ncbnz w0,1b\nret") +
      Function("indexed_bypass", "cbz w0,1f\nadd x24,x6,#32\n1: ldr x3,[x24,x7,lsl #3]\nblr x3\ncbnz w0,1b\nret") +
      Function("indexed_narrow", "add w24,w6,#32\n1: ldr x3,[x24,x7,lsl #3]\nblr x3\ncbnz w0,1b\nret") +
      Function("callback_loop", "mov x19,x3\nmov x20,x2\n1: mov x1,x20\nblr x19\ncbnz w0,1b\nret") +
      Function("callback_word", "mov w19,w3\n1: blr x19\ncbnz w0,1b\nret") +
      Function("callback_unseeded", "cbz w1,1f\nmov x19,x3\n1: blr x19\ncbnz w0,1b\nret") +
      Function("response_data", "mov w20,w1\nblr x3\nstr w20,[x0,#12]\nret") +
      Function("response_overwrite", "mov x19,x1\nblr x3\nfmov x19,d0\nstr q1,[x19]\nret") +
      Function("response_second", "mov x19,x1\nblr x3\nblr x4\nstr q1,[x19]\nret") +
      Function("reply_bypass", "cbz w2,1f\nblr x3\n1: str x0,[x19]\nstr x1,[x19,#8]\nret") +
      Function("reply_split", "blr x3\nstr x0,[x19]\nblr x3\nstr x1,[x19,#8]\nret") +
      Function("reply_guard", "blr x3\ncbz w2,1f\nstr x0,[x19]\nstr x1,[x19,#8]\n1: ret") +
      Function("signed_records", "ldur w8,[x1,#-8]\nldr w9,[x1,#4]\nblr x3\n"
               "stur w8,[x19,#-8]\nldr w9,[x19,#4]\nblr x3\n"
               "stur w8,[x19,#-8]\nldur w9,[x19,#-4]\nret") +
      Function("reply_cross_zero", "blr x3\nstur x0,[x19,#-4]\nldr w1,[x19]\nstr x2,[x19,#8]\nret") +
      Function("entry_cross_zero", "stur x0,[x1,#-4]\nldr w8,[x1]\nstr x2,[x1,#8]\nblr x3\nret") +
      Function("reply_overlap", "blr x3\nstr x0,[x19]\nldr w1,[x19,#4]\nstr x2,[x19,#8]\nret") +
      Function("reply_input", "blr x3\nldr x0,[x19,#8]\nldr w1,[x19,#4]\nblr x4\nret") +
      Function("reply_conflict", "blr x3\nldr x0,[x19,#8]\nldr w1,[x19,#12]\nblr x4\nret") +
      Function("table_input", "mov x8,#4096\nldr x0,[x8,w1,uxtw #3]\nmov x8,#0\nmov w1,#7\nblr x3\nret") +
      Function("table_stride", "mov x8,#4096\nldr x0,[x8,w1,uxtw]\nmov w1,#7\nblr x3\nret") +
      Function("element_input", "ldr x8,[x6,#8]\nldr w0,[x8,w1,uxtw #2]\nmov w1,#3\nblr x3\nret") +
      Function("element_stride", "ldr x8,[x6,#8]\nldr w0,[x8,w1,uxtw]\nmov w1,#3\nblr x3\nret") +
      Function("reply_same", "blr x3\nstr x0,[x19]\nldr x1,[x19]\nret") +
      Function("reply_reread", "blr x3\nldur w0,[x19,#-4]\nstr w7,[x8]\nldur w1,[x19,#-4]\nmov x2,x19\nret") +
      Function("reply_width", "blr x3\nldr w0,[x19]\nldr x1,[x19]\nret") +
      Function("reply_refresh", "1: blr x3\nldr w0,[x19,#12]\nadd w0,w0,#1\nstr w0,[x19,#12]\ncbnz w2,1b\nret") +
      Function("reply_mixed", "blr x3\nldrsw x0,[x19]\nstr x0,[x19,#8]\nadd x2,x3,w19,sxtw\nret") +
      Function("reply_objects", "blr x3\nstr x0,[x19]\nldr w1,[x19,#8]\nmov x2,x19\n"
               "blr x4\nstr w0,[x19]\nldr x1,[x19,#16]\nret") +
      Function("reply_cursor", "blr x3\nstr x0,[x19]\nstr x1,[x19,#8]\n"
               "1: str x2,[x19],#8\nsub x5,x5,#1\ncbnz x5,1b\nret") +
      Function("reply_late_join", "blr x3\ncbz w2,1f\nstr x0,[x19]\n"
               "1: str x1,[x19,#8]\ncbz x4,2f\nmov w19,w6\n2: str x2,[x19,#16]\nret") +
      Function("reply_merge", "cbz w2,1f\nblr x3\nb 2f\n1: blr x4\n"
               "2: str x0,[x19]\nstr x1,[x19,#8]\nret") +
      Function("reply_replace", "blr x3\ncbz w2,1f\nmov x19,x4\n"
               "1: str x0,[x19]\nstr x1,[x19,#8]\nret") +
      Function("two_replies", "blr x3\nadd x4,x0,#1\nadd w5,w0,#2\n"
               "blr x3\nadd x6,x0,#3\nadd w7,w0,#4\nret") +
      Function("bypass_reply", "cbz w1,1f\nblr x3\n1: add x4,x0,#1\nadd w5,w0,#2\nret") +
      Function("merge_reply", "cbz w1,1f\nblr x3\nb 2f\n1: mov w0,#7\n"
               "2: add x4,x0,#1\nadd w5,w0,#2\nret") +
      Function("loop_reply", "1: blr x3\nadd x4,x0,#1\nadd w5,w0,#2\ncbnz w1,1b\nret") +
      Function("unused_reply", "blr x3\nmov x0,x2\nadd x4,x0,#1\nadd w5,w0,#2\nret") +
      Function("handoff", "blr x3\nmov w1,w0\nmov x0,x5\nblr x6\nmov x2,x0\nret") +
      Function("handoff_kill", "blr x3\nmov w0,w4\nmov x2,x0\nret") +
      Function("handoff_bypass", "cbz w1,1f\nblr x3\n1: mov x2,x0\nret") +
      Function("word_scale", "ldr w9,[x6]\nmov w9,w9\nmov x8,#24\numull x1,w8,w9\nblr x3\nret") +
      Function("word_narrow", "ldr x9,[x6]\nmov w9,w9\nlsl x1,x9,#2\nblr x3\nret") +
      Function("word_reset", "ldr w9,[x6]\nmov w9,w9\nblr x3\nlsl x1,x9,#2\nret") +
      Function("reload_target", "ldr x8,[sp,#16]\nblr x8\nldr x8,[sp,#16]\nblr x8\nret") +
      Function("link_target", "ldr x30,[sp,#8]\nblr x30\nret") +
      Function("masked_shift", "mov w8,#3\nldr w9,[x6,#4]\nbic w8,w8,w1\n"
               "lsr w21,w9,w8\nmov w2,w21\nblr x3\nret") +
      Function("shift_barrier", "ldr x8,[x6]\nand x9,x1,#63\nblr x3\n"
               "lslv x2,x8,x9\nblr x4\nret") +
      Function("shared_shift", "mov x8,#15\neor x9,x8,x1\nand x10,x9,x2\n"
               "ror x4,x5,x10\nasr x6,x7,x10\nblr x3\nret") +
      Function("slot_update", "blr x3\nldr w8,[sp,#8]\nstr w5,[sp,#8]\nadd w8,w8,#1\n"
               "str w8,[sp,#8]\nret") +
      Function("slot_replace", "blr x3\nldr w8,[sp,#8]\nmov w8,w5\nadd w8,w8,#1\n"
               "str w8,[sp,#8]\nret") +
      Function("slot_cursor", "blr x3\nldr x8,[sp]\nldr x8,[x8,#16]\nstr x8,[sp]\nret") +
      Function("captured_frame", "add x6,sp,#32\nstur w4,[x6,#-8]\nsub sp,sp,#16\n"
               "ldur w8,[x6,#-8]\nblr x3\nldur w4,[x6,#-8]\nret") +
      Function("cross_zero", "add x6,sp,#32\nstur x4,[x6,#-4]\nldr w5,[x6]\n"
               "ldur x8,[x6,#-4]\nblr x3\nret") +
      Function("interior", "ldr x6,[sp]\nstur w4,[x6,#-8]\nldur w8,[x6,#-8]\nblr x3\nret") +
      Function("flag_chain", "subs w14,w8,w9\nadcs w15,w14,w10\nadd w0,w15,w14\n"
               "mov w1,#4\nblr x4\nret") +
      Function("flag_transfer", "subs w0,w8,w9\nadcs w1,w10,w11\nands w2,w12,w13\nblr x4\nret") +
      Function("frame_copy", "blr x3\nldr w8,[sp,#12]\nstr w1,[x2]\nstr w8,[sp,#4]\nldr w8,[sp,#12]\nstr w8,[sp,#8]\nret") +
      Function("slot_copy", "blr x3\nldr w8,[sp,#12]\nstr w1,[x2]\nstr w8,[x4,#4]\nldr w8,[sp,#12]\nstr w8,[x4,#8]\nret") +
      Function("slot_clobber", "ldr w8,[sp,#12]\nblr x3\nstr w8,[x4,#4]\nret") +
      Function("slot_views", "str x0,[sp,#8]\nldr x8,[sp,#8]\nstr w1,[x8]\nblr x3\nldr x9,[sp,#8]\nldr w0,[x9,#4]\nret") +
      Function("matching_views", "str x0,[sp,#8]\nstr x1,[sp,#16]\nldr x8,[sp,#8]\nldr w9,[x8]\nldr x8,[sp,#16]\nstr w9,[x8]\nblr x3\nldr x8,[sp,#8]\nldr w9,[x8,#4]\nldr x8,[sp,#16]\nstr w9,[x8,#4]\nret") +
      Function("reply_views", "blr x3\nldr x8,[x19,#8]\nstr w1,[x8]\nldr x9,[x19,#8]\nldr w0,[x9,#4]\nret") +
      Function("disjoint_replies", "blr x3\nldr x8,[x19,#8]\nstr w1,[x8]\nblr x4\nldr x9,[x19,#8]\nldr w0,[x9,#4]\nret") +
      Function("slot_overlap", "str x0,[sp,#8]\nldr x8,[sp,#8]\nstr x1,[x8]\nblr x3\nldr x9,[sp,#8]\nldr w0,[x9,#4]\nret") +
      Function("frame_transition", "add x29,sp,#32\nstur w1,[x29,#-12]\nblr x3\nldur w0,[x29,#-12]\nret") +
      Function("frame_transition_overlap", "add x29,sp,#32\nstur x1,[x29,#-16]\nblr x3\nldur w0,[x29,#-12]\nret") +
      Function("frame_loop", "1: ldur w8,[x29,#-8]\nldur w9,[x29,#-8]\nblr x3\ncbnz w0,1b\nret") +
      Function("frame_overlap", "1: ldur x8,[x29,#-8]\nldur w9,[x29,#-4]\nldur x10,[x29,#-8]\nblr x3\ncbnz w0,1b\nret") +
      Function("copy_stack", "blr x3\nldr w8,[sp,#12]\nstr w8,[x1]\nldr w8,[sp,#12]\nstr w8,[x1,#4]\nret") +
      Function("branch_stack", "blr x3\ncbz w0,1f\nstr w4,[x1]\n1: ldr w8,[sp,#16]\nstr w8,[x1,#4]\nret") +
      Function("replace_stack", "blr x3\nldr w8,[sp,#12]\nmov w8,w2\nstr w8,[x1]\nret") +
      Function("dynamic_stack", "str w4,[sp,#12]\nblr x3\nldr w8,[sp,#12]\nldr w4,[sp,#12]\nret") +
      Function("slot_once", "str w4,[sp,#12]\nblr x3\nldr w0,[sp,#12]\nblr x6\nret") +
      Function("saved_only", "str x19,[sp,#16]\nblr x3\nldr x19,[sp,#16]\nret") +
      Function("overlap_stack", "str x4,[sp,#8]\nblr x3\nldr x8,[sp,#8]\nldr w4,[sp,#12]\n"
               "ldr x4,[sp,#8]\nret") +
      Function("slot_reply", "blr x3\nldr w8,[sp,#12]\nadd w4,w8,w0\nstr w4,[sp,#12]\nret") +
      Function("reply_pair", "blr x3\nadd w21,w0,w21\nret") +
      Function("reply_cursor_load", "blr x3\nldr x22,[x22,#24]\nldr x22,[x22,#8]\nret") +
      Function("reply_cursor_kill", "blr x3\nmov x22,x6\nldr x22,[x22,#24]\nret") +
      Function("reply_reverse", "blr x3\nsub x4,x19,x0\nret") +
      Function("reply_replaced", "blr x3\nmov x19,x5\nsub x4,x19,x0\nret") +
      Function("reply_pair_bypass", "cbz x5,1f\nblr x3\n1: sub x4,x19,x0\nret") +
      Function("reply_narrow", "blr x3\nmov w8,w0\nmov x0,#5\nstr w8,[x2,#4]\n"
               "blr x3\nadd w9,w0,#3\nstr w9,[sp,#8]\nstr x0,[sp,#16]\nret") +
      Function("reply_narrow_kill", "blr x3\nmov w8,w0\nmov w8,#4\nstr w8,[x2]\nret") +
      Function("reply_narrow_join", "blr x3\ncbz x1,1f\nmov w8,w0\nb 2f\n1: mov w8,#4\n2: str w8,[x2]\nret") +
      Function("reply_store", "blr x3\nldr x8,[sp,#8]\nstr w0,[x8,#4]\nret") +
      Function("reply_store_kill", "blr x3\nmov w0,w5\nstr w0,[x8,#4]\nret") +
      Function("reply_store_join", "cbz x5,1f\nblr x3\n1: str w0,[x8,#4]\nret") +
      Function("reply_slot", "blr x3\nldur x8,[sp,#-8]\nsub x4,x0,x8\nret") +
      Function("slot_kill", "blr x3\nmov x0,x2\nldr w8,[sp,#12]\nadd w4,w8,w0\nret") +
      Function("slot_index", "blr x3\nldr x8,[sp,x1]\nsub x4,x0,x8\nret") +
      Function("slot_stride", "blr x3\nldr w8,[sp,#12]\nadd x4,x5,x8,lsl #2\n"
               "str w6,[x7]\nldr w8,[sp,#12]\nsub x4,x4,x8,lsl #3\nret") +
      Function("slot_product", "blr x3\nldr w8,[sp,#12]\nmul w4,w8,w6\nret") +
      Function("reply_field", "blr x3\nldr w8,[x5,#8]\neor w8,w8,w0\nstr w8,[x5,#8]\nret") +
      Function("reply_reverse_field", "blr x3\nldr x8,[x5]\nsub x6,x0,x8\nret") +
      Function("reply_field_kill", "blr x3\nldr w8,[x5]\nmov w8,w6\neor w8,w8,w0\nret") +
      Function("reply_field_join", "cbz x6,1f\nblr x3\n1: ldr w8,[x5]\neor w8,w8,w0\nret") +
      Function("combine_reads", "blr x3\nldr w8,[x5,#8]\nstr w7,[x5,#8]\n"
               "ldr w9,[x5,#8]\nadd w8,w8,w9\nret") +
      Function("replace_read", "blr x3\nldr w8,[x5,#8]\nmov w8,w7\n"
               "ldr w9,[x5,#8]\nadd w8,w8,w9\nret") +
      Function("stride_overwrite", "blr x3\nldr w8,[sp,#12]\nmov x8,x2\nadd x4,x5,x8,lsl #2\nret") +
      Function("stride_join", "blr x3\nldr w8,[sp,#12]\ncbz w2,1f\nmov x8,x2\n"
               "1: add x4,x5,x8,lsl #2\nret") +
      Function("reply_target", "blr x3\nblr x0\nret") +
      Function("lost_target", "ldr x8,[sp,#16]\nblr x3\nblr x8\nret") +
      Function("narrow_target", "ldr w8,[sp,#16]\nblr x8\nret") +
      Function("copy_record", "mov x8,x1\nldr w0,[x1,#4]\nmov x1,x5\nmov x9,x8\n"
               "str w0,[x9,#8]\nblr x3\nldr w2,[x9,#8]\nret") +
      Function("node_pair", "ldr x8,[x1]\nmov x19,x8\n1: ldr w0,[x19]\n"
               "stp w0,w2,[x19,#4]\nldr x19,[x19,#16]\ncbnz x19,1b\nblr x3\nret") +
      Function("node_pair_overlap", "ldr x8,[x1]\nmov x19,x8\n1: ldr w0,[x19,#12]\n"
               "stp x0,x2,[x19]\nldr x19,[x19,#16]\ncbnz x19,1b\nblr x3\nret") +
      Function("pair_members", "ldp x8,x9,[x1,#-8]\nstr x9,[x1,#8]\nmov x0,x8\nblr x3\nret") +
      Function("pair_reply", "blr x3\nldr w0,[x19]\nstp w0,w1,[x19,#4]\nret") +
      Function("node_walk", "ldr x8,[x1]\nmov x19,x8\n1: ldr w0,[x19]\n"
               "ldr x19,[x19,#16]\ncbnz x19,1b\nblr x3\nret") +
      Function("node_overlap", "ldr x8,[x1]\nmov x19,x8\n1: ldr w0,[x19,#20]\n"
               "ldr x19,[x19,#16]\ncbnz x19,1b\nblr x3\nret") +
      Function("node_single", "ldr x8,[x1]\nmov x19,x8\n1: ldr x19,[x19,#16]\n"
               "cbnz x19,1b\nblr x3\nret") +
      Function("loop_record", "mov x8,x1\nldr w0,[x1,#4]\n1: mov x9,x8\nmov x8,x9\n"
               "cbnz w4,1b\nstr w0,[x8,#8]\nblr x3\nret") +
      Function("narrow_record", "ldr w0,[x1,#4]\nmov w8,w1\nstr w0,[x8,#8]\nblr x3\nret") +
      Function("mixed_record", "ldr w0,[x1,#4]\nmov x8,x1\ncbz w4,1f\nmov x8,x5\n"
               "1: str w0,[x8,#8]\nblr x3\nret") +
      Function("entry_record", "ldr w0,[x1,#4]\nstr w0,[x1,#8]\nldr w2,[x1,#8]\n"
               "blr x3\nldr w4,[x1,#4]\nret") +
      Function("overlap_record", "ldr x0,[x1]\nldr w4,[x1,#4]\nldr w2,[x1,#8]\nblr x3\nret") +
      Function("single_field", "ldr w0,[x1,#4]\nstr w0,[x1,#4]\nblr x3\nret") +
      Function("changed_record", "ldr w0,[x1,#4]\ncbz w4,1f\nmov x1,x5\n"
               "1: str w0,[x1,#8]\nblr x3\nret") +
      Function("signed_record", "ldrsb x0,[x1,#3]\nldr w2,[x1,#4]\nblr x3\nret") +
      Function("entry_elements", "ldr w8,[x0,#4]\nldr w9,[x0,#8]\nmov x5,x0\n"
               "ldr w0,[x5,w1,uxtw #2]\nmov w1,#7\nblr x3\nret") +
      Function("entry_widths", "ldr x8,[x0,x1,lsl #3]\nstr w2,[x0,x1,lsl #2]\n"
               "mov x0,x8\nblr x3\nret") +
      Function("entry_replaced", "cbz w4,1f\nmov x0,x5\n1: ldr w0,[x0,w1,uxtw #2]\nblr x3\nret") +
      Function("entry_after_call", "blr x3\nldr w0,[x0,w1,uxtw #2]\nblr x4\nret") +
      Function("entry_bad_stride", "ldr w0,[x0,w1,uxtw]\nblr x3\nret") +
      Function("entry_index", "ldr x8,[x6,#8]\nldr w0,[x8,w1,uxtw #2]\n"
               "str w1,[x8,x2,lsl #2]\nmov x1,x0\nblr x3\nret") +
      Function("index_branch", "ldr x8,[x6,#8]\nldr w0,[x8,w1,uxtw #2]\n"
               "cbz w4,1f\nstr w0,[x8,w1,uxtw #2]\n1: mov x1,x0\nblr x3\nret") +
      Function("index_join", "ldr x8,[x6,#8]\nldr w0,[x8,w1,uxtw #2]\n"
               "cbz w4,1f\nmov w1,w5\n1: ldr x9,[x6,#16]\nstr w0,[x9,w1,uxtw #2]\nblr x3\nret") +
      Function("index_call", "ldr x8,[x6,#8]\nldr w0,[x8,w1,uxtw #2]\n"
               "blr x3\nldr x9,[x6,#16]\nstr w0,[x9,w1,uxtw #2]\nmov x1,x2\nret") +
      Function("index_loop", "ldr x8,[x6,#8]\nldr w0,[x8,w1,uxtw #2]\n"
               "1: ldr x9,[x6,#16]\nstr w0,[x9,w1,uxtw #2]\ncbnz w4,1b\nmov x1,x0\nblr x3\nret") +
      Function("array_reply", "blr x3\nldr x8,[x6,#8]\nldr w0,[x8,w1,uxtw #2]\n"
               "str w0,[x8,x2,lsl #2]\nret") +
      Function("array_signed", "blr x3\nldr x8,[x6,#8]\nldrsw x0,[x8,w1,sxtw #2]\nret") +
      Function("array_unscaled", "blr x3\nldr x8,[x6,#8]\nldr w0,[x8,x1]\nret") +
      Function("array_kill", "ldr x8,[x6,#8]\nblr x3\nldr w0,[x8,x1,lsl #2]\nret") +
      Function("field_base", "ldur x8,[x6,#-8]\nldr w0,[x8,#4]\nblr x3\n"
               "ldur x8,[x6,#-8]\nstr w0,[x8,#4]\nret") +
      Function("field_target", "ldr x8,[x8,#16]\nblr x8\nret") +
      Function("field_kill", "ldr x8,[x6,#8]\nblr x3\nldr w0,[x8,#4]\nret") +
      Function("field_join", "blr x3\ncbz w0,1f\nldr x8,[x6,#8]\nb 2f\n"
               "1: ldr x8,[x7,#8]\n2: ldr w0,[x8,#4]\nret") +
      Function("reload_base", "ldr x8,[sp,#8]\nldr w0,[x8,#4]\nblr x3\n"
               "ldr x8,[sp,#8]\nstr w0,[x8,#4]\nret") +
      Function("lost_base", "ldr x8,[sp,#8]\nblr x3\nldr w0,[x8,#4]\nret") +
      Function("reload_update", "ldr x8,[sp,#8]\nldr w0,[x8,#4]\nadd w0,w0,#1\nstr w0,[x8,#4]\n"
               "blr x3\nldr x8,[sp,#8]\nldr w0,[x8,#4]\nadd w0,w0,#2\nstr w0,[x8,#4]\nret") +
      Function("reload_overlap", "ldr x8,[sp,#8]\nldr w0,[x8]\nsturh w2,[x8,#-1]\nstr w0,[x8]\nblr x3\nret") +
      Function("reload_mixed", "ldr x8,[sp,#8]\nldr w0,[x8]\nstr x0,[x8]\nblr x3\nret") +
      Function("reload_members", "ldr x8,[x6,#8]\nldr w0,[x8,#4]\nldr w1,[x8]\nstr w1,[x8]\n"
               "str w0,[x8,#4]\nblr x3\nret") +
      Function("narrow_base", "blr x3\nldr w8,[sp,#8]\nldr w0,[x8,#4]\nret") +
      Function("permission_loop", "1: blr x3\nfmov s0,s1\nfmov d2,#-0.5\ndup v3.2d,x3\n"
               "dup v4.4s,v1.s[0]\nmovi v5.2s,#2\nfmov v1.d[1],x3\nfmov x6,v1.d[1]\n"
               "fcsel d6,d1,d2,al\nfcsel s7,s1,s1,ne\n"
               "add d8,d8,d3\nsub d9,d3,d7\nsshr d10,d9,#64\n"
               "urshl d11,d7,d12\nsli d13,d7,#8\nusra d14,d7,#1\n"
               "cmlt d15,d9,#0\nabs d16,d9\nmul v17.8b,v21.8b,v22.8b\n"
               "mla v18.8h,v18.8h,v12.h[4]\nmls v19.2s,v24.2s,v24.s[3]\n"
               "smlal2 v20.2d,v24.4s,v24.s[1]\nuaddw2 v25.2d,v20.2d,v24.4s\n"
               "umull v26.2d,v24.2s,v24.2s\ncbnz w0,1b\nret") +
      Function("compare_after", "blr x3\ncmp w1,w2\ncsel w0,w4,w5,lo\nret") +
      Function("compare_memory", "blr x3\ncmp x1,x2\nstp w1,w2,[x6]\nldp w7,w8,[x6]\ncsel x0,x4,x5,lo\nret") +
      Function("compare_vector", "blr x3\ncmp x1,x2\nldp q1,q2,[x6]\nstr q1,[x6],#16\ncsel x0,x4,x5,lo\nret") +
      Function("compare_vector_base", "blr x3\ncmp x1,x2\nstr q1,[x1],#16\ncsel x0,x4,x5,lo\nret") +
      Function("compare_alias", "blr x3\ncmp x1,x2\nldp w7,w2,[x6]\ncsel x0,x4,x5,lo\nret") +
      Function("compare_base", "blr x3\ncmp x1,x2\nstr w4,[x1],#4\ncsel x0,x4,x5,lo\nret") +
      Function("compare_loads", "blr x3\nldr w8,[sp,#4]\nldr w9,[x6,#12]\nsubs w8,w8,w9\n"
               "b.hs 1f\nmov w10,#-1\nstr w10,[x5,w9,uxtw #2]\n1: ret") +
      Function("compare_reused", "blr x3\nldr w8,[x6]\nldr w9,[x6]\ncmp w8,w9\n"
               "ldr w9,[x7]\ncsel w0,w1,w2,lo\nret") +
      Function("compare_replaced", "blr x3\nldr w8,[x6]\nldr w9,[x7]\ncmp w8,w9\n"
               "cmp w1,w2\ncsel w0,w3,w4,lo\nret") +
      Function("compare_saved", "blr x3\nldr w8,[x6]\nsubs w8,w8,w9\nb.hs 1f\nmov x0,x4\n1: ret") +
      Function("mask_select", "blr x3\ntst w2,#3\nmov w1,#7\ncsel x0,x4,x5,ne\nret") +
      Function("scaled_less", "blr x3\ncmp w2,w9,lsl #3\ncsel x0,x4,x5,lo\nret") +
      Function("signed_less", "blr x3\ncmp w2,w9,asr #3\ncsel x0,x4,x5,lt\nret") +
      Function("shift_carry", "blr x3\ncmn w2,w9,lsr #1\ncsel x0,x4,x5,hs\nret") +
      Function("rotate_clear", "blr x3\nbics wzr,w2,w9,ror #7\ncsel x0,x4,x5,eq\nret") +
      Function("shift_alias", "blr x3\ncmp x2,x9,lsl #2\nmov w9,#1\ncsel x0,x4,x5,lo\nret") +
      Function("shift_mask", "blr x3\ntst x2,x9,lsr #1\ncsel x0,x4,x5,ne\nret") +
      Function("reply_flags", "mov x8,x30\nblr x3\nbics w2,w2,w9,lsl #1\nblr x3\n"
               "tst x2,x9,lsr #1\nmov x30,x8\nret") +
      Function("mask_overwrite", "blr x3\ntst x2,x5\nmov w5,#1\ncsel x0,x4,x5,ne\nret") +
      Function("compare_before", "cmp w1,w2\nblr x3\ncsel w0,w4,w5,lo\nret") +
      Function("only_read", "ldr x0,[x1]\nret") +
      Function("only_store", "str x0,[x1]\nret") +
      Function("pure_move", "mov x0,x1\nret"));
  RunChecked({"aarch64-linux-gnu-ld", "-e", "observer", "locals.o", "-o", "locals"});
  const auto rows = PartialExport(cli, "locals", "locals-out");
  const auto check_effects = [&](const char* name, bool language, bool fault, bool read, bool write) {
    const auto& effects = rows.at(name).at("call_summary");
    Require(effects.at("abrupt_possible") == (language || fault) &&
            effects.at("language_throw_possible") == language &&
            effects.at("machine_fault_possible") == fault &&
            effects.at("read_before_abrupt") == read &&
            effects.at("write_before_abrupt") == write &&
            effects.at("local_read") == read && effects.at("local_write") == write, effects.dump());
  };
  check_effects("only_read", false, true, true, false);
  check_effects("only_store", false, true, false, true);
  check_effects("pure_move", false, false, false, false);
  check_effects("observer", true, true, true, true);
  const auto& loop = rows.at("permission_loop");
  const auto& proof = loop.at("semantic_verification").at("call_boundary");
  const auto vector_premise = "same_vector_access_check_each_visit_or_always_enabled";
  Require(std::ranges::count(proof.at("adapter_relation").at("requires"), vector_premise) == 1 &&
          std::ranges::count(proof.at("terminal_fault_relation").at("requires"), vector_premise) == 1 &&
          std::ranges::count(rows.at("observer").at("semantic_verification").at("call_boundary")
                                 .at("adapter_relation").at("requires"), vector_premise) == 0, proof.dump());
  Require(proof.contains("terminal_fault_relation") &&
          proof.at("local_exits").at("vector_access_sites") == 23, loop.dump());
  const auto adapter = Read(fs::path("locals-out") / loop.at("open_adapter").at("path").get<string>());
  Write("permission.cc", "#include \"abcd/native/vector.h\"\n#include <array>\nusing u64 = unsigned long long;\nusing u32 = unsigned;\n"
        "constexpr u64 base = " + loop.at("va").dump() + "ull;\n" + R"(
struct State {
  u64 x0=0, x3=17, x6=0, x30=0;
  std::array<u64,2> vectors[27]{};
};
struct Env {
  unsigned calls=0, checks=0;
  bool call(State& s, u64 pc, u64 target) {
    if (pc != base || target != 17 || ++calls > 2) throw 1;
    if (calls == 2 && (s.vectors[0][0] != 42 || s.vectors[0][1] ||
        s.vectors[2][0] != 0xbfe0000000000000ull || s.vectors[2][1] ||
        s.vectors[3][0] != 17 || s.vectors[3][1] != 17 ||
        s.vectors[4][0] != 0x2a0000002aull || s.vectors[4][1] != s.vectors[4][0] ||
        s.vectors[5][0] != 0x200000002ull || s.vectors[5][1] ||
        s.vectors[1][0] != 0x10000002aull || s.vectors[1][1] != 17 || s.x6 != 17 ||
        s.vectors[6][0] != s.vectors[1][0] || s.vectors[6][1] ||
        s.vectors[7][0] != 42 || s.vectors[7][1])) throw 2;
    if (calls == 2) {
      constexpr u64 expected[]{16, 0ull-25, ~0ull, 11, 0x1fe, 0x2aab, 192, ~0ull, 25};
      for (unsigned i=0; i<9; ++i)
        if (s.vectors[8+i][0]!=expected[i] || s.vectors[8+i][1]!=(i==4 ? 7u : 0u)) throw 6;
      if (s.vectors[17][0]!=0xfdfdfdfdfdfdfdfdull || s.vectors[17][1] ||
          s.vectors[18][0]!=0xfff8fff8fff8fff8ull || s.vectors[18][1]!=s.vectors[18][0] ||
          s.vectors[19][0]!=0x0000000fffffffdeull || s.vectors[19][1] ||
          s.vectors[20][0]!=0ull-5 || s.vectors[20][1]!=0ull-13 ||
          s.vectors[25][0]!=0ull-2 || s.vectors[25][1]!=0ull-6 ||
          s.vectors[26][0]!=25 || s.vectors[26][1]!=0xfffffffc00000004ull) throw 7;
    }
    s.vectors[17]=s.vectors[18]=s.vectors[21]={~0ull,~0ull};
    s.vectors[19]={0x100000001ull,7};
    s.vectors[20]={1,1};
    s.vectors[22]={0x0303030303030303ull,0};
    s.vectors[24]={0xfffffffe00000005ull,0x700000003ull};
    for (unsigned i=8; i<17; ++i) s.vectors[i]={0xab,7};
    s.vectors[8][0]=~0ull;
    s.vectors[12][0]=0x1fe;
    s.vectors[1] = {41u + calls, 1};
    s.vectors[1][0] |= 1ull << 32;
    s.vectors[6] = s.vectors[7] = {1, 3};
    s.vectors[0] = {7, 11};
    s.x0 = calls == 1;
    return true;
  }
  void check_vector_access(const State& s, u64 pc) {
    if (pc != base+4+4*(checks++%23) || (pc == base+4 && s.vectors[0][1] != 11)) throw 3;
    if (calls == 2) throw 4;
  }
  void return_to(State&, u64) { throw 5; }
};
void run(State& s, Env& env) {
)" + adapter + R"(
}
int main() {
  State s;
  Env env;
  try { run(s, env); }
  catch (int code) {
    if (code == 4 && env.checks == 24 && s.vectors[0][0] == 7 && s.vectors[0][1] == 11) return 0;
  }
  return 1;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "permission.cc", "-o", "permission.o"});
  RunChecked({compiler, "permission.o", "-o", "permission"});
  RunChecked({"./permission"});
  auto read_view = [&](const char* name) {
    return Read(fs::path("locals-out") / rows.at(name).at("reading").at("path").get<string>());
  };
  const auto after = read_view("compare_after"), before = read_view("compare_before");
  const auto run = read_view("vector_run");
  Require(run.find("byte_offset < 128ull; byte_offset += 32ull") != string::npos, run);
  for (const auto* name : {"vector_entry", "vector_change", "vector_gap"})
    Require(read_view(name).find("byte_offset") == string::npos, name);
  const auto executable = Read(fs::path("locals-out") /
      rows.at("vector_run").at("open_adapter").at("path").get<string>());
  Require(executable.find("byte_offset") == string::npos &&
          rows.at("vector_run").at("semantic_verification").at("call_boundary")
              .at("normal_paths").at("memory_steps") == 8, executable);
  Write("vector_run.cc", R"(
using u64 = unsigned long long;
using u32 = unsigned;
unsigned done, stop, returns;
struct State {
  u64 x0=0, x3=7, x4=1, x30=9, vectors[2]{31,42};
  template<unsigned bits> void store_pair_le(u64 address, u64 a, u64 b, bool stack, bool tagged) {
    static_assert(bits == 128);
    if (stack || !tagged || address != 144 + done*16 || a != 31 || b != 42) throw 2;
    for (unsigned i=0;i<2;++i) {
      if (done == stop) throw 1;
      ++done;
    }
  }
};
State normal_return_of(u64 target, State s, unsigned pc) {
  if (target != 7 || pc) throw 3;
  s.x4 = 128;
  return s;
}
void return_to(u64 target, State) {
  if (target != 9 || done != 8) throw 4;
  ++returns;
}
void execute(State s) {
  unsigned site;
)" + run + R"(
}
int main() {
  for (stop=0;stop<=8;++stop) {
    done=returns=0;
    try { execute({}); if (stop != 8 || returns != 1) return 1; }
    catch (int error) { if (error != 1 || stop == 8 || done != stop || returns) return 2; }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "vector_run.cc", "-o", "vector_run.o"});
  RunChecked({compiler, "vector_run.o", "-o", "vector_run"});
  RunChecked({"./vector_run"});
  const auto memory = read_view("compare_memory");
  const auto preserved = read_view("compare_vector");
  Require(preserved.find("s.x1 < s.x2") != string::npos, preserved);
  const auto updated = read_view("compare_vector_base");
  Require(updated.find("!s.c") != string::npos && updated.find("s.x1 < s.x2") == string::npos, updated);
  const auto compared = read_view("compare_loads");
  Require(compared.find("sub_flags(s, sp_plus_4_read2, value3)") != string::npos &&
          compared.find("sp_plus_4_read2 < value3") != string::npos &&
          compared.find("4294967295u, false, true") != string::npos, compared);
  const auto reused = read_view("compare_reused");
  Require(reused.find("value2 < value3") != string::npos, reused);
  Write("compare_reads.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step;
static bool fail;
struct State {
  u64 x0=0,x1=23,x2=41,x3=7,x6=0,x7=80,x8=0,x9=0,x30=11;
  template<unsigned bits> u64 load_le(u64 at, bool stack, bool tagged) {
    if (bits != 32 || stack || !tagged) throw 1;
    if (step == 1 && at == 64) { ++step; return 12; }
    if (step == 2 && at == 64 && x8 == 12) { ++step; return 15; }
    if (step == 4 && at == 80 && x9 == 15) {
      if (fail) throw 7;
      ++step;
      return 1;
    }
    throw 2;
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (target != 7 || site || step++) throw 3;
  s.x6 = 64;
  return s;
}
void sub_flags(State&, u32 a, u32 b) {
  if (step++ != 3 || a != 12 || b != 15) throw 4;
}
void return_to(u64 target, State s) {
  if (target != 11 || step++ != 5 || s.x0 != 23 || s.x9 != 1) throw 5;
}
void run(State s) {
  unsigned site;
)" + reused + R"(
}
int main() {
  run({});
  if (step != 6) return 1;
  step = 0;
  fail = true;
  try { run({}); }
  catch (int error) { return error != 7 || step != 4; }
  return 2;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "compare_reads.cc", "-o", "compare_reads.o"});
  RunChecked({compiler, "compare_reads.o", "-o", "compare_reads"});
  RunChecked({"./compare_reads"});
  const auto new_flags = read_view("compare_replaced");
  Require(new_flags.find("value2 < value3") == string::npos &&
          new_flags.find("u32(s.x1) < u32(s.x2)") != string::npos, new_flags);
  const auto saved = read_view("compare_saved");
  Require(saved.find("const u32 value2 = ") != string::npos &&
          saved.find("sub_flags(s, value2, u32(s.x9))") != string::npos &&
          saved.find("s.c") == string::npos, saved);
  const auto mask = read_view("mask_select");
  const auto scaled = read_view("scaled_less"), sign = read_view("signed_less");
  const auto carry = read_view("shift_carry"), clear = read_view("rotate_clear");
  const auto shifted_mask = read_view("shift_mask");
  Require(scaled.find("u32(s.x2) < (u32(s.x9) << 3)") != string::npos, scaled);
  Require(sign.find("int(u32(s.x2)) < int(u32(int(u32(s.x9)) >> 3))") != string::npos, sign);
  Require(carry.find("u32(s.x2) > (~0u - (u32(s.x9) >> 1))") != string::npos, carry);
  Require(clear.find("& ~std::rotr(u32(s.x9), 7)) == 0") != string::npos, clear);
  Require(shifted_mask.find("(s.x2 & (s.x9 >> 1)) != 0") != string::npos, shifted_mask);
  Require(read_view("shift_alias").find("!s.c") != string::npos, read_view("shift_alias"));
  const auto& flags = rows.at("reply_flags");
  const auto& flags_boundary = flags.at("semantic_verification").at("call_boundary");
  Require(flags_boundary.contains("terminal_fault_relation") && flags_boundary.at("sites") == 2 &&
          flags_boundary.at("normal_paths").at("matched_steps") == 7, flags_boundary.dump());
  const auto flags_body = Read(fs::path("locals-out") / flags.at("open_adapter").at("path").get<string>());
  const auto& extract = rows.at("reply_extract");
  const auto& extract_proof = extract.at("semantic_verification");
  const auto& path = extract_proof.at("call_boundary");
  Require(path.contains("terminal_fault_relation") && path.at("sites") == 2 &&
          path.at("normal_paths").at("matched_steps") == 9 &&
          extract_proof.at("strict") == false, extract.dump());
  const auto extract_body = Read(fs::path("locals-out") / extract.at("open_adapter").at("path").get<string>());
  auto flag_adapter = [&](const char* name) {
    const auto& row = rows.at(name);
    const auto& proof = row.at("semantic_verification");
    const auto& boundary = proof.at("call_boundary");
    Require(boundary.contains("terminal_fault_relation") && boundary.at("sites") == 2 &&
            boundary.at("normal_paths").at("matched_steps") == 9 &&
            proof.at("strict") == false, row.dump());
    return Read(fs::path("locals-out") / row.at("open_adapter").at("path").get<string>());
  };
  Require(mask.find("(u32(s.x2) & 3u) != 0") != string::npos &&
          read_view("mask_overwrite").find("!s.z") != string::npos, mask);
  // Execute the actual reading projections against a replacement callback.
  // The load can fault. A carried subtraction must use its old input once.
  Write("conditions.cc", R"(
#include <bit>
#include <cstdio>
#include <initializer_list>
using u32 = unsigned;
using u64 = unsigned long long;
struct State {
  u64 x0=17,x1=0,x2=0,x3=7,x4=41,x5=51,x6=0,x8=0,x9=0,x30=9;
  bool c=false,z=false,n=false,v=false;
  template<unsigned> u32 load_le(u64, bool, bool);
};
static u32 input, other, loads, returns;
static bool fault;
static State result;
template<unsigned bits> u32 State::load_le(u64 address, bool, bool) {
  static_assert(bits == 32);
  if (++loads != 1 || address != 123) throw 1;
  if (fault) throw 2;
  return input;
}
State normal_return_of(u64 target, State s, unsigned at) {
  if (target != 7 || at) throw 3;
  s.x6 = 123;
  s.x9 = 0x100000000ull | other;
  s.x2 = 0xffffffff00000000ull | input;
  return s;
}
template<class T> T add_carry_flags(State& s, T a, T b, bool carry) {
  const T sum = a + b, value = sum + T(carry);
  constexpr unsigned sign = 8 * sizeof(T) - 1;
  s.c = sum < a || value < sum;
  s.v = (~(a ^ b) & (a ^ value)) >> sign;
  s.n = value >> sign;
  s.z = value == 0;
  return value;
}
template<class T> void sub_flags(State& s, T a, T b) { add_carry_flags(s, a, T(~b), true); }
template<class T> void add_flags(State& s, T a, T b) { add_carry_flags(s, a, b, false); }
void set_nzcv(State& s, u32 bits) {
  s.n = bits & 8; s.z = bits & 4; s.c = bits & 2; s.v = bits & 1;
}
template<class T> void logical_flags(State& s, T value) {
  s.n = value >> (sizeof(T)*8-1); s.z = !value; s.c = s.v = false;
}
void observe_flags(const State& s) {
  const u64 nzcv = u64(s.n)<<31 | u64(s.z)<<30 | u64(s.c)<<29 | u64(s.v)<<28;
  const u64 pair[]{s.x2, nzcv};
  if (std::fwrite(pair, sizeof(pair), 1, stdout) != 1) throw 12;
}
struct Env {
  unsigned calls=0;
  bool extracting=false;
  bool variable_carry=false;
  bool call(State& s, u64 pc, u64 target) {
    if (target != 7 || s.x30 != pc+4 || ++calls > 2) throw 8;
    if (calls == 2) {
      if (!variable_carry && extracting) {
        if (s.x2 != u32(((u64(other)<<32) | input) >> 31) || !s.c || !s.v || s.z || s.n) throw 13;
      } else if (!variable_carry) {
        const u32 expected = input & ~(other*2u);
        if (s.x2 != expected || s.n != (expected >> 31) || s.z != !expected || s.c || s.v) throw 9;
      }
      observe_flags(s);
    }
    set_nzcv(s, variable_carry ? (((calls == 1 ? input : other) & 1) << 1) : 3);
    s.x2 = 0xffffffff00000000ull | input;
    s.x9 = calls == 1 ? other : u64(other)<<32;
    return true;
  }
  void return_to(State& s, u64 target) {
    if (target != 9 || target != s.x30 || ++returns != 1) throw 10;
    observe_flags(s);
  }
};
void flags_after_reply(State& s, Env& env) {
)" + flags_body + R"(
}
void extract_after_reply(State& s, Env& env) {
)" + extract_body + R"(
}
void carry_after_reply(State& s, Env& env) {
)" + flag_adapter("reply_carry") + R"(
}
void compare_after_reply(State& s, Env& env) {
)" + flag_adapter("reply_conditional_compare") + R"(
}
void return_to(u64 target, State s) {
  if (target != 9 || ++returns != 1) throw 4;
  result = s;
}
void compare(State s) {
  unsigned site;
)" + saved + R"(
}
void test_mask(State s) {
  unsigned site;
)" + mask + R"(
}
void scaled_less(State s) { unsigned site;
)" + scaled + R"(
}
void signed_less(State s) { unsigned site;
)" + sign + R"(
}
void shift_carry(State s) { unsigned site;
)" + carry + R"(
}
void rotate_clear(State s) { unsigned site;
)" + clear + R"(
}
void shift_mask(State s) { unsigned site;
)" + shifted_mask + R"(
}
int main() {
  constexpr u32 words[] = {0,1,2,3,4,0x7fffffff,0x80000000,0xffffffff};
  for (u32 a : words) for (u32 b : words) {
    input = a; other = b; returns = loads = 0;
    Env env;
    State state;
    flags_after_reply(state, env);
    const u64 bits = 0xffffffff00000000ull | a;
    if (env.calls != 2 || returns != 1 || state.x2 != bits || state.n || state.c || state.v ||
        state.z != !(bits & (u64(b)<<31))) return 11;
    returns = 0;
    State extracted;
    Env extracting{0,true};
    extract_after_reply(extracted, extracting);
    if (extracting.calls != 2 || returns != 1 || !extracted.c || !extracted.v ||
        extracted.n || extracted.z || extracted.x2 != std::rotr((bits << 1) | (u64(b) >> 31), 9)) return 14;
    for (auto run : {carry_after_reply, compare_after_reply}) {
      returns = 0;
      State current;
      Env dynamic{0,false,true};
      run(current, dynamic);
      if (dynamic.calls != 2 || returns != 1) return 15;
    }
    returns = 0;
    compare({});
    if (!returns || !loads || result.x0 != (a < b ? 41 : 17) ||
        result.x8 != a - b || result.c != (a >= b) || result.z != (a == b)) return 5;
    returns = loads = 0;
    test_mask({});
    if (!returns || loads || result.x0 != (a % 4 ? 41 : 51) ||
        result.x1 != 7 || result.z != (a % 4 == 0)) return 6;
    returns = 0;
    scaled_less({});
    if (!returns || result.x0 != (a < b*8u ? 41 : 51) || result.c != (a >= b*8u)) return 16;
    returns = 0;
    signed_less({});
    const bool less = int(a) < (int(b) >> 3);
    if (!returns || result.x0 != (less ? 41 : 51) || (result.n != result.v) != less) return 17;
    returns = 0;
    shift_carry({});
    const bool overflow = u64(a) + b/2 > 0xffffffffull;
    if (!returns || result.x0 != (overflow ? 41 : 51) || result.c != overflow) return 18;
    returns = 0;
    rotate_clear({});
    const bool empty = !(a & ~((b >> 7) | (b << 25)));
    if (!returns || result.x0 != (empty ? 41 : 51) || result.z != empty) return 19;
    returns = 0;
    shift_mask({});
    const bool hit = bits & ((0x100000000ull | b) / 2);
    if (!returns || result.x0 != (hit ? 41 : 51) || result.z == hit) return 20;
  }
  fault = true; returns = loads = 0;
  try { compare({}); } catch (int e) { return e != 2 || returns || loads != 1; }
  return 7;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "conditions.cc", "-o", "conditions.o"});
  RunChecked({compiler, "conditions.o", "-o", "conditions"});
  const auto host_flags = RunChecked({"./conditions"});
  Require(host_flags.size() == 64 * 128, "missing callback result or NZCV observations");
  if (cli_fixture::Available("qemu-aarch64")) {
    // Link the same object used for recovery. Observe NZCV before the
    // second callback overwrites its inputs and at the original return.
    Assemble("flags_driver", R"(
.text
.global flags_entry
flags_entry:
  sub sp,sp,#8192
  mov x11,sp
  adr x12,words
  adr x14,words_end
1:
  ldr w4,[x12],#4
  adr x13,words
2:
  ldr w5,[x13],#4
  adr x3,callback
  mov x7,#0
  bl reply_flags
  mrs x10,nzcv
  stp x2,x10,[x11],#16
  mov x7,#0
  bl reply_extract
  mrs x10,nzcv
  stp x2,x10,[x11],#16
  adr x3,carry_callback
  mov x7,#0
  bl reply_carry
  mrs x10,nzcv
  stp x2,x10,[x11],#16
  mov x7,#0
  bl reply_conditional_compare
  mrs x10,nzcv
  stp x2,x10,[x11],#16
  cmp x13,x14
  b.ne 2b
  cmp x12,x14
  b.ne 1b
  mov x0,#1
  mov x1,sp
  mov x2,#8192
  mov x8,#64
  svc #0
  mov x0,#0
  mov x8,#93
  svc #0
callback:
  cbnz x7,3f
  mov x7,#1
  mov x9,x5
  b 4f
3:
  mrs x10,nzcv
  stp x2,x10,[x11],#16
  lsl x9,x5,#32
4:
  orr x2,x4,#0xffffffff00000000
  mov x10,#0x30000000
  msr nzcv,x10
  ret
carry_callback:
  cbnz x7,5f
  mov x7,#1
  mov x9,x5
  and x10,x4,#1
  b 6f
5:
  mrs x10,nzcv
  stp x2,x10,[x11],#16
  lsl x9,x5,#32
  and x10,x5,#1
6:
  orr x2,x4,#0xffffffff00000000
  lsl x10,x10,#29
  msr nzcv,x10
  ret
.section .rodata
words: .word 0,1,2,3,4,0x7fffffff,0x80000000,0xffffffff
words_end:
)");
    RunChecked({"aarch64-linux-gnu-ld", "-e", "flags_entry", "flags_driver.o", "locals.o", "-o", "flags"});
    Require(RunChecked({"qemu-aarch64", "./flags"}) == host_flags, "callback register or NZCV mismatch");
  }
  Require(memory.find("s.x1 < s.x2") != string::npos &&
          memory.find("sub_flags(") < memory.find("store_pair_le") &&
          memory.find("store_pair_le") < memory.find("load_pair_le") &&
          memory.find("load_pair_le") < memory.find("s.x1 < s.x2"), memory);
  for (const auto* name : {"compare_alias", "compare_base"}) {
    const auto invalid = read_view(name);
    Require(invalid.find("!s.c") != string::npos &&
            invalid.find("s.x1 < s.x2") == string::npos, invalid);
  }
  const auto moves = read_view("word_moves");
  const auto length = read_view("reply_length"), address = read_view("reply_address");
  const auto split = read_view("length_split"), loaded = read_view("length_reload");
  Require(length.find("const u32 word_w19_after_call1 = u32(s.x19);") != string::npos &&
          length.find("u64(word_w19_after_call1) << 4") != string::npos &&
          length.find("s.store_le<32>(s.x6, word_w19_after_call1") != string::npos, length);
  for (const auto& view : {address, split, read_view("reply_wide")})
    Require(view.find("word_w19_after_call") == string::npos, view);
  Require(loaded.find("u64(value2) << 4") != string::npos, loaded);
  const auto product = read_view("length_product"), wide = read_view("wide_product");
  Require(product.find("u64(value1) << 4") != string::npos, product);
  Require(wide.find("u32(") == string::npos, wide);
  Write("product.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
struct State { u64 x1, x3=11, x4=0, x30=9; };
static u64 expected;
static int phase;
State normal_return_of(u64 target, State s, unsigned site) {
  if (phase++ || target != 11 || site != 8 || s.x4 != expected ||
      s.x1 != (expected << 4)) throw 1;
  s.x4 = 13;
  return s;
}
void return_to(u64 target, State s) {
  if (phase++ != 1 || target != 9 || s.x4 != 13) throw 2;
}
void run(State s, bool narrow) {
  unsigned site;
  if (narrow) {
)" + product + R"(
  } else {
)" + wide + R"(
  }
}
int main() {
  constexpr u64 input = 0x10000000ffffffffull;
  for (int narrow = 0; narrow < 2; ++narrow) {
    expected = narrow ? 0xfffffffdull : input * 3;
    phase = 0;
    run({input}, narrow);
    if (phase != 2) return 1;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "product.cc", "-o", "product.o"});
  RunChecked({compiler, "product.o", "-o", "product"});
  RunChecked({"./product"});
  Write("length.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
constexpr u64 first = 0xf000000180000001ull, second = 0x100000003ull;
constexpr u64 scaled = u64(u32(first)) << 4;
static unsigned mode, calls, loads, stores;
static bool done;
struct State {
  u64 x0=0,x1=0,x3=11,x4=0,x6=128,x19=42,x30=9;
  template<unsigned bits> void store_le(u64 at, u64 value, bool stack, bool) {
    if (stores++ || stack || at != 128 || bits != 32 || x1 != scaled ||
        value != u32(mode == 2 ? second : first)) throw 1;
  }
  template<unsigned bits> u64 load_le(u64 at, bool stack, bool) {
    if (stack) throw 2;
    if (++loads == 1) {
      if (at != (mode == 1 ? first : 128) || bits != 32) throw 3;
      return u32(first);
    }
    if (at != 136 || bits != 64 || x4 != u32(first) || x1) throw 4;
    if (mode == 4) throw 5;
    return 17;
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (target != 11 || site != calls*8 || (calls && s.x1 != scaled)) throw 6;
  s.x19 = ++calls == 1 ? first : second;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 9 || done || s.x1 != scaled || s.x19 != (mode == 2 ? second : first) ||
      calls != (mode == 2 ? 2 : 1) || stores != (mode < 3) ||
      loads != (mode >= 3 ? 2 : mode == 1) || (mode == 3 && s.x0 != 17)) throw 7;
  done = true;
}
void run(State s) {
  unsigned site;
  if (!mode) {
)" + length + R"(
  } else if (mode == 1) {
)" + address + R"(
  } else if (mode == 2) {
)" + split + R"(
  } else {
)" + loaded + R"(
  }
}
int main() {
  for (mode = 0; mode < 5; ++mode) {
    done = false; calls = stores = loads = 0;
    try { run({}); } catch (int error) {
      if (mode != 4 || error != 5 || done || loads != 2 || calls != 1) return 1;
      continue;
    }
    if (!done || mode == 4) return 2;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "length.cc", "-o", "length.o"});
  RunChecked({compiler, "length.o", "-o", "length"});
  RunChecked({"./length"});
  const auto comparison = read_view("reply_compare");
  const auto merge_update = read_view("guarded_merge");
  Require(merge_update.find("u32(joined_x20_") != string::npos &&
          merge_update.find("x20_after_call") == string::npos, merge_update);
  const auto bypass_update = read_view("guarded_unknown");
  Require(bypass_update.find("joined_x20_") == string::npos &&
          bypass_update.find("x20_after_call") == string::npos, bypass_update);
  const auto guarded = read_view("guarded_update");
  Require(guarded.find("u32(x20_after_call1) + 7u") != string::npos &&
          guarded.find("x21_after_call1 - s.x4") != string::npos, guarded);
  const auto update = read_view("reply_update");
  const auto carried = read_view("update_argument");
  const auto feedback = read_view("feedback");
  Require(feedback.find(" = s.x3;") != string::npos, feedback);
  const auto skipped = read_view("feedback_skip");
  Require(skipped.find("u32(s.x3) >> 8") != string::npos, skipped);
  Write("feedback.cc", R"(
using u64 = unsigned long long;
using u32 = unsigned;
struct State { u64 x0{}, x1{}, x3{0x100000005ull}, x5{71}, x6{}, x7{}, x30{13}; };
unsigned calls, exits;
bool bypass;
State normal_return_of(u64 target, State s, unsigned at) {
  const u64 expected = calls ? (bypass ? 0x300000101ull : 0x185ull) : 0x100000005ull;
  if (target != 71 || at != 4 || calls >= 2 || s.x3 != expected || s.x0 != u32(expected)) throw 1;
  if (calls && (s.x6 != 1 || s.x7 != (bypass ? 1 : 5))) throw 2;
  s.x0 = ++calls == 1 ? 0x200000185ull : 0x40000008bull;
  s.x1 = !bypass;
  s.x3 = calls == 1 ? 0x300000101ull : 0x500000012ull;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 13 || calls != 2 || s.x6 || s.x7 != (bypass ? 18 : 11) ||
      s.x3 != (bypass ? 0x500000012ull : 139) || s.x0 != (bypass ? 0x40000008bull : 0)) throw 3;
  ++exits;
}
void run(State s) {
  unsigned site;
  if (bypass) {
)" + skipped + R"(
  } else {
)" + feedback + R"(
  }
}
int main() { run({}); calls = 0; bypass = true; run({}); return exits != 2; }
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "feedback.cc", "-o", "feedback.o"});
  RunChecked({compiler, "feedback.o", "-o", "feedback"});
  RunChecked({"./feedback"});
  const auto cursor_loop = read_view("exit_cursor");
  Require(cursor_loop.find("x24_after_call2 = s.x24;") != string::npos &&
          cursor_loop.find("sub_flags(s, x24_after_call2, s.x6)") != string::npos, cursor_loop);
  const auto cursor_overwrite = read_view("exit_overwrite");
  Require(cursor_overwrite.find("x24_after_call2") == string::npos, cursor_overwrite);
  const auto scaled_loop = read_view("scaled_loop");
  Require(scaled_loop.find("joined_x24_") != string::npos, scaled_loop);
  const auto word_chain = read_view("word_chain");
  Require(word_chain.find("x20_after_call2 = s.x20;") != string::npos &&
          word_chain.find("u32(x20_after_call2)") != string::npos, word_chain);
  const auto word_replace = read_view("word_replace");
  Require(word_replace.find("x20_after_call2") == string::npos, word_replace);
  Write("exit_cursor.cc", R"(
using u64 = unsigned long long;
using u32 = unsigned;
unsigned calls, exits, mode;
struct State {
  u64 x0{}, x2{0x100000004ull}, x3{7}, x5{13}, x6{0x100000005ull}, x7{}, x20{}, x24{}, x30{17};
  bool z{};
};
void sub_flags(State& s, u64 left, u64 right) { s.z = left == right; }
State normal_return_of(u64 target, State s, unsigned site) {
  if (mode >= 3) {
    if (target != 13 || calls >= 4 || site != (calls % 2 ? (mode == 3 ? 12 : 16) : 4)) throw 5;
    if (calls % 2 == 0) {
      if (s.x20 != (calls ? 0x300000008ull : 4)) throw 6;
      s.x20 = 0x200000009ull + calls;
      s.x7 = 0x100000005ull;
    } else {
      if (s.x0 != (mode == 3 ? 15 + calls : 12)) throw 7;
      s.x20 = calls == 1 ? 0x300000008ull : 0x300000007ull;
    }
    ++calls;
    return s;
  }
  if (target != 13 || calls >= 2 || site != (mode == 2 ? 8 : 4)) throw 1;
  if (mode == 2) {
    if (s.x0 != (calls ? 0x20000000aull : 23)) throw 2;
    s.x24 = 0x200000003ull;
    s.x0 = !calls;
  } else {
    if (s.x24 != s.x2 + 1) throw 3;
    s.x24 = calls ? s.x6 : 5;
    s.x7 = s.x24;
    if (mode == 1) s.x24 = 0;
  }
  ++calls;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 17 || calls != (mode >= 3 ? 4 : 2) || (mode < 2 && (!s.z || s.x24 != s.x6))) throw 4;
  if (mode >= 3 && (s.x0 || s.x20 != 0x300000007ull)) throw 8;
  ++exits;
}
void run(State s) {
  unsigned site;
  if (!mode) {
)" + cursor_loop + R"(
  } else if (mode == 1) {
)" + cursor_overwrite + R"(
  } else if (mode == 2) {
)" + scaled_loop + R"(
  } else if (mode == 3) {
)" + word_chain + R"(
  } else {
)" + word_replace + R"(
  }
}
int main() {
  for (; mode < 5; ++mode) { calls = 0; run({}); }
  return exits != 5;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "exit_cursor.cc", "-o", "exit_cursor.o"});
  RunChecked({compiler, "exit_cursor.o", "-o", "exit_cursor"});
  RunChecked({"./exit_cursor"});
  const auto vector_replaced = read_view("vector_replace");
  const auto vector_refresh = "packed_v8 = s.vectors[8][0];";
  Require(vector_replaced.find(vector_refresh) != string::npos &&
          vector_replaced.find(vector_refresh) > vector_replaced.rfind("normal_return_of("), vector_replaced);
  const auto choice = read_view("vector_choice");
  Require(choice.find(vector_refresh) < choice.rfind("normal_return_of(") &&
          choice.rfind(vector_refresh) > choice.rfind("normal_return_of("), choice);
  const auto vector_cycle = read_view("vector_cycle");
  Require(vector_cycle.find("packed_v8 = s.load_le<64>") != string::npos &&
          vector_cycle.find("packed_v8 = s.vectors[8][0];") != string::npos, vector_cycle);
  for (auto name : {"vector_skip", "vector_overwrite"}) {
    const auto raw = read_view(name);
    Require(raw.find("packed_v8") == string::npos, raw);
  }
  Write("vector_cycle.cc", R"(
#include <array>
using u64 = unsigned long long;
using u32 = unsigned;
unsigned loads, stores, calls, exits, mode;
struct State {
  u64 x0{}, x2{8}, x4{16}, x5{7}, x30{13};
  std::array<u64,2> vectors[32]{};
  template<unsigned Bits> u64 load_le(u64 address, bool stack, bool tag) {
    if (Bits != 64 || address != 8 || stack || !tag || loads++) throw 1;
    if (mode == 1) throw 11;
    return 0x123456789ull;
  }
  template<unsigned Bits> void store_le(u64 address, u64 data, bool stack, bool tag) {
    if (Bits != 64 || address != 16 || stack || !tag || calls != stores ||
        data != (stores ? 0xabcdef123ull : 0x123456789ull)) throw 2;
    ++stores;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (target != 7 || at != 8 || calls >= 2 || stores != calls + 1 ||
      s.vectors[8][1] != (calls ? 19 : 0)) throw 3;
  if (mode == 2) throw 12;
  s.vectors[8] = {0xabcdef123ull, 19};
  s.x0 = ++calls == 1;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 13 || calls != 2 || s.vectors[8][1] != 19) throw 4;
  ++exits;
}
void run(State s) {
  unsigned site;
)" + vector_cycle + R"(
}
int main() {
  for (; mode < 3; ++mode) {
    loads = stores = calls = exits = 0;
    State s;
    s.vectors[8][1] = 37;
    try { run(s); if (mode) return 1; }
    catch (int e) { if (!mode || e != 10 + mode) return 2; }
    if (loads != 1 || exits != !mode || stores != (mode ? mode - 1 : 2)) return 3;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "vector_cycle.cc", "-o", "vector_cycle.o"});
  RunChecked({compiler, "vector_cycle.o", "-o", "vector_cycle"});
  RunChecked({"./vector_cycle"});
  const auto countdown = read_view("flag_cycle");
  Require(countdown.find("x24_after_call2 = s.x24;") != string::npos &&
          countdown.find("sub_flags(s, u32(x24_after_call2), 1u)") != string::npos &&
          countdown.find("u32(x24_after_call2) - 1u") != string::npos, countdown);
  const auto cycle = read_view("scalar_cycle");
  Require(cycle.find("joined_x20_") != string::npos &&
          cycle.find("joined_x21_") != string::npos &&
          cycle.find("joined_x22_") != string::npos, cycle);
  Write("scalar_cycle.cc", R"(
using u64 = unsigned long long;
using u32 = unsigned;
unsigned calls, writes, exits;
struct State {
  u64 x0{}, x1{0x100000003ull}, x2{0x200000005ull}, x5{9}, x6{7}, x7{24},
      x20{}, x21{}, x22{}, x30{17};
  bool z{};
  template<unsigned Bits> void store_le(u64 address, u64 data, bool stack, bool tag) {
    if (Bits != 64 || address != 24 || stack || !tag || calls != writes ||
        data != (writes ? 0x500000007ull : 99)) throw 1;
    ++writes;
  }
};
void sub_flags(State& s, u64 a, u64 b) { s.z = a == b; }
State normal_return_of(u64 target, State s, unsigned at) {
  if (target != 9 || at != 28 || calls >= 2 || writes != calls + 1 ||
      s.x0 != (calls ? 0x40000000full : 12) || s.x20 != (calls ? 0x300000003ull : 3)) throw 2;
  s.x20 = 0x300000003ull;
  s.x21 = 0x400000008ull;
  s.x22 = 0x500000007ull;
  s.x0 = ++calls == 1 ? 3 : s.x20;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 17 || !s.z || calls != 2 || writes != 2 || s.x0 != s.x20) throw 3;
  ++exits;
}
void run(State s) {
  unsigned site;
)" + cycle + R"(
}
int main() { run({}); return exits != 1; }
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "scalar_cycle.cc", "-o", "scalar_cycle.o"});
  RunChecked({compiler, "scalar_cycle.o", "-o", "scalar_cycle"});
  RunChecked({"./scalar_cycle"});
  const auto word_seed = read_view("word_seed");
  Require(word_seed.find("u64 joined_x20_") != string::npos, word_seed);
  const auto seed_target = read_view("word_seed_target");
  Require(seed_target.find("joined_x20_") == string::npos, seed_target);
  Write("word_seed.cc", R"(
using u64 = unsigned long long;
using u32 = unsigned;
struct State { u64 x0{}, x1{0x100000003ull}, x2{5}, x3{9}, x4{}, x20{}, x30{17}; };
unsigned calls, exits;
State normal_return_of(u64 target, State s, unsigned at) {
  const u64 expected = calls ? 0x200000007ull : 3;
  if (target != 9 || at != 8 || calls >= 2 || s.x20 != expected ||
      s.x0 != u32(expected + 5)) throw 1;
  s.x20 = ++calls == 1 ? 0x200000007ull : 0x40000000bull;
  s.x0 = 11;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 17 || s.x0 != 0x40000000bull || s.x20 != s.x0 || s.x4 != 0) throw 2;
  ++exits;
}
void run(State s) {
  unsigned site;
)" + word_seed + R"(
}
int main() { run({}); return calls != 2 || exits != 1; }
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "word_seed.cc", "-o", "word_seed.o"});
  RunChecked({compiler, "word_seed.o", "-o", "word_seed"});
  RunChecked({"./word_seed"});
  const auto pointer = read_view("guarded_pointer");
  Require(pointer.find("u64 loaded_address2;") != string::npos &&
          pointer.find("loaded_address2 = s.load_le<64>") != string::npos &&
          pointer.find("{loaded_address2}.field_0.store_le(") != string::npos &&
          pointer.find("{loaded_address2}.field_4.load_le(") != string::npos, pointer);
  const auto through = read_view("through_guard");
  Require(through.find("base_x19_after_call4 = s.x19;") != string::npos &&
          through.find("store_le<64>(base_x19_after_call4,") != string::npos, through);
  const auto guard_conflict = read_view("changed_guard");
  const auto second_guard_call = guard_conflict.find("site=+16)");
  Require(second_guard_call != string::npos &&
          guard_conflict.find("if x19 preserved", second_guard_call) == string::npos &&
          guard_conflict.find("store_le<64>(s.x19,", second_guard_call) != string::npos, guard_conflict);
  const auto cleanup_result = read_view("cleanup_result");
  Require(cleanup_result.find("s.x0 = u32(x19_after_call6);") != string::npos, cleanup_result);
  Write("cleanup_result.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned calls, exits, mode;
struct State { u64 x0{}, x1{32}, x2{47}, x3{7}, x4{8}, x19{}, x30{9};
  template<unsigned N> void store_le(u64 at, u64 data, bool stack, bool tagged) {
    if (N != 64 || at != 128 || data != 47 || stack || !tagged || mode != 1) throw 1;
    ++x2;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (++calls == 1) {
    if (target != 7 || at != (mode < 2 ? 4u : 0u)) throw 2;
    s.x0 = mode & 1; s.x19 = 96;
  } else {
    if (calls != 2 || target != 8 || at != (mode < 2 ? 12u : 20u) ||
        s.x19 != (mode < 2 ? 96u : mode & 1)) throw 3;
    if (mode == 4) throw 4;
    s.x19 = mode < 2 ? 128ull : 0x10000000bull;
  }
  return s;
}
void return_to(u64 target, State s) {
  if (target != 9 || ++exits != 1 || (mode < 2 ? s.x2 != 47 + mode : s.x0 != 11)) throw 5;
}
void run(State s) {
  unsigned site;
  if (mode < 2) {
)" + through + R"(
  } else {
)" + cleanup_result + R"(
  }
}
int main() {
  for (; mode < 5; ++mode) {
    calls = exits = 0;
    try { run({}); } catch (int e) { return mode != 4 || e != 4 || calls != 2 || exits; }
    if (mode == 4 || exits != 1 || calls != (mode ? 2u : 1u)) return 6;
  }
  return 7;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "cleanup_result.cc", "-o", "cleanup_result.o"});
  RunChecked({compiler, "cleanup_result.o", "-o", "cleanup_result"});
  RunChecked({"./cleanup_result"});
  const auto chain = read_view("saved_chain");
  Require(chain.find("s.x19; // if x19 preserved across all calls from +8: low 32 bits of x1 at +0") != string::npos &&
          chain.find("s.x20; // if x20 preserved across all calls from +8: at(+4, read_u64(s.x2))") != string::npos, chain);
  const auto indexed = read_view("indexed_chain");
  Require(indexed.find("preserved across all calls from +8: at(+0, read_s16(s.x2 + (s.x1 << 1)))") !=
          string::npos, indexed);
  const auto stack = read_view("stack_chain");
  const auto post = read_view("post_chain");
  Require(post.find("if x19 preserved across all calls from +4: at(+0, read_u64(s.x2))") !=
          string::npos, post);
  Require(stack.find("preserved across all calls from +4: low 32 bits of at(+0, read_s8(s.sp + 7ull))") !=
          string::npos, stack);
  const auto repeated_chain = read_view("repeated_chain");
  Require(repeated_chain.find("x19_after_call2 = s.x19; // if x19 preserved") != string::npos &&
          repeated_chain.find("x19_after_call4 = s.x19;\n") != string::npos, repeated_chain);
  const auto changed = read_view("changed_chain");
  Require(changed.find("s.x19; // if x19 preserved across all calls from +4") != string::npos &&
          changed.find("x19_after_call5 = s.x19;\n") != string::npos, changed);
  const auto joined_result = read_view("result_join");
  Require(joined_result.find("u64 joined_x19_") != string::npos &&
          joined_result.find("s.x0 = u32(joined_x19_") != string::npos, joined_result);
  const auto unknown = read_view("result_unknown");
  Require(unknown.find("joined_x19_") == string::npos, unknown);
  const auto result_replies = read_view("result_replies");
  const auto optional_update = read_view("optional_update");
  // The second write to X19 aliases the first slot. The next output at
  // the same site has its own immutable identity and lexical lifetime.
  Require(result_replies.find("u64 joined_x19_") != string::npos &&
          result_replies.find("const u64 x20_after_call4 = s.x20;") != string::npos, result_replies);
  Require(optional_update.find("u64 joined_x22_") != string::npos, optional_update);
  const auto wide_join = read_view("wide_join");
  Require(wide_join.find("s.x0 = joined_x19_") != string::npos, wide_join);
  Write("joins.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
struct State { u64 x0=0, x1=0, x3=17, x4=23, x5=0, x19=9, x20=8, x22=91, x30=21, x2=0, x8=0, x21=0; };
static bool wide, stop, either, loop, scalar_merge;
static unsigned calls, returns;
constexpr u64 replacement = 0xabcdef0123456789ull;
State normal_return_of(u64 target, State s, unsigned site) {
  if (++calls != 1) throw 1;
  if (loop) {
    if (target != 17 || site != 16 || s.x22 != 1 || s.x5 != 2) throw 6;
    s.x22 = 70; s.x1 = 0;
    return s;
  }
  if (scalar_merge) {
    if (target != (s.x0 ? 17u : 23u) || site != (s.x0 ? 4u : 12u)) throw 11;
    if (stop) throw 2;
    s.x21 = s.x0 ? replacement : ~replacement;
    s.x8 = target;
    return s;
  }
  const bool second = either && !s.x1;
  if (target != (second ? 23u : 17u) || site != (wide || second ? 12u : 4u) || s.x19 != 9) throw 1;
  if (stop) throw 2;
  s.x19 = second ? 99 : replacement;
  if (second) s.x20 = 29;
  return s;
}
void return_to(u64 target, State s) {
  if (loop) {
    const u64 expected = calls ? 72 : 3;
    if (target != 21 || ++returns != 1 || s.x0 != expected || s.x22 != expected || s.x5) throw 7;
    return;
  }
  if (scalar_merge) {
    const auto reply = s.x0 ? replacement : ~replacement;
    if (target != 21 || ++returns != 1 || s.x1 != u32(reply) ||
        s.x2 != (s.x0 ? 17ull : 23ull) - reply || s.x21 != reply) throw 12;
    return;
  }
  const auto expected = s.x1 ? replacement : either ? 99ull : 5ull;
  if (s.x20 != (either && !s.x1 ? 33u : 8u)) throw 10;
  if (target != 21 || ++returns != 1 || s.x19 != expected ||
      s.x0 != (wide ? expected : u32(expected))) throw 3;
}
void run(State s) {
  unsigned site;
  if (scalar_merge) {
)" + read_view("reply_range_merge") + R"(
  } else if (loop) {
)" + optional_update + R"(
  } else if (either) {
)" + result_replies + R"(
  } else if (wide) {
)" + wide_join + R"(
  } else {
)" + joined_result + R"(
  }
}
int main() {
  for (unsigned mode = 0; mode < 6; ++mode) {
    wide = mode & 1;
    stop = mode >= 4;
    State s;
    s.x1 = mode >= 2;
    calls = returns = 0;
    try { run(s); } catch (int code) {
      if (code != 2 || !stop || calls != 1 || returns) return 4;
      continue;
    }
    if (stop || calls != s.x1 || returns != 1) return 5;
  }
  wide = false;
  for (unsigned mode = 0; mode < 6; ++mode) {
    either = mode < 4;
    loop = !either;
    stop = mode == 2 || mode == 3;
    State s;
    s.x1 = mode & 1;
    calls = returns = 0;
    try { run(s); } catch (int code) {
      if (!stop || code != 2 || calls != 1 || returns) return 8;
      continue;
    }
    if (stop || calls != (either || s.x1) || returns != 1) return 9;
  }
  loop = false;
  scalar_merge = true;
  for (unsigned mode = 0; mode < 4; ++mode) {
    State s;
    s.x0 = mode & 1;
    stop = mode >= 2;
    calls = returns = 0;
    try { run(s); } catch (int code) {
      if (!stop || code != 2 || calls != 1 || returns) return 13;
      continue;
    }
    if (stop || calls != 1 || returns != 1) return 14;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "joins.cc", "-o", "joins.o"});
  RunChecked({compiler, "joins.o", "-o", "joins"});
  RunChecked({"./joins"});
  Require(carried.find("x20_after_call3") != string::npos &&
          carried.find("s.x1 = u32(s.x20)") == string::npos, carried);
  Require(update.find("u32(x20_after_call1) + 7u") != string::npos &&
          update.find("x21_after_call1 - s.x4") != string::npos, update);
  for (auto name : {"update_overwrite", "update_bypass", "update_merge"}) {
    const auto view = read_view(name);
    Require(view.find("x20_after_call") == string::npos, view);
    Require((view.find("joined_x20_") != string::npos) == (string(name) == "update_merge"), view);
  }
  Write("guarded_update.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
struct State { u64 x0=0, x1=1, x3=7, x4=8, x20=31, x21=42, x30=9; };
static unsigned visits, returns, mode;
static bool merge;
State normal_return_of(u64 target, State s, unsigned at) {
  if (merge) {
    const bool second = ++visits == 2;
    if (visits > 2 || at != (second ? 8u : 0u) || target != (second ? 8u : 7u)) throw 7;
    if (second && mode == 4) throw 8;
    s.x20 = second ? 0x200000004ull : 0x1ffffffffull;
    return s;
  }
  if (target != 7 || at != 0 || ++visits > 2) throw 1;
  if (visits == 1) {
    s.x0 = 1; s.x20 = ~0ull; s.x21 = 1; s.x4 = 3;
  } else {
    if (s.x20 != 6 || s.x21 != ~1ull) throw 2;
    if (mode == 2) throw 3;
    s.x0 = mode; s.x1 = 0; s.x20 = 0xabcd00000002ull; s.x21 = 81; s.x4 = 17;
  }
  return s;
}
void return_to(u64 target, State s) {
  if (merge) {
    const u64 reply = s.x0 ? 0x200000004ull : 0x1ffffffffull;
    if (target != 9 || ++returns != 1 || s.x20 != (s.x1 ? u32(reply + 7) : reply)) throw 9;
    throw 0;
  }
  if (target != 9 || visits != 2 || ++returns != 1 ||
      s.x20 != (mode ? 9ull : 0xabcd00000002ull) || s.x21 != (mode ? 64u : 81u)) throw 4;
  // return_to ends the current path even when nested in a loop.
  throw 0;
}
void run(State s) {
  unsigned site;
  if (merge) {
)" + merge_update + R"(
  } else {
)" + guarded + R"(
  }
}
int main() {
  for (; mode < 3; ++mode) {
    visits = returns = 0;
    try { run({}); return 5; } catch (int e) {
      if (visits != 2 || (mode == 2 ? e != 3 || returns : e != 0 || returns != 1)) return 6;
    }
  }
  merge = true;
  for (mode = 0; mode < 5; ++mode) {
    visits = returns = 0;
    State s;
    s.x0 = (mode & 1) || mode == 4;
    s.x1 = mode & 2;
    try { run(s); return 10; } catch (int e) {
      if (visits != 1 + s.x0 || (mode == 4 ? e != 8 || returns : e || returns != 1)) return 11;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "guarded_update.cc", "-o", "guarded_update.o"});
  RunChecked({compiler, "guarded_update.o", "-o", "guarded_update"});
  RunChecked({"./guarded_update"});
  Write("update.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
struct State { u64 x0=0, x1=0, x3=7, x4=8, x20=31, x21=42, x30=9; };
static unsigned visits, returns;
static bool stop, carry;
State normal_return_of(u64 target, State s, unsigned at) {
  if (target != 7 || at != (carry ? 8u : 0u) || ++visits > 2) throw 1;
  if (carry && (s.x1 != (visits == 1 ? 11u : 6u) || s.x20 != s.x1)) throw 8;
  if (visits == 1) {
    if (s.x20 != (carry ? 11u : 31u) || s.x21 != 42) throw 2;
    s.x0 = 1; s.x20 = ~0ull; s.x21 = 1; s.x4 = 3;
  } else {
    if (s.x20 != 6 || s.x21 != (carry ? 1ull : ~1ull)) throw 3;
    if (stop) throw 4;
    s.x0 = 0; s.x20 = 0xabcd00000002ull; s.x21 = 81; s.x4 = 17;
  }
  return s;
}
void return_to(u64 target, State s) {
  if (target != 9 || s.x20 != 9 || s.x21 != (carry ? 81u : 64u) || ++returns != 1) throw 5;
}
void run(State s) {
  unsigned site;
  if (carry) {
)" + carried + R"(
  } else {
)" + update + R"(
  }
}
int main() {
  run({});
  if (visits != 2 || returns != 1) return 6;
  carry = true;
  visits = returns = 0;
  run({});
  if (visits != 2 || returns != 1) return 9;
  visits = returns = 0;
  stop = true;
  try { run({}); } catch (int code) { return code != 4 || visits != 2 || returns; }
  return 7;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "update.cc", "-o", "update.o"});
  RunChecked({compiler, "update.o", "-o", "update"});
  RunChecked({"./update"});
  Require(comparison.find("u32(x21_after_call1) < 8u") != string::npos ||
          comparison.find("u32(x21_after_call1) >= 8u") != string::npos, comparison);
  const auto range = read_view("reply_range");
  Require(range.find("const u64 x21_after_call1 = s.x21;") != string::npos &&
          range.find("s.x1 = u32(x21_after_call1);") != string::npos &&
          range.find("s.x8 - x21_after_call1") != string::npos, range);
  for (auto name : {"reply_range_split", "reply_range_merge", "reply_range_bypass"}) {
    const auto view = read_view(name);
    Require(view.find("x21_after_call") == string::npos, view);
    const bool merged = string(name) == "reply_range_merge";
    Require((view.find("u64 joined_x21_") != string::npos) == merged, view);
    if (merged) {
      const auto capture = view.find(" = s.x21;");
      Require(capture != string::npos && capture == view.rfind(" = s.x21;") &&
              view.rfind("normal_return_of(") < capture &&
              capture < view.find("s.x1 = u32(joined_x21_"), view);
      Require(view.find("s.x1 = u32(joined_x21_") != string::npos &&
              view.find("s.x8 - joined_x21_") != string::npos, view);
    }
  }
  const auto joined_compare = read_view("reply_join_compare");
  Require(joined_compare.find("if (u32(joined_x21_") != string::npos &&
          joined_compare.find(" 7u)") != string::npos && joined_compare.find("if (s.z)") == string::npos,
          joined_compare);
  const auto bases = read_view("reply_bases");
  Require(bases.find("base_x19_after_call1{s.x19};") != string::npos &&
          bases.find("base_x20_after_call1{s.x20};") != string::npos &&
          bases.find("base_x19_after_call1.field_8.store_le") != string::npos &&
          bases.find("base_x20_after_call1.field_16.store_le") != string::npos, bases);
  const auto node_pair = read_view("node_pair");
  Require(node_pair.find("s.store_pair_le<32>(LocalRecord") != string::npos &&
          node_pair.find("}.field_4.address") != string::npos &&
          node_pair.find("/* field_8 */") != string::npos, node_pair);
  const auto pair_members = read_view("pair_members");
  Require(pair_members.find("load_pair_le<64>(object1.field_minus_8.address") != string::npos &&
          pair_members.find("/* field_0 */") != string::npos, pair_members);
  const auto pair_reply = read_view("pair_reply");
  Require(pair_reply.find("store_pair_le<32>(base_x19_after_call1.field_4.address") != string::npos &&
          pair_reply.find("/* field_8 */") != string::npos, pair_reply);
  const auto walk = read_view("node_walk");
  Require(walk.find("struct LocalRecord") != string::npos &&
          walk.find("}.field_0.load_le(s)") != string::npos &&
          walk.find("}.field_16.load_le(s)") != string::npos, walk);
  Write("node_walk.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step;
static bool fault;
struct State {
  u64 x0=0, x1=32, x2=61, x3=7, x8=0, x19=0, x30=9;
  static inline unsigned stores = 0;
  static inline bool fault_second = false;
  template<unsigned bits> void store_pair_le(u64 address, u64 a, u64 b, bool stack, bool tagged) {
    if (bits != 32 || stack || !tagged || b != 61 ||
        !((step == 2 && address == 132 && a == 41 && stores == 0) ||
          (step == 4 && address == 516 && a == 42 && stores == 2))) throw 5;
    ++stores;
    if (fault_second && step == 4) throw 6;
    ++stores;
  }
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool tagged) {
    constexpr u64 addresses[]{32,128,144,512,528};
    constexpr u64 data[]{128,41,512,42,0};
    if (stack || !tagged || step >= 5 || address != addresses[step] ||
        bits != (step % 2 ? 32 : 64)) throw 1;
    if (fault && step == 4) throw 2;
    return data[step++];
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (step != 5 || target != 7 || at != (State::stores ? 24 : 20) ||
      s.x0 != 42 || s.x19 != 0) throw 3;
  ++step;
  return s;
}
void return_to(u64 target, State) {
  if (step != 6 || target != 9) throw 4;
  ++step;
}
void run(State s) {
  unsigned site;
)" + walk + R"(
}
void run_pair(State s) {
  unsigned site;
)" + node_pair + R"(
}
int main() {
  run_pair({});
  if (step != 7 || State::stores != 4) return 3;
  step = State::stores = 0;
  State::fault_second = true;
  try { run_pair({}); return 4; }
  catch (int code) { if (code != 6 || step != 4 || State::stores != 3) return 5; }
  step = State::stores = 0;
  run({});
  if (step != 7) return 1;
  step = 0;
  fault = true;
  try { run({}); } catch (int code) { return code != 2 || step != 4; }
  return 2;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "node_walk.cc", "-o", "node_walk.o"});
  RunChecked({compiler, "node_walk.o", "-o", "node_walk"});
  RunChecked({"./node_walk"});
  for (auto name : {"node_overlap", "node_single", "node_pair_overlap"}) {
    const auto raw = read_view(name);
    Require(raw.find("struct LocalRecord") == string::npos, raw);
  }
  const auto entry_elements = read_view("entry_elements");
  Require(entry_elements.find("GuestArray<32> entry0_elements32{object0.address}") != string::npos &&
          entry_elements.find("entry0_elements32[u32(s.x1)].load_le(s)") != string::npos &&
          entry_elements.find("at(+12, read_u32(entry0_elements32[u32(s.x1)]))") != string::npos,
          entry_elements);
  const auto widths = read_view("entry_widths");
  Require(widths.find("GuestArray<32> entry0_elements32{s.x0}") != string::npos &&
          widths.find("GuestArray<64> entry0_elements64{s.x0}") != string::npos, widths);
  for (auto name : {"entry_replaced", "entry_after_call", "entry_bad_stride"}) {
    const auto raw = read_view(name);
    Require(raw.find("_elements32") == string::npos, raw);
  }
  const auto reply_input = read_view("reply_input");
  Require(reply_input.find("at(+4, read_u64(base_x19_after_call1.field_8))") != string::npos &&
          reply_input.find("at(+8, read_u32(base_x19_after_call1.field_4))") != string::npos, reply_input);
  const auto conflict = read_view("reply_conflict");
  Require(conflict.find("after_call1.field_") == string::npos &&
          conflict.find("at(+4, read_u64(") != string::npos, conflict);
  const auto table = read_view("table_input");
  Require(table.find("at(+4, read_u64(abcd::native::GuestArray<64>{s.x8}[u32(s.x1)]))") != string::npos,
          table);
  const auto unscaled = read_view("table_stride");
  Require(unscaled.find("GuestArray<64>") == string::npos &&
          unscaled.find("at(+4, read_u64(abcd::native::AddressArray<1, abcd::native::GuestField<64>>"
                        "{s.x8}[u32(s.x1)]))") != string::npos, unscaled);
  const auto element_input = read_view("element_input");
  Require(element_input.find("at(+4, read_u32(elements1[u32(s.x1)]))") != string::npos, element_input);
  const auto element_stride = read_view("element_stride");
  Require(element_stride.find("elements1[") == string::npos &&
          element_stride.find("at(+4, read_u32(elements1_byte_offsets32[u32(s.x1)]))") != string::npos,
          element_stride);
  const auto objects = read_view("reply_objects");
  const auto mixed = read_view("reply_mixed");
  Require(mixed.find("base_x19_after_call1.field_0.load_signed_le<64>") != string::npos &&
          mixed.find("base_x19_after_call1.address") != string::npos, mixed);
  Require(objects.find("base_x19_after_call1.field_8.load_le") != string::npos &&
          objects.find("s.x2 = base_x19_after_call1.address;") != string::npos &&
          objects.find("base_x19_after_call5.field_16.load_le") != string::npos, objects);
  for (auto name : {"reply_overlap", "reply_same", "reply_split", "reply_merge", "reply_bypass"}) {
    const auto text = read_view(name);
    Require(text.find("ResponseRecord") == string::npos, text);
  }
  const auto same = read_view("reply_same");
  const auto refresh = read_view("reply_refresh");
  const auto field_capture = refresh.find("{base_x19_after_call1 + 12ull}");
  Require(refresh.find("normal_return_of") < field_capture &&
          field_capture < refresh.find("base_x19_after_call1_field_12.load_le") &&
          refresh.find("base_x19_after_call1_field_12.store_le") != string::npos, refresh);
  Require(same.find("base_x19_after_call1_field_0.store_le") <
              same.find("base_x19_after_call1_field_0.load_le") &&
          same.find("base_x19_after_call1_field_0.load_le") != string::npos, same);
  const auto reread = read_view("reply_reread");
  const auto first_field_read = reread.find("base_x19_after_call1_field_minus_4.load_le");
  const auto last_read = reread.rfind("base_x19_after_call1_field_minus_4.load_le");
  Require(first_field_read < reread.find("s.store_le<32>(s.x8") &&
          reread.find("s.store_le<32>(s.x8") < last_read &&
          reread.find("s.x2 = base_x19_after_call1;") != string::npos, reread);
  for (const auto name : {"reply_width", "reply_overlap", "reply_split"})
    Require(read_view(name).find("base_x19_after_call1_field_") == string::npos, read_view(name));
  const auto guarded_base = read_view("reply_guard");
  const auto vector_base = read_view("vector_base");
  const auto object = read_view("response_object");
  Require(object.find("s.x19 = object1.address;") != string::npos &&
          object.find("const u64 base_x19_after_call4 = s.x19;") != string::npos &&
          object.find("base_x19_after_call4 + 4ull") != string::npos, object);
  const auto slots = read_view("callback_slots");
  const auto counted = read_view("counted_store");
  Require(counted.find("x21_after_call2") != string::npos &&
          counted.find("sub_flags(s, s.x10") == string::npos, counted);
  Write("counted.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned loads, pairs, writes, returns, mode;
struct State {
  u64 x0{}, x3{7}, x4{}, x5{}, x6{}, x7{}, x10{}, x21{32}, x30{8};
  bool zero{};
  template<unsigned Bits> u64 load_le(u64 at, bool stack, bool tagged) {
    if (Bits != 64 || stack || !tagged || at != 48 || ++loads != 1) throw 1;
    return 13;
  }
  template<unsigned Bits> void store_pair_le(u64 at, u64 a, u64 b, bool stack, bool tagged) {
    if (Bits != 64 || stack || !tagged || at != 256 || a != 27 || b != 33 || ++pairs != 1) throw 2;
    if (mode == 2) throw 3;
  }
  template<unsigned Bits> void store_le(u64 at, u64 word, bool stack, bool tagged) {
    if (Bits != 32 || stack || !tagged || at != 64 + writes * 4 || word != 27 ||
        x10 != 2 - writes || ++writes > 3) throw 4;
    if (mode == 3 && writes == 2) throw 5;
  }
};
void sub_flags(State& s, u64 a, u64 b) { s.zero = a == b; }
State normal_return_of(u64 target, State s, unsigned site) {
  if (target != 7 || site != 4 || s.x7 != 13 || s.x21 != 32) throw 6;
  s.x0 = mode ? 3 : 0; s.x21 = 256; s.x4 = 27; s.x5 = 33; s.x6 = 64;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 8 || s.x10 || s.x6 != 64 + writes * 4 || ++returns != 1) throw 7;
}
void run(State s) {
  unsigned site;
)" + counted + R"(
}
int main() {
  for (; mode < 4; ++mode) {
    loads = pairs = writes = returns = 0;
    try { run({}); } catch (int e) {
      if (returns || loads != 1 || pairs != 1) return 8;
      if ((mode == 2 && e == 3 && !writes) || (mode == 3 && e == 5 && writes == 2)) continue;
      return 9;
    }
    if (mode > 1 || returns != 1 || loads != 1 || pairs != 1 || writes != mode * 3) return 10;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "counted.cc", "-o", "counted.o"});
  RunChecked({compiler, "counted.o", "-o", "counted"});
  RunChecked({"./counted"});
  const auto indexed_callback = read_view("indexed_callback");
  Require(indexed_callback.find("joined_x24_") != string::npos &&
          indexed_callback.find("u32(joined_x21_") != string::npos, indexed_callback);
  for (auto name : {"indexed_bypass", "indexed_narrow"}) {
    const auto view = read_view(name);
    Require(view.find("joined_x24_") == string::npos, view);
  }
  Write("indexed_callback.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned reads, calls, returns, mode;
struct State {
  u64 x0{}, x2{}, x3{}, x5{5}, x6{100}, x7{}, x8{}, x9{}, x21{}, x24{}, x30{44};
  template<unsigned Bits> u64 load_le(u64 at, bool stack, bool tagged) {
    if (Bits != 64 || stack || !tagged || at != (reads ? 1040u : 216u) || reads >= 2) throw 1;
    return ++reads + 10;
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (++calls == 1) {
    if (target != 5 || site != 0) throw 2;
    s.x6 = 176; s.x7 = 1; s.x8 = 5; s.x21 = 0x10000000cull;
  } else {
    if (site != 20 || target != calls + 9 || calls > 3 ||
        s.x2 != (calls == 2 ? 2u : mode ? 96u : 5u)) throw 3;
    if (mode == 2 && calls == 2) throw 4;
    s.x24 = 1024; s.x7 = 2; s.x8 = mode ? 0 : 7;
    s.x21 = ~0ull; s.x0 = calls == 2;
  }
  return s;
}
void return_to(u64 target, State s) {
  if (target != 44 || s.x21 != 96 || s.x24 != 1024 || ++returns != 1) throw 5;
}
void run(State s) {
  unsigned site;
)" + indexed_callback + R"(
}
int main() {
  for (; mode < 3; ++mode) {
    reads = calls = returns = 0;
    try { run({}); } catch (int e) { return mode != 2 || e != 4 || returns || reads != 1 || calls != 2; }
    if (mode == 2 || calls != 3 || reads != 2 || returns != 1) return 6;
  }
  return 7;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "indexed_callback.cc", "-o", "indexed_callback.o"});
  RunChecked({compiler, "indexed_callback.o", "-o", "indexed_callback"});
  RunChecked({"./indexed_callback"});
  const auto loop_target = read_view("callback_loop");
  Require(loop_target.find("normal_return_of(joined_x19_") != string::npos &&
          loop_target.find("s.x1 = joined_x20_") != string::npos, loop_target);
  const auto word_target = read_view("callback_word");
  Require(word_target.find("joined_x19_") == string::npos, word_target);
  const auto unseeded = read_view("callback_unseeded");
  Require(unseeded.find("normal_return_of(s.x19,") != string::npos, unseeded);
  Require(slots.find("const u64 x19_after_call3 = s.x19;") != string::npos &&
          slots.find("s.x1 = u32(x20_after_call3);") != string::npos &&
          slots.find("normal_return_of(x19_after_call3, s, site=+16)") != string::npos, slots);
  const auto latest = read_view("callback_latest");
  const auto before_pair = read_view("pair_before");
  Require(before_pair.find("u64(u32(pair_at_1[0])) + u64(u32(pair_at_1[1]))") != string::npos,
          before_pair);
  const auto after_pair = read_view("pair_after");
  const auto single = read_view("single_history");
  Require(single.find("if x20 preserved across all calls from +4: at(+0, read_s32(s.x1 + 8ull))") != string::npos, single);
  const auto single_pair = read_view("single_pair_history");
  Require(single_pair.find("if x20 preserved across all calls from +4: at(+0, read_s32(s.x1))") != string::npos &&
          single_pair.find("if x19 preserved") == string::npos, single_pair);
  const auto history = read_view("pair_history");
  Require(history.find("if x19 preserved across all calls from +4: at(+0, read_s32(s.x1 + 4ull))") != string::npos &&
          history.find("if x20 preserved across all calls from +4: at(+0, read_s32(s.x1))") != string::npos &&
          history.find("pair_at_") == string::npos, history);
  const auto post_history = read_view("pair_history_post");
  Require(post_history.find("if x19 preserved across all calls from +4: low 32 bits of at(+0, read_u32(s.sp))") != string::npos &&
          post_history.find("if x20 preserved across all calls from +4: low 32 bits of at(+0, read_u32(s.sp + 4ull))") != string::npos,
          post_history);
  const auto overwritten = read_view("pair_history_kill");
  Require(overwritten.find("if x19 preserved across all calls from +8: 5u at +4") != string::npos &&
          overwritten.find("read_u64(s.x1 + 8ull)") == string::npos &&
          overwritten.find("if x20 preserved across all calls from +8: at(+0, read_u64(s.x1 + 16ull))") != string::npos,
          overwritten);
  const auto merged_history = read_view("pair_history_merge");
  Require(merged_history.find("preserved across all calls") == string::npos, merged_history);
  Require(after_pair.find("u64(pair_at_2[0]) + u64(pair_at_2[1])") != string::npos, after_pair);
  for (auto name : {"pair_kill", "pair_join"}) {
    const auto killed = read_view(name);
    Require(killed.find("pair_at_") == string::npos, killed);
  }
  const auto replaced = read_view("pair_replace");
  const auto local_pair = read_view("pair_local");
  const auto outer_jump = read_view("pair_outer_jump");
  const auto pair_index = read_view("pair_index");
  const auto declaration = pair_index.find("const abcd::native::GuestArray<64> entry2_elements64{s.x2};");
  const auto load = pair_index.find("entry2_elements64[u64(pair_at_1[1])].load_le(s)");
  const auto observation = pair_index.find("at(+4, read_u64(entry2_elements64[u64(pair_at_1[1])]))");
  Require(declaration < load && load < observation && observation != string::npos, pair_index);
  const auto load_index = read_view("load_index");
  const auto computed_index = read_view("computed_index");
  Require(computed_index.find("const u32 value1 = ") != string::npos &&
          computed_index.find("const u32 value2 = ") != string::npos &&
          computed_index.find("const u32 value4 = ") != string::npos &&
          computed_index.find("value4 + 1u") != string::npos, computed_index);
  const auto killed_input = read_view("computed_kill");
  // Run the actual projection with word overflow and a failing indexed
  // read. The callback must see the second definition, never the index.
  Write("computed.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static constexpr unsigned observer = 0;
static constexpr u64 function_0[] = {37};
static unsigned loads, calls;
static bool fault;
struct State {
  u64 x0=99, x1=0xffffffffull, x2=3, x3=0xfffffffcull, x4=0, x5=32, x6=255,
      x8=0, x9=0, x30=17;
  template<unsigned bits> u64 load_le(u64 base, bool, bool) {
    static_assert(bits == 64);
    if (++loads != 1 || base != 32 + (0xffffffffull << 3)) throw 1;
    if (fault) throw 2;
    return 43;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (++calls != 1 || target != 37 || at != 20 || loads != 1 || s.x4 != 43 ||
      s.x8 != 0xfffffffdull || s.x9 != 255 || s.x0 != 256) throw 3;
  s.x0 = 47;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 17 || s.x0 != 47) throw 4;
  throw 5;
}
void run(State s) {
  unsigned site;
)" + computed_index + R"(
}
int main() {
  for (int i = 0; i != 2; ++i) {
    fault = i;
    calls = loads = 0;
    try { run({}); return 1; }
    catch (int code) {
      if (code != (fault ? 2 : 5) || loads != 1 || calls != unsigned(!fault)) return 2;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "computed.cc", "-o", "computed.o"});
  RunChecked({compiler, "computed.o", "-o", "computed"});
  RunChecked({"./computed"});
  Require(killed_input.find("u32(s.x8) + 1u") != string::npos, killed_input);
  const auto merged_input = read_view("computed_merge");
  Require(merged_input.find("const u32 value2 = ") == string::npos &&
          merged_input.find("const u32 value4 = ") == string::npos, merged_input);
  Require(load_index.find("GuestArray<32> entry0_elements32{s.x0}") != string::npos &&
          load_index.find("entry0_elements32[u64(value1)].store_le(s, u32(s.x2))") != string::npos &&
          load_index.find("site=+8)") < load_index.find("const u64 x19_after_call3 = s.x19;") &&
          load_index.find("const u64 x19_after_call3 = s.x19;") < load_index.find("s.x0 = u32(x19_after_call3);") &&
          load_index.find("s.x0 = u32(x19_after_call3);") != string::npos, load_index);
  const auto killed_index = read_view("load_index_kill");
  const auto observed_index = killed_index.find("const u64 x19_after_call2 = s.x19; // if x19 preserved");
  const auto index_store = killed_index.find("s.store_le<32>(s.x0 + (x19_after_call2 << 2)");
  Require(killed_index.find("site=+4)") < observed_index && observed_index < index_store &&
          index_store != string::npos &&
          killed_index.find("entry0_elements32") == string::npos, killed_index);
  Require(local_pair.find("const auto pair_at_1 = s.load_pair_le<64>") != string::npos &&
          local_pair.find("u64 pair_at_1[2]") == string::npos, local_pair);
  for (auto name : {"pair_escape", "pair_latch"}) {
    const auto escaping = read_view(name);
    Require(escaping.find("u64 pair_at_1[2]") != string::npos, escaping);
  }
  Require(replaced.find("u64(pair_at_2[0])") == string::npos &&
          replaced.find("u64(pair_at_2[1])") != string::npos, replaced);
  // Exercise the generated reads. A fault before dispatch must not call
  // out, and a load after dispatch uses the returned base exactly once.
  Write("pair_calls.cc", R"(
#include "abcd/native/guest_field.h"
#include <array>
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned calls, loads;
static bool fail_load;
struct State {
  u64 x0=0, x1=13, x2=0, x3=7, x4=1, x5=23, x8=8, x9=9, x19=0, x20=0, x30=17;
  template<unsigned bits> auto load_pair_le(u64 base, bool, bool) {
    if (++loads != 1 || base != (bits == 32 ? 13 : 19)) throw 1;
    if (fail_load) throw 2;
    return std::array<u64,2>{0xffffffffull, bits == 32 ? 2ull : 0x200000002ull};
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (++calls != 1 || target != 7) throw 3;
  if (at == 4) {
    if (loads != 1 || s.x19 != 2 || s.x20 != ~0ull) throw 8;
    s.x19 = 31;
    s.x20 = 41;
  } else if (at == 8) {
    if (loads != 1 || s.x0 != 0x100000001ull || s.x8 != 0xffffffffull || s.x9 != 2) throw 4;
    s.x0 = 11;
  } else if (at == 16) {
    if (loads != 1 || s.x0 != 0x300000001ull) throw 7;
    s.x2 = 0;
  } else if (at || loads) throw 5;
  s.x1 = 19;
  return s;
}
static u64 result;
struct Returned {};
[[noreturn]] void return_to(u64 target, State s) {
  if (target != 17 || result) throw 6;
  result = s.x0;
  throw Returned{};
}
void before(State s) {
  unsigned site;
)" + before_pair + R"(
}
void after(State s) {
  unsigned site;
)" + after_pair + R"(
}
void changed_pair(State s) {
  unsigned site;
)" + history + R"(
}
void guarded(State s) {
  unsigned site;
)" + outer_jump + R"(
}
int main() {
  for (unsigned path = 0; path < 3; ++path) {
    result = calls = loads = 0;
    State s;
    s.x0 = 29;
    s.x1 = 19;
    s.x2 = path;
    s.x4 = path == 1;
    try {
      guarded(s);
      return 5;
    } catch (Returned) {
    } catch (int code) { return 10 * (path + 1) + code; }
    if (result != (path == 0 ? 29 : path == 1 ? 0x300000001ull : 23) ||
        loads != unsigned(path != 0) || calls != unsigned(path == 1)) return 4;
  }
  for (auto run : {before, after, changed_pair}) for (bool fault : {false, true}) {
    result = calls = loads = 0;
    fail_load = fault;
    try {
      run({});
      return 6;
    } catch (Returned) {
      if (fault || result != (run == before ? 11 : run == changed_pair ? (72 ^ 41) : 0x300000001ull)) return 1;
    } catch (int code) {
      if (code != 2 || !fault || result) return 2;
    }
    if (loads != 1 || calls != unsigned(!fault || run == after)) return 3;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "pair_calls.cc", "-o", "pair_calls.o"});
  RunChecked({compiler, "pair_calls.o", "-o", "pair_calls"});
  try {
    RunChecked({"./pair_calls"});
  } catch (const std::exception& error) {
    throw std::runtime_error(outer_jump + error.what());
  }
  Require(latest.find("normal_return_of(x19_after_call2, s, site=+8)") != string::npos &&
          latest.find("x19_after_call1") == string::npos, latest);
  const auto guard = read_view("callback_guard");
  Require(guard.find("normal_return_of(x19_after_call2, s, site=+12)") != string::npos, guard);
  const auto merge_target = read_view("callback_merge");
  for (auto name : {"offset_reply", "offset_left"}) {
    const auto body = read_view(name);
    Require(body.find("const u64 x24_after_call1 = s.x24;") != string::npos, body);
  }
  for (auto name : {"offset_value", "offset_kill"}) {
    const auto body = read_view(name);
    Require(body.find("x24_after_call") == string::npos, body);
  }
  const auto reply_loop = read_view("callback_replies");
  Require(merge_target.find("normal_return_of(joined_x19_") != string::npos, merge_target);
  Require(reply_loop.find("normal_return_of(joined_x19_") != string::npos &&
          reply_loop.find("joined_x20_") != string::npos, reply_loop);
  for (auto name : {"callback_overwrite", "callback_mixed", "callback_bypass"}) {
    const auto view = read_view(name);
    Require(view.find("x19_after_call") == string::npos &&
            view.find("joined_x19_") == string::npos, view);
  }
  const auto data = read_view("response_data");
  Require(data.find("const u64 x20_after_call2 = s.x20;") != string::npos &&
          data.find("u32(x20_after_call2)") != string::npos, data);
  const auto overwritten_response = read_view("response_overwrite");
  Require(overwritten_response.find("base_x19_after_call") == string::npos, overwritten_response);
  const auto latest_response = read_view("response_second");
  Require(latest_response.find("base_x19_after_call2") == string::npos &&
          latest_response.find("site=+8)") < latest_response.find("base_x19_after_call3 = s.x19;") &&
          latest_response.find("base_x19_after_call3 = s.x19;") <
              latest_response.find("store_le<128>(base_x19_after_call3,") &&
          latest_response.find("store_le<128>(base_x19_after_call3,") != string::npos, latest_response);
  Require(vector_base.find("const ResponseRecord1 base_x19_after_call1{s.x19};") != string::npos &&
          vector_base.find("whole_v19 = base_x19_after_call1.field_16.load_le(s);\n"
                           "  s.vectors[19] = whole_v19;") != string::npos &&
          vector_base.find("store_pair_le<128>(base_x19_after_call1.field_32.address, "
                           "whole_v19, /* field_48 */ s.vectors[20]") != string::npos &&
          vector_base.find("base_x19_after_call1.field_64.store_le(s, whole_v19)") != string::npos,
          vector_base);
  for (auto offset : {"16", "32", "48", "64"})
    Require(vector_base.find(string("GuestField<128> field_") + offset + "{address + " +
                             offset + "ull}") != string::npos, vector_base);
  for (auto name : {"vector_writeback", "vector_replaced", "vector_split"}) {
    const auto view = read_view(name);
    Require(view.find("base_x19_after_call") == string::npos, view);
  }
  Require(guarded_base.find("base_x19_after_call1.field_8.store_le") != string::npos, guarded_base);
  for (auto name : {"reply_cursor", "reply_late_join"}) {
    const auto view = read_view(name);
    Require(view.find("base_x19_after_call1.field_8.store_le") != string::npos &&
            view.find("store_le<64>(s.x19") != string::npos &&
            view.find("base_x19_after_call1 + 16ull") == string::npos, view);
  }
  for (auto name : {"reply_changed", "reply_bypass", "reply_split", "reply_merge", "reply_replace"}) {
    const auto view = read_view(name);
    Require(view.find("base_x19_after_call") == string::npos, view);
  }
  Write("bases.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned calls, stores, fault;
static bool done;
struct State {
  u64 x0=0,x1=0,x2=0,x3=11,x19=7,x20=13,x30=9;
  template<unsigned bits> void store_le(u64 address, u64 value, bool stack, bool) {
    const unsigned i = stores % 4;
    const u64 expected = calls*256 + (i%2 ? 64 : 0) + (i<2 ? 0 : i==2 ? 8 : 16);
    if (bits != 64 || stack || calls != stores/4+1 || address != expected ||
        value != 10*calls+i%2 || x19 != calls*256 || x20 != x19+64) throw 1;
    if (++stores == fault) throw 2;
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (site || target != 11 || stores != 4*calls || ++calls > 2) throw 3;
  s.x0 = 10*calls; s.x1 = s.x0+1; s.x2 = 2-calls;
  s.x19 = calls*256; s.x20 = s.x19+64;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 9 || calls != 2 || stores != 8 || s.x19 != 512 || s.x20 != 576) throw 4;
  done = true;
}
void run(State s) {
  unsigned site;
)" + bases + R"(
}
int main() {
  for (fault=0; fault<=8; ++fault) {
    calls = stores = 0; done = false;
    try { run({}); } catch (int error) {
      if (error != 2 || done || !fault || stores != fault || calls != (fault+3)/4) return 1;
      continue;
    }
    if (!done || fault) return 2;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "bases.cc", "-o", "bases.o"});
  RunChecked({compiler, "bases.o", "-o", "bases"});
  RunChecked({"./bases"});
  // A later writeback cannot revoke the first two observations. Each
  // successful iteration updates the real cursor, never the snapshot.
  Write("reply_cursor.cc", R"(
#include "abcd/native/guest_field.h"
using u64 = unsigned long long;
static unsigned calls, stores, fault;
static bool done;
struct State {
  u64 x0=0,x1=0,x2=0,x3=11,x5=0,x19=7,x30=9;
  template<unsigned bits> void store_le(u64 address, u64 value, bool stack, bool) {
    const auto expected = 256 + 8 * (stores < 2 ? stores : stores - 2);
    if (bits != 64 || stack || calls != 1 || address != expected ||
        x19 != (stores < 2 ? 256 : expected) || value != (stores < 2 ? 10 + stores : 12))
      throw 1;
    if (++stores == fault) throw 2;
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (site || target != 11 || stores || ++calls != 1) throw 3;
  s.x19=256; s.x5=3; s.x0=10; s.x1=11; s.x2=12;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 9 || stores != 5 || s.x19 != 280 || s.x5) throw 4;
  done = true;
}
void run(State s) {
  unsigned site;
)" + read_view("reply_cursor") + R"(
}
int main() {
  for (fault=0; fault<=5; ++fault) {
    calls = stores = 0; done = false;
    try { run({}); } catch (int error) {
      if (error != 2 || done || !fault || stores != fault) return 1;
      continue;
    }
    if (!done || fault) return 2;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "reply_cursor.cc", "-o", "reply_cursor.o"});
  RunChecked({compiler, "reply_cursor.o", "-o", "reply_cursor"});
  RunChecked({"./reply_cursor"});
  Write("vector_base.cc", R"(
#include "abcd/native/guest_field.h"
#include <array>
using u64 = unsigned long long;
using Vector = std::array<u64,2>;
namespace abcd::native {
template<unsigned width, unsigned lane> void BroadcastLane(Vector& v, u64 value) {
  if (width != 128 || value) throw 1;
  v = {};
}
}
static unsigned step, fault;
static bool done;
struct State {
  u64 x0=0,x3=11,x19=7,x30=9;
  Vector vectors[32]{};
  void access(u64 address, unsigned offset, bool stack) {
    if (stack || x19 != 512 || address != 512+offset) throw 2;
    if (++step == fault) throw 3;
  }
  template<unsigned bits> Vector load_le(u64 address, bool stack, bool) {
    if (bits != 128 || step != 1 || vectors[19] != Vector{}) throw 4;
    access(address, 16, stack);
    return {17,19};
  }
  template<unsigned bits, class T> void store_le(u64 address, T data, bool stack, bool) {
    if constexpr (bits == 64) {
      if (step || data != 42) throw 5;
      access(address, 0, stack);
    } else {
      if (bits != 128 || step != 3 || data != Vector{17,19}) throw 6;
      access(address, 64, stack);
    }
  }
  template<unsigned bits> void store_pair_le(u64 address, Vector a, Vector b, bool stack, bool) {
    if (bits != 128 || step != 2 || a != Vector{17,19} || b != Vector{23,29}) throw 7;
    access(address, 32, stack);
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (site || target != 11 || s.x19 != 7) throw 8;
  s.x0=42; s.x19=512; s.vectors[19]={1,2}; s.vectors[20]={23,29};
  return s;
}
void return_to(u64 target, State s) {
  if (target != 9 || s.x19 != 512 || step != 4) throw 9;
  done = true;
}
void run(State s) {
  unsigned site;
)" + vector_base + R"(
}
int main() {
  for (fault=0; fault<=4; ++fault) {
    step=0; done=false;
    try { run({}); } catch (int error) {
      if (error != 3 || done || !fault || step != fault) return 1;
      continue;
    }
    if (!done || fault) return 2;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "vector_base.cc", "-o", "vector_base.o"});
  RunChecked({compiler, "vector_base.o", "-o", "vector_base"});
  RunChecked({"./vector_base"});
  const auto signed_records = read_view("signed_records");
  Require(signed_records.find("object1.field_minus_8.load_le(s)") != string::npos &&
          signed_records.find("base_x19_after_call3.field_minus_8.store_le(s,") != string::npos &&
          signed_records.find("base_x19_after_call6.field_minus_4.load_le(s)") != string::npos,
          signed_records);
  Require(read_view("reply_cross_zero").find("ResponseRecord") == string::npos, read_view("reply_cross_zero"));
  Require(read_view("entry_cross_zero").find("EntryRecord") == string::npos, read_view("entry_cross_zero"));
  Write("signed_records.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step;
struct State {
  u64 x1=128,x3=7,x8=0,x9=0,x19=0,x30=9;
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool tagged) {
    if (stack || !tagged || bits != 32) throw 1;
    if ((step==0 && address==120) || (step==1 && address==132) ||
        (step==4 && address==260) || (step==7 && address==508)) return ++step;
    throw 2;
  }
  template<unsigned bits> void store_le(u64 address, u64 value, bool stack, bool tagged) {
    if (stack || !tagged || bits != 32 || value != step ||
        !((step==3 && address==248) || (step==6 && address==504))) throw 3;
    ++step;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (target != 7 || s.x9 != step || !((step==2 && at==8) || (step==5 && at==20))) throw 4;
  s.x19 = step==2 ? 256 : 512;
  s.x8 = ++step;
  return s;
}
void return_to(u64 target, State s) {
  if (step != 8 || s.x9 != 8 || target != 9) throw 5;
  ++step;
}
void run(State s) {
  unsigned site;
)" + signed_records + R"(
}
int main() { run({}); return step != 9; }
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "signed_records.cc", "-o", "signed_records.o"});
  RunChecked({compiler, "signed_records.o", "-o", "signed_records"});
  RunChecked({"./signed_records"});
  Write("response_object.cc", R"(
#include <array>
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
using Vector = std::array<u64, 2>;
static unsigned step;
static bool fault;
struct State {
  u64 x1=128,x3=7,x8=0,x9=0,x19=0,x30=9;
  Vector vectors[32]{};
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool tagged) {
    if (stack || !tagged || bits != 32 || step > 1 || address != 132+4*step) throw 1;
    return ++step;
  }
  template<unsigned bits> void store_le(u64 address, Vector data, bool stack, bool tagged) {
    if (step != 3 || bits != 128 || stack || !tagged || address != 516 ||
        x19 != 512 || data != Vector{}) throw 2;
    ++step;
    if (fault) throw 3;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (step != 2 || target != 7 || at != 12 || s.x19 != 128 || s.x8 != 1 || s.x9 != 2) throw 4;
  ++step;
  s.x19 = 512;
  s.x1 = 256;
  s.vectors[19] = {1,2};
  return s;
}
void return_to(u64 target, State s) {
  if (step != 4 || target != 9 || s.x19 != 512 || s.vectors[19] != Vector{}) throw 5;
  ++step;
}
void run(State s) {
  unsigned site;
)" + object + R"(
}
int main() {
  run({});
  if (step != 5) return 1;
  step = 0;
  fault = true;
  try { run({}); } catch (int error) { return error != 3 || step != 4; }
  return 2;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "response_object.cc",
              "-o", "response_object.o"});
  RunChecked({compiler, "response_object.o", "-o", "response_object"});
  RunChecked({"./response_object"});
  // The environment may change both the next target and the full input
  // register. Only the explicit W move truncates the latter.
  Write("callback_slots.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
struct State { u64 x0{}, x1{}, x2{9}, x3{11}, x4{13}, x19{}, x20{}, x30{}; };
static unsigned step, stop;
static bool repeating;
State normal_return_of(u64 target, State s, unsigned at) {
  if (repeating) {
    if (++step > 2 || at != 12 || target != s.x19 || s.x1 != s.x20 ||
        s.x1 != (step == 1 ? 9ull : 0x200000005ull) ||
        target != (step == 1 ? 11ull : 0x100000007ull)) throw 50;
    if (step == stop) throw 30;
    s.x19 = 0x100000007ull;
    s.x20 = 0x200000005ull;
    s.x0 = step == 1;
    s.x30 = 17;
    return s;
  }
  if (++step == 1) {
    if (at != 8 || target != 13 || s.x19 != 11 || s.x20 != 9) throw 10;
    s.x19 = 0x100000007ull;
    s.x20 = 0x200000005ull;
  } else {
    if (step != 2 || at != 16 || target != 0x100000007ull || s.x1 != 5 ||
        s.x20 != 0x200000005ull) throw 20;
    s.x30 = 17;
  }
  if (step == stop) throw 30;
  return s;
}
void return_to(u64 target, State) {
  if (target != 17 || ++step != 3) throw 40;
}
void run(State s) {
  unsigned site;
  if (repeating) {
)" + loop_target + R"(
  } else {
)" + slots + R"(
  }
}
int main() {
  for (unsigned mode = 0; mode < 6; ++mode) {
    repeating = mode >= 3;
    stop = mode % 3;
    step = 0;
    try {
      run({});
      if (stop || step != 3) return 1;
    } catch (int code) {
      if (code != 30 || step != stop) return 2;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "callback_slots.cc", "-o", "callback_slots.o"});
  RunChecked({compiler, "callback_slots.o", "-o", "callback_slots"});
  RunChecked({"./callback_slots"});
  // Multiple normal edges supply the same live address. Change both
  // high halves on re-entry and interrupt each call in turn.
  Write("callback_edges.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step, stop, reads, path;
struct State {
  u64 x0{}, x1{}, x2{}, x4{13}, x5{15}, x19{}, x20{}, x30{};
  template<unsigned bits> u64 load_le(u64 address, bool, bool) {
    static_assert(bits == 64);
    if (path || step != reads / 2 + 1 ||
        address != (u64(step) << 32) + 100 + 8 * (reads % 2)) throw 1;
    ++reads;
    return address;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (!step) {
    if (at != (path == 2 ? 12 : path ? 4 : 0) || target != (path == 2 ? 15 : 13)) throw 2;
  } else {
    if (step > (path ? 1 : 2) || at != (path ? 16 : 12) ||
        target != (u64(step) << 32) + path + 7 || s.x19 != target) throw 3;
    if (!path && (s.x1 != s.x20 || s.x2 != s.x20 + 8 || reads != step * 2)) throw 4;
  }
  if (++step == stop) throw 5;
  s.x19 = (u64(step) << 32) + path + 7;
  s.x20 = (u64(step) << 32) + 100;
  s.x0 = step == 2;
  s.x30 = 17;
  return s;
}
void return_to(u64 target, State) {
  if (target != 17 || ++step != (path ? 3 : 4)) throw 6;
}
void run(State s) {
  unsigned site;
  if (path) {
    s.x2 = path == 1;
)" + merge_target + R"(
  } else {
)" + reply_loop + R"(
  }
}
int main() {
  for (path = 0; path < 3; ++path) {
    for (stop = 0; stop < (path ? 3 : 4); ++stop) {
      step = reads = 0;
      try {
        run({});
        if (stop || step != (path ? 3 : 4)) return 1;
      } catch (int code) {
        if (code != 5 || step != stop || reads != (path ? 0 : 2 * (stop - 1))) return 2;
      }
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "callback_edges.cc", "-o", "callback_edges.o"});
  RunChecked({compiler, "callback_edges.o", "-o", "callback_edges"});
  RunChecked({"./callback_edges"});
  Write("response_address.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step, fail;
struct State {
  u64 x0{}, x1{}, x4{17}, x8{}, x9{}, x24{99}, x30{};
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool) {
    if (stack || ++step > 3) throw 1;
    if (step == 2) {
      if (address != 24 || bits != 64 || x8 || x9) throw 2;
    } else if (address != 21 || bits != 32 || x8 != 0x100000005ull || x9 != 9) throw 3;
    if (step == fail) throw 4;
    return bits == 64 ? 0x100000005ull : 23;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (++step != 1 || at || target != 17 || s.x24 != 99) throw 5;
  if (step == fail) throw 4;
  s.x1 = 16;
  s.x24 = 4ull - 0x100000000ull;
  s.x30 = 19;
  return s;
}
void return_to(u64 target, State s) {
  if (++step != 4 || target != 19 || s.x0 != 23 || s.x9 != 9) throw 6;
}
void run(State s, bool reverse) {
  unsigned site;
  if (reverse) {
)" + read_view("offset_left") + R"(
  } else {
)" + read_view("offset_reply") + R"(
  }
}
int main() {
  for (unsigned i = 0; i < 8; ++i) {
    step = 0;
    fail = i % 4;
    try {
      run({}, i >= 4);
      if (fail || step != 4) return 1;
    } catch (int code) {
      if (code != 4 || step != fail) return 2;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "response_address.cc", "-o", "response_address.o"});
  RunChecked({compiler, "response_address.o", "-o", "response_address"});
  RunChecked({"./response_address"});
  const auto replies = read_view("two_replies");
  Require(replies.find("const u64 x0_after_call1 = s.x0;") != string::npos &&
          replies.find("const u64 x0_after_call4 = s.x0;") != string::npos &&
          replies.find("u32(x0_after_call4)") != string::npos, replies);
  const auto bypass = read_view("bypass_reply");
  const auto merge = read_view("merge_reply"), repeated = read_view("loop_reply");
  Require(read_view("unused_reply").find("_after_call") == string::npos, read_view("unused_reply"));
  const auto handoff = read_view("handoff");
  Require(handoff.find("s.x1 = u32(x0_after_call1);") != string::npos &&
          handoff.find("s.x2 = x0_after_call4;") != string::npos, handoff);
  for (auto name : {"handoff_kill", "handoff_bypass"})
    Require(read_view(name).find("_after_call") == string::npos, read_view(name));
  Write("reply.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned count, mode;
static bool done;
constexpr u64 first = 0x100000001ull, second = 0x200000003ull;
struct State { u64 x0=7,x1=0,x2=0,x3=11,x4=0,x5=0,x6=0,x7=0,x30=9; };
State normal_return_of(u64 target, State s, unsigned site) {
  if (mode == 7) {
    if (site != count * 12 || target != (count ? 23u : 11u)) throw 7;
    if (count && (s.x1 != u32(first) || s.x0 != 42)) throw 8;
    s.x0 = count++ ? second : first;
    s.x5 = 42;
    s.x6 = 23;
    return s;
  }
  if (target != 11 || site != (mode < 2 ? count * 12 : mode == 6 ? 0 : 4)) throw 1;
  if (mode == 6) s.x1 = !count;
  if (++count == 2) {
    if (s.x4 != first+1 || s.x5 != 3) throw 2;
    if (mode == 1) throw 3;
    s.x0 = second;
  } else s.x0 = first;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 9 || done) throw 4;
  if (mode == 7) {
    if (count != 2 || s.x2 != second || s.x1 != u32(first)) throw 9;
  } else if (mode < 2) {
    if (count != 2 || s.x6 != second+3 || s.x7 != 7) throw 5;
  } else {
    const u64 input = mode == 6 ? second : mode % 2 ? first : 7;
    if (count != (mode == 6 ? 2 : mode % 2) || s.x4 != input+1 || s.x5 != u32(input)+2) throw 6;
  }
  done = true;
}
void run(State s) {
  unsigned site;
  if (mode < 2) {
)" + replies + R"(
  } else if (mode < 4) {
    s.x1 = mode-2;
)" + bypass + R"(
  } else if (mode < 6) {
    s.x0 = 42;
    s.x1 = mode-4;
)" + merge + R"(
  } else if (mode == 6) {
)" + repeated + R"(
  } else {
)" + handoff + R"(
  }
}
int main() {
  for (mode=0; mode<8; ++mode) {
    count = 0;
    done = false;
    try { run({}); } catch (int error) {
      if (mode != 1 || error != 3 || done || count != 2) return 1;
      continue;
    }
    if (!done || mode == 1) return 2;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "reply.cc", "-o", "reply.o"});
  RunChecked({compiler, "reply.o", "-o", "reply"});
  RunChecked({"./reply"});
  const auto scale = read_view("word_scale");
  Require(scale.find("s.x1 = 24ull * u64(value1);") != string::npos &&
          scale.find("s.x9 = value1;") != string::npos &&
          scale.find("s.x8 = 24ull;") != string::npos, scale);
  const auto narrow = read_view("word_narrow"), reset = read_view("word_reset");
  Require(narrow.find("s.x9 = u32(value1);") != string::npos &&
          narrow.find("s.x1 = (s.x9 << 2);") != string::npos &&
          reset.find("s.x1 = (s.x9 << 2);") != string::npos, narrow + reset);
  Write("word.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
constexpr u64 input = 0xabcdef0180000003ull;
static unsigned mode, step;
static bool fault;
struct State {
  u64 x1=0,x3=7,x6=128,x8=0,x9=0,x30=9;
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool) {
    if (step++ || address != 128 || stack || bits != (mode == 1 ? 64 : 32)) throw 1;
    if (fault) throw 2;
    return bits == 32 ? u32(input) : input;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (step++ != 1 || target != 7 || at != 16 - mode*4 || s.x9 != u32(input) ||
      s.x8 != (mode ? 0 : 24) || s.x1 != u64(u32(input)) * (mode == 0 ? 24 : mode == 1 ? 4 : 0))
    throw 3;
  s.x9 = input;
  return s;
}
void return_to(u64 target, State s) {
  if (step++ != 2 || target != 9 || s.x9 != input || (mode == 2 && s.x1 != input * 4)) throw 4;
}
void run(State s) {
  unsigned site;
  if (!mode) {
)" + scale + R"(
  } else if (mode == 1) {
)" + narrow + R"(
  } else {
)" + reset + R"(
  }
}
int main() {
  for (mode = 0; mode < 3; ++mode) {
    for (unsigned i = 0; i < 2; ++i) {
      step = 0;
      fault = i;
      try { run({}); } catch (int error) {
        if (!fault || error != 2 || step != 1) return 1;
        continue;
      }
      if (step != 3 || fault) return 2;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "word.cc", "-o", "word.o"});
  RunChecked({compiler, "word.o", "-o", "word"});
  RunChecked({"./word"});
  const auto shifted = read_view("masked_shift");
  Require(shifted.find("3u & ~u32(s.x1)") != string::npos &&
          shifted.find("value2 >> (value3 & 31)") != string::npos &&
          shifted.find("s.x2 = value4;") != string::npos, shifted);
  const auto barrier = read_view("shift_barrier");
  Require(barrier.find("s.x8 << (s.x9 & 63)") != string::npos, barrier);
  const auto shared_shift = read_view("shared_shift");
  Require(shared_shift.find("15ull ^ s.x1") != string::npos &&
          shared_shift.find("value2 & s.x2") != string::npos &&
          shared_shift.find("value3 & 63") != string::npos, shared_shift);
  const auto narrowed = read_view("reply_narrow");
  Require(narrowed.find("value2 = u32(x0_after_call1)") != string::npos &&
          narrowed.find("+ 4ull, value2,") != string::npos &&
          narrowed.find("u32(x0_after_call5) + 3u") != string::npos &&
          narrowed.find("+ 16ull, x0_after_call5,") != string::npos, narrowed);
  for (auto name : {"reply_narrow_kill", "reply_narrow_join"}) {
    const auto text = read_view(name);
    Require(text.find("store_le<32>(s.x2, u32(x0_after_call1)") == string::npos &&
            text.find("store_le<32>(s.x2, value3,") == string::npos, text);
  }
  Write("reply_narrow.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step;
static bool stop;
struct State {
  u64 x0=0,x2=100,x3=7,x8=~0ull,x9=~0ull,x30=11,sp=128;
  template<unsigned bits> void store_le(u64 at, u64 value, bool stack, bool tagged) {
    if (stack == tagged || stack != (step > 1)) throw 1;
    if (step == 1 && bits == 32 && at == 204 && value == 42 && x0 == 5 && x8 == 42) {}
    else if (step == 3 && bits == 32 && at == 264 && value == 1 && x9 == 1) {}
    else if (step == 4 && bits == 64 && at == 272 && value == 0x1fffffffeull) {}
    else throw 2;
    ++step;
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (target != 7) throw 3;
  if (step == 0 && site == 0) {
    s.x0 = 0x20000002aull;
    s.x2 = 200;
  } else if (step == 2 && site == 16 && s.x0 == 5 && s.x8 == 42) {
    if (stop) throw 7;
    s.x0 = 0x1fffffffeull;
    s.sp = 256;
  } else throw 4;
  ++step;
  return s;
}
void return_to(u64 target, State s) {
  if (step++ != 5 || target != 11 || s.x0 != 0x1fffffffeull) throw 5;
}
void run(State s) {
  unsigned site;
)" + narrowed + R"(
}
int main() {
  run({});
  if (step != 6) return 1;
  step = 0;
  stop = true;
  try { run({}); }
  catch (int error) { return error != 7 || step != 2; }
  return 2;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "reply_narrow.cc", "-o", "reply_narrow.o"});
  RunChecked({compiler, "reply_narrow.o", "-o", "reply_narrow"});
  RunChecked({"./reply_narrow"});
  const auto stored_reply = read_view("reply_store");
  Require(stored_reply.find("+ 4ull, u32(x0_after_call1)") != string::npos, stored_reply);
  for (auto name : {"reply_store_kill", "reply_store_join"})
    Require(read_view(name).find("x0_after_call") == string::npos, read_view(name));
  const auto increment = read_view("slot_update");
  const auto capture = increment.find("const u32 sp_plus_8_read2 = ");
  const auto intervening = increment.find("store_le", capture);
  const auto sum_site = increment.find("value4 = sp_plus_8_read2 + 1u", intervening);
  Require(capture < intervening && intervening < sum_site &&
          increment.find("s.sp + 8ull, value4,", sum_site) != string::npos, increment);
  Require(read_view("slot_replace").find("sp_plus_8_read2") == string::npos,
          read_view("slot_replace"));
  const auto successor = read_view("slot_cursor");
  Require(successor.find("value3 = s.load_le<64>(sp_plus_0_read2 + 16ull") != string::npos &&
          successor.find("store_le<64>(s.sp, value3,") != string::npos, successor);
  const auto captured_frame = read_view("captured_frame");
  const auto field_declaration = captured_frame.find("GuestField<32> base1_minus_8{value1 - 8ull}");
  const auto field_store = captured_frame.find("base1_minus_8.store_le(s,", field_declaration);
  const auto changed_sp = captured_frame.find("s.sp = s.sp - 16ull", field_store);
  const auto field_read = captured_frame.find("base1_minus_8.load_le(s)", changed_sp);
  const auto frame_call = captured_frame.find("normal_return_of(", field_read);
  Require(field_declaration < field_store && field_store < changed_sp && changed_sp < field_read &&
          field_read < frame_call && frame_call != string::npos &&
          captured_frame.find("base1_minus_8", frame_call) == string::npos, captured_frame);
  Require(read_view("cross_zero").find("base1_minus_4") == string::npos, read_view("cross_zero"));
  Require(read_view("interior").find("base1_minus_8.load_le(s)") != string::npos, read_view("interior"));
  const auto flag_chain = read_view("flag_chain");
  Require(flag_chain.find("value2 = add_carry_flags(s, value1,") != string::npos &&
          flag_chain.find("value2 + value1") != string::npos, flag_chain);
  const auto flag_transfer = read_view("flag_transfer");
  Write("flag_transfer.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step;
struct State {
  u64 x0=~0ull,x1=~0ull,x2=~0ull,x4=7,x8=0,x9=1,x10=0xffffffffu,x11=0,
      x12=0x80000000u,x13=~0ull,x14=~0ull,x15=~0ull,x30=11;
  bool chain=false;
  bool n=false,z=false,c=false,v=false;
};
void sub_flags(State& s, u32 a, u32 b) {
  if (step++ != 0 || a != u32(s.x8) || b != 1) throw 1;
  s.c = a >= b;
}
u32 add_carry_flags(State& s, u32 a, u32 b, bool carry) {
  if (step++ != 1 || carry != (s.x8 != 0)) throw 2;
  if (s.chain ? (a != u32(s.x8 - 1) || b != 0xffffffffu) : (a != 0xffffffffu || b)) throw 2;
  s.c = s.v = true;
  return a + b + carry;
}
void logical_flags(State& s, u32 value) {
  if (step++ != 2 || value != (s.x12 & s.x13)) throw 3;
  s.n = value >> 31;
  s.z = !value;
  s.c = s.v = false;
}
State normal_return_of(u64 target, State s, unsigned site) {
  if (s.chain) {
    const u32 delta = u32(s.x8 - 1);
    const u32 sum = delta + 0xffffffffu + (s.x8 != 0);
    if (target != 7 || site != 16 || step++ != 2 || s.x14 != delta || s.x15 != sum ||
        s.x0 != u32(sum + delta) || s.x1 != 4 || !s.c || !s.v) throw 6;
  } else if (target != 7 || site != 12 || step++ != 3 ||
      s.x0 != u32(s.x8 - 1) || s.x1 != (s.x8 ? 0u : 0xffffffffu) ||
      s.x2 != (s.x12 & s.x13) ||
      s.n != bool(s.x2) || s.z != !s.x2 || s.c || s.v) throw 4;
  s.x0 = 42;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 11 || step++ != (s.chain ? 3u : 4u) || s.x0 != 42) throw 5;
}
void run(State s) {
  unsigned site;
)" + flag_transfer + R"(
}
void run_chain(State s) {
  unsigned site;
)" + flag_chain + R"(
}
int main() {
  State s;
  for (unsigned i = 0; i < 2; ++i) {
    s.x8 = i * 2;
    s.x13 = i ? 0 : ~0ull;
    s.chain = false;
    step = 0;
    run(s);
    if (step != 5) return 1;
    s.chain = true;
    step = 0;
    run_chain(s);
    if (step != 4) return 2;
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "flag_transfer.cc", "-o", "flag_transfer.o"});
  RunChecked({compiler, "flag_transfer.o", "-o", "flag_transfer"});
  RunChecked({"./flag_transfer"});

  const auto frame_copy = read_view("frame_copy");
  Require(frame_copy.find("sp_plus_12_read2") != string::npos &&
          frame_copy.find("sp_plus_12_read5") != string::npos, frame_copy);
  const auto slot_copy = read_view("slot_copy");
  Require(slot_copy.find("sp_plus_12_read2") != string::npos &&
          slot_copy.find("sp_plus_12_read5") != string::npos, slot_copy);
  const auto clobber = read_view("slot_clobber");
  Require(clobber.find("sp_plus_12_read1", clobber.find("normal_return_of(")) == string::npos &&
          clobber.find("s.store_le<32>(s.x4 + 4ull, u32(s.x8)") != string::npos, clobber);
  Write("slot_copy.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step;
static bool fault;
struct State {
  u64 sp=0,x1=99,x2=140,x3=7,x4=256,x8=0,x30=11;
  u32 slot=41;
  bool frame=false;
  template<unsigned bits> u64 load_le(u64 at, bool stack, bool tagged) {
    if (bits != 32 || !stack || tagged || at != 140 || (step != 1 && step != 4)) throw 1;
    if (++step == 5 && fault) throw 7;
    return slot;
  }
  template<unsigned bits> void store_le(u64 at, u64 value, bool stack, bool tagged) {
    if (bits != 32 || stack == tagged || stack != (frame && step != 2)) throw 2;
    if (step == 2 && at == 140 && value == 99 && x8 == 41) slot = value;
    else if (step == 3 && at == (frame ? 132 : 260) && value == 41 && slot == 99) {}
    else if (step == 5 && at == (frame ? 136 : 264) && value == 99 && x8 == 99) {}
    else throw 3;
    ++step;
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (target != 7 || site || step++) throw 4;
  s.sp = 128;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 11 || step++ != 6 || s.x8 != 99) throw 5;
}
void run(State s) {
  unsigned site;
)" + slot_copy + R"(
}
void run_frame(State s) {
  unsigned site;
)" + frame_copy + R"(
}
int main() {
  for (int variant = 0; variant != 2; ++variant) {
    State s;
    s.frame = variant != 0;
    auto copy = s.frame ? run_frame : run;
    step = 0;
    fault = false;
    copy(s);
    if (step != 7) return 1;
    step = 0;
    fault = true;
    try { copy(s); return 2; }
    catch (int error) { if (error != 7 || step != 5) return 3; }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "slot_copy.cc", "-o", "slot_copy.o"});
  RunChecked({compiler, "slot_copy.o", "-o", "slot_copy"});
  RunChecked({"./slot_copy"});
  const auto matching = read_view("matching_views");
  Require(matching.find("struct View_sp_slot_8 {") != string::npos &&
          matching.find("using View_sp_slot_16 = View_sp_slot_8;") != string::npos &&
          matching.find("View_sp_slot_8{sp_plus_8_read3}.field_0.load_le(s)") != string::npos &&
          matching.find("View_sp_slot_16{sp_plus_16_read5}.field_0.store_le(s,") != string::npos &&
          matching.find("View_sp_slot_8{sp_plus_8_read8}.field_4.load_le(s)") != string::npos &&
          matching.find("View_sp_slot_16{sp_plus_16_read10}.field_4.store_le(s,") != string::npos, matching);
  const auto slot_views = read_view("slot_views");
  Require(slot_views.find("struct View_sp_slot_8") != string::npos &&
          slot_views.find("View_sp_slot_8{sp_plus_8_read2}.field_0.store_le(s,") != string::npos &&
          slot_views.find("View_sp_slot_8{sp_plus_8_read5}.field_4.load_le(s)") != string::npos, slot_views);
  Write("reload_layout.cc", R"(
#include "abcd/native/guest_field.h"
using u64 = unsigned long long;
using u32 = unsigned;
static unsigned step;
static bool fault;
struct State {
  u64 sp=128, x0=136, x1=400, x3=7, x8=0, x9=0, x30=17;
  template<unsigned bits> void store_le(u64 at, u64 value, bool stack, bool tagged) {
    if (at != 136 || stack == tagged) throw 1;
    if (step == 0 && stack && bits == 64 && value == 136) { ++step; return; }
    if (step == 2 && tagged && bits == 32 && value == 400) { ++step; return; }
    throw 2;
  }
  template<unsigned bits> u64 load_le(u64 at, bool stack, bool tagged) {
    if (stack == tagged) throw 3;
    if (step == 1 && stack && at == 136 && bits == 64) { ++step; return 136; }
    if (step == 4 && stack && at == 264 && bits == 64) { ++step; return 500; }
    if (step == 5 && tagged && at == 504 && bits == 32 && x9 == 500) {
      ++step;
      if (fault) throw 7;
      return 123;
    }
    throw 4;
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (target != 7 || site != 12 || s.x8 != 136 || step++ != 3) throw 5;
  s.sp = 256;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 17 || step++ != 6 || s.x0 != 123) throw 6;
}
void run(State s) {
  unsigned site;
)" + slot_views + R"(
}
int main() {
  run({});
  if (step != 7) return 1;
  fault = true;
  step = 0;
  try { run({}); } catch (int error) { return error != 7 || step != 6; }
  return 2;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "reload_layout.cc", "-o", "reload_layout.o"});
  RunChecked({compiler, "reload_layout.o", "-o", "reload_layout"});
  RunChecked({"./reload_layout"});
  const auto reply_views = read_view("reply_views");
  Require(reply_views.find("struct View_base_x19_after_call1_") != string::npos &&
          reply_views.find(".field_0.store_le(s,") != string::npos &&
          reply_views.find(".field_4.load_le(s)") != string::npos, reply_views);
  const auto disjoint = read_view("disjoint_replies");
  Require(disjoint.find("struct View_") == string::npos, disjoint);
  const auto overlap_view = read_view("slot_overlap");
  Require(overlap_view.find("View_sp_slot_8") == string::npos, overlap_view);
  const auto transition = read_view("frame_transition");
  Require(transition.find(".field_minus_12.store_le(s,") < transition.find("normal_return_of") &&
          transition.find(".field_minus_12.load_le(s)") != string::npos, transition);
  const auto mixed_frame = read_view("frame_transition_overlap");
  Require(mixed_frame.find("struct FrameSlots") == string::npos, mixed_frame);
  const auto frame_loop = read_view("frame_loop");
  Require(frame_loop.find("FrameSlots{s.x29}.field_minus_8.load_le(s)") != string::npos, frame_loop);
  const auto frame_overlap = read_view("frame_overlap");
  Require(frame_overlap.find("struct FrameSlots") == string::npos, frame_overlap);
  Write("frame_loop.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned reads, calls, returns;
struct State {
  u64 x0=0,x3=7,x8=0,x9=0,x29=256,x30=11;
  template<unsigned bits> u64 load_le(u64 at, bool stack, bool tagged) {
    if (bits != 32 || stack || !tagged || at != (calls ? 504 : 248) || reads >= 4) throw 1;
    return ++reads;
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (target != 7 || site != 8 || reads != 2*calls+2 || s.x8+1 != reads || s.x9 != reads) throw 2;
  s.x0 = ++calls == 1;
  s.x29 = 512;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 11 || calls != 2 || reads != 4 || s.x29 != 512) throw 3;
  ++returns;
}
void run(State s) {
  unsigned site;
)" + frame_loop + R"(
}
int main() { run({}); return returns != 1; }
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "frame_loop.cc", "-o", "frame_loop.o"});
  RunChecked({compiler, "frame_loop.o", "-o", "frame_loop"});
  RunChecked({"./frame_loop"});
  const auto copied = read_view("copy_stack");
  const auto first_copy = copied.find(", sp_plus_12_read2, false, true)");
  const auto second_copy = copied.find(", sp_plus_12_read4, false, true)");
  Require(copied.find("sp_plus_12_read2 = ") < first_copy &&
          first_copy < copied.find("sp_plus_12_read4 = ") &&
          copied.find("sp_plus_12_read4 = ") < second_copy && second_copy != string::npos, copied);
  const auto branch_stack = read_view("branch_stack");
  Require(branch_stack.find("u32 sp_plus_16_read4") != string::npos &&
          branch_stack.find(", sp_plus_16_read4, false, true)") != string::npos, branch_stack);
  const auto replaced_stack = read_view("replace_stack");
  Require(replaced_stack.find("sp_plus_12_read2") == string::npos, replaced_stack);
  const auto dynamic_stack = read_view("dynamic_stack");
  const auto slot_once = read_view("slot_once");
  Require(slot_once.find("sp_slot_12.store_le(s,") < slot_once.find("sp_slot_12.load_le(s)") &&
          slot_once.find("sp_slot_12.load_le(s)") < slot_once.find("at(+8, read_u32(sp_slot_12))") &&
          slot_once.find("at(+8, read_u32(sp_slot_12))") != string::npos, slot_once);
  Require(read_view("saved_only").find("GuestStackSlot") == string::npos, read_view("saved_only"));
  Require(dynamic_stack.find("GuestStackSlot<32> sp_slot_12{12ull}") != string::npos &&
          dynamic_stack.find("sp_slot_12.store_le(s,") != string::npos &&
          dynamic_stack.find("sp_slot_12.load_le(s)") != string::npos, dynamic_stack);
  Require(read_view("overlap_stack").find("GuestStackSlot") == string::npos,
          read_view("overlap_stack"));
  Write("dynamic_stack.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step;
struct State {
  u64 x0=0,x3=7,x4=9,x6=0,x8=10,x30=11,sp=128;
  template<unsigned bits> u64 load_le(u64 at, bool stack, bool tagged) {
    if (!stack && tagged && bits == 32) {
      if (step == 6 && sp == 112 && at == 152) return ++step;
      if (step == 8 && sp == 256 && at == 312) return ++step;
      throw 5;
    }
    if (!stack || tagged || bits != 32 || at != 268 || step < 2) throw 1;
    return ++step;
  }
  template<unsigned bits> void store_le(u64 at, u64 value, bool stack, bool tagged) {
    if (step == 5 && !stack && tagged && bits == 32 && at == 152 && value == 9) {
      ++step;
      return;
    }
    if (!stack || tagged || bits != 32 || at != 140 || value != 9 || step++) throw 2;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (step == 7 && target == 7 && at == 16 && s.x6 == 160 && s.x8 == 7) {
    ++step;
    s.x6 = 320;
    s.sp = 256;
    return s;
  }
  if (step++ != 1 || target != 7 || at != 4) throw 3;
  s.sp = 256;
  return s;
}
void return_to(u64 target, State s) {
  if (step == 9 && s.x4 == 9 && target == 11) {
    ++step;
    return;
  }
  if (step++ != 4 || s.x8 != 3 || s.x4 != 4 || target != 11) throw 4;
}
void run(State s) {
  unsigned site;
)" + dynamic_stack + R"(
}
void run_frame(State s) {
  unsigned site;
)" + captured_frame + R"(
}
int main() { run({}); run_frame({}); return step != 10; }
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "dynamic_stack.cc", "-o", "dynamic_stack.o"});
  RunChecked({compiler, "dynamic_stack.o", "-o", "dynamic_stack"});
  RunChecked({"./dynamic_stack"});
  const auto slot_reply = read_view("slot_reply"), reply_slot = read_view("reply_slot");
  const auto paired = read_view("reply_pair"), reversed = read_view("reply_reverse");
  const auto cursor_load = read_view("reply_cursor_load");
  Require(cursor_load.find("base_x22_after_call1 + 24ull") != string::npos &&
          cursor_load.find("base_x22_after_call1 + 8ull") == string::npos, cursor_load);
  Require(read_view("reply_cursor_kill").find("base_x22_after_call1") == string::npos,
          read_view("reply_cursor_kill"));
  Require(paired.find("u32(x0_after_call1) + u32(x21_after_call1)") != string::npos, paired);
  Require(reversed.find("x19_after_call1 - x0_after_call1") != string::npos, reversed);
  for (auto name : {"reply_replaced", "reply_pair_bypass"})
    Require(read_view(name).find("x19_after_call") == string::npos, read_view(name));
  Require(slot_reply.find("sp_plus_12_read2 + u32(x0_after_call1)") != string::npos, slot_reply);
  Require(reply_slot.find("x0_after_call1 - sp_minus_8_read2") != string::npos, reply_slot);
  Require(read_view("slot_kill").find("_after_call") == string::npos, read_view("slot_kill"));
  Require(read_view("slot_index").find("sp_plus_") == string::npos, read_view("slot_index"));
  const auto stride = read_view("slot_stride"), slot_product = read_view("slot_product");
  Require(stride.find("sp_plus_12_read2") != string::npos &&
          stride.find("sp_plus_12_read5") != string::npos, stride);
  Require(slot_product.find("sp_plus_12_read2") != string::npos, slot_product);
  const auto field_update = read_view("reply_field");
  const auto expression = field_update.find("value3 = value2 ^ u32(x0_after_call1)");
  const auto field_write = field_update.find("store_le", expression);
  Require(expression < field_write && field_update.find("value3", field_write) != string::npos,
          field_update);
  const auto difference = read_view("reply_reverse_field");
  Require(difference.find("x0_after_call1 - value2") != string::npos, difference);
  for (auto name : {"reply_field_kill", "reply_field_join"})
    Require(read_view(name).find("x0_after_call") == string::npos, read_view(name));
  const auto combined = read_view("combine_reads");
  const auto first_read = combined.find("const u32 value2 = ");
  const auto write = combined.find("store_le", first_read);
  const auto second_read = combined.find("const u32 value4 = ", write);
  Require(first_read < write && write < second_read &&
          combined.find("value2 + value4", second_read) != string::npos, combined);
  const auto replaced_read = read_view("replace_read");
  Require(replaced_read.find("const u32 value2 = ") == string::npos, replaced_read);
  for (const auto* name : {"stride_overwrite", "stride_join"})
    Require(read_view(name).find("sp_plus_12_read2") == string::npos, read_view(name));
  Write("stride.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
unsigned step, fault;
struct State {
  u64 x3=9,x4=0,x5=100,x6=7,x7=268,x8=0,x30=1,sp=128;
  u32 length=3;
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool) {
    if (!stack || address != 268 || bits != 32 || (step != 1 && step != 3)) throw 1;
    if (step == fault) throw 2;
    ++step;
    return length;
  }
  template<unsigned bits> void store_le(u64 address, u64 value, bool stack, bool) {
    if (step != 2 || stack || address != 268 || bits != 32 || x4 != 112 || x8 != 3) throw 3;
    length=value;
    ++step;
  }
};
State normal_return_of(u64 target, State s, unsigned pc) {
  if (step++ || pc || target != 9) throw 4;
  s.sp=256;
  return s;
}
void return_to(u64 target, State s) {
  if (step++ != 4 || target != 1 || s.x4 != 56 || s.x8 != 7) throw 5;
}
void run(State s) {
  unsigned site;
)" + stride + R"(
}
int main() {
  for (fault=1;fault<=5;fault+=2) {
    step=0;
    try { run({}); if (fault != 5 || step != 5) return 1; }
    catch (int error) { if (error != 2 || fault != step) return 2; }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "stride.cc", "-o", "stride.o"});
  RunChecked({compiler, "stride.o", "-o", "stride"});
  RunChecked({"./stride"});
  Write("slot_reply.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step;
static bool fault;
struct State {
  u64 x0=0,x3=7,x4=9,x8=10,x30=11,sp=128,x21=8;
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool) {
    if (step != 1 || !stack || bits != 32 || address != 268 || x0 != 0x100000003ull) throw 1;
    ++step;
    if (fault) throw 2;
    return 0xffffffffu;
  }
  template<unsigned bits> void store_le(u64 address, u64 value, bool stack, bool) {
    if (step != 2 || !stack || bits != 32 || address != 268 || value != 2 ||
        x4 != 2 || x8 != 0xffffffffu) throw 3;
    ++step;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (step || at || target != 7 || s.sp != 128) throw 4;
  ++step;
  s.sp = 256;
  s.x0 = 0x100000003ull;
  s.x21 = 0x1ffffffffull;
  return s;
}
void return_to(u64 target, State s) {
  if (step == 1 && target == 11 && s.x0 == 0x100000003ull && s.x21 == 2) {
    ++step;
    return;
  }
  if (step != 3 || target != 11 || s.x0 != 0x100000003ull) throw 5;
  ++step;
}
void run(State s) {
  unsigned site;
)" + slot_reply + R"(
}
void run_pair(State s) {
  unsigned site;
)" + paired + R"(
}
int main() {
  run_pair({});
  if (step != 2) return 8;
  step = 0;
  run({});
  if (step != 4) return 6;
  step = 0;
  fault = true;
  try { run({}); } catch (int error) { return error != 2 || step != 2; }
  return 7;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "slot_reply.cc", "-o", "slot_reply.o"});
  RunChecked({compiler, "slot_reply.o", "-o", "slot_reply"});
  RunChecked({"./slot_reply"});
  const auto targets = read_view("reload_target");
  Require(targets.find("const u64 target_from_load_0_at_4 = sp_plus_16_read1;") != string::npos &&
          targets.find("normal_return_of(target_from_load_0_at_4,") != string::npos &&
          targets.find("const u64 target_from_load_8_at_12 = sp_plus_16_read3;") != string::npos &&
          targets.find("normal_return_of(target_from_load_8_at_12,") != string::npos, targets);
  const auto link_target = read_view("link_target"), reply_target = read_view("reply_target");
  Require(link_target.find("const u64 target_from_load_0_at_4 = sp_plus_8_read1;") != string::npos &&
          link_target.find("normal_return_of(target_from_load_0_at_4,") != string::npos, link_target);
  Require(reply_target.find("normal_return_of(x0_after_call") != string::npos, reply_target);
  for (auto name : {"lost_target", "narrow_target"}) {
    const auto view = read_view(name);
    Require(view.find("normal_return_of(s.x8,") != string::npos, view);
  }
  Write("targets.cc", R"(
using u64 = unsigned long long;
static unsigned step;
struct State {
  u64 x8=0,x30=9,sp=128;
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool) {
    if (bits != 64 || !stack || (step != 0 && step != 2) ||
        address != (step ? 272 : 144) || (step && x8 != 99)) throw 1;
    return ++step == 1 ? 100 : 200;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if ((step != 1 && step != 3) || at != step * 4 ||
      target != (step == 1 ? 100 : 200) || s.x8 != target) throw 2;
  ++step;
  s.x8 = 99;
  s.sp = 256;
  return s;
}
void return_to(u64 target, State s) {
  if (step != 4 || target != 9 || s.x8 != 99) throw 3;
  ++step;
}
void run(State s) {
  unsigned site;
)" + targets + R"(
}
int main() { run({}); return step != 5; }
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "targets.cc", "-o", "targets.o"});
  RunChecked({compiler, "targets.o", "-o", "targets"});
  RunChecked({"./targets"});
  const auto record = read_view("entry_record");
  Require(record.find("const EntryRecord1 object1{s.x1};") != string::npos &&
          record.find("object1.field_4.load_le(s)") != string::npos &&
          record.find("object1.field_8.store_le(s,") != string::npos &&
          record.find("object1.field_8.load_le(s)") != string::npos &&
          record.find("s.load_le<32>(s.x1 + 4ull") != string::npos, record);
  for (auto name : {"copy_record", "loop_record"}) {
    const auto view = read_view(name);
    Require(view.find("object1.field_4.load_le(s)") != string::npos &&
            view.find("object1.field_8.store_le(s,") != string::npos &&
            view.find("object1.field_8.load_le(s)") == string::npos, view);
  }
  for (auto name : {"overlap_record", "single_field", "changed_record", "narrow_record", "mixed_record"}) {
    const auto view = read_view(name);
    Require(view.find("EntryRecord") == string::npos, view);
  }
  const auto signed_record = read_view("signed_record");
  Require(signed_record.find("object1.field_3.load_signed_le<64>(s)") != string::npos, signed_record);
  Write("entry_record.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step;
static bool fault;
struct State {
  u64 x0=0,x1=128,x2=0,x3=7,x4=0,x30=9;
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool tagged) {
    if (stack || !tagged || bits != 32) throw 1;
    if (step == 0 && address == 132) { ++step; return 13; }
    if (step == 2 && address == 136) { ++step; return 17; }
    if (step == 4 && address == 260) { ++step; return 23; }
    throw 2;
  }
  template<unsigned bits> void store_le(u64 address, u64 data, bool stack, bool tagged) {
    if (step != 1 || bits != 32 || stack || !tagged || address != 136 || data != 13 || x0 != 13)
      throw 3;
    ++step;
    if (fault) throw 4;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (target != 7 || step != 3 || at != 12 || s.x2 != 17) throw 5;
  ++step;
  s.x1 = 256;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 9 || step != 5 || s.x4 != 23) throw 6;
  ++step;
}
void run(State s) {
  unsigned site;
)" + record + R"(
}
int main() {
  run({});
  if (step != 6) return 1;
  step = 0;
  fault = true;
  try { run({}); } catch (int error) { return error != 4 || step != 2; }
  return 2;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "entry_record.cc", "-o", "entry_record.o"});
  RunChecked({compiler, "entry_record.o", "-o", "entry_record"});
  RunChecked({"./entry_record"});
  const auto entry_index = read_view("entry_index");
  Require(entry_index.find("const u64 entry_index1 = s.x1;") != string::npos &&
          entry_index.find("elements1[u32(entry_index1)].load_le(s)") != string::npos &&
          entry_index.find("elements1[s.x2].store_le(s, u32(entry_index1))") != string::npos &&
          entry_index.find("s.x1 = ") < entry_index.find("normal_return_of("), entry_index);
  const auto branch = read_view("index_branch");
  Require(branch.find("elements1[u32(entry_index1)].load_le(s)") != string::npos &&
          branch.find("elements1[u32(entry_index1)].store_le(s,") != string::npos, branch);
  const auto index_loop = read_view("index_loop");
  Require(index_loop.find("elements1[u32(entry_index1)]") != string::npos &&
          index_loop.find("elements3[u32(entry_index1)]") != string::npos, index_loop);
  for (const auto name : {"index_join", "index_call"}) {
    const auto view = read_view(name);
    Require(view.find("entry_index1") == string::npos &&
            view.find("].store_le(") != string::npos, view);
  }
  const auto array = read_view("array_reply");
  Require(array.find("GuestArray<32> elements2{x6_plus_8_read2}") != string::npos &&
          array.find("elements2[u32(s.x1)].load_le(s)") != string::npos &&
          array.find("elements2[s.x2].store_le(s,") != string::npos, array);
  const auto signed_array = read_view("array_signed");
  Require(signed_array.find("].load_signed_le<64>(s)") != string::npos, signed_array);
  for (auto name : {"array_unscaled", "array_kill"}) {
    const auto view = read_view(name);
    Require(view.find("GuestArray") == string::npos, view);
  }
  Write("array_reply.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step;
static bool entry_case, called;
struct State {
  u64 x0=0,x1=0,x2=0,x3=7,x6=0,x8=0,x30=9;
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool tagged) {
    if (stack || !tagged) throw 1;
    if (step == 1 && bits == 64 && address == 136) { ++step; return 256; }
    if (step == 2 && bits == 32 && address == 268 && x8 == 256) { ++step; return 11; }
    throw 2;
  }
  template<unsigned bits> void store_le(u64 address, u64 value, bool stack, bool tagged) {
    if (step != 3 || bits != 32 || address != 252 || value != (entry_case ? 3u : 11u) || x0 != 11 || stack || !tagged)
      throw 3;
    ++step;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (entry_case && at == 16 && target == 7 && step == 4 && s.x1 == 11 && s.x0 == 11) {
    called = true;
    return s;
  }
  if (target != 7 || step || at) throw 4;
  ++step;
  s.x1 = (1ull << 36) + 3;
  s.x2 = ~0ull;
  s.x6 = 128;
  return s;
}
void return_to(u64 target, State) {
  if (target != 9 || step != 4) throw 5;
  ++step;
}
void run(State s) {
  unsigned site;
)" + array + R"(
}
void run_entry(State s) {
  unsigned site;
)" + entry_index + R"(
}
int main() {
  run({});
  if (step != 5) return 1;
  entry_case = true;
  step = 1;
  State initial;
  initial.x1 = (1ull << 36) + 3;
  initial.x2 = ~0ull;
  initial.x6 = 128;
  run_entry(initial);
  return step != 5 || !called;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "array_reply.cc", "-o", "array_reply.o"});
  RunChecked({compiler, "array_reply.o", "-o", "array_reply"});
  RunChecked({"./array_reply"});
  const auto field = read_view("field_base");
  Require(field.find("GuestAddressField entry6_field_minus_8{s.x6 - 8ull}") != string::npos &&
          field.find("x6_minus_8_read1 = entry6_field_minus_8.load_le(s)") != string::npos &&
          field.find("x6_minus_8_read4 = s.load_le<64>(s.x6 - 8ull") != string::npos, field);
  Require(field.find("s.load_le<32>(x6_minus_8_read1 + 4ull") != string::npos &&
          field.find("s.store_le<32>(x6_minus_8_read4 + 4ull") != string::npos, field);
  const auto field_target = read_view("field_target");
  const auto field_target_capture = field_target.find("const u64 target_from_load_0_at_4 = x8_plus_16_read1;");
  const auto field_invoke = field_target.find("normal_return_of(target_from_load_0_at_4, s, site=+4)");
  const auto read_target = field_target.find("s.load_le<64>(");
  Require(read_target < field_target_capture && field_target_capture < field_invoke && field_invoke != string::npos &&
          field_target.find("s.load_le<64>(", read_target + 1) == string::npos, field_target);
  for (auto name : {"field_kill", "field_join"}) {
    const auto view = read_view(name);
    Require(view.find("_plus_8_read") == string::npos, view);
  }
  const auto reload = read_view("reload_base");
  const auto updates = read_view("reload_update");
  for (const auto* token : {"read1_field_4.load_le(s)", "read1_field_4.store_le(s,",
                            "read6_field_4.load_le(s)", "read6_field_4.store_le(s,"})
    Require(updates.find(token) != string::npos, updates);
  for (const auto* name : {"reload_overlap", "reload_mixed", "reload_base", "lost_base"})
    Require(read_view(name).find("read1_field_") == string::npos, read_view(name));
  const auto members = read_view("reload_members");
  Require(members.find("read1_field_4.store_le") != string::npos &&
          members.find("read1_field_0.store_le") != string::npos, members);
  Write("loaded_fields.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step, fault;
static void event(unsigned expected) {
  if (++step != expected) throw 1;
  if (fault == step) throw 2;
}
struct State {
  u64 sp=128, x0=0, x3=19, x8=0, x30=23;
  template<unsigned bits> u64 load_le(u64 at, bool stack, bool tagged) {
    if (bits == 64 && stack && !tagged && at == 136) {
      event(step == 0 ? 1 : 5);
      return step == 1 ? 132 : 768;
    }
    if (bits != 32 || stack || !tagged || at != x8 + 4) throw 3;
    event(at == 136 ? 2 : 6);
    return step == 2 ? 7 : 11;
  }
  template<unsigned bits> void store_le(u64 at, u64 value, bool stack, bool tagged) {
    if (bits != 32 || stack || !tagged || at != x8 + 4 ||
        value != x0 || value != (at == 136 ? 8 : 13)) throw 4;
    event(at == 136 ? 3 : 7);
  }
};
State normal_return_of(u64 target, State s, unsigned site) {
  if (target != 19 || site != 16 || s.x0 != 8 || s.x8 != 132) throw 5;
  event(4);
  s.x8 = 99;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 23 || s.x0 != 13 || s.x8 != 768) throw 6;
  event(8);
}
void run(State s) {
  unsigned site;
)" + updates + R"(
}
int main() {
  for (fault = 0; fault <= 7; ++fault) {
    step = 0;
    try {
      run({});
      if (fault || step != 8) return 1;
    } catch (int code) {
      if (code != 2 || step != fault) return 2;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "loaded_fields.cc", "-o", "loaded_fields.o"});
  RunChecked({compiler, "loaded_fields.o", "-o", "loaded_fields"});
  RunChecked({"./loaded_fields"});
  Require(reload.find("const u64 sp_plus_8_read1 = s.load_le<64>") != string::npos &&
          reload.find("s.load_le<32>(sp_plus_8_read1 + 4ull") != string::npos &&
          reload.find("const u64 sp_plus_8_read4 = s.load_le<64>") != string::npos &&
          reload.find("s.store_le<32>(sp_plus_8_read4 + 4ull") != string::npos, reload);
  Write("reload.cc", R"(
#include "abcd/native/guest_field.h"
using u32 = unsigned;
using u64 = unsigned long long;
static unsigned step, mode;
struct State {
  u64 x0=0,x3=7,x6=144,x8=0,x30=9,sp=128;
  template<unsigned bits> u64 load_le(u64 address, bool stack, bool) {
    if (step == 0 && bits == 64 && stack == (mode < 3) && address == 136) { ++step; return 256; }
    if (step == 1 && bits == 32 && !stack && x8 == 256 && address == 260) { ++step; return 5; }
    if (step == 3 && bits == 64 && stack == (mode < 3) && address == (mode % 3 ? 520 : 136) && x8 == 99) {
      ++step;
      if (mode % 3 == 2) throw 2;
      return 768;
    }
    throw 1;
  }
  template<unsigned bits> void store_le(u64 address, u64 value, bool stack, bool) {
    if (step != 4 || bits != 32 || stack || address != 772 || x8 != 768 || value != 11) throw 3;
    ++step;
  }
};
State normal_return_of(u64 target, State s, unsigned at) {
  if (step != 2 || at != 8 || target != 7 || s.x8 != 256 || s.x0 != 5) throw 4;
  ++step;
  if (mode % 3) { s.sp = 512; s.x6 = 528; }
  s.x8 = 99;
  s.x0 = 11;
  return s;
}
void return_to(u64 target, State s) {
  if (step != 5 || target != 9 || s.x8 != 768) throw 5;
  ++step;
}
void run(State s) {
  unsigned site;
)" + reload + R"(
}
void run_field(State s) {
  unsigned site;
)" + field + R"(
}
int main() {
  for (mode = 0; mode != 6; ++mode) {
    step = 0;
    try { (mode < 3 ? run : run_field)({}); }
    catch (int error) {
      if (mode % 3 != 2 || error != 2 || step != 4) return 1;
      continue;
    }
    if (step != 6 || mode % 3 == 2) return 6;
  }
  return 0;
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "reload.cc", "-o", "reload.o"});
  RunChecked({compiler, "reload.o", "-o", "reload"});
  RunChecked({"./reload"});
  for (const auto* name : {"lost_base", "narrow_base"}) {
    const auto lost = read_view(name);
    Require(lost.find("sp_plus_") == string::npos &&
            lost.find("s.load_le<32>(s.x8 + 4ull") != string::npos, lost);
  }
  Require(moves.find("s.x1 = u32(s.x0);") != string::npos &&
          moves.find("s.x2 = s.x0;") != string::npos &&
          moves.find("s.x0 = u32(s.x0);") != string::npos &&
          moves.find("u32(u32(") == string::npos, moves);
  Require(after.find("u32(s.x1) < u32(s.x2)") != string::npos &&
          after.find("sub_flags(") != string::npos && before.find("!s.c") != string::npos &&
          before.find("u32(s.x1) < u32(s.x2)") == string::npos, after + before);
  const auto& suffix = rows.at("unchecked_suffix");
  const auto& signed_suffix = rows.at("signed_suffix").at("semantic_verification");
  Require(signed_suffix.at("call_boundary").contains("terminal_fault_relation") &&
          signed_suffix.at("strict") == false, signed_suffix.dump());
  const auto& checked = rows.at("checked_suffix").at("semantic_verification");
  Require(checked.at("call_boundary").contains("adapter_relation") &&
          checked.at("strict") == false, checked.dump());
  const auto& boundary = suffix.at("semantic_verification").at("call_boundary");
  Require(boundary.at("resume_proof") == "unverified" && !boundary.contains("reply_relation") &&
          !boundary.contains("modular_relation"),
          boundary.dump());
  Require(suffix.contains("open_adapter") && suffix.contains("reading") &&
          boundary.at("normal_paths").at("requests") == 1 &&
          boundary.at("normal_paths").at("matched_steps") == 1 &&
          !boundary.contains("adapter_relation") && !boundary.contains("terminal_fault_relation") &&
          boundary.at("completion_relation") == "unverified",
          suffix.dump());
  const auto& row = rows.at("observer");
  Require(row.at("recovery_level") == "conservative" && !row.contains("source"), row.dump());
  const auto& summary = row.at("call_summary");
  Require(summary.at("calls").size() == 1 &&
          summary.at("calls").at(0).at("target_register") == 3 &&
          summary.at("calls").at(0).at("target_source") == "indirect" &&
          summary.at("calls").at(0).at("transfer_resolution") == "unknown" &&
          summary.at("has_return_site") == true &&
          row.at("semantic_verification").at("strict") == false &&
          row.at("semantic_verification").at("refusal") == "unproven_register_target",
          row.dump());
  const auto text = Read(fs::path("locals-out") / row.at("reading").at("path").get<string>());
  Require(text.find("const u64 callback_from_x3_at_28 = s.x3;") != string::npos &&
          text.find("normal_return_of(callback_from_x3_at_28,") != string::npos &&
          text.find("s.x10 = u32(u32(s.x9)") == string::npos, text);
  // Supply arbitrary pre/post states for the two opaque pseudocode operators.
  // Even a callee-saved register has no identity across an unproved call.
  Write("observer.cc", R"(
using u32 = unsigned;
using u64 = unsigned long long;
struct State { u64 x0, x1, x2, x3, x9, x10, x19, x30; };
static unsigned expected;
static bool returned;
State normal_return_of(u64 target, State s, unsigned at) {
  if (at != 28 || target != 777 || s.x19 != expected || s.x9 != expected ||
      s.x10 != 0 || s.x30 != 123) throw 1;
  if (s.x2 == 2) throw 2;
  s.x9 = 0xfffffffeu;
  s.x19 = 0x100000004ull;
  s.x30 = 456;
  return s;
}
void return_to(u64 target, State s) {
  if (target != 456 || s.x0 != 3 || s.x9 || s.x19 != 0x100000004ull) throw 3;
  returned = true;
}
void observe(State s) {
  unsigned site;
)" + text + R"(
}
int main() {
  for (unsigned i = 0; i != 3; ++i) {
    returned = false;
    expected = 0xffffffffu + 3u + 17u + 5u + (i ? 7u : 0u);
    try {
      observe({~0ull, 17, i, 777, 0, 1, 2, 123});
      if (!returned || i == 2) return 4;
    } catch (int code) {
      if (code != 2 || i != 2 || returned) return 5;
    }
  }
}
)");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "observer.cc", "-o", "observer.o"});
  RunChecked({compiler, "observer.o", "-o", "observer"});
  RunChecked({"./observer"});
}

void ExecuteRegion(const string& compiler, const string& body) {
  Write("region.cc", R"cpp(
#include <cstdint>
#include <initializer_list>
using u64 = std::uint64_t;
struct State {
  u64 x0, x1, x2 = 31, x3 = 42, x4 = 100, x30 = 55;
  unsigned stop = 0;
  u64 stored = 0;
  template<unsigned bits> void store_le(u64 address, u64 value, bool, bool) {
    static_assert(bits == 64);
    stored = address + value;
  }
  void incomplete_before(unsigned offset) { stop = offset; }
};
void run(State& s) {
)cpp" + body + R"cpp(
}
int main() {
  for (u64 input : {0ull, 1ull, 1ull << 32}) {
    State state{~u64{1}, input};
    run(state);
    if (state.x0 != 7 || state.x30 != 55 ||
        state.stop != (input ? 8 : 24) || state.stored != (input ? 0 : 142))
      return 1;
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "region.cc", "-o", "region.o"});
  RunChecked({compiler, "region.o", "-o", "execute-region"});
  RunChecked({"./execute-region"});
}

void SupervisorRegions(const string& cli, const string& compiler) {
  Assemble("service", Function("split_service", "mov w8,#215\nsvc #0\ncbnz x0,1f\nret\n"
                                               "1: mov x0,#7\nmov w8,#94\nsvc #0") +
                      Function("pending", "mov x8,#222\nsvc #0") +
                      Function("opaque", "mov x8,#93\nsvc #3") +
                      Function("mixed", "mov x8,#93\ncbz x1,1f\nmov x8,#94\n1: svc #0") +
                      Function("overwritten", "mov x8,#215\nsvc #0\nsvc #0") +
                      Function("empty_stop", "svc #0"));
  RunChecked({"aarch64-linux-gnu-ld", "-e", "split_service", "service.o", "-o", "service"});
  Entries rows;
  for (const auto& item : Export(cli, "service", "services", 3, "linux-arm64")) {
    Require(item.at("refused") == "fallthrough_outside" && !item.contains("source") &&
            !item.contains("mapping_requests"), item.dump());
    rows.emplace(item.at("symbol").get<string>(), item);
  }
  Require(!rows.at("empty_stop").contains("entry_region"), "empty prefix");
  const auto region = [&](const string& name) -> const Json& { return rows.at(name).at("entry_region"); };
  for (const auto* name : {"opaque", "mixed", "overwritten"})
    Require(!region(name).at("transfers").at(0).contains("service_number"), name);
  Require(region("opaque").at("transfers").at(0).at("immediate") == 3, "immediate lost");
  Require(!region("pending").contains("mapping_requests") &&
          region("pending").at("transfers").at(0).at("service_number") == 222,
          "unexecuted mapping");
  const auto& split = region("split_service");
  const auto& stop = split.at("transfers").at(0);
  Require(stop.at("kind") == "supervisor_call" && stop.at("service_number") == 94 &&
          stop.at("byte_offset") == 24 && split.at("instructions") == 6 &&
          split.at("mapping_requests").size() == 1 &&
          split.at("mapping_requests").at(0).at("action") == "unmap" &&
          split.at("mapping_requests").at(0).at("on_normal_return") == "succeeded", split.dump());
  Require(!region("overwritten").at("mapping_requests").at(0).contains("on_normal_return"),
          "no ordinary return");
  const auto body = Read(fs::path("services") / split.at("path").get<string>());
  Write("service.cc", R"cpp(
#include <cstdint>
using u32 = std::uint32_t;
using u64 = std::uint64_t;
struct State {
  u64 x0 = 4096, x1 = 8192, x8 = 0, result = 0;
  unsigned calls = 0, stop = 0;
  void supervisor_call(unsigned imm) {
    if (imm || x8 != 215 || x0 != 4096 || x1 != 8192) throw 1;
    ++calls;
    x0 = result;
  }
  void incomplete_before(unsigned offset) { stop = offset; }
};
void run(State& s) {
)cpp" + body + R"cpp(
}
int main() {
  State success, error;
  error.result = ~u64{0};
  run(success);
  run(error);
  return success.calls != 1 || success.stop || success.x0 || success.x8 != 215 ||
         error.calls != 1 || error.stop != 24 || error.x0 != 7 || error.x8 != 94;
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "service.cc", "-o", "service-host.o"});
  RunChecked({compiler, "service-host.o", "-o", "execute-service"});
  RunChecked({"./execute-service"});
}

void OverlappingEntryWindows(const string& cli) {
  for (bool big : {false, true}) {
    const string stem = big ? "overlap_be" : "overlap_le";
    // A chain of oversized symbol declarations. Distinct windows contain
    // a direct transfer, an indirect transfer and unsafe boundary cases.
    Assemble(stem, Function("first", "add x0,x0,#7\nsub x1,x1,#3\nb .Ldest") +
                   ".size first,20\n" +
                   Function("second", "mov x9,x2\nbr x9") + ".size second,12\n" +
                   Function("falls", "add x4,x4,#1") + ".size falls,12\n" +
                   Function("cross", "cbz x4,.Ldest\nbr x5") + ".size cross,12\n" +
                   Function("data", "mov x1,x0\n.word 0xd61f0020") + ".size data,12\n" +
                   Function("bare", "br x6") + ".size bare,8\n" +
                   Function("last", "mov x9,x3\nbr x9") +
                   Function("dest", ".Ldest: ret"), big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                stem + ".o", "-o", stem + ".so"});
    const auto rows = PartialExport(cli, stem + ".so", stem + "-out");
    Require(rows.at("dest").contains("source"), "disjoint neighbor lost");
    for (const auto* name : {"first", "second", "falls", "cross", "data", "bare", "last"}) {
      const auto& row = rows.at(name);
      Require(row.at("refused") == "overlapping_functions" && row.at("size") == 0 &&
              !row.contains("source") && !row.contains("open_adapter") &&
              !row.contains("call_summary"), row.dump());
    }
    for (const auto* name : {"falls", "cross", "data", "bare"})
      Require(!rows.at(name).contains("entry_region"), rows.at(name).dump());
    for (const auto* name : {"first", "second", "last"}) {
      const auto& row = rows.at(name);
      const auto& part = row.at("entry_region");
      const auto& stop = part.at("transfers").at(0);
      Require(row.at("recovery_level") == "partial" && part.at("scope") == "entry_window" &&
              stop.at("kind") == "jump" && part.at("transfers").size() == 1, row.dump());
      const auto body = Read(fs::path(stem + "-out") / part.at("path").get<string>());
      const string boundary = string(name) == "first"
          ? "// +8 jump to linked VA " + rows.at("dest").at("va").dump()
          : "// +4 jump via register 9";
      Require(body.find(boundary + "\n") != string::npos, body);
      if (string(name) == "first")
        Require(stop.at("byte_offset") == 8 && stop.at("target_va") == rows.at("dest").at("va"),
                row.dump());
      else
        Require(stop.at("byte_offset") == 4 && stop.at("target_register") == 9 &&
                stop.at("target_entry_register") == (string(name) == "second" ? 2 : 3), row.dump());
    }
    for (const auto& row : Export(cli, stem + ".o", stem + "-rel", 3))
      Require(!row.contains("entry_region"), "unlinked range projected");

    const auto frame = stem + "_frames";
    Assemble(frame, Function("wrapper", "b .Laccept") + ".size wrapper,52\n"
                    ".cfi_startproc\nadd x0,x0,#7\nadrp x1,.Lpage\nret\n.cfi_endproc\n"
                    ".cfi_startproc\nb .Laccept\n.cfi_endproc\n"
                    ".cfi_startproc\nmov x1,x0\nnop\n.cfi_endproc\n"
                    ".cfi_startproc\nsvc #0\nret\n.cfi_endproc\n"
                    ".cfi_startproc\nsvc #37\nret\n.cfi_endproc\n"
                    ".cfi_startproc\nhvc #1\nret\n.cfi_endproc\n" +
                    Function("accept", ".Laccept: ret") +
                    ".section .rodata\n.balign 4096\n.Lpage: .quad 0\n", big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                frame + ".o", "-o", frame + ".so"});
    const auto windows = Export(cli, frame + ".so", frame + "-out", 3);
    Require(windows.size() == 8 && windows.back().contains("source"), windows.dump());
    for (unsigned i = 0; i + 1 < windows.size(); ++i) {
      const auto& row = windows.at(i);
      Require(row.at("refused") == "overlapping_functions" && !row.contains("source") &&
              !row.contains("call_summary") && !row.contains("open_adapter") &&
              !row.contains("entry_region"), row.dump());
      if (i == 3) {
        Require(!row.contains("reading"), "fallthrough crossed frame boundary");
        continue;
      }
      const auto& reading = row.at("reading");
      const auto& window = reading.at("entry_window");
      const auto body = Read(fs::path(frame + "-out") / reading.at("path").get<string>());
      Require(row.at("recovery_level") == "partial" && reading.at("calls").empty() &&
              !reading.at("executable").get<bool>(), row.dump());
      if (i >= 4) {
        const auto& boundary = reading.at("environment_boundary");
        Require(boundary.at("state") == "unconstrained" &&
                boundary.at("resume") == "next_instruction_only" &&
                boundary.at("on_other_completion") == "stop", row.dump());
        const auto request = body.find(i == 6 ? "normal_resume_of(hypervisor_call" :
                                               "normal_resume_of(supervisor_call");
        const auto resume = body.find("return_to(");
        Require(request < resume && resume != string::npos, body);
        continue;
      }
      Require(!reading.contains("environment_boundary"), row.dump());
      if (i == 1)
        Require(window.at("bytes") == 12 && body.find("return_to(") != string::npos &&
                body.find("s.function_address(1)") != string::npos &&
                !window.contains("target_va"), body);
      else
        Require(window.at("target_va") == windows.back().at("va") &&
                window.at("bytes") == 4 && body.find("transfer_to(image_address(") != string::npos &&
                body.find("tail_transfer(") == string::npos, body);
    }
  }
}

void ReturningStateLeaves(const string& cli, const string& compiler) {
  Assemble("leaves", Function("loaded_link", "ldr x19,[x0]\nmov x30,x19\nret") +
                     Function("saved_service", "mov x19,x0\nsvc #7\nret") +
                     Function("platform_write", "mov w18,w0\nret") +
                     Function("ordinary_leaf", "add x0,x0,#1\nret"));
  RunChecked({"aarch64-linux-gnu-ld","-e","loaded_link","leaves.o","-o","leaves"});
  RunChecked({"aarch64-linux-gnu-ld","-shared","leaves.o","-o","leaves.so"});
  for (bool loaded : {false, true}) {
    const string dir = loaded ? "leaves-loaded" : "leaves-fixed";
    const auto rows = PartialExport(cli,loaded ? "leaves.so" : "leaves",dir);
    const auto manifest = Json::parse(Read(fs::path(dir)/"manifest.json"));
    Require(manifest.contains("loaded_dispatch")==loaded && !manifest.contains("open_dispatch"),dir);
    const auto& ordinary = rows.at("ordinary_leaf");
    Require(ordinary.contains("source") && !ordinary.at("semantic_verification").contains("state_leaf"),
            ordinary.dump());
    string code = "using u64=unsigned long long; using u32=unsigned;\n";
    code += string("constexpr u64 bias=") + (loaded ? "0x300000000ull" : "0") + ";\n";
    code += R"(
struct State {
  unsigned mode;
  u64 x0=0x100000008ull,x18=11,x19=13,x30=17;
  template<unsigned bits> u64 load_le(u64 at,bool stack,bool tagged) {
    static_assert(bits==64);
    if (at!=x0 || stack || !tagged) throw 1;
    if (mode==1) throw 2;
    return 0x8000000000000004ull;
  }
};
struct Env {
  u64 base;
  unsigned queries=0,sites=0,services=0,returns=0,redirects=0;
  u64 image_load_bias() { ++queries; return bias; }
  void observe_memory_site(u64 pc,unsigned count) {
    if (++sites!=1 || pc!=base || count!=1) throw 3;
  }
  struct Reply { bool resumed; u64 destination; };
  Reply supervisor_with_resume(State& s,u64 pc,unsigned immediate) {
    if (++services!=1 || pc!=base+4 || immediate!=7 || s.x19!=s.x0) throw 4;
    s.x30=91;
    return {s.mode!=3,s.mode==4 ? 99 : pc+4};
  }
  void redirect(State&,u64 pc,u64 target) {
    if (++redirects!=1 || pc!=base+4 || target!=99) throw 5;
  }
  void return_to(State& s,u64 target) {
    if (++returns!=1 || target!=s.x30 || target!=(s.mode==0 ? 0x8000000000000004ull :
                                                 s.mode==2 ? 91 : 17)) throw 6;
  }
};
)";
    for (const string name : {"loaded_link","saved_service","platform_write"}) {
      const auto& row = rows.at(name);
      const auto& proof = row.at("semantic_verification").at("state_leaf");
      Require(row.contains("refused") && !row.contains("source") && !row.contains("open_adapter") &&
              !row.at("semantic_verification").contains("call_boundary") &&
              !proof.at("global_dispatch").get<bool>() && proof.at("requests")==0 &&
              proof.at("tails")==0 && proof.at("return_sites")==1 &&
              proof.at("ordered_memory_steps")==int(name=="loaded_link") &&
              proof.value("supervisor_sites",0)==int(name=="saved_service") &&
              proof.contains("binding")==loaded && std::ranges::count(proof.at("requires"),"return_to")==1,
              row.dump());
      code += "constexpr u64 " + name + "_va=bias+" + row.at("va").dump() + "ull;\n";
      code += "void " + name + "(State& s,Env& env){\n" +
              Read(fs::path(dir)/proof.at("path").get<string>()) + "}\n";
    }
    if (loaded) {
      const auto& table = manifest.at("loaded_dispatch");
      Require(table.at("entries")==3 && table.at("state_leaves")==3 && table.at("open_adapters")==0 &&
              table.at("hit")=="one_machine_body" && !table.at("requires_explicit_resume").get<bool>() &&
              !table.at("global_dispatch").get<bool>() && !table.at("binding_verified").get<bool>(),table.dump());
      code += "using RegisterState=State;\n#include \"" + dir + "/" + table.at("path").get<string>() + "\"\n";
      code += "constexpr u64 ordinary_va=bias+" + ordinary.at("va").dump() + "ull;\n";
    }
    code += R"(
template<class Environment, class Invoke>
int check(Invoke invoke) {
  for (unsigned mode=0;mode<6;++mode) {
    State s{mode};
    Environment env{};
    env.base=mode<2 ? loaded_link_va : mode<5 ? saved_service_va : platform_write_va;
    try {
      invoke(mode,s,env);
      if (mode==1) return 1;
    } catch (int error) { if (mode!=1 || error!=2 || s.x19!=13 || s.x30!=17) return 2; }
    if (env.queries!=unsigned(bias!=0) || env.sites!=(mode<2) ||
        env.services!=(mode>=2 && mode<5) || env.redirects!=(mode==4) ||
        env.returns!=(mode==0 || mode==2 || mode==5) || (mode==5 && s.x18!=8)) return 3;
  }
  return 0;
}
int main() {
  if (int result=check<Env>([](unsigned mode,State& s,Env& env){
    (mode<2 ? loaded_link : mode<5 ? saved_service : platform_write)(s,env);
  })) return result;
)";
    if (loaded) code += R"(
  return check<LoadedInstance<Env>>([](unsigned,State& s,LoadedInstance<Env>& env){
    if (env.try_entry(s,ordinary_va) || env.try_entry(s,loaded_link_va+4) ||
        env.sites || env.services || env.returns || env.redirects || s.x19!=13 || s.x30!=17) throw 7;
    if (!env.try_entry(s,env.base)) throw 8;
  });
)";
    Write("leaf-host.cc",code + "}\n");
    RunChecked({"ccache",compiler,"-std=c++20","-O2","-c","leaf-host.cc","-o","leaf-host.o"});
    RunChecked({compiler,"leaf-host.o","-o","leaf-host"});
    RunChecked({"./leaf-host"});
  }
}

void StatePrefixes(const string& cli, const string& compiler) {
  Assemble("state_prefix", Function("choose", "blr x3\ncbz x0,1f\nret x7\n1: ret x9") +
                           Function("poll_value", "1: ldr x7,[x0]\nadd x0,x0,#8\nb 1b"));
  RunChecked({"aarch64-linux-gnu-ld","-e","choose","state_prefix.o","-o","state_prefix"});
  RunChecked({"aarch64-linux-gnu-ld","-shared","state_prefix.o","-o","state_prefix.so"});
  for (bool loaded : {false,true}) {
    const string dir = loaded ? "state-loaded" : "state-fixed";
    const auto rows = PartialExport(cli, loaded ? "state_prefix.so" : "state_prefix", dir);
    string code = "using u64=unsigned long long; using u32=unsigned;\n";
    code += string("constexpr u64 bias=") + (loaded ? "0x400000000ull" : "0") + R"cpp(;
struct State {
  u64 x0=8,x3=73,x7=0,x9=0,x30=0;
  template<unsigned bits> u64 load_le(u64 at,bool stack,bool tagged) {
    static_assert(bits==64);
    if (stack || !tagged || at!=x0 || at>32) throw 1;
    if (at==32) throw 2;
    return at+1;
  }
};
struct Env {
  u64 base;
  unsigned mode,calls=0,returns=0,redirects=0;
  u64 image_load_bias() { return bias; }
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(State& s,u64 pc,u64 target) {
    if (++calls!=1 || pc!=base || target!=73 || s.x30!=base+4) throw 3;
    s.x0=mode; s.x7=117; s.x9=119; s.x30=111;
    return {mode!=2,mode==3 ? 53 : pc+4};
  }
  void redirect(State&,u64 pc,u64 target) {
    if (++redirects!=1 || mode!=3 || pc!=base || target!=53) throw 4;
  }
  void return_to(State& s,u64 target) {
    if (++returns!=1 || mode>1 || s.x30!=111 || target!=(mode ? 117 : 119)) throw 5;
  }
};
)cpp";
    for (const string name : {"choose","poll_value"}) {
      const auto& row = rows.at(name);
      const auto& info = row.at("semantic_verification").at("state_prefix");
      Require(!row.contains("source") && !row.contains("open_adapter") &&
              !info.at("global_dispatch").get<bool>() && info.contains("binding")==loaded,row.dump());
      if (name=="choose")
        Require(info.at("explicit_return_sites")==2 && info.at("return_sites")==2 &&
                info.at("requests")==1 && std::ranges::count(info.at("requires"),"return_to")==1,row.dump());
      else
        Require(info.at("continuation")=="no_local_exit" && info.at("ordered_memory_steps")==1 &&
                !info.contains("return_sites"),row.dump());
      code += "constexpr u64 " + name + "_va=bias+" + row.at("va").dump() + "ull;\n";
      code += "void " + name + "(State& s,Env& env){\n" +
              Read(fs::path(dir)/info.at("path").get<string>()) + "}\n";
    }
    Write("state-host.cc",code + PrefixTable(dir,loaded,2) + R"cpp(
template<class Environment>
int check() {
  for (unsigned mode=0;mode<4;++mode) {
    State s; Environment env{}; env.base=choose_va; env.mode=mode;
    if constexpr (requires { env.try_prefix(s,choose_va); }) {
      if (!env.try_prefix(s,choose_va)) return 4;
    } else choose(s,env);
    if (env.calls!=1 || env.returns!=(mode<2) || env.redirects!=(mode==3)) return 1;
  }
  State s; Environment env{}; env.base=poll_value_va; env.mode=0;
  try {
    if constexpr (requires { env.try_prefix(s,poll_value_va); }) {
      if (!env.try_prefix(s,poll_value_va)) return 5;
    } else poll_value(s,env);
    return 2;
  }
  catch (int error) {
    if (error!=2 || s.x0!=32 || s.x7!=25 || env.returns || env.calls) return 3;
  }
  return 0;
}
int main() {
  if (int result=check<Env>()) return result;
)cpp" + (loaded ? "  return check<LoadedPrefixes<Env>>();\n" : "") + "}\n");
    RunChecked({"ccache",compiler,"-std=c++20","-O2","-c","state-host.cc","-o","state-host.o"});
    RunChecked({compiler,"state-host.o","-o","state-host"});
    RunChecked({"./state-host"});
  }
}

void CallFreeHandoffs(const string& cli, const string& compiler) {
  Assemble("jump_only", Function("compute", "cbz x0,1f\nadd x7,x1,#8\nbr x7\n1: br x30") +
                       Function("service_then_jump", "svc #15\nbr x7") +
                       Function("bare", "br x7"));
  RunChecked({"aarch64-linux-gnu-ld","-e","compute","jump_only.o","-o","jump_only"});
  RunChecked({"aarch64-linux-gnu-ld","-shared","jump_only.o","-o","jump_only.so"});
  for (bool loaded : {false, true}) {
    const string dir = loaded ? "jump-loaded" : "jump-fixed";
    const auto rows = PartialExport(cli, loaded ? "jump_only.so" : "jump_only", dir);
    Require(!rows.at("bare").at("semantic_verification").contains("jump_prefix"),rows.at("bare").dump());
    string code = "using u64=unsigned long long; using u32=unsigned;\n";
    code += string("constexpr bool loaded=") + (loaded ? "true" : "false") + ";\n";
    code += R"(
struct State { u64 x0=0,x1=~3ull,x7=9,x30=51; };
struct Env {
  u64 base,bias;
  unsigned mode,services=0,jumps=0,redirects=0,queries=0;
  u64 image_load_bias() { ++queries; return bias; }
  struct Reply { bool resumed; u64 destination; };
  Reply supervisor_with_resume(State& s,u64 pc,unsigned immediate) {
    if (++services!=1 || mode<2 || pc!=base || immediate!=15) throw 1;
    s.x7=73;
    return {mode!=3,mode==4 ? 123 : pc+4};
  }
  void redirect(State&,u64 pc,u64 target) {
    if (++redirects!=1 || mode!=4 || pc!=base || target!=123) throw 2;
  }
  void before_jump(State& s,u64 pc,u64 target) {
    if (++jumps!=1 || pc!=base+(mode==0 ? 12 : mode==1 ? 8 : 4) ||
        target!=(mode==0 ? 51 : mode==1 ? 4 : 73) || s.x30!=51 ||
        s.x7!=(mode==0 ? 9 : target)) throw 3;
  }
};
)";
    for (const string name : {"compute","service_then_jump"}) {
      const bool service = name != "compute";
      const auto& row = rows.at(name);
      const auto& proof = row.at("semantic_verification").at("jump_prefix");
      const auto& stops = proof.at("jump_boundaries");
      Require(!row.contains("source") && !row.contains("open_adapter") &&
              row.at("call_summary").at("calls").empty() &&
              proof.at("requests")==0 && proof.at("tails")==0 && !proof.at("global_dispatch").get<bool>() &&
              proof.contains("binding")==loaded && proof.value("supervisor_sites",0)==int(service) &&
              proof.at("register_exits")==stops.size() && stops.size()==(service ? 1 : 2) &&
              stops[0].at("byte_offset")== (service ? 4 : 8) && stops[0].at("target_register")==7 &&
              (service || (stops[1].at("byte_offset")==12 && stops[1].at("target_register")==30)) &&
              !std::ranges::count(proof.at("requires"),"call_with_resume"),row.dump());
      code += "constexpr u64 " + name + "_va=" + row.at("va").dump() + "ull;\n";
      code += "void " + name + "(State& s, Env& env){\n" +
              Read(fs::path(dir)/proof.at("path").get<string>()) + "}\n";
    }
    Write("jump-host.cc",code + R"(
int main() {
  for (unsigned mode=0;mode<5;++mode) {
    const auto linked=mode<2 ? compute_va : service_then_jump_va;
    const u64 biases[]{0,0x200000000ull,(~0ull-linked-(mode<2 ? 16 : 8))&~3ull};
    for (auto bias : biases) {
      if (!loaded && bias) continue;
      State s;
      s.x0=mode;
      Env env{linked+bias,bias,mode};
      (mode<2 ? compute : service_then_jump)(s,env);
      if (env.queries!=unsigned(loaded) || env.services!=(mode>=2) ||
          env.jumps!=(mode<3) || env.redirects!=(mode==4)) return 1;
    }
  }
}
)");
    RunChecked({"ccache",compiler,"-std=c++20","-O2","-c","jump-host.cc","-o","jump-host.o"});
    RunChecked({compiler,"jump-host.o","-o","jump-host"});
    RunChecked({"./jump-host"});
  }
}

void InstructionHandoffs(const string& cli, const string& compiler) {
  Assemble("cut", Function("split_cut", "blr x3\ncbz x0,1f\nadd x1,x1,#3\n.inst 0x0420e3e0\n"
                                        "1: add x1,x1,#7\n.inst 0xd53fffff\nmov x1,#0\nret") +
                  Function("edge_cut", "cbz x0,.-4\nadd x1,x1,#5\ntbnz x0,#1,.+4"));
  RunChecked({"aarch64-linux-gnu-ld","-e","split_cut","cut.o","-o","cut"});
  RunChecked({"aarch64-linux-gnu-ld","-shared","cut.o","-o","cut.so"});
  for (bool loaded : {false,true}) {
    const string dir = loaded ? "cut-loaded" : "cut-fixed";
    const auto rows = Export(cli,loaded ? "cut.so" : "cut",dir,3,"arm64");
    const auto& row = rows.at(0);
    const auto& info = row.at("semantic_verification").at("instruction_prefix");
    const auto& stops = info.at("instruction_boundaries");
    Require(!row.contains("source") && !row.contains("open_adapter") &&
            !info.at("global_dispatch").get<bool>() && info.contains("binding")==loaded &&
            info.at("instruction_exits")==2 && info.at("executable_sites")==4 &&
            info.at("requests")==1 && stops==row.at("reading").at("instruction_boundaries") &&
            stops.at(0).at("byte_offset")==12 && stops.at(1).at("byte_offset")==20 &&
            std::ranges::count(info.at("requires"),"stop_before_instruction")==1,row.dump());
    const auto& edge = rows.at(1).at("semantic_verification").at("instruction_prefix");
    Require(edge.at("taken_exits")==2 && edge.at("instruction_exits")==0 &&
            edge.at("executable_sites")==3 && edge.at("steps")==3 && edge.at("resume_offset")==12 &&
            !edge.at("global_dispatch").get<bool>() &&
            std::ranges::count(edge.at("requires"),"taken_edge")==1 &&
            std::ranges::count(edge.at("requires"),"fallthrough")==1 &&
            edge.at("instruction_boundaries").at(0).at("taken_displacement")==-4 &&
            edge.at("instruction_boundaries").at(1).at("taken_displacement")==4,edge.dump());
    Write("cut-host.cc","using u64=unsigned long long; using u32=unsigned;\n"
          "constexpr u64 bias=" + string(loaded ? "0x200000000ull" : "0") +
          ",edge_base=bias+" + rows.at(1).at("va").dump() + "ull" +
          ",base=bias+" + row.at("va").dump() + R"cpp(ull;
struct State { u64 x0=0,x1=0,x3=81,x30=0; };
struct Env {
  unsigned mode,calls=0,stops=0,redirects=0;
  u64 image_load_bias() { return bias; }
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(State& s,u64 pc,u64 target) {
    if (++calls!=1 || pc!=base || target!=81 || s.x30!=pc+4) throw 1;
    s.x0=mode; s.x1=19;
    return {mode!=2,mode==3 ? pc+12 : pc+4};
  }
  void before_instruction(State& s,u64 pc) {
    if (++stops!=1 || mode>1 || pc!=base+(mode ? 12 : 20) || s.x1!=(mode ? 22 : 26)) throw 2;
  }
  void taken_edge(State& s,u64 pc,long long delta) {
    if (++stops!=1 || mode==1 || s.x1!=(mode ? 5 : 0) ||
        pc!=edge_base+(mode ? 8 : 0) || delta!=(mode ? 4 : -4)) throw 4;
  }
  void fallthrough(State& s,u64 pc) {
    if (++stops!=1 || mode!=1 || s.x1!=5 || pc!=edge_base+12) throw 5;
  }
  void redirect(State&,u64 pc,u64 target) {
    if (++redirects!=1 || mode!=3 || pc!=base || target!=base+12) throw 3;
  }
};
void run(State& s,Env& env) {
)cpp" + Read(fs::path(dir)/info.at("path").get<string>()) + R"cpp(
}
void branch(State& s,Env& env) {
)cpp" + Read(fs::path(dir)/edge.at("path").get<string>()) + R"cpp(
}
)cpp" + PrefixTable(dir,loaded,2) + R"cpp(
template<class Environment>
int check() {
  for(unsigned mode=0;mode<3;++mode) {
    State s; s.x0=mode; Environment env{}; env.mode=mode;
    if constexpr (requires { env.try_prefix(s,edge_base); }) {
      if (!env.try_prefix(s,edge_base)) return 3;
    } else branch(s,env);
    if (env.calls || env.stops!=1 || env.redirects || s.x30) return 2;
  }
  for(unsigned mode=0;mode<4;++mode) {
    State s; Environment env{}; env.mode=mode;
    if constexpr (requires { env.try_prefix(s,base); }) {
      if (!env.try_prefix(s,base)) return 4;
    } else run(s,env);
    if (env.calls!=1 || env.stops!=(mode<2) || env.redirects!=(mode==3) ||
        s.x1!=(mode==0 ? 26 : mode==1 ? 22 : 19)) return 1;
  }
  return 0;
}
int main() {
  if (int result=check<Env>()) return result;
)cpp" + (loaded ? "  return check<LoadedPrefixes<Env>>();\n" : "") + "}\n");
    RunChecked({"ccache",compiler,"-std=c++20","-O2","-c","cut-host.cc","-o","cut-host.o"});
    RunChecked({compiler,"cut-host.o","-o","cut-host"});
    RunChecked({"./cut-host"});
  }
}

void RegisterHandoffs(const string& cli, const string& compiler) {
  Assemble("handoffs", Function("after_call", "blr x30\ncbz x0,1f\nbr x7\n1: br x8") +
                       Function("mixed_exit", "cbz x0,2f\nbr x7\n2: blr x30"));
  RunChecked({"aarch64-linux-gnu-ld", "-shared", "handoffs.o", "-o", "handoffs.so"});
  const auto entries = PartialExport(cli, "handoffs.so", "handoffs-out");
  const auto& split = entries.at("after_call");
  const auto& mixed = entries.at("mixed_exit");
  auto body = [](const Json& row, const char* scope, unsigned exits) {
    const auto& proof = row.at("semantic_verification").at(scope);
    Require(!row.contains("source") && !row.contains("open_adapter") &&
            proof.at("register_exits") == exits && proof.at("requests") == 1 &&
            proof.at("global_dispatch") == false, row.dump());
    return Read(fs::path("handoffs-out") / proof.at("path").get<string>());
  };
  Write("handoffs.cc", "#include <cstdint>\nusing u64 = std::uint64_t;\n"
        "constexpr u64 split = " + split.at("va").dump() + "ull, mixed = " +
        mixed.at("va").dump() + R"cpp(ull;
struct State { u64 x0=0, x7=7, x8=8, x30=39; };
struct Env {
  unsigned mode, calls=0, jumps=0, redirects=0;
  struct Observer {
    unsigned prepared=0, compared=0;
    auto before_resume(State&,u64,u64) {
      ++prepared;
      return [this](State& s) {
        if (s.x30!=91) throw 5;
        ++compared;
      };
    }
  } observe_return;
  u64 image_load_bias() { return 0x100000000ull; }
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(State& s, u64 pc, u64 target) {
    if (++calls!=1 || target!=39 || s.x30!=pc+4 ||
        pc!=image_load_bias()+(mode==5 || mode>=7?mixed+8:split)) throw 1;
    s.x0=mode; s.x7=71; s.x8=81; s.x30=91;
    if (mode==3 || mode==9) throw 2;
    return {mode!=2 && mode!=8,mode==6 || mode==7?99:pc+4};
  }
  void before_jump(State& s,u64 pc,u64 target) {
    if (++jumps!=1 || pc!=image_load_bias()+(mode==4?mixed+4:split+(mode?8:12)) ||
        target!=(mode==4?7:mode?71:81) || s.x30!=(mode==4?39:91)) throw 3;
  }
  void redirect(State& s,u64 pc,u64 target) {
    if (++redirects!=1 || s.x30!=91 || target!=(mode==6 || mode==7?99:pc+4)) throw 4;
  }
};
void run(State& s, Env& env) {
)cpp" + body(split, "jump_prefix", 2) + R"cpp(
}
void other(State& s, Env& env) {
)cpp" + body(mixed, "range_prefix", 1) + R"cpp(
}
int main() {
  for (unsigned mode=0;mode<10;++mode) {
    State s; Env env{mode};
    s.x0=mode==4;
    try {
      if (mode==4 || mode==5 || mode>=7) other(s,env); else run(s,env);
      if (mode==3 || mode==9) return 1;
    } catch (int error) {
      if ((mode!=3 && mode!=9) || error!=2) return 2;
    }
    if (env.calls!=(mode!=4) || env.jumps!=(mode<2 || mode==4) ||
        env.redirects!=(mode>=5 && mode<=7)) return 3;
    if (env.observe_return.prepared!=(mode<4 || mode==6) ||
        env.observe_return.compared!=(mode<2)) return 4;
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-c", "handoffs.cc", "-o", "handoffs-host.o"});
  RunChecked({compiler, "handoffs-host.o", "-o", "execute-handoffs"});
  RunChecked({"./execute-handoffs"});
}

void IncompleteEntryRegions(const string& cli, const string& compiler) {
  for (bool big : {false, true}) {
    const string stem = big ? "regions_be" : "regions_le";
    Assemble(stem,
             Function("split", "add x0,x0,#9\ncbz x1,1f\nblr x2\nsub x0,x0,#7\nret\n"
                               "1: str x3,[x4]\nbl imported\nret") +
             Function("head", "blr x3\nret") +
             Function("padding", "nop\nb 1f\n1: blr x3\nret") +
             Function("tail", "sub x1,x1,#2\nbr x5") +
             Function("copy", "mov x9,x0\nmov x0,#1\nblr x9\nret") +
             Function("spill", "sub sp,sp,#16\nstr x2,[sp,#8]\nldr x9,[sp,#8]\nblr x9\nret") +
             Function("neighbor", "sub sp,sp,#16\nstr x1,[sp,#8]\nstr wzr,[sp,#4]\n"
                                  "cbz x0,1f\nstrb w4,[sp,#7]\n1: ldr x8,[sp,#8]\nblr x8\nret") +
             Function("zero_alias", "sub sp,sp,#16\nstr x1,[sp,#8]\nstr wzr,[sp,#8]\n"
                                    "ldr x8,[sp,#8]\nblr x8\nret") +
             Function("agree", "mov x9,x3\ncbz x0,1f\nmov x9,x3\n1: br x9") +
             Function("conflict", "mov x9,x3\ncbz x0,1f\nmov x9,x4\n1: br x9") +
             Function("shifted", "add x9,x3,#4\nbr x9") +
             Function("narrow", "mov w9,w3\nbr x9") +
             Function("loaded", "ldr x9,[x3]\nbr x9") +
             Function("table", "ldr x9,[x3,x2,lsl #3]\nmov x10,x9\nmov x3,x0\nbr x10") +
             Function("indexed", "ldr x9,[x3,w1,sxtw #3]\nblr x9\nret") +
             Function("masked_dispatch", ".inst 0x90000003\nadd x3,x3,#352\nand x2,x2,#4095\n"
                                         "ldr x9,[x3,x2,lsl #3]\nbr x9") +
             Function("merged_dispatch", "mov x3,#256\ncbz x0,1f\nand w2,w1,#7\nb 2f\n"
                                         "1: and w2,w1,#31\n2: ldr x3,[x3,w2,uxtw #3]\nbr x3") +
             Function("mixed_dispatch", "cbz x0,1f\n.inst 0x90000003\nb 2f\n1: .inst 0x90000003\n"
                                        "2: ldr x9,[x3,x2,lsl #3]\nbr x9") +
             Function("negative_dispatch", "mov w2,#-1\nldr x9,[x3,w2,sxtw #3]\nbr x9") +
             Function("joined", "ldr x9,[x3,#16]\ncbz x0,1f\nmov x10,x9\nb 2f\n1: mov x10,x9\n2: br x10") +
             Function("distinct", "cbz x0,1f\nldr x9,[x3]\nb 2f\n1: ldr x9,[x3]\n2: br x9") +
             Function("truncated", "ldr x9,[x3]\nmov w9,w9\nbr x9") +
             Function("prior", "ldr x9,[x3]\nstr x0,[x3]\nbr x9") +
             Function("overwritten", "ldr x9,[x3]\nmov x9,x0\nbr x9") +
             Function("lost", "sub sp,sp,#16\nstr x2,[sp,#8]\nstrb w3,[sp,#9]\nldr x9,[sp,#8]\nbr x9") +
             Function("normal", "add x0,x0,#2\nret") +
             Function("unsafe_prefix", "mov x18,x1\nblr x2\nret") +
             Function("later_decode", "add x3,x1,#5\nbl imported\n.inst 0xffffffff") +
             Function("early_decode", "add x3,x1,#5\n.inst 0xffffffff\nbl imported") +
             Function("bad_return", "mov x19,x2\ncbz x1,1f\nbl imported\n1: ret") +
             Function("later_abi", "str x30,[sp,#-16]!\nbl helper\nldr x30,[sp],#16\n"
                                   "mov x19,x0\nret") +
             ".hidden helper\n" + Function("helper", "add x0,x0,#1\nret") +
             Function("end_call", "str x30,[sp,#-16]!\nbl imported"),
             big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                stem + ".o", "-o", stem + ".so"});
    const auto output = stem + "-out";
    auto entries = PartialExport(cli, stem + ".so", output);
    const auto manifest = Json::parse(Read(fs::path(output) / "manifest.json"));
    // A load bias changes absolute addresses, not the identity or order
    // of the two call sites. Only the adapter binds a runtime slide.
    for (const auto* name : {"split", "head"}) {
      const auto& row = entries.at(name);
      Require(row.contains("reading") && row.contains("refused") &&
                  row.at("open_adapter").at("address_model") == "rebased" &&
                  !row.contains("source") && !manifest.contains("open_dispatch"), row.dump());
      const auto view = Read(fs::path(output) / row.at("reading").at("path").get<string>());
      if (string(name) == "split") {
        Require(view.find("const u64 callback_from_x2_at_8 = s.x2;") != string::npos &&
                    view.find("normal_return_of(callback_from_x2_at_8,") != string::npos &&
                    view.find("normal_return_of(image_address(") != string::npos, view);
      } else {
        Require(view.find("const u64 callback_from_x3_at_0 = s.x3;") != string::npos &&
                view.find("normal_return_of(callback_from_x3_at_0,") != string::npos, view);
      }
    }
    Require(!entries.at("tail").contains("reading"), "unknown jump became a call");
    Require(manifest.at("entry_regions") == 26 && manifest.at("written") == 2,
            "partial entry counted as complete " + manifest.dump());
    auto region = [&](const string& name, Json exits, unsigned count) {
      const auto& row = entries.at(name);
      const auto& part = row.at("entry_region");
      Require(row.contains("refused") && !row.contains("source") &&
                  part.at("stop_offsets") == exits && part.at("instructions") == count,
              name + " boundary " + row.dump());
      const auto text = Read(fs::path(output) / part.at("path").get<string>());
      Require(text.starts_with("// Incomplete") && text.find("s.incomplete_before(") != string::npos,
              name + " missing stop");
      return text;
    };
    const auto split = region("split", {8, 24}, 3);
    Require(split.find("s.x0 =") != string::npos && split.find("s.x30 =") == string::npos &&
                split.find("s.incomplete_before(8)") != string::npos &&
                split.find("s.incomplete_before(24)") != string::npos,
            "lost state or executed a call");
    if (!big) ExecuteRegion(compiler, split);
    region("tail", {4}, 1);
    region("end_call", {4}, 1);
    const auto& end_call = entries.at("end_call");
    Require(end_call.at("refused") == "fallthrough_outside" &&
            end_call.at("recovery_level") == "partial" && !end_call.contains("open_adapter") &&
            end_call.at("reading").at("incomplete_before") == 8 &&
            end_call.at("reading").at("calls").at(0).at("tail") == false, end_call.dump());
    const auto& handoff = end_call.at("semantic_verification").at("range_prefix");
    Require(handoff.at("resume_offset") == 8 && handoff.at("steps") == 2 &&
            !handoff.at("global_dispatch").get<bool>(), handoff.dump());
    const auto adapter = Read(fs::path(output) / handoff.at("path").get<string>());
    Require(adapter.find("env.call_with_resume(s, pc, target)") < adapter.find("env.redirect(s, ") &&
            adapter.find("env.redirect(s, ") != string::npos &&
            adapter.find("before_resume") == string::npos &&
            adapter.find("incomplete_before") == string::npos, adapter);
    const auto prefix = Read(fs::path(output) / end_call.at("reading").at("path").get<string>());
    Require(prefix.find("normal_return_of(") < prefix.find("s.incomplete_before(8)") &&
            prefix.find("s.incomplete_before(8)") != string::npos, prefix);
    region("later_decode", {4}, 1);
    region("later_abi", {4}, 1);
    auto transfers = [&](const string& name) -> const Json& {
      return entries.at(name).at("entry_region").at("transfers");
    };
    Require(transfers("split").size() == 2 &&
                transfers("split")[0] == Json{{"byte_offset", 8}, {"kind", "call"},
                                              {"target_register", 2}, {"target_entry_register", 2},
                                              {"requires_authentication", false}} &&
                transfers("tail") == Json::array({Json{{"byte_offset", 4}, {"kind", "jump"},
                                                     {"target_register", 5}, {"target_entry_register", 5},
                                                     {"exit_frame", "restored"},
                                                     {"requires_authentication", false}}}),
            "wrong indirect transfer operands");
    Require(transfers("copy")[0].at("target_entry_register") == 0 &&
                transfers("spill")[0].at("target_entry_register") == 2 &&
                transfers("neighbor")[0].at("target_entry_register") == 1 &&
                transfers("agree")[0].at("target_entry_register") == 3,
            "missing callback origin");
    for (const auto* name : {"conflict", "shifted", "narrow", "loaded", "lost", "zero_alias"})
      Require(!transfers(name)[0].contains("target_entry_register"),
              string(name) + " spurious callback origin");
    for (const auto* name : {"loaded", "table", "indexed", "joined", "prior"}) {
      const auto& stop = transfers(name).at(0);
      const auto& load = stop.at("target_load");
      Require(!stop.contains("target_entry_register") && !stop.contains("target_va") &&
                  load.at("byte_offset") == 0 && load.at("bits") == 64 &&
                  load.at("base_register") == 3, stop.dump());
    }
    const auto& table = transfers("table")[0];
    Require(table.at("target_register") == 10 &&
                table.at("target_load").at("index") ==
                    Json{{"register", 2}, {"width", 64}, {"signed", false}, {"scale", 8}},
            table.dump());
    const auto& masked = transfers("masked_dispatch")[0].at("target_load");
    Require(masked.at("table_base") == Json{{"pc_offset", 0}, {"alignment", 4096}, {"addend", 352}} &&
            masked.at("index").at("upper_inclusive") == 4095, masked.dump());
    const auto& merged = transfers("merged_dispatch")[0].at("target_load");
    Require(merged.at("table_base") == Json{{"absolute", 256}} &&
            merged.at("index").at("upper_inclusive") == 31, merged.dump());
    const auto& groups = manifest.at("dispatch_tables");
    const auto& relative = groups.at(masked.at("dispatch_table").get<std::size_t>());
    const auto& absolute = groups.at(merged.at("dispatch_table").get<std::size_t>());
    Require(relative.at("linked_base_va") ==
                (entries.at("masked_dispatch").at("va").get<std::uint64_t>() & ~4095ULL) + 352 &&
            relative.at("requires_bias_multiple_of") == 4096 && relative.at("stride") == 8 &&
            !relative.contains("initial_callback_table_va") && !relative.at("exhaustive") &&
            absolute.at("absolute_base") == 256 && !absolute.contains("linked_base_va"),
            groups.dump());
    const auto& mixed = transfers("mixed_dispatch")[0].at("target_load");
    Require(!mixed.contains("table_base") && !mixed.contains("dispatch_table") &&
            !mixed.at("index").contains("upper_inclusive"), mixed.dump());
    const auto& negative = transfers("negative_dispatch")[0].at("target_load");
    Require(!negative.at("index").contains("upper_inclusive"), negative.dump());
    const auto& signed_index = transfers("indexed")[0].at("target_load").at("index");
    Require(signed_index.at("signed") == true && signed_index.at("width") == 32 &&
                signed_index.at("register") == 1, signed_index.dump());
    Require(transfers("joined")[0].at("target_load").at("displacement") == 16,
            "lost field displacement");
    // The overlapping byte store destroys x2 identity, but the later
    // stack read is still the unique physical source of the jump.
    const auto& damaged = transfers("lost")[0];
    Require(!damaged.contains("target_entry_register") &&
            damaged.at("target_load") == Json{{"byte_offset", 12}, {"bits", 64},
                                              {"stack_base", true}, {"displacement", 8}}, damaged.dump());
    for (const auto* name : {"distinct", "truncated", "overwritten", "narrow"})
      Require(!transfers(name)[0].contains("target_load"), string(name) + " false load identity");
    const auto loaded = region("table", {12}, 3);
    Require(loaded.find("loaded at +0 from [reg3 + u64(reg2) * 8]") != string::npos, loaded);
    const auto& linked = transfers("later_abi").at(0);
    const auto delta = entries.at("helper").at("va").get<std::int64_t>() -
                       entries.at("later_abi").at("va").get<std::int64_t>() - 4;
    Require(linked == Json{{"byte_offset", 4}, {"kind", "call"}, {"displacement", delta},
                           {"target_va", entries.at("helper").at("va")}} &&
                transfers("split")[1].at("byte_offset") == 24 &&
                transfers("split")[1].at("target_va") == transfers("end_call")[0].at("target_va"),
            "wrong linked transfer destination");
    Require(entries.at("later_decode").at("byte_offset") == 8 &&
                entries.at("later_abi").at("refused") == "preserved_register_modified",
            "lost full refusal " + manifest.dump());
    for (const auto* name : {"head", "padding", "normal", "unsafe_prefix", "early_decode",
                             "bad_return", "helper"})
      Require(!entries.at(name).contains("entry_region"), string(name) + " spurious fragment");
    Assemble(stem, Function("unresolved", "add x0,x0,#2\nblr x3\nret"), big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                stem + ".o", "-o", stem + ".so"});
    const auto empty = Json::parse(RunChecked(
        {cli, "d", "--json", stem + ".so", "-o", stem + "-only"}, 3));
    Require(empty.at("written") == 0 && empty.at("refused") == 1 &&
                empty.at("entry_regions") == 1, "fragment-only exit status");
    Assemble(stem, Function("signed_jump", "add x0,x0,#2\nbraa x7,x8"), big, "armv8.3-a");
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                stem + ".o", "-o", stem + ".so"});
    auto rows = Export(cli, stem + ".so", stem + "-auth", 3, "arm64+pauth");
    const auto& jump = rows.at(0).at("entry_region").at("transfers").at(0);
    Require(jump.at("requires_authentication") && jump.at("target_register") == 7 &&
                !jump.contains("target_entry_register") &&
                !jump.contains("exit_frame") && !jump.contains("target_va") &&
                jump.at("kind") == "jump", "authentication lost");
    rows = Export(cli, stem + ".so", stem + "-disabled", 3, "arm64");
    Require(!rows.at(0).contains("entry_region"), "disabled feature created an exit");
    const auto& disabled = rows.at(0);
    const auto& reading = disabled.at("reading");
    const auto& stops = reading.at("instruction_boundaries");
    Require(disabled.at("recovery_level") == "partial" && !disabled.contains("open_adapter") &&
                stops.size() == 1 && stops.at(0).at("byte_offset") == 4 &&
                stops.at(0).at("reason") == disabled.at("refused") && reading.at("calls").empty() &&
                reading.at("continuation") == "bounded_paths", disabled.dump());
    const auto stopped = Read(fs::path(stem + "-disabled") / reading.at("path").get<string>());
    Require(stopped.find("s.incomplete_before(4)") != string::npos, stopped);
    Assemble(stem, Function("pending_link", "paciasp\nbr x7") +
                   Function("restored_link", "paciasp\nautiasp\nbr x7"), big, "armv8.3-a");
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                stem + ".o", "-o", stem + ".so"});
    const auto frames = Export(cli, stem + ".so", stem + "-frames", 3, "arm64+pauth");
    Require(frames.size() == 2, frames.dump());
    for (const auto& row : frames) {
      const auto& stop = row.at("entry_region").at("transfers").at(0);
      Require(stop.at("exit_frame") == (row.at("symbol") == "pending_link"
                  ? "signed_link_exit" : "restored"), row.dump());
    }
    Assemble(stem,
        Function("link_steps", "paciasp\nstr x30,[sp,#-16]!\nblr x3\nldr x30,[sp],#16\nautiasp\nret") +
        Function("combined_exit", "pacibsp\nstr x30,[sp,#-16]!\nblr x4\nldr x30,[sp],#16\nretab") +
        Function("scratch_steps", "autia1716\nblr x17\nautib1716\n.inst 0xdac123ff\nxpaclri\nret") +
        Function("other_jump", "paciasp\nblr x3\nbr x7"), big, "armv8.3-a");
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared",
                stem + ".o", "-o", stem + ".so"});
    const auto directory = stem + "-link";
    const auto linked_rows = Export(cli, stem + ".so", directory, 3, "arm64+pauth");
    Require(linked_rows.size() == 4, linked_rows.dump());
    for (const auto& row : linked_rows) {
      Require(!row.contains("source") && row.at("semantic_verification").at("strict") == false,
              row.dump());
      if (row.at("symbol") == "other_jump") {
        Require(!row.contains("open_adapter") && row.at("call_summary").at("open_control") == true,
                row.dump());
        const auto& fragment = row.at("reading");
        const auto text = Read(fs::path(directory) / fragment.at("path").get<string>());
        Require(row.at("recovery_level") == "partial" && fragment.at("calls").size() == 1 &&
                fragment.at("jump_boundaries").at(0).at("byte_offset") == 8 &&
                text.find("normal_return_of(") < text.find("s.incomplete_before(8)") &&
                text.find("unresolved jump via s.x7") != string::npos, text);
        continue;
      }
      Require(row.contains("reading") && row.contains("open_adapter") &&
              row.at("call_summary").at("open_control") == false, row.dump());
      const auto& proof = row.at("semantic_verification").at("call_boundary");
      if (row.at("symbol") == "scratch_steps") {
        Require(proof.at("local_exits").at("pointer_operations") == 4 &&
                proof.at("normal_paths").at("return_sites") == 1 && proof.contains("modular_relation"),
                proof.dump());
        continue;
      }
      Require(proof.at("local_exits").at("link_operations") == 2 &&
              proof.at("normal_paths").at("return_sites") == 1 && proof.contains("modular_relation"),
              proof.dump());
      const auto body = Read(fs::path(directory) / row.at("reading").at("path").get<string>());
      const auto call = body.find("normal_return_of(");
      Require(body.find("s.sign_link_") < call && call != string::npos, body);
      if (row.at("symbol") == "combined_exit") {
        Require(body.find("return s.return_authenticated_b(s.x30, s.sp);", call) != string::npos &&
                body.find("return_to(s.x30", call) == string::npos, body);
      } else {
        const auto check = body.find("s.authenticate_link_a(s.x30, s.sp)", call);
        Require(check < body.find("return_to(s.x30, s)", call) &&
                body.find("return_to(s.x30, s)", call) != string::npos, body);
      }
    }
    if (!big) {
      Entries views;
      for (const auto& row : linked_rows) views[row.at("symbol").get<string>()] = row;
      auto adapter = [&](const string& name) {
        return Read(fs::path(directory) / views.at(name).at("open_adapter").at("path").get<string>());
      };
      const auto extended_dir = stem + "-extended";
      string extended;
      for (const auto& row : Export(cli, stem + ".so", extended_dir, 3, "arm64+pauth-lr")) {
        if (row.at("symbol") != "scratch_steps") continue;
        Require(row.at("semantic_verification").at("call_boundary").contains("modular_relation"),
                row.dump());
        extended = Read(fs::path(extended_dir) / row.at("open_adapter").at("path").get<string>());
      }
      Require(!extended.empty(), "missing conditional pointer adapter");
      Write("links.cc", "using u64 = unsigned long long; using u32 = unsigned;\n"
            "constexpr u64 scratch = " + views.at("scratch_steps").at("va").dump() + "ull;\n"
            "constexpr u64 separate = " + views.at("link_steps").at("va").dump() +
            "ull, combined = " + views.at("combined_exit").at("va").dump() + "ull;\n" + R"(
struct State {
  u64 base, x30=81, sp=256, x3=33, x4=44, slot=0;
  unsigned stage=0, fault=0;
  bool joined;
  void event(unsigned n) {
    if (++stage!=n) throw 80;
    if (fault==n) throw n;
  }
  u64 link_operation_at(u64 pc, u32 word, u64 link, u64 stack) {
    if (stack!=256 || sp!=stack || link!=x30) throw 10;
    if (!stage) {
      if (pc!=base || word!=(joined?0xd503237fu:0xd503233fu) || link!=81) throw 11;
      event(1);
      return 91;
    }
    if (joined || pc!=base+16 || word!=0xd50323bfu || link!=99) throw 12;
    event(5);
    return 101;
  }
  u64 authenticated_return_target_at(u64 pc, u32 word, u64 link, u64 stack) {
    if (!joined || pc!=base+16 || word!=0xd65f0fffu || link!=99 || stack!=256) throw 13;
    event(5);
    return 103;
  }
  template<unsigned bits> void store_le(u64 at,u64 value,bool stack,bool) {
    if (bits!=64 || at!=240 || !stack || value!=91) throw 14;
    event(2);
    slot=value;
  }
  template<unsigned bits> u64 load_le(u64 at,bool stack,bool) {
    if (bits!=64 || at!=240 || !stack || slot!=99) throw 15;
    event(4);
    return slot;
  }
};
struct Env {
  u64 image_load_bias() { return 0x100000000ull; }
  struct Reply { bool resumed; u64 destination; };
  Reply call_with_resume(State& s,u64 pc,u64 target) {
    if (pc!=s.base+8 || target!=(s.joined?44:33) || s.x30!=pc+4 || s.sp!=240 || s.slot!=91) throw 20;
    s.event(3);
    s.slot=99;
    return {true,pc+4};
  }
  void redirect(State&,u64,u64) { throw 21; }
  void return_to(State& s,u64 target) {
    if (target!=(s.joined?103:101) || s.x30!=(s.joined?99:101)) throw 22;
    s.event(6);
  }
};
void run(State& s,Env& env) {
)" + adapter("link_steps") + R"(
}
void terminal(State& s,Env& env) {
)" + adapter("combined_exit") + R"(
}
struct Scratch {
  u64 x15=15, x16=16, x17=17, x30=30;
  struct Mode {
    bool enabled=false;
    unsigned reads=0;
    explicit operator bool() { ++reads; return enabled; }
  } pacm;
  bool dynamic=false;
  unsigned step=0, fault=0;
  u64 pointer_operation_at(u64 pc,u32 word,u64 value,u64 modifier,bool active,u64 second) {
    constexpr u32 words[]{0xd503219f,0,0xd50321df,0xdac123ff,0xd50320ff};
    constexpr u64 inputs[]{17,0,77,0,99}, modifiers[]{16,0,66,0,0};
    if (step>=5 || pc!=scratch+0x100000000ull+step*4 || word!=words[step] ||
        value!=inputs[step] || modifier!=modifiers[step]) throw 40;
    const bool expected=dynamic && step<3 && pacm.enabled;
    if (active!=expected || second!=(expected?(step?55:15):0)) throw 44;
    if (++step==fault) throw step;
    return 100+step;
  }
};
struct ScratchEnv {
  u64 image_load_bias() { return 0x100000000ull; }
  Env::Reply call_with_resume(Scratch& s,u64 pc,u64 target) {
    if (s.step!=1 || pc!=scratch+image_load_bias()+4 || target!=101 || s.x30!=pc+4) throw 41;
    ++s.step;
    s.pacm.enabled=!s.pacm.enabled;
    s.x15=55; s.x16=66; s.x17=77; s.x30=99;
    return {true,pc+4};
  }
  void redirect(Scratch&,u64,u64) { throw 42; }
  void return_to(Scratch& s,u64 target) {
    if (s.step!=5 || s.x17!=103 || target!=105 || s.x30!=105) throw 43;
    ++s.step;
  }
};
void transform(Scratch& s,ScratchEnv& env) {
)" + adapter("scratch_steps") + R"(
}
void conditional(Scratch& s,ScratchEnv& env) {
)" + extended + R"(
}
int main() {
  ScratchEnv machine;
  for (unsigned enabled=0;enabled<2;++enabled) {
    Scratch s;
    s.dynamic=true;
    s.pacm.enabled=enabled;
    conditional(s,machine);
    if (s.step!=6 || s.pacm.reads!=2) return 5;
  }
  for (unsigned stop=0;stop<=4;++stop) {
    if (stop==2) continue;
    Scratch s;
    s.fault=stop;
    try {
      transform(s,machine);
      if (stop || s.step!=6) return 3;
    } catch (unsigned n) {
      if (n!=stop || s.step!=stop || s.x17!=(stop==1?17:stop==3?77:103) ||
          s.x30!=(stop==1?30:99)) return 4;
    }
  }
  Env env;
  for (unsigned form=0;form<2;++form) for (unsigned stop=0;stop<=5;++stop) {
    State s{env.image_load_bias()+(form?combined:separate)};
    s.joined=form;
    s.fault=stop;
    try {
      if (form) terminal(s,env); else run(s,env);
      if (stop || s.stage!=6) return 1;
    } catch (unsigned n) {
      if (n!=stop || s.stage!=stop || (stop==1 && s.x30!=81) ||
          (stop==5 && s.x30!=99)) return 2;
    }
  }
}
)");
      RunChecked({"ccache", compiler, "-std=c++20", "-c", "links.cc", "-o", "links.o"});
      RunChecked({compiler, "links.o", "-o", "links"});
      RunChecked({"./links"});
    }
    for (const auto& row : Export(cli, stem + ".so", stem + "-link-disabled", 3))
      Require(!row.contains("reading") && row.at("refused") == "requires_pauth", row.dump());
  }
}

void DynamicNames(const string& cli) {
  for (bool big : {false, true}) {
    const string order = big ? "-EB" : "-EL";
    const string stem = big ? "names_be" : "names_le";
    Assemble("first", Function("export_a", "ret"), big);
    Assemble("second", Function("export_b", "ret"), big);
    for (const string name : {"first", "second"})
      RunChecked({"aarch64-linux-gnu-ld", order, "-shared", "-soname",
                  name + ".abi", name + ".o", "-o", name + ".so"});
    Assemble(
        "client",
        ".weak maybe\n.type maybe,%function\n" +
            Function("consumer", "bl export_a\nbl export_b\nbl maybe\nret") +
            Function("leaf", "add x1,x1,#1\nret"),
        big);
    RunChecked({"aarch64-linux-gnu-ld", order, "-shared", "-soname",
                "client.abi", "client.o", "second.so", "first.so", "-o", stem});
    const auto report = Json::parse(RunChecked({cli, "i", "--json", stem}));
    const auto& module = report.at("module");
    Require(module.at("name") == "client.abi" &&
                module.at("needed") == Json::array({"second.abi", "first.abi"}),
            "dependency order " + report.dump());
    std::map<string, bool> names;
    std::map<unsigned, std::uint64_t> slots;
    for (const auto& write : module.at("import_writes")) {
      Require(write.at("relocation_type") == 1026 && write.at("bytes") == 8 &&
                  write.at("addend") == 0 && write.at("va") != 0,
              "jump slot " + write.dump());
      Require(slots.emplace(write.at("symbol_index").get<unsigned>(),
                            write.at("va").get<std::uint64_t>()).second,
              "duplicate jump slot");
    }
    Require(slots.size() == 3, "missing jump slots");
    for (const auto& symbol : module.at("undefined_symbols")) {
      Require(slots.contains(symbol.at("index").get<unsigned>()),
              "slot refers to another symbol table");
      Require(symbol.at("kind") == "function" && symbol.at("index") > 0,
              symbol.dump());
      names.emplace(symbol.at("name").get<string>(),
                    symbol.at("weak").get<bool>());
    }
    Require(names == std::map<string, bool>{{"export_a", false},
                                            {"export_b", false},
                                            {"maybe", true}},
            "undefined symbol contract " + report.dump());
    const auto entries = PartialExport(cli, stem, stem + "-out");
    Require(entries.at("consumer").contains("refused") &&
                entries.at("leaf").contains("source"),
            "dependency name supplied a false call proof");
    Require(Json::parse(Read(fs::path(stem + "-out") / "manifest.json"))
                    .at("module") == module,
            "inspection/export module mismatch");
  }
}
}  // namespace

int main(int argc, char** argv) try {
  for (const auto* tool : {"aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "ccache"}) {
    if (!cli_fixture::Available(tool)) {
      std::cout << "missing: " << tool << '\n';
      return 77;
    }
  }
  Require(argc == 4, "usage: frontend_dispatch_test <cli> <compiler> <include>");
  const auto cli = fs::canonical(argv[1]).string();
  cli_fixture::Workspace workspace;
  Profile(cli, argv[2]);
  for (bool big : {false, true}) LoadedObservation(cli, argv[2], big);
  for (bool big : {false, true}) ProfileMachineLeaves(cli, argv[2], big);
  for (bool big : {false, true}) ProfileMachineBodies(cli, argv[2], big);
  for (bool big : {false, true}) ProfileRegisterEffects(cli, argv[2], big);
  for (bool big : {false, true}) PlatformMachineLeaves(cli, argv[2], big);
  for (bool big : {false, true}) EffectfulGaps(cli, big);
  for (bool big : {false, true}) IndexedProfileEnds(cli, argv[2], big);
  for (bool big : {false, true}) IndexedProfileCalls(cli, argv[2], big);
  for (unsigned count : {200u, 201u, 400u, 800u}) SharedProfileDestinations(cli, count);
  for (bool big : {false, true})
    for (unsigned count : {0, 1, 200, 201, 402}) ProfileMachinePrefixes(cli, argv[2], big, count);
  LandingPolicy(cli, argv[2]);
  WaitEvents(cli, argv[2]);
  ScalableCounts(cli, argv[2], argv[3]);
  RebasedEvents(cli, argv[2]);
  ExceptionSelection(cli, argv[2], argv[3]);
  UnwindPrefixes(cli, argv[2]);
  MixedServiceEvents(cli, argv[2]);
  FoldedRegisterTransfers(cli, argv[2]);
  OpenDivergence(cli, argv[2]);
  ServiceHandoffs(cli, argv[2]);
  StructureEvents(cli, argv[2], argv[3]);
  AtomicEvents(cli, argv[2]);
  PackedWordEvents(cli, argv[2]);
  StackArithmeticEvents(cli, argv[2]);
  FloatingEvents(cli, argv[2], argv[3]);
  PairAndRootEvents(cli, argv[2], argv[3]);
  PairMonitorEvents(cli, argv[2]);
  MonitorEvents(cli, argv[2], argv[3]);
  PlatformRegister(cli, argv[2], argv[3]);
  MappingRequests(cli);
  ForwardedMappings(cli, argv[2]);
  TruncatedFormat(cli);
  IndirectCalls(cli);
  for (bool big : {false, true}) RepeatedStores(cli, argv[2], big);
  for (bool big : {false, true}) VectorWords(cli, argv[2], argv[3], big);
  for (bool big : {false, true}) VectorAddressing(cli, argv[2], argv[3], big);
  ReadingLocals(cli, argv[2], argv[3]);
  OpenCalls(cli, argv[2]);
  RedirectedCalls(cli, argv[2]);
  ExclusiveSave(cli);
  RecordOptions(cli);
  VariantCallingConvention(cli);
  OverlappingEntryWindows(cli);
  ReturningStateLeaves(cli, argv[2]);
  CallFreeHandoffs(cli, argv[2]);
  RegisterHandoffs(cli, argv[2]);
  StatePrefixes(cli, argv[2]);
  InstructionHandoffs(cli, argv[2]);
  IncompleteEntryRegions(cli, argv[2]);
  SupervisorRegions(cli, argv[2]);
  DynamicNames(cli);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

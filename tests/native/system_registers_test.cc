// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>

#include "cli_fixture.h"

namespace fs = std::filesystem;
using namespace cli_fixture;
using Json = nlohmann::json;

static void CheckWriterTails(const string& cli, const string& compiler, const string& include) {
  std::ofstream("tails.S") << R"(
.text
.global _start
_start:
  sub sp,sp,#16
  mov x0,sp
  mov x1,#1
  mov x8,#73
  msr tpidr_el0,x8
  bl outer
  mov x0,#1
  mov x1,sp
  mov x2,#16
  mov x8,#64
  svc #0
  mov x0,#0
  mov x8,#93
  svc #0
.type outer,%function
outer:
  b relay
.size outer,.-outer
.type relay,%function
relay:
  mrs xzr,tpidr_el0
  b writer
.size relay,.-relay
.type writer,%function
writer:
  mrs x8,tpidr_el0
  str x8,[x0,x1,lsl #3]
  mrs x8,tpidr_el0
  str x8,[x0]
  ret
.size writer,.-writer
.type ordinary,%function
ordinary:
  str x30,[sp,#-16]!
  bl outer
  ldr x30,[sp],#16
  ret
.size ordinary,.-ordinary
.type change_tail,%function
change_tail:
  b change
.size change_tail,.-change_tail
.type change,%function
change:
  msr tpidr_el0,x1
  str x1,[x0]
  ret
.size change,.-change
.type instruction_tail,%function
instruction_tail:
  b instruction
.size instruction_tail,.-instruction_tail
.type instruction,%function
instruction:
  sysl x8,#1,c8,c3,#0
  str x8,[x0]
  ret
.size instruction,.-instruction
.type call_instruction,%function
call_instruction:
  str x30,[sp,#-16]!
  bl instruction
  ldr x30,[sp],#16
  ret
.size call_instruction,.-call_instruction
.type call_change,%function
call_change:
  str x30,[sp,#-16]!
  bl change
  ldr x30,[sp],#16
  ret
.size call_change,.-call_change
)";
  RunTo({"ccache", "aarch64-linux-gnu-gcc", "-c", "tails.S", "-o", "tails.o"});
  RunTo({"aarch64-linux-gnu-ld", "-static", "tails.o", "-o", "tails"});
  RunTo({"qemu-aarch64", "tails"}, "tails.expected");
  RunTo({cli, "d", "tails", "-o", "transfers", "--require-complete", "--json"}, "tails.json", 3);
  const auto rows = Json::parse(Read("transfers/manifest.json")).at("entries");
  Require(rows.size() == 10, "missing tail controls");
  for (auto i : {0, 1, 2, 4, 5, 6, 7})
    Require(rows.at(i).contains("source"), rows.at(i).at("symbol").get<string>() + " missing source");
  for (auto i : {3, 8, 9})
    Require(rows.at(i).at("refused") == "unproven_callee", rows.at(i).dump());
  std::ofstream host("tails.cc");
  host << R"cpp(
#include <cstdio>
#include <initializer_list>
#include "abcd/native/guest_field.h"
using u64 = unsigned long long;
struct RegisterState {
  u64 x0 = 16, x1 = 1, x8 = 99, x30 = 42, words[2]{};
  unsigned site = 0, fault = 0;
  bool changing = true;
  bool system_writer = false;
  u64 tp = 0;
  void step() {
    if (++site == fault) throw site;
  }
  u64 read_tpidr_el0(unsigned rt) {
    if ((site != 0 && site != 1 && site != 3) || rt != (site ? 8u : 31u)) throw 10u;
    step();
    return changing ? 70 + site : 73;
  }
  void write_tpidr_el0(unsigned rt, u64 value) {
    if (rt != 1 || site) throw 12u;
    step();
    tp = value;
  }
  u64 system_result(unsigned selector, unsigned rt) {
    if (selector != 0x4c18u || rt != 8 || site) throw 13u;
    step();
    return 74;
  }
  template<unsigned Bits> void store_le(u64 address, u64 value, bool stack, bool tag) {
    static_assert(Bits == 64);
    if (system_writer) {
      if (stack || !tag || address != 16 || site != 1) throw 14u;
      step();
      words[0] = value;
      return;
    }
    if (stack || !tag || (site != 2 && site != 4) || address != (site == 2 ? 24u : 16u)) throw 11u;
    step();
    words[(address - 16) / 8] = value;
  }
};
)cpp";
  for (int i : {2, 1, 0, 5, 4, 7, 6}) host << Read(fs::path("transfers") / rows.at(i).at("source").get<string>()) << '\n';
  host << R"cpp(
int main() {
  for (auto run : {function_4, function_6}) for (unsigned fault = 0; fault <= 2; ++fault) {
    RegisterState s;
    s.system_writer = true;
    s.fault = fault;
    unsigned caught = 0;
    try { run(s); } catch (unsigned n) { caught = n; }
    if (caught != fault || s.site != (fault ? fault : 2) || s.x30 != 42) return 2;
    if (s.tp != (run == function_4 && fault != 1 ? 1u : 0u) ||
        s.x8 != (run == function_6 && fault != 1 ? 74u : 99u) ||
        s.words[0] != (fault ? 0u : run == function_4 ? 1u : 74u)) return 3;
  }
  for (unsigned fault = 0; fault <= 5; ++fault) {
    RegisterState s;
    s.fault = fault;
    unsigned caught = 0;
    try { function_0(s); } catch (unsigned n) { caught = n; }
    const unsigned completed = fault ? fault - 1 : 5;
    if (caught != fault || s.site != (fault ? fault : 5) || s.x0 != 16 || s.x1 != 1 ||
        s.x30 != 42 || s.x8 != (completed < 2 ? 99 : completed < 4 ? 72 : 74) ||
        s.words[1] != (completed < 3 ? 0 : 72) || s.words[0] != (completed < 5 ? 0 : 74)) return 1;
  }
  RegisterState s;
  s.changing = false;
  function_0(s);
  for (auto word : s.words)
    for (unsigned i = 0; i < 8; ++i) std::putchar((word >> (8 * i)) & 255);
}
)cpp";
  host.close();
  RunTo({"ccache", compiler, "-std=c++20", "-I", include, "-c", "tails.cc", "-o", "tails_host.o"});
  RunTo({compiler, "tails_host.o", "-o", "tails_host"});
  RunTo({"./tails_host"}, "tails.actual");
  Require(Read("tails.expected").size() == 16 && Read("tails.expected") == Read("tails.actual"),
          "system read tail changed the guest stores");
}

// A system trap and a memory fault must both leave the entire destination
// pair untouched. The second system read must not reuse the first result.
static void CheckPairSnapshots(const string& cli, const string& compiler, const string& include) {
  std::ofstream("pairs.S") << R"(
.text
.type mixed,%function
mixed:
  .inst 0xd5700000
  ldp x2,x3,[x4]
  .inst 0xd5700000
  ret
.size mixed,.-mixed
)";
  RunTo({"ccache", "aarch64-linux-gnu-gcc", "-c", "pairs.S", "-o", "pairs.o"});
  RunTo({cli, "d", "pairs.o", "-o", "pairs", "--target-profile", "arm64+sysreg128",
         "--require-complete", "--json"}, "pairs.json");
  const auto code = Read("pairs/function_0.pseudo.c");
  Require(code.find("const auto pair = s.read_system_pair(") != string::npos &&
              code.find("const auto pair2 = s.load_pair_le<64>(") != string::npos &&
              code.find("const auto pair3 = s.read_system_pair(") != string::npos &&
              code.find("{ const auto pair") == string::npos, code);
  std::ofstream("pairs.cc") << R"cpp(
#include <array>
using u64 = unsigned long long;
struct RegisterState {
  u64 x0 = 1, x1 = 2, x2 = 3, x3 = 4, x4 = 40;
  unsigned count = 0, fault = 0;
  auto snapshot() {
    if (++count == fault) throw count;
    return std::array<u64, 2>{10ull * count, 10ull * count + 1};
  }
  auto read_system_pair(unsigned id, unsigned rt) {
    if (id != 32768 || rt || (count != 0 && count != 2)) throw 9u;
    return snapshot();
  }
  template<unsigned Bits> auto load_pair_le(u64 address, bool stack, bool tagged) {
    static_assert(Bits == 64);
    if (count != 1 || address != 40 || stack || !tagged) throw 9u;
    return snapshot();
  }
};
)cpp" << code << R"cpp(
int main() {
  for (unsigned fault = 0; fault <= 3; ++fault) {
    RegisterState s;
    s.fault = fault;
    unsigned caught = 0;
    try { function_0(s); } catch (unsigned site) { caught = site; }
    const unsigned first = !fault ? 30 : fault == 1 ? 1 : 10;
    const unsigned second = !fault || fault == 3 ? 20 : 3;
    if (fault != caught || s.count != (fault ? fault : 3) || s.x4 != 40 ||
        s.x0 != first || s.x1 != first + 1 || s.x2 != second || s.x3 != second + 1) return 1;
  }
}
)cpp";
  RunTo({"ccache", compiler, "-std=c++20", "-I", include, "-c", "pairs.cc", "-o", "pairs_host.o"});
  RunTo({compiler, "pairs_host.o", "-o", "pairs_host"});
  RunTo({"./pairs_host"});
}

static void CheckOpenSystemAccess(const string& cli, const string& compiler, bool big) {
  const string name = big ? "system_be" : "system_le";
  std::ofstream(name + ".S") << R"(
.text
.global probe
.type probe,%function
probe:
  mrs x0,tpidr_el0
  blr x3
  mrs x1,tpidr_el0
  msr tpidr_el0,x0
  mrs xzr,cntvct_el0
  msr tpidr_el0,xzr
  sys #3,c7,c5,#1,x1
  sysl x2,#1,c8,c3,#0
  sys #0,c7,c5,#0,xzr
  sysl xzr,#0,c8,c3,#0
  ret
.size probe,.-probe
.global partial
.type partial,%function
partial:
  mrs x0,fpcr
  msr fpsr,x0
  blr x3
.size partial,.-partial
)";
  RunTo({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
         "-c", name + ".S", "-o", name + ".o"});
  RunTo({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", name + ".o", "-o", name + ".so"});
  RunTo({cli, "d", name + ".so", "-o", name, "--require-complete", "--json"}, (name + ".json").c_str(), 3);
  const auto rows = Json::parse(Read(name + "/manifest.json")).at("entries");
  const auto& proof = rows.at(0).at("semantic_verification").at("call_boundary");
  const auto& prefix = rows.at(1).at("semantic_verification").at("range_prefix");
  Require(proof.at("local_exits").at("system_register_sites") == 5 &&
          proof.at("local_exits").at("system_instruction_sites") == 4 &&
          std::ranges::count(proof.at("terminal_fault_relation").at("requires"),
              "same_system_instruction_at_pc_including_storage_effects_permissions_and_faults") == 1 &&
          proof.at("normal_paths").at("requests") == 1 && proof.contains("modular_relation") &&
          !rows.at(0).contains("source") && !rows.at(1).contains("source") &&
          prefix.at("system_register_sites") == 2 && prefix.at("resume_offset") == 12, rows.dump());
  for (const auto* relation : {&proof.at("terminal_fault_relation"), &prefix})
    Require(std::ranges::count(relation->at("requires"),
            "same_system_register_access_at_pc_including_permissions_and_faults") == 1, relation->dump());
  const auto body = Read(fs::path(name) / rows.at(0).at("open_adapter").at("path").get<string>());
  std::ofstream(name + ".cc") << R"cpp(
using u64=unsigned long long;
constexpr u64 bias=0x300000000ull;
constexpr u64 base=bias+)cpp" << rows.at(0).at("va") << R"cpp(ull;
struct State {
  u64 x0=10,x1=11,x2=19,x3=77,x30=0,tp=12,effect=0;
  unsigned stop,attempts=0,observed=0;
  void access(unsigned rt) {
    constexpr unsigned registers[]{0,1,0,31,31,1,2,31,31};
    if(attempts>=9 || registers[attempts]!=rt || observed!=attempts+1) throw 1;
    if(attempts++==stop) throw 2;
  }
  u64 read_tpidr_el0(unsigned rt){access(rt);return tp;}
  u64 read_cntvct_el0(unsigned rt){access(rt);return 41;}
  void write_tpidr_el0(unsigned rt,u64 value){access(rt);tp=value;}
  void system_instruction(unsigned selector,unsigned rt,u64 value){
    if(selector!=(rt==1?0x5ba9u:0x43a8u) || value!=(rt==1?33:0))throw 6;
    access(rt);effect+=value+1;
  }
  u64 system_result(unsigned selector,unsigned rt){
    if(selector!=(rt==2?0x4c18u:0x4418u))throw 7;
    access(rt);return effect+10;
  }
};
struct Env {
  State& s;
  bool returned=false;
  u64 image_load_bias() const {return bias;}
  void observe_system_site(u64 pc,unsigned word) {
    constexpr unsigned words[]{0xd53bd040,0xd53bd041,0xd51bd040,0xd53be05f,0xd51bd05f,
                               0xd50b7521,0xd5298302,0xd508751f,0xd528831f};
    const auto i=s.observed++;
    if(i>=9 || word!=words[i] || pc!=base+(i?4*(i+1):0))throw 3;
  }
  bool call(State&,u64 pc,u64 target){
    if(pc!=base+4 || target!=77 || s.x0!=12 || s.x30!=base+8)throw 4;
    s.tp=33;return true;
  }
  void return_to(State&,u64 address){if(address!=base+8)throw 5;returned=true;}
};
void run(State& s,Env& env){
)cpp" << body << R"cpp(
}
int main(){
  for(unsigned stop=0;stop<=9;++stop){
    State s; s.stop=stop; Env env{s};
    try{run(s,env);}catch(int e){if(e!=2 || stop==9)return 1;}
    constexpr u64 expected_tp[]{12,33,33,12,12,0,0,0,0,0};
    if(s.attempts!=(stop==9?9:stop+1) || env.returned!=(stop==9) ||
       s.x2!=(stop>6?44:19) || s.effect!=(stop>7?35:stop>5?34:0) ||
       s.x0!=(stop?12:10) || s.x1!=(stop>1?33:11) || s.tp!=expected_tp[stop])return 2;
  }
}
)cpp";
  RunTo({"ccache", compiler, "-std=c++20", "-c", name + ".cc", "-o", name + "-host.o"});
  RunTo({compiler, name + "-host.o", "-o", name + "-host"});
  RunTo({"./" + name + "-host"});
}

int main(int argc, char** argv) try {
  Require(argc == 4, "expected CLI, C++ compiler and include directory");
  for (auto tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                    "qemu-aarch64"}) {
    if (!Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto cli = fs::canonical(argv[1]).string();
  Workspace workspace;
  CheckWriterTails(cli, argv[2], argv[3]);
  CheckPairSnapshots(cli, argv[2], argv[3]);
  for (bool big : {false, true}) CheckOpenSystemAccess(cli, argv[2], big);
  // The guest has no runtime using its thread pointer. Capture all three
  // live general registers after the write, read and reset sequence.
  std::ofstream("guest.S") << R"(
.text
.global _start
_start:
  mov x0,#0x1234
  bl exchange
  sub sp,sp,#32
  stp x0,x1,[sp]
  str x2,[sp,#16]
  mov x0,#1
  mov x1,sp
  mov x2,#24
  mov x8,#64
  svc #0
  mov x0,#0
  mov x8,#93
  svc #0
.type exchange,%function
exchange:
  msr tpidr_el0,x0
  mrs x1,tpidr_el0
  add x1,x1,#7
  mrs xzr,tpidr_el0
  msr tpidr_el0,xzr
  mrs x2,tpidr_el0
  ret
.size exchange,.-exchange
.type preserved,%function
preserved:
  mrs x19,cntvct_el0
  ret
.size preserved,.-preserved
.type status,%function
status:
  mrs x0,fpcr
  mrs x1,fpsr
  msr fpsr,xzr
  msr fpcr,x0
  ret
.size status,.-status
.type timestamp,%function
timestamp:
  mrs x0,cntvct_el0
  mrs x1,cntvct_el0
  sub x0,x1,x0
  ret
.size timestamp,.-timestamp
)";
  RunTo({"ccache", "aarch64-linux-gnu-gcc", "-c", "guest.S", "-o", "guest.o"});
  RunTo({"aarch64-linux-gnu-ld", "-static", "guest.o", "-o", "guest"});
  RunTo({"qemu-aarch64", "guest"}, "expected");
  RunTo({cli, "d", "guest", "-o", "out", "--require-complete", "--json"},
        "report", 3);
  const auto manifest = Json::parse(Read("out/manifest.json"));
  Require(manifest.at("written") == 3 && manifest.at("refused") == 1,
          manifest.dump());
  string body;
  for (const auto& row : manifest.at("entries")) {
    if (row.at("symbol") == "preserved") {
      Require(row.at("refused") == "preserved_register_modified", row.dump());
      continue;
    }
    const auto text = Read(fs::path("out") / row.at("source").get<string>());
    Require(!row.contains("scalar_projection"), text);
    if (row.at("symbol") == "exchange") {
      Require(row.at("id") == "function_0", row.dump());
      body = text;
    } else if (row.at("symbol") == "status") {
      const auto control = text.find("s.read_fpcr(0)");
      const auto status = text.find("s.read_fpsr(1)");
      const auto clear = text.find("s.write_fpsr(31, 0ull)");
      const auto restore = text.find("s.write_fpcr(0, s.x0)");
      Require(control < status && status < clear && clear < restore &&
                  restore != string::npos,
              text);
    } else {
      const auto first = text.find("s.read_cntvct_el0(0)");
      const auto second = text.find("s.read_cntvct_el0(1)");
      Require(first < second && second != string::npos, text);
    }
  }
  std::ofstream host("host.cc");
  host << R"cpp(
#include <cstdint>
#include <cstdio>
#include <initializer_list>
        using u64 = std::uint64_t;
        struct RegisterState {
          u64 x0 = 0x1234, x1 = 88, x2 = 99, pointer = 77;
          unsigned calls = 0, fault = 0;
          void check(unsigned rt) {
            constexpr unsigned order[]{0, 1, 31, 31, 2};
            if (calls >= 5 || rt != order[calls]) throw 1;
            if (++calls == fault) throw 2;
          }
          u64 read_tpidr_el0(unsigned rt) {
            check(rt);
            return pointer;
          }
          void write_tpidr_el0(unsigned rt, u64 value) {
            check(rt);
            pointer = value;
          }
        };
      )cpp"
       << body << R"cpp(
    int main() {
      for (unsigned fault = 1; fault <= 5; ++fault) {
        RegisterState s;
        s.fault = fault;
        try {
          function_0(s);
          return 1;
        } catch (int n) {
          if (n != 2 || s.calls != fault || s.x0 != 0x1234 || s.x2 != 99 ||
              s.x1 != (fault <= 2 ? 88 : 0x123b) ||
              s.pointer != (fault == 1   ? 77
                            : fault <= 4 ? 0x1234
                                         : 0))
            return 2;
        }
      }
      RegisterState s;
      function_0(s);
      if (s.calls != 5 || s.pointer != 0) return 3;
      for (u64 value : {s.x0, s.x1, s.x2})
        for (unsigned i = 0; i < 8; ++i) std::putchar((value >> (8 * i)) & 255);
    }
  )cpp";
  host.close();
  RunTo({"ccache", argv[2], "-std=c++20", "-c", "host.cc", "-o", "host.o"});
  RunTo({argv[2], "host.o", "-o", "host"});
  RunTo({"./host"}, "actual");
  Require(Read("expected").size() == 24 && Read("expected") == Read("actual"),
          body);
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}

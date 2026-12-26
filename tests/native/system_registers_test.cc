// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>

#include "cli_fixture.h"

namespace fs = std::filesystem;
using namespace cli_fixture;
using Json = nlohmann::json;

int main(int argc, char** argv) try {
  Require(argc == 3, "expected CLI and C++ compiler");
  for (auto tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                    "qemu-aarch64"}) {
    if (!Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto cli = fs::canonical(argv[1]).string();
  Workspace workspace;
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

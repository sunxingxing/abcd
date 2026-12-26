// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <array>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Assemble;
using floating_guest::Export;
using floating_guest::Function;
using floating_guest::Source;
using floating_guest::Tools;
using floating_guest::Write;
using std::string;
using std::to_string;

void Prefetch(const Tools& tools) {
  // Observe the ordered callback stream: these hints leave the registers unchanged.
  Assemble("prefetch", Function("hints", R"(prfm pldl1keep,[x1,#32760]
prfum pstl1strm,[x1,#-256]
prfm plil1keep,[x1,w2,sxtw #3]
prfm pldl2keep,[sp,x2,lsl #3]
prfm pldl3keep,.-16
prfm #24,[x1,#8]
.inst 0xf8a2f838
prfum #24,[x1,#1]
ret)"));
  const string host = R"(
#include <cstdio>
#include "abcd/arm64/prefetch.h"
using u64 = unsigned long long;
struct RegisterState {
    u64 x1=4096, x2=0x12345678fffffffeull, sp=8192;
    u64 function_address(unsigned) const {return 65536;}
    void prefetch(u64 address,unsigned code) {
        std::printf("%llu %u\n",address,code);
    }
    void range_prefetch(u64 address,abcd::arm64::PrefetchRange range,unsigned code) {
        std::printf("%llu %d %d %u %u %u\n",address,range.length,range.stride,
                    range.count,range.reuse.value_or(0),code);
    }
};
)";
  constexpr std::uint64_t metadata = 0x12345678fffffffeull;
  const std::vector<string> base{"36856 0", "3840 17", "4080 8", to_string(8192 + 8 * metadata) + " 2", "65536 4"};
  for (bool intent : {false, true}) {
    for (bool ranges : {false, true}) {
      string profile = "arm64";
      if (intent) profile += "+pcdphint";
      if (ranges) profile += "+rprfm";
      const auto folder = "prefetch-" + profile;
      const auto rows = Export(tools, "prefetch.o", folder, 0, profile);
      Require(rows.size() == 1 && !rows.at(0).contains("frame_slots") && !rows.at(0).contains("scalar_projection"),
              profile + ": " + rows.dump());
      const auto text = Source(folder, rows.at(0));
      Write("hint.cc", host + text + "\nint main(){RegisterState s;function_0(s);}\n");
      RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-I", tools.include, "-c", "hint.cc", "-o", "hint.o"});
      RunChecked({tools.compiler, "hint.o", "-o", "hint"});
      auto expected = base;
      if (intent) expected.emplace_back("4104 24");
      if (ranges) expected.emplace_back("4096 -2 577881 58368 536870912 56");
      const auto output = RunChecked({"./hint"});
      std::istringstream stream(output);
      std::vector<string> actual;
      for (string line; std::getline(stream, line);) actual.push_back(line);
      Require(actual == expected, profile + ": unexpected hint callbacks\n" + output + "\n" + text);
    }
  }
}

void Concurrent(const Tools& tools, const fs::path& fixture) {
  constexpr std::array bodies{
      "ldaddal x1,x0,[x3]",
      "1: ldaxr x0,[x3]\nadd x1,x0,#1\nstlxr w2,x1,[x3]\ncbnz w2,1b",
      "1: ldar x0,[x3]\nadd x1,x0,#1\nmov x2,x0\ncasal x0,x1,[x3]\neor x2,x0,x2\ncbnz x2,1b",
  };
  string program;
  for (std::size_t i = 0; i < bodies.size(); ++i)
    program += Function("counter" + to_string(i), string("dmb ish\n") + bodies[i] + "\ndmb ish\nret");
  Assemble("counter", program, false, "armv8.1-a");
  const auto rows = Export(tools, "counter.o", "counter-out", 0, "arm64+lse");
  Require(rows.size() == bodies.size(), rows.dump());
  auto code = cli_fixture::Read(fixture);
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    Require(row.at("symbol") == "counter" + to_string(i), row.dump());
    const auto source = Source("counter-out", row);
    unsigned barriers = 0;
    for (auto pos = source.find("s.data_memory_barrier("); pos != string::npos;
         pos = source.find("s.data_memory_barrier(", pos + 1))
      ++barriers;
    Require(barriers == 2, source);
    if (i != 0) {
      const auto end = source.find("} while (");
      Require(end != string::npos && source.find("do {") < end, source);
    }
    code += "\n" + source;
  }
  // Only the exclusive and compare-exchange loops must retry after interference.
  code += "\nint main(){\n";
  for (std::size_t i = 0; i < rows.size(); ++i)
    code += "exercise(" + rows.at(i).at("id").get<string>() + (i ? ",true" : ",false") + ");\n";
  Write("counter.cc", code + "}\n");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-pthread", "-O2", "-c", "counter.cc", "-o", "counter-host.o"});
  RunChecked({tools.compiler, "-pthread", "counter-host.o", "-o", "counter"});
  RunChecked({"./counter"});
  std::cout << "Recovered counters: 3 algorithms, 4 threads, 16384 unique old values each\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_memory_observers_test abcd host_cxx");
  const fs::path compiler = argv[2];
  const auto native = fs::canonical(__FILE__).parent_path();
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(),
                    (native.parent_path().parent_path() / "include").string(), {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", tools.compiler.c_str(), tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  Prefetch(tools);
  Concurrent(tools, native / "concurrent_state.inc");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

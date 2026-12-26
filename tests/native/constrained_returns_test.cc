// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"
#include "mixed_conversions.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Assemble;
using floating_guest::Capture;
using floating_guest::Export;
using floating_guest::Function;
using floating_guest::Json;
using floating_guest::Source;
using floating_guest::Tools;
using floating_guest::Write;
using std::string;
using std::to_string;
using std::uint64_t;
using Inputs = std::set<uint64_t>;

struct Case {
  string body;
  unsigned answer;
  unsigned width = 0;
  unsigned boundary = 0;

  unsigned Expected(uint64_t input) const {
    if (!boundary) return answer;
    // W comparisons ignore the upper half. Only the newly admitted value
    // can produce a one in the relaxed unsigned-bound cases.
    if (width == 32) input = static_cast<std::uint32_t>(input);
    return input == boundary;
  }
};

std::vector<Case> Cases() {
  std::vector<Case> cases;
  std::vector<Case> relaxed;
  for (unsigned width : {8u, 16u, 32u, 64u}) {
    const string prefix = width == 8 ? "cbb" : width == 16 ? "cbh" : "cb";
    const string reg = width == 64 ? "x" : "w";
    for (const string op : {"lt", "ge", "gt"}) {
      const unsigned answer = op == "lt" ? 1 : 0;
      cases.push_back({prefix + op + " " + reg + "0," + reg + "zr,1f\nmov x0,#" + to_string(answer) +
                       "\nret\n1: ubfx x0,x0,#" + to_string(width - 1) + ",#1\nret", answer});
    }
    if (width < 32) continue;
    for (unsigned bit = 1; bit <= 5; ++bit) {
      const auto body = [&](unsigned limit) {
        return "cblo " + reg + "0,#" + to_string(limit) + ",1f\nmov " + reg + "0,#0\nret\n1: lsr " +
               reg + "0," + reg + "0,#" + to_string(bit) + "\nret";
      };
      const auto boundary = 1u << bit;
      cases.push_back({body(boundary), 0});
      relaxed.push_back({body(boundary + 1), 0, width, boundary});
    }
    const auto mask = "and " + reg + "0," + reg + "0,#1";
    const auto one = "mov " + reg + "0,#1";
    for (const string op : {"eq", "ne"}) {
      const auto& taken = op == "eq" ? mask : one;
      const auto& fall = op == "eq" ? one : mask;
      cases.push_back({"cb" + op + " " + reg + "0,#37,1f\n" + fall + "\nret\n1: " + taken + "\nret", 1});
    }
  }
  Require(cases.size() == 26 && relaxed.size() == 10, "CMPBR inventory");
  cases.insert(cases.end(), relaxed.begin(), relaxed.end());
  return cases;
}

Inputs Values() {
  Inputs values{0, 1, 30, 31, 32, 36, 37, 38, 62, 63, 64, 65, 0x8000000080008080ull, UINT64_MAX};
  for (unsigned bit : {1, 2, 3, 4, 5, 7, 8, 15, 16, 31, 32, 63}) {
    const auto power = uint64_t{1} << bit;
    values.insert({power - 1, power, power + 1});
    if (bit <= 5) values.insert((uint64_t{1} << 32) + power);
  }
  return values;
}

void Link(const string& output, bool big, floating_guest::Args objects) {
  floating_guest::Args args{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=0x400000",
                            "-o", output};
  args.insert(args.end(), objects.begin(), objects.end());
  RunChecked(args);
}

bool SupportsCompareBranch(bool big) {
  using floating_guest::mixed_conversions::IllegalInstruction;
  const auto emulator = floating_guest::Emulator(big);
  Assemble("feature_probe", Function("_start", "mov x0,#0\ncbeq x0,#0,1f\nbrk #0\n1: mov x8,#93\nsvc #0"),
           big, "armv9.6-a");
  Link("feature_probe", big, {"feature_probe.o"});
  const auto word = floating_guest::Word(floating_guest::Text("feature_probe.o"), 4);
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "--defined-only", "feature_probe"}));
  uint64_t pc = 0;
  unsigned found = 0;
  for (string line; std::getline(symbols, line);) {
    if (!line.ends_with(" T _start")) continue;
    pc = std::stoull(line, nullptr, 16) + 4;
    ++found;
  }
  Require(found == 1 && pc >= 0x400000 &&
              floating_guest::Word(floating_guest::Text("feature_probe"), pc - 0x400000) == word,
          "linked CMPBR probe does not match object");
  if (!IllegalInstruction(emulator)) return true;

  // A SIGILL elsewhere in the program must not disable the real differential.
  const auto step = RunChecked({emulator, "-help"}).find("-one-insn-per-tb") != string::npos
                        ? "-one-insn-per-tb" : "-singlestep";
  Write("fault.trace", "");
  Require(IllegalInstruction(emulator, step), "expected SIGILL on CMPBR replay");
  const auto trace = Read("fault.trace");
  const std::regex address(R"(\bPC=([0-9a-fA-F]+))");
  unsigned hits = 0;
  uint64_t last = 0;
  for (std::sregex_iterator it(trace.begin(), trace.end(), address), end; it != end; ++it) {
    last = std::stoull((*it)[1].str(), nullptr, 16);
    if (last == pc) ++hits;
  }
  Require(hits == 1 && last == pc, "SIGILL outside CMPBR probe\n" + trace);
  std::cout << emulator << " CMPBR unavailable: " << floating_guest::Version(big) << '\n';
  return false;
}

string Guest(const string& object, bool big, std::size_t count, const Inputs& values) {
  const auto size = count * values.size() * values.size();
  std::ostringstream assembly;
  assembly << ".text\n.global _start\n_start:\nadr x9,results\n";
  for (std::size_t i = 0; i < count; ++i) {
    assembly << "adr x10,inputs\nmov x11,#" << values.size() << "\n1: ldr x14,[x10],#8\n"
             << "adr x12,inputs\nmov x13,#" << values.size() << "\n2: ldr x15,[x12],#8\n"
             << "mov x16,#0\n3: mov x0,x14\nmov x1,x15\nlsl x17,x16,#28\nmsr nzcv,x17\nbl direct" << i << '\n';
    // Read flags before the first instruction that updates them.
    assembly << R"(mrs x2,nzcv
cmp x2,x17
b.ne failed
cmp x1,x15
b.ne failed
cmp x0,#1
b.hi failed
cbz x16,4f
cmp x0,x18
b.ne failed
4: mov x18,x0
add x16,x16,#1
cmp x16,#16
b.ne 3b
strb w0,[x9],#1
subs x13,x13,#1
b.ne 2b
subs x11,x11,#1
b.ne 1b
)";
  }
  assembly << "adr x1,results\nldr x2,=" << size << R"(
mov x8,64
1: mov x0,1
svc 0
cmp x0,0
b.le 2f
add x1,x1,x0
subs x2,x2,x0
b.ne 1b
mov x0,0
2: mov x8,93
svc 0
failed: mov x0,1
mov x8,93
svc 0
.ltorg
.balign 8
inputs:
.quad )";
  for (auto value : values) assembly << (value == *values.begin() ? "" : ",") << value;
  assembly << "\n.bss\nresults: .skip " << size << '\n';
  Assemble("compare_driver", assembly.str(), big);
  Link("compare_guest", big, {"compare_driver.o", object});
  return Capture({floating_guest::Emulator(big), "-cpu", "max", "compare_guest"}, size);
}

string Host(const Tools& tools, const string& folder, const Json& rows, const std::vector<Case>& cases,
            const Inputs& values) {
  std::ostringstream cpp;
  cpp << R"(#include <cstdio>
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState { u64 x0,x1; bool n,z,c,v; };
)";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& row = rows.at(i);
    const auto& test = cases[i];
    Require(row.at("symbol") == "direct" + to_string(i), row.dump());
    const auto code = Source(folder, row);
    if (!test.boundary) {
      const auto& inputs = row.at("scalar_projection").at("inputs");
      Require(inputs.is_array() && inputs.empty(), test.body + "\n" + row.dump());
      Require(code.find("return " + to_string(test.answer) + "u") != string::npos &&
                  code.find("if (") == string::npos, test.body + "\n" + code);
    }
    cpp << code << '\n';
  }
  cpp << "int main() {\nvoid (*cases[])(RegisterState&) = {";
  for (const auto& row : rows) cpp << row.at("id").get<string>() << ',';
  cpp << "};\nconst u64 inputs[] = {";
  for (auto value : values) cpp << value << "ull,";
  cpp << R"(};
  for (auto run : cases) for (auto a : inputs) for (auto b : inputs) {
    unsigned decision = 0;
    for (unsigned flags = 0; flags < 16; ++flags) {
      RegisterState s{a,b,bool(flags&8),bool(flags&4),bool(flags&2),bool(flags&1)};
      run(s);
      if (s.x0 > 1 || s.x1 != b || (s.n*8+s.z*4+s.c*2+s.v) != flags) return 1;
      if (flags && decision != s.x0) return 2;
      decision = s.x0;
    }
    if (std::putchar(int(decision)) == EOF) return 3;
  }
}
)";
  Write("constrained.cc", cpp.str());
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-c", "constrained.cc", "-o", "constrained-host.o"});
  RunChecked({tools.compiler, "constrained-host.o", "-o", "constrained-host"});
  return Capture({"./constrained-host"}, cases.size() * values.size() * values.size());
}

void Compare(const Tools& tools, bool big, bool have_emulator) {
  const string stem = big ? "constrained-be" : "constrained-le";
  const auto cases = Cases();
  const auto values = Values();
  string code;
  for (std::size_t i = 0; i < cases.size(); ++i)
    code += Function("direct" + to_string(i), cases[i].body);
  Assemble(stem, code, big, "armv9.6-a");
  const auto object = stem + ".o";
  const auto disabled = Export(tools, object, stem + "-off", 3, "arm64+hbc");
  Require(disabled.size() == cases.size(), stem + ": disabled form count");
  for (const auto& row : disabled)
    Require(row.at("refused") == "requires_cmpbr" && !row.contains("source"), stem + ": " + row.dump());
  const auto rows = Export(tools, object, stem, 0, "arm64+cmpbr");
  Require(rows.size() == cases.size(), stem + ": enabled form count");
  const auto host = Host(tools, stem, rows, cases, values);
  const bool native = have_emulator && SupportsCompareBranch(big);
  const auto guest = native ? Guest(object, big, cases.size(), values) : string{};
  std::size_t index = 0;
  for (const auto& test : cases) {
    for (auto a : values) {
      const auto expected = static_cast<char>(test.Expected(a));
      for (auto b : values) {
        if (host.at(index) != expected || (native && guest.at(index) != expected)) {
          throw std::runtime_error(stem + ": " + test.body + "\nx0=" + to_string(a) + " x1=" + to_string(b) +
                                   " expected=" + to_string(expected) + " host=" + to_string(host.at(index)) +
                                   (native ? " guest=" + to_string(guest.at(index)) : ""));
        }
        ++index;
      }
    }
  }
  std::cout << stem << ": " << cases.size() << " forms, " << index * 16 << " host executions, "
            << (native ? index * 16 : 0) << " direct guest executions\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_constrained_returns_test abcd host_cxx");
  const fs::path compiler = argv[2];
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(), {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "aarch64-linux-gnu-nm",
                           "aarch64-linux-gnu-objcopy", "qemu-aarch64", tools.compiler.c_str(), tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const bool have_big = cli_fixture::Available("qemu-aarch64_be");
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  if (!have_big && evidence && *evidence) {
    std::cerr << "missing qemu-aarch64_be for coverage\n";
    return 77;
  }
  cli_fixture::Workspace workspace;
  Compare(tools, false, true);
  if (!have_big) std::cout << "missing qemu-aarch64_be, skipping big-endian guest execution\n";
  Compare(tools, true, have_big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "floating_guest.h"

#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Tools;
using std::string;
using std::to_string;

struct Probe {
  string setup, body;
  unsigned offset, bytes;
};

std::vector<Probe> Probes() {
  std::vector<Probe> probes;
  for (unsigned shift = 0; shift <= 3; ++shift) {
    const string suffix = shift == 0 ? "b" : shift == 1 ? "h" : "";
    const string reg = shift == 3 ? "x" : "w";
    const string load = shift == 3 ? "ldr x2" : "ldrs" + (shift == 2 ? "w" : suffix) + " x2";
    for (unsigned scale : {0u, shift}) {
      const auto amount = " #" + to_string(scale);
      for (const string index : {"x1,lsl" + amount, "w1,uxtw" + amount, "w1,sxtw" + amount}) {
        // Nonzero upper bits distinguish extension from full-register indexing.
        const string setup = "add x0,x20,#48\n" + string(index.starts_with("x") ? "mov x1,#3\n" :
            index.starts_with("w1,s") ? "mov w1,#-3\n" : "mov x1,#3\nmovk x1,#17,lsl #32\n");
        for (bool local : {false, true}) {
          const string base = local ? "x9" : "x0";
          const string address = ",[" + base + "," + index + "]\n";
          const string prefix = local ? "add x9,x0,x3\n" : "";
          const unsigned distance = 3u << scale;
          const unsigned origin = local ? 56 : 48;
          const unsigned offset = index.starts_with("w1,s") ? origin - distance : origin + distance;
          // The store consumes its own index, then the load replaces it.
          probes.push_back({setup, prefix + load + address + "str" + suffix + " " + reg + "1" +
                            address + "ldr" + suffix + " " + reg + "1" + address, offset, 1u << shift});
          // Store and replace the base itself. The address must use its old value.
          probes.push_back({setup, prefix + load + address + "str" + suffix + " " + reg +
                            (local ? "9" : "0") + address + "ldr" + suffix + " " + reg +
                            (local ? "9" : "0") + address + (local ? "mov x0,x9\n" : ""), offset, 1u << shift});
        }
      }
      if (!shift) break;
    }
  }
  probes.push_back({"add x0,x20,#48\nlsr x0,x0,#1\nmov x1,#3\n",
                    "ldr x2,[x0,x0]\nstr x0,[x0,x0]\nldr x0,[x0,x0]\n", 48, 8});
  return probes;
}

void Compare(const Tools& tools, bool big) {
  auto probes = Probes();
  const auto dynamic = probes.size();
  const string setup = "add x0,x20,#48\nmov x1,#3\n";
  probes.push_back({setup, "add x9,x0,#8\nldr x2,[x9,xzr]\nstr x1,[x9,wzr,sxtw #3]\n"
                           "ldr x1,[x9,xzr,lsl #3]\n", 56, 8});
  probes.push_back({setup, "ldr x2,[x0,wzr,uxtw #3]\nstr w1,[x0,#4]\nldr x1,[x0,xzr]\n", 48, 8});
  const string stem = big ? "indexed_be" : "indexed_le";
  string program;
  // The original BLR transfers directly to the snapshot code. Capture
  // the state at the call boundary, before any callee changes registers.
  string driver = ".text\n.global _start\n_start:\nadr x20,results\nadr x21,inputs\n";
  string initial;
  for (unsigned i = 0; i < 96; ++i) initial += static_cast<char>(i * 37 + 11);
  floating_guest::Write(stem + "-inputs", initial);
  for (unsigned i = 0; i < probes.size(); ++i) {
    const auto name = "probe" + to_string(i);
    program += floating_guest::Function(name, probes[i].body + "blr x5\nret");
    driver += "mov x3,#8\nadr x5,1f\n" + probes[i].setup;
    for (unsigned offset = 0; offset < 96; offset += 16) {
      driver += "ldp x6,x7,[x21,#" + to_string(offset) + "]\nstp x6,x7,[x20,#" + to_string(offset) + "]\n";
    }
    driver += "stp x20,x0,[x20,#96]\nstr x1,[x20,#112]\nb " + name +
              "\n1: stp x0,x1,[x20,#120]\nstr x2,[x20,#136]\nadd x20,x20,#144\n";
  }
  floating_guest::Assemble(stem, program, big);
  auto expected = floating_guest::Execute(stem, stem + ".o", driver, probes.size() * 144, big);
  floating_guest::Write("expected", expected);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-o", stem + ".so", stem + ".o"});
  const auto rows = floating_guest::Export(tools, stem + ".so", stem, 3);
  Require(rows.size() == probes.size(), stem + ": missing probes");

  std::ostringstream host;
  host << "#define ABCD_TEST_ACCESS_TRACE\n" << cli_fixture::Read(tools.include) << R"cpp(
#include "abcd/native/guest_field.h"
#include <fstream>
#include <iostream>
struct State : RegisterState {
  u64 origin = 0;
  template<unsigned Bits> auto load_le(u64 a, bool stack, bool tag) {
    return RegisterState::load_le<Bits>(a - origin, stack, tag);
  }
  template<unsigned Bits> auto load_be(u64 a, bool stack, bool tag) {
    return RegisterState::load_be<Bits>(a - origin, stack, tag);
  }
  template<unsigned Bits> void store_le(u64 a, u64 data, bool stack, bool tag) {
    RegisterState::store_le<Bits>(a - origin, data, stack, tag);
  }
  template<unsigned Bits> void store_be(u64 a, u64 data, bool stack, bool tag) {
    RegisterState::store_be<Bits>(a - origin, data, stack, tag);
  }
};
const unsigned char* snapshot;
)cpp" << "constexpr bool big = " << big << ";\n" << R"cpp(
u64 word(unsigned offset) {
  u64 value = 0;
  for (unsigned j = 0; j < 8; ++j)
    value |= u64(snapshot[offset + j]) << (8 * (big ? 7-j : j));
  return value;
}
unsigned calls;
State normal_return_of(u64 target, State s, unsigned) {
  ++calls;
  if (target != 16 || s.accesses != 3 || s.x0 != word(120) ||
      s.x1 != word(128) || s.x2 != word(136)) throw 1;
  for (unsigned i = 0; i < 96; ++i) if (s.memory[i] != snapshot[i]) throw 2;
  return s;
}
void return_to(u64, const State&) {}
struct Trace : RegisterState::AccessObserver {
  unsigned offset, width, count = 0;
  bool overlap;
  void Before(const RegisterState&, u64 address, unsigned bytes, bool write, std::array<u64, 2>) override {
    const bool partial = overlap && count == 1;
    if (count >= 3 || address != offset + (partial ? 4 : 0) || bytes != (partial ? 4 : width) ||
        write != (count == 1)) throw 5;
    ++count;
  }
};
int main() {
  std::ifstream file("expected", std::ios::binary);
  unsigned char data[144];
  auto check = [&](unsigned i, unsigned offset, unsigned width, bool overlap, auto run) {
    if (!file.read(reinterpret_cast<char*>(data), sizeof(data))) throw 3;
    snapshot = data;
    for (int fault : {-1, 0, 1, 2}) {
      State s;
      Trace trace;
      trace.offset = offset; trace.width = width; trace.overlap = overlap;
      s.observer = &trace; s.fault = fault;
      s.origin = word(96); s.x0 = word(104); s.x1 = word(112); s.x3 = 8; s.x5 = 16;
      for (unsigned j = 0; j < 96; ++j) s.memory[j] = j * 37 + 11;
      const auto original = s.memory;
      calls = 0;
      try { run(s); if (calls != 1 || fault >= 0 || trace.count != 3) throw 4; }
      catch (int e) {
        if (e != 1 || fault < 0 || calls || trace.count != unsigned(fault + 1) ||
            s.x0 != word(104) || s.x1 != word(112) || s.x2 != (fault ? word(136) : 0)) {
          std::cerr << "probe" << i << " fault " << fault << " mismatch " << e << '\n';
          throw;
        }
        for (unsigned j = 0; j < 96; ++j)
          if (s.memory[j] != (fault == 2 ? snapshot[j] : original[j])) throw 6;
      }
    }
  };
)cpp";
  for (unsigned i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    Require(row.at("symbol") == "probe" + to_string(i) && row.contains("reading"), row.dump());
    const auto code = cli_fixture::Read(std::filesystem::path(stem) / row.at("reading").at("path").get<string>());
    if (i < dynamic) {
      Require(code.find("].load_") != string::npos && code.find("].store_") != string::npos, code);
    } else {
      const auto& base = row.at("reading").at("entry_bases").at(0);
      Require(base.at("register") == 0 && !base.at("indexed") && base.at("read") && base.at("write") &&
              !base.contains("strides_bytes"), base.dump());
      if (i == dynamic)
        Require(base.at("repeated_access").at("displacement") == 8 &&
                base.at("repeated_access").at("sites") == 3, base.dump());
      else
        Require(!base.contains("fixed_access") && !base.contains("members") &&
                !base.contains("repeated_access"), base.dump());
    }
    host << "check(" << i << ", " << probes[i].offset << ", " << probes[i].bytes << ", "
         << (i == dynamic + 1) << ", [](State& s) { unsigned site;\n" << code << "\n});\n";
  }
  floating_guest::Write("compare.cc", host.str() + "}\n");
  const auto include = std::filesystem::path(tools.include).parent_path().parent_path().parent_path() / "include";
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", include.string(), "-c", "compare.cc", "-o", "compare.o"});
  RunChecked({tools.compiler, "compare.o", "-o", "compare"});
  RunChecked({"./compare"});
  std::cout << stem << ": " << probes.size() << " QEMU snapshots matched\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "expected abcd, compiler and memory fixture");
  const Tools tools{std::filesystem::absolute(argv[1]).string(), argv[2],
                    std::filesystem::absolute(argv[3]).string(), {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           "qemu-aarch64", "qemu-aarch64_be"}) {
    if (!cli_fixture::Available(tool)) return 77;
  }
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) Compare(tools, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

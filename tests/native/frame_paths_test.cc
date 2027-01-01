// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {
using cli_fixture::Require;
using floating_guest::Tools;
using std::string;
using std::to_string;

struct Paths {
  std::vector<string> valid, invalid;

  void Add(bool safe, const string& body) {
    (safe ? valid : invalid).push_back(body);
  }
};

Paths FixedPaths() {
  Paths paths;
  paths.valid = {
      "sub sp,sp,#16\nstur x19,[sp,#1]\nmov x19,x0\nldur x19,[sp,#1]\nadd sp,sp,#16\nret",
      "ldr h31,[x0]\nstr b31,[x1]\nret",
      "fmov v8.d[1],x0\nret",
      "str d8,[sp,#-16]!\nfmov s8,w1\nldr d8,[sp],#16\nret",
      "stp d8,d9,[sp,#-16]!\ncbz x0,1f\nfmov d9,x1\n1: ldp d8,d9,[sp],#16\nret",
      "sub sp,sp,#16\ncbz x0,1f\nstr x0,[sp]\n1: add sp,sp,#16\nret",
      "sub sp,sp,#16\n1: str x0,[sp]\nsub x0,x0,#1\ncbnz x0,1b\nadd sp,sp,#16\nret",
      "cbz x0,1f\nsub sp,sp,#16\nadd sp,sp,#16\nret\n1: ret",
      "b 1f\nsub sp,sp,#16\n1: ret",
      "str x30,[sp,#-16]!\nldr xzr,[sp],#16\nret",
      // Each half of a spanning pair needs its own private storage proof.
      "sub sp,sp,#16\nstp x19,x20,[sp,#8]\nmov x19,x0\nldr x19,[sp,#8]\nadd sp,sp,#16\nret",
      "str x19,[sp,#-16]!\nldr x19,[sp,#8]\nldr x19,[sp],#16\nret",
      // Equal incoming offsets survive a join or a loop.
      "sub sp,sp,#16\ncbz x0,1f\nmov x2,#8\nb 2f\n1: mov w2,#8\n2: str x19,[sp,x2]\nmov x19,x0\nldr x19,[sp,#8]\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nmov x2,#8\n1: str x0,[sp,x2]\ncbnz x1,1b\nadd sp,sp,#16\nret",
      // Unequal offsets lose slot identity, but both reads fit in this frame.
      "sub sp,sp,#16\nmov x2,#8\ncbz x1,1f\nmov w2,#0\n1: ldr x0,[sp,x2]\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nmov x2,#8\n1: ldr x0,[sp,x2]\nmov x2,#0\ncbnz x1,1b\nadd sp,sp,#16\nret",
      // Paired restores, aliases and conditional paths.
      "cbz x0, 1f\nmov x16, x0\n1:\nstp x29, x30, [sp, #-16]!\nmov x29, x0\nmov x30, x0\nldp x29, x30, [sp], #16\nret",
      "stp x29, x30, [sp, #-16]!\nmov w29, w0\nmov w30, w0\nldp x29, x30, [sp], #16\nret",
      "stp x29, x30, [sp, #-16]!\nmov x29, sp\nmov x30, x0\nldp x29, x30, [sp], #16\nstp x29, x30, [sp, #-16]!\nmov w30, w0\nldp x29, x30, [sp], #16\nret",
      "sub sp, sp, #16\nstr x19, [sp]\ncbz x0, 1f\nmov x19, x1\nmov x2, x19\n1:\nldr x19, [sp]\nadd sp, sp, #16\nret",
      "sub sp, sp, #16\nstr x20, [sp]\ncbz x0, 2f\n1:\nmov x20, x1\nmov x2, x20\nsub x0, x0, #1\ncbnz x0, 1b\n2:\nldr x20, [sp]\nadd sp, sp, #16\nret",
      "sub sp, sp, #16\ncbnz x0, 1f\nstp x21, x22, [sp]\nmov x21, x1\nmov x22, x2\nmov x3, x22\nldp x21, x22, [sp]\n1:\nadd sp, sp, #16\nret",
  };
  paths.invalid = {
      "ldr h8,[x0]\nret",
      "str d8,[sp,#-16]!\nfmov d8,x1\nstr b31,[sp,#7]\nldr d8,[sp],#16\nret",
      "fmov d8,x0\nret",
      "fmov s15,w0\nret",
      "str x8,[sp,#-16]!\nfmov d8,x0\nldr d8,[sp],#16\nret",
      "str d8,[sp,#-16]!\nfmov d8,x0\nldr x8,[sp],#16\nret",
      "str d8,[sp,#-16]!\nfmov d8,x0\nldr s8,[sp],#16\nret",
      "str d8,[sp,#-16]!\nfmov d8,x0\nstr w0,[sp,#4]\nldr d8,[sp],#16\nret",
      "stp d8,d9,[sp,#-16]!\nfmov d8,x0\nldp d9,d8,[sp],#16\nret",
      "sub sp,sp,#16\nmov x2,#0\nfmov x2,d0\nldr x0,[sp,x2]\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nret",
      "sub sp,sp,#8\nstr x0,[sp]\nadd sp,sp,#8\nret",
      "add sp,sp,#16\nsub sp,sp,#16\nret",
      "stur x1,[sp,#-8]\nret",
      "sub sp,sp,#16\ncbz x0,1f\nadd sp,sp,#16\n1: ret",
      "sub sp,sp,#16\ncbnz x0,.-4\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\ncbz x0,1f\nadd sp,sp,#16\nret\n1: ret",
      "str x0,[x19],#8\nret",
      "ldp x0,x30,[sp]\nret",
      "ldr w19,[x3]\nret",
      "ldr x18,[x3]\nret",
      "str x0,[x30,#-8]!\nret",
      "sub sp,sp,#16\nldp x0,x1,[sp],#32\nret",
      // Spanning stores and storage outside the private frame.
      "sub sp,sp,#16\nstp x19,x20,[sp,#8]\nmov x20,x0\nldr x20,[sp,#16]\nadd sp,sp,#16\nret",
      "str x19,[sp],#-16\nmov x19,x0\nldr x19,[sp]\nadd sp,sp,#16\nret",
      "str x19,[sp,#-16]!\nmov x19,x0\nadd sp,sp,#16\nldr x19,[sp,#-16]!\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nstur x19,[sp,#9]\nmov x19,x0\nldur x19,[sp,#9]\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nstur x19,[sp,#1]\nmov x19,x0\nldur x19,[sp,#2]\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nstur x19,[sp,#1]\n1: cbz x3,2f\nstrb w0,[sp,#8]\nb 1b\n"
      "2: mov x19,x0\nldur x19,[sp,#1]\nadd sp,sp,#16\nret",
      "str x19,[sp,#-16]!\nstr x0,[x19,#8]!\nldr x19,[sp],#16\nret",
      "1:\nsub sp,sp,#16\ncbnz x0,1b\nadd sp,sp,#16\nret",
      // A conflicting predecessor or backedge invalidates an earlier offset.
      "sub sp,sp,#16\nldr x0,[sp,x2]\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nmov w2,#-1\nldr x0,[sp,w2,sxtw #3]\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nmov x2,#8\ncbz x1,1f\nmov w2,#9\n1: ldr x0,[sp,x2]\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nmov x2,#8\n1: ldr x0,[sp,x2]\nmov x2,#9\ncbnz x1,1b\nadd sp,sp,#16\nret",
      "str x19,[sp,#-16]!\nmov x2,#8\ncbz x1,1f\nmov w2,#0\n1: ldr x19,[sp,x2]\nadd sp,sp,#16\nret",
      "str x19,[sp,#-16]!\nmov x2,#0\n1: ldr x19,[sp,x2]\nmov x2,#8\ncbnz x1,1b\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nmov x2,#8\nldr x2,[sp,x2]\nldr x0,[sp,x2]\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nmov x2,#8\nldp x0,x2,[sp]\nldr x0,[sp,x2]\nadd sp,sp,#16\nret",
      "sub sp,sp,#16\nmov x2,#8\nldr x0,[x2],#8\nldr x0,[sp,x2]\nadd sp,sp,#16\nret",
      "str x19,[sp,#-16]!\nmov x2,#7\nstrb w0,[sp,x2]\nmov x19,x0\nldr x19,[sp],#16\nret",
      // Reversed pairs, partial saves and missing restores.
      "stp x29, x30, [sp, #-16]!\nmov x29, x0\nldp x30, x29, [sp], #16\nret",
      "sub sp, sp, #16\nstr w29, [sp]\nstr w30, [sp, #8]\nmov x29, x0\nmov x30, x0\nldr w29, [sp]\nldr w30, [sp, #8]\nadd sp, sp, #16\nret",
      "stp x29, x30, [sp, #-16]!\nmov x29, x0\nldp x29, x30, [sp], #16\nstr x0, [sp, #-16]!\nldr x29, [sp]\nadd sp, sp, #16\nret",
      "cbz x0, 1f\nmov x29, x0\n1:\nmov x30, x0\nret",
      "sub sp, sp, #16\ncbz x0, 1f\nstr x19, [sp]\n1:\nmov x19, x1\nldr x19, [sp]\nadd sp, sp, #16\nret",
      "sub sp, sp, #16\nstr x19, [sp]\nmov x19, x1\ncbz x0, 1f\nldr x19, [sp]\n1:\nadd sp, sp, #16\nret",
      "sub sp, sp, #16\nstr x19, [sp]\ncbz x0, 2f\n1:\nmov x19, x1\nstr x19, [sp]\nsub x0, x0, #1\ncbnz x0, 1b\n2:\nldr x19, [sp]\nadd sp, sp, #16\nret",
      "sub sp, sp, #16\nstr x20, [sp]\ncbz x0, 2f\n1:\nmov x20, x1\nstr x20, [x2]\nsub x0, x0, #1\ncbnz x0, 1b\n2:\nldr x20, [sp]\nadd sp, sp, #16\nret",
  };

  // Only the second slot retains the entry value in both predecessor orders.
  for (const string branch : {"cbz x0,1f\nmov x19,x1\n1:", "cbnz x0,1f\nb 2f\n1: mov x19,x1\n2:"}) {
    const auto head = "sub sp,sp,#16\nstr x19,[sp,#8]\n" + branch + " str x19,[sp]\n";
    paths.valid.push_back(head + "ldr x19,[sp,#8]\nadd sp,sp,#16\nret");
    paths.invalid.push_back(head + "ldr x19,[sp]\nadd sp,sp,#16\nret");
  }
  paths.invalid.insert(paths.invalid.end(), {
      "str x19,[sp,#-16]!\n1: cbnz x0,2f\nldr x19,[sp],#16\nret\n2: strb w1,[sp,#7]\nb 1b",
      "str x19,[sp,#-16]!\nmov x19,x0\nstr x0,[x1]\nldr x19,[sp],#16\nret",
      "str x19,[sp,#-16]!\nmov w19,w0\nadd sp,sp,#16\nsub sp,sp,#16\nldr x19,[sp],#16\nret",
      "str x19,[sp]\nmov x19,x0\nldr x19,[sp]\nret",
      "stp x29,x30,[sp,#-16]!\nmov x29,sp\nldp x30,x29,[sp],#16\nret",
  });
  return paths;
}

void SweepOverlaps(Paths& paths) {
  struct Store {
    string instruction;
    unsigned width;
  };
  const Store stores[]{{"sturb w1", 1}, {"sturh w1", 2}, {"stur w1", 4}, {"stur x1", 8}};
  for (const auto& [instruction, width] : stores) {
    for (unsigned slot = 8; slot < 16; ++slot) {
      const auto save = slot == 8 ? "str x19,[sp,#8]" : "stur x19,[sp,#" + to_string(slot) + "]";
      const auto load = slot == 8 ? "ldr x19,[sp,#8]" : "ldur x19,[sp,#" + to_string(slot) + "]";
      for (unsigned start = 0; start <= 24; ++start) {
        const auto body = "sub sp,sp,#32\n" + save + "\nmov x19,x0\n" + instruction +
                          ",[sp,#" + to_string(start) + "]\n" + load + "\nadd sp,sp,#32\nret";
        paths.Add(start + width <= slot || start >= slot + 8, body);
      }
    }
  }
}

void PathOracle(Paths& paths) {
  // Model each path independently with distinct bytes, without joining any solver facts.
  const std::vector<std::uint8_t> original{1, 2, 3, 4, 5, 6, 7, 8};
  struct Write {
    string instruction;
    unsigned start;
    std::vector<std::uint8_t> bytes;
  };
  const Write writes[]{
      {"nop", 0, {}},
      {"str x19,[sp]", 0, original},
      {"str x19,[sp,#8]", 8, original},
      {"str xzr,[sp]", 0, std::vector<std::uint8_t>(8)},
      {"strb wzr,[sp,#7]", 7, {0}},
      {"sturh wzr,[sp,#7]", 7, {0, 0}},
      {"str wzr,[sp,#12]", 12, {0, 0, 0, 0}},
  };
  const auto restored = [&](const Write& write, unsigned offset) {
    std::array<std::uint8_t, 16> frame{};
    std::copy(original.begin(), original.end(), frame.begin());
    std::copy(original.begin(), original.end(), frame.begin() + 8);
    std::copy(write.bytes.begin(), write.bytes.end(), frame.begin() + write.start);
    return std::equal(original.begin(), original.end(), frame.begin() + offset);
  };
  for (const auto& left : writes) {
    for (const auto& right : writes) {
      for (unsigned offset : {0u, 8u}) {
        const auto body = "stp x19,x19,[sp,#-16]!\ncbz x0,1f\n" + left.instruction + "\nb 2f\n1: " +
                          right.instruction + "\n2: mov x19,x0\nldr x19,[sp,#" + to_string(offset) +
                          "]\nadd sp,sp,#16\nret";
        paths.Add(restored(left, offset) && restored(right, offset), body);
      }
    }
  }
}

void CheckPaths(const Tools& tools) {
  auto paths = FixedPaths();
  SweepOverlaps(paths);
  PathOracle(paths);
  Require(paths.valid.size() == 521 && paths.invalid.size() == 457, "incomplete frame path catalog");
  string program;
  std::size_t count = 0;
  for (const auto* group : {&paths.valid, &paths.invalid})
    for (const auto& body : *group)
      program += floating_guest::Function("path" + to_string(count++), body);
  floating_guest::Assemble("paths", program);
  const auto rows = floating_guest::Export(tools, "paths.o", "paths-out", 3);
  Require(rows.size() == paths.valid.size() + paths.invalid.size(), "unexpected path count: " + to_string(rows.size()));
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    const bool valid = i < paths.valid.size();
    const auto& body = valid ? paths.valid[i] : paths.invalid[i - paths.valid.size()];
    Require(row.at("symbol") == "path" + to_string(i) && row.contains("source") == valid &&
                (valid || row.contains("refused")), row.dump() + "\n" + body);
  }
  std::cout << "Frame paths: " << paths.valid.size() << " accepted, " << paths.invalid.size() << " refused\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: native_frame_paths_test abcd");
  const Tools tools{std::filesystem::absolute(argv[1]).string(), {}, {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  CheckPaths(tools);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

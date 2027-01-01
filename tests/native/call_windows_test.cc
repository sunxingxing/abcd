// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <array>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Export;
using floating_guest::Tools;
using floating_guest::Write;
using Json = nlohmann::json;
using std::string;
using std::uint64_t;

void Assemble(const string& stem, std::string_view program, bool big) {
  Write(stem + ".S", program);
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", stem + ".S", "-o", stem + ".o"});
}

void Link(const string& stem, const string& name, bool big, bool strip) {
  std::vector<string> args{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "--no-eh-frame-hdr",
                           "-o", name, stem + ".o"};
  if (strip) args.push_back("-s");
  RunChecked(args);
}

std::vector<string> Sources(const string& folder, const Json& rows) {
  std::vector<string> result;
  for (const auto& row : rows) result.push_back(floating_guest::Source(folder, row));
  return result;
}

void Reject(const Tools& tools, const string& name, const string& output) {
  const auto rows = Export(tools, name, output, 3);
  Require(rows.empty(), output + ": " + rows.dump());
}

uint64_t Field(const string& bytes, std::size_t offset, unsigned width, bool big) {
  uint64_t value = 0;
  for (unsigned i = 0; i < width; ++i) {
    const auto byte = static_cast<unsigned char>(bytes.at(offset + (big ? i : width - 1 - i)));
    value = (value << 8) | byte;
  }
  return value;
}

void SetField(string& bytes, std::size_t offset, unsigned width, uint64_t value, bool big) {
  for (unsigned i = 0; i < width; ++i) {
    bytes.at(offset + (big ? width - 1 - i : i)) = static_cast<char>(value & 255);
    value >>= 8;
  }
}

string WithoutSections(string image, bool big) {
  SetField(image, 40, 8, 0, big);  // e_shoff
  SetField(image, 58, 6, 0, big);  // e_shentsize, e_shnum, e_shstrndx
  return image;
}

constexpr auto window_layout = R"(ENTRY(_start)
PHDRS {
  low PT_LOAD FLAGS(5);
  main PT_LOAD FLAGS(5);
  high PT_LOAD FLAGS(5);
}
SECTIONS {
  .low 0x400000 : { *(.low) } :low
  .main 0x440000 : { *(.main) } :main
  .high 0x480000 : { *(.high) } :high
}
)";

constexpr auto window_program = R"(.section .main,"ax"
.global _start
.type _start,%function
_start:
str x30,[sp,#-16]!
bl lower
adr x9,upper
blr x9
bl other
ldr x30,[sp],#16
ret
.size _start,.-_start
.global probe
probe:
mov x0,#40
bl _start
sub sp,sp,#32
stp x0,x1,[sp]
stp x2,x30,[sp,#16]
mov x0,#1
mov x1,sp
mov x2,#32
mov x8,#64
svc #0
mov x0,#0
mov x8,#93
svc #0
.section .high,"ax"
.type upper,%function
upper:
add x0,x0,#1
b lower
.size upper,.-upper
.type other,%function
other:
mov x1,x30
ret
.size other,.-other
.section .low,"ax"
.type lower,%function
lower:
mov x2,x30
ret
.size lower,.-lower
)";

void CompareExecution(const Tools& tools, const string& name, const std::vector<string>& sources) {
  // Link the untyped probe outside the closure rooted at _start.
  RunChecked({"aarch64-linux-gnu-ld", "-EL", "-T", "windows.ld", "-o", name, "windows.o", "-e", "probe"});
  const auto guest = floating_guest::Capture({"qemu-aarch64", name}, 32);
  string host = R"(#include <cstdio>
#include <cstdlib>
using u64=unsigned long long;
struct RegisterState {
  u64 x0=40,x1=0,x2=0,x9=0,x30=0x440024,sp=16,slot=0;
  template<unsigned bits> void store_le(u64 a,u64 v,bool stack,bool tag){
    if(bits!=64 || a || !stack || !tag) std::abort();
    slot=v;
  }
  template<unsigned bits> u64 load_le(u64 a,bool stack,bool tag){
    if(bits!=64 || a || !stack || !tag) std::abort();
    return slot;
  }
};
)";
  for (const auto& source : sources) host += source + "\n";
  host += R"(int main(){
  RegisterState s;
  function_1(s);
  u64 values[]={s.x0,s.x1,s.x2,s.x30};
  return s.sp!=16 || std::fwrite(values,8,4,stdout)!=4;
}
)";
  Write("windows.cc", host);
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-c", "windows.cc", "-o", "windows-host.o"});
  RunChecked({tools.compiler, "windows-host.o", "-o", "windows-host"});
  const auto observed = floating_guest::Capture({"./windows-host"}, 32);
  Require(guest == observed, name + ": register snapshot differs from QEMU");
  constexpr std::array<uint64_t, 4> expected{41, 0x440014, 0x440010, 0x440024};
  for (std::size_t i = 0; i < expected.size(); ++i)
    Require(Field(guest, i * 8, 8, false) == expected[i], name + ": unexpected snapshot field " + std::to_string(i));
}

void ExecutionWindows(const Tools& tools, bool big) {
  const string name = big ? "windows-be" : "windows-le";
  Write("windows.ld", window_layout);
  Assemble("windows", window_program, big);
  std::vector<string> link{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-T", "windows.ld", "-o", name, "windows.o"};
  RunChecked(link);
  const auto reference = Export(tools, name, name + "-symbols", 0);
  const auto expected = Sources(name + "-symbols", reference);
  constexpr std::array addresses{0x400000, 0x440000, 0x480000, 0x480008};
  constexpr std::array evidence{"direct_call", "entry", "register_call", "direct_call"};
  Require(reference.size() == addresses.size(), name + ": " + reference.dump());
  for (std::size_t i = 0; i < reference.size(); ++i)
    Require(reference.at(i).at("va") == addresses[i], name + ": " + reference.at(i).dump());
  Require(expected.at(2).find("return function_0(s);") != string::npos, name + ": " + expected.at(2));

  link.push_back("-s");
  RunChecked(link);
  const auto raw = Read(name);
  const auto programs = Field(raw, 32, 8, big);
  Require(Field(raw, 56, 2, big) == 3, name + ": expected three program headers");
  const auto upper = programs + 112;
  Require(Field(raw, upper + 16, 8, big) == 0x480000, name + ": wrong upper segment");
  struct Mutation {
    const char* tag;
    unsigned offset, width;
    uint64_t value;
  };
  constexpr Mutation mutations[]{
      {"data", 4, 4, 4}, {"writable", 4, 4, 7}, {"partial", 32, 8, 8}, {"hole", 16, 8, 0x490000},
  };
  std::vector<string> actual;
  for (bool bare : {false, true}) {
    const auto output = name + (bare ? "-bare" : "-sections");
    const auto image = bare ? WithoutSections(raw, big) : raw;
    Write(name, image);
    const auto rows = Export(tools, name, output, 0);
    Require(rows.size() == reference.size(), output + ": " + rows.dump());
    actual = Sources(output, rows);
    for (std::size_t i = 0; i < rows.size(); ++i) {
      const auto& row = rows.at(i);
      Require(row.at("evidence") == evidence[i] && row.at("va") == reference.at(i).at("va") &&
                  row.at("size") == reference.at(i).at("size") && actual.at(i) == expected.at(i),
              output + ": " + row.dump() + " differs from " + reference.at(i).dump());
    }
    for (const auto& change : mutations) {
      auto changed = image;
      SetField(changed, upper + change.offset, change.width, change.value, big);
      Write(name, changed);
      Reject(tools, name, output + "-" + change.tag);
    }
  }
  if (!big) CompareExecution(tools, name, actual);

  const auto sections = Field(raw, 40, 8, big);
  const auto end = sections + 64 * Field(raw, 60, 2, big);
  auto high = sections;
  while (high < end && Field(raw, high + 16, 8, big) != 0x480000) high += 64;
  Require(high < end, name + ": missing high section");
  auto changed = raw;
  SetField(changed, high + 24, 8, Field(raw, programs + 8, 8, big), big);
  Write(name, changed);
  Reject(tools, name, name + "-mismatch");
}

void SparseOffsets(const Tools& tools, bool big) {
  constexpr unsigned gap = 1024 * 1024;
  const string prefix = big ? "sparse-be-" : "sparse-le-";
  for (bool valid : {true, false}) {
    const auto name = prefix + (valid ? "valid" : "bad");
    const auto program = ".text\n.global _start\n_start:\nb 1f\n.space " + std::to_string(gap) +
                         ",255\n1: " + (valid ? "ret\n" : "sub sp,sp,#16\nret\n");
    Assemble("runs", program, big);
    Link("runs", name, big, true);
    const auto rows = Export(tools, name, name + "-out", valid ? 0 : 3);
    Require(rows.size() == 1, name + ": " + rows.dump());
    const auto& row = rows.at(0);
    if (valid) {
      Require(row.at("size") == gap + 8 && row.at("instructions") == 2, name + ": " + row.dump());
    } else {
      Require(row.at("refused") == "unbalanced_stack" && row.at("byte_offset") == gap + 8,
              name + ": " + row.dump());
    }
  }
}

void BoundedOwners(const Tools& tools, bool big) {
  const string stem = big ? "owners-be" : "owners-le";
  struct Case {
    const char* tag;
    unsigned length, extra_objects;
    bool before, after;
    bool resolver = false, unsized_alias = false;
  };
  constexpr Case cases[]{
      {"object", 12, 0, true, true}, {"resolver", 12, 0, true, true, true},
      {"unsized_alias", 12, 0, true, false, true, true}, {"partial", 5, 0, true, true},
      {"empty", 0, 0, false, false}, {"outside", 4096, 0, false, false},
      {"200", 12, 200, true, true}, {"201", 12, 201, true, true}, {"402", 12, 402, true, true}};
  for (const auto& test : cases) {
    const auto name = stem + "-" + test.tag;
    const string owner = test.resolver ? "%gnu_indirect_function" : "%object";
    const string label = test.unsized_alias ? ".global declared\n.type declared,%function\ndeclared:\n" : "";
    string declarations;
    for (unsigned i = 0; i < test.extra_objects; ++i) {
      const auto id = "block" + std::to_string(i);
      declarations += ".global " + id + "\n.type " + id + ",%object\n" + id +
                      ":\nnop\n.size " + id + ",4\n";
    }
    // All three destinations decode as returning code. Only the middle
    // target belongs to a symbol, including its longer same-address alias.
    Assemble(name, R"(.text
.global caller
.type caller,%function
caller:
str x30,[sp,#-16]!
bl .Lbefore
bl .Linside
bl .Lafter
ldr x30,[sp],#16
ret
.size caller,.-caller
.Lbefore:
add x0,x0,#1
ret
.global reserved
.type reserved,)" + owner + R"(
reserved:
)" + label + R"(
.global shorter
.type shorter,%object
shorter:
ret
.size shorter,4
.Linside:
add x0,x0,#2
ret
.size reserved,)" + std::to_string(test.length) + "\n" + declarations + R"(
.Lafter:
add x0,x0,#3
ret
)", big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-s",
                "-o", name, name + ".o"});
    const auto rows = Export(tools, name, name + "-out", 3);
    const auto& caller = rows.at(0);
    Require(caller.at("symbol") == "caller" && caller.at("refused") == "unresolved_call_target",
            rows.dump());
    const auto& calls = caller.at("call_summary").at("calls");
    Require(calls.size() == 3 && !calls[1].contains("function") &&
            !calls[1].contains("called_prefix"), rows.dump());
    for (auto index : {0u, 2u}) {
      const bool bounded = index == 0 ? test.before : test.after;
      Require(calls[index].contains("function") == bounded, rows.dump());
      if (!bounded) continue;
      const auto& target = rows.at(calls[index].at("function").get<unsigned>());
      Require(target.at("evidence") == "direct_call" && target.at("size") == 8 &&
              target.contains("source"), rows.dump());
    }
  }
}

void EntryRanges(const Tools& tools, bool big) {
  struct Case {
    const char* tag;
    const char* branch;
    const char* call;
    unsigned reachable;
  };
  constexpr Case cases[]{
      {"intact", "cbz x0,done", "bl helper", 3},
      {"interior", "cbz x0,done", "bl _start+8", 0},
      {"gap", "b done", "bl helper", 2},
      {"indirect", "cbz x0,done", "blr x0", 0},
      {"cycle", "b helper", "bl helper", 0},
      {"outside", "cbz x0,done", "bl _start+4096", 0},
  };
  const string prefix = big ? "entry-be-" : "entry-le-";
  for (const auto& test : cases) {
    const auto name = prefix + test.tag;
    const string program = string(".text\n.type helper,%function\nhelper:\n") + test.branch +
        "\nadd x0,x0,#1\ndone:\nret\n.size helper,.-helper\n.balign 64\n.global _start\n"
        ".type _start,%function\n_start:\nstr x30,[sp,#-16]!\n" + test.call +
        "\nldr x30,[sp],#16\nret\n.size _start,.-_start\n";
    Assemble("seed", program, big);
    std::vector<string> expected;
    if (test.reachable) {
      Link("seed", name, big, false);
      const auto folder = name + "-symbols";
      expected = Sources(folder, Export(tools, name, folder, 0));
    }
    Link("seed", name, big, true);
    const auto raw = Read(name);
    for (bool bare : {false, true}) {
      const auto output = name + (bare ? "-bare" : "-sections");
      Write(name, bare ? WithoutSections(raw, big) : raw);
      if (!test.reachable) {
        Reject(tools, name, output);
        continue;
      }
      const auto rows = Export(tools, name, output, 0);
      Require(rows.size() == 2 && rows.at(0).at("size") == 12 && rows.at(0).at("evidence") == "direct_call" &&
                  rows.at(1).at("size") == 16 && rows.at(1).at("evidence") == "entry" &&
                  rows.at(0).at("instructions") == test.reachable,
              output + ": " + rows.dump());
      Require(Sources(output, rows) == expected, output + ": stripped and symbolized sources differ");
    }
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_call_windows_test abcd host_cxx");
  namespace fs = std::filesystem;
  const fs::path compiler = argv[2];
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(), {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "qemu-aarch64",
                           tools.compiler.c_str(), tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) BoundedOwners(tools, big);
  for (bool big : {false, true}) ExecutionWindows(tools, big);
  for (bool big : {false, true}) SparseOffsets(tools, big);
  for (bool big : {false, true}) EntryRanges(tools, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

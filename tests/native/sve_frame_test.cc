// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_guest.h"

#include <sstream>

namespace {
using namespace sve_predicate_guest;

struct Caller {
  const char* name;
  const char* callee;
  unsigned base;
  int scale;
  bool safe;
};

// [0,64) is scratch, [64,72) holds the caller's return address.
constexpr Caller callers[] = {
    {"positive", "forward", 0, 1, true}, {"one_into_link", "forward", 1, 1, false},
    {"negative", "backward", 32, -1, true}, {"one_below", "backward", 31, -1, false},
    {"boundary", "at_base", 32, 0, true}, {"crosses_link", "at_base", 33, 0, false},
    {"via_tail", "relay", 0, 1, true}, {"unsafe_tail", "relay", 1, 1, false}};

string Program(bool caller_first) {
  const auto writer = [](const char* name, int scale) {
    return Function(name, "str p0,[x0,#" + to_string(scale) + ",mul vl]\nadd x0,x0,#1\nret");
  };
  const auto leaves = writer("forward", 1) + writer("backward", -1) + writer("at_base", 0) +
                      Function("relay", "b forward");
  string wrappers;
  for (auto p : callers)
    wrappers += Function(p.name, "sub sp,sp,#80\nstr x30,[sp,#64]\nadd x0,sp,#" + to_string(p.base) +
                         "\nbl " + p.callee + "\nldr x30,[sp,#64]\nadd sp,sp,#80\nret");
  return caller_first ? wrappers + leaves : leaves + wrappers;
}

constexpr auto state = R"cpp(
#include "abcd/arm64/scalable_predicate_memory.h"
#include <cstdio>
#include <cstdlib>
using u64 = std::uint64_t;
struct RegisterState {
  unsigned bits, stop;
  u64 sp = 80, x30 = 12345, x0 = 0, link = 0;
  unsigned steps = 0, queries = 0;
  std::array<std::uint8_t, 64> frame{};
  std::array<std::uint8_t, 32> predicate{};
  template<unsigned Width> void save(u64 addr, u64 value, bool, bool) {
    if (Width != 64 || addr != 64 || link || sp != 0 || value != 12345) std::abort();
    link = value;
  }
  template<unsigned Width> u64 restore(u64 addr, bool, bool) {
    if (Width != 64 || addr != 64 || steps != bits/64 || sp != 0) std::abort();
    return link;
  }
  template<unsigned W> void store_le(u64 a, u64 v, bool s, bool b) { save<W>(a,v,s,b); }
  template<unsigned W> void store_be(u64 a, u64 v, bool s, bool b) { save<W>(a,v,s,b); }
  template<unsigned W> u64 load_le(u64 a, bool s, bool b) { return restore<W>(a,s,b); }
  template<unsigned W> u64 load_be(u64 a, bool s, bool b) { return restore<W>(a,s,b); }
  unsigned sve_vector_bits() {
    if (++queries != 1 || link != 12345 || x30 == link) std::abort();
    return bits;
  }
  u64 begin_sve_predicate_memory(abcd::arm64::ScalablePredicateAddress addr) {
    if (!addr.store || addr.stack || addr.base != x0) std::abort();
    return addr.base + addr.byte_offset;
  }
  std::span<const std::uint8_t> read_sve_predicate(unsigned reg, unsigned width) {
    if (reg || width != bits) std::abort();
    return {predicate.data(), bits/64};
  }
  void store_sve_predicate_byte(u64 address, unsigned ordinal, std::uint8_t value) {
    if (ordinal != steps++) std::abort();
    if (ordinal == stop) throw 42;
    frame.at(address + ordinal) = value;
  }
};
)cpp";

string Host(const Target& target, const Json& rows) {
  std::ostringstream out;
  out << state;
  std::map<string, string> ids;
  for (const auto& row : rows) {
    const auto name = row.at("symbol").get<string>();
    bool safe = true;
    for (auto p : callers) if (name == p.name) safe = p.safe;
    Require(ids.emplace(name, row.at("id").get<string>()).second, row.dump());
    if (!safe) {
      Require(row.at("refused") == "unproven_callee" && row.at("recovery_level") != "strict", row.dump());
      continue;
    }
    Require(row.at("recovery_level") == "strict" && row.at("semantic_verification").at("strict") == true,
            row.dump());
    out << target.Source(row) << '\n';
  }
  Require(ids.size() == std::size(callers) + 4, rows.dump());
  out << "struct Case { void (*run)(RegisterState&); unsigned base; int scale; };\nCase cases[] = {\n";
  for (auto p : callers) {
    const auto& id = ids.at(p.name);
    if (p.safe) out << '{' << id << ',' << p.base << ',' << p.scale << "},\n";
  }
  out << R"cpp(};
int main(int argc, char** argv) {
  if (argc != 2) return 2;
  const unsigned bits = std::atoi(argv[1]), bytes = bits/64;
  for (auto [run, base, scale] : cases) {
    for (unsigned stop = 0; stop <= bytes; ++stop) {
      RegisterState s{bits, stop};
      for (unsigned i=0; i<bytes; ++i) s.predicate[i] = 3*i + 1;
      try {
        run(s);
        if (stop != bytes || s.sp != 80 || s.x30 != 12345 || s.x0 != base+1 || s.steps != bytes)
          std::abort();
      } catch (int error) {
        if (error != 42 || stop == bytes || s.sp != 0 || s.x30 == 12345 || s.x0 != base ||
            s.steps != stop+1) std::abort();
      }
      std::array<std::uint8_t, 64> expected{};
      const int start = int(base) + scale * int(bytes);
      for (unsigned i=0; i<stop; ++i) expected.at(start+i) = 3*i+1;
      if (s.frame != expected || s.link != 12345 || s.queries != 1) std::abort();
      if (stop == bytes) {
        if (std::fwrite(s.frame.data(), 1, s.frame.size(), stdout) != s.frame.size()) std::abort();
        std::putchar(s.x0);
      }
    }
  }
}
)cpp";
  return out.str();
}

string Guest() {
  std::ostringstream out;
  out << ".text\n.global _start\n_start:\nadr x19,output\nadr x20,input\nrdvl x0,#1\nstr x0,[x19],#8\n";
  for (auto p : callers) {
    if (!p.safe) continue;
    out << "sub x21,sp,#80\nstp xzr,xzr,[x21]\nstp xzr,xzr,[x21,#16]\n"
           "stp xzr,xzr,[x21,#32]\nstp xzr,xzr,[x21,#48]\nldr p0,[x20]\nbl " << p.name <<
           "\nsub x0,x0,x21\ncmp x0,#" << p.base + 1 << "\nb.ne failed\n"
           "sub x2,sp,#80\ncmp x2,x21\nb.ne failed\nmov x2,#64\n"
           "1: ldrb w3,[x21],#1\nstrb w3,[x19],#1\nsubs x2,x2,#1\nb.ne 1b\nstrb w0,[x19],#1\n";
  }
  out << "adr x1,output\nsub x2,x19,x1\nmov x0,#1\nmov x8,#64\nsvc #0\ncmp x0,x2\n"
         "b.ne failed\nmov x0,#0\nb done\nfailed: mov x0,#1\ndone: mov x8,#93\nsvc #0\n"
         ".section .rodata\ninput:\n";
  for (unsigned i = 0; i < 32; ++i) out << ".byte " << i * 3 + 1 << '\n';
  out << ".bss\n.balign 8\noutput: .skip " << 8 + 65 * std::size(callers) << '\n';
  return out.str();
}

// These cases check the scope of the proof separately from guest execution.
// Every visit must have the same stack origin, and every write must fit.
void CheckOrigins(const Target& target) {
  const auto caller = [](const string& name, const string& setup, const string& callee) {
    return Function(name, "sub sp,sp,#80\nstr x30,[sp,#64]\n" + setup +
                          "\nbl " + callee + "\nldr x30,[sp,#64]\nadd sp,sp,#80\nret");
  };
  const string result = "\nadd x0,x0,#1\nret";
  const auto code =
      Function("shifted", "add x2,x0,#8\nstr p0,[x2]" + result) +
      Function("twice", "str p0,[x0]\nstr p1,[x0,#1,mul vl]" + result) +
      Function("indexed", "add x2,x0,x1\nstr p0,[x2]" + result) +
      caller("translated", "add x0,sp,#24", "shifted") +
      caller("translated_overlap", "add x0,sp,#25", "shifted") +
      caller("fits_both", "mov x0,sp", "twice") +
      caller("second_overlap", "add x0,sp,#1", "twice") +
      caller("unknown_index", "mov x0,sp", "indexed") +
      caller("conflict", "mov x0,sp\ncbz x1,1f\nadd x0,sp,#1\n1:", "twice") +
      caller("external", "", "twice");
  Assemble("origins", code, target.big);
  RunChecked({"aarch64-linux-gnu-ld", target.big ? "-EB" : "-EL", "-static", "-e", "translated",
              "-o", "origins", "origins.o"});
  const auto rows = Export(target.tools, "origins", "origins-" + target.order, 3, true);
  std::map<string, bool> expected{{"shifted", true}, {"twice", true}, {"indexed", true},
      {"translated", true}, {"translated_overlap", false}, {"fits_both", true},
      {"second_overlap", false}, {"unknown_index", false}, {"conflict", false}, {"external", false}};
  for (const auto& row : rows) {
    const auto name = row.at("symbol").get<string>();
    Require(expected.contains(name), row.dump());
    const bool strict = expected.at(name);
    Require((row.at("recovery_level") == "strict") == strict &&
            (strict || row.at("refused") == "unproven_callee"), row.dump());
    expected.erase(name);
  }
  Require(expected.empty(), "missing frame origin cases");
}

void Check(const Target& target) {
  CheckOrigins(target);
  for (bool caller_first : {false, true}) {
    Assemble("frame", Program(caller_first), target.big);
    RunChecked({"aarch64-linux-gnu-ld", target.big ? "-EB" : "-EL", "-static", "-e", "positive",
                "-o", "linked", "frame.o"});
    const auto directory = "on-" + target.order;
    const auto rows = Export(target.tools, "linked", directory, 3, true);
    target.Compile(Host(target, rows), Guest(), "frame.o");
    target.Execute([&](const string& cpu, unsigned bits, string_view guest, string_view host) {
      Require(guest.size() == 4 * 65 && guest == host, target.order + " " + cpu + " VL=" + to_string(bits));
    });
    if (!caller_first) fs::rename(directory, "leaf-first-" + target.order);
  }
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "usage: native_sve_frame_test abcd host_cxx include_dir");
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

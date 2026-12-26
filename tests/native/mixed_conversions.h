// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "floating_guest.h"

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <regex>
#include <set>

namespace floating_guest::mixed_conversions {

struct Probe {
  std::uint32_t word;
  string reference;
  unsigned bits, source;
  bool traps;
};

inline std::vector<Probe> Probes() {
  std::vector<Probe> cases;
  std::set<std::uint32_t> words;
  struct Format { const char* reg; unsigned field, width; };
  constexpr Format formats[] = {{"h0", 3, 16}, {"s0", 0, 32}, {"d0", 1, 64}};
  auto add = [&](const string& mnemonic, unsigned opcode, bool to_integer) {
    for (unsigned wide : {0u, 1u}) {
      const string integer = wide ? "x0" : "w0";
      const auto bits = 32u << wide;
      for (const auto& [reg, field, width] : formats) {
        if (bits == width) continue;
        const auto reference = to_integer ? mnemonic + " " + integer + "," + reg + "\nfmov d0,x0"
                                          : "fmov x0,d0\n" + mnemonic + " " + reg + "," + integer;
        const auto base = 0x1e200000u | (wide << 31) | (field << 22) | (opcode << 16);
        for (unsigned source : {0u, 31u}) {
          const auto word = base | (source << 5) | 31u;
          Require(words.insert(word).second, "duplicate mixed conversion");
          cases.push_back({word, reference, to_integer ? bits : width, source, to_integer});
        }
      }
    }
  };
  constexpr unsigned codes[]{10, 18, 20, 22, 26};
  for (unsigned i = 0; i < 5; ++i)
    for (char sign : string_view("su"))
      add(string("fcvt") + "npmza"[i] + sign, codes[i] + (sign == 'u'), true);
  add("scvtf", 28, false);
  add("ucvtf", 29, false);
  Require(cases.size() == 96, "mixed conversion inventory");
  return cases;
}

inline string Instruction(std::uint32_t word) {
  std::ostringstream out;
  out << ".inst 0x" << std::hex << word;
  return out.str();
}

// Signals must remain distinguishable from exit codes for this probe only.
inline bool IllegalInstruction(const string& emulator, const char* step = nullptr) {
  const auto child = fork();
  Require(child >= 0, "fork feature probe");
  if (child == 0) {
    const rlimit limit{0, 0};
    if (setrlimit(RLIMIT_CORE, &limit) != 0) _exit(126);
    if (step)
      execlp(emulator.c_str(), emulator.c_str(), "-cpu", "max", step, "-d", "cpu", "-D", "fault.trace",
             "feature_probe", static_cast<char*>(nullptr));
    else
      execlp(emulator.c_str(), emulator.c_str(), "-cpu", "max", "feature_probe", static_cast<char*>(nullptr));
    _exit(127);
  }
  int status = 0;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) throw std::runtime_error("wait for FPRCVT probe");
  if (WIFSIGNALED(status) && WTERMSIG(status) == SIGILL) return true;
  Require(WIFEXITED(status) && WEXITSTATUS(status) == 0, emulator + ": probe status " + to_string(status));
  return false;
}

inline bool Native(bool big, std::uint32_t word) {
  const auto emulator = Emulator(big);
  Assemble("feature_probe", Function("_start", Instruction(word) + "\nmov x0,#0\nmov x8,#93\nsvc #0"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=0x400000",
              "-o", "feature_probe", "feature_probe.o"});
  Require(Word(Text("feature_probe.o"), 0) == word, "feature probe instruction");
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "--defined-only", "feature_probe"}));
  std::uint64_t pc = 0;
  unsigned found = 0;
  for (string line; std::getline(symbols, line);) {
    if (!line.ends_with(" T _start")) continue;
    pc = std::stoull(line, nullptr, 16);
    ++found;
  }
  Require(found == 1 && pc >= 0x400000 && Word(Text("feature_probe"), pc - 0x400000) == word,
          "linked feature probe instruction");
  if (!IllegalInstruction(emulator)) return true;
  const auto help = RunChecked({emulator, "-help"});
  const auto step = help.find("-one-insn-per-tb") != string::npos ? "-one-insn-per-tb" : "-singlestep";
  Write("fault.trace", "");
  Require(IllegalInstruction(emulator, step), "expected SIGILL on single-step replay");
  const auto trace = Read("fault.trace");
  const std::regex pattern(R"(\bPC=([0-9a-fA-F]+))");
  unsigned hits = 0;
  std::uint64_t last = 0;
  for (std::sregex_iterator it(trace.begin(), trace.end(), pattern), end; it != end; ++it) {
    last = std::stoull((*it)[1].str(), nullptr, 16);
    if (last == pc) ++hits;
  }
  Require(hits == 1 && last == pc, "SIGILL outside FPRCVT at " + to_string(pc) + "\n" + trace);
  std::cout << "FPRCVT unavailable: " << Version(big) << '\n';
  return false;
}

inline constexpr auto host = R"cpp(
#include <array>
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include "abcd/arm64/floating.h"
void require(bool ok, std::source_location where = std::source_location::current()) {
    if (ok) return;
    std::fprintf(stderr, "mixed check failed at line %u\n", static_cast<unsigned>(where.line()));
    std::abort();
}
using u32=unsigned;
using u64=unsigned long long;
struct RegisterState {
    std::array<std::array<u64,2>,32> vectors{};
    u64 fpcr=0, fpsr=1u<<27;
    bool merge=false;
    bool fp_merging() const { return merge; }
    void fp_trap(unsigned mask) { throw mask; }
};
)cpp";

inline constexpr auto check = R"cpp(
void check(void (*run)(RegisterState&), unsigned bits, unsigned src, bool traps) {
    auto input=std::fopen("vectors","rb");
    require(input);
    u64 x[5], ref[4];
    const auto mask=~0ull >> (64-bits);
    while(std::fread(x,8,5,input)==5) {
        require(std::fread(ref,8,4,stdin)==4 && !ref[1]);
        for (bool merge : {false,true}) {
            RegisterState s;
            s.merge=merge;
            s.fpcr=x[3];
            s.vectors[31]={0x12345678abcdef90ull,~0ull};
            s.vectors[src][0]=x[0];
            auto expected=s.vectors;
            if(!merge) expected[31]={};
            expected[31][0]=(expected[31][0]&~mask)|(ref[0]&mask);
            run(s);
            require(s.vectors==expected && s.fpsr==ref[3] && s.fpcr==x[3]);
        }
    }
    require(std::feof(input) && !std::ferror(input));
    std::fclose(input);
    if(traps) {
        RegisterState s;
        s.merge=true;
        s.fpcr=1<<8;
        s.vectors[31]={42,53};
        s.vectors[src][0]=~0ull; // NaN at every input width.
        const auto old=s.vectors;
        try { run(s); require(false); }
        catch(unsigned reason) { require(reason==1 && s.vectors==old); }
    }
}
)cpp";

inline string CheckHost(const Tools& tools, const std::vector<Probe>& cases, const Json& rows,
                        const Args& forms, std::size_t count, string_view scalar) {
  const auto stride = count * 32;
  string expected;
  expected.reserve(stride * cases.size());
  std::ostringstream code;
  code << host;
  for (const auto& row : rows) code << Source("mixed-output", row) << '\n';
  code << check << "\nint main() {\nrequire(std::freopen(\"expected\",\"rb\",stdin));\n";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& p = cases[i];
    const auto it = std::find(forms.begin(), forms.end(), p.reference);
    Require(it != forms.end(), "missing scalar sequence: " + p.reference);
    expected += scalar.substr((it - forms.begin()) * stride, stride);
    code << "check(" << rows.at(i).at("id").get<string>() << ',' << p.bits << ',' << p.source << ','
         << p.traps << ");\n";
  }
  code << "require(std::getchar()==EOF && !std::ferror(stdin));\n}\n";
  Write("expected", expected);
  Write("mixed.cc", code.str());
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include, "-c", "mixed.cc", "-o", "mixed-host.o"});
  RunChecked({tools.compiler, "mixed-host.o", "-o", "mixed-host"});
  RunChecked({"./mixed-host"});
  return expected;
}

inline void Boundaries(const Tools& tools, const std::vector<Probe>& cases) {
  string code;
  std::vector<unsigned> destinations;
  for (const auto& p : cases) {
    for (unsigned dest : {7u, 8u, 15u, 16u}) {
      code += Function("boundary" + to_string(destinations.size()), Instruction((p.word & ~31u) | dest) + "\nret");
      destinations.push_back(dest);
    }
  }
  Assemble("mixed_bounds", code);
  const auto rows = Export(tools, "mixed_bounds.o", "mixed-bounds", 3, "arm64+fprcvt");
  Require(rows.size() == destinations.size(), "mixed ABI probe count");
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    const bool preserved = destinations[i] == 8 || destinations[i] == 15;
    const auto reason = preserved ? Json("preserved_register_modified") : Json(nullptr);
    Require(row.at("symbol") == "boundary" + to_string(i) && row.value("refused", Json(nullptr)) == reason,
            row.dump());
  }
}

inline void Original(const std::vector<Probe>& cases, const std::vector<Vector>& vectors, bool big,
                     string_view expected) {
  Inputs("mixed-inputs", vectors, 4, big);
  string code = ".text\n.global _start\n_start:\nadr x20,results\nmov x23,#-1\nmov x24,#0x8000000\n";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    code += "adr x21,inputs\nmov x22,#" + to_string(vectors.size()) +
            "\n1:\nldp x0,x1,[x21],#16\nldp x2,x3,[x21],#16\nfmov d0,x0\n";
    code += cases[i].source == 31 ? "fmov d31,x0\n" : "fmov d31,x23\n";
    code += "fmov v31.d[1],x23\nmsr nzcv,x2\nmsr fpcr,x3\nmsr fpsr,x24\nmrs x3,fpcr\nbl mixed" +
            to_string(i) + "\nmrs x6,nzcv\nmrs x7,fpsr\nmrs x8,fpcr\ncmp x3,x8\nb.ne failed\n"
            "fmov x4,d31\nfmov x5,v31.d[1]\n";
    if (!cases[i].source) code += "fmov x8,d0\ncmp x0,x8\nb.ne failed\n";
    if (big) code += "rev x4,x4\nrev x5,x5\nrev x6,x6\nrev x7,x7\n";
    code += "stp x4,x5,[x20],#16\nstp x6,x7,[x20],#16\nsubs x22,x22,#1\nb.ne 1b\n";
  }
  Require(expected.size() == cases.size() * vectors.size() * 32, "mixed sequence size");
  const auto actual = Execute("mixed", "mixed.o", code, expected.size(), big);
  const auto mismatch = std::mismatch(expected.begin(), expected.end(), actual.begin()).first;
  if (mismatch == expected.end()) return;
  const auto record = static_cast<std::size_t>(mismatch - expected.begin()) / 32;
  const auto& p = cases.at(record / vectors.size());
  throw std::runtime_error(Emulator(big) + " " + Instruction(p.word) + " " + p.reference +
                           " bits=" + to_string(p.bits) + " src=" + to_string(p.source) +
                           " input=" + Json(vectors[record % vectors.size()]).dump() +
                           " guest=" + Hex(string_view(actual).substr(record * 32, 32)) +
                           " expected=" + Hex(expected.substr(record * 32, 32)));
}

inline void Compare(const Tools& tools, const Args& forms, const std::vector<Vector>& vectors, string_view scalar) {
  const auto cases = Probes();
  string program;
  for (std::size_t i = 0; i < cases.size(); ++i)
    program += Function("mixed" + to_string(i), Instruction(cases[i].word) + "\nret");
  Assemble("mixed", program);
  const string disabled = "arm64+fp16+frintts+jscvt";
  auto off = Export(tools, "mixed.o", "mixed-disabled", 3, disabled);
  auto rows = Export(tools, "mixed.o", "mixed-output", 0, "arm64+fprcvt");
  Require(off.size() == cases.size() && rows.size() == cases.size(), "mixed manifest sizes");
  for (std::size_t i = 0; i < cases.size(); ++i) {
    Require(off.at(i).at("refused") == "requires_fprcvt", off.at(i).dump());
    Require(rows.at(i).at("symbol") == "mixed" + to_string(i), rows.at(i).dump());
  }
  const auto expected = CheckHost(tools, cases, rows, forms, vectors.size(), scalar);
  Boundaries(tools, cases);
  for (bool big : {false, true}) {
    if (big) {
      if (tools.evidence.empty() && !cli_fixture::Available("qemu-aarch64_be")) continue;
      Assemble("mixed", program, true);
      auto other_off = Export(tools, "mixed.o", "mixed-be-off", 3, disabled);
      auto other = Export(tools, "mixed.o", "mixed-be", 0, "arm64+fprcvt");
      CheckEndian("mixed-output", rows, off, "mixed-be", other, other_off);
      rows = std::move(other);
      off = std::move(other_off);
    }
    const auto native = Native(big, cases.front().word);
    if (native) {
      Original(cases, vectors, big, expected);
      const auto version = Version(big);
      Evidence(tools, "mixed.o", "mixed_guest", big, rows, off, vectors.size(),
               Runtime(version, {"v31", "nzcv", "fpcr", "fpsr"}));
      std::cout << "FPRCVT guest: " << version << ' ' << rows.size() * vectors.size() << " snapshots\n";
    }
    Evidence(tools, "mixed.o", "mixed.o", big, rows, off, 2 * vectors.size(), nullptr, {}, native);
  }
  std::cout << "Mixed scalar reference sequences: " << cases.size() << " functions, "
            << cases.size() * 2 * vectors.size() << " host executions\n";
}
}  // namespace floating_guest::mixed_conversions

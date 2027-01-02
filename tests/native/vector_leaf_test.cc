// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "floating_guest.h"

namespace {
using namespace floating_guest;

void Check(const Tools& tools, bool big) {
  const string order = big ? "be" : "le";
  const auto dir = "leaf_" + order;
  const auto code =
      Function("forward", "ldr d8,[x2],#8\nstr d8,[x4],#8\nret") +
      Function("sum", "add v8.4s,v8.4s,v31.4s\nstr q8,[x4]\nret") +
      Function("broadcast", "dup v8.2d,x2\nstr d8,[x4]\nret") +
      Function("replace", "ldr d8,[x2]\nfmov d8,x3\nstr d8,[x4]\nret") +
      Function("both_replace", "ldr d8,[x2]\ncbz x1,1f\nfmov d8,x3\nb 2f\n1: fmov d8,x5\n2: str d8,[x4]\nret") +
      Function("one_replace", "ldr d8,[x2]\ncbz x1,1f\nfmov d8,x3\n1: str d8,[x4]\nret") +
      Function("backedge", "ldr d8,[x2]\n1: str d8,[x4]\nfmov d8,x3\ncbnz x1,1b\nret") +
      Function("pair_replace", "ldp q8,q31,[x2]\nmovi v8.16b,#1\nstp q8,q31,[x4]\nret") +
      Function("two_views", "ldr q8,[x2]\nstr q8,[x4]\nfmov d8,x3\nstr d8,[x5]\nret") +
      Function("fp", "fadd s8,s1,s2\nstr s8,[x4]\nret") +
      Function("too_wide", "fadd s8,s1,s2\nstr d8,[x4]\nret") +
      Function("merge", "cbz x1,1f\nmovi v8.16b,#1\nb 2f\n1: ldr q8,[x2]\n2: str q8,[x4]\nret") +
      Function("bypass_sum", "cbz x1,1f\nadd v8.4s,v8.4s,v31.4s\n1: str q8,[x4]\nret") +
      Function("half", "ins v8.d[0],x2\nstr q8,[x4]\nret") +
      Function("reverse", "ldp q8,q31,[x2]\nstp q31,q8,[x4]\nret") +
      Function("extract", "ldp q8,q31,[x2]\nstp d31,d8,[x4]\nret") +
      Function("dual", "ldr q8,[x2]\nstr q8,[x4]\nstr d8,[x3]\nret") +
      Function("mixed", "cbz x1,1f\nldr q8,[x2]\nb 2f\n1: ldr d8,[x3]\n2: str d8,[x4]\nret") +
      Function("partial", "ldr q8,[x2]\nins v8.b[2],w7\nstr h8,[x4]\nstr s8,[x3]\nret") +
      Function("lane_loop", "ldr d8,[x2]\n1: str b8,[x4]\nstr h8,[x3]\nins v8.b[1],w7\ncbnz x1,1b\nret") +
      Function("blocked", "ldr q8,[x2]\nins v8.b[0],w7\nstr b8,[x4]\nret") +
      Function("skip", "cbz x1,1f\nldr d8,[x2]\n1: str d8,[x4]\nret") +
      Function("choose", "cbz x1,1f\nldr d8,[x2]\nb 2f\n1: ldr s8,[x3]\n2: str s8,[x4]\nret") +
      Function("narrow", "cbz x1,1f\nldr d8,[x2]\nb 2f\n1: ldr s8,[x3]\n2: str d8,[x4]\nret") +
      Function("repeat", "ldr q8,[x2]\n1: str q8,[x4],#16\ncbnz x1,1b\nret") +
      Function("withdraw", "ldr q8,[x2]\n1: str q8,[x4],#16\nins v8.d[1],x7\ncbnz x1,1b\nret");
  Assemble(dir, code, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", dir + ".o", "-o", dir + ".so"});
  const auto rows = Export(tools, dir + ".so", dir, 3);
  Require(rows.size() == 26, dir);
  std::map<string, string> bodies;
  for (const auto& row : rows) {
    const auto symbol = row.at("symbol").get<string>();
    Require(row.contains("reading"), symbol + ": " + row.dump());
    const auto& reading = row.at("reading");
    auto text = Read(fs::path(dir) / reading.at("path").get<string>());
    Require(reading.at("calls").empty() && text.find("normal_return_of(") == string::npos, text);
    bodies.emplace(symbol, std::move(text));
  }
  const auto& forward = bodies.at("forward");
  for (const auto* name : {"replace", "both_replace", "one_replace", "backedge"}) {
    const auto& text = bodies.at(name);
    const bool live_load = string(name) == "one_replace" || string(name) == "backedge";
    Require((text.find("packed_v8 = s.load_") != string::npos) == live_load &&
            text.find("s.load_") != string::npos && text.find(", packed_v8,") != string::npos &&
            text.find("packed_v8 = s.vectors[8][0];") != string::npos, text);
    if (!live_load) Require(text.find("s.vectors[8] = {s.load_") != string::npos, text);
  }
  const auto& pair = bodies.at("pair_replace");
  Require(pair.find("s.vectors[8] = pair[0];") != string::npos &&
          pair.find("whole_v31 = pair[1]") != string::npos &&
          pair.find("whole_v8 = s.vectors[8];") != string::npos, pair);
  const auto& views = bodies.at("two_views");
  Require(views.find("whole_v8 = s.load_") != string::npos &&
          views.find("packed_v8 = s.vectors[8][0];") > views.find(", whole_v8,") &&
          views.find("packed_v8 = s.vectors[8][0];") != string::npos, views);
  const auto& sum = bodies.at("sum");
  Require(sum.find("whole_v8 = s.vectors[8];") < sum.find(", whole_v8,") &&
          sum.find(", whole_v8,") != string::npos, sum);
  for (const auto* name : {"broadcast", "replace", "fp"}) {
    const auto& text = bodies.at(name);
    const auto capture = text.find("packed_v8 = s.vectors[8][0];");
    Require(capture != string::npos && text.find("packed_v8", capture + 9) != string::npos, text);
  }
  const auto& merged = bodies.at("merge");
  Require(merged.find("whole_v8 = s.vectors[8];") != string::npos &&
          merged.find("whole_v8 = s.load_") != string::npos &&
          merged.find(", whole_v8,") != string::npos, merged);
  Require(forward.find("packed_v8 = s.load_") != string::npos &&
          forward.find(", packed_v8,") != string::npos, forward);
  const auto& reverse = bodies.at("reverse");
  Require(reverse.find(", whole_v31, /* field_16 */ whole_v8,") != string::npos, reverse);
  const auto& extract = bodies.at("extract");
  Require(extract.find("packed_v31 = s.vectors[31][0];") != string::npos &&
          extract.find(", packed_v31, /* field_8 */ packed_v8,") != string::npos, extract);
  const auto& dual = bodies.at("dual");
  Require(dual.find("s.vectors[8] = whole_v8;") < dual.find("packed_v8 = s.vectors[8][0];") &&
          dual.find(", whole_v8,") != string::npos && dual.find(", packed_v8,") != string::npos, dual);
  Require(bodies.at("mixed").find(", packed_v8,") != string::npos, bodies.at("mixed"));
  const auto& partial = bodies.at("partial");
  Require(partial.find("u32(packed_v8) & 65535u") != string::npos &&
          partial.find("u32(s.vectors[8][0])") != string::npos, partial);
  const auto& loop = bodies.at("lane_loop");
  Require(loop.find("u32(packed_v8) & 255u") != string::npos &&
          loop.find("u32(s.vectors[8][0]) & 65535u") != string::npos, loop);
  for (const auto* name : {"skip", "narrow", "withdraw", "blocked", "too_wide", "bypass_sum", "half"}) {
    const auto& text = bodies.at(name);
    Require(text.find("packed_v8") == string::npos && text.find("whole_v8") == string::npos &&
            text.find("s.vectors[8]") != string::npos, text);
  }
  Require(bodies.at("choose").find("u32(packed_v8)") != string::npos, bodies.at("choose"));
  Require(bodies.at("repeat").find(", whole_v8,") != string::npos, bodies.at("repeat"));
  Write("run.cc", R"cpp(
#include <array>
#include <type_traits>
#include "abcd/native/guest_field.h"
#include "abcd/native/vector.h"
using u64 = unsigned long long;
using u32 = unsigned;
using Vector = std::array<u64,2>;
unsigned step, fault;
void tick() { if (step == fault) throw 1; ++step; }
struct State {
  u64 x2=32, x4=80, x30=9;
  Vector vectors[32]{};
  template<unsigned bits> void store_)cpp" + order + R"cpp((u64 addr,Vector value,bool stack,bool tag) {
    if (step || bits!=128 || addr!=80 || stack || !tag ||
        value!=Vector{0x600000000ull,8} || vectors[8]!=value) throw 8;
    tick();
  }
  template<unsigned bits> u64 load_)cpp" + order + R"cpp((u64 addr,bool stack,bool tag) {
    if (step || bits!=64 || addr!=32 || stack || !tag) throw 2;
    tick(); return 73;
  }
  template<unsigned bits> void store_)cpp" + order + R"cpp((u64 addr,u64 value,bool stack,bool tag) {
    if (step!=1 || bits!=64 || addr!=80 || stack || !tag || value!=73 ||
        vectors[8]!=Vector{73,0} || x2!=40 || x4!=80) throw 3;
    tick();
  }
  template<unsigned bits> auto load_pair_)cpp" + order + R"cpp((u64 addr,bool stack,bool tag) {
    if (step || bits!=128 || addr!=32 || stack || !tag) throw 4;
    tick(); tick(); return std::array{Vector{73,11},Vector{29,61}};
  }
  template<unsigned bits> void store_pair_)cpp" + order + R"cpp((u64 addr,Vector a,Vector b,bool stack,bool tag) {
    if (step!=2 || bits!=128 || addr!=80 || stack || !tag || a!=Vector{29,61} ||
        b!=Vector{73,11} || vectors[31]!=a || vectors[8]!=b) throw 5;
    tick(); tick();
  }
  template<unsigned bits> void store_pair_)cpp" + order + R"cpp((u64 addr,u64 a,u64 b,bool stack,bool tag) {
    if (step!=2 || bits!=64 || addr!=80 || stack || !tag || a!=29 || b!=73 ||
        vectors[31]!=Vector{29,61} || vectors[8]!=Vector{73,11}) throw 7;
    tick(); tick();
  }
};
void return_to(u64 target,State s) {
  if (step==1 && target==9 && s.vectors[8]==Vector{0x600000000ull,8}) { ++step; return; }
  if (target!=9 || (step==2 ? s.x2!=40 || s.x4!=88 : step!=4 || s.x2!=32 || s.x4!=80)) throw 6;
  ++step;
}
void sum(State& s) {
)cpp" + sum + R"cpp(
}
void forward(State& s) {
)cpp" + forward + "\n}\nvoid reverse(State& s) {\n" + reverse +
      "\n}\nvoid extract(State& s) {\n" + extract + R"cpp(
}
int main() {
  for (fault=0; fault<2; ++fault) {
    State s;
    s.vectors[8]={0x2ffffffffull,0xfffffffe00000003ull};
    s.vectors[31]={0x400000001ull,0x200000005ull};
    step=0;
    try { sum(s); if (!fault || step!=2) return 4; }
    catch (int e) { if (e!=1 || fault || step || s.vectors[8]!=Vector{0x600000000ull,8}) return 5; }
  }
  for (auto run : {forward,reverse,extract}) {
    const unsigned count = run==forward ? 1 : 2;
    for (fault=0; fault<=2*count; ++fault) {
      State s;
      s.vectors[8]={7,3}; s.vectors[31]={6,5};
      step=0;
      try {
        run(s);
        if (step!=2*count+1 || fault!=2*count) return 1;
      } catch (int e) {
        if (e!=1 || step!=fault || fault==2*count || s.x4!=80) return 2;
        if (fault<count && (s.x2!=32 || s.vectors[8]!=Vector{7,3} || s.vectors[31]!=Vector{6,5})) return 3;
      }
    }
  }
}
)cpp");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include, "-c", "run.cc", "-o", "run.o"});
  RunChecked({tools.compiler, "run.o", "-o", "run"});
  RunChecked({"./run"});
}
}  // namespace

int main(int argc, char** argv) try {
  cli_fixture::Require(argc == 4, "expected abcd, compiler and include directory");
  const floating_guest::Tools tools{std::filesystem::absolute(argv[1]).string(), argv[2], argv[3], {}};
  for (auto tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld"})
    if (!cli_fixture::Available(tool)) return 77;
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) Check(tools, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

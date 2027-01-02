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
      Function("reverse", "ldp q8,q31,[x2]\nstp q31,q8,[x4]\nret") +
      Function("skip", "cbz x1,1f\nldr d8,[x2]\n1: str d8,[x4]\nret") +
      Function("choose", "cbz x1,1f\nldr d8,[x2]\nb 2f\n1: ldr s8,[x3]\n2: str s8,[x4]\nret") +
      Function("narrow", "cbz x1,1f\nldr d8,[x2]\nb 2f\n1: ldr s8,[x3]\n2: str d8,[x4]\nret") +
      Function("repeat", "ldr q8,[x2]\n1: str q8,[x4],#16\ncbnz x1,1b\nret") +
      Function("withdraw", "ldr q8,[x2]\n1: str q8,[x4],#16\nins v8.d[1],x7\ncbnz x1,1b\nret");
  Assemble(dir, code, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", dir + ".o", "-o", dir + ".so"});
  const auto rows = Export(tools, dir + ".so", dir, 3);
  Require(rows.size() == 7, dir);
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
  Require(forward.find("packed_v8 = s.load_") != string::npos &&
          forward.find(", packed_v8,") != string::npos, forward);
  const auto& reverse = bodies.at("reverse");
  Require(reverse.find(", whole_v31, /* field_16 */ whole_v8,") != string::npos, reverse);
  for (const auto* name : {"skip", "narrow", "withdraw"}) {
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
using u64 = unsigned long long;
using Vector = std::array<u64,2>;
unsigned step, fault;
void tick() { if (step == fault) throw 1; ++step; }
struct State {
  u64 x2=32, x4=80, x30=9;
  Vector vectors[32]{};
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
};
void return_to(u64 target,State s) {
  if (target!=9 || (step==2 ? s.x2!=40 || s.x4!=88 : step!=4 || s.x2!=32 || s.x4!=80)) throw 6;
  ++step;
}
void forward(State& s) {
)cpp" + forward + "\n}\nvoid reverse(State& s) {\n" + reverse + R"cpp(
}
int main() {
  for (unsigned count : {1u,2u}) {
    for (fault=0; fault<=2*count; ++fault) {
      State s;
      s.vectors[8]={7,3}; s.vectors[31]={6,5};
      step=0;
      try {
        (count==1 ? forward : reverse)(s);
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

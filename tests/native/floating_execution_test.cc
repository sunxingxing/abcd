// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "floating_guest.h"
#include "mixed_conversions.h"

#include <bit>
#include <cstdlib>
#include <iterator>
#include <random>

namespace {
using namespace floating_guest;
using Word64 = std::uint64_t;

struct Matrix {
  Args forms;
  Conversions conversions;
  std::size_t first_half = 0, guarded, limited, modulo;

  void Conversion(const string& instruction, bool to_integer) {
    conversions.emplace("fp" + to_string(forms.size()), to_integer);
    forms.push_back(to_integer ? instruction + "\nfmov d0,x0" : "fmov x0,d0\n" + instruction);
  }

  explicit Matrix(bool all_scales) {
    constexpr const char* conditions[]{"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
                                       "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"};
    for (const string reg : {"s", "d", "h"}) {
      if (reg == "h") first_half = forms.size();
      const auto left = reg + "0", right = reg + "1";
      forms.insert(forms.end(), {"fabs " + left + "," + right, "fneg " + left + "," + left,
          "fcmp " + left + "," + right + "\nb.vs 1f\nfneg " + left + "," + right + "\n1: nop",
          "fsqrt " + left + "," + left});
      for (unsigned width : {32u, 64u}) {
        const string integer = width == 32 ? "w0" : "x0";
        std::vector<unsigned> scales;
        for (unsigned i = 1; i <= width; ++i)
          if (all_scales || i == 1 || i == width / 2 || i == width) scales.push_back(i);
        for (char kind : string_view("su")) {
          for (char rounding : string_view("npmza"))
            Conversion(string("fcvt") + rounding + kind + " " + integer + "," + left, true);
          for (auto scale : scales)
            Conversion(string("fcvtz") + kind + " " + integer + "," + left + ",#" + to_string(scale), true);
          const auto from = kind + string("cvtf ") + left + "," + integer;
          Conversion(from, false);
          for (auto scale : scales) Conversion(from + ",#" + to_string(scale), false);
        }
      }
      forms.insert(forms.end(), {"fcvtzs xzr," + left, "fcvtzu wzr," + left + ",#32",
                                 "scvtf " + left + ",xzr", "ucvtf " + left + ",wzr,#1"});
      for (char suffix : string_view("npmzaxi"))
        forms.push_back(string("frint") + suffix + " " + left + "," + left);
      for (const string op : {"fmadd", "fmsub", "fnmadd", "fnmsub"}) {
        forms.push_back(op + " " + left + "," + left + "," + right + "," + reg + "2");
        forms.push_back(op + " " + left + "," + right + "," + reg + "2," + left);
      }
      for (const string op : {"fmin", "fmax", "fminnm", "fmaxnm", "fadd", "fsub", "fmul", "fdiv", "fnmul"})
        forms.push_back(op + " " + left + "," + left + "," + right);
      for (const string op : {"fcmp", "fcmpe"}) {
        forms.push_back(op + " " + left + "," + right);
        forms.push_back(op + " " + left + ",#0.0");
      }
      forms.push_back("fcsel " + left + "," + right + "," + right + ",gt");
      for (const string op : {"fccmp", "fccmpe"}) forms.push_back(op + " " + left + "," + right + ",#5,eq");
      for (unsigned i = 0; i < std::size(conditions); ++i) {
        forms.push_back("fcsel " + left + "," + left + "," + right + "," + conditions[i]);
        for (const string op : {"fccmp", "fccmpe"})
          forms.push_back(op + " " + left + "," + right + ",#" + to_string(15 - i) + "," + conditions[i] +
                          "\nfcsel " + left + "," + right + "," + left + ",vs");
      }
    }
    guarded = forms.size();
    forms.insert(forms.end(), {"fccmpe d0,d1,#9,eq", "fcmp d0,d1\nb.lt 1f\nfabs d0,d1\n1: nop",
                               "fcmp s0,s1\nfcsel s0,s1,s0,gt"});
    for (char dest : string_view("hsd"))
      for (char src : string_view("hsd"))
        if (dest != src) forms.push_back(string("fcvt ") + dest + "0," + src + "0");
    limited = forms.size();
    for (const string reg : {"s", "d"})
      for (const string width : {"32", "64"})
        for (char suffix : string_view("zx"))
          forms.push_back("frint" + width + suffix + " " + reg + "0," + reg + "0");
    modulo = forms.size();
    Conversion("fjcvtzs w0,d0", true);
    forms.insert(forms.end(), {"fjcvtzs wzr,d0", "fjcvtzs w0,d0\nfcsel d0,d1,d2,eq"});
    Require(forms.size() == (all_scales ? 1505u : 425u), "scalar inventory");
  }

  Json Refusal(std::size_t i) const {
    if (first_half <= i && i < guarded) return "requires_fp16";
    if (i >= modulo) return "requires_jscvt";
    if (i >= limited) return "requires_frintts";
    return nullptr;
  }
};

// Preserve the single-word array seeding used by the original fixture.
// The scalar std::mt19937 constructor initializes a different state.
struct InputSeed {
  using result_type = std::uint32_t;
  std::size_t size() const { return 1; }
  template<class Output>
  void param(Output out) const { *out = 0xabc64u; }
  template<class Iterator>
  void generate(Iterator first, Iterator last) {
    constexpr auto length = std::mt19937::state_size;
    Require(last - first == 624, "unexpected MT19937 state size");
    first[0] = 19650218u;
    auto mix = [&](unsigned i, result_type factor) {
      return (first[i - 1] ^ (first[i - 1] >> 30)) * factor;
    };
    for (unsigned i = 1; i < length; ++i) first[i] = mix(i, 1812433253u) + i;
    unsigned index = 1;
    auto advance = [&] {
      if (++index == length) {
        first[0] = first[length - 1];
        index = 1;
      }
    };
    for (unsigned i = 0; i < length; ++i) {
      first[index] = (first[index] ^ mix(index, 1664525u)) + 0xabc64u;
      advance();
    }
    for (unsigned i = 1; i < length; ++i) {
      first[index] = (first[index] ^ mix(index, 1566083941u)) - index;
      advance();
    }
    first[0] = 0x80000000u;
  }
};

class Random {
 public:
  Word64 Bits(unsigned width) {
    if (width <= 32) return engine_() >> (32 - width);
    const Word64 low = engine_();
    return low | (Word64(engine_() >> (64 - width)) << 32);
  }

  unsigned Choice() {
    unsigned index;
    do {
      index = static_cast<unsigned>(Bits(3));
    } while (index >= 4);
    return index;
  }

 private:
  InputSeed seed_;
  std::mt19937 engine_{seed_};
};

// Compute floor(a*b/2^fraction) exactly, even for a 106-bit product.
// Keep the partial product split at the binary point, then normalize once.
Word64 Cancellation(Word64 a, Word64 b, unsigned fraction, Word64 one) {
  const Word64 unit = Word64{1} << fraction;
  Word64 high = 0, low = 0;
  for (int i = static_cast<int>(fraction); i >= 0; --i) {
    low = 2 * low + (((b >> i) & 1) ? a : 0);
    high = 2 * high + (low >> fraction);
    low &= unit - 1;
  }
  const unsigned carry = high >= 2 * unit;
  return one + (Word64{carry} << fraction) + (high >> carry) - unit;
}

std::vector<Vector> Vectors(bool all_scales) {
  std::vector<Vector> inputs, triples;
  Random random;
  constexpr Word64 controls[]{0, 1u << 19, 1u << 24, 1u << 25};
  constexpr std::pair<unsigned, unsigned> precisions[]{{16, 10}, {32, 23}, {64, 52}};
  for (const auto& [bits, fraction] : precisions) {
    const Word64 sign = Word64{1} << (bits - 1);
    const Word64 unit = Word64{1} << fraction;
    const auto inf = sign - unit, one = (sign >> 1) - unit;
    const Word64 values[]{0, sign, 1, sign + 1, unit - 1, unit, one, sign + one, inf - 1, inf,
                          sign + inf, inf + 1, inf + unit / 2 + 7, sign + inf + 1};
    for (unsigned i = 0; i < std::size(values); ++i)
      for (unsigned j = 0; j < std::size(values); ++j)
        for (auto control : controls)
          inputs.push_back({values[i], values[j], ((i + j * 3) % 16) << 28, control, 0});
    const auto half_ulp = one - (fraction + 1) * unit;
    for (unsigned mode = 0; mode < 4; ++mode) {
      const Word64 control = mode << 22;
      const std::pair<Word64, Word64> pairs[]{
          {one, half_ulp}, {one + 1, half_ulp}, {sign + one, sign + half_ulp}, {one + 1, one},
          {inf - 1, one + unit}, {unit, one - 1}, {unit + 1, one + 1}, {sign + 1, one + unit}, {one, 0}};
      for (auto [a, b] : pairs) inputs.push_back({a, b, 0, control, 0});
      for (auto polarity : {Word64{0}, sign}) {
        const auto half = one - unit;
        for (auto x : {half - 1, half, half + 1, one + unit / 2, one + unit + unit / 4,
                       one + fraction * unit - 1, one + fraction * unit})
          inputs.push_back({polarity + x, 0, 0, control, 0});
        for (auto x : {Word64{0}, Word64{1}, inf, inf + 1, inf + unit / 2, inf - 1, bits > 16 ? one + 16 * unit : one})
          inputs.push_back({polarity + x, 0, 0, control | (1u << 26), 0});
      }
      if (bits >= 32) {
        for (unsigned width : {32u, 64u}) {
          const auto bound = one + (width - 1) * unit;
          for (auto value : {bound - 1, bound, bound + 1})
            for (auto polarity : {Word64{0}, sign}) inputs.push_back({polarity + value, 0, 0, control, 0});
        }
        if (bits == 64)
          for (double x : {2147483647.5, -2147483648.5, -2147483648.75})
            inputs.push_back({std::bit_cast<Word64>(x), 0, 0, control, 0});
      }
      const std::array<Word64, 3> fused[]{
          {one + 1, one - 2, sign + one}, {one + 1, one - 2, one}, {inf - 1, one + unit, sign + inf - 1},
          {one, one, sign + one}, {0, inf, inf + 1}, {inf, 0, inf + unit / 2},
          {inf + 1, inf + 2, inf + 3}, {inf, one, sign + inf}};
      for (auto [a, b, c] : fused) triples.push_back({a, b, 0, control, c});
      for (unsigned i = 0; i < 32; ++i) {
        const auto a = random.Bits(fraction);
        const auto b = random.Bits(fraction);
        triples.push_back({one + a, one + b, 0, control, sign + Cancellation(unit + a, unit + b, fraction, one)});
      }
      for (unsigned i = 0; i < 256; ++i) {
        const auto flags = control | controls[random.Choice()];
        inputs.push_back({random.Bits(bits), random.Bits(bits), 0, flags, 0});
      }
    }
  }
  const auto integer_start = inputs.size();
  for (unsigned width : {32u, 64u}) {
    const auto sign = Word64{1} << (width - 1);
    for (unsigned mode = 0; mode < 4; ++mode)
      for (auto x : {Word64{1}, (sign - 1) + sign, sign, sign - 1, sign + 1})
        inputs.push_back({x, 0, 0, mode << 22, 0});
  }
  for (double x : {0x1p31 - 0.5, -0x1p31 - 0.5, 0x1p31 + 0.5, 0x1p32 + 5, -0x1p32 - 1,
                   0x1p52 + 3, 0x1p63 + 2048, 0x1p83 + 0x1p31, 0x1p84 + 0x1p32})
    inputs.push_back({std::bit_cast<Word64>(x), 0, 15u << 28, 0, 0});
  const auto integer_end = inputs.size();
  for (unsigned flags = 0; flags < 16; ++flags)
    inputs.push_back({0x7ff000007f807c01ull, 0, flags << 28, 0, 0});
  for (auto& input : inputs) input[4] = random.Bits(64);
  inputs.insert(inputs.end(), triples.begin(), triples.end());
  Require(inputs.size() == 6521, "scalar vector count");
  if (!all_scales) return inputs;
  std::vector<Vector> subset;
  for (std::size_t i = 0; i < inputs.size(); i += 16) subset.push_back(inputs[i]);
  subset.insert(subset.end(), inputs.begin() + integer_start, inputs.begin() + integer_end);
  return subset;
}

string Driver(const Matrix& matrix, const std::vector<Vector>& inputs, bool big) {
  Inputs("fp-inputs", inputs, 5, big);
  string code = ".text\n.global _start\n_start:\nadr x20,results\nmov x23,#0x10\nmov x24,#0x8000000\n";
  for (std::size_t i = 0; i < matrix.forms.size(); ++i) {
    code += "adr x21,inputs\nmov x22,#" + to_string(inputs.size()) +
            "\n1:\nldp d0,d1,[x21],#16\nfmov v0.d[1],x23\nldp x2,x3,[x21],#16\nldr d2,[x21],#8\n"
            "msr nzcv,x2\nmsr fpcr,x3\nmsr fpsr,x24\nbl fp" + to_string(i) +
            "\nmrs x2,nzcv\nmrs x3,fpsr\nst1 {v0.16b},[x20],#16\n";
    if (big) code += "rev x2,x2\nrev x3,x3\n";
    code += "stp x2,x3,[x20],#16\nsubs x22,x22,#1\nb.ne 1b\n";
  }
  return code;
}

void CheckConditional(const string& body, const string& text) {
  Require(text.find("if (true)") == string::npos && text.find("(true) ?") == string::npos, body + "\n" + text);
  if (!body.starts_with("fcsel ")) return;
  std::istringstream fields(body);
  string destination, left, right, condition;
  Require(bool(std::getline(fields, destination, ',') && std::getline(fields, left, ',') &&
               std::getline(fields, right, ',') && std::getline(fields, condition)), body);
  const bool select = left != right && condition != "al" && condition != "nv";
  Require((text.find(" ? ") != string::npos) == select, body + "\n" + text);
}

constexpr auto host_state = R"cpp(
#include <array>
#include <cstdio>
#include <cstdlib>
#include "abcd/arm64/floating.h"
using u32=unsigned;
using u64=unsigned long long;
struct RegisterState {
    std::array<std::array<u64,2>,32> vectors{};
    u64 x0=0,fpcr=0,fpsr=16;
    bool n=false,z=false,c=false,v=false;
    void fp_trap(unsigned mask) { throw mask; }
};
void set_nzcv(RegisterState& s, unsigned f) {s.n=f&8; s.z=f&4; s.c=f&2; s.v=f&1;}
)cpp";

constexpr auto host_checks = R"cpp(
int main() {
    if (!std::freopen("vectors", "rb", stdin)) return 24;
    for (unsigned reason : {1u, 16u, 128u}) {
        RegisterState before;
        before.fpcr=(reason<<8)|(reason==128 ? 1<<24 : 0);
        before.n=before.c=before.v=true;
        before.x0=17;
        before.vectors[0][0]=reason==1 ? 0x7ff0000000000000ull :
                            reason==16 ? 0x3ff8000000000000ull : 1;
        try {run[modulo](before); return 21;}
        catch(unsigned actual) {
            if(actual!=reason || before.x0!=17 || !before.n || !before.c ||
               !before.v || before.z || before.fpsr!=16) return 22;
        }
    }
    RegisterState skip;
    skip.fpcr=1<<8;
    skip.vectors[0][0]=0x7ff0000000000001ull;
    run[guarded](skip);
    if(!skip.n || skip.z || skip.c || !skip.v || skip.fpsr!=16) return 3;
    skip.z=true;
    try {run[guarded](skip); return 4;}
    catch(unsigned reason) {if(reason!=1 || !skip.z || skip.fpsr!=16) return 5;}
    RegisterState flush;
    flush.fpcr=(1<<24)|(1<<15);
    try {abcd::arm64::CompareFloat<64>(flush,1,0,false); return 6;}
    catch(unsigned reason) {if(reason!=128 || flush.z || flush.fpsr!=16) return 7;}
    RegisterState trap;
    trap.fpcr=1<<8; trap.z=true;
    try { abcd::arm64::CompareFloat<32>(trap,0x7f800001,0,false); return 1; }
    catch(unsigned reason) { if(reason!=1 || !trap.z || trap.v || trap.fpsr!=16) return 2; }
    RegisterState divide;
    divide.fpcr=1u<<9;
    try {abcd::arm64::FloatDivide<32>(divide,0x3f800000,0); return 8;}
    catch(unsigned reason) {if(reason!=2 || divide.fpsr!=16) return 9;}
    RegisterState arithmetic;
    arithmetic.fpcr=(4u|8u|16u)<<8;
    arithmetic.fpsr=0;
    try {abcd::arm64::FloatMultiply<32>(arithmetic,0x7f7fffff,0x40000000); return 10;}
    catch(unsigned reason) {if(reason!=4 || arithmetic.fpsr) return 11;}
    try {abcd::arm64::FloatDivide<32>(arithmetic,1,0x40000000); return 12;}
    catch(unsigned reason) {if(reason!=8 || arithmetic.fpsr) return 13;}
    try {abcd::arm64::FloatSquareRoot<32>(arithmetic,0x40000000); return 14;}
    catch(unsigned reason) {if(reason!=16 || arithmetic.fpsr) return 15;}
    RegisterState limit;
    limit.fpcr=(1u|16u)<<8;
    limit.fpsr=0;
    // 2147483647.5 rounds out of range. Invalid takes priority over inexact.
    try {abcd::arm64::FloatRound<64,32>(limit,0x41dfffffffe00000ull,0,true); return 16;}
    catch(unsigned reason) {if(reason!=1 || limit.fpsr) return 17;}
    try {abcd::arm64::FloatRound<32,0>(limit,0x3fc00000,0,true); return 18;}
    catch(unsigned reason) {if(reason!=16 || limit.fpsr) return 19;}
    try {abcd::arm64::FloatToInteger<32,32,true>(limit,0xbf000000,0,3); return 20;}
    catch(unsigned reason) {if(reason!=16 || limit.fpsr) return 21;}
    try {abcd::arm64::FloatToInteger<32,32,true>(limit,0xbf000000,0,4); return 22;}
    catch(unsigned reason) {if(reason!=1 || limit.fpsr) return 23;}
    for(auto fn:run) {
        std::rewind(stdin);
        u64 x[5];
        while(std::fread(x,8,5,stdin)==5) {
            RegisterState s;
            s.vectors[0]={x[0],16}; s.vectors[1]={x[1],0}; s.vectors[2]={x[4],0};
            set_nzcv(s,x[2]>>28); s.fpcr=x[3]; s.fpsr=1u<<27;
            fn(s);
            u64 flags=(s.n<<3)|(s.z<<2)|(s.c<<1)|s.v;
            u64 out[]{s.vectors[0][0],s.vectors[0][1],flags<<28,s.fpsr};
            if (std::fwrite(out,8,4,stdout) != 4) return 25;
        }
        if (std::ferror(stdin)) return 26;
    }
}
)cpp";

string RunHost(const Tools& tools, const Matrix& matrix, const Json& rows, std::size_t count) {
  std::ostringstream code, functions;
  code << host_state;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    Require(row.at("symbol") == "fp" + to_string(i), row.dump());
    const auto& body = matrix.forms[i];
    const auto text = Source("sources", row);
    if (body.starts_with("fcsel ") || body.starts_with("fccmp")) CheckConditional(body, text);
    code << text << '\n';
    functions << row.at("id").get<string>() << ',';
  }
  code << "void (*run[])(RegisterState&) = {" << functions.str() << "};\n"
       << "constexpr unsigned guarded = " << matrix.guarded << ", modulo = " << matrix.modulo << ";\n"
       << host_checks;
  Write("host.cc", code.str());
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-I", tools.include, "-c", "host.cc", "-o", "host.o"});
  RunChecked({tools.compiler, "host.o", "-o", "host"});
  return Capture({"./host"}, rows.size() * count * 32);
}

void Boundaries(const Tools& tools) {
  struct Boundary {
    string name, body;
    const char* refusal = nullptr;
  };
  constexpr auto modified = "preserved_register_modified";
  constexpr auto unknown = "unknown_encoding";
  const Boundary probes[]{
      {"unsaved_modulo", ".inst 0x1e7e0013", modified},
      {"discard_modulo", ".inst 0x1e7e001f"},
      {"zero_with_register", ".inst 0x1e212008", "reserved_float_compare"},
      {"reserved_limited_half", ".inst 0x1ee84000", unknown},
      {"bad_fixed_input", ".inst 0x1e027c00", "reserved_fixed_scale"},
      {"bad_fixed_output", ".inst 0x1e187c00", "reserved_fixed_scale"},
      {"unsaved_integer", "fcvtzs x19,d0", modified},
      {"unsaved_from_integer", "scvtf d8,x0", modified},
      {"reserved_round", ".inst 0x1e26c000", unknown},
      {"reserved_conversion", ".inst 0x1e234000", unknown},
      {"same_precision", ".inst 0x1e224000", unknown},
      {"unsaved_conversion", "fcvt h8,d1", modified},
      {"unsaved_round", "frintn s15,s1", modified},
      {"reserved_type", ".inst 0x1ea02000", unknown},
      {"unsaved_select", "fcsel d8,d0,d1,ne", modified},
      {"unsaved_fused", "fnmsub s8,s31,s2,s0", modified},
      {"fused_addend_only", "fmadd d31,d1,d2,d8"},
      {"unsaved_abs", "fabs s15,s0", modified},
      {"unsaved_neg", "fneg d9,d31", modified},
      {"preserved", "str d8,[sp,#-16]!\nfcsel s8,s31,s0,ge\nldr d8,[sp],#16"},
      {"no_destination", "fccmpe d8,d15,#15,eq"}};
  string program;
  std::map<string, Json> expected;
  for (const auto& p : probes) {
    program += Function(p.name, p.body + "\nret");
    expected.emplace(p.name, p.refusal ? Json(p.refusal) : Json(nullptr));
  }
  Assemble("boundary", program);
  const auto rows = Export(tools, "boundary.o", "bounds", 3, "arm64+jscvt");
  Require(rows.size() == std::size(probes), "scalar boundary count");
  for (const auto& row : rows) {
    const auto name = row.at("symbol").get<string>();
    Require(expected.contains(name) && row.value("refused", Json(nullptr)) == expected.at(name), row.dump());
    expected.erase(name);
  }
  Require(expected.empty(), "missing scalar boundary");
}

void Compare(const Tools& tools, bool all_scales) {
  const Matrix matrix(all_scales);
  const auto vectors = Vectors(all_scales);
  Inputs("vectors", vectors, 5, false);
  Program program{"floating", {}, "armv8.5-a+fp16", "arm64+fp16+frintts+jscvt", {}, "sources", {"v0", "nzcv", "fpsr"}};
  for (std::size_t i = 0; i < matrix.forms.size(); ++i)
    program.leaves += Function("fp" + to_string(i), matrix.forms[i] + "\nret");
  Assemble(program.stem, program.leaves, false, program.arch);
  const auto baseline = Export(tools, "floating.o", "baseline", 3);
  Require(baseline.size() == matrix.forms.size(), "floating baseline count");
  for (std::size_t i = 0; i < baseline.size(); ++i)
    Require(baseline.at(i).value("refused", Json(nullptr)) == matrix.Refusal(i),
            matrix.forms[i] + ": " + baseline.at(i).dump());
  const auto rows = Export(tools, "floating.o", program.folder, 0, program.profile);
  Require(rows.size() == matrix.forms.size(), "floating enabled count");
  const auto actual = RunHost(tools, matrix, rows, vectors.size());
  Verify(tools, program, rows, baseline, vectors.size(), actual,
         [&](bool big) { return Driver(matrix, vectors, big); }, matrix.conversions);
  mixed_conversions::Compare(tools, matrix.forms, vectors, actual);
  Boundaries(tools);
}
}  // namespace

int main(int argc, char** argv) try {
  using namespace floating_guest;
  Require(argc == 4 || (argc == 5 && string_view(argv[4]) == "--all-scales"),
          "usage: native_floating_execution_test abc_structure host_cxx include_dir [--all-scales]");
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           "aarch64-linux-gnu-nm", "aarch64-linux-gnu-objcopy", "qemu-aarch64"}) {
    if (!cli_fixture::Available(tool)) {
      std::cout << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  const fs::path compiler = argv[2];
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(),
                    fs::absolute(argv[3]).string(), evidence && *evidence ? fs::absolute(evidence) : fs::path{}};
  cli_fixture::Workspace workspace;
  Compare(tools, argc == 5);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

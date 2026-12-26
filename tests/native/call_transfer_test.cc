// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "execution_evidence.h"
#include "floating_guest.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Assemble;
using floating_guest::Export;
using floating_guest::Function;
using floating_guest::Source;
using floating_guest::Tools;
using Json = nlohmann::json;
using std::string;
using std::string_view;
using std::to_string;

constexpr std::uint64_t text_address = 0x400000;

void Link(const string& name, const string& program, bool big = false) {
  Assemble(name, program, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=0x400000",
              "-o", name, name + ".o"});
}

string RunHost(const Tools& tools, const string& stem, const string& code) {
  floating_guest::Write(stem + ".cc", code);
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-I", tools.include, "-c",
              stem + ".cc", "-o", stem + "-host.o"});
  RunChecked({tools.compiler, stem + "-host.o", "-o", stem + "-host"});
  auto result = RunChecked({"./" + stem + "-host"});
  Require(result.size() % 8 == 0, stem + ": partial register");
  if constexpr (std::endian::native == std::endian::big)
    for (std::size_t i = 0; i < result.size(); i += 8)
      std::reverse(result.begin() + i, result.begin() + i + 8);
  return result;
}

struct Tail {
  const char* name;
  const char* body;
  std::array<unsigned, 3> inputs{};
  unsigned result = 0;  // No scalar projection when the state remains observable.
};

constexpr Tail tails[]{
    {"narrow", "add w0,w0,w1\nret", {32, 32, 0}, 32},
    {"wide", "add x0,x0,x2\nret", {64, 0, 64}, 64},
    {"constant", "mov w0,#17\nret", {0, 0, 0}, 32},
    {"replace", "add x0,x2,#3\nb narrow", {0, 32, 32}, 32},
    {"extend", "add w0,w0,w1\nb wide", {32, 32, 64}, 64},
    {"choose", "cbz w1,1f\nadd x0,x0,x2\nb narrow\n1: mov w0,#9\nb wide", {32, 32, 64}, 64},
    {"bypass", "cbz w1,1f\nadd x0,x2,#1\nb narrow\n1: ret", {64, 32, 32}, 64},
    {"merge", "cbz w1,1f\nadd x0,x0,x2\nb 2f\n1: sub x0,x0,x2\n2: add x0,x0,#1\nb narrow", {32, 32, 32}, 32},
    {"repeat", "and x0,x0,#7\n1: cbz w0,2f\nsub x0,x0,#1\nb 1b\n2: b wide", {32, 0, 64}, 64},
    {"dispatch", "cbz x2,1f\nb constant\n1: b narrow", {32, 32, 64}, 32},
    {"chain", "add x0,x0,x1\nb choose", {32, 32, 64}, 64},
    // Incoming bits used by a callee are independent of its result width.
    {"replace_high", "bfi x0,x1,#32,#32\nret", {32, 32, 0}, 64},
    {"keep_top", "bfi x0,x1,#32,#31\nret", {64, 32, 0}, 64},
    {"send_low", "add x0,x0,x2\nb replace_high", {32, 32, 32}, 64},
    {"send_all", "add x0,x0,x2\nb keep_top", {64, 32, 64}, 64},
    {"split_high", "movk x0,#1,lsl #48\nmovk x0,#2,lsl #32\nb wide", {32, 0, 64}, 64},
    {"send_split", "cbz w1,1f\nb send_low\n1: b split_high", {32, 32, 64}, 64},
    {"send_mixed", "cbz w1,1f\nb send_low\n1: b send_all", {64, 32, 64}, 64},
    // Only results overwritten on every path to a proven tail may disappear.
    {"discard", "add x0,x0,x2\nb constant", {0, 0, 0}, 32},
    {"discard_flags", "csel x0,x1,x2,ne\nb constant", {0, 0, 0}, 32},
    {"discard_chain", "adc x0,x0,x2\nb discard_flags", {0, 0, 0}, 32},
    {"discard_join", "cbz w1,1f\nadd x0,x0,x2\nb 2f\n1: adc x0,x2,x2\n2: b constant", {0, 32, 0}, 32},
    {"discard_one", "cbz w1,1f\ncsel x0,x0,x2,eq\nb constant\n1: b narrow", {32, 32, 0}, 32},
    {"used_before_tail", "add x0,x0,x2\ncbz x0,1f\nb constant\n1: b narrow", {64, 32, 64}, 32},
    {"used_on_return", "add x0,x0,x2\ncbz w1,1f\nb constant\n1: ret", {64, 32, 64}, 64},
    {"loop_control", "and x0,x0,#7\n1: cbz w0,2f\nsub x0,x0,#1\nb 1b\n2: b constant", {32, 0, 0}, 32},
    {"visible", "add x1,x1,#1\nb narrow"},
    {"visible_constant", "add x1,x1,#1\nb constant"},
    {"visible_flags", "adds x0,x0,x2\nb constant"},
    {"reads_flags", "csel x0,x1,x2,ne\nb narrow"},
    {"flagged", "adds x0,x0,x2\nb narrow"}};

constexpr std::uint64_t values[]{0, 1, 7, 0xffffffff, 0x100000000, 0x8123456700000001ull, 0xffffffffffffffffull};
constexpr auto input_count = std::size(values) * std::size(values) * std::size(values);
constexpr auto call_count = std::count_if(std::begin(tails), std::end(tails), [](const Tail& t) { return t.result != 0; });
static_assert(std::size(tails) == 31 && call_count == 26);
constexpr auto snapshot_bytes = call_count * input_count * 32;

string TailDriver() {
  std::ostringstream out;
  out << ".text\n.global _start\n_start:\nadr x20,output\n";
  for (const auto& tail : tails) {
    if (!tail.result) continue;
    out << "adr x21,inputs\nmov x22,#" << input_count << "\n1:\nldp x0,x1,[x21],#16\nldr x2,[x21],#8\n"
           "msr nzcv,x2\nbl " << tail.name << "\nmrs x3,nzcv\nstp x0,x1,[x20],#16\nstp x2,x3,[x20],#16\n"
           "subs x22,x22,#1\nb.ne 1b\n";
  }
  out << "mov x0,#1\nadr x1,output\nldr x2,=" << snapshot_bytes <<
         "\nmov x8,#64\nsvc #0\nmov x0,#0\nmov x8,#93\nsvc #0\n.ltorg\n.balign 8\ninputs:\n";
  for (auto a : values)
    for (auto b : values)
      for (auto c : values) out << ".quad " << a << ',' << b << ',' << c << '\n';
  out << ".bss\n.balign 16\noutput:\n.skip " << snapshot_bytes << '\n';
  return out.str();
}

Json Projection(const Tail& tail) {
  Json inputs = Json::array();
  for (unsigned reg = 0; reg < tail.inputs.size(); ++reg)
    if (tail.inputs[reg]) inputs.push_back({{"register", reg}, {"bits", tail.inputs[reg]}});
  return {{"inputs", inputs}, {"result_register", 0}, {"result_bits", tail.result}};
}

string TailHost(const string& directory, const Json& rows, bool reverse) {
  Require(rows.size() == std::size(tails), directory + ": function count");
  std::ostringstream code;
  code << R"cpp(
#include <cstdint>
#include <cstdio>
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState { u64 x0, x1, x2; bool n, z, c, v; };
)cpp";
  // Keep definitions in link order but execute the same calls in both layouts.
  std::array<string, std::size(tails)> ids;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto index = reverse ? rows.size() - 1 - i : i;
    const auto& tail = tails[index];
    const auto& row = rows.at(i);
    Require(row.at("symbol") == tail.name, row.dump());
    if (!tail.result) {
      Require(!row.contains("scalar_projection"), row.dump());
      continue;
    }
    Require(row.at("scalar_projection") == Projection(tail), row.dump());
    const auto text = Source(directory, row);
    const auto opening = text.find('{');
    Require(opening != string::npos, text);
    const auto body = string_view(text).substr(opening + 1);
    Require(body.substr(0, body.find("void function_")).find("s.") == string_view::npos, text);
    code << text << '\n';
    ids[index] = row.at("id").get<string>();
  }
  code << "void (*run[])(RegisterState&) = {";
  for (std::size_t i = 0; i < ids.size(); ++i)
    if (tails[i].result) code << ids[i] << ',';
  code << "};\nu64 values[] = {";
  for (auto value : values) code << value << "ull,";
  code << R"cpp(};
int main() {
  for (auto fn : run) for (auto a : values) for (auto b : values) for (auto c : values) {
    const unsigned f = (c >> 28) & 15;
    RegisterState s{a, b, c, bool(f & 8), bool(f & 4), bool(f & 2), bool(f & 1)};
    fn(s);
    const u64 flags = s.n * 8 + s.z * 4 + s.c * 2 + s.v;
    u64 out[]{s.x0, s.x1, s.x2, flags << 28};
    if (std::fwrite(out, 8, 4, stdout) != 4) return 1;
  }
}
)cpp";
  return code.str();
}

void ScalarTails(const Tools& tools) {
  const auto driver = TailDriver();
  for (bool reverse : {false, true}) {
    const auto name = string("tails_") + (reverse ? tails[std::size(tails) - 1].name : tails[0].name);
    string program = driver;
    for (std::size_t i = 0; i < std::size(tails); ++i) {
      const auto& tail = tails[reverse ? std::size(tails) - 1 - i : i];
      program += Function(tail.name, tail.body);
    }
    Link(name, program);
    const auto directory = name + "-out";
    const auto rows = Export(tools, name, directory, 0);
    const auto actual = RunHost(tools, "tails", TailHost(directory, rows, reverse));
    const auto guest = RunChecked({"qemu-aarch64", name});
    Require(actual.size() == snapshot_bytes && guest.size() == snapshot_bytes, name + ": snapshot size");
    if (actual != guest) {
      const auto byte = std::mismatch(actual.begin(), actual.end(), guest.begin()).first - actual.begin();
      throw std::runtime_error(name + ": scalar snapshot mismatch, call " + to_string(byte / 32 / input_count) +
                               " input " + to_string(byte / 32 % input_count) + " byte " + to_string(byte % 32));
    }
  }
  std::cout << "Scalar tail differential: " << call_count * input_count * 2 << " register snapshots\n";
}

// Place the first ADRP at the end of a page. Its successor must use the
// next page, even though both literal pools are in the same text section.
constexpr auto start = R"asm(.text
.global _start
_start:
    bl probe
    adr x8,results
    stp x0,x1,[x8]
    stp x2,x3,[x8,#16]
    stp x4,x5,[x8,#32]
    stp x6,x7,[x8,#48]
    mov x1,x8
    mov x0,#1
    mov x2,#64
    mov x8,#64
    svc #0
    mov x0,#0
    mov x8,#93
    svc #0
.bss
.balign 16
results: .skip 64
.text
.org 128
before: .word 0x81234567
.org 4092
)asm";

constexpr auto probe = R"asm(adrp x0,after
adrp x1,before
adr x2,before+1
adr x3,after+3
ldr w4,before
ldrsw x5,before
ldr x6,after
adr x7,.
ldr xzr,after
ret)asm";

string RelativeHost(bool big, const string& source) {
  std::ostringstream code;
  code << R"cpp(
#include <cstdio>
#include <cstdlib>
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState {
  u64 x0=0, x1=0, x2=0, x3=0, x4=~0ull, x5=0, x6=0, x7=0;
  unsigned loads=0;
  template<int bits> u64 )cpp" << (big ? "load_be" : "load_le") << R"cpp((u64 address, bool stack, bool tag) {
    if (stack || tag) std::abort();
    ++loads;
    if (bits == 32 && address == 0x400080) return 0x81234567u;
    if (bits == 64 && address == 0x402008) return 0xfedcba9876543210ull;
    std::abort();
  }
};
)cpp" << source << R"cpp(
int main() {
  RegisterState s;
  function_0(s);
  if (s.loads != 4) return 1;
  u64 values[]{s.x0,s.x1,s.x2,s.x3,s.x4,s.x5,s.x6,s.x7};
  return std::fwrite(values,8,8,stdout) != 8;
}
)cpp";
  return code.str();
}

constexpr std::array cpus{"cortex-a53", "max"};
struct Site {
  std::uint32_t mask, opcode;
};
constexpr Site sites[]{
    {0x9f00001f, 0x90000000}, {0x9f00001f, 0x90000001},
    {0x9f00001f, 0x10000002}, {0x9f00001f, 0x10000003},
    {0xff00001f, 0x18000004}, {0xff00001f, 0x98000005},
    {0xff00001f, 0x58000006}, {0x9f00001f, 0x10000007}};

struct LinkedProbe {
  std::uint64_t address = 0;
  std::array<std::uint32_t, std::size(sites)> words{};
};

LinkedProbe ReadLinkedProbe() {
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", "pc"}));
  LinkedProbe result;
  std::uint64_t size = 0;
  unsigned found = 0;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    std::uint64_t address, length;
    string type, symbol, extra;
    if (!(fields >> std::hex >> address >> length >> type >> symbol) || (fields >> extra) ||
        type != "T" || symbol != "probe") continue;
    result.address = address;
    size = length;
    ++found;
  }
  Require(found == 1 && result.address == 0x400ffc, "expected exactly one linked probe at page end");
  const auto text = floating_guest::Text("pc");
  const auto offset = result.address - text_address;
  Require(offset <= text.size() && size <= text.size() - offset && size >= 4 * std::size(sites),
          "probe outside linked .text");
  for (std::size_t i = 0; i < result.words.size(); ++i) {
    // Instructions are little endian under both data orders.
    result.words[i] = floating_guest::Word(text, offset + 4 * i);
    Require((result.words[i] & sites[i].mask) == sites[i].opcode,
            "unexpected instruction at probe+" + to_string(4 * i) + ": " + to_string(result.words[i]));
  }
  return result;
}

std::uint64_t Field(string_view state, string_view key) {
  const auto pos = state.find(key);
  Require(pos != string_view::npos, "missing trace field " + string(key));
  state.remove_prefix(pos + key.size());
  std::uint64_t value;
  const auto parsed = std::from_chars(state.data(), state.data() + state.size(), value, 16);
  Require(parsed.ec == std::errc{}, "invalid trace field " + string(key));
  return value;
}

void CheckTrace(const LinkedProbe& linked, string_view trace, string_view snapshot, const string& context) {
  std::array<unsigned, std::size(sites)> hits{};
  for (auto pos = trace.find("PC="); pos != string_view::npos;) {
    const auto next = trace.find("PC=", pos + 3);
    const auto pc = Field(trace.substr(pos, next - pos), "PC=");
    pos = next;
    if (pc < linked.address || pc - linked.address >= 4 * hits.size()) continue;
    const auto offset = pc - linked.address;
    const auto index = offset / 4;
    const auto where = context + " probe+" + to_string(offset);
    Require(offset % 4 == 0 && ++hits[index] == 1 && next != string_view::npos, where + ": invalid trace step");
    const auto after = trace.substr(next, trace.find("PC=", next + 3) - next);
    const auto reg = linked.words[index] & 31u;
    std::uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i)
      value |= std::uint64_t(static_cast<unsigned char>(snapshot.at(8 * reg + i))) << (8 * i);
    Require(Field(after, "PC=") == pc + 4 && Field(after, "X0" + to_string(reg) + "=") == value,
            where + ": successor or register result mismatch");
  }
  for (std::size_t i = 0; i < hits.size(); ++i)
    Require(hits[i] == 1, context + ": missing probe+" + to_string(4 * i));
}

void Evidence(const fs::path& directory, bool big, const LinkedProbe& linked) {
  const string order = big ? "be" : "le";
  const Json runtime{{"environment", "linux-user"}, {"version", floating_guest::Version(big)},
                     {"cpus", cpus}, {"observed", {"x0-x7", "next_pc"}}};
  Json cases = Json::array();
  for (std::size_t i = 0; i < linked.words.size(); ++i)
    cases.push_back({{"word", linked.words[i]}, {"probe", "probe+" + to_string(4 * i)},
                     {"executions", 1}, {"byte_order", order}, {"oracle", "qemu"},
                     {"disabled", nullptr}, {"runtime", runtime}});
  cli_fixture::WriteEvidenceFile(directory / ("pc." + order + ".json"), cases.dump());
}

void RelativeOrder(const Tools& tools, bool big) {
  Link("pc", start + Function("probe", probe) + ".org 8200\nafter: .quad 0xfedcba9876543210\n", big);
  const string folder = big ? "pc-be-out" : "pc-out";
  const auto rows = Export(tools, "pc", folder, 0);
  const auto linked = ReadLinkedProbe();
  Require(rows.size() == 1 && rows.at(0).at("va") == linked.address, rows.dump());
  const auto actual = RunHost(tools, "pc", RelativeHost(big, Source(folder, rows.at(0))));
  Require(actual.size() == 64, folder + ": expected eight registers");
  const auto emulator = floating_guest::Emulator(big);
  const auto step = RunChecked({emulator, "-help"}).find("-one-insn-per-tb") != string::npos
                        ? "-one-insn-per-tb" : "-singlestep";
  for (const auto* cpu : cpus) {
    const auto context = emulator + " " + cpu;
    const auto path = "pc-" + string(cpu) + (big ? "-be.trace" : "-le.trace");
    auto guest = RunChecked({emulator, "-cpu", cpu, step, "-d", "cpu", "-D", path, "pc"});
    Require(guest.size() == actual.size(), context + ": guest snapshot size");
    if (big)
      for (unsigned i = 0; i < 64; i += 8) std::reverse(guest.begin() + i, guest.begin() + i + 8);
    Require(actual == guest, context + " host=" + floating_guest::Hex(actual) + " guest=" + floating_guest::Hex(guest));
    // X0..X7 survive until return. The XZR literal load counts only as an effect.
    CheckTrace(linked, Read(path), guest, context);
  }
  if (!tools.evidence.empty()) Evidence(tools.evidence, big, linked);
}

void RelativeAddresses(const Tools& tools, bool have_big) {
  RelativeOrder(tools, false);
  if (have_big) RelativeOrder(tools, true);
  Assemble("relative", Function("unknown_pc", "adr x0,.\nret") +
                       Function("unknown_literal", "ldr x1,.\nret") +
                       Function("unreachable", "ret\nadr x0,."));
  const auto rows = Export(tools, "relative.o", "relative-out", 0);
  Require(rows.size() == 3, rows.dump());
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto text = Source("relative-out", rows.at(i));
    Require((text.find("function_address(") != string::npos) == (i < 2), text);
    if (i < 2) Require(text.find("function_address(" + to_string(i) + ")") != string::npos, text);
  }
  std::cout << "PC differential: page crossing, signed offsets, four memory effects\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: native_call_transfer_test abcd host_cxx include_dir");
  const fs::path compiler = argv[2];
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(),
                    fs::absolute(argv[3]).string(), evidence && *evidence ? fs::absolute(evidence) : fs::path{}};
  const bool have_big = cli_fixture::Available("qemu-aarch64_be");
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           "aarch64-linux-gnu-nm", "aarch64-linux-gnu-objcopy", "qemu-aarch64",
                           tools.compiler.c_str(), tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  if (!have_big && !tools.evidence.empty()) {
    std::cerr << "missing qemu-aarch64_be for coverage\n";
    return 77;
  }
  cli_fixture::Workspace workspace;
  ScalarTails(tools);
  RelativeAddresses(tools, have_big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

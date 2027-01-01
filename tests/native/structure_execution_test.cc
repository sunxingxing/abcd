// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "execution_evidence.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;
using std::to_string;

constexpr unsigned record_bytes = 144;
const string pool = "1: .byte 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15\n";

void Write(const string& name, const string& data) {
  std::ofstream out;
  out.exceptions(std::ios::badbit | std::ios::failbit);
  out.open(name, std::ios::binary);
  out << data;
  out.close();
}

string Function(const string& name, const string& body) {
  return ".text\n.global " + name + "\n.type " + name + ", %function\n" + name + ":\n" +
         body + "\n.size " + name + ", .-" + name + "\n";
}

void Assemble(const string& name, const string& source, bool big) {
  Write(name + ".S", source);
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-march=armv8.2-a+fp16", "-c", name + ".S", "-o", name + ".o"});
}

Json Export(const string& engine, const string& file, const string& directory, bool half = false) {
  std::vector<string> command{engine, "d", "--json", file, "-o", directory, "--require-complete"};
  if (half) command.insert(command.end(), {"--target-profile", "arm64+fp16"});
  const auto result = Json::parse(RunChecked(command, half ? 0 : 3));
  auto rows = Json::parse(Read(fs::path(directory) / "manifest.json")).at("entries");
  Require(rows.is_array() && result.at("written") == std::count_if(rows.begin(), rows.end(),
              [](const Json& row) { return row.contains("source"); }), directory + ": export count");
  return rows;
}

struct Form {
  string instruction;
  unsigned count = 0, bytes = 0, start = 0;
};

string Registers(unsigned count, const string& shape) {
  string list = "{";
  for (unsigned i = 0; i < count; ++i) {
    if (i) list += ',';
    list += "v" + to_string((31 + i) % 32) + "." + shape;
  }
  return list + "}";
}

constexpr char letters[] = "bhsdq";

void Structures(std::vector<Form>& forms) {
  for (unsigned count = 1; count <= 4; ++count) {
    for (unsigned shift = 0; shift < 4; ++shift) {
      const auto unit = 1u << shift;
      const string letter(1, letters[shift]);
      auto add = [&](const string& body, unsigned size) {
        for (const string& suffix : std::array<string, 3>{"", ",#" + to_string(size), ",x4"})
          forms.push_back({body + ",[x3]" + suffix, size / unit, unit, 64});
      };
      for (const string op : {"ld", "st"}) {
        for (unsigned lane : {0u, 16 / unit - 1})
          add(op + to_string(count) + " " + Registers(count, letter) + "[" + to_string(lane) + "]", count * unit);
        for (unsigned width : {8u, 16u}) {
          const auto group = Registers(count, to_string(width / unit) + letter);
          add(op + "1 " + group, count * width);
          if (count > 1 && unit < width) add(op + to_string(count) + " " + group, count * width);
          if (op == "ld") add("ld" + to_string(count) + "r " + group, count * unit);
        }
      }
    }
  }
}

void Moves(std::vector<Form>& forms) {
  for (const string shape : {"8b", "16b"})
    for (unsigned count = 1; count <= 4; ++count)
      for (const string opcode : {"tbl", "tbx"})
        for (const string index : {"0", "2"})
          forms.push_back({opcode + " v0." + shape + "," + Registers(count, "16b") + ",v" + index + "." + shape});
  for (unsigned shift = 0; shift < 4; ++shift) {
    const string letter(1, letters[shift]);
    const auto lanes = 16u >> shift;
    const string reg = shift == 3 ? "x0" : "w0";
    for (unsigned count : {lanes / 2, lanes})
      if (count > 1) forms.push_back({"dup v31." + to_string(count) + letter + "," + reg});
    for (unsigned i = 0; i < lanes; ++i) {
      const auto element = letter + "[" + to_string(i) + "]";
      forms.push_back({"ins v0." + element + "," + reg});
      forms.push_back({"umov " + reg + ",v31." + element});
      if (shift < 3) forms.push_back({"smov x0,v31." + element});
      if (shift < 2) forms.push_back({"smov w0,v31." + element});
    }
  }
  for (const string letter : {"s", "d"}) {
    forms.push_back({"fmov " + letter + "0," + letter + "31"});
    forms.push_back({"fmov " + letter + "0,#-0.125"});
  }
  for (const string source : {"s31", "d31", "v31.d[1]"}) {
    const string reg = source == "s31" ? "w0" : "x0";
    forms.push_back({"fmov " + reg + "," + source});
    forms.push_back({"fmov " + source + "," + reg});
  }
}

// Independent byte footprints from the assembler operands, in symbol order.
using Address = std::pair<string, unsigned>;
void Transfers(std::vector<Form>& forms, bool negative) {
  for (unsigned shift = 0; shift < 5; ++shift) {
    const auto width = 1u << shift;
    const string reg(1, letters[shift]);
    for (const string op : {"ld", "st"}) {
      auto add = [&](const string& body, unsigned offset, unsigned count = 1) {
        forms.push_back({op + body, count, width, 64 + offset});
      };
      if (!negative) {
        for (const auto& [address, offset] : std::array<Address, 6>{{
                 {"[x3]", 0}, {"[x3,#48]", 48}, {"[x3,#16]!", 16}, {"[x3],#16", 0},
                 {"[x3,x4]", 23}, {"[x3,w4,sxtw]", 23}}})
          add("r " + reg + "31," + address, offset);
        add("ur " + reg + "1,[x3,#3]", 3);
        for (const string mode : {"x5,lsl", "x5,sxtx", "w5,uxtw", "w5,sxtw"})
          add("r " + reg + "1,[x3," + mode + " #" + to_string(shift) + "]", 2 * width);
      } else {
        add("ur " + reg + "1,[x3,#-23]", 9);
        add("r " + reg + "1,[x3,#-16]!", 16);
        add("r " + reg + "1,[x3],#-16", 32);
        for (const string mode : {"w4,sxtw", "x5,sxtx"})
          add("r " + reg + "1,[x3," + mode + " #" + to_string(shift) + "]", 32 - width);
      }
      if (width < 4) continue;
      const auto pair = "p " + reg + "0," + reg + "2,";
      if (negative) {
        add(pair + "[x3,#-32]", 0, 2);
        add(pair + "[x3,#-32]!", 0, 2);
        add(pair + "[x3],#-32", 32, 2);
        add("n" + pair + "[x3,#-32]", 0, 2);
      } else {
        add(pair + "[x3,#32]", 32, 2);
        add(pair + "[x3,#16]!", 16, 2);
        add(pair + "[x3],#32", 0, 2);
      }
    }
  }
}

struct Matrix {
  std::vector<Form> forms;
  std::size_t structures, half, non_temporal, literal, backward = 0, negative;

  Matrix() {
    Structures(forms);
    structures = forms.size();
    Transfers(forms, false);
    Moves(forms);
    half = forms.size();
    for (const auto* text : {"fmov h0,h31", "fmov h0,#31.0", "fmov w0,h31", "fmov x0,h31",
                             "fmov h31,w0", "fmov h31,x0"})
      forms.push_back({text});
    non_temporal = forms.size();
    for (unsigned shift = 2; shift <= 4; ++shift)
      for (const string op : {"ld", "st"})
        forms.push_back({op + "np " + letters[shift] + "0," + letters[shift] + "2,[x3]", 2, 1u << shift, 64});
    literal = forms.size();
    forms.push_back({"ldr q0,1f\nb 2f\n" + pool + "2: nop", 1, 16, 16});
    for (const string direction : {"1f", "1b"}) {
      if (direction == "1b") backward = forms.size();
      for (unsigned shift : {4u, 2u, 3u})
        forms.push_back({string("ldr ") + letters[shift] + "0," + direction, 1, 1u << shift, 16});
    }
    negative = forms.size();
    Transfers(forms, true);
    Require(structures == 606 && forms.size() == 988, "unexpected transfer inventory");
  }

  string Assembly() const {
    string source;
    for (std::size_t i = 0; i < forms.size(); ++i) {
      if (backward <= i && i < negative) source += pool;
      source += Function("transfer" + to_string(i), forms[i].instruction + "\nret");
      if (literal < i && i < backward) source += pool;
    }
    return source;
  }
};

// Preserve the original single-word MT19937 array seed and low-byte-first
// extraction. The standard scalar seed constructor initializes different data.
struct InputSeed {
  using result_type = std::uint32_t;
  std::size_t size() const { return 1; }
  template<class Output>
  void param(Output out) const { *out = 0x57a64u; }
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
      first[index] = (first[index] ^ mix(index, 1664525u)) + 0x57a64u;
      advance();
    }
    for (unsigned i = 1; i < length; ++i) {
      first[index] = (first[index] ^ mix(index, 1566083941u)) - index;
      advance();
    }
    first[0] = 0x80000000u;
  }
};

string Inputs(bool big) {
  InputSeed seed;
  std::mt19937 engine(seed);
  string data;
  while (data.size() < 128) {
    const auto value = engine();
    for (unsigned shift = 0; shift < 32; shift += 8) data += static_cast<char>((value >> shift) & 255);
  }
  constexpr unsigned char indices[]{0, 15, 16, 31, 32, 47, 48, 63, 64, 127, 128, 255, 1, 17, 33, 49};
  for (unsigned i = 0; i < 16; ++i) data[48 + i] = static_cast<char>(indices[big ? 15 - i : i]);
  return data;
}

void ReverseRegisters(string& data, std::size_t offset) {
  for (unsigned i = 0; i < 64; i += 16) {
    auto start = data.begin() + offset + i;
    std::reverse(start, start + 16);
  }
}

string Guest(const Matrix& matrix, const string& emulator, bool big) {
  auto inputs = Inputs(big);
  Write("inputs", inputs);
  string source = ".text\n.global _start\n_start:\nadr x20,results\nadr x21,inputs\n";
  for (std::size_t i = 0; i < matrix.forms.size(); ++i) {
    source += "ldp q31,q0,[x21]\nldp q1,q2,[x21,#32]\nldp q3,q4,[x21,#64]\nldp q5,q6,[x21,#96]\n"
              "add x3,x20,#64\nstp q3,q4,[x3]\nstp q5,q6,[x3,#32]\n";
    source += i >= matrix.negative ? "add x3,x3,#32\nldr x4,=0x12345678ffffffff\nmov x5,#-1\n"
                                   : "mov x4,#23\nmov x5,#2\n";
    source += "ldr x0,=0xabcd1234cafe8123\nbl transfer" + to_string(i) +
              "\nstp q31,q0,[x20]\nstp q1,q2,[x20,#32]\nsub x3,x3,x20\nstp x3,x0,[x20,#128]\nadd x20,x20,#144\n";
  }
  const auto size = matrix.forms.size() * record_bytes;
  source += "mov x0,#1\nadr x1,results\nldr x2,=" + to_string(size) +
            "\nmov x8,#64\nsvc #0\nmov x0,#0\nmov x8,#93\nsvc #0\n.ltorg\n.balign 16\n"
            "inputs:\n.incbin \"inputs\"\n.bss\n.balign 16\nresults:\n.skip " + to_string(size) + "\n";
  Assemble("guest", source, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "app", "guest.o", "structures.o"});
  auto expected = RunChecked({emulator, "-cpu", "max", "app"});
  Require(expected.size() == size, emulator + ": expected " + to_string(size) + " bytes, got " + to_string(expected.size()));
  if (big) {
    // Normalize Q and X register snapshots only. Keep memory in address order.
    ReverseRegisters(inputs, 0);
    for (std::size_t i = 0; i < size; i += record_bytes) {
      ReverseRegisters(expected, i);
      auto base = expected.begin() + i + 128;
      std::reverse(base, base + 8);
      std::reverse(base + 8, base + 16);
    }
  }
  Write("host.inputs", inputs);
  return expected;
}

constexpr auto host_main = R"cpp(
int main() {
  RegisterState initial;
  initial.x3 = 64;
  initial.x4 = 23;
  initial.x5 = 2;
  auto* input = std::fopen("host.inputs", "rb");
  if (!input) return 1;
  for (auto i : {31, 0, 1, 2})
    if (std::fread(initial.vectors[i].data(), 8, 2, input) != 2) return 1;
  if (std::fread(initial.memory.data() + 64, 1, 64, input) != 64 || std::fclose(input)) return 2;
  static_assert(std::size(shapes) == std::size(run));
  for (unsigned i = 0; i < std::size(run); ++i) {
    if (i == literal_case) {
      initial.literal = 16;
      for (unsigned j = 0; j < 16; ++j) initial.memory[16 + j] = j;
    }
    if (i == backward) initial.literal_pc = 32;
    if (i == negative) {
      initial.literal = ~0ull;
      initial.x3 = 96;
      initial.x4 = 0x12345678ffffffffull;
      initial.x5 = ~0ull;
    }
    auto final = initial;
    run[i](final);
    for (auto reg : {31, 0, 1, 2}) std::fwrite(final.vectors[reg].data(), 8, 2, stdout);
    std::fwrite(final.memory.data() + 64, 1, 64, stdout);
    u64 base[]{final.x3, final.x0};
    std::fwrite(base, 8, 2, stdout);
    auto fail = [i](int code, unsigned ordinal, unsigned byte = 0) {
      std::fprintf(stderr, "transfer%u: check %d, access %u, byte %u\n", i, code, ordinal, byte);
      return code;
    };
    if (final.accesses != shapes[i].count) return fail(3, final.accesses);
    for (unsigned ordinal = 0; ordinal < shapes[i].count; ++ordinal) {
      auto state = initial;
      state.fault = ordinal;
      try {
        run[i](state);
        return fail(4, ordinal);
      } catch (int) {
        if (state.x3 != initial.x3 || state.vectors != initial.vectors || state.accesses != ordinal + 1)
          return fail(5, ordinal);
        for (unsigned j = 0; j < state.memory.size(); ++j) {
          const auto start = shapes[i].start;
          const bool completed = j >= start && j < start + ordinal * shapes[i].bytes;
          if (state.memory[j] != (completed ? final.memory[j] : initial.memory[j]))
            return fail(6, ordinal, j);
        }
      }
    }
  }
}
)cpp";

void CompareHost(const Matrix& matrix, const Json& rows, const string& compiler, const string& include,
                 const fs::path& state, const string& order, const string& expected) {
  std::ostringstream code, functions, shapes;
  code << Read(state) << "\n#include \"abcd/native/vector.h\"\n";
  unsigned faults = 0;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    const auto& form = matrix.forms[i];
    const auto text = Read(fs::path("out") / row.at("source").get<string>());
    if (i == matrix.literal)
      Require(text.find("goto ") == string::npos && text.find("block_") == string::npos, text);
    if (i >= matrix.non_temporal && i < matrix.literal)
      Require(text.find("_pair_non_temporal_" + order) != string::npos, form.instruction + "\n" + text);
    code << text << '\n';
    functions << row.at("id").get<string>() << ',';
    shapes << '{' << form.count << ',' << form.bytes << ',' << form.start << "},";
    faults += form.count;
  }
  code << "void (*run[])(RegisterState&) = {" << functions.str() << "};\n"
       << "struct Shape { unsigned count, bytes, start; }; constexpr Shape shapes[] = {" << shapes.str() << "};\n"
       << "constexpr unsigned literal_case=" << matrix.literal << ", backward=" << matrix.backward
       << ", negative=" << matrix.negative << ";\n" << host_main;
  Write("host.cc", code.str());
  RunChecked({"ccache", compiler, "-std=c++20", "-O2", "-I", include, "-c", "host.cc", "-o", "host.o"});
  RunChecked({compiler, "host.o", "-o", "host"});
  const auto actual = RunChecked({"./host"});
  Require(actual.size() == expected.size(), "host expected " + to_string(expected.size()) +
                                           " bytes, got " + to_string(actual.size()));
  for (std::size_t i = 0; i < actual.size(); ++i) {
    if (actual[i] == expected[i]) continue;
    throw std::runtime_error(matrix.forms[i / record_bytes].instruction + " byte " + to_string(i % record_bytes) +
                             " expected " + to_string(static_cast<unsigned char>(expected[i])) +
                             " got " + to_string(static_cast<unsigned char>(actual[i])));
  }
  std::cout << "Injected structure faults: " << faults << (order == "be" ? " big\n" : " little\n")
            << std::flush;
}

void ExecuteSaves(const Json& rows, const string& compiler, const string& include,
                  const fs::path& state, bool big) {
  string code = Read(state) + "\n#include \"abcd/native/vector.h\"\n";
  string entries;
  for (const auto& row : rows) {
    const auto name = row.at("symbol").get<string>();
    if (!name.starts_with("round_trip_") && !name.starts_with("byte_slot_")) continue;
    code += Read(fs::path("proof") / row.at("source").get<string>()) + "\n";
    const unsigned bytes = name.starts_with("byte_slot_") ? 8 :
                           name.back() == 'b' ? 1 : name.back() == 'h' ? 2 : 4;
    constexpr std::string_view interleaved = "round_trip_st";
    const unsigned fields = name.starts_with(interleaved) ? name.at(interleaved.size()) - '0' : 1;
    entries += "{" + row.at("id").get<string>() + "," + to_string(bytes) + "," + to_string(fields) + "},";
  }
  code += "constexpr bool big = " + to_string(big) + ";\n"
          "struct Save {void (*run)(RegisterState&); unsigned bytes, fields;}; Save saves[] = {" + entries + "};\n";
  Write("saves.cc", code + R"cpp(
int main() {
  static_assert(std::size(saves) == 27);
  for (auto [run, bytes, fields] : saves) {
    RegisterState s;
    constexpr u64 low = 0x0706050403020100ull;
    for (unsigned j = 0; j < fields; ++j)
      s.vectors[8 + j] = {low + j * 0x1010101010101010ull, ~low};
    const auto before = s.vectors;
    run(s);
    if (s.sp != 128) return 1;
    for (unsigned j = 0; j < fields; ++j) {
      if (s.vectors[8 + j][0] != before[8 + j][0]) return 2;
      for (unsigned i = 0; i < 8; ++i) {
        const auto at = 128 - fields * 16 + (bytes == 8 ? 3 : 0) +
                        (i / bytes * fields + j) * bytes + i % bytes;
        if (s.memory[at] != 16 * j + (big ? (i ^ (bytes - 1)) : i)) return 3;
      }
    }
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "saves.cc", "-o", "saves.o"});
  RunChecked({compiler, "saves.o", "-o", "saves"});
  RunChecked({"./saves"});
}

void CheckRegisterWriters(const string& engine, bool big, const string& compiler,
                          const string& include, const fs::path& state) {
  const auto caller = [](string setup, string target = "pair") {
    return "sub sp,sp,#32\nstr x30,[sp,#16]\n" + setup + "\nadr x30," + target +
           "\nblr x30\nldr x30,[sp,#16]\nadd sp,sp,#32\nret";
  };
  const auto across_call = [](bool refresh) {
    return string("sub sp,sp,#32\nstp x19,x30,[sp,#16]\n") +
           (refresh ? "bl prior\nadr x19,pair\n" : "adr x19,pair\nbl prior\n") +
           "mov x3,sp\nblr x19\nldp x19,x30,[sp,#16]\nadd sp,sp,#32\nret";
  };
  Assemble("indirect", ".hidden pair,typed,variable,prior,guard_leaf\n" +
      Function("safe", caller("add x3,sp,#8")) +
      Function("pair", "stp w1,w2,[x3],#8\nret") +
      Function("overlap", caller("add x3,sp,#12")) +
      Function("escape", caller("add x3,sp,#28")) +
      Function("external", caller("mov x3,x1")) +
      Function("joined", caller("mov x3,sp\ncbz x0,1f\nadd x3,sp,#8\n1: nop")) +
      Function("unsafe_join", caller("mov x3,sp\ncbz x0,1f\nadd x3,sp,#9\n1: nop")) +
      Function("typed", "ldr w0,[x3]\nstr w1,[x3]\nret") +
      Function("typed_safe", caller("add x3,sp,#12", "typed")) +
      Function("typed_overlap", caller("add x3,sp,#13", "typed")) +
      Function("variable", "str w1,[x3,x2]\nret") +
      Function("unbounded", caller("mov x3,sp", "variable")) +
      Function("interior", caller("mov x3,sp", "pair+4")) +
      Function("conflicting", "sub sp,sp,#32\nstr x30,[sp,#16]\nmov x3,sp\nadr x9,pair\n"
                              "cbz x0,1f\nadr x9,typed\n1: blr x9\nldr x30,[sp,#16]\nadd sp,sp,#32\nret") +
      Function("mixed", caller("cbz x0,1f\nmov x3,sp\n1: nop")) +
      Function("repeat", "sub sp,sp,#32\nstr x30,[sp,#16]\nmov x3,sp\nadr x9,pair\nblr x9\n"
                         "add x3,sp,#8\nadr x10,pair\nblr x10\nldr x30,[sp,#16]\nadd sp,sp,#32\nret") +
      Function("prior", "ret") + Function("inherited", across_call(false)) +
      Function("refreshed", across_call(true)) +
      Function("typed_external", caller("mov x3,x1", "typed")) +
      Function("guard_parent", "sub sp,sp,#32\nstr x30,[sp,#16]\nadr x9,guard_leaf\nblr x9\n"
                               "mov x2,#42\nldr x30,[sp,#16]\nadd sp,sp,#32\nret") +
      Function("guard_leaf", "str x30,[sp,#-16]!\nstr x1,[x3]\nldr x30,[sp],#16\nret") +
      Function("guard_inherited", "stp x19,x30,[sp,#-16]!\nadr x19,guard_leaf\nbl prior\n"
                                  "blr x19\nldp x19,x30,[sp],#16\nret"), big);
  for (bool shared : {false, true}) {
    const string dir = shared ? "movable" : "fixed";
    const auto image = dir + ".elf";
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", shared ? "-shared" : "-static",
                "-e", "safe", "-o", image, "indirect.o"});
    const auto rows = Export(engine, image, dir);
    Require(rows.size() == 23, rows.dump());
    for (auto id : {0, 1, 5, 7, 8, 10, 15, 16, 18})
      Require(rows.at(id).contains("source"), dir + rows.at(id).dump());
    const auto& inherited = rows.at(17);
    Require(shared ? inherited.at("refused") == "unproven_callee" && inherited.at("byte_offset") == 20
                   : inherited.contains("source"), dir + inherited.dump());
    Require(rows.at(12).at("refused") == "unresolved_call_target" &&
            rows.at(13).at("refused") == "unproven_register_target", dir + rows.at(13).dump());
    for (auto id : {2, 3, 4, 6, 9, 11, 14, 19}) {
      const auto& row = rows.at(id);
      Require(!row.contains("source") && row.at("refused") == "unproven_callee" &&
              row.at("byte_offset") == (id == 6 ? 28 : id == 14 ? 24 : 16), dir + row.dump());
    }
    for (auto id : {2, 3, 6, 9, 11, 12, 13, 14, 17})
      Require(!rows.at(id).contains("checked_return"), dir + rows.at(id).dump());
    for (auto id : {4, 19}) {
      const auto& row = rows.at(id);
      Require(row.contains("checked_return"), dir + row.dump());
      const auto& checked = row.at("checked_return");
      const auto& alias = checked.at("observations").at("stack_aliases").at(0);
      Require(checked.at("registers") == Json::array({30}) && checked.at("stack_pointer") == true &&
              alias.at("known_footprint") == true && alias.at("through_call") == true &&
              alias.at("offset") == 16 && alias.at("writes").size() == 1, row.dump());
      const auto& write = alias.at("writes").at(0);
      Require(write.at("input") == 1 && write.at("begin") == 0 &&
              write.at("end") == (id == 4 ? 8 : 4), row.dump());
    }
    const auto& safe = rows.at(0);
    const auto& parent = rows.at(20);
    const auto& leaf = rows.at(21);
    Require(!parent.contains("source") && parent.contains("checked_return") &&
            parent.at("checked_return").at("checked_dependencies") == Json::array({"checked_function_21"}),
            dir + parent.dump());
    const auto& conditional = rows.at(22);
    Require(!conditional.contains("checked_return") && !conditional.contains("source") &&
            conditional.at("call_summary").at("calls").at(1).contains("conditional_transfer"),
            dir + conditional.dump());
    Require(safe.at("call_summary").at("calls").at(0).at("target_register") == 30 &&
            !safe.contains("scalar_projection"), safe.dump());
    const auto body = [&](unsigned id) {
      return Read(fs::path(dir) / rows.at(id).at("source").get<string>());
    };
    const auto& external = rows.at(4);
    const auto checked = Read(fs::path(dir) / external.at("checked_return").at("path").get<string>());
    const auto guard = [&](const Json& row) {
      return Read(fs::path(dir) / row.at("checked_return").at("path").get<string>());
    };
    Write(dir + ".cc", Read(state) + "\n" + body(1) + "\n" + body(0) + "\n" + checked +
        "\n" + guard(leaf) + "\n" + guard(parent) +
        "\nconstexpr u64 wrapper = " + parent.at("va").dump() + "ull;\n" +
        "\nconstexpr u64 guarded = " + external.at("va").dump() + "ull;\n" +
        "\nconstexpr u64 entry = " + safe.at("va").dump() + "ull;\n" +
        "constexpr bool shared = " + (shared ? "true" : "false") + R"cpp(;
int main() {
  for (u64 bias : {0ull, 0x100000000ull}) for (u64 address : {16ull, 80ull, 112ull}) {
    RegisterState s;
    s.literal_pc = wrapper + (shared ? bias : 0);
    s.x3 = address;
    s.x1 = 77;
    if (checked_function_20(s) != (address == 16)) return 14;
    if (s.x2 != (address == 80 ? 0u : 42u) || s.x30 != (address == 16 ? 30u : 77u)) return 15;
    if (s.sp != (address == 80 ? 96u : 128u) || s.accesses != (address == 80 ? 4u : 5u)) return 16;
  }
  for (u64 bias : {0ull, 0x100000000ull}) for (u64 address : {16ull, 112ull}) {
    for (int fault = -1; fault < 4; ++fault) {
      RegisterState s;
      s.literal_pc = guarded + (shared ? bias : 0);
      s.x1 = address;
      s.x2 = 0x55667788;
      s.fault = fault;
      try {
        if (checked_function_4(s) != (address == 16) || fault >= 0) return 7;
      } catch (int) {
        if (fault < 0) return 8;
      }
      if (s.accesses != unsigned(fault < 0 ? 4 : fault + 1) || s.sp != (fault < 0 ? 128u : 96u)) return 9;
      if (fault > 0 && s.x30 != s.literal_pc + 20) return 10;
      if (fault == 0 && s.x30 != 30) return 11;
      if (fault < 0 && (s.x30 == 30) != (address == 16)) return 12;
      if (s.x3 != (fault == 0 ? 16u : fault == 1 || fault == 2 ? address : address + 8)) return 13;
    }
  }
  for (u64 bias : {0ull, 0x100000000ull}) for (int fault = -1; fault < 4; ++fault) {
    RegisterState s;
    s.literal_pc = entry + (shared ? bias : 0);
    s.x1 = 0x11223344;
    s.x2 = 0x55667788;
    s.fault = fault;
    try {
      function_0(s);
      if (fault >= 0) return 1;
    } catch (int) {
      if (fault < 0) return 2;
    }
    if (s.accesses != unsigned(fault < 0 ? 4 : fault + 1) || s.sp != (fault < 0 ? 128u : 96u)) return 3;
    if (s.x30 != (fault <= 0 ? 30u : s.literal_pc + 20)) return 4;
    if (s.x3 != (fault == 0 ? 16u : fault == 1 || fault == 2 ? 104u : 112u)) return 5;
    s.fault = -1;
    const auto words = s.load_pair_)cpp" + (big ? "be" : "le") + R"cpp(<32>(104, false, true);
    if (words[0] != (fault < 0 || fault > 1 ? s.x1 : 0) ||
        words[1] != (fault < 0 || fault > 2 ? s.x2 : 0)) return 6;
  }
}
)cpp");
    RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", dir + ".cc", "-o", dir + ".o"});
    RunChecked({compiler, dir + ".o", "-o", dir + "-host"});
    RunChecked({"./" + dir + "-host"});
  }
}

void CheckTransferWriters(const string& engine, bool big, const string& emulator,
                        const string& compiler, const string& include, const fs::path& state) {
  const auto caller = [](unsigned offset, string target = "relay") {
    return "sub sp,sp,#64\nstr x30,[sp,#32]\nadd x3,sp,#" + to_string(offset) +
           "\nbl " + target + "\nldr x30,[sp,#32]\nadd sp,sp,#64\nret";
  };
  Assemble("writers",
      Function("copy_pair", "ldr q0,[x1]\nldr q1,[x1,#16]\nstp q0,q1,[x3]\nret") +
      Function("relay", "b copy_pair") + Function("forward", "b relay") +
      Function("safe", caller(0)) + Function("second_hits_link", caller(16)) +
      Function("second_escapes", caller(48)) +
      Function("dynamic_store", "str d0,[x3,x2]\nret") +
      Function("dynamic_tail", "b dynamic_store") +
      Function("unknown_extent", "str x30,[sp,#-16]!\nmov x3,sp\nbl dynamic_tail\nldr x30,[sp],#16\nret") +
      Function("ordered", "str q1,[x3]\ndmb ish\nret") + Function("ordered_tail", "b ordered") +
      // Equal register numbers denote disjoint vector and general slots.
      Function("post", "ldr q0,[x1],#16\nldr q1,[x1]\nstp q0,q1,[x3],#32\nret") +
      Function("post_tail", "b post") + Function("post_safe", caller(0, "post_tail")) +
      Function("post_hit", caller(16, "post_tail")) +
      Function("pre", "ldr q0,[x1]\nldr q1,[x1,#16]\nstp q0,q1,[x3,#-32]!\nret") +
      Function("pre_tail", "b pre") + Function("pre_safe", caller(32, "pre_tail")) +
      Function("pre_hit", caller(48, "pre_tail")) +
      Function("again", "str q3,[x3],#32\nstr q4,[x3]\nret") +
      Function("again_tail", "b again") + Function("advanced_hit", caller(0, "again_tail")) +
      Function("advanced_gap", "sub sp,sp,#64\nstr x30,[sp,#16]\nmov x3,sp\nbl again_tail\n"
                               "ldr x30,[sp,#16]\nadd sp,sp,#64\nret") +
      Function("integer_post", "ldp x4,x5,[x1,#-16]!\nstp x4,x5,[x3],#16\nret") +
      Function("integer_post_tail", "b integer_post") +
      Function("integer_pre", "ldp x4,x5,[x1],#16\nstp x4,x5,[x3,#-16]!\nret") +
      Function("integer_pre_tail", "b integer_pre") +
      Function("integer_pre_safe", caller(32, "integer_pre_tail")) +
      Function("integer_pre_hit", caller(40, "integer_pre_tail")) +
      Function("scatter", "ld1 {v3.2s,v4.2s},[x1],#16\nst2 {v3.2s,v4.2s},[x3],x2\nret") +
      Function("scatter_tail", "b scatter") +
      Function("scatter_safe", caller(16, "scatter_tail")) +
      Function("scatter_hit", caller(20, "scatter_tail")) +
      Function("scatter_escape", caller(52, "scatter_tail")) +
      Function("unknown_next", "st1 {v3.s}[3],[x3],x2\nst1 {v3.s}[0],[x3]\nret") +
      Function("unknown_next_tail", "b unknown_next") +
      Function("unknown_next_call", caller(0, "unknown_next_tail")) +
      Function("lane", "ld1r {v3.4s},[x1]\nst1 {v3.s}[3],[x3],#4\nret") +
      Function("lane_tail", "b lane") + Function("lane_safe", caller(28, "lane_tail")) +
      Function("lane_hit", caller(32, "lane_tail")) +
      Function("ordered_call", caller(0, "ordered_tail")) +
      Function("incoming_tail", "b incoming") +
      Function("incoming", "ldr x4,[sp]\nldr x5,[sp,#8]\nstp x4,x5,[x3]\nret") +
      Function("incoming_safe", caller(16, "incoming_tail")) +
      Function("incoming_hit", caller(24, "incoming_tail")) +
      Function("incoming_release", "sub sp,sp,#16\nldr x4,[sp,#24]\nadd sp,sp,#16\nstlr x4,[x3]\nret") +
      Function("incoming_release_tail", "b incoming_release") +
      Function("crossing", "sub sp,sp,#16\nstp x4,x5,[sp,#8]\nadd sp,sp,#16\nstr x2,[x3]\nret") +
      Function("crossing_tail", "b crossing"), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-e", "forward",
              "-o", "writers.elf", "writers.o"});
  const auto rows = Export(engine, "writers.elf", "writers");
  Require(rows.size() == 50, rows.dump());
  for (auto id : {0, 1, 2, 3, 6, 7, 9, 10, 11, 12, 13, 15, 16, 17, 19, 20, 22, 23, 24, 25, 26, 27,
                  29, 30, 31, 34, 35, 37, 38, 39, 42, 43, 44, 46, 47, 48})
    Require(rows.at(id).contains("source"), rows.at(id).dump());
  for (auto id : {4, 5, 8, 14, 18, 21, 28, 32, 33, 36, 40, 41, 45, 49}) {
    const auto& row = rows.at(id);
    Require(!row.contains("source") && row.at("refused") == "unproven_callee" &&
            row.at("byte_offset") == (id == 8 ? 8 : id == 49 ? 0 : 12), row.dump());
  }
  for (auto id : {1, 2, 7, 10, 12, 16, 20, 24, 26, 30, 35, 38, 42, 47}) {
    const auto& guarantees = rows.at(id).at("call_summary").at("entry_guarantees");
    if (id == 42 || id == 47)
      Require(std::find(guarantees.begin(), guarantees.end(), "no_memory_read") == guarantees.end(),
              rows.at(id).dump());
    Require(std::find(guarantees.begin(), guarantees.end(), "return_convention") != guarantees.end() &&
            !rows.at(id).contains("scalar_projection"), rows.at(id).dump());
    for (auto fact : {"preserves_caller_frame", "no_memory_write", "no_fault"})
      Require(std::find(guarantees.begin(), guarantees.end(), fact) == guarantees.end(), rows.at(id).dump());
  }

  Assemble("writer_guest", ".text\n.global _start\n_start:\nsub sp,sp,#176\nmov x3,sp\n"
      "adr x1,input\nbl forward\nadd x3,sp,#32\nadr x1,input\nbl post_tail\n"
      "add x3,x3,#32\nadr x1,input\nbl pre_tail\n"
      "add x3,sp,#96\nadr x1,input+16\nbl integer_post_tail\n"
      "add x3,x3,#16\nbl integer_pre_tail\n"
      "add x3,sp,#128\nadr x1,input\nmov x2,#27\nbl scatter_tail\n"
      "add x3,sp,#144\nadr x1,input\nldr q1,[x1]\nbl ordered_tail\n"
      "add x3,sp,#160\nbl incoming_tail\n"
      "mov x0,#1\nmov x1,sp\nmov x2,#176\nmov x8,#64\nsvc #0\n"
      "mov x0,#0\nmov x8,#93\nsvc #0\n.balign 16\ninput:\n"
      ".rept 32\n.byte .-input+1\n.endr\n", big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "writer_guest",
              "writer_guest.o", "writers.o"});
  const auto expected = RunChecked({emulator, "writer_guest"});
  Require(expected.size() == 176, "writer output size");
  string code = "#define ABCD_TEST_BARRIER_TRACE\n" + Read(state) + "\n#include \"abcd/native/vector.h\"\n";
  for (auto id : {0, 1, 2, 9, 10, 11, 12, 15, 16, 23, 24, 25, 26, 29, 30, 43, 42, 44})
    code += Read(fs::path("writers") / rows.at(id).at("source").get<string>()) + "\n";
  code += "constexpr u64 incoming_link = " + rows.at(44).at("va").dump() + "ull + 16;\n";
  Write("writer.cc", code + R"cpp(
int main() {
  for (auto run : {function_2, function_12, function_16}) for (int fault = -1; fault < 4; ++fault) {
    RegisterState s;
    s.x1 = 0;
    s.x3 = run == function_16 ? 96 : 64;
    for (unsigned i = 0; i < 32; ++i) s.memory[i] = i + 1;
    auto initial = s;
    s.fault = fault;
    try {
      run(s);
      if (fault >= 0) return 1;
      std::fwrite(s.memory.data() + 64, 1, 32, stdout);
    } catch (int) {
      if (fault < 0) return 2;
    }
    if (s.accesses != unsigned(fault < 0 ? 4 : fault + 1) || s.x30 != 30 || s.sp != 128) return 3;
    if (s.x1 != (run == function_12 && fault != 0 ? 16u : 0u)) return 6;
    if (s.x3 != (fault >= 0 ? initial.x3 : run == function_12 ? 96u : 64u)) return 7;
    for (unsigned i = 0; i < 2; ++i) {
      const auto expected = fault < 0 || fault > int(i)
          ? initial.read<128, )cpp" + (big ? "true" : "false") + R"cpp(>(16*i, false, true)
          : std::array<u64, 2>{};
      if (s.vectors[i] != expected) return 5;
    }
    const unsigned committed = fault < 0 ? 32 : fault == 3 ? 16 : 0;
    for (unsigned i = 0; i < 32; ++i)
      if (s.memory[64+i] != (i < committed ? i+1 : 0)) return 4;
  }
  for (auto run : {function_24, function_26}) for (int fault = -1; fault < 4; ++fault) {
    RegisterState s;
    const bool post = run == function_24;
    s.x1 = post ? 16 : 0;
    s.x3 = post ? 64 : 80;
    for (unsigned i = 0; i < 16; ++i) s.memory[i] = i + 1;
    auto initial = s;
    s.fault = fault;
    try {
      run(s);
      if (fault >= 0) return 8;
      std::fwrite(s.memory.data() + 64, 1, 16, stdout);
    } catch (int) {
      if (fault < 0) return 9;
    }
    const bool loaded = fault < 0 || fault >= 2;
    if (s.accesses != unsigned(fault < 0 ? 4 : fault + 1) || s.x30 != 30 || s.sp != 128) return 10;
    if (s.x1 != (loaded ? (post ? 0u : 16u) : initial.x1)) return 11;
    if (s.x3 != (fault < 0 ? (post ? 80u : 64u) : initial.x3)) return 12;
    const auto pair = initial.load_pair_)cpp" + (big ? "be" : "le") + R"cpp(<64>(0, false, true);
    if (s.x4 != (loaded ? pair[0] : initial.x4) || s.x5 != (loaded ? pair[1] : initial.x5)) return 13;
    const unsigned committed = fault < 0 ? 16 : fault == 3 ? 8 : 0;
    for (unsigned i = 0; i < 16; ++i)
      if (s.memory[64+i] != (i < committed ? i+1 : 0)) return 14;
  }
  for (int fault = -1; fault < 8; ++fault) {
    RegisterState s;
    s.x1 = 0;
    s.x2 = 27;
    s.x3 = 64;
    for (unsigned i = 0; i < 16; ++i) s.memory[i] = i + 1;
    s.fault = fault;
    try {
      function_30(s);
      if (fault >= 0) return 15;
      std::fwrite(s.memory.data() + 64, 1, 16, stdout);
    } catch (int) {
      if (fault < 0) return 16;
    }
    if (s.accesses != unsigned(fault < 0 ? 8 : fault + 1) || s.x30 != 30 || s.sp != 128) return 17;
    if (s.x1 != (fault < 0 || fault >= 4 ? 16u : 0u) || s.x3 != (fault < 0 ? 91u : 64u)) return 18;
    const unsigned committed = fault < 0 ? 16 : fault < 4 ? 0 : 4 * (fault - 4);
    for (unsigned i = 0; i < 16; ++i) {
      const unsigned source = (i % 8) / 4 * 8 + (i / 8) * 4 + i % 4;
      if (s.memory[64+i] != (i < committed ? source + 1 : 0)) return 19;
    }
  }
  for (int fault : {-1, 0}) {
    RegisterState s;
    s.x3 = 64;
    for (unsigned i = 0; i < 16; ++i) s.memory[i] = i + 1;
    s.vectors[1] = s.load_)cpp" + (big ? "be" : "le") + R"cpp(<128>(0, false, true);
    s.accesses = 0;
    s.fault = fault;
    try {
      function_10(s);
      if (fault >= 0) return 20;
      std::fwrite(s.memory.data() + 64, 1, 16, stdout);
    } catch (int) {
      if (fault < 0) return 21;
      for (unsigned i = 0; i < 16; ++i) if (s.memory[64+i]) return 22;
    }
    if (s.accesses != 1 || s.x30 != 30 || s.sp != 128) return 23;
    if (s.barriers != (fault < 0 ? 1u : 0u)) return 24;
    if (s.barriers && (s.accesses_before_barrier != 1 || s.domain != BarrierDomain::InnerShareable ||
                       s.scope != BarrierAccess::All)) return 25;
  }
  for (int fault = -1; fault < 4; ++fault) {
    RegisterState s;
    s.sp = 32;
    s.x3 = 64;
    for (unsigned i = 0; i < 16; ++i) s.memory[32+i] = i + 1;
    s.fault = fault;
    try {
      function_42(s);
      if (fault >= 0) return 26;
      std::fwrite(s.memory.data() + 64, 1, 16, stdout);
    } catch (int) {
      if (fault < 0) return 27;
    }
    if (s.sp != 32 || s.x30 != 30 || s.accesses != unsigned(fault < 0 ? 4 : fault + 1)) return 28;
    const unsigned committed = fault < 0 ? 16 : fault == 3 ? 8 : 0;
    for (unsigned i = 0; i < 16; ++i)
      if (s.memory[32+i] != i+1 || s.memory[64+i] != (i < committed ? i+1 : 0)) return 29;
  }
  for (int fault = -1; fault < 6; ++fault) {
    RegisterState s;
    for (unsigned i = 0; i < 16; ++i) s.memory[64+i] = 23 + i;
    s.fault = fault;
    try {
      function_44(s);
      if (fault >= 0) return 30;
    } catch (int) {
      if (fault < 0) return 31;
    }
    if (s.accesses != unsigned(fault < 0 ? 6 : fault + 1) || s.sp != (fault < 0 ? 128u : 64u) ||
        s.x30 != (fault <= 0 ? 30u : incoming_link)) return 32;
    const unsigned committed = fault < 0 || fault == 5 ? 16 : fault == 4 ? 8 : 0;
    for (unsigned i = 0; i < 16; ++i)
      if (s.memory[64+i] != 23+i || s.memory[80+i] != (i < committed ? 23+i : 0)) return 33;
  }
}
)cpp");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "writer.cc", "-o", "writer.o"});
  RunChecked({compiler, "writer.o", "-o", "writer"});
  Require(RunChecked({"./writer"}) == expected, "forwarded transfer writes");
}

std::size_t CheckBounds(const string& engine, bool big, const string& compiler,
                        const string& include, const fs::path& state) {
  const unsigned low = big ? 8 : 0;
  auto restore = [](unsigned offset) {
    return "str q8,[sp,#-16]!\nfmov d8,x0\nldr d8,[sp,#" + to_string(offset) + "]\nadd sp,sp,#16";
  };
  auto overwrite = [](unsigned offset) {
    return "str q8,[sp,#-16]!\nstr d0,[sp,#" + to_string(offset) + "]\nfmov d8,x0\nldr q8,[sp],#16";
  };
  struct Case {
    string name, body;
    const char* reason = nullptr;
    unsigned bad_offset = 0;
  };
  constexpr auto data = "control_enters_data";
  constexpr auto modified = "preserved_register_modified";
  std::vector<Case> cases{
      {"entry_data", ".byte 192,3,95,214", "mixed_mapping"},
      {"fall_into_data", "nop\n.byte 192,3,95,214", data, 4},
      {"branch_data", "b 1f\n1: .byte 192,3,95,214", data, 4},
      {"conditional_data", "cbz x0,1f\nret\n1: .byte 192,3,95,214", data, 8},
      {"register_data", "adr x5,1f\nbr x5\n1: .byte 192,3,95,214", data, 8},
      {"register_skip", "adr x5,2f\nbr x5\n" + pool + "2: nop"},
      {"two_pools", "b 2f\n" + pool + "2: b 3f\n" + pool + "3: nop"},
      {"second_pool", "b 2f\n" + pool + "2: b 1f\n" + pool + "nop", data, 24},
      {"quad_low", restore(low)},
      {"quad_wrong", restore(8 - low), "unrestored_register"},
      {"quad_pair", "stp q8,q9,[sp,#-32]!\nfmov d8,x0\nfmov d9,x1\nldp q8,q9,[sp],#32"},
      {"quad_index", "sub sp,sp,#32\nmov x4,#1\nstr q8,[sp,x4,lsl #4]\nfmov d8,x0\nldr q8,[sp,#16]\nadd sp,sp,#32"},
      {"quad_clobber", overwrite(low), modified},
      {"quad_high_write", overwrite(8 - low)},
      {"dirty_wrap", "ld4 {v6.8h-v9.8h},[x3]", modified},
      {"overwritten", "sub sp,sp,#32\nstr d8,[sp,#24]\nst1 {v0.2d,v1.2d},[sp]\n"
                      "fmov d8,x0\nldr d8,[sp,#24]\nadd sp,sp,#32", modified},
      {"saved_interleaved", "sub sp,sp,#32\nst2 {v8.2d,v9.2d},[sp]\nld2 {v8.4s,v9.4s},[x3]\n"
                            "ld2 {v8.2d,v9.2d},[sp],#32"},
      {"dirty_second", "ld2 {v7.4s,v8.4s},[x3]", modified},
      {"high_only", "ld2 {v7.d,v8.d}[1],[x3]"},
      {"saved", "sub sp,sp,#32\nst1 {v8.2d,v9.2d},[sp]\nld2 {v8.4s,v9.4s},[x3]\nld1 {v8.2d,v9.2d},[sp],#32"},
      {"stack_index", "sub sp,sp,#16\nmov x4,#16\nld1 {v0.16b},[sp],x4"},
      {"unknown_index", "ld1 {v0.16b},[sp],x4", "unproven_stack_index"},
      {"reserved", ".inst 0x0c408c60", "unknown_encoding"}};
  for (const string shape : {"8b", "4h", "2s", "16b", "8h", "4s"}) {
    for (unsigned count : {2u, 3u, 4u}) {
      const auto fields = to_string(count);
      const auto frame = to_string(count * 16);
      const auto operands = fields + " {v8." + shape + "-v" + to_string(7 + count) + "." + shape + "},[sp]";
      string body = "sub sp,sp,#" + frame + "\nst" + operands;
      for (unsigned i = 0; i < count; ++i) body += "\nfmov d" + to_string(8 + i) + ",x0";
      cases.push_back({"round_trip_st" + fields + "_" + shape,
                       body + "\nld" + operands + "\nadd sp,sp,#" + frame});
    }
    cases.push_back({"round_trip_" + shape, "sub sp,sp,#16\nst1 {v8." + shape +
                     "},[sp]\nfmov d8,x0\nld1 {v8." + shape + "},[sp]\nadd sp,sp,#16"});
    cases.push_back({"save_" + shape, "sub sp,sp,#16\nst1 {v8." + shape +
                     "},[sp]\nfmov d8,x0\nldr d8,[sp]\nadd sp,sp,#16", big ? "unrestored_register" : nullptr});
    cases.push_back({"restore_" + shape, "stp d8,d9,[sp,#-16]!\nfmov d8,x0\nld1 {v8." + shape +
                     "},[sp]\nadd sp,sp,#16", big ? "unrestored_register" : nullptr});
  }
  cases.push_back({"same_elements", "sub sp,sp,#16\nst1 {v8.8h},[sp]\nfmov d8,x0\n"
                                    "ld1 {v8.4h},[sp]\nadd sp,sp,#16"});
  cases.push_back({"multi_save", "sub sp,sp,#32\nst1 {v8.4s,v9.4s},[sp]\nfmov d8,x0\nfmov d9,x1\n"
                                "ld1 {v8.4s,v9.4s},[sp],#32"});
  cases.push_back({"diff_elements", "sub sp,sp,#16\nst1 {v8.8h},[sp]\nfmov d8,x0\n"
                                    "ld1 {v8.4s},[sp],#16", big ? "unrestored_register" : nullptr});
  cases.push_back({"low_clobber", "sub sp,sp,#16\nst1 {v8.16b},[sp]\nstrb w2,[sp,#7]\n"
                                 "fmov d8,x0\nld1 {v8.16b},[sp],#16", modified});
  cases.push_back({"high_clobber", "sub sp,sp,#16\nst1 {v8.16b},[sp]\nstrb w2,[sp,#8]\n"
                                  "fmov d8,x0\nld1 {v8.16b},[sp],#16"});
  cases.push_back({"scalar_overlap", "sub sp,sp,#16\nfmov x3,d8\nst1 {v8.16b},[sp]\nstrb w3,[sp,#" +
                   to_string(big ? 7 : 0) + "]\nmov x3,xzr\nfmov d8,x0\nld1 {v8.16b},[sp],#16",
                   big ? modified : nullptr});
  cases.push_back({"layout_join", "sub sp,sp,#16\ncbz x1,1f\nst1 {v8.8h},[sp]\nb 2f\n"
                                "1: st1 {v8.4h},[sp]\n2: fmov d8,x0\nld1 {v8.4h},[sp]\nadd sp,sp,#16"});
  cases.push_back({"layout_conflict", "sub sp,sp,#16\ncbz x1,1f\nst1 {v8.8h},[sp]\nb 2f\n"
                                    "1: st1 {v8.4s},[sp]\n2: fmov d8,x0\nld1 {v8.4h},[sp]\nadd sp,sp,#16",
                   big ? modified : nullptr});
  const string pair = "sub sp,sp,#32\nst2 {v7.16b,v8.16b},[sp]\n";
  const string reload = "fmov d8,x0\nld2 {v7.8b,v8.8b},[sp]\nadd sp,sp,#32";
  cases.push_back({"other_field", pair + "strb w1,[sp,#14]\n" + reload});
  cases.push_back({"last_lane", pair + "strb w1,[sp,#15]\n" + reload, modified});
  cases.push_back({"high_field", pair + "strb w1,[sp,#17]\n" + reload});
  cases.push_back({"wrong_width", pair + "fmov d8,x0\nld2 {v7.4h,v8.4h},[sp]\nadd sp,sp,#32",
                   "unrestored_register"});
  cases.push_back({"wrong_fields", pair + "fmov d8,x0\nld3 {v7.8b-v9.8b},[sp]\nadd sp,sp,#32", modified});
  cases.push_back({"field_join", "sub sp,sp,#32\ncbz x0,1f\nst2 {v7.8b,v8.8b},[sp]\nb 2f\n"
                   "1: st3 {v7.8b-v9.8b},[sp]\n2: " + reload, modified});
  cases.push_back({"wide_overlap", "sub sp,sp,#32\nst4 {v8.8b-v11.8b},[sp]\nstrb w1,[sp,#28]\n"
                   "fmov d8,x0\nld4 {v8.8b-v11.8b},[sp],#32", modified});
  const string save = "sub sp,sp,#16\nstur d8,[sp,#3]\n";
  const string restore_low = "\nfmov d8,x0\nldur d8,[sp,#3]\nadd sp,sp,#16";
  for (const string reg : {"b8", "h8", "s8"}) {
    const unsigned width = reg == "b8" ? 1 : reg == "h8" ? 2 : 4;
    const auto write = save + "stur " + reg + ",[sp,#";
    cases.push_back({"byte_slot_" + reg, write + to_string(big ? 11 - width : 3) + "]" + restore_low});
    cases.push_back({"byte_conflict_" + reg, write + to_string(big ? 3 : 11 - width) + "]" + restore_low, modified});
  }
  cases.push_back({"byte_other", save + "stur s9,[sp,#" + to_string(big ? 7 : 3) + "]" + restore_low, modified});
  cases.push_back({"byte_quad", "sub sp,sp,#32\nstur q8,[sp,#5]\nfmov d8,x0\nldur d8,[sp,#" +
                   to_string(5 + low) + "]\nadd sp,sp,#32"});
  cases.push_back({"byte_gpr", "sub sp,sp,#16\nstur x19,[sp,#3]\nstur w19,[sp,#" +
                   to_string(big ? 7 : 3) + "]\nmov x19,x1\nldur x19,[sp,#3]\nadd sp,sp,#16"});
  const string lanes = "sub sp,sp,#32\nadd x3,sp,#5\nst2 {v7.8b,v8.8b},[x3]\n";
  const string read_lanes = "\nfmov d8,x0\nld2 {v7.8b,v8.8b},[x3]\nadd sp,sp,#32";
  cases.push_back({"byte_lanes", lanes + "strb w1,[sp,#19]" + read_lanes});
  cases.push_back({"byte_last_lane", lanes + "strb w1,[sp,#20]" + read_lanes, modified});
  string source;
  for (const auto& item : cases) source += Function(item.name, item.body + "\nret");
  // The final data run extends beyond the symbol without another code marker.
  cases.push_back({"trailing_pool", "ldr q0,1f\nret\n" + pool});
  Assemble("bounds", source + Function(cases.back().name, cases.back().body) + pool, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-e", "register_skip",
              "-o", "linked", "bounds.o"});
  for (bool linked : {false, true}) {
    const auto rows = Export(engine, linked ? "linked" : "bounds.o", linked ? "proof-linked" : "proof");
    std::map<string, const Case*> pending;
    for (const auto& item : cases) pending.emplace(item.name, &item);
    Require(rows.size() == cases.size() && cases.size() == 86, "ABI and encoding case count");
    for (const auto& row : rows) {
      const auto name = row.at("symbol").get<string>();
      Require(pending.contains(name), "unexpected or duplicate symbol " + name);
      const auto& item = *pending.at(name);
      pending.erase(name);
      Require(row.value("refused", Json(nullptr)) == (item.reason ? Json(item.reason) : Json(nullptr)), row.dump());
      if (item.bad_offset) Require(row.at("byte_offset") == item.bad_offset, row.dump());
    }
    Require(pending.empty(), "missing ABI cases");
    if (!linked) ExecuteSaves(rows, compiler, include, state, big);
  }
  return cases.size();
}

std::uint32_t Instruction(const string& bytes, std::size_t offset) {
  std::uint32_t word = 0;
  for (unsigned i = 0; i < 4; ++i)
    word |= std::uint32_t(static_cast<unsigned char>(bytes.at(offset + i))) << (8 * i);
  return word;
}

void Evidence(const fs::path& directory, const string& order, const string& version,
              const Matrix& matrix, const Json& rows, const Json& baseline) {
  Require(Read("structures.o").at(5) == (order == "be" ? 2 : 1), "unexpected ELF byte order");
  RunChecked({"aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", "structures.o", "words.bin"});
  const auto text = Read("words.bin");
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", "structures.o"}));
  std::map<string, std::pair<std::size_t, std::size_t>> offsets;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    std::size_t start, size;
    string kind, name;
    if (!(fields >> std::hex >> start >> size >> kind >> name) || kind != "T") continue;
    Require(start <= text.size() && size <= text.size() - start && offsets.emplace(name, std::pair{start, size}).second,
            "invalid transfer symbol: " + line);
  }
  const Json runtime{{"environment", "linux-user"}, {"version", version.substr(0, version.find_first_of("\r\n"))},
                     {"cpus", Json::array({"max"})},
                     {"observed", {"v31", "v0", "v1", "v2", "memory64", "x3_offset", "x0"}}};
  Json cases = Json::array();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto name = rows.at(i).at("symbol").get<string>();
    const auto& prior = baseline.at(i);
    Require(prior.at("symbol") == name && rows.at(i).contains("source"), "unmatched " + name);
    const auto [start, size] = offsets.at(name);
    offsets.erase(name);
    // Only the first literal has an internal pool, branch and nop. It runs
    // in the differential but is not a single-instruction coverage witness.
    if (i == matrix.literal) {
      Require(size == 32, name + ": unexpected inline pool size");
      continue;
    }
    Require(size == 8 && Instruction(text, start + 4) == 0xd65f03c0u, name + ": expected instruction and RET");
    cases.push_back({{"word", Instruction(text, start)}, {"probe", name}, {"executions", 1},
                     {"byte_order", order}, {"oracle", "qemu"}, {"disabled", prior.value("refused", Json(nullptr))},
                     {"runtime", runtime}});
  }
  Require(cases.size() + 1 == rows.size() && offsets.empty(), "incomplete structure evidence");
  cli_fixture::WriteEvidenceFile(directory / ("structures.o." + order + ".json"), cases.dump());
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5 || (argc == 6 && string(argv[5]) == "--big"),
          "usage: native_structure_execution_test abcd host_cxx include_dir memory_state.inc [--big]");
  const bool big = argc == 6;
  const string order = big ? "be" : "le";
  const string emulator = big ? "qemu-aarch64_be" : "qemu-aarch64";
  const auto engine = fs::absolute(argv[1]).string();
  const fs::path compiler_path = argv[2];
  const auto compiler = compiler_path.has_parent_path() ? fs::absolute(compiler_path).string() : compiler_path.string();
  const auto include = fs::absolute(argv[3]).string();
  const auto state = fs::absolute(argv[4]);
  const auto* directory = std::getenv("ABCD_ARM64_EVIDENCE");
  const auto evidence = directory && *directory ? fs::absolute(directory) : fs::path{};
  std::vector<string> tools{"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", emulator, compiler};
  if (!evidence.empty()) tools.insert(tools.end(), {"aarch64-linux-gnu-nm", "aarch64-linux-gnu-objcopy"});
  for (const auto& tool : tools) {
    if (!cli_fixture::Available(tool.c_str())) {
      std::cout << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  CheckRegisterWriters(engine, big, compiler, include, state);
  CheckTransferWriters(engine, big, emulator, compiler, include, state);
  const Matrix matrix;
  Assemble("structures", matrix.Assembly(), big);
  const auto baseline = Export(engine, "structures.o", "baseline");
  Require(baseline.size() == matrix.forms.size(), "baseline count");
  for (std::size_t i = 0; i < baseline.size(); ++i) {
    const auto expected = i >= matrix.half && i < matrix.non_temporal ? Json("requires_fp16") : Json(nullptr);
    Require(baseline.at(i).value("refused", Json(nullptr)) == expected,
            matrix.forms[i].instruction + ": " + baseline.at(i).dump());
  }
  const auto rows = Export(engine, "structures.o", "out", true);
  Require(rows.size() == matrix.forms.size(), "enabled count");
  for (std::size_t i = 0; i < rows.size(); ++i)
    Require(rows.at(i).at("symbol") == "transfer" + to_string(i), rows.at(i).dump());
  const auto expected = Guest(matrix, emulator, big);
  CompareHost(matrix, rows, compiler, include, state, order, expected);
  const auto bounds = CheckBounds(engine, big, compiler, include, state);
  const auto version = RunChecked({emulator, "--version"});
  Require(!version.empty(), emulator + ": missing version");
  if (!evidence.empty()) Evidence(evidence, order, version, matrix, rows, baseline);
  std::cout << "Structure differential: " << emulator << ' ' << matrix.structures << " structures, "
            << matrix.forms.size() - matrix.structures << " register transfer functions, "
            << bounds << " ABI and encoding cases\n";
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "execution_evidence.h"

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;
using std::string_view;
using std::to_string;

constexpr unsigned window = 40;
constexpr auto lengths = [] {
  std::array<unsigned, 16> values{};
  for (unsigned i = 0; i < values.size(); ++i) values[i] = 128 * (i + 1);
  return values;
}();

struct Model {
  string name;
  std::vector<unsigned> bits;
};
const Model models[] = {{"max", std::vector<unsigned>(lengths.begin(), lengths.end())},
                        {"a64fx", {512}}, {"neoverse-v1", {256}}, {"neoverse-n2", {128}}};

string Pattern(unsigned factor, unsigned initial) {
  string data;
  for (unsigned i = 0; i < window; ++i) data += static_cast<char>((factor * i + initial) % 256);
  return data;
}
const string payload = Pattern(37, 169);
const string source = Pattern(101, 25);

string Hex(string_view bytes) {
  constexpr char digits[] = "0123456789abcdef";
  string text;
  for (unsigned char byte : bytes) {
    text += digits[byte >> 4];
    text += digits[byte & 15];
  }
  return text;
}

struct Probe {
  string name, instruction;
  std::uint32_t word;
  bool store;
  unsigned base, predicate;
  int immediate;
  unsigned advance = 0;
};

std::vector<Probe> Probes() {
  std::vector<Probe> probes;
  for (bool store : {false, true}) {
    const string mnemonic = store ? "str" : "ldr";
    const auto opcode = store ? 0xe5800000u : 0x85800000u;
    for (unsigned base : {0u, 8u, 17u}) {
      for (unsigned predicate = 0; predicate < 16; ++predicate) {
        auto add = [&](int immediate) {
          const auto field = static_cast<unsigned>(immediate) & 511u;
          const auto word = opcode | ((field >> 3) << 16) | ((field & 7) << 10) | (base << 5) | predicate;
          probes.push_back({mnemonic + "_" + to_string(base) + "_" + to_string(predicate) + "_" +
                                to_string(immediate + 256),
                            mnemonic + " p" + to_string(predicate) + ",[x" + to_string(base) + ",#" +
                                to_string(immediate) + ",mul vl]",
                            word, store, base, predicate, immediate});
        };
        if (base == 0 && predicate == 0) {
          for (int immediate = -256; immediate <= 255; ++immediate) add(immediate);
        } else {
          for (int immediate : {-256, -1, 0, 1, 255}) add(immediate);
        }
      }
    }
  }
  Require(probes.size() == 2 * (512 + 47 * 5), "predicate memory inventory");
  return probes;
}

void Write(const string& path, const string& bytes) {
  std::ofstream out(path, std::ios::binary);
  out << bytes;
  out.close();
  Require(out.good(), "write " + path);
}

string Function(const string& name, const string& body) {
  return ".text\n.global " + name + "\n.type " + name + ", %function\n" + name + ":\n" +
         body + "\nret\n.size " + name + ", .-" + name + "\n";
}

void Assemble(const string& name, const string& assembly, bool big) {
  Write(name + ".S", assembly);
  std::vector<string> command{"ccache", "aarch64-linux-gnu-gcc"};
  if (big) command.push_back("-mbig-endian");
  command.insert(command.end(), {"-Wa,-march=armv8.2-a+sve", "-c", name + ".S", "-o", name + ".o"});
  RunChecked(command);
}

std::uint64_t Word(string_view data, std::size_t start, unsigned bytes, bool big) {
  std::uint64_t value = 0;
  for (unsigned i = 0; i < bytes; ++i)
    value = (value << 8) | static_cast<unsigned char>(data.at(start + (big ? i : bytes - i - 1)));
  return value;
}

void CheckEncoding(const std::vector<Probe>& probes, bool big) {
  string assembly;
  for (const auto& p : probes) assembly += Function(p.name, p.instruction);
  Assemble("memory", assembly, big);
  RunChecked({"aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", "memory.o", "memory.bin"});
  const auto text = Read("memory.bin");
  Require(text.size() == 8 * probes.size(), "unexpected .text size");
  // ARM64 instruction words remain little endian in both data modes.
  for (std::size_t i = 0; i < probes.size(); ++i)
    Require(Word(text, i * 8, 4, false) == probes[i].word && Word(text, i * 8 + 4, 4, false) == 0xd65f03c0u,
            "assembler mismatch: " + probes[i].instruction);
}

Json Export(const string& engine, const string& object, const string& directory, int status, bool sve) {
  std::vector<string> command{engine, "d", "--json", object, "-o", directory, "--require-complete"};
  if (sve) command.insert(command.end(), {"--target-profile", "arm64+sve"});
  const auto report = Json::parse(RunChecked(command, status));
  auto rows = Json::parse(Read(fs::path(directory) / "manifest.json")).at("entries");
  Require(rows.is_array() && report.at("written") == std::count_if(rows.begin(), rows.end(),
              [](const Json& row) { return row.contains("source"); }), report.dump());
  return rows;
}

void CheckAddressRoles(const string& engine, bool big, const string& order) {
  const auto wrapper = [](const string& name, const string& target) {
    return Function(name, "str x30,[sp,#-16]!\nbl " + target + "\nadd x0,x0,#3\nldr x30,[sp],#16");
  };
  const auto reader = Function("reader", "ldr p1,[x0,#-1,mul vl]\nadd x0,x0,#17");
  const auto caller = wrapper("caller", "reader");
  const auto rest = Function("writer", "str p0,[x0,#1,mul vl]\nadd x0,x0,#17") +
                    wrapper("unsafe", "writer") +
                    Function("copy", "mov x2,x0\nldr p5,[x2,#3,mul vl]\nadd x0,x0,#8") +
                    Function("mixed", "ldr p0,[x0,#1,mul vl]\nldr w0,[x0,#4]") +
                    Function("mixed_copy", "mov x2,x0\nldr p0,[x2,#2,mul vl]\nldr w0,[x0,#4]") +
                    Function("replaced", "mov x0,#0\nldr p3,[x0]\nadd x0,x1,#1") +
                    Function("both", "ldr p1,[x0,#2,mul vl]\nstr p1,[x0,#-1,mul vl]\nadd x0,x0,#1");
  for (bool caller_first : {false, true}) {
    const string directory = "roles-" + order + (caller_first ? "-caller" : "-reader");
    Assemble("roles", (caller_first ? caller + reader : reader + caller) + rest, big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-e", "caller",
                "-o", "roles", "roles.o"});
    const auto rows = Export(engine, "roles", directory, 3, true);
    std::map<string, unsigned> expected{{"reader", 1}, {"caller", 1}, {"writer", 2}, {"unsafe", 0},
                                        {"copy", 1}, {"mixed", 1}, {"mixed_copy", 1},
                                        {"replaced", 0}, {"both", 3}};
    for (const auto& row : rows) {
      const auto name = row.at("symbol").get<string>();
      Require(expected.contains(name), row.dump());
      const auto mask = expected.at(name);
      expected.erase(name);
      if (name == "unsafe") {
        Require(row.at("refused") == "unproven_callee" && row.at("recovery_level") != "strict", row.dump());
        continue;
      }
      Require(row.at("recovery_level") == "strict" && !row.contains("parameter_layouts") &&
              !row.contains("element_layouts") && !row.contains("address_fields"), row.dump());
      const bool forwarded = name == "caller";
      Require(!row.contains(forwarded ? "address_inputs" : "forwarded_address_inputs"), row.dump());
      if (!mask) {
        Require(!row.contains("address_inputs"), row.dump());
        continue;
      }
      const auto& inputs = row.at(forwarded ? "forwarded_address_inputs" : "address_inputs");
      Require(inputs.size() == 1 && inputs[0].at("register") == 0 &&
              inputs[0].at("read") == bool(mask & 1) && inputs[0].at("write") == bool(mask & 2) &&
              inputs[0].at("indexed") == false, row.dump());
      if (forwarded) {
        const auto& args = row.at("address_arguments");
        Require(args.size() == 1 && args[0].at("offset") == 4 && args[0].at("base_register") == 0 &&
                args[0].at("argument_register") == 0 && args[0].at("displacement") == 0 &&
                args[0].at("callee_read") == true && args[0].at("callee_write") == false, row.dump());
      }
    }
    Require(expected.empty(), "missing scalable address roles");
  }
}

void CheckProofs(const string& engine, bool big, const string& order) {
  const auto code = Function("sp_load", "ldr p15,[sp]") +
                    Function("sp_store", "str p0,[sp,#-1,mul vl]") +
                    Function("frame_alias", "sub sp,sp,#16\nmov x8,sp\nldr p0,[x8]\nadd sp,sp,#16") +
                    Function("unproven_save", "str x19,[sp,#-16]!\nmov x19,#1\nstr p0,[x0]\nldr x19,[sp],#16") +
                    Function("keeps_gpr", "adr x8,1f\nldr p8,[x0]\nbr x8\n1:");
  Assemble("proof_mem", code, big);
  const auto rows = Export(engine, "proof_mem.o", "proof-" + order, 3, true);
  std::map<string, string> expected{{"sp_load", "unproven_dynamic_stack_access"},
                                    {"sp_store", "unproven_dynamic_stack_access"},
                                    {"frame_alias", "unproven_dynamic_stack_access"},
                                    {"unproven_save", "preserved_register_modified"}, {"keeps_gpr", ""}};
  for (const auto& row : rows) {
    const auto name = row.at("symbol").get<string>();
    Require(expected.contains(name), row.dump());
    const auto& reason = expected.at(name);
    Require(row.contains("source") == reason.empty() &&
            (reason.empty() ? !row.contains("refused") : row.at("refused") == reason), row.dump());
    expected.erase(name);
  }
  Require(expected.empty(), "missing predicate memory proof cases: " + rows.dump());
}

// Compile the emitted functions against an independently checked callback state.
constexpr auto host_state = R"cpp(
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include "abcd/arm64/scalable_predicate_memory.h"
using u64 = std::uint64_t;
using abcd::arm64::ScalablePredicate;
using abcd::arm64::ScalablePredicateAddress;
enum class Fault { None, State, Address, Byte };
constexpr std::uint64_t origin = ~std::uint64_t{15};
constexpr unsigned window = 40;
constexpr unsigned max_predicate = abcd::arm64::kMaxScalablePredicateBytes;
struct RegisterState {
    std::uint64_t x0 = 1, x8 = 2, x17 = 3;
    const unsigned bits, pt;
    const int imm;
    const bool store;
    const std::int64_t delta;
    const std::uint64_t base;
    std::array<std::uint8_t, window> memory{};
    std::array<std::array<std::uint8_t, max_predicate>, 16> predicates{};
    Fault fault = Fault::None;
    unsigned stop = 0, queries = 0, begins = 0, steps = 0, preg_reads = 0, preg_writes = 0;
    RegisterState(unsigned bits, unsigned pt, unsigned rn, int imm, bool store)
        : bits(bits), pt(pt), imm(imm), store(store), delta(std::int64_t{imm}*(bits/64)),
          base(origin + (pt & 1) - delta) {
        if (rn == 0) x0 = base;
        else if (rn == 8) x8 = base;
        else if (rn == 17) x17 = base;
        else std::abort();
        for (unsigned i = 0; i < memory.size(); ++i)
            if (!store) memory[i] = static_cast<std::uint8_t>(37*i+169);
        for (auto& p : predicates) p.fill(0x96);
        for (unsigned i = 0; i < max_predicate; ++i) predicates[pt][i] = static_cast<std::uint8_t>(101*i+25);
    }
    unsigned sve_vector_bits() {
        if (++queries != 1 || begins || steps || preg_reads || preg_writes) std::abort();
        if (fault == Fault::State) throw 42;
        return bits;
    }
    std::uint64_t begin_sve_predicate_memory(ScalablePredicateAddress addr) {
        if (queries != 1 || begins++ || steps || preg_reads || preg_writes || addr.stack ||
            addr.store != store || addr.base != base || addr.byte_offset != delta ||
            !addr.TagChecked() || addr.BaseAligned() != !(pt & 1)) std::abort();
        if (fault == Fault::Address) throw 42;
        return addr.base + addr.byte_offset;
    }
    unsigned byte_index(std::uint64_t access, unsigned ordinal) {
        if (begins != 1 || ordinal != steps++ || ordinal >= bits/64 || preg_writes ||
            preg_reads != unsigned(store) || access != origin+(pt & 1)) std::abort();
        if (fault == Fault::Byte && ordinal == stop) throw 42;
        // Exercise modular address arithmetic even when the virtual end wraps.
        const auto addr = access + ordinal;
        return static_cast<unsigned>(addr - origin);
    }
    std::uint8_t load_sve_predicate_byte(std::uint64_t access, unsigned ordinal) {
        if (store) std::abort();
        return memory.at(byte_index(access, ordinal));
    }
    void store_sve_predicate_byte(std::uint64_t access, unsigned ordinal, std::uint8_t value) {
        if (!store) std::abort();
        memory.at(byte_index(access, ordinal)) = value;
    }
    std::span<const std::uint8_t> read_sve_predicate(unsigned reg, unsigned width) {
        if (!store || begins != 1 || steps || preg_reads++ || reg != pt || width != bits) std::abort();
        return {predicates[reg].data(), bits/64};
    }
    void write_sve_predicate(unsigned reg, const ScalablePredicate& value) {
        if (store || begins != 1 || steps != bits/64 || preg_writes++ || reg != pt ||
            value.Bytes().size() != bits/64) std::abort();
        const auto bytes = value.Bytes();
        std::copy(bytes.begin(), bytes.end(), predicates[reg].begin());
    }
};
)cpp";

constexpr auto host_checks = R"cpp(};
void check_fault(const Probe& p, unsigned bits, Fault kind, unsigned stop) {
    RegisterState state(bits,p.pt,p.rn,p.imm,p.store);
    const auto old = state;
    state.fault = kind;
    state.stop = stop;
    try { p.run(state); std::abort(); }
    catch (int error) {
        const auto expected_steps = kind == Fault::Byte ? stop+1 : 0;
        if (error != 42 || state.queries != 1 || state.begins != (kind != Fault::State) ||
            state.steps != expected_steps || state.preg_reads != (p.store && kind == Fault::Byte) ||
            state.preg_writes || state.predicates != old.predicates ||
            state.x0 != old.x0 || state.x8 != old.x8 || state.x17 != old.x17) std::abort();
        auto wanted = old.memory;
        if (p.store && kind == Fault::Byte)
            std::copy_n(old.predicates[p.pt].begin(), stop, wanted.begin()+(p.pt&1));
        if (state.memory != wanted) std::abort();
    }
}
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const unsigned bits = std::atoi(argv[1]);
    for (const auto& p : probes) {
        RegisterState state(bits,p.pt,p.rn,p.imm,p.store);
        const auto old = state;
        p.run(state);
        if (state.queries != 1 || state.begins != 1 || state.steps != bits/64 ||
            state.preg_reads != p.store || state.preg_writes == p.store ||
            state.x0 != old.x0 + p.advance || state.x8 != old.x8 || state.x17 != old.x17) std::abort();
        auto wanted_memory = old.memory;
        auto wanted_regs = old.predicates;
        std::array<std::uint8_t, window> output{};
        if (p.store) {
            std::copy_n(old.predicates[p.pt].begin(), bits/64, wanted_memory.begin()+(p.pt&1));
            output = state.memory;
        } else {
            std::copy_n(old.memory.begin()+(p.pt&1), bits/64, wanted_regs[p.pt].begin());
            std::copy_n(state.predicates[p.pt].begin(), bits/64, output.begin());
        }
        if (state.memory != wanted_memory || state.predicates != wanted_regs ||
            std::fwrite(output.data(), output.size(), 1, stdout) != 1) std::abort();
        check_fault(p,bits,Fault::State,0);
        check_fault(p,bits,Fault::Address,0);
        for (unsigned stop = 0; stop < bits/64; ++stop) check_fault(p,bits,Fault::Byte,stop);
    }
}
)cpp";

void CompileHost(const string& compiler, const string& include, const string& directory,
                 const Json& rows, const std::vector<Probe>& probes) {
  std::ostringstream program;
  program << host_state;
  for (const auto& row : rows) program << Read(fs::path(directory) / row.at("source").get<string>()) << '\n';
  program << "struct Probe {void (*run)(RegisterState&); unsigned rn, pt; int imm; bool store; unsigned advance;};\n"
             "const Probe probes[] = {\n";
  for (std::size_t i = 0; i < probes.size(); ++i) {
    const auto& p = probes[i];
    program << '{' << rows.at(i).at("id").get<string>() << ',' << p.base << ',' << p.predicate << ','
            << p.immediate << ',' << p.store << ',' << p.advance << "},\n";
  }
  program << host_checks;
  Write("host.cc", program.str());
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include, "-c", "host.cc", "-o", "host.o"});
  RunChecked({compiler, "host.o", "-o", "host"});
}

string Data(const string& bytes) {
  string result = ".byte ";
  for (unsigned char byte : bytes) result += to_string(byte) + ",";
  result.back() = '\n';
  return result;
}

void CompileGuest(const std::vector<Probe>& probes, bool big, const string& object) {
  std::ostringstream code;
  code << ".text\n.global _start\n_start:\nadr x19,results\nadr x20,payload\nadr x21,scratch\n"
          "adr x23,source\nrdvl x24,#1\nstr x24,[x19],#8\nlsr x24,x24,#3\n";
  for (const auto& p : probes) {
    code << "ldr p" << p.predicate << ",[x23]\n";
    if (p.store)
      code << "stp xzr,xzr,[x21]\nstp xzr,xzr,[x21,#16]\nstr xzr,[x21,#32]\n";
    code << "add x25," << (p.store ? "x21" : "x20") << ",#" << (p.predicate & 1) << '\n'
         << "mov x26,#" << p.immediate << "\nmsub x" << p.base << ",x26,x24,x25\n";
    if (p.advance) code << "add x27,x0,#" << p.advance << '\n';
    code << "bl " << p.name << '\n';
    if (p.advance) code << "cmp x0,x27\nb.ne failed\n";
    if (p.store)
      code << "ldp x2,x3,[x21]\nstp x2,x3,[x19]\nldp x2,x3,[x21,#16]\nstp x2,x3,[x19,#16]\n"
              "ldr x2,[x21,#32]\nstr x2,[x19,#32]\n";
    else
      code << "str p" << p.predicate << ",[x19]\n";
    code << "add x19,x19,#" << window << '\n';
  }
  code << "adr x1,results\nsub x2,x19,x1\n1: mov x0,#1\nmov x8,#64\nsvc #0\ncmp x0,#0\nb.le failed\n"
          "add x1,x1,x0\nsubs x2,x2,x0\nb.ne 1b\nmov x0,#0\nb exit\nfailed: mov x0,#1\nexit: mov x8,#93\n"
          "svc #0\n.section .rodata\n.balign 8\npayload:\n" << Data(payload) << "source:\n" << Data(source)
       << ".bss\n.balign 8\nscratch: .skip " << window << "\nresults: .skip " << 8 + window * probes.size() << '\n';
  Assemble("driver", code.str(), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "guest", "driver.o", object});
}

void Compare(const std::vector<Probe>& probes, const string& emulator, bool big) {
  std::map<unsigned, string> hosts;
  const auto size = probes.size() * window;
  for (unsigned bits : lengths) {
    const auto& host = hosts.emplace(bits, RunChecked({"./host", to_string(bits)})).first->second;
    Require(host.size() == size, emulator + ": host size for VL " + to_string(bits));
  }
  for (const auto& model : models) {
    for (unsigned bits : model.bits) {
      const auto cpu = model.name == "max" ? "max,sve-default-vector-length=" + to_string(bits / 8) : model.name;
      const auto raw = RunChecked({emulator, "-cpu", cpu, "guest"});
      Require(raw.size() == 8 + size && Word(raw, 0, 8, big) == bits / 8, emulator + " " + cpu + ": size or VL");
      const auto& host = hosts.at(bits);
      const auto length = bits / 64;
      for (std::size_t i = 0; i < probes.size(); ++i) {
        const auto& p = probes[i];
        const auto parity = p.predicate & 1;
        string expected(window, '\0');
        if (p.store)
          std::copy_n(source.begin(), length, expected.begin() + parity);
        else
          std::copy_n(payload.begin() + parity, length, expected.begin());
        const auto guest = string_view(raw).substr(8 + i * window, window);
        const auto emitted = string_view(host).substr(i * window, window);
        if (guest != expected || emitted != expected)
          throw std::runtime_error(emulator + " " + cpu + " " + p.instruction + " guest=" + Hex(guest) +
                                   " emitted=" + Hex(emitted) + " expected=" + Hex(expected));
      }
    }
  }
}

// cli_fixture rejects signalled processes. Here the exact signal is the
// observation, and only this child must have core dumps disabled.
void ExpectSegmentationFault(const string& emulator, const string& instruction) {
  const auto child = fork();
  Require(child >= 0, "fork guarded guest");
  if (child == 0) {
    const rlimit limit{0, 0};
    if (setrlimit(RLIMIT_CORE, &limit) != 0) _exit(126);
    execlp(emulator.c_str(), emulator.c_str(), "-cpu", "max,sve-default-vector-length=128",
           "guarded_guest", static_cast<char*>(nullptr));
    _exit(127);
  }
  int status = 0;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) throw std::runtime_error("wait for guarded guest");
  Require(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV,
          emulator + " expected SIGSEGV for " + instruction + " wait status " + to_string(status));
}

void FaultPage(bool big, const string& emulator) {
  constexpr unsigned prefix = 6;
  const auto page_size = sysconf(_SC_PAGESIZE);
  Require(page_size > 2 * static_cast<long>(prefix), "invalid page size");
  const auto page = static_cast<std::size_t>(page_size);
  const string initial(2 * page, static_cast<char>(0xa5));
  const string setup = ".text\n.global _start\n_start:\nmov x0,#-100\nadr x1,pathname\nmov x2,#2\n"
      "mov x3,#0\nmov x8,#56\nsvc #0\ntbnz x0,#63,failed\nmov x4,x0\nmov x0,#0\nldr x1,=" +
      to_string(2 * page) + "\nmov x2,#3\nmov x3,#1\nmov x5,#0\nmov x8,#222\nsvc #0\ntbnz x0,#63,failed\n"
      "ldr x1,=" + to_string(page) + "\nadd x19,x0,x1\nmov x0,x19\nmov x2,#0\nmov x8,#226\nsvc #0\n"
      "cbnz x0,failed\nsub x0,x19,#" + to_string(prefix) + "\nptrue p0.b\n";
  const string end = "failed:\nmov x0,#33\nmov x8,#93\nsvc #0\n.ltorg\npathname: .asciz \"guarded-bytes.bin\"\n";
  auto observe = [&](const string& instruction, unsigned minimum, unsigned maximum) {
    Write("guarded-bytes.bin", initial);
    Assemble("guarded_memory", setup + instruction + end, big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-o", "guarded_guest", "guarded_memory.o"});
    ExpectSegmentationFault(emulator, instruction);
    const auto actual = Read("guarded-bytes.bin");
    Require(actual.size() == initial.size(), "guarded file length changed");
    for (unsigned count = minimum; count <= maximum; ++count) {
      auto expected = initial;
      std::fill_n(expected.begin() + (page - prefix), count, static_cast<char>(255));
      if (actual == expected) return count;
    }
    throw std::runtime_error(instruction + " unexpected page boundary " +
                             Hex(string_view(actual).substr(page - prefix, 2 * prefix)));
  };
  // A raw STR P may publish any prefix. Independent scalar stores must
  // publish all six writable bytes before the first inaccessible byte.
  string scalar = "mov w27,#255\n";
  for (unsigned i = 0; i <= prefix; ++i) scalar += "strb w27,[x0],#1\n";
  const auto loaded = observe("ldr p0,[x0]\n", 0, 0);
  const auto stored = observe("str p0,[x0]\n", 0, prefix);
  const auto scalar_stored = observe(scalar, prefix, prefix);
  std::cout << (big ? "be" : "le") << " guard-page SIGSEGV; prefix bytes for LDR P, STR P, STRB: ["
            << loaded << ", " << stored << ", " << scalar_stored << "]\n";
}

string CaseId(const Probe& probe) {
  const auto bytes = probe.instruction + "\nret\n" + payload + source;
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned size = 0;
  Require(EVP_Digest(bytes.data(), bytes.size(), digest, &size, EVP_sha256(), nullptr) == 1 && size == 32,
          "SHA-256 failed for " + probe.name);
  return Hex({reinterpret_cast<const char*>(digest), size});
}

void WriteEvidence(const fs::path& directory, const string& order, const string& emulator,
                   const std::vector<Probe>& probes) {
  const auto version = RunChecked({emulator, "--version"});
  Require(!version.empty(), emulator + ": missing version");
  std::vector<string> ids;
  ids.reserve(probes.size());
  for (const auto& probe : probes) ids.push_back(CaseId(probe));
  Json cases = Json::array();
  for (const auto& model : models) {
    const Json runtime{{"environment", "linux-user"}, {"version", version.substr(0, version.find_first_of("\r\n"))},
                       {"cpus", Json::array({model.name})}, {"vector_bits", model.bits}};
    for (std::size_t i = 0; i < probes.size(); ++i) {
      const auto& p = probes[i];
      cases.push_back({{"word", p.word}, {"probe", p.name + ":" + model.name}, {"case_id", ids[i]},
                       {"executions", model.bits.size()}, {"byte_order", order}, {"oracle", "qemu"},
                       {"disabled", "requires_sve"}, {"runtime", runtime}});
    }
  }
  cli_fixture::WriteEvidenceFile(directory / ("sve_predicate_memory." + order + ".json"), cases.dump());
}

struct Suite {
  string engine, compiler, include;
  fs::path evidence;

  void Check(const std::vector<Probe>& probes, bool big) const {
    const string order = big ? "be" : "le";
    const string emulator = big ? "qemu-aarch64_be" : "qemu-aarch64";
    CheckEncoding(probes, big);
    const auto disabled = Export(engine, "memory.o", "off-" + order, 3, false);
    Require(disabled.size() == probes.size(), order + ": disabled count");
    for (std::size_t i = 0; i < probes.size(); ++i) {
      const auto& row = disabled.at(i);
      Require(row.at("symbol") == probes[i].name && row.at("refused") == "requires_sve", row.dump());
    }
    const auto directory = "on-" + order;
    const auto rows = Export(engine, "memory.o", directory, 0, true);
    Require(rows.size() == probes.size(), order + ": enabled count");
    for (std::size_t i = 0; i < probes.size(); ++i) {
      const auto& row = rows.at(i);
      Require(row.at("symbol") == probes[i].name && !row.contains("scalar_projection"), row.dump());
    }
    CheckProofs(engine, big, order);
    CheckAddressRoles(engine, big, order);
    // Keep the single-word evidence inventory separate from functions
    // that also update the input address after the faulting transfer.
    CompileHost(compiler, include, directory, rows, probes);
    CompileGuest(probes, big, "memory.o");
    Compare(probes, emulator, big);
    std::vector<Probe> execution;
    string assembly;
    for (bool store : {false, true}) {
      for (unsigned pt : {0u, 1u, 15u}) {
        const auto found = std::find_if(probes.begin(), probes.end(), [&](const Probe& p) {
          return p.store == store && p.base == 0 && p.predicate == pt && p.immediate == -1;
        });
        Require(found != probes.end(), "missing predicate address probe");
        auto probe = *found;
        probe.name += "_advance";
        probe.advance = 17;
        assembly += Function(probe.name, probe.instruction + "\nadd x0,x0,#17");
        execution.push_back(probe);
      }
    }
    Assemble("advance", assembly, big);
    const auto additional = Export(engine, "advance.o", "advance-" + order, 0, true);
    Require(additional.size() == execution.size(), additional.dump());
    for (std::size_t i = 0; i < additional.size(); ++i) {
      const auto& row = additional[i];
      const auto& signature = row.at("stateful_interface");
      const auto& args = signature.at("inputs");
      Require(row.at("symbol") == execution[i].name && row.at("recovery_level") == "strict" &&
              args.size() == 1 && args[0].at("register") == 0 && args[0].at("bits") == 64 &&
              signature.at("result_bits") == 64 && signature.at("result_register") == 0, row.dump());
    }
    CompileHost(compiler, include, "advance-" + order, additional, execution);
    CompileGuest(execution, big, "advance.o");
    Compare(execution, emulator, big);
    FaultPage(big, emulator);
    if (!evidence.empty()) WriteEvidence(evidence, order, emulator, probes);
    std::cout << order << ' ' << probes.size() << " predicate memory words per CPU/length";
    for (const auto& model : models) std::cout << ' ' << model.name << '=' << Json(model.bits).dump();
    std::cout << '\n';
  }
};
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: native_sve_predicate_memory_test abc_structure host_cxx include_dir");
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           "aarch64-linux-gnu-objcopy", "qemu-aarch64", "qemu-aarch64_be"}) {
    if (!cli_fixture::Available(tool)) {
      std::cout << "missing: " << tool << '\n';
      return 77;
    }
  }
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  const fs::path compiler = argv[2];
  const Suite suite{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(),
                    fs::absolute(argv[3]).string(),
                    evidence ? fs::absolute(*evidence ? evidence : ".") : fs::path{}};
  cli_fixture::Workspace workspace;
  const auto probes = Probes();
  for (bool big : {false, true}) suite.Check(probes, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

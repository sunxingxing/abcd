// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "execution_evidence.h"

#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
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

struct Ordering {
  const char* suffix;
  const char* callback;
};
constexpr Ordering orders[] = {{"", ""}, {"a", "_acquire"}, {"l", "_release"}, {"al", "_acquire_release"}};

struct Probe {
  string instruction, action, order;
};

std::vector<Probe> Probes() {
  constexpr std::pair<const char*, const char*> operations[] = {
      {"swpp", "Exchange"}, {"ldclrp", "Clear"}, {"ldsetp", "Set"}};
  // Reverse order, nonconsecutive registers, and each possible base alias.
  constexpr std::pair<unsigned, unsigned> registers[] = {{1, 0}, {0, 4}, {3, 1}, {0, 3}};
  std::vector<Probe> probes;
  for (const auto& [mnemonic, action] : operations)
    for (const auto& [suffix, order] : orders)
      for (const auto& [first, second] : registers)
        probes.push_back({string(mnemonic) + suffix + " x" + to_string(first) + ",x" +
                              to_string(second) + ",[x3]", action, order});
  return probes;
}

void Write(const string& file, const string& data) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open(file, std::ios::binary);
  out << data;
  out.close();
}

bool Supported() {
  Write("probe.S", R"(
.global _start
_start:
    sub sp,sp,#16
    stp xzr,xzr,[sp]
    swpp x0,x1,[sp]
    mov x8,#93
    svc #0
)");
  if (cli_fixture::Run({"aarch64-linux-gnu-as", "-march=armv9.4-a+lse128", "-o", "probe.o", "probe.S"}).status) {
    std::cout << "assembler lacks LSE128 support\n";
    return false;
  }
  Write("disabled.S", "swpp x0,x1,[sp]\n");
  for (const auto* arch : {"armv8-a", "armv9.4-a+nolse128"})
    RunChecked({"ccache", "aarch64-linux-gnu-gcc", string("-Wa,-march=") + arch,
                "-c", "disabled.S", "-o", "disabled.o"}, 1);
  RunChecked({"aarch64-linux-gnu-ld", "-static", "probe.o", "-o", "probe"});

  // cli_fixture treats every signal as a failure. Only SIGILL on this
  // independent capability probe is a skip, never on the actual guest.
  const auto child = fork();
  Require(child >= 0, "fork QEMU probe");
  if (!child) {
    execlp("qemu-aarch64", "qemu-aarch64", "-cpu", "max", "probe", static_cast<char*>(nullptr));
    _exit(127);
  }
  int status = 0;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) throw std::runtime_error("wait for QEMU probe");
  if (WIFSIGNALED(status) && WTERMSIG(status) == SIGILL) {
    std::cout << "emulator lacks LSE128 support\n";
    return false;
  }
  Require(WIFEXITED(status) && WEXITSTATUS(status) == 0, "QEMU probe failed: " + to_string(status));
  return true;
}

string Function(const string& name, const string& body) {
  return ".text\n.global " + name + "\n.type " + name + ", %function\n" + name + ":\n" +
         body + "\nret\n.size " + name + ", .-" + name + "\n";
}

void Assemble(const string& name, const string& program, bool big) {
  Write(name + ".S", program);
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-Wa,-march=armv9.4-a+lse128", "-c", name + ".S", "-o", name + ".o"});
}

Json Export(const string& engine, const string& object, const string& directory,
            int status, const string& profile = "arm64+lse128") {
  const auto result = Json::parse(RunChecked({engine, "d", "--json", object, "-o", directory,
                                             "--require-complete", "--target-profile", profile}, status));
  auto manifest = Json::parse(Read(fs::path(directory) / "manifest.json"));
  auto& rows = manifest.at("entries");
  Require(rows.is_array() && result.at("written") == std::count_if(rows.begin(), rows.end(),
              [](const Json& row) { return row.contains("source"); }), directory + ": export count");
  return std::move(rows);
}

void CheckAbi(const string& engine, bool big, const string& order) {
  // The second half of the atomic footprint can invalidate a saved register.
  constexpr std::pair<const char*, const char*> probes[] = {
      {"swpp x1,x19,[x3]", "preserved_register_modified"},
      {"ldsetp x18,x1,[x3]", "platform_register_modified"},
      {"ldclrp x0,x30,[x3]", "link_register_modified"},
      {"sub sp,sp,#16\nstr x19,[sp,#8]\nswpp x0,x1,[sp]\nmov x19,x0\nldr x19,[sp,#8]\nadd sp,sp,#16",
       "preserved_register_modified"},
      {"str x19,[sp,#-16]!\nldclrp x1,x19,[x3]\nldr x19,[sp],#16", "preserved_register_modified"},
      {"sub sp,sp,#32\nstr x19,[sp,#16]\nstp x1,x19,[sp]\nldclrp x1,x19,[sp]\n"
       "ldr x19,[sp,#16]\nadd sp,sp,#32", nullptr},
      {"sub sp,sp,#16\nstp x0,x1,[sp]\nldsetpal x1,x0,[sp]\nadd sp,sp,#16", nullptr}};
  string program;
  for (std::size_t i = 0; i < std::size(probes); ++i)
    program += Function("abi" + to_string(i), probes[i].first);
  Assemble("abi", program, big);
  const auto directory = "abi-" + order;
  const auto rows = Export(engine, "abi.o", directory, 3);
  Require(rows.size() == std::size(probes), directory + ": ABI count");
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto& row = rows.at(i);
    const auto [body, reason] = probes[i];
    const bool correct = reason ? row.at("refused") == reason
                                : !row.contains("refused") || row.at("refused").is_null();
    Require(correct && row.contains("source") == !reason, string(body) + ": " + row.dump());
  }
  const auto text = Read(fs::path(directory) / rows.back().at("source").get<string>());
  Require(text.find("atomic_pair_acquire_release_" + order) != string::npos &&
          text.find(", true, false)") != string::npos, text);
}

// Each guest record contains X0, X1, X3, X4 and two words in address order.
constexpr std::size_t record_bytes = 6 * 8;

string Guest(bool big, const string& emulator, std::size_t count) {
  // Keep the original cell address even when a destination overwrites X3.
  string program = ".global _start\n_start:\nldr x19,=cell\nldr x20,=results\n";
  for (std::size_t i = 0; i < count; ++i) {
    program += "ldr x0,=0x01457ef88aaac5fe\nldr x1,=0xf1eb9a8093997609\n"
               "ldr x4,=0xabcdeffedcba0102\nmov x3,x19\nldr x5,=0xdeadbeef11223344\n"
               "ldr x6,=0x76543210fedcba98\nstp x5,x6,[x19]\nbl pair" + to_string(i) +
               "\nldp x5,x6,[x19]\nstp x0,x1,[x20],#16\nstp x3,x4,[x20],#16\nstp x5,x6,[x20],#16\n";
  }
  const auto size = to_string(record_bytes * count);
  program += "mov x0,#1\nldr x1,=results\nmov x2,#" + size +
             "\nmov x8,#64\nsvc #0\nmov x0,#0\nmov x8,#93\nsvc #0\n.data\n.balign 16\n"
             "cell: .skip 16\nresults: .skip " + size + "\n";
  Assemble("start", program, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "start.o", "pairs.o", "-o", "guest"});
  auto bytes = RunChecked({emulator, "-cpu", "max", "guest"});
  Require(bytes.size() == record_bytes * count, emulator + ": unexpected guest output size");
  return bytes;
}

std::uint64_t CellAddress() {
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "--defined-only", "guest"}));
  std::uint64_t base = 0;
  unsigned found = 0;
  for (string line; std::getline(symbols, line);) {
    if (!line.ends_with(" cell")) continue;
    Require(bool(std::istringstream(line) >> std::hex >> base), "invalid cell address");
    ++found;
  }
  Require(found == 1, "expected exactly one cell symbol");
  return base;
}

std::uint64_t Decode(const string& bytes, std::size_t start, unsigned width, bool big) {
  std::uint64_t value = 0;
  for (unsigned i = 0; i < width; ++i)
    value = (value << 8) | static_cast<unsigned char>(bytes.at(start + (big ? i : width - 1 - i)));
  return value;
}

void CheckHost(const string& compiler, const string& order, const std::vector<Probe>& probes,
               const Json& rows, const string& expected) {
  std::ostringstream code;
  code << "constexpr auto BASE = " << CellAddress() << "ull;\n" << R"cpp(
#include <array>
#include <cstdlib>
using u64 = unsigned long long;
enum class AtomicAction { Exchange, Clear, Set };
struct RegisterState {
  u64 x0 = 0x01457ef88aaac5feull, x1 = 0xf1eb9a8093997609ull, x3 = BASE, x4 = 0xabcdeffedcba0102ull;
  std::array<u64, 2> words{0xdeadbeef11223344ull, 0x76543210fedcba98ull};
  bool fault = false;
  unsigned calls = 0;
  auto snapshot() const { return std::array{x0, x1, x3, x4, words[0], words[1]}; }

  template<unsigned bits>
  auto update(u64 address, AtomicAction action, u64 a, u64 b, bool stack, bool tag) {
    static_assert(bits == 64);
    if (address != BASE || stack || !tag || calls != 0) std::abort();
    ++calls;
    if (fault) throw 1;
    const auto old = words;
    auto replace = [action](u64 x, u64 y) {
      return action == AtomicAction::Clear ? x & ~y : action == AtomicAction::Set ? x | y : y;
    };
    words = {replace(old[0], a), replace(old[1], b)};
    return old;
  }
)cpp";
  for (const auto& form : orders)
    code << "  template<unsigned bits, class... Args>\n  auto atomic_pair" << form.callback << "_"
         << order << "(Args... args) { return update<bits>(args...); }\n";
  code << R"cpp(
};
bool check(void (*run)(RegisterState&), std::array<u64, 6> expected) {
  RegisterState state;
  auto failed = state;
  failed.fault = true;
  try {
    run(failed);
    return false;
  } catch (int error) {
    if (error != 1 || failed.calls != 1 || failed.snapshot() != state.snapshot()) return false;
  }
  run(state);
  return state.calls == 1 && state.snapshot() == expected;
}
)cpp";
  std::ostringstream checks;
  for (std::size_t i = 0; i < probes.size(); ++i) {
    const auto& row = rows.at(i);
    const auto text = Read(fs::path("on-" + order) / row.at("source").get<string>());
    const auto callback = "s.atomic_pair" + probes[i].order + "_" + order + "<64>(";
    Require(text.find(callback) != string::npos && text.find(callback) == text.rfind(callback) &&
            text.find("AtomicAction::" + probes[i].action) != string::npos, probes[i].instruction + "\n" + text);
    code << text << '\n';
    checks << "  if (!check(" << row.at("id").get<string>() << ", {";
    for (unsigned offset = 0; offset < record_bytes; offset += 8)
      checks << Decode(expected, i * record_bytes + offset, 8, order == "be") << "ull,";
    checks << "})) return " << i + 1 << ";\n";
  }
  code << "int main() {\n" << checks.str() << "}\n";
  Write("host.cc", code.str());
  RunChecked({"ccache", compiler, "-std=c++20", "-O2", "-c", "host.cc", "-o", "host.o"});
  RunChecked({compiler, "host.o", "-o", "host"});
  RunChecked({"./host"});
}

// Match the coverage oracle using the assembler's symbol table, independently
// of any offsets or instruction words reported by the decompiler.
void WriteEvidence(const fs::path& directory, const string& order, const string& version,
                   const Json& rows, const Json& disabled) {
  const auto object = Read("pairs.o");
  Require(object.at(5) == (order == "be" ? 2 : 1), "unexpected ELF byte order");
  RunChecked({"aarch64-linux-gnu-objcopy", "-O", "binary", "-j", ".text", "pairs.o", "words.bin"});
  const auto text = Read("words.bin");
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", "pairs.o"}));
  std::map<string, std::size_t> offsets;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    std::size_t start, size;
    string kind, name;
    if (!(fields >> std::hex >> start >> size >> kind >> name) || kind != "T") continue;
    Require(size == 8 && start <= text.size() && text.size() - start >= size &&
            offsets.emplace(name, start).second, "invalid pair symbol: " + line);
  }
  const Json runtime{{"environment", "linux-user"}, {"version", version.substr(0, version.find_first_of("\r\n"))},
                     {"cpus", Json::array({"max"})}, {"observed", {"x0", "x1", "x3", "x4", "memory16"}}};
  Json cases = Json::array();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto name = rows.at(i).at("symbol").get<string>();
    const auto& prior = disabled.at(i);
    Require(prior.at("symbol") == name && rows.at(i).contains("source"), "unmatched " + name);
    const auto start = offsets.at(name);
    offsets.erase(name);
    // ARM64 instructions are little endian in both data modes.
    Require(Decode(text, start + 4, 4, false) == 0xd65f03c0u, name + ": missing RET");
    cases.push_back({{"word", Decode(text, start, 4, false)}, {"probe", name}, {"executions", 1},
                     {"byte_order", order}, {"oracle", "qemu"}, {"disabled", prior.at("refused")},
                     {"runtime", runtime}});
  }
  Require(!cases.empty() && offsets.empty(), "incomplete atomic pair evidence");
  cli_fixture::WriteEvidenceFile(directory / ("pairs.o." + order + ".json"), cases.dump());
}

void Compare(const string& engine, const string& compiler, const fs::path& evidence, bool big) {
  const string order = big ? "be" : "le";
  CheckAbi(engine, big, order);
  const auto probes = Probes();
  string program;
  for (std::size_t i = 0; i < probes.size(); ++i)
    program += Function("pair" + to_string(i), probes[i].instruction);
  Assemble("pairs", program, big);
  const auto disabled = Export(engine, "pairs.o", "prior-" + order, 3, "arm64+lse");
  Require(disabled.size() == probes.size(), order + ": disabled probe count");
  for (const auto& row : disabled)
    Require(row.at("refused") == "requires_lse128", row.dump());
  const auto rows = Export(engine, "pairs.o", "on-" + order, 0);
  Require(rows.size() == probes.size(), order + ": enabled probe count");
  for (std::size_t i = 0; i < rows.size(); ++i)
    Require(rows.at(i).at("symbol") == "pair" + to_string(i), rows.at(i).dump());
  const string emulator = big ? "qemu-aarch64_be" : "qemu-aarch64";
  const auto expected = Guest(big, emulator, probes.size());
  CheckHost(compiler, order, probes, rows, expected);
  const auto version = RunChecked({emulator, "--version"});
  Require(!version.empty(), emulator + ": missing version");
  if (!evidence.empty()) WriteEvidence(evidence, order, version, rows, disabled);
  std::cout << "LSE128 " << order << ' ' << rows.size() << " values and injected faults\n";
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_atomic_pair_execution_test abcd host_cxx");
  const auto engine = fs::absolute(argv[1]).string();
  const fs::path compiler_path = argv[2];
  const auto compiler = compiler_path.has_parent_path() ? fs::absolute(compiler_path).string() : compiler_path.string();
  const auto* directory = std::getenv("ABCD_ARM64_EVIDENCE");
  const auto evidence = directory && *directory ? fs::absolute(directory) : fs::path{};
  std::vector<const char*> tools = {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-as",
                                    "aarch64-linux-gnu-ld", "aarch64-linux-gnu-nm",
                                    "qemu-aarch64", "qemu-aarch64_be", compiler.c_str()};
  if (!evidence.empty()) tools.push_back("aarch64-linux-gnu-objcopy");
  for (const auto* tool : tools) {
    if (!cli_fixture::Available(tool)) {
      std::cout << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  if (!Supported()) return 77;
  for (bool big : {false, true}) Compare(engine, compiler, evidence, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

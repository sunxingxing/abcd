// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "contract.h"

#include <bit>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>

#include "cli_fixture.h"

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;
namespace fs = std::filesystem;
using Json = nlohmann::json;
using call_layout::Layout;

void Link(const Layout& layout, bool big) {
  const auto& name = layout.name;
  std::ofstream assembly;
  assembly.exceptions(std::ios::badbit | std::ios::failbit);
  assembly.open(name + ".S");
  assembly << layout.program;
  assembly.close();
  std::vector<string> command{"ccache", "aarch64-linux-gnu-gcc"};
  if (big) command.push_back("-mbig-endian");
  command.insert(command.end(), {"-Wa,-march=armv8-a", "-c", name + ".S", "-o", name + ".o"});
  RunChecked(command);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=0x400000",
              "-o", name, name + ".o"});
}

// Keep programs independent while compiling the runtime only once per byte order.
void Export(const string& engine, const Layout& layout, unsigned i, std::ostream& host) {
  const auto dir = fs::path(layout.name + "-out");
  const auto result = Json::parse(RunChecked({engine, "d", "--json", layout.name, "-o",
                                             dir.string(), "--require-complete"}));
  const auto manifest = Json::parse(Read(dir / "manifest.json"));
  const auto& rows = manifest.at("entries");
  Require(rows.is_array() && rows.size() == layout.order.size() && result.at("written") == rows.size(),
          layout.name + ": incomplete export " + result.dump());
  string outer;
  std::vector<string> sources;
  host << "namespace layout_" << i << " {\n";
  for (const auto& row : rows) {
    const auto& symbol = layout.order[sources.size()];
    Require(row.at("symbol") == symbol, layout.name + ": unexpected symbol " + row.dump());
    if (symbol == "outer") outer = row.at("id").get<string>();
    sources.push_back(Read(dir / row.at("source").get<string>()));
    host << sources.back() << '\n';
  }
  Require(!outer.empty(), layout.name + ": missing outer");
  host << "void Run() { record(" << outer << "); }\n}\n";
  call_layout::CheckSource(i, layout, rows, sources);
}

constexpr char harness[] = R"cpp(
void sub_flags(RegisterState& s, u64 a, u64 b) {
  const u64 value = a-b;
  s.n = value >> 63;
  s.z = value == 0;
  s.c = a >= b;
  s.v = ((a^b) & (a^value)) >> 63;
}
void record(void (*entry)(RegisterState&)) {
  RegisterState s;
  s.x0 = 41;
  s.x1 = 1;
  s.x30 = 0x400004;
  entry(s);
  if (s.sp != 128) std::abort();
  u64 regs[]{s.x0, s.x1, s.x2, s.x19, s.x29, s.x30};
  if (std::fwrite(regs, sizeof(regs), 1, stdout) != 1 ||
      std::fwrite(s.memory.data(), 1, s.memory.size(), stdout) != s.memory.size())
    std::abort();
}
)cpp";

void Verify(const std::vector<Layout>& layouts, bool big, const string& engine,
            const string& compiler, const string& state, const fs::path& evidence) {
  cli_fixture::Workspace workspace;
  std::ofstream host;
  host.exceptions(std::ios::badbit | std::ios::failbit);
  host.open("host.cc");
  host << "#include \"abcd/native/address_array.h\"\n" << state << '\n' << harness;
  std::vector<unsigned> cases;
  string errors;
  for (unsigned i = 0; i < layouts.size(); ++i) {
    if (big && i != 0 && i != 2) continue;
    const auto& layout = layouts[i];
    Link(layout, big);
    try {
      Export(engine, layout, i, host);
    } catch (const std::exception& error) {
      errors += layout.name + ": " + error.what() + "\n";
    }
    cases.push_back(i);
  }
  Require(errors.empty(), errors);
  host << "int main() {\n";
  for (const auto i : cases) host << "layout_" << i << "::Run();\n";
  host << "}\n";
  host.close();
  RunChecked({"ccache", compiler, "-std=c++20", "-O2", "-I", ABCD_RUNTIME_INCLUDE,
              "-c", "host.cc", "-o", "host.o"});
  RunChecked({compiler, "host.o", "-o", "host"});
  const auto output = RunChecked({"./host"});
  constexpr std::size_t record_size = 6 * 8 + 128;
  Require(output.size() == record_size * cases.size(), "incomplete host state");
  std::string_view records(output);
  for (const auto i : cases) {
    const auto& name = layouts[i].name;
    const auto actual = records.substr(0, record_size);
    records.remove_prefix(record_size);
    if (i == 0 || i == 2) {
      call_layout::CheckTrace(i, name, actual, big, evidence);
    } else {
      Require(RunChecked({"qemu-aarch64", name}) == actual, name + ": register or stack mismatch");
      call_layout::CheckResults(i, actual);
    }
  }
  std::cout << (big ? "be " : "le ") << cases.size() << " call layouts matched "
            << record_size << " bytes each" << std::endl;
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: native_call_layout_test abcd host_cxx memory_state.inc");
  if constexpr (std::endian::native != std::endian::little) return 77;
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-nm",
                           "aarch64-linux-gnu-ld", "aarch64-linux-gnu-objcopy", "qemu-aarch64"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto* directory = std::getenv("ABCD_ARM64_EVIDENCE");
  const auto evidence = directory ? fs::absolute(*directory ? directory : ".") : fs::path{};
  const auto layouts = call_layout::Programs();
  Require(layouts.size() == 80, "incomplete call layout catalog");
  const auto engine = fs::absolute(argv[1]).string();
  const fs::path cxx(argv[2]);
  const auto compiler = cxx.has_parent_path() ? fs::absolute(cxx).string() : cxx.string();
  const auto state = Read(argv[3]);
  Verify(layouts, false, engine, compiler, state, evidence);
  if (cli_fixture::Available("qemu-aarch64_be") || directory)
    Verify(layouts, true, engine, compiler, state, evidence);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

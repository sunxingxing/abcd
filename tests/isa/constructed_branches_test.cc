// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/non_executable.h"
#include "cli_fixture.h"
#include "coverage_matrix.h"
#include "isa/evidence_artifact.h"
#include "module_entry_input_abc.h"

#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <zlib.h>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using isa_oracle::Catalog;
using isa_oracle::FileDigest;
using isa_oracle::Json;
using module_entry::Encoder;
using module_entry::Layout;
using module_entry::Module;
using std::string;
using Strings = std::vector<string>;

constexpr auto kDirectory = "tests/fixtures/isa/branches/";
constexpr auto kEvidence = "docs/design/source-recovery/isa-branches-runtime-evidence.md";
constexpr auto kRuntime = "references/openharmony/arkcompiler/ets_runtime/ecmascript/interpreter/interpreter-inl.cpp";
constexpr std::size_t kDefaultBytes = 1024 * 1024;
constexpr std::size_t kMaxBytes = 128 * kDefaultBytes;

string Lower(string name) {
  for (char& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return name;
}

void Write(const fs::path& path, const string& data) {
  std::ofstream out(path, std::ios::binary);
  out << data;
  out.close();
  Require(out.good(), "cannot write " + path.string());
}

std::uint32_t Word(const string& data, std::size_t offset) {
  std::uint32_t value = 0;
  for (unsigned i = 0; i < 4; ++i) {
    value |= std::uint32_t(static_cast<unsigned char>(data.at(offset + i))) << (8 * i);
  }
  return value;
}

struct BuildError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

void CheckLayout(bool condition, const char* reason) {
  if (!condition) throw BuildError(reason);
}

unsigned CheckedInteger(std::int64_t value) {
  CheckLayout(value >= 0 && value <= UINT32_MAX, "invalid uint32");
  return static_cast<unsigned>(value);
}

// Supply signed label fixups to the shared single-record writer. Positions
// are bytecode PCs, and each displacement is relative to its opcode.
struct Program {
  struct Item {
    string bytes;
    std::optional<std::int64_t> label;
    unsigned width;
  };
  std::vector<Item> items;
  Strings pool;
  std::int64_t registers = 1, arguments = 3;
  string name = "isa_branch";
  std::optional<std::array<unsigned, 4>> handler;

  void Label(std::int64_t id) { items.push_back({{}, id, 0}); }
  void Op(const Encoder& encoder, const string& operation, std::initializer_list<unsigned> operands = {}) {
    native_frame::Code code;
    encoder.Add(code, operation, operands);
    items.push_back({code.bytes, {}, 0});
  }
  void Branch(const Json& spec, unsigned target) {
    const auto bits = spec.at("format").back().at("width").get<unsigned>();
    const auto size = spec.at("size").get<unsigned>();
    const auto opcode = spec.at("opcode").get<unsigned>();
    CheckLayout((bits == 8 || bits == 16 || bits == 32) && size > bits / 8 &&
                opcode <= 255 && spec.at("prefix").is_null(), "invalid branch encoding");
    string bytes(size, '\0');
    bytes[0] = static_cast<char>(opcode);
    items.push_back({bytes, target, bits / 8});
  }

  string Build(const Encoder& encoder, std::size_t limit = kDefaultBytes) const {
    // The original builder reserves 256 bytes per layout entry (16 fixed
    // entities), then charges both mutable and returned copies of the file.
    CheckLayout(limit <= kMaxBytes, "builder limit");
    const auto entries = 16 + items.size() + pool.size() + handler.has_value();
    CheckLayout(entries <= limit / 256, "layout storage");
    const auto available = (limit - entries * 256) / 2;
    for (unsigned char c : name) CheckLayout(c && c <= 127, "invalid ASCII record name");
    CheckLayout(name == "isa_branch", "shared layout requires isa_branch");
    Module module(encoder, CheckedInteger(registers));
    module.entry.arguments = CheckedInteger(arguments);
    module.pool = pool;
    std::map<unsigned, std::size_t> labels;
    std::size_t size = 0;
    for (const auto& item : items) {
      if (item.bytes.empty()) {
        CheckLayout(labels.emplace(CheckedInteger(item.label.value()), size).second, "duplicate label");
      } else {
        CheckLayout(item.bytes.size() <= UINT32_MAX - size, "code size");
        size += item.bytes.size();
      }
    }
    auto resolve = [&](unsigned id) {
      const auto found = labels.find(id);
      CheckLayout(found != labels.end(), "undefined label");
      return found->second;
    };
    CheckLayout(size <= available, "code storage");
    // Measure the shared layout without a body before reserving the code.
    // The empty body already contributes one byte for its encoded size.
    auto required = Layout::Build(module).size() + size;
    for (auto length = size; length >= 128; length >>= 7) ++required;
    if (handler) {
      const auto [start, end, first, last] = *handler;
      const auto a = resolve(start), b = resolve(end), c = resolve(first), d = resolve(last);
      CheckLayout(a < b && c < d, "invalid catch range");
      module.entry.caught = native_frame::Handler{a, b, c, d};
      required += 2;  // One handler and its catch-all type.
      for (auto value : {a, b - a, c, d - c}) {
        do { ++required; value >>= 7; } while (value);
      }
    }
    CheckLayout(required <= available, "output storage");
    auto& bytes = module.entry.bytes;
    bytes.reserve(size);
    for (const auto& item : items) {
      if (item.bytes.empty()) continue;
      const auto pc = bytes.size();
      bytes += item.bytes;
      if (!item.label) continue;
      const auto target = resolve(CheckedInteger(*item.label));
      CheckLayout(target < size, "branch to end");
      const auto delta = static_cast<std::int64_t>(target) - static_cast<std::int64_t>(pc);
      const auto bound = std::int64_t{1} << (8 * item.width - 1);
      CheckLayout(delta >= -bound && delta < bound, "branch displacement");
      for (unsigned i = 0; i < item.width; ++i) {
        bytes[bytes.size() - item.width + i] = static_cast<char>(static_cast<std::uint32_t>(delta) >> (8 * i));
      }
    }
    auto result = Layout::Build(module);
    Require(result.size() == required, "inconsistent ABC layout size");
    return result;
  }
};

Program Specimen(const Encoder& encoder, const Json& spec) {
  Program p;
  p.Op(encoder, "LDUNDEFINED");
  p.Branch(spec, 0);
  p.Label(0);
  p.Op(encoder, "RETURNUNDEFINED");
  return p;
}

Program Positive(const Encoder& encoder, const Json& spec) {
  Program p;
  p.pool = {"input", "observed"};
  p.Op(encoder, "TRYLDGLOBALBYNAME_IMM8_ID16", {0, 1});
  p.Op(encoder, "ISTRUE");
  p.Branch(spec, 0);
  p.Op(encoder, "TRYLDGLOBALBYNAME_IMM8_ID16", {0, 2});
  p.Label(0);
  p.Op(encoder, "RETURNUNDEFINED");
  return p;
}

Program CatchAll(const Encoder& encoder) {
  Program p;
  p.Label(0);
  p.Op(encoder, "LDUNDEFINED");
  p.Op(encoder, "THROW_PREF_NONE");
  p.Label(1);
  p.Op(encoder, "RETURNUNDEFINED");
  p.Label(2);
  p.handler = std::array<unsigned, 4>{0, 1, 1, 2};
  return p;
}

void Reject(const Encoder& encoder, const Program& p, std::size_t limit = kDefaultBytes) {
  try {
    p.Build(encoder, limit);
  } catch (const BuildError&) {
    return;
  }
  throw std::runtime_error("accepted invalid branch layout or insufficient storage");
}

void InvalidLayouts(const Encoder& encoder, const Program& caught) {
  for (std::int64_t id : std::array<std::int64_t, 3>{-1, std::int64_t{1} << 32, 0}) {
    Program p;
    p.Label(id);
    if (id == 0) p.Label(id);
    Reject(encoder, p);
  }
  Program branch;
  branch.items.push_back({string("\x4f\0", 2), 0, 1});
  auto end = branch;
  end.Label(0);
  Reject(encoder, end);
  auto missing = branch;
  missing.items.front().label = 5;
  Reject(encoder, missing);
  for (int i = 0; i < 200; ++i) branch.items.push_back({string(1, '\0'), {}, 0});
  branch.Label(0);
  Reject(encoder, branch);
  // Also isolate signed overflow with a valid instruction at the target.
  branch.Op(encoder, "RETURNUNDEFINED");
  Reject(encoder, branch);
  auto bad = caught;
  bad.registers = -1;
  Reject(encoder, bad);
  bad = caught;
  bad.arguments = std::int64_t{1} << 32;
  Reject(encoder, bad);
  bad = caught;
  bad.name = string("bad\0name", 8);
  Reject(encoder, bad);
  Reject(encoder, caught, kMaxBytes + 1);
}

struct Tools {
  fs::path engine, probe, root, node, semantic, disassembler, compiler;
};

Json Probe(const Tools& tools, const fs::path& path, const fs::path& manifest = {}) {
  Strings args{tools.probe.string(), path.string()};
  if (!manifest.empty()) args.push_back(manifest.string());
  std::istringstream stream(RunChecked(args));
  Json rows = Json::array();
  for (string line; std::getline(stream, line);) {
    auto row = Json::parse(line);
    if (row.at("type") == "instruction") rows.push_back(std::move(row));
  }
  return rows;
}

Json Recover(const Tools& tools, const fs::path& abc, const fs::path& out) {
  RunChecked({tools.engine.string(), abc.string(), out.string(), "--value-source", "--language-source",
              "--debug-artifacts"});
  const auto manifest = Json::parse(Read(out / "manifest.json"));
  for (const auto& record : manifest.at("records")) {
    if (record.at("source_status") != 2) return record;
  }
  throw std::runtime_error("no source record: " + abc.string());
}

string Disassemble(const Tools& tools, const fs::path& path) {
  const auto listing = path.stem().string() + ".pa";
  RunChecked({tools.disassembler.string(), fs::relative(path).generic_string(), listing});
  return Read(listing);
}

void CheckBuilder(const Tools& tools, const Catalog& catalog, const Encoder& encoder, bool sdk) {
  const auto caught = CatchAll(encoder);
  const auto path = fs::absolute("catch.abc");
  Write(path, caught.Build(encoder));
  if (sdk) {
    Require(Disassemble(tools, path).find(".catchall") != string::npos, "missing catch-all");
  } else {
    const auto rows = Probe(tools, path);
    Require(rows.at(1).at("lift").at("exception_exit").at("handler_pc") == 3, rows.dump());
    InvalidLayouts(encoder, caught);
  }
  for (unsigned count : {200u, 201u, 400u, 800u}) {
    Program p;
    p.Label(0);
    for (unsigned i = 0; i < count; ++i) p.Op(encoder, "LDUNDEFINED");
    p.Branch(catalog.at(encoder.Opcode("JEQZ_IMM16")), 0);
    p.Op(encoder, "RETURNUNDEFINED");
    const auto expected = p.Build(encoder);
    const auto scale = fs::absolute("scale-" + std::to_string(count) + ".abc");
    Write(scale, expected);
    if (sdk) {
      Disassemble(tools, scale);
      continue;
    }
    std::size_t low = 0, high = kDefaultBytes;
    while (low < high) {
      const auto middle = low + (high - low) / 2;
      try {
        p.Build(encoder, middle);
        high = middle;
      } catch (const BuildError&) {
        low = middle + 1;
      }
    }
    Require(low > 0 && p.Build(encoder, low) == expected, "non-reproducible build");
    Reject(encoder, p, low - 1);
    Require(Word(expected, 16) == expected.size(), "file size mismatch");
    const auto checksum = adler32_z(1, reinterpret_cast<const Bytef*>(expected.data() + 12), expected.size() - 12);
    Require(Word(expected, 8) == checksum, "checksum mismatch");
    const auto rows = Probe(tools, scale);
    Require(rows.size() == count + 2 && rows.at(count).at("branch_target") == 0, scale.string());
  }
}

Strings Variants(const Catalog& catalog) {
  Strings names;
  for (auto code : abcd::analysis::kNonExecutableBranches) {
    names.push_back(catalog.at(static_cast<unsigned>(code)).at("name").get<string>());
  }
  Require(names.size() == 28 && std::set<string>(names.begin(), names.end()).size() == 28,
          "expected 28 distinct non-executable variants");
  return names;
}

void CheckRuntime(const fs::path& path, const Strings& names) {
  const auto runtime = Read(path);
  for (const auto& name : names) {
    const auto tag = "HANDLE_OPCODE(" + name + ")";
    const auto pos = runtime.find(tag);
    Require(pos != string::npos, "missing runtime handler " + name);
    const auto start = runtime.find_first_not_of(" \t\r\n", pos + tag.size());
    Require(start != string::npos && runtime[start] == '{', tag);
    const auto end = runtime.find('}', start);
    Require(end != string::npos, tag);
    const auto body = runtime.substr(start, end - start);
    Require(body.find("LOG_FULL(FATAL) << \"not implement\"") != string::npos &&
            body.find("GET_ACC") == string::npos, "unverified runtime refusal: " + name);
  }
}

void Refusals(const Tools& tools, const Catalog& catalog, const Encoder& encoder,
              const Strings& names, bool sdk) {
  const auto registry = Json::parse(Read(tools.root / "tests/isa/coverage_manifest.json"));
  Json branches = Json::array();
  for (const auto& entry : registry.at("fixtures")) {
    if (entry.at("path").get<string>().starts_with(kDirectory)) branches.push_back(entry);
  }
  Require(branches.size() == names.size(), "branch registry size");
  for (std::size_t i = 0; i < names.size(); ++i) {
    const auto& name = names[i];
    const auto& entry = branches.at(i);
    const auto file = kDirectory + Lower(name) + ".abc";
    const auto abc = tools.root / file;
    const auto opcode = encoder.Opcode(name);
    const auto& spec = catalog.at(opcode);
    Require(entry.at("path") == file && entry.at("classification") == "NonExecutable" &&
            entry.at("opcodes") == Json::array({opcode}) && entry.at("evidence_id") == 0 &&
            entry.at("evidence") == kEvidence && entry.at("refusal_test") == "isa_constructed_branches_test" &&
            entry.at("oracles") == Json::object(), entry.dump());
    const auto bytes = Specimen(encoder, spec).Build(encoder);
    Require(bytes == Read(abc), "constructed bytes differ: " + file);
    isa_oracle::ValidateRegistry(entry, FileDigest(abc), {opcode});
    if (sdk) {
      const auto local = fs::absolute(abc.filename());
      Write(local, bytes);
      const auto mnemonic = Lower(name.substr(0, name.find('_')));
      Require(Disassemble(tools, local).find(mnemonic + " ") != string::npos, "missing " + mnemonic);
      continue;
    }
    const auto out = fs::absolute(name);
    const auto record = Recover(tools, abc, out);
    const auto rows = Probe(tools, abc, out / "manifest.json");
    const auto& row = rows.at(1);
    isa_oracle::ValidateEncoding(row, spec);
    Require(row.at("pc") == 1 && row.at("encoding").at("opcode") == opcode &&
            isa_oracle::ValidateNonExecutable(entry, row, tools.root), name + ": " + row.dump());
    const Json evidence{{"opcode", opcode}, {"evidence", 0}};
    const auto& failure = record.at("source_failure");
    const auto& causes = failure.at("causes");
    Require(record.at("source_complete") == false && failure.at("non_executable") == evidence &&
            !causes.empty() && causes.back() == Json{{"domain", "abcd::analysis::SemanticError"}, {"value", 7}},
            name + ": " + record.dump());
    // Resolve the entry method from the constructed region's method index.
    const auto region = Word(bytes, 56);
    const auto method = Word(bytes, Word(bytes, region + 20));
    Require(row.at("method") == method, "method identity mismatch: " + name);
    const auto described = Json::parse(RunChecked({tools.semantic.string(), abc.string(),
        std::to_string(method), "--record-source"}, EXIT_FAILURE));
    Require(described.at("source_failure").at("non_executable") == evidence, described.dump());
  }
}

string PositiveSource(const string& name) {
  return name == "JEQZ_IMM8" ? "if (input) { observed; }\n" : "if (!input) { observed; }\n";
}

void Controls(const Tools& tools, const Catalog& catalog, const Encoder& encoder) {
  const auto fixtures = tools.root / kDirectory;
  const Strings values{"false", "true", "0", "-0", "NaN", "1", "null", "undefined", "''", "'x'",
                       "0n", "1n", "{valueOf(){throw new Error('ToBoolean must not call valueOf')}}"};
  Strings labels;
  string program = "import vm from 'node:vm';import fs from 'node:fs';"
                   "const source='\"use strict\";\\n'+fs.readFileSync(process.argv[2],'utf8'),rows=[];\n";
  for (const auto& value : values) {
    for (const string failure : {"none", "input", "observed"}) {
      labels.push_back(value + "/" + failure);
      program += "{const log=[],context=vm.createContext({}),value=" + value + ";";
      for (const string key : {"input", "observed"}) {
        program += "Object.defineProperty(context,'" + key + "',{get(){log.push('" + key + "');";
        program += failure == key ? "throw new TypeError('" + key + "');" : "return value;";
        program += "}});";
      }
      program += "try{vm.runInContext(source,context);log.push('done')}"
                 "catch(e){log.push(e.constructor.name)}rows.push(log);}\n";
    }
  }
  Write("controls.mjs", program + "console.log(JSON.stringify(rows));\n");
  auto observe = [&](const fs::path& path) {
    const auto rows = Json::parse(RunChecked({tools.node.string(), "controls.mjs", path.string()}));
    Require(rows.is_array() && rows.size() == labels.size(), "incomplete observations: " + path.string());
    return rows;
  };
  for (const string name : {"JEQZ_IMM8", "JNEZ_IMM8"}) {
    const auto stem = Lower(name);
    const auto original = fixtures / (stem + ".js");
    auto source = Read(original);
    if (source.ends_with("\r\n")) source.erase(source.size() - 2, 1);
    Require(source == PositiveSource(name), original.string());
    const auto expected = observe(original);
    for (const string suffix : {"", "-es2abc", "-es2abc-o1"}) {
      const auto abc = fixtures / (stem + suffix + ".abc");
      if (suffix.empty()) {
        Require(Read(abc) == Positive(encoder, catalog.at(encoder.Opcode(name))).Build(encoder), abc.string());
      }
      const auto out = fs::absolute(stem + suffix);
      const auto record = Recover(tools, abc, out);
      Require(record.at("source_complete") == true, record.dump());
      const auto actual = observe(out / record.at("source").get<string>());
      for (std::size_t i = 0; i < labels.size(); ++i) {
        Require(actual[i] == expected[i], abc.string() + " " + labels[i] + ": expected " +
                expected[i].dump() + " observed " + actual[i].dump());
      }
    }
  }
}

// Export to a new tree, including a registry copy that preserves other
// families and producers. No checked-in inputs are rewritten.
void Generate(const Tools& tools, const Catalog& catalog, const Encoder& encoder,
              const Strings& names, const fs::path& output) {
  Require(fs::create_directories(output), "expected a new output directory");
  const auto directory = output / kDirectory;
  fs::create_directories(directory);
  fs::create_directories(output / "tests/isa");
  const auto document = fs::path("tests/isa/coverage_manifest.json");
  auto registry = Json::parse(Read(tools.root / document));
  Json entries = Json::array();
  const auto digest = FileDigest(tools.root / kEvidence);
  for (const auto& name : names) {
    const auto opcode = encoder.Opcode(name);
    const auto file = kDirectory + Lower(name) + ".abc";
    Write(output / file, Specimen(encoder, catalog.at(opcode)).Build(encoder));
    entries.push_back({{"path", file}, {"sha256", FileDigest(output / file)}, {"profile", 4},
                       {"opcodes", Json::array({opcode})}, {"classification", "NonExecutable"},
                       {"evidence_id", 0}, {"evidence", kEvidence}, {"evidence_sha256", digest},
                       {"refusal_test", "isa_constructed_branches_test"}, {"oracles", Json::object()}});
  }
  for (const string name : {"JEQZ_IMM8", "JNEZ_IMM8"}) {
    const auto stem = Lower(name);
    Write(directory / (stem + ".abc"), Positive(encoder, catalog.at(encoder.Opcode(name))).Build(encoder));
    const auto source = directory / (stem + ".js");
    Write(source, PositiveSource(name));
    const auto input = fs::path(kDirectory) / source.filename();
    fs::create_directories(input.parent_path());
    fs::copy_file(source, input);
    for (const string level : {"0", "1"}) {
      const auto abc = directory / (stem + (level == "0" ? "-es2abc.abc" : "-es2abc-o1.abc"));
      RunChecked({tools.compiler.string(), "--module", "--merge-abc", "--opt-level=" + level,
                  "--output=" + abc.filename().generic_string(), input.generic_string()});
      fs::copy_file(abc.filename(), abc);
    }
  }
  for (const auto& entry : registry.at("fixtures")) {
    if (!entry.at("path").get<string>().starts_with(kDirectory)) entries.push_back(entry);
  }
  registry["fixtures"] = std::move(entries);
  Write(output / document, registry.dump(2) + "\n");
}

fs::path ToolPath(const char* variable) {
  if (const auto* path = std::getenv(variable); path && *path) return fs::absolute(path);
  return {};
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc >= 7, "usage: constructed_branches_test engine probe source_root node generated_isa.h "
                     "abc_semantic [--runtime interpreter-inl.cpp] [--sdk-only | --generate new_directory]");
  const auto root = fs::canonical(argv[3]);
  const Tools tools{fs::canonical(argv[1]), fs::canonical(argv[2]), root, fs::absolute(argv[4]),
                    fs::canonical(argv[6]), ToolPath("ABCD_SDK_DISASM"), ToolPath("ABCD_ES2ABC")};
  const auto header = fs::canonical(argv[5]);
  auto runtime = root / kRuntime;
  bool sdk_only = false;
  fs::path generate;
  for (int i = 7; i < argc; ++i) {
    const string option = argv[i];
    if (option == "--runtime" && i + 1 < argc) runtime = fs::absolute(argv[++i]);
    else if (option == "--sdk-only") sdk_only = true;
    else if (option == "--generate" && i + 1 < argc) generate = fs::absolute(argv[++i]);
    else throw std::invalid_argument("invalid argument: " + option);
  }
  Require(!sdk_only || generate.empty(), "generation and SDK checks are separate modes");
  if ((sdk_only && !fs::is_regular_file(tools.disassembler)) ||
      (!generate.empty() && !fs::is_regular_file(tools.compiler))) {
    std::cerr << "Missing SDK tool: " << (sdk_only ? tools.disassembler : tools.compiler) << '\n';
    return 77;
  }
  cli_fixture::Workspace workspace;
  const auto catalog = isa_oracle::ReadCatalog(tools.probe.string(), header);
  const Encoder encoder(catalog);
  const auto names = Variants(catalog);
  if (!generate.empty()) {
    Generate(tools, catalog, encoder, names, generate);
    return 0;
  }
  if (!sdk_only) CheckRuntime(runtime, names);
  CheckBuilder(tools, catalog, encoder, sdk_only);
  Refusals(tools, catalog, encoder, names, sdk_only);
  if (!sdk_only) Controls(tools, catalog, encoder);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

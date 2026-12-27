// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "bulk_guest.h"

#include <cstdlib>

namespace {
using namespace bulk_guest;

constexpr const char* actions[]{"copy_forward", "move_bytes", "fill_bytes", "fill_tagged"};
constexpr const char* stages[]{"prologue", "main", "epilogue"};

Cases Forms() {
  constexpr const char* prefixes[]{"cpyf", "cpy", "set", "setg"};
  constexpr const char* unprivileged[]{"", "wt", "rt", "t"};
  constexpr const char* temporal[]{"", "wn", "rn", "n"};
  constexpr const char* fill[]{"", "t", "n", "tn"};
  constexpr std::uint32_t bases[]{0x19020420, 0x1d020420, 0x19c20420, 0x1dc20420};
  Cases cases;
  for (unsigned kind = 0; kind < 4; ++kind) {
    const bool copy = kind < 2;
    for (unsigned options = 0; options < (copy ? 16u : 4u); ++options) {
      const string suffix = copy ? string(unprivileged[options & 3]) + temporal[options >> 2] : fill[options];
      const string operands = copy ? " [x0]!,[x2]!,x1!" : " [x0]!,x1!,x2";
      for (unsigned step = 0; step < 3; ++step) {
        const auto word = bases[kind] | (step << (copy ? 22 : 14)) | (options << 12);
        cases.push_back({word, string(prefixes[kind]) + "pme"[step] + suffix + operands, kind, step, options});
      }
    }
  }
  Require(cases.size() == 120, "MOPS inventory");
  return cases;
}

Trials Samples(const Cases& cases) {
  Trials trials;
  for (std::size_t i = 0; i < cases.size(); i += 3) {
    for (unsigned count : {0u, 16u, 32u})
      trials.push_back({i, 64, count, cases[i].Copy() ? 0u : 0x1a5u});
    if (cases[i].kind == 1) trials.push_back({i, 16, 32, 0});
  }
  Require(trials.size() == 136, "MOPS small blocks");
  return trials;
}

void CheckAssembler(const Cases& cases) {
  const string assembler = "aarch64-linux-gnu-as", arch = "-march=armv8.8-a+mops+memtag";
  Write("empty.s", ".text\n");
  const auto support = cli_fixture::RunCombined({assembler, arch, "empty.s", "-o", "empty.o"});
  if (support.status) {
    std::cout << arch << " assembler cross-check unavailable: " << support.output << '\n';
    return;
  }
  string program = ".text\n";
  for (const auto& form : cases) program += form.assembly + "\n";
  Write("cross.s", program);
  RunChecked({assembler, arch, "cross.s", "-o", "cross.o"});
  const auto text = Text("cross.o");
  Require(text.size() == 4 * cases.size(), "MOPS assembly length");
  for (std::size_t i = 0; i < cases.size(); ++i)
    Require(Word(text, 4 * i) == cases[i].word, cases[i].assembly + " encoding mismatch");
}

void CheckProgress(const Tools& tools) {
  string program;
  std::vector<std::pair<string, string>> probes;
  auto add = [&](const string& body, const string& reason) {
    program += Function("progress" + to_string(probes.size()), body + "ret");
    probes.emplace_back(body, reason);
  };
  constexpr unsigned bases[]{0x19000000, 0x1d000000, 0x19c00000, 0x1dc00000};
  for (unsigned kind = 0; kind < 4; ++kind) {
    const auto stage = [&](unsigned d, unsigned n, unsigned s) {
      return Instruction(bases[kind] | 0x400u | d | (n << 5) | (s << 16));
    };
    add(stage(18, 1, 2), "platform_register_modified");
    add(stage(0, 18, 2), "platform_register_modified");
    add(stage(0, 1, 18), kind >= 2 ? "" : "platform_register_modified");
    // Only the read-only fill value retains a constant stack-index proof.
    for (unsigned reg = 0; reg < 3; ++reg) {
      const auto name = "x" + to_string(reg);
      add("sub sp,sp,#16\nmov " + name + ",#8\n" + stage(0, 1, 2) +
          "ldr x4,[sp," + name + "]\nadd sp,sp,#16\n", kind >= 2 && reg == 2 ? "" : "unproven_stack_index");
    }
    if (kind >= 2) add(stage(0, 1, 31), "");
    add(stage(0, 19, 2), "preserved_register_modified");
  }
  Assemble("progress", program);
  const auto rows = Export(tools, "progress.o", "progress-out", 3, "arm64+mops+mte");
  Require(probes.size() == 30 && rows.size() == probes.size(), "MOPS progress inventory");
  for (std::size_t i = 0; i < probes.size(); ++i) {
    const auto& [body, reason] = probes[i];
    const auto& row = rows.at(i);
    Require(row.at("symbol") == "progress" + to_string(i) &&
            (reason.empty() ? row.value("refused", Json(nullptr)).is_null() && row.contains("source")
                            : row.at("refused") == reason), body + row.dump());
  }
}

constexpr char state[] = R"cpp(
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
using u64 = unsigned long long;
struct RegisterState {
    unsigned char bytes[24576];
    bool pages = false;
    u64 x0, x1, x2, nzcv = 0x60000000;
    int stage = 0;
    int fault = -1;
    void apply(int kind, int step, unsigned options, u64& d, u64& n, u64& s) {
        if (fault >= 0) {
            if (fault != (kind*3+step)*16+int(options)) std::abort();
            d += 16; n -= 16;
            if (kind < 2) s += 16;
            throw 1;
        }
        if (stage++ != step) std::abort();
        if (pages) {
            const u64 chunk = step == 2 ? 16 : 4096;
            if (!step) {
                nzcv = 0;
                d += n;
                if (kind < 2) s += n;
                n = -n;
            }
            if (kind < 2) std::memcpy(bytes+(d+n),bytes+(s+n),chunk);
            else std::memset(bytes+(d+n),int(s & 255),chunk);
            n += chunk;
            return;
        }
        if (step) return;
        nzcv = 0;
        if (kind < 2) {
            const bool backward = kind == 1 && d > s && d-s < n;
            std::memmove(bytes+d, bytes+s, n);
            if (!backward) { d += n; s += n; }
        } else {
            std::memset(bytes+d, int(s & 255), n);
            d += n;
        }
        n = 0;
    }
)cpp";

string Host(const Tools& tools, const Cases& cases, const Trials& trials, const Json& rows, const string& folder) {
  std::ostringstream code;
  code << state;
  for (unsigned kind = 0; kind < 4; ++kind) {
    const auto args = kind < 2 ? "u64& s, bool rt, bool rn, bool wt, bool wn" : "u64 s, bool wt, bool wn";
    const auto options = kind < 2 ? "wt+2*rt+4*wn+8*rn" : "wt+2*wn";
    for (unsigned step = 0; step < 3; ++step)
      code << "void " << actions[kind] << '_' << stages[step] << "(u64& d,u64& n," << args
           << "){apply(" << kind << ',' << step << ',' << options << ",d,n,s);}\n";
  }
  code << "};\n";
  for (const auto& row : rows) code << Source(folder, row) << '\n';
  code << R"cpp(
void snapshot(const RegisterState& s) {
    for(auto v:{s.x0,s.x1,s.x2,s.nzcv})
        for(int j=0;j<8;++j) std::putchar(int(v>>(8*j))&255);
}
int main() {
    using Run = void(*)(RegisterState&);
    Run runs[] = {
)cpp";
  for (const auto& row : rows) code << row.at("id").get<string>() << ",\n";
  code << "};\n";
  // Fault each stage in isolation. The callback changes progress registers before throwing.
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& form = cases[i];
    const auto fault = (form.kind * 3 + form.step) * 16 + form.options;
    code << "{RegisterState s{}; s.x1=32; s.x2=48; s.fault=" << fault << ";try{runs[" << i
         << "](s);std::abort();}catch(int){} if(s.x0!=16 || s.x1!=16 || s.x2!="
         << (form.Copy() ? 64 : 48) << ")std::abort();}\n";
  }
  code << "struct Trial {unsigned i,d,n,s;};\nTrial trials[]={\n";
  for (const auto& t : trials)
    code << '{' << t.index << ',' << t.destination << ',' << t.count << ',' << t.source << "},\n";
  code << R"cpp(};
    for(auto t:trials) {
        RegisterState s{};
        for(int i=0;i<96;++i) s.bytes[i]=i+1;
        s.x0=t.d; s.x1=t.n; s.x2=t.s;
        for(unsigned step=0;step<3;++step) runs[t.i+step](s);
        if(s.stage!=3) std::abort();
        std::fwrite(s.bytes,1,96,stdout);
        snapshot(s);
    }
    const unsigned sources[] = {
)cpp";
  for (std::size_t i = 0; i < cases.size(); i += 3) code << (cases[i].Copy() ? "0," : "421,");
  code << R"cpp(};
    for(unsigned i=0;i<sizeof(runs)/sizeof(runs[0]);i+=3) {
        RegisterState s{};
        s.pages=true; s.x0=12288; s.x1=8208;
        s.x2=sources[i/3];
        for(int k=0;k<12288;++k) s.bytes[k]=k&255;
        for(unsigned step=0;step<3;++step) {
            runs[i+step](s);
            snapshot(s);
        }
        if(s.stage!=3) std::abort();
        std::fwrite(s.bytes,1,sizeof s.bytes,stdout);
    }
}
)cpp";
  Write("bulk.cc", code.str());
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-c", "bulk.cc", "-o", "bulk_host.o"});
  RunChecked({tools.compiler, "bulk_host.o", "-o", "bulk_host"});
  return Capture({"./bulk_host"}, trials.size() * 128 + (cases.size() / 3) * page_record);
}

string Name(std::size_t i) { return "bulk" + to_string(i); }

struct Records {
  Json callbacks, traces;
  bool executed;
};
using Matrix = std::array<Records, 2>;

Records Collect(const Cases& cases, const Json& rows, const Json& off, const Json& untagged, bool big, bool executed) {
  Require(Read("bulk.o").at(5) == (big ? 2 : 1), "bulk byte order");
  const auto text = Text("bulk.o");
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", "bulk.o"}));
  std::map<string, std::size_t> offsets;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    string type, name;
    std::size_t start, size;
    if (!(fields >> std::hex >> start >> size >> type >> name) || type != "T") continue;
    Require(size == 8 && start <= text.size() && size <= text.size() - start &&
            offsets.emplace(name, start).second, "invalid bulk text symbol " + line);
  }
  const auto runtime = Runtime(Version(big), {"x0","x1","x2","nzcv","sequence_memory"});
  const string order = big ? "be" : "le";
  Records records{Json::array(), Json::array(), executed};
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto name = rows.at(i).at("symbol").get<string>();
    const auto start = offsets.at(name);
    offsets.erase(name);
    const auto word = Word(text, start);
    Require(off.at(i).at("symbol").get<string>() == name && rows.at(i).contains("source") && word == cases[i].word &&
            Word(text, start + 4) == 0xd65f03c0u, "unmatched " + name);
    records.callbacks.push_back({{"word", word}, {"probe", name}, {"executions", 1}, {"byte_order", order},
                                 {"oracle", "callback"}, {"disabled", off.at(i).at("refused")}});
    // On SIGILL these are contract inputs only. Publication requires executed snapshots for both orders.
    const auto step = cases[i].step;
    records.traces.push_back({{"word", word}, {"probe", Label(i - step) + "+" + to_string(4 * step)},
                              {"executions", 1}, {"byte_order", order}, {"oracle", "qemu"}, {"disabled", nullptr},
                              {"runtime", runtime}, {"mte_disabled", untagged.at(i).value("refused", Json(nullptr))}});
  }
  Require(offsets.empty(), "unexpected bulk text symbols");
  return records;
}

// Scope and producer are added by the coverage reader, never written into the raw files.
string Validate(const Cases& cases, const Matrix& matrix) {
  const auto fields = Json::array({"x0", "x1", "x2", "nzcv", "sequence_memory"});
  const auto cpus = Json::array({"max"});
  std::set<std::uint32_t> words;
  unsigned tagged = 0;
  for (const auto& batch : matrix)
    if (batch.callbacks.size() != cases.size() || batch.traces.size() != cases.size()) return "missing bulk stage";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto word = matrix[0].callbacks.at(i).at("word").get<std::uint32_t>();
    if (!words.insert(word).second) return "duplicate bulk stage";
    const auto shift = ((word >> 22) & 3) == 3 ? 14 : 22;
    const auto stage = (word >> shift) & 3;
    if (word != cases[i].word || stage >= 3 || stage != i % 3) return "bulk stage encoding";
    const bool needs_mte = cases[i].kind == 3;
    tagged += needs_mte;
    const auto site = Label(i - stage) + "+" + to_string(4 * stage);
    for (bool big : {false, true}) {
      const auto& callback = matrix[big].callbacks.at(i);
      const auto& trace = matrix[big].traces.at(i);
      for (const auto* p : {&callback, &trace}) {
        if (p->at("test") != "native_bulk_execution_test" || p->at("byte_order") != (big ? "be" : "le") ||
            p->at("executions") != 1 || p->at("word") != word) return "bulk probe identity";
      }
      if (callback.at("oracle") != "callback" || callback.at("probe") != Name(i) ||
          callback.at("disabled") != "requires_mops" || callback.at("scope") != "host_callback")
        return "bulk callback";
      if (trace.at("oracle") != "qemu" || trace.at("probe") != site || !trace.at("disabled").is_null() ||
          trace.at("scope") != "stage_registers_sequence_memory" || !trace.contains("mte_disabled") ||
          trace.at("mte_disabled") != (needs_mte ? Json("requires_mte") : Json(nullptr))) return "bulk trace";
      const auto& runtime = trace.at("runtime");
      const string prefix = big ? "qemu-aarch64_be version " : "qemu-aarch64 version ";
      if (runtime.value("environment", "") != "linux-user" || !runtime.value("version", string{}).starts_with(prefix) ||
          runtime.value("cpus", Json(nullptr)) != cpus || runtime.value("observed", Json(nullptr)) != fields)
        return "bulk guest profile";
    }
  }
  if (tagged != 12 || words.size() - tagged != 108) return "bulk inventory";
  return {};
}

void CheckEvidence(const Cases& cases, Matrix matrix) {
  for (auto& batch : matrix) {
    for (auto& callback : batch.callbacks) {
      callback["test"] = "native_bulk_execution_test";
      callback["scope"] = "host_callback";
    }
    for (auto& trace : batch.traces) {
      trace["test"] = "native_bulk_execution_test";
      trace["scope"] = "stage_registers_sequence_memory";
    }
  }
  const auto error = Validate(cases, matrix);
  Require(error.empty(), "invalid MOPS evidence: " + error);
  auto& callback = matrix[0].callbacks.back();
  auto& little = matrix[0].traces.back();
  auto& big = matrix[1].traces.back();
  auto reject = [&](Json& field, Json replacement, const string& label) {
    field.swap(replacement);
    const auto failure = Validate(cases, matrix);
    field.swap(replacement);
    Require(!failure.empty(), "accepted corrupt MOPS " + label);
  };
  reject(big.at("byte_order"), "le", "byte order");
  reject(big.at("mte_disabled"), nullptr, "MTE gate");
  reject(big.at("runtime"), Json::object(), "runtime");
  reject(callback.at("disabled"), nullptr, "MOPS gate");
  reject(callback.at("word"), 0, "callback word");
  reject(callback.at("oracle"), "qemu", "callback oracle");
  reject(little.at("probe"), "trial117+4", "trace site");
  reject(little.at("scope"), "host_callback", "trace scope");
  reject(little.at("executions"), 0, "trace count");
  reject(little.at("word"), 0, "trace word");
  reject(little.at("oracle"), "callback", "trace oracle");
  // Keep only the little-endian callback for the final form.
  matrix[0].traces.erase(matrix[0].traces.end() - 1);
  matrix[1].callbacks.erase(matrix[1].callbacks.end() - 1);
  matrix[1].traces.erase(matrix[1].traces.end() - 1);
  Require(Validate(cases, matrix) == "missing bulk stage", "accepted incomplete MOPS evidence");
}

void Publish(const Tools& tools, const Matrix& matrix) {
  if (tools.evidence.empty()) return;
  Require(matrix[0].executed && matrix[1].executed, "MOPS stage evidence requires QEMU with FEAT_MOPS");
  for (bool big : {false, true}) {
    const string order = big ? "be" : "le";
    cli_fixture::WriteEvidenceFile(tools.evidence / ("bulk.o." + order + ".json"), matrix[big].callbacks.dump());
    cli_fixture::WriteEvidenceFile(tools.evidence / ("stages." + order + ".json"), matrix[big].traces.dump());
  }
}

Records Verify(const Tools& tools, const Cases& cases, const Trials& trials, bool big) {
  cli_fixture::Workspace workspace;
  if (!big) {
    CheckProgress(tools);
    CheckAssembler(cases);
  }
  const string folder = big ? "bulk-be" : "bulk-le";
  string program;
  for (std::size_t i = 0; i < cases.size(); ++i)
    program += Function(Name(i), Instruction(cases[i].word) + "ret");
  Assemble("bulk", program, big);
  const auto off = Export(tools, "bulk.o", folder + "-off", 3, "arm64+mte");
  Require(off.size() == cases.size(), "MOPS disabled count");
  for (const auto& row : off) Require(row.at("refused") == "requires_mops", row.dump());
  const auto rows = Export(tools, "bulk.o", folder, 0, "arm64+mops+mte");
  const auto untagged = Export(tools, "bulk.o", folder + "-no-mte", 3, "arm64+mops");
  Require(rows.size() == cases.size() && untagged.size() == rows.size(), "MOPS enabled count");
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& base = untagged.at(i);
    Require(rows.at(i).at("symbol") == Name(i) && base.at("symbol") == Name(i), "expected " + Name(i));
    if (cases[i].kind == 3)
      Require(base.at("refused") == "requires_mte" && !base.contains("source"), base.dump());
    else
      Require(base.contains("source") && !base.contains("refused"), base.dump());
  }
  const auto host = Host(tools, cases, trials, rows, folder);
  const bool executed = CompareSmall(cases, trials, big, host);
  if (executed) {
    CompareStages(cases, big, string_view(host).substr(trials.size() * 128));
  } else {
    Require(tools.evidence.empty(), "MOPS stage evidence requires QEMU with FEAT_MOPS: " + Emulator(big));
    std::cout << Emulator(big) << " MOPS guest unavailable: callback and contract checks only\n";
  }
  return Collect(cases, rows, off, untagged, big, executed);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_bulk_execution_test abcd host_cxx");
  const fs::path compiler = argv[2];
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(), {},
                    evidence && *evidence ? fs::absolute(evidence) : fs::path{}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-as", "aarch64-linux-gnu-ld",
                           "aarch64-linux-gnu-nm", "aarch64-linux-gnu-objcopy", "qemu-aarch64",
                           tools.engine.c_str(), tools.compiler.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto cases = Forms();
  const auto trials = Samples(cases);
  auto little = Verify(tools, cases, trials, false);
  if (!cli_fixture::Available("qemu-aarch64_be")) {
    Require(tools.evidence.empty(), "MOPS evidence requires qemu-aarch64_be");
    std::cerr << "missing qemu-aarch64_be after little-endian checks\n";
    return 77;
  }
  const Matrix matrix{std::move(little), Verify(tools, cases, trials, true)};
  CheckEvidence(cases, matrix);
  // A validated callback contract alone does not establish guest execution.
  if (!matrix[0].executed || !matrix[1].executed) return 77;
  Publish(tools, matrix);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

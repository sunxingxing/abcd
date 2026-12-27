// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "floating_guest.h"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <regex>
#include <set>

namespace {
using namespace floating_guest;

constexpr unsigned states = 1u << 13;
struct Form {
  std::uint32_t word;
  string assembly;
};
using Cases = std::vector<Form>;

Cases Forms() {
  Cases cases;
  constexpr std::pair<unsigned, const char*> fields[]{{0x20, "x0,[x1]"}, {0x21, "x1,[x1]"}, {0x3ff, "xzr,[sp]"}};
  for (unsigned mode : {0u, 1u}) {
    const string mnemonic = mode ? "gcssttr " : "gcsstr ";
    for (const auto& [bits, operands] : fields)
      cases.push_back({0xd91f0c00u | (mode << 12) | bits, mnemonic + operands});
  }
  return cases;
}

string Name(std::size_t i) { return "guarded" + to_string(i); }

string Instruction(std::uint32_t word) {
  std::ostringstream out;
  out << ".inst 0x" << std::hex << word << '\n';
  return out.str();
}

void CheckAssembler(const Cases& cases) {
  const string assembler = "aarch64-linux-gnu-as", arch = "-march=armv9.4-a+gcs";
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
  Require(text.size() == cases.size() * 4, "GCS mnemonic count");
  for (std::size_t i = 0; i < cases.size(); ++i)
    Require(Word(text, 4 * i) == cases[i].word, cases[i].assembly + " encoding mismatch");
}

// A guarded transaction cannot certify an ordinary save of a callee-saved register.
void CheckSaves(const Tools& tools) {
  string program;
  for (unsigned mode : {0u, 1u})
    program += Function("guard" + to_string(mode), "sub sp,sp,#16\n" + Instruction(0xd91f0ff3u | (mode << 12)) +
                        "mov x19,x0\nldr x19,[sp]\nadd sp,sp,#16\nret");
  Assemble("guarded_save", program);
  const auto rows = Export(tools, "guarded_save.o", "guarded-save", 3, "arm64+gcs");
  Require(rows.size() == 2, "guarded save count");
  for (const auto& row : rows) Require(row.at("refused") == "preserved_register_modified", row.dump());
}

// Independent truth table for the four exception levels and eleven binary controls.
// The high nibble is the effective level and the low nibble the trap destination.
unsigned Route(unsigned index, bool request) {
  const auto bit = [index](unsigned n) { return (index & (1u << n)) != 0; };
  const unsigned level = index & 3;
  const bool el2 = bit(2), route = bit(3), el3 = bit(4), host = bit(5);
  const bool nested = bit(6) && bit(7), override_access = bit(8) && bit(9);
  const bool enabled = bit(10), fine = bit(11), trap = bit(12);
  const bool privileged[]{false, nested, !host, true};
  const unsigned effective = !request || privileged[level] || override_access ? level : 0;
  unsigned destination = 0;
  if (effective == level) {
    if (!enabled) destination = level ? level : (el2 && route ? 2 : 1);
    else if (level == 1 && el2 && trap && (fine || !el3)) destination = 2;
  }
  return destination | (effective << 4);
}

void CheckHost(const Tools& tools, const Cases& cases, const Json& rows, const string& folder, bool big) {
  string table;
  for (bool request : {false, true})
    for (unsigned i = 0; i < states; ++i) table += static_cast<char>(Route(i, request));
  Write("routes.bin", table);
  const string order = big ? "be" : "le";
  string code = "constexpr bool big=" + to_string(big) + ";\n";
  code += R"cpp(
#include <cstdlib>
#include <array>
#include <cstdio>
#include "abcd/arm64/memory_controls.h"
using namespace abcd::arm64;
constexpr unsigned states = 8192;
unsigned char routes[2][states];
void read_routes() {
    if(std::fread(routes,1,sizeof(routes),stdin)!=sizeof(routes)) std::abort();
}
struct Mode {
    unsigned index;
    bool bit(unsigned n) const { return (index & (1u << n)) != 0; }
    AccessContext access() const {
        return {ExceptionLevel(index & 3),std::uint8_t((index>>6)&3),bit(5),bit(8),bit(9)};
    }
    MemoryTrapControls traps() const { return {bit(2),bit(3),bit(4)}; }
};

using u64 = unsigned long long;
struct RegisterState {
    u64 x0=0x123456789ULL,x1=80,sp=64,source=0;
    int calls=0;
    bool fail=false,stack=false,request=false;
    unsigned word=0;
    Mode mode{};
    std::array<unsigned char,8> data{};
    void store_guarded_)cpp" + order + R"cpp((u64 base,u64 value,GuardedStoreAccess op){
        if (++calls!=1 || base!=(stack?sp:x1) || source!=value ||
            (op.base==31)!=stack || request!=op.unprivileged ||
            op.Syndrome()!=(0x200000u | ((word&1023)<<5))) std::abort();
        if(fail) throw 1;
        auto access=mode.access();
        GuardedStoreControls c{mode.traps(),mode.bit(10),mode.bit(11),mode.bit(12)};
        auto target=op.TrapTarget(access,c);
        if(unsigned(op.EffectiveLevel(access))!=(routes[request][mode.index]>>4)) std::abort();
        if(target) throw int(*target);
        for(unsigned i=0;i<8;++i) data[big ? 7-i : i]=value>>(8*i);
    }
};
)cpp";
  for (const auto& row : rows) code += Source(folder, row) + "\n";
  code += R"cpp(
void check(void (*run)(RegisterState&),unsigned word) {
    for(unsigned i=0;i<states+2;++i) {
        RegisterState s;
        s.data.fill(0xa5);
        s.word=word;
        switch(word&31) {
            case 0: s.source=s.x0; break;
            case 1: s.source=s.x1; break;
            case 31: s.source=0; break;
            default: std::abort();
        }
        s.stack=((word>>5)&31)==31;
        s.request=(word>>12)&1;
        s.fail=i==states+1;
        s.mode.index=i<states ? i : (1u<<10);
        const int trap=s.fail ? 1 : routes[s.request][s.mode.index]&15;
        try { run(s); if(trap) std::abort(); }
        catch(int el) { if(!trap || trap!=el) std::abort(); }
        if(s.calls!=1 || s.x0!=0x123456789ULL || s.x1!=80 || s.sp!=64) std::abort();
        for(unsigned j=0;j<8;++j)
            if(s.data[j]!=(trap ? 0xa5u : ((s.source>>(8*(big ? 7-j : j)))&255)))
                std::abort();
    }
}
int main() {
    if(!std::freopen("routes.bin","rb",stdin)) std::abort();
    read_routes();
)cpp";
  for (std::size_t i = 0; i < cases.size(); ++i)
    code += "check(" + rows.at(i).at("id").get<string>() + "," + to_string(cases[i].word) + "u);\n";
  Write("guarded.cc", code + "}\n");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include,
              "-c", "guarded.cc", "-o", "guarded_host.o"});
  RunChecked({tools.compiler, "guarded_host.o", "-o", "guarded_host"});
  RunChecked({"./guarded_host"});
}

std::uint64_t LinkedSite(const string& name, std::uint32_t word) {
  constexpr std::uint64_t base = 0x400000;
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "--defined-only", "fault_guest"}));
  std::uint64_t pc = 0;
  for (string line; std::getline(symbols, line);) {
    if (!line.ends_with(" T " + name)) continue;
    Require(pc == 0, "duplicate " + name);
    pc = std::stoull(line, nullptr, 16);
    Require(pc >= base, "invalid linked PC " + name);
  }
  const auto text = Text("fault_guest");
  Require(pc >= base && Word(text, pc - base) == word, "wrong linked instruction " + name);
  return pc;
}

int TraceFault(const string& emulator, const char* cpu, const char* step, std::uint64_t pc, bool syscall_trace) {
  const string context = emulator + " " + cpu + " PC " + to_string(pc);
  Args args{emulator, "-cpu", cpu, step, "-d", "cpu", "-D", "fault.trace"};
  if (syscall_trace) args.push_back("-strace");
  args.push_back("fault_guest");
  std::vector<char*> argv;
  for (auto& arg : args) argv.push_back(arg.data());
  argv.push_back(nullptr);
  Write("fault.trace", "");
  // The fixture's ordinary runners reject signals. Here a real signal and
  // its fault address are the observations, including the disabled CPU case.
  const auto child = fork();
  Require(child >= 0, "fork " + context);
  if (child == 0) {
    const rlimit limit{0, 0};
    if (setrlimit(RLIMIT_CORE, &limit) != 0) _exit(126);
    const int fd = open("fault.stderr", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) _exit(126);
    if (fd != STDERR_FILENO) close(fd);
    execvp(argv.front(), argv.data());
    _exit(127);
  }
  int status = 0;
  while (waitpid(child, &status, 0) < 0)
    if (errno != EINTR) throw std::runtime_error("wait for " + context);
  const auto trace = Read("fault.trace");
  const auto errors = Read("fault.stderr");
  Require(WIFSIGNALED(status), context + " wait status " + to_string(status) + "\n" + errors);
  static const std::regex address(R"(\bPC=([0-9a-fA-F]+))");
  std::uint64_t last = 0;
  unsigned hits = 0;
  for (std::sregex_iterator it(trace.begin(), trace.end(), address), end; it != end; ++it) {
    last = std::stoull((*it)[1].str(), nullptr, 16);
    hits += last == pc;
  }
  Require(hits == 1 && last == pc, context + " did not fault exactly once at the target\n" + trace);
  const auto signal = WTERMSIG(status);
  if (syscall_trace && signal == SIGSEGV) {
    static const std::regex fault(R"(SIGSEGV .*si_code=10, si_addr=(0x[0-9a-fA-F]+))");
    const auto log = trace + errors;
    std::smatch match;
    Require(std::regex_search(log, match, fault) && std::stoull(match[1].str(), nullptr, 16) == pc,
            context + " wrong GCS fault code or address\n" + log);
  }
  return signal;
}

Json FaultRecord(const Form& form, const string& name, bool big, const Json& runtime) {
  return {{"word", form.word}, {"probe", name}, {"byte_order", big ? "be" : "le"}, {"executions", 1},
          {"disabled", "requires_gcs"}, {"oracle", "qemu"}, {"signal", "SIGSEGV"}, {"code", 10}, {"runtime", runtime}};
}

Json CheckFaults(const Cases& cases, bool big, bool evidence, const Json& runtime) {
  const auto emulator = Emulator(big);
  const auto help = RunChecked({emulator, "-help"});
  const auto step = help.find("-one-insn-per-tb") != string::npos ? "-one-insn-per-tb" : "-singlestep";
  // X1 and SP name the same slot, first checked with an ordinary store and load.
  string entries;
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto entry = "start" + to_string(i);
    entries += ".global " + entry + "\n" + entry + ":\nsub sp,sp,#16\nmov x1,sp\nmov x0,#37\n"
               "str x0,[x1]\nldr x2,[sp]\ncmp x0,x2\nb.ne 1f\nbl " + Name(i) + "\n1: brk #0\n";
  }
  Assemble("fault_entries", entries, big);
  Json probes = Json::array();
  for (std::size_t i = 0; i < cases.size(); ++i) {
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=0x400000",
                "-e", "start" + to_string(i), "-o", "fault_guest", "fault_entries.o", "guarded.o"});
    const auto pc = LinkedSite(Name(i), cases[i].word);
    Require(TraceFault(emulator, "cortex-a53", step, pc, false) == SIGILL, Name(i) + " expected SIGILL");
    const int signal = TraceFault(emulator, "max", step, pc, true);
    if (signal == SIGILL && !evidence) {
      std::cout << "guarded_fault unavailable: " << runtime.at("version") << '\n';
      return Json::array();
    }
    Require(signal == SIGSEGV, emulator + " " + Name(i) + " expected SIGSEGV, got " + to_string(signal));
    probes.push_back(FaultRecord(cases[i], Name(i), big, runtime));
  }
  return probes;
}

struct Batch {
  Json callbacks = Json::array();
  Json controls = Json::array();
  Json faults = Json::array();
};
using Matrix = std::array<Batch, 2>;

void Collect(Batch& batch, const Cases& cases, const Json& rows, const Json& baseline, bool big) {
  Require(Read("guarded.o").at(5) == (big ? 2 : 1), "guarded byte order");
  const auto text = Text("guarded.o");
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", "guarded.o"}));
  std::map<string, std::size_t> offsets;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    string type, name;
    std::size_t start, size;
    if (!(fields >> std::hex >> start >> size >> type >> name) || type != "T") continue;
    Require(size == 8 && start <= text.size() && size <= text.size() - start &&
            offsets.emplace(name, start).second, "invalid text symbol " + line);
  }
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto name = rows.at(i).at("symbol").get<string>();
    const auto start = offsets.at(name);
    offsets.erase(name);
    const auto word = Word(text, start);
    Require(name == baseline.at(i).at("symbol").get<string>() && rows.at(i).contains("source") &&
            word == cases[i].word && Word(text, start + 4) == 0xd65f03c0u, "unmatched " + name);
    Json item{{"word", word}, {"probe", name}, {"byte_order", big ? "be" : "le"},
              {"disabled", baseline.at(i).at("refused")}, {"executions", states}, {"oracle", "integer_model"}};
    batch.controls.push_back(item);
    item["oracle"] = "callback";
    item["executions"] = 2;
    batch.callbacks.push_back(item);
  }
  Require(offsets.empty(), "unexpected guarded text symbols");
}

string Validate(const Cases& cases, const Matrix& matrix) {
  const auto cpus = Json::array({"max"});
  const auto observed = Json::array({"fault_pc", "signal", "si_code", "si_addr"});
  std::array<std::set<std::uint32_t>, 2> words;
  for (const auto& form : cases)
    if (!words[(form.word >> 12) & 1].insert(form.word).second) return "duplicate guarded word";
  for (unsigned mode : {0u, 1u}) {
    std::set<std::uint32_t> expected;
    for (auto operands : {0x20u, 0x21u, 0x3ffu}) expected.insert(0xd91f0c00u | (mode << 12) | operands);
    if (words[mode] != expected) return "guarded operand inventory";
  }
  for (bool big : {false, true}) {
    const auto& batch = matrix[big];
    const string prefix = big ? "qemu-aarch64_be version " : "qemu-aarch64 version ";
    for (const auto* group : {&batch.callbacks, &batch.controls, &batch.faults}) {
      if (group->size() != cases.size()) return "incomplete guarded evidence";
      for (std::size_t i = 0; i < cases.size(); ++i) {
        const auto& p = group->at(i);
        if (p.at("word") != cases[i].word || p.at("probe") != Name(i) ||
            p.at("byte_order") != (big ? "be" : "le") || p.at("test") != "native_guarded_store_execution_test" ||
            p.at("disabled") != "requires_gcs") return "guarded identity";
        if (group == &batch.callbacks) {
          if (p.at("oracle") != "callback" || p.at("executions") != 2 || p.at("scope") != "host_callback")
            return "guarded callback";
        } else if (group == &batch.controls) {
          if (p.at("oracle") != "integer_model" || p.at("executions") != 8192 ||
              p.at("scope") != "guarded_store_routing") return "guarded controls";
        } else {
          if (p.at("oracle") != "qemu" || p.at("executions") != 1 || p.at("scope") != "guarded_store_fault" ||
              p.at("signal") != "SIGSEGV" || p.at("code") != 10) return "guarded EL0 fault";
          const auto& runtime = p.at("runtime");
          if (runtime.value("environment", string{}) != "linux-user" ||
              !runtime.value("version", string{}).starts_with(prefix) ||
              runtime.value("cpus", Json(nullptr)) != cpus || runtime.value("observed", Json(nullptr)) != observed)
            return "guarded guest profile";
        }
      }
    }
  }
  return {};
}

// Apply coverage-reader annotations and mutations only to a private copy.
void CheckEvidence(const Cases& cases, Matrix matrix) {
  for (bool big : {false, true}) {
    auto& batch = matrix[big];
    const auto annotate = [](Json& group, const string& scope) {
      for (auto& probe : group) {
        probe["scope"] = scope;
        probe["test"] = "native_guarded_store_execution_test";
      }
    };
    annotate(batch.callbacks, "host_callback");
    annotate(batch.controls, "guarded_store_routing");
    annotate(batch.faults, "guarded_store_fault");
  }
  const auto error = Validate(cases, matrix);
  Require(error.empty(), "invalid guarded evidence: " + error);
  auto& fault = matrix[1].faults.back();
  auto& model = matrix[1].controls.back();
  auto reject = [&](Json& field, Json replacement, const string& label) {
    field.swap(replacement);
    const auto failure = Validate(cases, matrix);
    field.swap(replacement);
    Require(!failure.empty(), "accepted corrupt guarded " + label);
  };
  reject(fault.at("signal"), "SIGILL", "signal");
  reject(fault.at("code"), 1, "signal code");
  reject(fault.at("scope"), "host_callback", "fault scope");
  reject(fault.at("runtime"), Json::object(), "runtime");
  reject(fault.at("probe"), "wrong_site", "fault site");
  reject(model.at("word"), model.at("word").get<std::uint32_t>() ^ 4096u, "word");
  reject(model.at("disabled"), nullptr, "gate");
  reject(model.at("executions"), 1, "model count");
  reject(model.at("byte_order"), "le", "model order");
  reject(model.at("oracle"), "qemu", "model oracle");
}

void Publish(const Tools& tools, const Matrix& matrix) {
  if (tools.evidence.empty()) return;
  for (bool big : {false, true}) {
    const auto& batch = matrix[big];
    const string suffix = big ? ".be.json" : ".le.json";
    cli_fixture::WriteEvidenceFile(tools.evidence / ("guarded_fault" + suffix), batch.faults.dump());
    cli_fixture::WriteEvidenceFile(tools.evidence / ("guarded_controls" + suffix), batch.controls.dump());
    cli_fixture::WriteEvidenceFile(tools.evidence / ("guarded.o" + suffix), batch.callbacks.dump());
  }
}

Batch Verify(const Tools& tools, const Cases& cases, bool big) {
  cli_fixture::Workspace workspace;
  if (!big) {
    CheckAssembler(cases);
    CheckSaves(tools);
  }
  string program;
  for (std::size_t i = 0; i < cases.size(); ++i)
    program += Function(Name(i), Instruction(cases[i].word) + "ret");
  Assemble("guarded", program, big);
  const string folder = big ? "guarded-be" : "guarded-le";
  const auto off = Export(tools, "guarded.o", folder + "-off", 3);
  const auto rows = Export(tools, "guarded.o", folder, 0, "arm64+gcs");
  Require(rows.size() == cases.size() && off.size() == cases.size(), folder + " count");
  for (std::size_t i = 0; i < cases.size(); ++i)
    Require(rows.at(i).at("symbol") == Name(i) && off.at(i).at("symbol") == Name(i) &&
            off.at(i).at("refused") == "requires_gcs", folder + " " + Name(i));
  Batch batch;
  const auto runtime = Runtime(Version(big), {"fault_pc", "signal", "si_code", "si_addr"});
  batch.faults = CheckFaults(cases, big, !tools.evidence.empty(), runtime);
  Require(batch.faults.size() == cases.size() || (tools.evidence.empty() && batch.faults.empty()),
          folder + " incomplete EL0 faults");
  CheckHost(tools, cases, rows, folder, big);
  Collect(batch, cases, rows, off, big);
  return batch;
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_guarded_store_execution_test abcd host_cxx");
  const auto native = fs::canonical(__FILE__).parent_path();
  const fs::path compiler = argv[2];
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(),
                    (native.parent_path().parent_path() / "include").string(),
                    evidence && *evidence ? fs::absolute(evidence) : fs::path{}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-as", "aarch64-linux-gnu-ld",
                           "aarch64-linux-gnu-nm", "aarch64-linux-gnu-objcopy", "qemu-aarch64", "qemu-aarch64_be",
                           tools.engine.c_str(), tools.compiler.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto cases = Forms();
  const Matrix matrix{Verify(tools, cases, false), Verify(tools, cases, true)};
  if (matrix[0].faults.empty() || matrix[1].faults.empty()) return 77;
  CheckEvidence(cases, matrix);
  Publish(tools, matrix);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

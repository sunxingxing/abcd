// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <cstdlib>
#include <set>

namespace {
using namespace floating_guest;
using Value = std::uint64_t;
using Word32 = std::uint32_t;

enum class Form { immediate, unscaled, literal, indexed, range };

struct Hint {
  Word32 word;
  Form form;
  unsigned op, base;
  std::int32_t offset = 0;
  unsigned index = 0, option = 0;
  bool scaled = false;
};
using Cases = std::vector<Hint>;

Cases Inventory() {
  constexpr unsigned scales[]{0, 4095, 1, 2048};
  constexpr int offsets[]{-256, 255, -1, 0};
  constexpr int literals[]{-1048576, 1048572, -4, 0};
  constexpr unsigned options[]{2, 3, 6, 7};
  Cases cases;
  for (unsigned op = 0; op < 32; ++op) {
    const unsigned base = op % 2 ? 31 : 1;
    const auto scale = scales[op % 4];
    const auto offset = offsets[op % 4], literal = literals[op % 4];
    cases.push_back({0xf9800000u | (scale << 10) | (base << 5) | op, Form::immediate, op, base,
                     static_cast<std::int32_t>(8 * scale)});
    cases.push_back({0xf8800000u | ((offset & 511u) << 12) | (base << 5) | op, Form::unscaled, op, base, offset});
    cases.push_back({0xd8000000u | ((literal & 0x1fffffu) << 3) | op, Form::literal, op, 0, literal});
  }
  for (unsigned op = 0; op < 24; ++op) {
    const auto option = options[op % 4], scaled = op / 4 % 2;
    const unsigned base = op >= 8 ? 31 : 1, index = op >= 16 ? 31 : 2;
    const auto word = 0xf8a00800u | (index << 16) | (option << 13) | (scaled << 12) | (base << 5) | op;
    cases.push_back({word, Form::indexed, op, base, 0, index, option, scaled != 0});
  }
  for (unsigned op = 0; op < 64; ++op) {
    const unsigned base = op & 1 ? 31 : 1, index = op == 63 ? 31 : 2;
    const auto word = 0xf8a00818u | (index << 16) | (options[op / 16] << 13) |
                      ((op / 8 % 2) << 12) | (base << 5) | (op % 8);
    cases.push_back({word, Form::range, op, base, 0, index});
  }
  std::set<Word32> words;
  for (const auto& hint : cases) Require(words.insert(hint.word).second, "duplicate hint");
  Require(cases.size() == 184, "prefetch inventory");
  return cases;
}

struct Range {
  std::int32_t length, stride;
  Word32 count, reuse;
};

struct Input {
  Value metadata;
  Range fields;
};
using HintInputs = std::array<Input, 16>;

HintInputs Metadata() {
  constexpr int lengths[]{0, -1, -(1 << 21), (1 << 21) - 1};
  constexpr int strides[]{-1, (1 << 21) - 1, 0, -(1 << 21)};
  constexpr Word32 counts[]{1, 65536, 32769, 2};
  HintInputs inputs{};
  for (unsigned reuse = 0; reuse < inputs.size(); ++reuse) {
    const auto length = lengths[reuse % 4], stride = strides[reuse / 4];
    const auto count = counts[reuse % 4];
    constexpr Value mask = (Value{1} << 22) - 1;
    const auto metadata = (Value{reuse} << 60) | ((stride & mask) << 38) |
                          (Value{count - 1} << 22) | (length & mask);
    inputs[reuse] = {metadata, {length, stride, count, reuse ? 1u << (30 - reuse) : 0u}};
  }
  return inputs;
}

string Name(std::size_t i) { return "hint" + to_string(i); }

// The expected request stream is in host byte order, without structure padding.
string Records(const Cases& cases, const HintInputs& inputs) {
  string data;
  auto append = [&](auto value) { data.append(reinterpret_cast<const char*>(&value), sizeof(value)); };
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& hint = cases[i];
    for (bool enabled : {false, true}) {
      for (const auto& input : inputs) {
        Value address = hint.base == 1 ? Value{0} - 16 : 16;
        Word32 event = 1;
        Range range{};
        if (hint.form == Form::range) {
          event = enabled ? 2 : 0;
          range = hint.index == 2 ? input.fields : Range{0, 0, 1, 0};
        } else if (hint.form == Form::indexed) {
          Value index = hint.index == 2 ? input.metadata : 0;
          if (hint.option == 2) index = static_cast<Word32>(index);
          if (hint.option == 6) index = static_cast<std::int32_t>(index);
          address += index * (hint.scaled ? 8 : 1);
        } else {
          if (hint.op >= 24 && !(enabled && hint.form == Form::immediate && hint.op == 24)) event = 0;
          if (hint.form == Form::literal) address = 0x400000 + 8 * i;
          address += hint.offset;
        }
        append(input.metadata);
        append(address);
        append(event);
        append(static_cast<Word32>(hint.op));
        append(range.length);
        append(range.stride);
        append(range.count);
        append(range.reuse);
      }
    }
  }
  Require(data.size() == cases.size() * 2 * inputs.size() * 40, "hint record layout");
  return data;
}

constexpr char host[] = R"cpp(
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include "abcd/arm64/prefetch.h"
using u64=unsigned long long;
using u32=std::uint32_t;
struct RegisterState {
    u64 x1=0xfffffffffffffff0ull,x2=0,sp=16,address=0;
    unsigned event=0,code=0;
    bool n=false,z=false,c=false,v=false;
    abcd::arm64::PrefetchRange range{};
    u64 function_address(unsigned i) const { return 0x400000ull+8*i; }
    void prefetch(u64 a,unsigned c) {
        if(event) std::abort();
        event=1; address=a; code=c;
    }
    void range_prefetch(u64 a,abcd::arm64::PrefetchRange r,unsigned c) {
        prefetch(a,c); event=2; range=r;
    }
};
void check(void (*run)(RegisterState&),unsigned index) {
    for(int i=0;i<16;++i) {
        RegisterState s;
        u64 address;
        u32 event,code,count,reuse;
        std::int32_t length,stride;
        auto read=[](auto& v) {
            if(std::fread(&v,sizeof(v),1,stdin)!=1) std::abort();
        };
        read(s.x2); read(address); read(event); read(code);
        read(length); read(stride); read(count); read(reuse);
        s.n=i&8; s.z=i&4; s.c=i&2; s.v=i&1;
        const auto before=s;
        run(s);
        if(s.event!=event || (event && (s.address!=address || s.code!=code)) ||
           s.x1!=before.x1 || s.x2!=before.x2 || s.sp!=before.sp ||
           s.n!=before.n || s.z!=before.z || s.c!=before.c || s.v!=before.v ||
           (event==2 && (s.range.length!=length || s.range.stride!=stride ||
                         s.range.count!=count || bool(s.range.reuse)!=bool(reuse) ||
                         s.range.reuse.value_or(0)!=reuse))) {
            std::fprintf(stderr,"hint %u input %d: got %u %llu %u, expected %u %llu %u\n",
                         index,i,s.event,s.address,s.code,event,address,code);
            std::abort();
        }
    }
}
)cpp";

Json CompareGuest(const Cases& cases, const HintInputs& inputs, bool big) {
  // An ignored hint can preserve state. Check the original instructions here,
  // leaving request selection to the host model and making no claim about caches.
  std::ostringstream driver;
  driver << ".text\n.global _start\n_start:\nmov x21,sp\nmov x9,16\nmov sp,x9\nadr x20,results\n";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    driver << "adr x19,inputs\nmov x22,16\n1: ldp x2,x3,[x19],#16\nmov x1,#-16\nmsr nzcv,x3\nbl "
           << Name(i) << "\nmrs x3,nzcv\nmov x4,sp\nstp x1,x2,[x20],#16\nstp x3,x4,[x20],#16\n"
                         "subs x22,x22,1\nb.ne 1b\n";
  }
  const auto size = cases.size() * inputs.size() * 32;
  driver << "mov sp,x21\nadr x1,results\nldr x2,=" << size << R"(
mov x8,64
1: mov x0,1
svc 0
cmp x0,0
b.le 2f
add x1,x1,x0
subs x2,x2,x0
b.ne 1b
mov x0,0
2: mov x8,93
svc 0
.ltorg
.balign 16
inputs:
)";
  string expected;
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    const Value flags = Value{i} << 28;
    driver << ".quad " << inputs[i].metadata << ',' << flags << '\n';
    for (Value value : {Value{0} - 16, inputs[i].metadata, flags, Value{16}})
      for (unsigned j = 0; j < 8; ++j)
        expected += static_cast<char>(value >> (8 * (big ? 7 - j : j)));
  }
  driver << ".bss\n.balign 16\nresults: .skip " << size << '\n';
  Assemble("hint_driver", driver.str(), big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static", "-Ttext=0x400000",
              "-o", "hint_guest", "requests.o", "hint_driver.o"});
  const auto text = Text("hint_guest");
  for (std::size_t i = 0; i < cases.size(); ++i)
    Require(Word(text, i * 8) == cases[i].word && Word(text, i * 8 + 4) == 0xd65f03c0u,
            Name(i) + " linked instruction mismatch");
  const Args cpus{"cortex-a53", "max"};
  for (const auto& cpu : cpus) {
    const auto actual = Capture({Emulator(big), "-cpu", cpu, "hint_guest"}, size);
    for (std::size_t i = 0; i < cases.size(); ++i)
      Require(actual.compare(i * expected.size(), expected.size(), expected) == 0,
              Emulator(big) + " " + cpu + " " + Name(i) + " changed state");
  }
  auto runtime = Runtime(Version(big), {"x1", "x2", "sp", "nzcv"});
  runtime["cpus"] = cpus;
  runtime["nzcv_inputs"] = inputs.size();
  return runtime;
}

struct HintEvidence {
  Json requests, states;
};

using Matrix = std::array<HintEvidence, 2>;

// The coverage reader supplies producer and scope from the file identity.
// Keep these annotations out of the four published JSON arrays.
string Validate(const Cases& cases, const Matrix& matrix) {
  using Key = std::pair<Form, unsigned>;
  std::map<Key, unsigned> observed;
  const Json cpus = Json::array({"cortex-a53", "max"});
  const Json fields = Json::array({"x1", "x2", "sp", "nzcv"});
  for (bool big : {false, true}) {
    const auto& batch = matrix[big];
    const string version = big ? "qemu-aarch64_be version " : "qemu-aarch64 version ";
    for (bool guest : {false, true}) {
      const auto& probes = guest ? batch.states : batch.requests;
      const unsigned slot = 1u << (2 * big + guest);
      for (std::size_t i = 0; i < probes.size(); ++i) {
        const auto& p = probes.at(i);
        if (i >= cases.size() || p.at("test") != "native_prefetch_execution_test" || !p.at("disabled").is_null())
          return "producer or feature gate";
        if (p.at("byte_order") != (big ? "be" : "le")) return "byte order";
        if (guest) {
          if (p.at("oracle") != "qemu" || p.at("scope") != "preserved_hint_state" || p.at("executions") != 16)
            return "guest contract";
          if (!p.contains("runtime")) return "missing runtime";
          const auto& runtime = p.at("runtime");
          if (runtime.value("environment", "") != "linux-user" ||
              !runtime.value("version", string{}).starts_with(version) ||
              runtime.value("cpus", Json(nullptr)) != cpus || runtime.value("observed", Json(nullptr)) != fields ||
              runtime.value("nzcv_inputs", Json(nullptr)) != 16)
            return "guest runtime";
        } else if (p.at("oracle") != "integer_model" || p.at("executions") != 32 ||
                   p.at("scope") != "prefetch_request" || p.contains("runtime")) {
          return "request model contract";
        }
        // Match all four observations to the original instruction and its symbol.
        const auto& hint = cases[i];
        const auto word = p.at("word").get<Word32>();
        const auto op = hint.form == Form::range
                            ? ((word >> 15 & 1) << 5) | ((word >> 12 & 3) << 3) | (word & 7)
                            : word & 31;
        if (op != hint.op || word != hint.word || p.at("probe") != Name(i)) return "instruction site";
        auto& mask = observed[{hint.form, op}];
        if (mask & slot) return "duplicate prefetch";
        mask |= slot;
      }
    }
  }
  for (auto form : {Form::immediate, Form::unscaled, Form::literal, Form::indexed, Form::range}) {
    const unsigned count = form == Form::range ? 64 : form == Form::indexed ? 24 : 32;
    for (unsigned op = 0; op < count; ++op) {
      const auto it = observed.find({form, op});
      if (it == observed.end() || it->second != 0xf) return "incomplete operation pairing";
    }
  }
  return {};
}

void CheckEvidence(const Cases& cases, Matrix matrix) {
  for (auto& batch : matrix) {
    for (bool guest : {false, true}) {
      for (auto& probe : guest ? batch.states : batch.requests) {
        probe["test"] = "native_prefetch_execution_test";
        probe["scope"] = guest ? "preserved_hint_state" : "prefetch_request";
      }
    }
  }
  const auto error = Validate(cases, matrix);
  Require(error.empty(), "invalid prefetch evidence: " + error);
  auto& big = matrix[1];
  auto& model = big.requests.back();
  auto& guest = big.states.back();
  const auto reject = [&](Json& field, Json replacement, const string& label) {
    field.swap(replacement);
    const auto failure = Validate(cases, matrix);
    field.swap(replacement);
    Require(!failure.empty(), "accepted corrupt prefetch " + label);
  };
  reject(guest.at("runtime"), Json::object(), "runtime");
  reject(guest.at("probe"), "wrong", "probe");
  reject(guest.at("executions"), 1, "guest count");
  reject(model.at("word"), model.at("word").get<Word32>() ^ 1u, "word");
  reject(model.at("oracle"), "qemu", "oracle");
  reject(model.at("scope"), "host_callback", "model scope");
  reject(model.at("executions"), 16, "model count");
  reject(model.at("byte_order"), "le", "byte order");
  auto& runtime = guest.at("runtime");
  reject(runtime.at("environment"), "system", "environment");
  reject(runtime.at("version"), matrix[0].states.back().at("runtime").at("version"), "emulator");
  reject(runtime.at("cpus"), Json::array({"max"}), "CPU list");
  reject(runtime.at("observed"), Json::array({"x1", "x2", "sp"}), "observations");
  reject(runtime.at("nzcv_inputs"), 15, "NZCV inputs");
  reject(guest.at("scope"), "prefetch_request", "guest scope");
  reject(model.at("test"), "wrong", "producer");
  reject(model.at("disabled"), "requires_rprfm", "feature gate");
  model["runtime"] = runtime;
  Require(Validate(cases, matrix) == "request model contract", "accepted guest runtime on host model");
  model.erase("runtime");
  big.requests.erase(big.requests.end() - 1);
  big.states.erase(big.states.end() - 1);
  Require(Validate(cases, matrix) == "incomplete operation pairing", "missing big-endian prefetch pair");
}

void Publish(const Tools& tools, const Matrix& matrix) {
  if (tools.evidence.empty()) return;
  for (bool big : {false, true}) {
    const string order = big ? "be" : "le";
    cli_fixture::WriteEvidenceFile(tools.evidence / ("requests.o." + order + ".json"), matrix[big].requests.dump());
    cli_fixture::WriteEvidenceFile(tools.evidence / ("hint_state." + order + ".json"), matrix[big].states.dump());
  }
}

HintEvidence Record(const Cases& cases, bool big, const Json& plain,
                    const Json& extended, const Json& runtime) {
  const string order = big ? "be" : "le";
  Require(Read("requests.o").at(5) == (big ? 2 : 1), "prefetch object byte order");
  const auto text = Text("requests.o");
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", "requests.o"}));
  std::map<string, std::size_t> offsets;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    string type, name;
    std::size_t start, size;
    if (!(fields >> std::hex >> start >> size >> type >> name) || type != "T") continue;
    Require(size == 8 && start <= text.size() && size <= text.size() - start &&
            offsets.emplace(name, start).second, "invalid text symbol " + line);
  }
  Json requests = Json::array(), states = Json::array();
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto name = extended.at(i).at("symbol").get<string>();
    const auto start = offsets.at(name);
    offsets.erase(name);
    const auto word = Word(text, start);
    Require(plain.at(i).at("symbol") == name && extended.at(i).contains("source") &&
            start == i * 8 && word == cases[i].word && Word(text, start + 4) == 0xd65f03c0u,
            "unmatched " + name);
    Json item{{"word", word}, {"probe", name}, {"byte_order", order},
              {"disabled", plain.at(i).value("refused", Json(nullptr))},
              {"executions", 32}, {"oracle", "integer_model"}};
    requests.push_back(item);
    item["executions"] = 16;
    item["oracle"] = "qemu";
    item["runtime"] = runtime;
    states.push_back(item);
  }
  Require(offsets.empty() && requests.size() == cases.size() && states.size() == cases.size(),
          "incomplete prefetch evidence");
  return {std::move(requests), std::move(states)};
}

HintEvidence Verify(const Tools& tools, const Cases& cases, const HintInputs& inputs, bool big) {
  cli_fixture::Workspace workspace;
  const string order = big ? "be" : "le";
  string program;
  for (std::size_t i = 0; i < cases.size(); ++i) {
    std::ostringstream body;
    body << ".inst 0x" << std::hex << cases[i].word << "\nret";
    program += Function(Name(i), body.str());
  }
  Assemble("requests", program, big);
  string code = host;
  const auto emit = [&](const string& suffix, const string& profile) {
    const auto folder = "requests-" + suffix + "-" + order;
    auto rows = Export(tools, "requests.o", folder, 0, profile);
    Require(rows.size() == cases.size(), folder + " symbol count");
    code += "namespace " + suffix + " {\n";
    for (std::size_t i = 0; i < cases.size(); ++i) {
      Require(rows.at(i).at("symbol") == Name(i), folder + " expected " + Name(i));
      code += Source(folder, rows.at(i)) + "\n";
    }
    code += "}\n";
    return rows;
  };
  const auto plain = emit("plain", "arm64");
  const auto extended = emit("extended", "arm64+pcdphint+rprfm");
  code += "int main(){\nif(!std::freopen(\"records.bin\",\"rb\",stdin)) std::abort();\n";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    code += "check(plain::" + plain.at(i).at("id").get<string>() + "," + to_string(i) + ");\n";
    code += "check(extended::" + extended.at(i).at("id").get<string>() + "," + to_string(i) + ");\n";
  }
  Write("requests.cc", code + "}\n");
  Write("records.bin", Records(cases, inputs));
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include, "-c", "requests.cc", "-o", "requests-host.o"});
  RunChecked({tools.compiler, "requests-host.o", "-o", "requests-host"});
  RunChecked({"./requests-host"});
  const auto runtime = CompareGuest(cases, inputs, big);
  std::cout << order << ": " << cases.size() << " prefetch encodings, two profiles, two guest CPUs\n";
  return Record(cases, big, plain, extended, runtime);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_prefetch_execution_test abcd host_cxx");
  const auto native = fs::canonical(__FILE__).parent_path();
  const fs::path compiler = argv[2];
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(),
                    (native.parent_path().parent_path() / "include").string(),
                    evidence && *evidence ? fs::absolute(evidence) : fs::path{}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "aarch64-linux-gnu-nm",
                           "aarch64-linux-gnu-objcopy", "qemu-aarch64", "qemu-aarch64_be",
                           tools.engine.c_str(), tools.compiler.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto cases = Inventory();
  const auto inputs = Metadata();
  const Matrix matrix{Verify(tools, cases, inputs, false), Verify(tools, cases, inputs, true)};
  CheckEvidence(cases, matrix);
  Publish(tools, matrix);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

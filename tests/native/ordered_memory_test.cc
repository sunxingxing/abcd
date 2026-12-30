// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "ordered_memory_guest.h"

#include <algorithm>
#include <bit>
#include <cstdlib>

namespace {
using namespace ordered_memory;

void AddPairs(Cases& cases, std::uint32_t base, int width, bool writeback) {
  const bool load = base & (1u << 22);
  const int delta = writeback ? (load ? 2 : -2) * width : 0;
  constexpr std::pair<unsigned, unsigned> registers[]{{0, 1}, {31, 1}, {0, 31}, {31, 31}};
  for (auto [first, second] : registers) {
    if (load && first == second) continue;
    cases.push_back({base | first | (second << 16), load, width, Kind::pair, std::min(0, delta), delta});
  }
}

Cases Rcpc3() {
  Cases cases;
  for (bool load : {false, true}) {
    for (int width : {4, 8}) {
      const auto size = width == 8 ? 1u << 30 : 0u;
      const auto scalar = (load ? 0x99c00860u : 0x99800860u) | size;
      const int delta = load ? width : -width;
      for (unsigned reg : {0u, 31u})
        cases.push_back({scalar | reg, load, width, Kind::scalar, std::min(0, delta), delta});
      const auto pair = (load ? 0x99410860u : 0x99010860u) | size;
      for (bool writeback : {false, true})
        AddPairs(cases, pair | (writeback ? 0u : 1u << 12), width, writeback);
    }
    const unsigned direction = load ? 1u << 22 : 0;
    for (unsigned lane : {0u, 1u})
      cases.push_back({0x0d018460u | direction | (lane << 30), load, 8, Kind::lane, 0, 0});
    int width = 1;
    for (auto base : {0x1d000860u, 0x5d000860u, 0x9d000860u, 0xdd000860u, 0x1d800860u}) {
      for (int offset : {-16, 16})
        cases.push_back({base | direction | ((offset & 511u) << 12), load, width, Kind::vector, offset, 0});
      width *= 2;
    }
  }
  return cases;
}

Cases Lscp() {
  Cases cases;
  for (auto base : {0xd9005800u, 0xd9405800u, 0xd9407800u})
    AddPairs(cases, base | (3u << 5), 8, false);
  return cases;
}

// Spell the ordered instruction from the fixture's operand roles. The
// reference sequence uses ordinary loads/stores and is a separate oracle.
string OrderedInstruction(const Transfer& t, bool lscp) {
  const string base = t.Stack() ? "sp" : "x3";
  if (t.kind == Kind::lane)
    return string(t.load ? "ldap1" : "stl1") + " {v0.d}[" + to_string(t.word >> 30) + "],[" + base + "]";
  if (t.kind == Kind::vector) {
    const auto size = std::countr_zero(static_cast<unsigned>(t.width));
    return string(t.load ? "ldapur " : "stlur ") + "bhsdq"[size] + "0,[" + base + ",#" + to_string(t.offset) + "]";
  }
  auto reg = [&](unsigned id) {
    return string(t.width == 8 ? "x" : "w") + (id == 31 ? "zr" : to_string(id));
  };
  string op = t.load ? "ldapr" : "stlr";
  string operands = reg(t.word & 31);
  if (t.kind == Kind::pair) {
    if (lscp) op = !t.load ? "stlp" : (t.word & (1u << 13)) ? "ldapp" : "ldap";
    else op = t.load ? "ldiapp" : "stilp";
    operands += "," + reg((t.word >> 16) & 31);
  }
  string address = "[" + base;
  if (t.delta < 0) address += ",#" + to_string(t.delta) + "]!";
  else if (t.delta > 0) address += "],#" + to_string(t.delta);
  else address += "]";
  return op + " " + operands + "," + address;
}

void VersionChecks(const string& feature, const Cases& cases) {
  // Keep the encoding axis independent of whether a single-instruction
  // function can legally return with this stack displacement.
  string instructions;
  std::vector<std::uint32_t> words;
  for (auto transfer : cases) {
    for (bool stack : {false, true}) {
      if (stack) transfer.word |= 31u << 5;
      instructions += OrderedInstruction(transfer, feature == "lscp") + "\n";
      words.push_back(transfer.word);
    }
  }
  Require(words.size() == (feature == "lscp" ? 20u : 120u), feature + " version inventory");
  auto unique = words;
  std::sort(unique.begin(), unique.end());
  Require(std::adjacent_find(unique.begin(), unique.end()) == unique.end(), feature + " duplicate word");
  string source = ".text\n";
  Args revisions;
  for (unsigned major : {8u, 9u}) {
    for (unsigned minor = 0; minor < (major == 8 ? 10u : 8u); ++minor) {
      const auto arch = "armv" + to_string(major) + (minor ? "." + to_string(minor) : "") + "-a+" + feature;
      revisions.push_back(arch);
      source += ".arch " + arch + "\n" + instructions;
    }
  }
  for (bool big : {false, true}) {
    Assemble(feature, source, big);
    const auto object = feature + ".o";
    Require(Read(object).at(5) == (big ? 2 : 1), object + " byte order");
    const auto text = Text(object);
    Require(text.size() == revisions.size() * words.size() * 4, feature + " instruction count");
    std::size_t offset = 0;
    for (const auto& arch : revisions) {
      for (const auto word : words) {
        Require(Word(text, offset) == word, arch + " mismatch at byte " + to_string(offset));
        offset += 4;
      }
    }
  }
  std::cout << feature << ": " << revisions.size() << " explicit revisions x " << words.size()
            << " words x 2 byte orders (encoding only)\n";
}

int Versions() {
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-objcopy"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  VersionChecks("rcpc3", Rcpc3());
  VersionChecks("lscp", Lscp());
  return 0;
}

string Leaf(const string& name, std::uint32_t word) {
  std::ostringstream body;
  body << ".inst 0x" << std::hex << word << "\nret";
  return Function(name, body.str());
}

void StackVariants(Cases& cases, string& invalid, Args& refusals) {
  const auto count = cases.size();
  for (std::size_t i = 0; i < count; ++i) {
    auto transfer = cases[i];
    Require(((transfer.word >> 5) & 31) == 3, "expected X3 before SP substitution");
    transfer.word |= 31u << 5;
    string reason;
    if (transfer.delta > 0) reason = "stack_above_entry";
    else if (transfer.delta) reason = transfer.delta % 16 ? "unaligned_stack_adjustment" : "unbalanced_stack";
    else if (transfer.offset < 0) reason = "below_stack_pointer";
    if (reason.empty()) {
      cases.push_back(transfer);
    } else {
      invalid += Leaf("invalid" + to_string(refusals.size()), transfer.word);
      refusals.push_back(reason);
    }
  }
}

void Record(const Tools& tools, const string& feature, bool big, const Json& rows,
            const Json& baseline, const Availability& available) {
  if (tools.evidence.empty()) return;
  const string object = feature + ".o", order = big ? "be" : "le";
  Require(Read(object).at(5) == (big ? 2 : 1), object + " byte order");
  // Match object symbols independently of both the exported offsets and the linked probe addresses.
  const auto text = Text(object);
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", object}));
  std::map<string, std::size_t> offsets;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    string type, name;
    std::size_t start, size;
    if (!(fields >> std::hex >> start >> size >> type >> name) || type != "T") continue;
    Require(size == 8 && start <= text.size() && size <= text.size() - start &&
            offsets.emplace(name, start).second, "invalid text symbol " + line);
  }
  Json callbacks = Json::array(), data = Json::array(), sequences = Json::array(), guests = Json::array();
  const auto runtime = Runtime(Version(big), {"x0", "x1", "v0", "base", "memory128"});
  auto remaining = available;
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const auto name = rows.at(i).at("symbol").get<string>();
    const auto& off = baseline.at(i);
    const auto start = offsets.at(name);
    offsets.erase(name);
    const auto word = Word(text, start);
    Require(off.at("symbol") == name && rows.at(i).contains("source") &&
            Word(text, start + 4) == 0xd65f03c0u && remaining.erase(word) == 1, "unmatched " + name);
    Json item{{"word", word}, {"probe", name}, {"byte_order", order}, {"disabled", off.at("refused")},
              {"executions", 2}, {"oracle", "callback"}};
    callbacks.push_back(item);
    item["executions"] = samples;
    item["oracle"] = "integer_model";
    data.push_back(item);
    item["oracle"] = "qemu_sequence";
    item["native_available"] = available.at(word);
    sequences.push_back(item);
    if (available.at(word)) {
      item["oracle"] = "qemu";
      item["runtime"] = runtime;
      guests.push_back(item);
    }
  }
  Require(!rows.empty() && offsets.empty() && remaining.empty(), object + ": incomplete evidence");
  auto publish = [&](const string& suffix, const Json& records) {
    cli_fixture::WriteEvidenceFile(tools.evidence / (feature + suffix + "." + order + ".json"), records.dump());
  };
  publish("_sequence", sequences);
  if (!guests.empty()) publish("_guest", guests);
  publish(".o", callbacks);
  publish("_data", data);
}

string Callback(const string& feature, const Transfer& t, int discard) {
  string callback = t.load ? "load" : "store";
  if (t.kind == Kind::pair) callback += "_pair";
  if (!t.load) callback += "_release";
  else if (feature == "lscp" && discard) callback += "_combined";
  else if (feature == "lscp" && !(t.word & (1u << 13))) callback += "_acquire";
  else callback += "_acquire_rcpc";
  if (t.kind == Kind::pair && t.delta < 0) callback += "_high_first";
  return callback;
}

// Single-thread checks cover callback selection, data, writeback and faults, not concurrent visibility.
void Host(const Tools& tools, const string& state, const string& feature, const string& folder,
          const Cases& cases, const Json& rows, bool big) {
  const string order = big ? "be" : "le";
  string code = state + R"cpp(
#include "abcd/native/vector.h"

void compare_data(void (*run)(RegisterState&), bool stack) {
    for (unsigned i=0;i<16;++i) {
        RegisterState state;
        auto read=[stack](RegisterState& s) {
            u64 words[5];
            if(std::fread(words,8,5,stdin)!=5 ||
               std::fread(s.memory.data(),1,s.memory.size(),stdin)!=s.memory.size()) std::abort();
            s.x0=words[0]; s.x1=words[1]; s.vectors[0]={words[2],words[3]}; (stack ? s.sp : s.x3)=words[4];
        };
        read(state);
        RegisterState expected;
        read(expected);
        run(state);
        if(state.accesses!=1 || state.last_stack!=stack || state.sp!=expected.sp ||
           state.last_tag_check!=(!stack || expected.sp!=64) || state.x0!=expected.x0 ||
           state.x1!=expected.x1 || state.x3!=expected.x3 ||
           state.vectors!=expected.vectors || state.memory!=expected.memory) std::abort();
    }
}
)cpp";
  std::ostringstream checks;
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& t = cases[i];
    const auto& row = rows.at(i);
    Require(row.at("symbol") == Name(i), "expected " + Name(i));
    const auto source = Source(folder, row);
    const bool pair = t.kind == Kind::pair;
    int discard = 0;
    if (pair || t.kind == Kind::scalar) {
      if ((t.word & 31) == 31) discard |= 1;
      if (pair && ((t.word >> 16) & 31) == 31) discard |= 2;
    }
    const auto target = "s." + Callback(feature, t, discard) + "_" + order + "<" + to_string(8 * t.width) + ">(";
    const auto pos = source.find(target);
    Require(pos != string::npos && source.find(target, pos + 1) == string::npos, target + "\n" + source);
    code += "\n" + source;
    const auto id = row.at("id").get<string>();
    const int lane = t.kind == Kind::lane ? static_cast<int>(t.word >> 30) : -1;
    checks << "compare_data(" << id << ',' << t.Stack() << ");\n"
           << "check(" << id << ',' << t.load << ',' << t.width << ',' << (t.kind == Kind::vector) << ','
           << t.offset << ',' << t.delta << ',' << pair << ',' << lane << ',' << discard << ',' << t.Stack() << ");\n";
  }
  if (feature == "rcpc3") {
    Assemble("balanced", Function("balanced", ".inst 0xd9010be0\n.inst 0xd9400be1\nret"), big);
    const auto frames = Export(tools, "balanced.o", "balanced-" + order, 0, "arm64+rcpc3");
    Require(frames.size() == 1, "balanced frame count");
    const auto& frame = frames.at(0);
    code += "\nnamespace balanced {\n" + Source("balanced-" + order, frame) + "\n}\n";
    code += R"cpp(
void check_frame(void (*run)(RegisterState&), bool big) {
    RegisterState before;
    auto stored=before.memory;
    for(unsigned i=0;i<8;++i) {
        const unsigned offset=big ? 7-i : i;
        stored[112+offset]=before.x0>>(8*i);
        stored[120+offset]=before.x1>>(8*i);
    }
    for(int fault : {-1,0,1}) {
        auto s=before;
        s.fault=fault;
        try {
            run(s);
            if(fault>=0) std::abort();
        } catch(int) {
            if(fault<0 || s.accesses!=unsigned(fault+1)) std::abort();
        }
        if(!s.last_stack || !s.last_tag_check || s.accesses!=(fault==0 ? 1u : 2u) ||
           s.sp!=(fault==1 ? 112u : 128u) || s.memory!=(fault==0 ? before.memory : stored) ||
           s.x0!=(fault<0 ? before.x1 : before.x0) ||
           s.x1!=(fault<0 ? before.x0 : before.x1)) std::abort();
    }
}
)cpp";
    checks << "check_frame(balanced::" << frame.at("id").get<string>() << ',' << big << ");\n";
  }
  code += "\nconstexpr bool BIG_ENDIAN_DATA = " + to_string(big) + ";\n";
  code += R"cpp(
void check(void (*run)(RegisterState&), bool load, int width, bool vector, int offset, int delta, bool pair, int lane, int discard, bool stack) {
    RegisterState before;
    (stack ? before.sp : before.x3)=64;
    const bool tagged = !stack || delta != 0;
    before.x0=0x123456789abcdef0ull;
    before.x1=0x1122334455667788ull;
    before.vectors[0]={0x0123456789abcdefull,0xffaabbccddeeff33ull};
    for(unsigned i=0;i<128;++i) before.memory[i]=255-i;
    auto failed=before;
    failed.fault=0;
    try { run(failed); std::abort(); } catch(int) {
        if(failed.accesses!=1 || failed.last_stack!=stack || failed.last_tag_check!=tagged ||
           failed.sp!=before.sp || failed.x3!=before.x3 ||
           failed.x0!=before.x0 || failed.x1!=before.x1 || failed.vectors!=before.vectors ||
           failed.memory!=before.memory) std::abort();
    }
    auto actual=before;
    run(actual);
    auto expected=before;
    (stack ? expected.sp : expected.x3)+=delta;
    if(load) {
        if(vector) expected.vectors[0]={};
        else if(lane>=0) expected.vectors[0][lane]=0;
        else {
            if(!(discard&1)) expected.x0=0;
            if(pair && !(discard&2)) expected.x1=0;
        }
    }
    for(int n=0;n<=int(pair);++n) for(int i=0;i<width;++i) {
        const auto pos=64+offset+n*width+(BIG_ENDIAN_DATA ? width-1-i : i);
        auto& reg=vector ? expected.vectors[0][i/8] :
                  lane>=0 ? expected.vectors[0][lane] : n ? expected.x1 : expected.x0;
        const int shift=8*(i%8);
        if(discard & (1<<n)) {
            if(!load) expected.memory[pos]=0;
            continue;
        }
        if(load) reg|=u64(before.memory[pos])<<shift;
        else expected.memory[pos]=reg>>shift;
    }
    if(actual.accesses!=1 || actual.last_stack!=stack || actual.last_tag_check!=tagged ||
           actual.sp!=expected.sp || actual.x3!=expected.x3 ||
       actual.x0!=expected.x0 || actual.x1!=expected.x1 || actual.vectors!=expected.vectors ||
       actual.memory!=expected.memory) std::abort();
}
int main() {

    if (!std::freopen("samples.bin", "rb", stdin)) std::abort();
)cpp";
  Write(feature + ".cc", code + checks.str() + "}\n");
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include, "-c", feature + ".cc", "-o", "ordered.o"});
  RunChecked({tools.compiler, "ordered.o", "-o", "ordered"});
  RunChecked({"./ordered"});
}

void OrderedChecks(const Tools& tools, const string& state, const string& feature, const string& prior, Cases cases) {
  string invalid, program;
  Args refusals;
  StackVariants(cases, invalid, refusals);
  Require(cases.size() == (feature == "rcpc3" ? 88u : 20u) &&
          refusals.size() == (feature == "rcpc3" ? 32u : 0u), feature + " inventory");
  for (std::size_t i = 0; i < cases.size(); ++i) program += Leaf(Name(i), cases[i].word);
  const auto object = feature + ".o", profile = "arm64+" + feature;
  for (bool big : {false, true}) {
    cli_fixture::Workspace workspace;
    const string order = big ? "be" : "le";
    Assemble(feature, program, big);
    const auto off = Export(tools, object, feature + "-prior-" + order, 3, prior);
    Require(off.size() == cases.size(), feature + " prior profile count");
    for (const auto& row : off) Require(row.at("refused") == "requires_" + feature, row.dump());
    if (!refusals.empty()) {
      Assemble("invalid", invalid, big);
      const auto disabled = Export(tools, "invalid.o", feature + "-invalid-prior-" + order, 3, prior);
      Require(disabled.size() == refusals.size(), feature + " disabled stack variant count");
      for (const auto& row : disabled) Require(row.at("refused") == "requires_" + feature, row.dump());
      const auto bad = Export(tools, "invalid.o", feature + "-invalid-" + order, 3, profile);
      Require(bad.size() == refusals.size(), feature + " rejected count");
      for (std::size_t i = 0; i < bad.size(); ++i)
        Require(bad.at(i).at("symbol") == "invalid" + to_string(i) && bad.at(i).at("refused") == refusals[i],
                "expected " + refusals[i] + " for " + bad.at(i).dump());
    }
    const auto folder = feature + "-ordered-" + order;
    const auto rows = Export(tools, object, folder, 0, profile);
    Require(rows.size() == cases.size(), folder + " accepted count");
    const auto expected = Prepare(cases, big);
    Host(tools, state, feature, folder, cases, rows, big);
    const auto available = CompareGuest(feature, cases, big, expected);
    Record(tools, feature, big, rows, off, available);
  }
  std::cout << feature << " host checks: " << cases.size() << " per byte order\n";
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc == 2 && string(argv[1]) == "--versions") return Versions();
  Require(argc == 3, "usage: native_ordered_memory_test abcd host_cxx | --versions");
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
  const auto state = Read(native / "memory_state.inc");
  OrderedChecks(tools, state, "rcpc3", "arm64+rcpc2", Rcpc3());
  OrderedChecks(tools, state, "lscp", "arm64+rcpc3", Lscp());
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

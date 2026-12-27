// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "unprivileged_guest.h"

#include <cstdlib>
#include <set>

namespace {
using namespace unprivileged;

Cases Transfers() {
  Cases cases;
  constexpr const char* addresses[]{"[x3,#32]", "[x3],#32", "[x3,#32]", "[x3,#32]!"};
  for (unsigned load : {0u, 1u}) {
    const string prefix = load ? "ld" : "st";
    const string call = load ? "load_unprivileged" : "store_unprivileged";
    for (unsigned vector : {0u, 1u}) {
      const string reg = vector ? "q" : "x";
      for (unsigned mode = 0; mode < 4; ++mode) {
        const auto name = prefix + (mode ? "tp" : "tnp");
        const auto word = 0xe8000460u | (vector << 26) | (mode << 23) | (load << 22) | ((4u >> vector) << 15);
        cases.push_back({word, name + " " + reg + "0," + reg + "1," + addresses[mode],
                         call + "_pair" + (mode ? "" : "_non_temporal"), 64u << vector,
                         mode == 1 ? 64u : 96u, mode & 1 ? 96u : 64u,
                         load ? "" : vector ? "10,11,12,13" : "1,2",
                         load ? (vector ? Result::vector : Result::pair) : Result::none});
      }
    }
    for (unsigned wide : {0u, 1u}) {
      const string reg = wide ? "x" : "w";
      for (unsigned ordered : {0u, 1u}) {
        const auto name = prefix + (ordered ? (load ? "a" : "l") : "") + "txr";
        const auto word = 0x89007c60u | (wide << 30) | (load << 22) | ((load ? 31u : 2u) << 16) | (ordered << 15);
        const auto callback = call + "_exclusive" + (ordered ? (load ? "_acquire" : "_release") : "");
        cases.push_back({word, name + (load ? " " : " w2,") + reg + "0,[x3]", callback, 32u << wide,
                         64, 64, load ? "" : "1", load ? Result::scalar : Result::status});
      }
    }
  }
  constexpr const char* suffix[]{"", "l", "a", "al"};
  constexpr const char* ordering[]{"", "_release", "_acquire", "_acquire_release"};
  struct Operation { unsigned action; const char* mnemonic; unsigned tag; };
  constexpr Operation operations[]{{0, "ldtadd", 1}, {1, "ldtclr", 2}, {3, "ldtset", 3}, {8, "swpt", 4}};
  for (unsigned mode = 0; mode < 4; ++mode) {
    const string order = ordering[mode];
    for (unsigned pair : {0u, 1u}) {
      const auto word = 0x49807c82u | ((1u - pair) << 31) | ((mode >> 1) << 22) | ((mode & 1) << 15);
      const auto name = string(pair ? "casp" : "cas") + suffix[mode] + "t";
      cases.push_back({word, name + (pair ? " x0,x1,x2,x3" : " x0,x2") + ",[x4]",
                       string(pair ? "atomic_unprivileged_pair" : "atomic_unprivileged") + order,
                       64, 64, 64, pair ? "5,3,64,1,2" : "5,3,1", pair ? Result::pair : Result::scalar});
    }
    for (unsigned wide : {0u, 1u}) {
      const string reg = wide ? "x" : "w";
      for (const auto& [action, name, tag] : operations) {
        const auto word = 0x19210460u | (wide << 30) | (mode << 22) | (action << 12);
        cases.push_back({word, string(name) + suffix[mode] + " " + reg + "1," + reg + "0,[x3]",
                         "atomic_unprivileged" + order, 32u << wide, 64, 64, to_string(tag) + ",2", Result::scalar});
      }
    }
  }
  std::set<std::uint32_t> words;
  for (const auto& transfer : cases) Require(words.insert(transfer.word).second, transfer.assembly);
  Require(words.size() == 64, "LSUI inventory");
  return cases;
}

void CheckAssembler(const Cases& cases) {
  const string assembler = "aarch64-linux-gnu-as", arch = "-march=armv9.6-a+lsui";
  Write("empty.s", ".text\n");
  const auto support = cli_fixture::RunCombined({assembler, arch, "empty.s", "-o", "empty.o"});
  if (support.status) {
    std::cout << arch << " assembler cross-check unavailable: " << support.output << '\n';
    return;
  }
  string program = ".text\n";
  for (const auto& transfer : cases) program += transfer.assembly + "\n";
  Write("cross.s", program);
  RunChecked({assembler, arch, "cross.s", "-o", "cross.o"});
  const auto bytes = Text("cross.o");
  Require(bytes.size() == 4 * cases.size(), "LSUI mnemonic assembly length");
  for (std::size_t i = 0; i < cases.size(); ++i)
    Require(Word(bytes, 4 * i) == cases[i].word, cases[i].assembly + " encoding mismatch");
}

void Compile(const Tools& tools, const string& name, const string& executable) {
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-I", tools.include, "-c", name + ".cc", "-o", executable + ".o"});
  RunChecked({tools.compiler, executable + ".o", "-o", executable});
}

string Expected(Result result) {
  switch (result) {
    case Result::scalar: return "21,2,3";
    case Result::pair: return "21,22,3";
    case Result::status: return "1,2,21";
    default: return "1,2,3";
  }
}

void CheckCallbacks(const Tools& tools, const Cases& cases, const Json& rows, const string& order,
                    const string& sources) {
  string code = R"cpp(
#ifdef NDEBUG
#error LSUI callback checks require assertions
#endif

#include <array>
#include <cassert>
#include <cstdint>
#include <vector>
#include "abcd/native/vector.h"
using u32 = std::uint32_t;
using u64 = unsigned long long;
using Pair = std::array<u64,2>;
enum class AtomicAction { Add=1, Clear, Set, Exchange, CompareExchange };
struct RegisterState {
    u64 x0=1, x1=2, x2=3, x3=64, x4=64;
    std::array<Pair,32> vectors{{{10,11},{12,13}}};
    std::vector<u64> seen;
    bool deny=false;
    void record(Pair v) { record(v[0]); record(v[1]); }
    template<class T> void record(T v) { seen.push_back(u64(v)); }
)cpp";
  std::set<string> methods;
  std::ostringstream checks;
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& t = cases[i];
    const auto name = t.callback + "_" + order;
    if (methods.insert(name).second) {
      code += "template<unsigned bits, class... Args> auto " + name +
              "(Args... args) { record(bits); (record(args), ...); if(deny) throw 1;\n";
      if (t.callback.find("_pair") != string::npos)
        code += "if constexpr(bits==128) return std::array<Pair,2>{{{21,22},{23,24}}}; else return Pair{21,22};";
      else
        code += "return 21ull;";
      code += "}\n";
    }
    checks << "check(" << rows.at(i).at("id").get<string>() << ",{" << t.bits << ',' << t.address << ',';
    if (!t.inputs.empty()) checks << t.inputs << ',';
    checks << "0,1}," << t.base << ',' << Expected(t.result) << ',' << (t.result == Result::vector) << ");\n";
  }
  code += R"cpp(
};
void check(void (*run)(RegisterState&), std::vector<u64> args, u64 base,
           u64 first, u64 second, u64 status, bool vector) {
    for(bool deny : {true,false}) {
        RegisterState s, expected;
        s.deny=deny;
        try { run(s); assert(!deny); } catch(int e) { assert(deny && e==1); }
        assert(s.seen==args);
        if(!deny) {
            expected.x0=first; expected.x1=second; expected.x2=status; expected.x3=base;
            if(vector) { expected.vectors[0]={21,22}; expected.vectors[1]={23,24}; }
        }
        assert(s.x0==expected.x0 && s.x1==expected.x1 && s.x2==expected.x2 &&
               s.x3==expected.x3 && s.x4==expected.x4 && s.vectors==expected.vectors);
    }
}
)cpp";
  Write("lsui.cc", code + sources + "\nint main(){\n" + checks.str() + "}\n");
  Compile(tools, "lsui", "lsui-host");
  RunChecked({"./lsui-host"});
}

string Method(const string& name, const string& order) {
  const auto start = "template<unsigned bits> auto " + name + "_" + order + "(u64 a,";
  const auto method = [&](const string& params, const string& body) {
    return start + params + "bool,bool){ authorize(); " + body + " }\n";
  };
  if (name.starts_with("atomic")) {
    if (name.find("_pair") != string::npos)
      return method("AtomicAction op,u64 x,u64 y,u64 v,u64 w,", R"cpp(
        assert(op==AtomicAction::CompareExchange);
        Pair old{read<bits>(a),read<bits>(a+8)};
        if(old==Pair{v,w}) {write<bits>(a,x); write<bits>(a+8,y);}
        return old;)cpp");
    return method("AtomicAction op,u64 x,u64 v,", "return modify<bits>(a,op,x,v);") +
           method("AtomicAction op,u64 x,", "return modify<bits>(a,op,x);");
  }
  if (name.find("exclusive") != string::npos) {
    if (name.starts_with("load")) return method("", "return read<bits>(a);");
    return method("u64 x,", "if(reserved) write<bits>(a,x); return unsigned(!reserved);");
  }
  if (name.starts_with("load")) return method("", "return std::array{read<bits>(a),read<bits>(a+bits/8)};");
  return method("auto x,auto y,", "write<bits>(a,x); write<bits>(a+bits/8,y);");
}

void BuildAccessible(const Tools& tools, const Cases& cases, const Json& rows, bool big, const string& sources) {
  string code = "constexpr bool big=" + to_string(big) + ";\n";
  code += R"cpp(
#ifdef NDEBUG
#error LSUI differential checks require assertions
#endif
#include <cassert>
#include <cstdio>
#include <cstdint>
#include <array>
#include "abcd/native/vector.h"
#include "abcd/arm64/access_context.h"
using namespace abcd::arm64;
using u64 = unsigned long long;
using u32 = std::uint32_t;
using Pair = std::array<u64,2>;
enum class AtomicAction { Add, Clear, Set, Exchange, CompareExchange };
struct RegisterState {
    u64 x0, x1, x2, x3, x4=0;
    std::array<Pair,32> vectors{};
    u64 memory[8];
    bool reserved;
    AccessContext context{};
    bool privileged_only=false;
    unsigned requests=0;
    struct Denied {};
    void authorize() {
        ++requests;
        assert(requests==1);
        const auto selected=context.ResolveDataPrivilege(true);
        if ((selected==DataPrivilege::kPrivileged)!=privileged_only) throw Denied{};
    }
    Pair lanes(Pair p) const { return big ? Pair{p[1],p[0]} : p; }
    template<unsigned bits> auto read(u64 a) {
        assert(a%8==0 && a+bits/8<=64);
        const auto i=a/8;
        if constexpr(bits==128) return lanes({memory[i],memory[i+1]});
        else if constexpr(bits==32) return u64(u32(memory[i]>>(big?32:0)));
        else return memory[i];
    }
    template<unsigned bits, class T> void write(u64 a,T value) {
        assert(a%8==0 && a+bits/8<=64);
        const auto i=a/8;
        if constexpr(bits==128) {
            auto p=lanes(value);
            memory[i]=p[0]; memory[i+1]=p[1];
        } else if constexpr(bits==32) {
            const unsigned shift=big?32:0;
            memory[i]=(memory[i]&~(0xffffffffull<<shift))|(u64(u32(value))<<shift);
        } else memory[i]=value;
    }
    template<unsigned bits> auto modify(u64 a,AtomicAction op,u64 v,u64 expected=0) {
        const auto old=read<bits>(a);
        switch(op) {
            case AtomicAction::Add: write<bits>(a,old+v); break;
            case AtomicAction::Clear: write<bits>(a,old&~v); break;
            case AtomicAction::Set: write<bits>(a,old|v); break;
            case AtomicAction::Exchange: write<bits>(a,v); break;
            case AtomicAction::CompareExchange: if(old==expected) write<bits>(a,v); break;
        }
        return old;
    }
)cpp";
  std::set<string> names;
  for (const auto& transfer : cases) names.insert(transfer.callback);
  for (const auto& name : names) code += Method(name, big ? "be" : "le");
  code += "};\n" + sources + "\nint main(){ using F=void(*)(RegisterState&); F runs[]={";
  for (const auto& row : rows) code += row.at("id").get<string>() + ",";
  code += R"cpp(};
    assert(std::freopen("accessible.bin","rb",stdin));
    unsigned char expected_privilege[128];
    assert(std::fread(expected_privilege,1,128,stdin)==128);
    for(auto run:runs) for(int i=0;i<4;++i) {
        u64 v[16];
        assert(std::fread(v,8,16,stdin)==16);
        RegisterState s{v[0],v[1],v[2],v[3]};
        s.vectors[0]=s.lanes({v[4],v[5]}); s.vectors[1]=s.lanes({v[6],v[7]});
        for(unsigned j=0;j<8;++j) s.memory[j]=v[8+j];
        s.reserved=i&1;
        u64 expected[16];
        assert(std::fread(expected,8,16,stdin)==16);
        for(unsigned j=0;j<128;++j) for(bool privileged:{false,true}) {
            auto trial=s;
            trial.context={ExceptionLevel((j>>3)&3),std::uint8_t(j&3),bool(j&4),
                           bool(j&32),bool(j&64)};
            trial.privileged_only=privileged;
            const bool allowed=expected_privilege[j]==privileged;
            try { run(trial); assert(allowed); }
            catch(RegisterState::Denied&) { assert(!allowed); }
            const auto* ref=allowed ? expected : v;
            assert(trial.requests==1 && trial.x0==ref[0] && trial.x1==ref[1] &&
                   trial.x2==ref[2] && trial.x3==ref[3] && trial.x4==0);
            for(unsigned k=0;k<4;++k) assert(trial.lanes(trial.vectors[k/2])[k%2]==ref[4+k]);
            for(unsigned k=0;k<8;++k) assert(trial.memory[k]==ref[k+8]);
        }
        run(s);
        assert(s.requests==1 && s.x4==0);
        v[0]=s.x0; v[1]=s.x1; v[2]=s.x2; v[3]=s.x3;
        for(unsigned j=0;j<4;++j) v[4+j]=s.lanes(s.vectors[j/2])[j%2];
        for(unsigned j=0;j<8;++j) v[8+j]=s.memory[j];
        assert(std::fwrite(v,8,16,stdout)==16);
    }
}
)cpp";
  Write("accessible.cc", code);
  Compile(tools, "accessible", "accessible");
}

// The EL0..EL3 rows select privileged permissions by effective NV bits and host state.
string AccessTable() {
  constexpr unsigned normal[]{0x00, 0x88, 0x0f, 0xff};
  constexpr unsigned forced[]{0x00, 0xff, 0xff, 0xff};
  string table;
  for (unsigned controls = 0; controls < 4; ++controls)
    for (unsigned level = 0; level < 4; ++level)
      for (unsigned context = 0; context < 8; ++context)
        table += static_cast<char>(((controls == 3 ? forced : normal)[level] >> context) & 1);
  Require(table.size() == 128, "LSUI access table");
  return table;
}

void CompareAccessible(const Cases& cases, bool big, const string& guest) {
  auto data = AccessTable();
  string expected;
  for (const auto& transfer : cases) {
    for (unsigned i = 0; i < variants; ++i) {
      const auto input = Input(transfer.assembly, i);
      const auto model = Model(transfer.assembly, input, i & 1, big);
      for (const auto value : model) {
        Value observed = 0;
        for (unsigned j = 0; j < 8; ++j) {
          const auto byte = static_cast<unsigned char>(guest.at(expected.size() + j));
          observed |= Value{byte} << (8 * (big ? 7 - j : j));
        }
        if (value != observed)
          throw std::runtime_error(Emulator(big) + " " + transfer.assembly + " input " + to_string(i) +
                                   " word " + to_string(expected.size() / 8 % 16) + " model " +
                                   to_string(value) + " guest " + to_string(observed));
        expected.append(reinterpret_cast<const char*>(&observed), 8);
      }
      for (const auto* record : {&input, &model})
        data.append(reinterpret_cast<const char*>(record->data()), 128);
    }
  }
  Require(expected.size() == guest.size(), "LSUI observation length");
  Write("accessible.bin", data);
  const auto host = Capture({"./accessible"}, expected.size());
  if (host != expected) {
    const auto pos = std::mismatch(host.begin(), host.end(), expected.begin()).first - host.begin();
    const auto index = static_cast<std::size_t>(pos) / 128;
    throw std::runtime_error(Emulator(big) + " " + cases.at(index / variants).assembly + " input " +
                             to_string(index % variants) + " host mismatch at byte " + to_string(pos % 128));
  }
}

void Record(const Tools& tools, bool big, const Json& rows, const Json& baseline, const Availability& available) {
  if (tools.evidence.empty()) return;
  const string order = big ? "be" : "le";
  Require(Read("lsui.o").at(5) == (big ? 2 : 1), "LSUI object byte order");
  // Obtain the witness words from assembler symbols, independently of exported offsets.
  const auto text = Text("lsui.o");
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", "lsui.o"}));
  std::map<string, std::size_t> offsets;
  for (string line; std::getline(symbols, line);) {
    std::istringstream fields(line);
    string type, name;
    std::size_t start, size;
    if (!(fields >> std::hex >> start >> size >> type >> name) || type != "T") continue;
    Require(size == 8 && start <= text.size() && size <= text.size() - start &&
            offsets.emplace(name, start).second, "invalid text symbol " + line);
  }
  Json callbacks = Json::array(), models = Json::array(), sequences = Json::array(), guests = Json::array();
  const auto runtime = Runtime(Version(big), {"x0", "x1", "x2", "x3", "x4", "v0", "v1", "memory64"});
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
    item["executions"] = variants * 128 * 2;
    item["oracle"] = "integer_model";
    models.push_back(item);
    item["executions"] = variants;
    item["oracle"] = "qemu_sequence";
    item["native_available"] = available.at(word);
    sequences.push_back(item);
    if (available.at(word)) {
      item["oracle"] = "qemu";
      item["runtime"] = runtime;
      guests.push_back(item);
    }
  }
  Require(!rows.empty() && offsets.empty() && remaining.empty(), "incomplete LSUI evidence");
  auto publish = [&](const string& stem, const Json& records) {
    cli_fixture::WriteEvidenceFile(tools.evidence / (stem + "." + order + ".json"), records.dump());
  };
  publish("lsui.o", callbacks);
  publish("accessible", sequences);
  if (!guests.empty()) publish("lsui_guest", guests);
  publish("privilege", models);
}

void Verify(const Tools& tools, const Cases& cases, bool big) {
  cli_fixture::Workspace workspace;
  if (!big) CheckAssembler(cases);
  const string order = big ? "be" : "le", folder = "enabled-" + order;
  string program;
  for (std::size_t i = 0; i < cases.size(); ++i) {
    std::ostringstream body;
    body << ".inst 0x" << std::hex << cases[i].word << "\nret";
    program += Function(Name(i), body.str());
  }
  Assemble("lsui", program, big);
  const auto off = Export(tools, "lsui.o", "disabled-" + order, 3, "arm64+lse128");
  Require(off.size() == cases.size(), "LSUI disabled count");
  for (const auto& row : off) Require(row.at("refused") == "requires_lsui", row.dump());
  const auto rows = Export(tools, "lsui.o", folder, 0, "arm64+lsui");
  Require(rows.size() == cases.size(), "LSUI enabled count");
  string sources;
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& t = cases[i];
    const auto& row = rows.at(i);
    Require(row.at("symbol") == Name(i), "expected " + Name(i));
    const auto text = Source(folder, row);
    const auto target = "s." + t.callback + "_" + order + "<" + to_string(t.bits) + ">(";
    const auto pos = text.find(target);
    Require(pos != string::npos && text.find(target, pos + 1) == string::npos, t.assembly + "\n" + text);
    sources += "\n" + text;
  }
  CheckCallbacks(tools, cases, rows, order, sources);
  Availability available;
  const auto guest = Guest(cases, big, available);
  BuildAccessible(tools, cases, rows, big, sources);
  CompareAccessible(cases, big, guest);
  Record(tools, big, rows, off, available);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_unprivileged_execution_test abcd host_cxx");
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
  const auto cases = Transfers();
  for (bool big : {false, true}) Verify(tools, cases, big);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

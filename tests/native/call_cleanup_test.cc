// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <algorithm>
#include <array>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Function;
using floating_guest::Source;
using floating_guest::Tools;
using Json = nlohmann::json;
using std::string;
using std::string_view;
using std::to_string;

string Replace(string text, string_view from, string_view to, bool first_only = false) {
  auto pos = text.find(from);
  Require(pos != string::npos, "missing fixture fragment: " + string(from));
  do {
    text.replace(pos, from.size(), to);
    if (first_only) break;
    pos = text.find(from, pos + to.size());
  } while (pos != string::npos);
  return text;
}

std::size_t Count(string_view text, string_view token) {
  std::size_t count = 0;
  for (auto pos = text.find(token); pos != string_view::npos; pos = text.find(token, pos + token.size()))
    ++count;
  return count;
}

const string program = R"asm(.text
.global _start
.type _start,%function
_start:
.cfi_startproc
.cfi_personality 0x1b,__gxx_personality_v0
.cfi_lsda 0x1b,.Ltable
str x30,[sp,#-16]!
.cfi_def_cfa_offset 16
.cfi_offset 30,-16
bl worker
ldr x30,[sp],#16
ret
.Lcleanup:
add x2,x0,x1
str x2,[sp,#8]
bl _Unwind_Resume
.cfi_endproc
.size _start,.-_start
.type worker,%function
worker:
ldr x0,[x0]
ret
.size worker,.-worker
.type __gxx_personality_v0,%function
__gxx_personality_v0:
ret
.size __gxx_personality_v0,.-__gxx_personality_v0
.type _Unwind_Resume,%function
_Unwind_Resume:
ret
.size _Unwind_Resume,.-_Unwind_Resume
.section .gcc_except_table,"a",%progbits
.Ltable:
.byte 255,255,1,4,4,4,16,0
)asm";

// The host installs phase-two context. The ELF runtime symbols serve only as anchors.
const string host = R"cpp(
#include <cassert>
using u64 = unsigned long long;
using u32 = unsigned;
struct Fault {};
struct WrongBinding {};
struct RegisterState {
    struct Unwind { u64 object,selector; };
    u64 bias=0;
    u64 function_address(unsigned id) const { assert(id==0); return START; }
    u64 x0=64,x1=0,x2=0,x3=0,x4=0,x19=99,x29=88,x30=55,sp=128,slot=0,fp_slot=0;
    unsigned mode=0,step=0,saves=0;
    u64 saved=0;
    bool z=false;
    const Unwind* original=nullptr;
    template<unsigned bits> void store_le(u64 address,u64 value,bool stack,bool tag) {
        assert(bits==64);
        if (step==2 && FP && EXPECTED==88) assert(!stack && tag && address==120);
        else assert(stack);
        if (!step) {
            assert(address==(FP ? 96 : 112) && tag && value==55);
            slot=value;
            step=1;
        } else if (FP && step==1) {
            assert(address==104 && value==88 && !tag);
            fp_slot=value;
        } else {
            assert(step==2 && address==120 && tag==bool(INDEXED || !stack));
            if (SAVES && !saves) {
                assert(value==(SAVE_OBJECT ? original->object : 99));
                saved=value;
                ++saves;
                return;
            }
            assert(value==EXPECTED && saves==SAVES && hints==HINT_COUNT);
            if(mode==4) throw Fault{};
            step=3;
        }
    }
    struct Pair {
        u64 values[2];
        u64 operator[](unsigned i) const { assert(i<2); return values[i]; }
    };
    template<unsigned bits> Pair load_pair_le(u64 address,bool stack,bool tag) {
        assert(bits==64 && stack && !tag && address==112 && step==2 && saves==1);
        return {{slot,saved}};
    }
    template<unsigned bits> u64 load_le(u64 address,bool stack,bool tag) {
        if (step==2 && !stack) {
            assert(bits==64 && FP && address==104 && tag);
            return fp_slot;
        }
        if (step==2 && stack) {
            assert(bits==64 && !FP && tag==bool(READ_INDEXED));
            if (saves) { assert(address==120); return saved; }
            assert(address==112);
            return slot;
        }
        assert(bits==64 && (tag || (FP && stack && address==104)) && step==1);
        if(stack) {
            if (FP && address==104) return fp_slot;
            assert(address==(FP ? 96 : 112));
            return slot;
        }
        if (SECOND && x30==START+8 && (mode==0 || mode==5)) {
            assert(address==64);
            return 64;
        }
        assert(address==64 && x30==START+(SECOND && (mode==0 || mode==5) ? 12 : (FP ? 16 : 8)));
        if(mode==2) throw Fault{};
        if(mode) throw Unwind{101,mode==5 ? 0ull : 3ull};
        return 77;
    }
    unsigned hints=0;
    void prefetch(u64 address, unsigned code) {
        assert(step==2 && address==START+16 && code==0 && hints==0);
        ++hints;
    }
    void consumption_of_speculative_data_barrier() {
        assert(step==2 && hints==0 && z);
        ++hints;
    }
    void data_gathering_hint() {
        assert(step==2 && hints==1 && z);
        ++hints;
    }
    void yield_hint() { assert(step==2 && hints==2 && z); ++hints; }
    void send_event() { assert(step==2 && hints==3 && z); ++hints; }
    void send_local_event() { assert(step==2 && hints==4 && z); ++hints; }
    void enter_cleanup(const Unwind& token,u64 landing,u64 destination) {
        assert(step==1 && sp==(FP ? 96 : 112) && destination==RESUME);
        assert(!FP || (x29==112 && fp_slot==88));
        assert(landing==START+(SECOND ? (mode==5 ? SECOND : 20) : (FP ? 28 : 16)));
        if(mode==3) throw WrongBinding{};
        original=&token;
        step=2;
    }
    void prepare_resume(const Unwind& token,u64 destination) {
        assert(step==3 && &token==original && x0==101 && x1==token.selector && x2==EXPECTED);
        assert(x30==START+LINK && destination==RESUME && slot==55 && sp==(FP ? 96 : 112));
        step=4;
    }
};
void sub_flags(RegisterState& s,u64 left,u64 right) { s.z=left==right; }
)cpp";
const string driver = R"cpp(
int main() {
  for (u64 bias : BIASES) {
    for (unsigned mode=0;mode<MODES;++mode) {
        RegisterState state;
        state.bias=bias;
        state.mode=mode;
        try {
            function_0(state);
            assert(mode==0 && state.step==1 && state.sp==128 && state.x30==55 && state.x29==88 && state.x0==77);
        } catch(const RegisterState::Unwind& ex) {
            assert((mode==1 || mode==5) && state.step==4 && state.original==&ex);
        } catch(const Fault&) {
            assert((mode==2 && state.step==1) || (mode==4 && state.step==2));
        } catch(const WrongBinding&) {
            assert(mode==3 && state.step==1);
        }
    }
  }
}
)cpp";

constexpr auto cleanup = "unmodeled_exception_cleanup";
constexpr auto handler = "unmodeled_exception_handler";
constexpr auto normal = "(mode==5 ? 101ull : 104ull)";
constexpr auto alternate = "(mode==5 ? 109ull : 104ull)";
constexpr auto operation = "add x2,x0,x1";
constexpr auto store = "str x2,[sp,#8]";
constexpr auto table = "255,255,1,4,4,4,16,0";

struct Result {
  Json rows;
  string code;
  const Json& Root() const { return rows.at(0); }
};

struct Execution {
  string link;
  unsigned modes = 6;
  string expected = alternate;
  unsigned second = 0;
  unsigned saves = 0;
  bool frame_pointer = false;
  bool indexed = false;
  bool read_indexed = false;
  unsigned hints = 0;
  bool saved_object = false;
  bool rebased = false;
};

struct Input {
  string name, operations;
};

struct Change {
  string name, before, after;
};

struct Suite {
  const Tools& tools;
  bool big;
  unsigned outcomes = 0, refusals = 0, exports = 0;

  Result Export(const string& name, const string& source, const char* failure = nullptr,
                unsigned offset = 4, const string& profile = {}, bool shared = false) {
    const string path = (big ? "resume-be-" : "resume-le-") + name;
    floating_guest::Write("pad.S", source);
    RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
                "-c", "pad.S", "-o", "pad.o"});
    std::vector<string> link{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "--eh-frame-hdr"};
    if (shared) link.push_back("-shared");
    link.insert(link.end(), {"-o", path, "pad.o"});
    RunChecked(link);
    Result result{floating_guest::Export(tools, path, path + "-out", failure ? 3 : 0, profile), {}};
    ++exports;
    const auto& root = result.Root();
    const auto expected = failure ? Json(failure) : Json(nullptr);
    Require(root.at("symbol") == "_start" && root.value("refused", Json(nullptr)) == expected,
            path + ": expected " + expected.dump() + ", got " + result.rows.dump());
    if (failure) {
      Require(!root.contains("source") && root.at("byte_offset") == offset, path + ": " + root.dump());
      ++refusals;
    } else {
      for (std::size_t i = 0; i < result.rows.size(); ++i) {
        if (i) result.code += '\n';
        result.code += Source(path + "-out", result.rows.at(i));
      }
    }
    return result;
  }

  void Execute(const Result& result, const Execution& run) {
    auto source = big ? Replace(host, "_le(", "_be(") : host;
    auto address = [&](const Json& row) { return "(bias+" + row.at("va").dump() + "ull)"; };
    source = Replace(source, "START", address(result.Root()));
    source = Replace(source, "RESUME", address(result.rows.at(3)));
    source = Replace(source, "EXPECTED", run.expected);
    source = Replace(source, "LINK", run.link);
    source = Replace(source, "SECOND", to_string(run.second));
    source = Replace(source, "SAVES", to_string(run.saves));
    source = Replace(source, "SAVE_OBJECT", to_string(run.saved_object));
    source = Replace(source, "FP", to_string(run.frame_pointer));
    source = Replace(source, "HINT_COUNT", to_string(run.hints));
    source = Replace(source, "READ_INDEXED", to_string(run.read_indexed));
    source = Replace(source, "INDEXED", to_string(run.indexed));
    auto main = Replace(driver, "MODES", to_string(run.modes));
    main = Replace(main, "BIASES", run.rebased ? "{0x10000ull,0x123400000000ull}" : "{0ull}");
    floating_guest::Write("pad.cc", "#include <initializer_list>\n" + source + result.code + main);
    RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-UNDEBUG", "-c", "pad.cc", "-o", "pad-host.o"});
    RunChecked({tools.compiler, "pad-host.o", "-o", "pad-host"});
    RunChecked({"./pad-host"});
    outcomes += run.modes * (run.rebased ? 2 : 1);
  }

  void Run();
  void Actions(const string& body);
  void Frames();
  void VectorFrames();
  void Slots();
  void Shared(const string& shared);
  void Control();
};

void Suite::Run() {
  const auto loaded = Export("loaded", program, nullptr, 4, {}, true);
  Require(loaded.Root().at("cleanup_calls") == 1 && loaded.Root().at("unwind_contract") == "phase2_resume_v1",
          loaded.rows.dump());
  Execute(loaded, {.link = "28", .modes = 5, .rebased = true});
  const auto literal = Export("loaded_literal", Replace(program, "str x2,[sp,#8]",
      "prfm pldl1keep,.Lcleanup\nstr x2,[sp,#8]"), nullptr, 4, {}, true);
  Execute(literal, {.link = "32", .modes = 5, .hints = 1, .rebased = true});
  Export("loaded_bad_frame", Replace(program, ".cfi_offset 30,-16", ".cfi_offset 30,-8"),
         "unverified_unwind_frame", 4, {}, true);
  Export("loaded_wrong_resume", Replace(program, "bl _Unwind_Resume", "bl worker"), cleanup, 4, {}, true);
  Export("loaded_interposable", Replace(program, ".type _Unwind_Resume",
      ".global _Unwind_Resume\n.type _Unwind_Resume"), cleanup, 4, {}, true);
  VectorFrames();
  const auto simple = Export("simple", program);
  Require(simple.Root().at("instructions") == 7 && simple.Root().at("cleanup_calls") == 1 &&
              simple.Root().at("unwind_contract") == "phase2_resume_v1", simple.rows.dump());
  for (std::size_t i = 1; i < simple.rows.size(); ++i)
    Require(!simple.rows.at(i).contains("unwind_contract"), simple.rows.dump());
  const auto shared = Replace(Replace(program, "bl worker", "bl worker\nbl worker"), "4,4,16,0", "4,8,20,0");
  const auto both = Export("shared", shared);
  Require(both.Root().at("instructions") == 8 && both.Root().at("cleanup_calls") == 2, both.rows.dump());
  Require(Count(both.code, "s.enter_cleanup(") == 1 && Count(both.code, "throw;") == 1 &&
              Count(both.code, "catch (const RegisterState::Unwind&") == 2, both.code);
  Execute(simple, {"28", 5});

  const auto compare_sp = Replace(program, operation,
      "cmp sp,#112\nb.eq 1f\nmov x2,#99\nb 2f\n1: mov x2,#104\n2:");
  Execute(Export("stack_compare", compare_sp), {.link = "44", .expected = "104ull"});
  const auto hints = Export("landing_hints", Replace(compare_sp, "b.eq 1f",
      "hint #20\nhint #6\nyield\nsev\nsevl\nb.eq 1f"));
  for (const string method : {"consumption_of_speculative_data_barrier", "data_gathering_hint",
                              "yield_hint", "send_event", "send_local_event"})
    Require(Count(hints.code, "s." + method + "();") == 1, hints.code);
  Execute(hints, {.link = "64", .expected = "104ull", .hints = 5});
  Export("stack_unknown_rhs", Replace(compare_sp, "cmp sp,#112", "cmp sp,x9"), cleanup);

  const auto compare = ".arch armv9.6-a\n" + Replace(program, operation,
      "cbeq x1,xzr,1f\nmov x2,#104\nb 2f\n1: mov x2,#109\n2:");
  Execute(Export("compare_branch", compare, nullptr, 4, "arm64+cmpbr"), {"40"});
  Export("compare_missing_left", Replace(compare, "x1,xzr", "x9,xzr"), cleanup, 4, "arm64+cmpbr");
  Export("compare_missing_right", Replace(compare, "x1,xzr", "x1,x9"), cleanup, 4, "arm64+cmpbr");
  Actions(simple.code);
  Frames();
  Slots();
  Shared(shared);
  Control();
  std::cout << (big ? "resume-be" : "resume-le") << ": " << exports << " exports, " << outcomes
            << " host outcomes, " << refusals << " refusals\n";
}

// Links are signed offsets from their own field. Type entries grow backwards.
string Action(const std::vector<unsigned>& actions, const std::vector<unsigned>& sites = {4, 4, 16, 1},
              unsigned slots = 0, unsigned encoding = 0x9b) {
  std::vector<unsigned> payload{1, static_cast<unsigned>(sites.size())};
  payload.insert(payload.end(), sites.begin(), sites.end());
  payload.insert(payload.end(), actions.begin(), actions.end());
  payload.insert(payload.end(), slots, 0);
  string header = "255,255";
  if (slots) {
    Require(payload.size() < 128, "oversized type table");
    header = "255," + to_string(encoding) + "," + to_string(payload.size());
  }
  for (auto byte : payload) header += "," + to_string(byte);
  return Replace(program, table, header);
}

void Suite::Actions(const string& body) {
  const auto clean = Export("linked_cleanup", Action({0, 1, 0, 0}));
  Require(clean.code == body, clean.code);
  Execute(clean, {"28", 5});
  Require(Export("cached_suffix", Action({1, 1, 0, 0}, {0, 4, 16, 1, 4, 4, 16, 3}, 4)).code == body,
          "cached handler suffix changed cleanup");
  Require(Export("reverse_chain", Action({0, 0, 0, 125}, {4, 4, 16, 3})).code == body,
          "reverse action chain changed cleanup");
  const auto matched = Action({0, 1, 1, 0}, {4, 4, 16, 1}, 4);
  const auto mixed = Export("mixed_handler", matched, handler);
  Require(mixed.Root().at("landing_offset") == 16 && mixed.Root().at("unconditional_selector") == 1,
          mixed.rows.dump());
  const auto& view = mixed.Root().at("reading");
  const auto& route = view.at("calls").at(0).at("table_exception_route");
  Require(route.at("first_action") == "cleanup" && route.at("action_scope") == "handler_chain" &&
          !mixed.Root().contains("open_adapter") && !mixed.Root().contains("source"), mixed.rows.dump());
  const Json cleanup_action{{"kind", "cleanup"}, {"selector", 0}};
  const Json catch_all{{"kind", "catch_all"}, {"selector", 1}};
  Require(mixed.Root().at("exception_actions") == Json::array({cleanup_action, catch_all}), mixed.rows.dump());

  for (unsigned encoding : {0u, 0x1bu, 0x9bu}) {
    const unsigned width = encoding == 0 ? 8 : 4;
    const auto pointer = width == 8 ? ".xword worker" : ".word worker - .";
    const auto bytes = "255," + to_string(encoding) + "," + to_string(10 + 2 * width) +
                       ",1,4,4,4,16,1,1,1,2,0\n.zero " + to_string(width) + "\n" + pointer;
    const auto typed = Export("typed_" + to_string(encoding), Replace(program, table, bytes), handler);
    const bool indirect = encoding == 0x9b;
    const Json first{{"kind", indirect ? "type_slot" : "type"},
                     {indirect ? "slot_va" : "type_va", typed.rows.at(1).at("va")}, {"selector", 1}};
    const Json last{{"kind", "catch_all"}, {"selector", 2}};
    Require(!typed.Root().contains("unconditional_selector") &&
                typed.Root().at("exception_actions") == Json::array({first, last}), typed.rows.dump());
    const auto& reading = typed.Root().at("reading");
    const auto& boundary = reading.at("exception_boundary");
    const auto& nodes = boundary.at("actions");
    const auto& site = reading.at("calls").at(0).at("table_exception_route");
    Require(boundary.contains("verified_layout") && nodes.size() == 2 &&
            site.at("action_head") == nodes.at(1).at("id") &&
            nodes.at(1).at("next") == nodes.at(0).at("id") &&
            nodes.at(0).at("kind") == "catch_all" && !nodes.at(0).contains("next") &&
            nodes.at(1).at(indirect ? "slot_va" : "type_va") == typed.rows.at(1).at("va"),
            boundary.dump());
  }
  Export("handler_no_throw", Replace(matched, "ldr x0,[x0]", "add x0,x0,#1"));
  Export("handler_abs", Action({1, 0}, {4, 4, 16, 1}, 8, 0), handler);
  const auto back = Export("back_handler", Action({1, 0, 0, 125}, {4, 4, 16, 3}, 4, 0x1b), handler);
  const auto& actions = back.Root().at("exception_actions");
  Require(actions.size() == 2 && actions.at(0).at("kind") == "cleanup" && actions.at(1).at("kind") == "catch_all",
          back.rows.dump());
  const Input bad[]{
      {"cycle_action", Action({0, 1, 0, 125})},
      {"self_action", Action({0, 127})},
      {"past_action", Action({0, 1})},
      {"before_action", Action({0, 126})},
      {"inside_action", Action({0, 0, 0, 0}, {0, 4, 16, 1, 4, 4, 16, 2})},
      {"late_overlap", Action({0, 0, 0, 0}, {0, 4, 16, 2, 4, 4, 16, 1})},
      {"bad_signed", Action({128, 128, 128, 128, 128, 128, 128, 128, 128, 1, 0})},
      {"min_signed", Action({0, 128, 128, 128, 128, 128, 128, 128, 128, 128, 127})},
      {"negative_filter", Action({127, 0})},
      {"no_types", Action({1, 0})},
      {"short_types", Action({2, 0}, {4, 4, 16, 1}, 4)},
      {"late_types", Action({1, 0, 0, 0}, {0, 4, 16, 3, 4, 4, 16, 1}, 2)},
      {"no_pad", Action({0, 0}, {4, 4, 0, 1})},
  };
  for (const auto& input : bad) Export(input.name, input.operations, "unverified_exception_table");
}

void Suite::VectorFrames() {
  auto frame = Replace(program, "str x30,[sp,#-16]!", "str x30,[sp,#-32]!");
  frame = Replace(frame, ".cfi_def_cfa_offset 16\n.cfi_offset 30,-16",
                  ".cfi_def_cfa_offset 32\n.cfi_offset 30,-32\nstr d8,[sp,#8]\n"
                  ".cfi_offset 72,-24\nfmov d8,x0");
  frame = Replace(frame, "ldr x30,[sp],#16", "ldr d8,[sp,#8]\nldr x30,[sp],#32");
  frame = Replace(Replace(frame, store, "str x2,[sp,#24]"), "4,4,16,0", "12,4,28,0");
  for (unsigned reg : {8u, 15u}) {
    auto input = Replace(Replace(frame, "d8", "d" + to_string(reg)), "72,-24", to_string(64 + reg) + ",-24");
    const auto result = Export("vector_frame_" + to_string(reg), input);
    Require(result.Root().at("cleanup_calls") == 1, result.Root().dump());
    string state = R"cpp(
#include <array>
#include <cassert>
using u64 = unsigned long long;
struct RegisterState {
  struct Unwind {u64 object,selector;};
  std::array<u64,2> vectors[32]{};
  u64 x0=64,x1=0,x2=0,x30=55,sp=128,link=0,saved=0;
  bool fail=false, resumed=false;
  template<unsigned bits> void store_le(u64 at,u64 value,bool stack,bool){
    assert(bits==64 && stack && sp==(at==96 ? 128 : 96));
    if(at==96){assert(value==55);link=value;}
    else if(at==104){assert(value==987);saved=value;}
    else assert(at==120 && value==104 && fail);
  }
  template<unsigned bits> u64 load_le(u64 at,bool stack,bool){
    assert(bits==64);
    if(stack){assert(at==96 || at==104);return at==96?link:saved;}
    assert(at==64 && saved==987 && vectors[REG][0]==64);
    if(fail)throw Unwind{101,3};
    return 77;
  }
  void enter_cleanup(const Unwind&,u64 landing,u64){
    assert(landing==START+28 && link==55 && saved==987 && sp==96);
  }
  void prepare_resume(const Unwind&,u64){
    assert(x0==101 && x1==3 && x2==104 && saved==987 && sp==96);
    resumed=true;
  }
};
)cpp";
    string main = R"cpp(
int main(){
  for(bool fail:{false,true}){
    RegisterState s;
    s.vectors[REG]={987,654};
    s.fail=fail;
    try{
      function_0(s);
      assert(!fail && s.sp==128 && s.x30==55 && s.x0==77 && s.vectors[REG][0]==987);
    }catch(const RegisterState::Unwind&){
      assert(fail && s.resumed && s.saved==987);
    }
  }
}
)cpp";
    state = Replace(state, "START", result.Root().at("va").dump());
    if (big) state = Replace(state, "_le(", "_be(");
    floating_guest::Write("vector.cc", Replace(state + result.code + main, "REG", to_string(reg)));
    RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-UNDEBUG", "-c", "vector.cc", "-o", "vector.o"});
    RunChecked({tools.compiler, "vector.o", "-o", "vector-host"});
    RunChecked({"./vector-host"});
    outcomes += 2;
  }
  constexpr auto refused = "unverified_unwind_frame";
  Export("wrong_vector", Replace(frame, "72,-24", "73,-24"), refused, 12);
  Export("wrong_slot", Replace(frame, "72,-24", "72,-16"), refused, 12);
  Export("missing_vector", Replace(frame, ".cfi_offset 72,-24", ""), refused, 12);
  Export("wrong_bank", Replace(frame, "72,-24", "8,-24"), refused, 12);
  Export("internal_id", Replace(frame, "72,-24", "32,-24"), refused, 12);
  Export("volatile_low", Replace(frame, "72,-24", "71,-24"), refused, 12);
  Export("volatile_high", Replace(frame, "72,-24", "80,-24"), refused, 12);
  const auto overwrite = Replace(frame, "fmov d8,x0", "str x0,[sp,#8]");
  Export("overwritten_vector", Replace(overwrite, "ldr d8,[sp,#8]", "nop"), refused, 12);
}

void Suite::Frames() {
  const auto extended = Replace(program, ".cfi_offset 30,-16",
                                ".cfi_escape 5,30,2,5,72,1,6,72");
  Execute(Export("extended_save_restore", extended), {"28", 5});
  auto framed = Replace(program, "str x30,[sp,#-16]!", "str x30,[sp,#-32]!\nstr x29,[sp,#8]\nadd x29,sp,#16");
  framed = Replace(framed, ".cfi_def_cfa_offset 16\n.cfi_offset 30,-16",
                   ".cfi_def_cfa 29,16\n.cfi_offset 30,-32\n.cfi_offset 29,-24");
  framed = Replace(framed, "ldr x30,[sp],#16", "ldr x29,[sp,#8]\nldr x30,[sp],#32");
  framed = Replace(Replace(framed, store, "str x2,[sp,#24]"), "4,4,16,0", "12,4,28,0");
  Execute(Export("frame_pointer", framed), {.link = "40", .expected = normal, .frame_pointer = true});
  Export("constant", Replace(framed, "add x29,sp,#16", "mov x29,#112"), "unverified_unwind_frame", 12);
  Export("wrong_depth", Replace(framed, "add x29,sp,#16", "mov x29,sp"), "unverified_unwind_frame", 12);
  for (bool same : {true, false}) {
    const string other = same ? "add x29,sp,#16" : "mov x29,sp";
    auto joined = Replace(framed, "bl worker", "cbz x0,1f\n" + other + "\n1: bl worker");
    Export(same ? "same_origin" : "mixed_origin", Replace(joined, "12,4,28,0", "20,4,36,0"),
           same ? nullptr : "unverified_unwind_frame", 20);
  }
  Export("sealed_frame", Replace(Replace(framed, "bl worker", "adr x9,worker\nblr x9"), "12,4,28,0", "16,4,32,0"));

  // The saved X29 names the caller's register, not the current frame address.
  const auto sp_rules = Replace(framed, ".cfi_def_cfa 29,16", ".cfi_def_cfa 31,32");
  const auto by_frame = Replace(Replace(sp_rules, operation, "ldur x2,[x29,#-8]"),
                                "str x2,[sp,#24]", "str x2,[x29,#8]");
  Execute(Export("frame_base", by_frame), {.link = "40", .expected = "88ull", .frame_pointer = true});
  const auto index = Replace(by_frame, "ldur x2,[x29,#-8]", "mov x2,#-8\nldr x2,[x29,x2]");
  Execute(Export("frame_index", index), {.link = "44", .expected = "88ull", .frame_pointer = true});
  const auto derived = [&](const string& base) {
    const auto read = Replace(by_frame, "ldur x2,[x29,#-8]", base + "\nldr x2,[x3]");
    return Replace(read, "str x2,[x29,#8]", "str x2,[x3,#16]");
  };
  const string join = "cbz x1,1f\nsub x3,x29,#8\nb 2f\n1: add x3,sp,#8\n2: nop";
  const Input valid[]{
      {"landing_offset", "mov w3,#1\nadd x3,sp,w3,uxtb #3"},
      {"landing_sp", "add x3,sp,#8"},
      {"landing_copy", "mov x4,x29\nsub x3,x4,#8"},
      {"landing_phi", join},
      {"landing_loop", "add x3,sp,#8\nmov x4,x1\n1: cbz x4,2f\nmov x4,#0\nb 1b\n2: nop"},
  };
  for (const auto& [name, base] : valid) {
    const auto link = to_string(40 + 4 * (1 + Count(base, "\n")));
    Execute(Export(name, derived(base)), {.link = link, .expected = "88ull", .frame_pointer = true});
  }
  const Input invalid[]{
      {"landing_mixed", Replace(join, "sp,#8", "sp,#16")},
      {"landing_late_loss", "add x3,sp,#8\n1: cbz x1,2f\nmov x3,x0\nb 1b\n2: nop"},
      {"landing_truncated", "add x3,sp,#8\nmov w3,w3"},
      {"landing_unavailable_index", "add x3,sp,x9"},
      {"landing_literal", "mov x3,#104"},
      {"landing_stale", "add x3,sp,#8\nldr x3,[x3]"},
      {"landing_missing", "cbz x1,1f\nadd x3,sp,#8\n1: nop"},
      {"landing_unknown", "add x3,x29,x1"},
  };
  for (const auto& [name, base] : invalid) Export(name, derived(base), cleanup, 12);
  const Change changes[]{
      {"frame_missing_origin", "add x29,sp,#16", "mov x29,#112"},
      {"frame_unknown_slot", "ldur x2,[x29,#-8]", "ldr x2,[x29]"},
      {"frame_unknown_index", "ldur x2,[x29,#-8]", "ldr x2,[x29,x1]"},
      {"frame_escape_store", "str x2,[x29,#8]", "str x2,[x29,#16]"},
      {"frame_writeback", "str x2,[x29,#8]", "str x2,[x29,#8]!"},
      {"frame_clobber", "str x2,[x29,#8]", "stur x2,[x29,#-16]"},
  };
  for (const auto& [name, before, after] : changes) Export(name, Replace(by_frame, before, after), cleanup, 12);
  const auto two_calls = [](const string& input) {
    return Replace(Replace(input, "bl worker", "bl worker\nnop\nbl worker"), "12,4,28,0", "12,12,36,0");
  };
  const auto shared = two_calls(by_frame);
  Export("shared_frame_load", shared);
  Export("diverging_frame_load", Replace(shared, "nop", "mov x29,sp"), cleanup, 12);
  const auto multi = two_calls(Replace(sp_rules, ".Lcleanup:", ".Lcleanup:\n.cfi_def_cfa 29,16"));
  const auto origin = Export("shared_origin", multi);
  Require(origin.Root().at("cleanup_calls") == 2 && Count(origin.code, "s.enter_cleanup(") == 1, origin.code);
  Export("lost_origin", Replace(multi, "nop", "mov x29,sp"), cleanup, 12);
}

void Suite::Slots() {
  const auto pad = [](const string& ops) { return Replace(program, operation, ops); };
  // The payload is required at each resume, not in X0 at every step.
  Execute(Export("object_identity", pad("add x3,x0,#0\nmov x0,x1\nadd x2,x3,x0\neor x0,x3,xzr")),
          {.link = "40", .expected = normal});
  Execute(Export("object_product", pad("smaddl x3,wzr,w1,x0\nmov x0,x1\nadd x2,x3,x0\nmsub x0,x1,xzr,x3")),
          {.link = "40", .expected = normal});
  Export("object_select", pad("mov x3,x0\ncmp x1,#0\ncsel x0,x3,x0,ne\nadd x2,x0,x1"));
  Execute(Export("object_fields", pad("extr x3,x1,x0,#0\nbfxil x3,x0,#0,#17\nadd x2,x3,x1\nextr x0,x1,x3,#0")),
          {.link = "40", .expected = normal});
  Execute(Export("object_copy", pad("mov x3,x0\nmov x0,x1\nadd x2,x3,x0\nmov x0,x3")),
          {.link = "40", .expected = normal});
  Execute(Export("object_join", pad("mov x3,x0\ncbz x1,1f\nmov x0,x1\nmov x0,x3\n1: add x2,x0,x1")),
          {.link = "44", .expected = normal});
  Execute(Export("object_spill", pad("str x0,[sp,#8]\nmov x0,x1\nldr x0,[sp,#8]\nadd x2,x0,x1")),
          {.link = "40", .expected = normal, .saves = 1, .saved_object = true});
  Execute(Export("object_pair", pad("str x0,[sp,#8]\nmov x0,x1\nldp x3,x0,[sp]\nadd x2,x0,x1")),
          {.link = "40", .expected = normal, .saves = 1, .saved_object = true});
  Execute(Export("object_alias", pad("mov x3,x0\nmov x0,x1\nstr x3,[sp,#8]\n"
                                     "mov x4,#8\nldr x0,[sp,x4]\nadd x2,x0,x1")),
          {.link = "48", .expected = normal, .saves = 1, .read_indexed = true, .saved_object = true});
  const Input lost_object[]{
      {"object_nonzero_product", "msub x0,x1,x1,x0"},
      {"object_word_product", "madd w0,w1,wzr,w0"},
      {"object_high", "extr x0,x0,x1,#0"},
      {"object_extract_shift", "extr x0,x1,x0,#1"},
      {"object_merge_shift", "mov x3,x0\nbfxil x0,x3,#1,#17"},
      {"object_merge_mixed", "bfxil x0,x1,#0,#17"},
      {"object_conflict", "mov x3,x0\ncmp x1,#0\ncsel x0,x3,x1,ne"},
      {"object_changed", "mov x3,x0\ncmp x1,#0\ncsinc x0,x3,x0,ne"},
      {"object_narrow", "mov w3,w0\nmov x0,x3"},
      {"object_overwritten", "mov x3,x0\nmov w3,w1\nmov x0,x3"},
      {"object_one_arm", "cbz x1,1f\nmov x0,x1\n1: nop"},
      {"object_backedge", "mov x3,x0\n1: cbz x1,2f\nmov x3,x1\nb 1b\n2: mov x0,x3"},
      {"object_overlap", "str x0,[sp,#8]\nstrb w1,[sp,#10]\nldr x0,[sp,#8]"},
      {"object_spill_join", "str x0,[sp,#8]\ncbz x1,1f\nstr x1,[sp,#8]\n1: ldr x0,[sp,#8]"},
      {"object_spill_loop", "str x0,[sp,#8]\n1: cbz x1,2f\nstr x1,[sp,#8]\nb 1b\n2: ldr x0,[sp,#8]"},
      {"object_wrong_word", "str x0,[sp,#8]\nldp x0,x3,[sp]"},
  };
  for (const auto& [name, ops] : lost_object)
    Export(name, pad(ops + "\nadd x2,x0,x1"), cleanup);
  Export("pad_flags", pad("msr nzcv,x1\nmrs x2,nzcv"));
  Export("lost_pad_flags", pad("cbz x0,1f\nmsr nzcv,x1\n1: mrs x2,nzcv"), cleanup);
  Export("unknown_pad_flags", pad("msr nzcv,x9\nmrs x2,nzcv"), cleanup);
  const string save = "str x19,[sp,#8]\n.cfi_offset 19,-8\nadd x2,x0,x1\n.cfi_restore 19";
  Execute(Export("saved_row", pad(save)), {.link = "32", .expected = normal, .saves = 1});
  const string hole = ".cfi_def_cfa_offset 32\nnop\n.cfi_def_cfa_offset 16\n1: add x2,x0,x1";
  Execute(Export("skip_row", pad("b 1f\n" + hole)), {.link = "36", .expected = normal});
  Export("reachable_row", pad("cbz x1,1f\n" + hole), cleanup);
  Export("unsaved_row", pad(Replace(save, "str x19,[sp,#8]", "nop")), cleanup);

  const auto indexed = [](const string& ops, const string& address = "x3") {
    return Replace(program, store, ops + "\nstr x2,[sp," + address + "]");
  };
  struct Index { string name, ops, address, link; };
  const Index indices[]{
      {"indexed_product", "mov x3,#4\nmov x4,#2\nmul x3,x3,x4", "x3", "40"},
      {"indexed_shift", "mov w3,#1", "w3,uxtw #3", "32"},
      {"indexed_phi", "cbz x1,1f\nmov x3,#8\nb 2f\n1: mov x3,#8\n2:", "x3", "44"},
      {"indexed_loop", "mov x3,#8\nmov x4,x1\n1: cbz x4,2f\nsub x4,x4,#1\nb 1b\n2:", "x3", "48"},
  };
  for (const auto& [name, ops, address, link] : indices)
    Execute(Export(name, indexed(ops, address)), {.link = link, .expected = normal, .indexed = true});
  const Input unknown[]{
      {"incoming_index", "nop"},
      {"unknown_index", "mov x3,x1"},
      {"stale_index", "mov x3,#8\ncbz x1,1f\nmov x3,#0\n1:"},
      {"loop_index", "mov x3,#8\n1: cbz x1,2f\nsub x3,x3,#8\nb 1b\n2:"},
      {"outside_index", "mov x3,#16"},
      {"negative_index", "mov x3,#-8"},
      {"link_index", "mov x3,#0"},
  };
  for (const auto& [name, ops] : unknown) Export(name, indexed(ops), cleanup);
  const Input undefined[]{
      {"undefined_accumulator", "madd x2,x0,x1,x4"},
      {"undefined_merge", "movk x2,#8"},
      {"undefined_carry", "adc x2,x0,x1"},
      {"undefined_select", "cbz x1,1f\ncmp x0,#0\n1: csel x2,x0,x1,eq"},
      {"undefined_field", "bfi x2,x1,#8,#8"},
  };
  for (const auto& [name, ops] : undefined) Export(name, pad(ops), cleanup);
  const Input defined[]{
      {"defined_accumulator", "mov x4,#1\nmadd x2,x0,x1,x4"},
      {"defined_merge", "mov x2,x0\nmovk x2,#8"},
      {"defined_carry", "cmp x0,x1\nadc x2,x0,x1"},
      {"defined_select", "cmp x0,#0\ncsel x2,x0,x1,eq"},
      {"defined_field", "mov x2,x0\nbfi x2,x1,#8,#8"},
  };
  for (const auto& [name, ops] : defined) Export(name, pad(ops));

  Execute(Export("read_link", pad("ldr x3,[sp]\nadd x2,x0,x3")), {.link = "32", .expected = "156ull"});
  Execute(Export("read_local", pad("str x19,[sp,#8]\nmov x3,#8\nldr x3,[sp,x3]\nadd x2,x0,x3")),
          {.link = "40", .expected = "200ull", .saves = 1, .read_indexed = true});
  Execute(Export("read_pair", pad("str x19,[sp,#8]\nldp x3,x4,[sp]\nsub x2,x4,x3")),
          {.link = "36", .expected = "44ull", .saves = 1});
  struct Write { string name, ops; bool valid; };
  const Write writes[]{
      {"two_parts", "str w0,[sp,#8]\nstr w1,[sp,#12]", true},
      {"one_part", "str w0,[sp,#8]", false},
      {"one_arm", "cbz x1,1f\nstr x1,[sp,#8]\n1:", false},
      {"both_arms", "cbz x1,1f\nstr x1,[sp,#8]\nb 2f\n1: str x0,[sp,#8]\n2:", true},
      {"loop_only", "cbz x1,2f\n1: str x1,[sp,#8]\nsub x1,x1,#1\ncbnz x1,1b\n2:", false},
  };
  for (const auto& [name, ops, valid] : writes)
    Export(name, pad(ops + "\nldr x2,[sp,#8]"), valid ? nullptr : cleanup);
  const Input loads[]{
      {"undefined_pair", "ldp x2,x3,[sp]"},
      {"outside_read", "ldr x2,[sp,#16]"},
      {"overlap_link", "ldur x2,[sp,#1]"},
      {"replace_token", "ldr x0,[sp]"},
      {"replace_frame", "ldr x29,[sp]"},
      {"unknown_read", "ldr x2,[sp,x1]"},
      {"heap_read", "ldr x2,[x0]"},
  };
  for (const auto& [name, ops] : loads) Export(name, pad(ops), cleanup);
  const auto read = pad("ldr x2,[sp,#8]");
  Export("before_call", Replace(Replace(read, "bl worker", "str x1,[sp,#8]\nbl worker"), "4,4,16,0", "8,4,20,0"));
  const auto allocate = [&](const string& ops, const string& site) {
    return Replace(Replace(read, "str x30,[sp,#-16]!", ops), "4,4,16,0", site);
  };
  Export("released_frame", allocate("sub sp,sp,#16\nstr x1,[sp,#8]\nadd sp,sp,#16\nstr x30,[sp,#-16]!",
                                    "16,4,28,0"), cleanup, 16);
  for (bool retain : {true, false}) {
    const string release = retain ? "mov sp,x8" : "add sp,x8,#16";
    const auto ops = "sub sp,sp,#16\nmov x8,sp\nstr x1,[sp,#8]\n" + release + "\nmov sp,x8\nstr x30,[sp]";
    Export(retain ? "register_retain" : "register_reallocate", allocate(ops, "24,4,36,0"), retain ? nullptr : cleanup, 24);
  }
  Export("late_store", Replace(Replace(read, "bl worker", "bl worker\nstr x1,[sp,#8]\nbl worker"),
                               "4,4,16,0", "4,12,24,0"), cleanup);
}

void Suite::Shared(const string& shared) {
  const auto overlap = [&](const string& ops, unsigned second) {
    const auto sites = Replace(shared, "4,4,8,20,0", "8,4,4,20,0,8,4," + to_string(second) + ",0");
    return Replace(sites, "add x2,x0,x1\nstr x2,[sp,#8]\nbl _Unwind_Resume", ops);
  };
  const string joined = "add x2,x0,x1\nmov x3,#8\nb 1f\nadd x2,x0,#8\nmov x3,#8\n"
                        "1: str x2,[sp,x3]\nbl _Unwind_Resume";
  Execute(Export("shared_index", overlap(joined, 32)), {.link = "48", .second = 32, .indexed = true});
  Export("shared_index_conflict", overlap(Replace(joined, "mov x3,#8", "mov x3,#0", true), 32), cleanup);
  const string common = "1: str x2,[sp,#8]\nbl _Unwind_Resume";
  struct Prefix { string name, operations; unsigned second, link, count; };
  const Prefix prefixes[]{
      {"prefixes", "add x2,x0,x1\nb 1f\nadd x2,x0,#8\n" + common, 28, 40, 10},
      {"row_back", "add x2,x0,x1\n" + common + "\n.cfi_offset 30,-16\nadd x2,x0,#8\nb 1b", 32, 32, 10},
      {"backward", "add x2,x0,x1\n" + common + "\nadd x2,x0,#8\nb 1b", 32, 32, 10},
      {"suffix", "nop\nadd x2,x0,x1\n" + common, 24, 36, 9},
  };
  for (const auto& [name, ops, second, link, count] : prefixes) {
    const auto result = Export(name, overlap(ops, second));
    const auto& code = result.code;
    Require(result.Root().at("cleanup_calls") == 2 && result.Root().at("instructions") == count, result.rows.dump());
    const auto selectors = Count(code, "if (landing ==") + Count(code, "if (landing !=");
    Require(Count(code, "s.enter_cleanup(") == 1 && Count(code, "s.prepare_resume(") == 1 &&
                Count(code, "s.store_") == 2 && code.find("goto ") == string::npos &&
                selectors == (name == "suffix" ? 0u : 1u), code);
    Execute(result, {.link = to_string(link), .expected = name == "suffix" ? normal : alternate, .second = second});
    const auto loaded = Export("loaded_" + name, overlap(ops, second), nullptr, 4, {}, true);
    Execute(loaded, {.link = to_string(link), .expected = name == "suffix" ? normal : alternate,
                     .second = second, .rebased = true});
  }
  Export("undefined_prefix", overlap("add x2,x0,x1\nb 1f\nnop\n" + common, 28), cleanup);
  Export("clobber_prefix", overlap("add x2,x0,x1\nb 1f\nstr x0,[sp]\n" + common, 28), cleanup);
}

void Suite::Control() {
  struct Branch { string name, ops, link; };
  const Branch branches[]{
      {"join", "cbz x1,1f\nadd x2,x0,x1\nb 2f\n1: add x2,x0,#8\n2:", "40"},
      {"compare", "cmp x1,#0\nb.eq 1f\nadd x2,x0,x1\nb 2f\n1: add x2,x0,#8\n2:", "44"},
      {"sparse", "b 3f\n.inst 0xffffffff\n3: cbz x1,1f\nadd x2,x0,x1\nb 2f\n1: add x2,x0,#8\n2:", "48"},
      {"exits", "tbz x1,#0,1f\nadd x2,x0,x1\nstr x2,[sp,#8]\nbl _Unwind_Resume\n1: add x2,x0,#8",
       "(mode==5 ? 44 : 32)"},
  };
  for (const auto& [name, ops, link] : branches) {
    const auto result = Export(name, Replace(program, operation, ops));
    Require(result.code.find("if (") != string::npos, result.code);
    if (name == "sparse")
      Require(result.Root().at("instructions") == 11, result.rows.dump());
    else
      Require(result.code.find("goto ") == string::npos, result.code);
    Execute(result, {link});
  }
  struct Loop { string name, ops, link; unsigned result, loops; };
  const Loop loops[]{
      {"pre", "mov x2,x0\nmov x3,x1\n1: cbz x3,2f\nadd x2,x2,#1\nsub x3,x3,#1\nb 1b\n2:", "48", 104, 1},
      {"post", "mov x2,x0\nmov x3,x1\ncbz x3,2f\n1: add x2,x2,#1\nsubs x3,x3,#1\nb.ne 1b\n2:", "48", 104, 1},
      {"nested", "mov x2,x0\nmov x3,x1\n1: cbz x3,3f\nmov x4,#2\n2: add x2,x2,#1\nsub x4,x4,#1\n"
                 "cbnz x4,2b\nsub x3,x3,#1\nb 1b\n3:", "60", 107, 2},
  };
  for (const auto& loop : loops) {
    const auto result = Export(loop.name, Replace(program, operation, loop.ops));
    Require(Count(result.code, "while (") == loop.loops && result.code.find("goto ") == string::npos, result.code);
    Execute(result, {.link = loop.link, .expected = "(mode==5 ? 101ull : " + to_string(loop.result) + "ull)"});
  }
  const Change changes[]{
      {"sink", operation, "cbz x1,1f\n2: b 2b\n1: add x2,x0,x1"},
      {"closed", operation, "cbz x1,1f\n2: nop\nb 2b\n1: add x2,x0,x1"},
      {"lost_save", operation, "1: cbz x1,2f\nstr x0,[sp]\nb 1b\n2: add x2,x0,x1"},
      {"zero_trip", operation, "1: cbz x1,2f\nadd x2,x0,x1\nb 1b\n2: nop"},
      {"partial", operation, "cbz x1,1f\nadd x2,x0,x1\n1: nop"},
      {"late", operation, "cbz x1,1f\nb 2f\n1: add x2,x0,x1\n2: nop"},
      {"flags", operation, "b.eq 1f\nnop\n1: add x2,x0,x1"},
      {"flags_join", operation, "cbz x0,1f\ncmp x1,#0\n1: b.eq 2f\nnop\n2: add x2,x0,x1"},
      {"condition", operation, "cbz x9,1f\nnop\n1: add x2,x0,x1"},
      {"return", operation, "cbz x1,1f\nret\n1: add x2,x0,x1"},
      {"mixed", operation, "cbz x1,1f\nbl worker\n1: add x2,x0,x1"},
      {"one_slot", operation, "cbz x1,1f\nstr x0,[sp]\n1: add x2,x0,x1"},
      {"overwrite", store, "str w2,[sp,#4]"},
      {"escape", store, "str x2,[sp,#16]"},
      {"payload", operation, "add x0,x0,x1"},
      {"undefined", operation, "add x2,x0,x7"},
      {"branch", operation, "b .Lcleanup"},
      {"volatile", store, "str x2,[x0]"},
      {"wrong_runtime", "_Unwind_Resume", "different_function"},
      {"wrong_frame", "bl _Unwind_Resume", ".cfi_def_cfa_offset 32\nbl _Unwind_Resume"},
  };
  for (const auto& [name, before, after] : changes) Export(name, Replace(program, before, after), cleanup);
}

void Refusals(const Tools& tools) {
  const string safe = "str x30,[sp,#-16]!\nbl leaf\nldr x30,[sp],#16\nret";
  const auto recurse = Replace(safe, "leaf", "caller");
  const auto partial = "cbz x0,1f\n" + safe + "\n1: ret";
  struct Pair { string name, caller, leaf; };
  std::vector<Pair> cases{
      {"zero", "stp x29,xzr,[sp,#-16]!\nmov x29,sp\nbl leaf\nldp x29,x30,[sp],#16\nret", "ret"},
      {"overwrite", "stp x29,x30,[sp,#-16]!\nstr x0,[sp,#8]\nbl leaf\nldp x29,x30,[sp],#16\nret", "ret"},
      {"wrong", "sub sp,sp,#32\nstr x30,[sp,#8]\nstr x0,[sp,#16]\nbl leaf\nldr x30,[sp,#16]\nadd sp,sp,#32\nret", "ret"},
      {"after", Replace(safe, "\nret", "\nmov x30,x0\nret"), "ret"},
      {"fault_bad_frame", "sub sp,sp,#8\nbl leaf\nret", "udf #31\nret"},
      {"fault_cycle", "cbnz x0,1f\nudf #1\n1: " + safe, recurse},
      {"cycle", safe, recurse},
      {"partial", partial, Replace(safe, "bl leaf", "bl leaf\nbl caller")},
      {"dirty_cycle", partial, "str x0,[x1]\n" + recurse},
      {"broken_cycle", partial, "mov x19,x0\n" + recurse},
      {"tail_cycle", "b leaf", "b caller"},
      {"nonstack", safe, "str x0,[x1]\nret"},
      {"caller_area", safe, "str x0,[sp]\nret"},
      {"straddle", safe, "sub sp,sp,#16\nstp x0,x1,[sp,#8]\nadd sp,sp,#16\nret"},
      {"post", safe, "str x0,[sp],#-16\nadd sp,sp,#16\nret"},
      {"pre", safe, "sub sp,sp,#16\nstr x0,[sp,#16]!\nret"},
      {"atomic", safe, "stlr x0,[x1]\nret"},
      {"self", recurse, "ret"},
      {"interior", Replace(safe, "bl leaf", "bl leaf+4"), "nop\nret"},
      {"lostindex", Replace(safe, "bl leaf", "mov x2,#8\nbl leaf\nldr x0,[sp,x2]"), "mov x2,#1\nret"},
      {"indexed", safe, "mov x2,#0\nstr x0,[sp,x2]\nret"},
      {"terminal", "str x30,[sp,#-16]!\nbl leaf", "ret"},
      {"link", "bl leaf\nret", "ret"},
      {"bad_leaf", safe, "br x0"},
  };
  const Input unknown[]{
      {"unbound", "blr x8"},
      {"float_alias", "adr x8,leaf\nfmov x8,d8\nblr x8"},
      {"alias_write", "adr x8,leaf\nmov w8,w0\nblr x8"},
      {"merge", "adr x8,leaf\ncbz x0,1f\nadr x8,caller\n1: blr x8"},
      {"loop_loss", "adr x8,leaf\n1: blr x8\ncbnz x0,1b"},
      {"call_loss", "adr x8,leaf\nbl leaf\nblr x8"},
      {"pair_loss", "adr x8,leaf\nldp x7,x8,[x0]\nblr x8"},
      {"base_loss", "adr x8,leaf\nldr x7,[x8],#8\nblr x8"},
      {"status_loss", "adr x8,leaf\nstxr w8,x1,[x0]\nblr x8"},
  };
  for (const auto& input : unknown) cases.push_back({input.name, Replace(safe, "bl leaf", input.operations), "ret"});
  cases.push_back({"register_interior", Replace(safe, "bl leaf", "adr x8,leaf+4\nblr x8"), "nop\nret"});
  cases.push_back({"register_cycle", Replace(safe, "bl leaf", "adr x8,caller\nblr x8"), "ret"});
  string assembly = ".text\n.global _start\n_start:\nret\n";
  for (const auto& [name, caller, leaf] : cases) {
    const auto bind = [&](string text) {
      if (text.find("caller") != string::npos) text = Replace(text, "caller", name + "_caller");
      if (text.find("leaf") != string::npos) text = Replace(text, "leaf", name + "_leaf");
      return text;
    };
    assembly += Function(name + "_caller", bind(caller));
    assembly += Function(name + "_leaf", bind(leaf));
  }
  // A closed fault is a valid exit. The pre-call save remains observable,
  // while the restore and RET have no executing predecessor.
  assembly += Function("fault_caller", Replace(safe, "leaf", "fault_leaf"));
  assembly += Function("fault_leaf", "udf #31\nret");
  assembly += Function("raised", Replace(safe, "leaf", "above"));
  assembly += Function("above", "str x30,[sp,#-16]!\nadd sp,sp,#32\nbl lower\nsub sp,sp,#32\nldr x30,[sp],#16\nret");
  assembly += Function("lower", "str x0,[sp,#-16]!\nadd sp,sp,#16\nret");
  assembly += Function("diamond", Replace(safe, "bl leaf", "cbz x0,1f\nbl left\nb 2f\n1: bl right\n2:"));
  for (const auto* name : {"left", "right"}) assembly += Function(name, Replace(safe, "leaf", "nonstack_leaf"));
  // Only X19 is guaranteed to retain the incoming X3 address across the call.
  assembly += Function("copied_base", R"asm(stp x19,x30,[sp,#-16]!
mov x19,x3
mov x8,x3
bl private_leaf
ldr x0,[x19]
ldr x1,[x8]
ldp x19,x30,[sp],#16
ret)asm");
  assembly += Function("private_leaf", "ret");
  floating_guest::Assemble("negative", assembly);
  RunChecked({"aarch64-linux-gnu-ld", "-EL", "-static", "-Ttext=0x400000", "-o", "negative", "negative.o"});
  std::map<string, Json> rows;
  for (const auto& row : floating_guest::Export(tools, "negative", "negative-out", 3))
    rows[row.at("symbol").get<string>()] = row;
  const auto& copied = rows.at("copied_base");
  const Json address{{"register", 3}, {"read", true}, {"write", false}, {"indexed", false}};
  Require(copied.at("address_inputs") == Json::array({address}), copied.dump());
  const auto text = Source("negative-out", copied);
  Require(text.find("load_le<64>(address3,") != string::npos && text.find("load_le<64>(s.x8,") != string::npos, text);
  for (const auto& test : cases) {
    const auto& entry = rows.at(test.name + "_caller");
    Require(entry.contains("refused") && !entry.contains("source"), entry.dump());
  }
  const auto refusal = [&](const string& name, const string& reason) {
    const auto& row = rows.at(name);
    Require(row.at("refused") == reason, row.dump());
  };
  for (const auto& input : unknown) refusal(input.name + "_caller", "unproven_register_target");
  for (const string key : {"partial", "dirty_cycle", "broken_cycle", "tail_cycle"}) {
    const auto& row = rows.at(key + "_leaf");
    Require(row.contains("refused"), row.dump());
  }
  Require(rows.at("fault_leaf").contains("source"), rows.at("fault_leaf").dump());
  refusal("fault_bad_frame_caller", "unaligned_stack_adjustment");
  const auto& fault = rows.at("fault_caller");
  const auto& facts = fault.at("call_summary");
  Require(fault.at("semantic_verification").at("strict") == true &&
          fault.at("instructions") == 2 && facts.at("has_return_site") == false &&
          facts.at("entry_guarantees") == Json::array({"preserves_caller_frame", "no_memory_read",
                                                        "no_throw", "no_normal_return"}),
          fault.dump());
  const auto body = Source("negative-out", fault);
  const auto transfer = "return " + rows.at("fault_leaf").at("id").get<string>() + "(s);";
  const auto link = "s.x30 = " + std::to_string(fault.at("va").get<std::uint64_t>() + 8) + "ull;";
  Require(body.find("store_le<64>") < body.find(link) && body.find(link) < body.find(transfer) &&
          body.find(transfer) != string::npos && body.find("load_le<64>") == string::npos, body);
  for (const auto* name : {"fault_cycle_caller", "fault_cycle_leaf", "register_cycle_caller",
                           "indexed_caller", "self_caller", "raised", "diamond", "left", "right"})
    refusal(name, "unproven_callee");
  refusal("register_interior_caller", "unresolved_call_target");
  refusal("interior_caller", "unresolved_call_target");
  refusal("lostindex_caller", "unproven_stack_index");
  refusal("terminal_caller", "fallthrough_outside");
  refusal("link_caller", "link_register_modified");
  for (const string key : {"nonstack", "atomic", "caller_area", "straddle", "post", "pre"}) {
    Require(rows.at(key + "_leaf").contains("source"), rows.at(key + "_leaf").dump());
    refusal(key + "_caller", "unproven_callee");
  }
  refusal("above", "stack_above_entry");
  Require(rows.at("lower").contains("source"), rows.at("lower").dump());
  std::cout << "Rejected unsafe call paths: " << cases.size() + 4 << '\n';
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: native_call_cleanup_test abcd host_cxx");
  namespace fs = std::filesystem;
  const fs::path compiler = argv[2];
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(), {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           tools.compiler.c_str(), tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) Suite{tools, big}.Run();
  Refusals(tools);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

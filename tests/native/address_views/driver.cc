// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/guest_field.h"
#include "abcd/native/guest_subobject.h"

#include "contract.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <type_traits>

#include "abcd/native/address_array.h"

namespace {
using namespace address_views;
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;

static_assert(abcd::native::AddressArray<12>{4}[UINT64_MAX] == UINT64_MAX - 7);
static_assert(abcd::native::AddressArray<8>{UINT64_MAX - 3}[1] == 4);
static_assert(std::is_aggregate_v<abcd::native::GuestField<32>>);
static_assert(!std::is_convertible_v<abcd::native::GuestField<32>, std::uint64_t>);
static_assert(abcd::native::GuestField<8>{UINT64_MAX}.address == UINT64_MAX);

// Indexing forms a typed guest address without a runtime or a memory access.
template <unsigned Bits>
consteval bool CheckGuestArray() {
  constexpr abcd::native::GuestArray<Bits> elements{17};
  constexpr std::uint64_t stride = Bits / 8;
  static_assert(noexcept(elements[0]));
  static_assert(std::is_same_v<decltype(elements[0]), abcd::native::GuestField<Bits>>);
  return elements[0].address == 17 &&
         elements[0x100000003ull].address == 17 + (stride << 32) + 3 * stride &&
         elements[UINT64_MAX].address == 17 - stride &&
         abcd::native::GuestArray<Bits>{UINT64_MAX}[1].address == stride - 1;
}

static_assert(CheckGuestArray<8>());
static_assert(CheckGuestArray<16>());
static_assert(CheckGuestArray<32>());
static_assert(CheckGuestArray<64>());

// Guest records are packed independently of the host view's size and alignment.
struct Record {
  std::uint64_t address;
  abcd::native::GuestField<32> field_0{address};
  abcd::native::GuestField<64> field_5{address + 5};
};

constexpr abcd::native::AddressArray<13, Record> records{3};
static_assert(sizeof(Record) != 13);
static_assert(std::is_same_v<decltype(records[0]), Record>);
static_assert(std::is_same_v<decltype(abcd::native::AddressArray<13>{3}[0]), std::uint64_t>);
static_assert(records[2].address == 29 && records[2].field_5.address == 34);
static_assert(records[UINT64_MAX].address == UINT64_MAX - 9);
static_assert(abcd::native::AddressArray<13, Record>{UINT64_MAX - 2}[1].address == 10);

struct RecordReads {
  unsigned count = 0;

  template <unsigned Bits>
  std::uint64_t load_le(std::uint64_t address, bool stack, bool tagged) {
    Require(!stack && tagged, "unexpected record access mode");
    ++count;
    Require(count == 1 ? Bits == 64 && address == 2 : Bits == 32 && address == 10,
            "wrong record field width or address");
    return address;
  }
};

void CheckRecordArray() {
  RecordReads state;
  const abcd::native::AddressArray<13, Record> elements{UINT64_MAX - 2};
  const auto first = elements[0];
  const auto second = elements[1];
  Require(state.count == 0 && first.address == UINT64_MAX - 2 && second.address == 10,
          "record selection must only compute addresses");
  Require(first.field_5.load_le(state) == 2 && second.field_0.load_le(state) == 10 &&
              state.count == 2, "record accesses must use their own selected element");
}

using Inner = abcd::native::GuestSubobject<8, 16, 4>;
static_assert(Inner::displacement == 28 && Inner{UINT64_MAX - 7}.address == 20);
static_assert(sizeof(Inner) == sizeof(std::uint64_t));
static_assert(!std::is_convertible_v<Inner, std::uint64_t>);
static_assert(!std::is_convertible_v<std::uint64_t, Inner>);
static_assert(!std::is_assignable_v<Inner&, Inner>);

void Assemble(std::span<const Probe> cases, bool big) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("memory.S");
  out << ".text\n";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto name = "memory" + std::to_string(i);
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << cases[i].body << "\n" << cases[i].terminator << "\n.size " << name << ",.-" << name << '\n';
  }
  out.close();
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-Wa,-march=armv8.5-a+fp16", "-c",
              "memory.S", "-o", "memory.o"});
}

std::vector<Recovered> Export(const string& engine, std::size_t count, bool big) {
  std::vector<Recovered> outputs;
  for (bool lse : {true, false}) {
    const fs::path dir = string(big ? "be_" : "le_") + (lse ? "enabled" : "disabled");
    const auto profile = lse ? "arm64+lor+rcpc2+lse+sb+fp16" : "arm64+lor+rcpc2+sb+fp16";
    const auto report = Json::parse(RunChecked({engine, "d", "--json", "memory.o", "-o",
                                              dir.string(), "--require-complete", "--target-profile", profile}));
    auto rows = Json::parse(Read(dir / "manifest.json")).at("entries");
    Require(rows.size() == count && report.at("written") == count, "incomplete address view export");
    for (std::size_t i = 0; i < count; ++i) {
      auto& row = rows[i];
      Require(row.at("symbol") == "memory" + std::to_string(i) &&
              row.at("id") == "function_" + std::to_string(i), row.dump());
      auto text = Read(dir / row.at("source").get<string>());
      if (lse) {
        outputs.push_back({std::move(row), std::move(text)});
        CheckView(outputs.back(), big);
      } else {
        Require(text == outputs[i].text, "unrelated LSE profile changed " + row.dump());
        for (const auto* key : {"field_extensions", "field_updates", "indexed_accesses", "parameter_layouts"}) {
          const auto& original = outputs[i].row;
          Require(original.contains(key) == row.contains(key) &&
                      (!row.contains(key) || original.at(key) == row.at(key)), row.dump());
        }
      }
    }
  }
  return outputs;
}

// The transfer oracle uses X2=0, X3=17 and X4=16. Store the extended
// value at X3+8 through X4 so X3 has only natural, indexed accesses.
// The QEMU comparison also exercises a nonzero index with X4 aliasing X3.
const Cases array_transfers{
    {"strb w0,[x3,x2]\nldrsb w1,[x3,x2]\nstur x1,[x4,#9]", 1, FaultOrder::None, 8, 32},
    {"strh w0,[x3,x2,lsl #1]\nldrsh x1,[x3,x2,lsl #1]\nstur x1,[x4,#9]", 1, FaultOrder::None, 16, 64},
    {"str w0,[x3,x2,lsl #2]\nldrsw x1,[x3,x2,lsl #2]\nstur x1,[x4,#9]", 1, FaultOrder::None, 32, 64},
    {"str x0,[x3,x2,lsl #3]\nldr x1,[x3,x2,lsl #3]\nstur x1,[x4,#9]", 1, FaultOrder::None, 64, 64},
};

void CheckArrayTransfers(Outputs output, bool big) {
  Require(output.size() == array_transfers.size(), "incomplete scalar array transfers");
  const string order = big ? "be" : "le";
  for (std::size_t i = 0; i < output.size(); ++i) {
    const auto& probe = array_transfers[i];
    const auto& [row, text] = output[i];
    const auto& sites = row.at("indexed_accesses");
    Require(sites.size() == 2 && sites.front().at("offset") == 0 && sites.back().at("offset") == 4 &&
                sites.front().at("element_bits") == probe.field_bits, row.dump());
    const auto select = text.find("const auto element3 = array3[index2];");
    const auto store = text.find("element3.store_" + order + "(s, ");
    const auto load = text.find(probe.field_bits == 64 ? "element3.load_" + order + "(s)"
        : "element3.load_signed_" + order + "<" + std::to_string(probe.result_bits) + ">(s)");
    const auto publish = text.find("s.store_" + order + "<64>(");
    Require(store < load && load < publish && publish != string::npos &&
                select < store && text.find("array3[") == text.rfind("array3[") &&
                text.find(".load_") == text.rfind(".load_"), text);
  }
}

// Keep the final store on a separate entry base, as in array_transfers.
// The mixed-width reloads see either part of the store or a sentinel byte.
const Cases scalar_transfers{
    {.body = "strb w0,[x3,#4]\nldrsb w1,[x3,#4]\nstur x1,[x4,#9]",
     .field_bits = 8, .result_bits = 32, .transfer_offset = 4},
    {.body = "strh w0,[x3,#2]\nldrsh x1,[x3,#2]\nstur x1,[x4,#9]",
     .field_bits = 16, .result_bits = 64, .transfer_offset = 2},
    {.body = "str w0,[x3,#4]\nldrsw x1,[x3,#4]\nstur x1,[x4,#9]",
     .field_bits = 32, .result_bits = 64, .transfer_offset = 4},
    {.body = "str x0,[x3]\nldr x1,[x3]\nstur x1,[x4,#9]",
     .field_bits = 64, .result_bits = 64},
    {.body = "strh w0,[x3,#4]\nldrsb x1,[x3,#4]\nstur x1,[x4,#9]",
     .field_bits = 16, .result_bits = 64, .transfer_offset = 4, .reload_bits = 8},
    {.body = "strb w0,[x3]\nldrsh w1,[x3]\nstur x1,[x4,#9]",
     .field_bits = 8, .result_bits = 32, .reload_bits = 16},
};

void CheckScalarTransfers(Outputs output, bool big) {
  Require(output.size() == scalar_transfers.size(), "incomplete scalar field transfers");
  const string order = big ? "be" : "le";
  for (std::size_t i = 0; i < output.size(); ++i) {
    const auto& probe = scalar_transfers[i];
    const auto& [row, text] = output[i];
    Require(!row.contains("address_fields") && !row.contains("field_extensions") &&
                !row.contains("field_updates"), row.dump());
    const auto bits = std::to_string(probe.field_bits);
    string store, load;
    if (probe.reload_bits) {
      Require(text.find("GuestField<") == string::npos, text);
      for (const auto& layout : row.value("parameter_layouts", Json::array()))
        Require(layout.at("base_register") != 3, row.dump());
      store = "s.store_" + order + "<" + bits + ">(";
      load = "s.load_" + order + "<" + std::to_string(probe.reload_bits) + ">(";
    } else {
      Json member{{"displacement", probe.transfer_offset}, {"bits", probe.field_bits},
                  {"read", true}, {"write", true}};
      const auto result = std::to_string(probe.result_bits);
      if (probe.field_bits < probe.result_bits) member["uses"]["sign_to_" + result] = true;
      Require(row.at("parameter_layouts").at(0).at("members") == Json::array({member}), row.dump());
      store = "field3.store_" + order + "(s, ";
      load = probe.field_bits == 64 ? "field3.load_" + order + "(s)"
                                    : "field3.load_signed_" + order + "<" + result + ">(s)";
    }
    const auto publish = text.find("s.store_" + order + "<64>(");
    Require(text.find(store) < text.find(load) && text.find(load) < publish && publish != string::npos &&
                text.find(".load_") == text.rfind(".load_"), text);
  }
}

// Visit the higher field first to distinguish instruction order from layout order.
const Cases updates{
    {"ldrb w0,[x3,#8]\nadd w0,w0,#5\nstrb w0,[x3,#8]\n"
     "ldrsh w1,[x3]\neor w1,w1,w2\nstrh w1,[x3]"},
    {"ldr x0,[x3]\nsub x0,x0,x2\nstr x0,[x3]\nldr x1,[x3,#8]"},
    {"ldr x0,[x3]\nmov x0,x2\nstr x0,[x3]\nldr x1,[x3,#8]"},
    {"ldr x0,[x3]\neor x0,x0,x0\nstr x0,[x3]\nldr x1,[x3,#8]"},
    {"ldrb w0,[x3]\nlsl x0,x0,#8\nstrb w0,[x3]\nldr x1,[x3,#8]"},
    {"ldr x0,[x3]\nadd x0,x0,#1\nstr x2,[x3,#8]\nstr x0,[x3]"},
    {"ldr x0,[x3]\ncbz x2,1f\nadd x0,x0,#1\n1: str x0,[x3]\nldr x1,[x3,#8]"},
    // One physical field has three independent read interpretations.
    {"ldrsb w0,[x3]\nldrb w1,[x3]\nldrsb x2,[x3]\nstr x2,[x3,#8]"},
    // Only the two siblings survive the overlapping access at byte zero.
    {"ldrsb x0,[x3]\nadd x0,x0,#1\nstrb w0,[x3]\nldrh w1,[x3]\n"
     "ldr w1,[x3,#4]\nldr x2,[x3,#8]"},
};

void CheckUpdates(Outputs output) {
  Require(output.size() == updates.size(), "incomplete field updates");
  for (const auto& item : output)
    Require(item.row.at("address_fields").size() == 2, item.row.dump());
  const auto& [row, text] = output.front();
  Require(row.at("field_extensions") == Json::array({
              {{"offset", 0}, {"bits", 8}, {"result_bits", 32}, {"sign", false}},
              {{"offset", 12}, {"bits", 16}, {"result_bits", 32}, {"sign", true}}}) &&
              row.at("field_updates") == Json::array({
                  {{"load_offset", 0}, {"store_offset", 8}},
                  {{"load_offset", 12}, {"store_offset", 20}}}), row.dump());
  const auto first = text.find("record3.field_8.load_le(s)");
  const auto store = text.find("record3.field_8.store_le(s, ");
  const auto second = text.find("record3.field_0.load_signed_le<32>(s)");
  const auto last = text.find("record3.field_0.store_le(s, ");
  Require(first < store && store < second && second < last && last != string::npos, text);
  Require(output[1].row.at("field_updates") ==
              Json::array({{{"load_offset", 0}, {"store_offset", 8}}}), output[1].row.dump());
  for (const auto& item : output.subspan(2))
    Require(!item.row.contains("field_updates"), item.row.dump());
  const auto& mixed = output[7];
  Require(mixed.row.at("field_extensions") == Json::array({
              {{"offset", 0}, {"bits", 8}, {"result_bits", 32}, {"sign", true}},
              {{"offset", 4}, {"bits", 8}, {"result_bits", 32}, {"sign", false}},
              {{"offset", 8}, {"bits", 8}, {"result_bits", 64}, {"sign", true}}}),
          mixed.row.dump());
  const auto plain = mixed.text.find("record3.field_0.load_le(s)");
  const auto wide = mixed.text.find("record3.field_0.load_signed_le<64>(s)");
  Require(mixed.text.find("record3.field_0.load_signed_le<32>(s)") < plain &&
              plain < wide && wide != string::npos, mixed.text);
  const auto& overlap = output.back();
  Require(!overlap.row.contains("field_extensions") &&
              overlap.text.find("s.load_le<8>(") != string::npos &&
              overlap.text.find("load_signed_") == string::npos, overlap.text);
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: native_address_views_test abcd host_cxx include_dir memory_state.inc");
  CheckRecordArray();
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "qemu-aarch64"})
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  const auto engine = fs::absolute(argv[1]).string();
  const fs::path compiler(argv[2]);
  const auto host = compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string();
  const auto include = fs::absolute(argv[3]).string();
  const auto state = Read(argv[4]);
  cli_fixture::Workspace workspace;
  auto probes = Fields();
  const auto fields = probes.size();
  auto indices = Indices();
  probes.insert(probes.end(), std::make_move_iterator(indices.begin()), std::make_move_iterator(indices.end()));
  Require(fields == 33 && indices.size() == 62, "incomplete address probe set");
  const auto extra = probes.size();
  probes.push_back({"mov x8,x3\nstr x0,[x8],#8\nldr x1,[x8]", 1, FaultOrder::PostStore});
  probes.push_back({"ldrsw x0,[x3,w2,uxtw #2]", 0xf000000000000001ull});
  probes.push_back({"str x0,[x3,x2,lsl #3]\nldr x1,[x3,x2,lsl #3]", 1, FaultOrder::ArrayStore});
  probes.push_back({"str w0,[x3,x2,lsl #2]\nldr x1,[x3,x2,lsl #3]\nstr w1,[x3,x2,lsl #2]"});
  probes.push_back({"ldr x0,[x3,x2,lsl #3]\nstr x1,[x3]\nldr x1,[x3,x2,lsl #3]"});
  probes.push_back({"ldr w0,[x3,w2,sxtw #2]\nldr w1,[x3,w2,uxtw #2]"});
  probes.push_back({"ldr w0,[x3,w2,sxtw #2]", 0xffffffffull});
  probes.push_back({"ldr x1,[x3,#8]\nldr x0,[x3]", 1, FaultOrder::ReverseLoads});
  probes.push_back({"sub sp,sp,#16\nstr x3,[sp]\nstr x2,[x3]\nldr x8,[sp]\n"
                    "ldrsb x0,[x8,#8]\nadd sp,sp,#16", 32, FaultOrder::AliasedReload});
  // A captured index survives a register change. An opposite direction
  // between equal accesses must not alias the forward selection.
  const auto selections = probes.size();
  probes.push_back({"add x8,x3,x2,lsl #4\nstr w0,[x8,#8]\nmov x2,#0\nldrsw x1,[x8,#8]", 1});
  probes.push_back({"str x0,[x3,x2,lsl #3]\nsub x8,x3,x2,lsl #3\nldr x1,[x8]\n"
                    "str x0,[x3,x2,lsl #3]", 1});
  probes.push_back({"sub x8,x3,x2,lsl #3\nstr x0,[x8]\nstr x1,[x3,x2,lsl #3]\n"
                    "ldr x1,[x8]\nldr x0,[x3,x2,lsl #3]", 1});
  // Same nominal stride, but different widths, transfer ordering or
  // privilege. None is a uniform array of ordinary scalar elements.
  const auto incompatible = probes.size();
  probes.push_back({"add x8,x3,x2,lsl #2\nldr w0,[x8]\nldrh w1,[x8]"});
  probes.push_back({"add x8,x3,x2,lsl #2\nldr w0,[x8]\nldar w1,[x8]"});
  probes.push_back({"add x8,x3,x2,lsl #2\nldr w0,[x8]\nldtr w1,[x8]"});
  const auto single = probes.size();
  probes.push_back({"ldrb w0,[x3,#4]\nadd w0,w0,#1\nstrb w0,[x3,#4]"});
  probes.push_back({"ldr w0,[x3]\nldr w1,[x3]"});
  probes.push_back({"str w0,[x3]\nstr w1,[x3]"});
  const Cases repeated{
      {"ldr x1,[x3,#8]\nldr x0,[x3,#8]", 1, FaultOrder::RepeatedLoad},
      {"str x0,[x3,#8]\nstr x1,[x3,#8]", 1, FaultOrder::RepeatedStore},
  };
  probes.insert(probes.end(), repeated.begin(), repeated.end());
  probes.push_back({"stur w0,[x3,#-4]\nldur w1,[x3,#-4]"});
  // Equal runtime addresses do not combine different entry slots.
  probes.push_back({"str w0,[x3]\nldr w1,[x4]"});
  const auto pair_updates = probes.size();
  probes.push_back({"ldp x0,x1,[x3]\nadd x0,x0,#1\nsub x1,x1,#2\nstp x0,x1,[x3]"});
  probes.push_back({"ldp w0,w1,[x3]\neor w1,w1,w2\nstr w1,[x3,#4]"});
  probes.push_back({"ldp x0,x1,[x3]\nadd x0,x0,#1\nsub x1,x1,#2\nstp x1,x0,[x3]"});
  const auto pair_liveness = probes.size();
  probes.push_back({"add x0,x0,#1\nadd x1,x1,#2\nldp x2,x1,[x3]\nadd x0,x0,x1"});
  probes.push_back({"add x0,x0,#1\nldp xzr,x1,[x3]\nadd x0,x0,x1"});
  for (unsigned path : {0u, 1u})
    probes.push_back({"add x0,x0,#1\ncbz x2,1f\nldp x1,x2,[x3]\n1: add x0,x0,x1", path});
  probes.push_back({"add x3,x3,#8\nldp x0,x1,[x3],#8\nsub x2,x3,x4"});
  const auto pair_values = probes.size();
  probes.push_back({"sub w1,w1,#1\nstp wzr,w1,[x3]"});
  probes.push_back({"add x0,x0,#1\nstp x0,x0,[x3]"});
  probes.push_back({"add x0,x0,#1\nstp x0,xzr,[x3,#8]!"});
  for (unsigned path : {0u, 1u})
    probes.push_back({"add x0,x0,#1\ncbz x2,1f\nsub x0,x0,#2\n1: stp x0,x1,[x3]", path});
  const auto pairs = probes.size();
  const Cases pair_transfers{
      {.body = "ldp x0,x1,[x3]", .faults = FaultOrder::PairLoad, .field_bits = 64, .result_bits = 64},
      {.body = "ldpsw x0,x1,[x3,#4]", .faults = FaultOrder::PairLoad, .field_bits = 32,
       .result_bits = 64, .transfer_offset = 4},
      {.body = "stp w0,w1,[x3,#4]", .faults = FaultOrder::PairStore, .field_bits = 32, .transfer_offset = 4},
      {.body = "ldp w0,w1,[x3],#8", .faults = FaultOrder::PairLoad, .field_bits = 32,
       .result_bits = 32, .pair_writeback = 8},
      {.body = "ldp x0,x1,[x3],#-16", .faults = FaultOrder::PairLoad, .field_bits = 64,
       .result_bits = 64, .pair_writeback = -16},
      {.body = "ldpsw x0,x1,[x3,#4]!", .faults = FaultOrder::PairLoad, .field_bits = 32,
       .result_bits = 64, .transfer_offset = 4, .pair_writeback = 4},
      {.body = "ldpsw x0,x1,[x3,#4]!\nadd x0,x0,x1", .faults = FaultOrder::PairSum, .field_bits = 32,
       .result_bits = 64, .transfer_offset = 4, .pair_writeback = 4},
      {.body = "ldpsw x0,x1,[x3],#8\nadd x0,x0,x1", .faults = FaultOrder::PairSum, .field_bits = 32,
       .result_bits = 64, .pair_writeback = 8},
      {.body = "stp w0,w1,[x3],#8", .faults = FaultOrder::PairStore, .field_bits = 32, .pair_writeback = 8},
      {.body = "stp x0,x1,[x3,#8]!", .faults = FaultOrder::PairStore, .field_bits = 64,
       .transfer_offset = 8, .pair_writeback = 8},
      {.body = "add x0,x0,x2\nsub x1,x1,x2\nstp x1,x0,[x3],#16", .index = 3,
       .faults = FaultOrder::ComputedPairStore, .field_bits = 64, .pair_writeback = 16},
      {.body = "add x2,x2,#1\nldp x0,x1,[x3],#16\neor x0,x0,x2",
       .faults = FaultOrder::LiveAcrossPairLoad, .field_bits = 64, .result_bits = 64, .pair_writeback = 16},
      {.body = "add x2,x2,#1\nldpsw x0,x1,[x3,#4]!\neor x0,x0,x2",
       .faults = FaultOrder::LiveAcrossPairLoad, .field_bits = 32, .result_bits = 64,
       .transfer_offset = 4, .pair_writeback = 4},
  };
  probes.insert(probes.end(), pair_transfers.begin(), pair_transfers.end());
  Cases transfers{
      {"strb w0,[x3]\nldrsb w1,[x3]\nstr x1,[x3,#8]", 1, FaultOrder::None, 8, 32},
      {"strb w0,[x3]\nldrsb x1,[x3]\nstr x1,[x3,#8]", 1, FaultOrder::None, 8, 64},
      {"strh w0,[x3]\nldrsh w1,[x3]\nstr x1,[x3,#8]", 1, FaultOrder::None, 16, 32},
      {"strh w0,[x3]\nldrsh x1,[x3]\nstr x1,[x3,#8]", 1, FaultOrder::None, 16, 64},
      {"str w0,[x3]\nldrsw x1,[x3]\nstr x1,[x3,#8]", 1, FaultOrder::None, 32, 64},
      {"str x0,[x3]\nldr x1,[x3]\nstr x1,[x3,#8]", 1, FaultOrder::None, 64, 64},
  };
  const auto field_count = transfers.size();
  transfers.insert(transfers.end(), array_transfers.begin(), array_transfers.end());
  transfers.insert(transfers.end(), scalar_transfers.begin(), scalar_transfers.end());
  const auto check_transfers = [&](Outputs results, bool big) {
    CheckTransfers(std::span<const Probe>(transfers).first(field_count), results.first(field_count), big);
    CheckArrayTransfers(results.subspan(field_count, array_transfers.size()), big);
    CheckScalarTransfers(results.last(scalar_transfers.size()), big);
  };
  // W2 selects a record here on the odd arm. On the even arm only
  // the target applies W5 (zero). The two records contain distinct bytes.
  probes.push_back({"5: ldr w0,[x3]\nldr w8,[x3,#4]\nadd w0,w0,w8"});
  probes.push_back({"6: add x9,x3,w5,uxtw #3\nldr w0,[x9]\nldr w8,[x9,#4]\nadd w0,w0,w8"});
  const auto mixed_sites = probes.size();
  for (unsigned index : {1u, 2u})
    probes.push_back({.body = "8: tbz w2,#0,1f\nadd x3,x3,w2,uxtw #3\nb 5b\n1:",
                      .index = index, .terminator = "b 6b"});
  // The even arm passes the whole array to an already indexed wrapper.
  for (unsigned index : {1u, 2u})
    probes.push_back({.body = "9: tbz w2,#0,1f\nadd x3,x3,w2,uxtw #3\nb 5b\n1:",
                      .index = index, .terminator = "b 8b"});
  const auto header_sites = probes.size();
  for (unsigned index : {1u, 2u})
    probes.push_back({.body = "ldr w1,[x3]\nadd x3,x3,#8",
                      .index = index, .terminator = "b 9b"});
  // A local label keeps the tail edge relocation-free in the object file.
  // The first element overlaps the seeded bytes, so a doubled child offset is observable.
  probes.push_back({"7: ldr w0,[x3]\nldr w8,[x3,#4]\nadd w0,w0,w8"});
  const auto nested_start = probes.size();
  for (unsigned index : {0u, 1u})
    probes.push_back({.body = "add x8,x3,x2,lsl #4\nldr x0,[x8]\nldr w9,[x8,#8]\n"
                              "ldr w1,[x8,#12]\nadd x3,x8,#8",
                      .index = index, .terminator = "b 7b"});
  const auto update_start = probes.size();
  probes.insert(probes.end(), updates.begin(), updates.end());
  probes.insert(probes.end(), transfers.begin(), transfers.end());
  Assemble(probes, false);
  const auto output = Export(engine, probes.size(), false);
  for (const auto& [row, text] : Outputs(output).subspan(mixed_sites, 4)) {
    Require(row.contains("element_layouts") && row.at("element_layouts").size() == 1 &&
                row.at("element_layouts").at(0).at("stride_bytes") == 8 &&
                text.find("[index2]") != string::npos && text.find("[index5]") == string::npos,
            "misplaced cross-call element selection\n" + row.dump() + "\n" + text);
  }
  for (const auto& [row, text] : Outputs(output).subspan(header_sites, 2)) {
    const auto& shape = row.at("element_layouts").at(0);
    const auto header = text.find("record3.field_0.load_le(s)");
    const auto array = text.find("AddressArray<8> entries");
    const auto origin = text.find("{address3 + 8ull}", array);
    const auto call = text.find("return effect_", origin);
    Require(shape.at("stride_bytes") == 8 && shape.at("displacement") == 8 &&
                shape.at("prefix").size() == 1 && shape.at("prefix").at(0).at("bits") == 32 &&
                header < array && array < origin && origin < call && call != string::npos,
            "lost a fixed header through two downstream selections\n" + row.dump() + "\n" + text);
  }
  CheckNested(Outputs(output).subspan(nested_start, update_start - nested_start));
  CheckUpdates(Outputs(output).subspan(update_start, updates.size()));
  check_transfers(Outputs(output).last(transfers.size()), false);
  CheckFields(Outputs(output).first(fields));
  CheckIndices(Outputs(output).subspan(fields, indices.size()));
  const auto& post = output[extra].text;
  const auto publish = post.find("s.x8 = address3 + 8ull;");
  const auto load = post.find("record3.field_8.load_le(s)");
  Require(post.find("record3.field_0.store_le(s, ") < publish && publish < load &&
          load != string::npos && !output[extra].row.contains("frame_slots"), post);
  const auto& word = output[extra + 1].text;
  Require(word.find("GuestArray<32> array3{address3}") != string::npos &&
          word.find("array3[index2].load_signed_le<64>(s)") != string::npos, word);
  const auto& same = output[extra + 2].text;
  const auto store = same.find("element3.store_le(s, ");
  const auto reload = same.find("element3.load_le(s)");
  Require(same.find("const auto element3 = array3[index2];") < store &&
              same.find("array3[") == same.rfind("array3["), same);
  Require(same.find("GuestArray<64>") < store && same.find("GuestArray<64>") ==
          same.rfind("GuestArray<64>") && store < reload && reload != string::npos, same);
  for (auto i : {extra + 3, extra + 4})
    Require(output[i].text.find("AddressArray<") == string::npos &&
            output[i].text.find("GuestArray<") == string::npos, output[i].text);
  const auto& mixed = output[extra + 5].text;
  const auto signed_index = mixed.find("array3[u64(int(index2))].load_le(s)");
  const auto unsigned_index = mixed.find("const u32 index2") == string::npos
      ? mixed.find("array3[u64(u32(index2))].load_le(s)")
      : mixed.find("array3[index2].load_le(s)");
  Require(mixed.find("GuestArray<32>") < signed_index && signed_index < unsigned_index &&
          unsigned_index != string::npos && mixed.rfind("array3[") == unsigned_index, mixed);
  const auto& negative = output[extra + 6].text;
  Require(negative.find("array3[u64(int(index2))].load_le(s)") != string::npos, negative);
  const auto& reverse = output[extra + 7].text;
  const auto low = reverse.find("record3.field_0.load_le(s)");
  Require(reverse.find("record3.field_8.load_le(s)") < low && low != string::npos, reverse);
  const auto& uncertain = output[extra + 8];
  Require(!uncertain.row.contains("address_fields") && !uncertain.row.contains("field_extensions") &&
              uncertain.text.find("GuestField") == string::npos, uncertain.text);
  auto position = incompatible;
  for (const auto* method : {"s.load_le<16>(", "s.load_acquire_le<32>(", "s.load_unprivileged_le<32>("}) {
    const auto& text = output[position++].text;
    Require(text.find("GuestArray<") == string::npos && text.find("AddressArray<") == string::npos &&
                text.find("s.load_le<32>(") < text.find(method) && text.find(method) != string::npos, text);
  }
  const auto& update = output[single];
  const auto& strided = output[selections].text;
  const auto selected = strided.find("const auto element3 = array3[index2];");
  const auto written = strided.find("element3.field_8.store_le(s, ");
  const auto loaded = strided.find("element3.field_8.load_signed_le<64>(s)");
  Require(selected < written && written < loaded && loaded != string::npos &&
              strided.find("array3[") == strided.rfind("array3["), strided);
  const auto& reversed = output[selections + 1].text;
  const auto backward = reversed.find("array3[0ull - index2].load_le(s)");
  Require(reversed.find("const auto element3_1 = array3[index2];") != string::npos &&
              reversed.find("element3_1.store_le(s, ") < backward &&
              backward < reversed.rfind("element3_1.store_le(s, ") && backward != string::npos, reversed);
  const auto& alternating = output[selections + 2].text;
  Require(alternating.find("const auto element3_1 = array3[index2];") != string::npos &&
              alternating.find("const auto element3_2 = array3[0ull - index2];") != string::npos &&
              alternating.find("element3_2.store_le(s, ") < alternating.find("element3_1.store_le(s, ") &&
              alternating.find("element3_1.store_le(s, ") < alternating.find("element3_2.load_le(s)") &&
              alternating.find("element3_2.load_le(s)") < alternating.find("element3_1.load_le(s)") &&
              alternating.find("element3_1.load_le(s)") != string::npos, alternating);
  const Json updated{{"displacement", 4}, {"bits", 8}, {"read", true}, {"write", true},
                     {"uses", {{"zero_to_32", true}, {"update", true}}}};
  Require(update.row.at("parameter_layouts").at(0).at("members") == Json::array({updated}),
          update.row.dump());
  const auto write = update.text.find("field3.store_le(s, ");
  Require(update.text.find("field3.load_le(s)") < write && write != string::npos, update.text);
  for (unsigned i = 0; i < 4; ++i) {
    const auto& [row, text] = output[single + 1 + i];
    const bool load = i % 2 == 0;
    const Json member{{"displacement", i < 2 ? 0 : 8}, {"bits", i < 2 ? 32 : 64},
                      {"read", load}, {"write", !load}};
    Require(!row.contains("address_fields") &&
                row.at("parameter_layouts").at(0).at("members") == Json::array({member}), row.dump());
    const auto op = load ? "field3.load_le(s)" : "field3.store_le(s, ";
    const auto first = text.find(op);
    const auto last = text.rfind(op);
    Require(text.find("GuestField<") < first && first < last &&
                text.find(op, first + 1) == last, text);
  }
  const auto& prior = output[single + 5];
  const Json prior_member{{"displacement", -4}, {"bits", 32}, {"read", true}, {"write", true}};
  Require(prior.row.at("parameter_layouts").at(0).at("members") == Json::array({prior_member}) &&
              prior.text.find("field3.store_le(s, ") < prior.text.find("field3.load_le(s)") &&
              prior.text.find("field3.load_le(s)") != string::npos, prior.text);
  const auto& distinct = output[single + 6];
  Require(distinct.text.find("GuestField<") == string::npos && !distinct.row.contains("address_fields"),
          distinct.text);
  for (unsigned i : {0u, 1u}) {
    const auto& row = output[pair_updates + i].row;
    Require(row.at("field_updates") == Json::array({
                {{"load_offset", 0}, {"store_offset", i ? 8 : 12}}}), row.dump());
  }
  Require(!output[pair_updates + 2].row.contains("field_updates"), "swapped pair is not an update");
  for (const auto& item : Outputs(output).subspan(pair_liveness, 4))
    Require(item.text.find("value1 + ") != string::npos, item.text);
  const auto& same_pair = output[pair_values + 1].text;
  Require(same_pair.find(".address, result, result,") != string::npos &&
              same_pair.find("return result;") != string::npos, same_pair);
  for (const auto& item : Outputs(output).subspan(pair_values, pairs - pair_values)) {
    const auto start = item.text.find("s.store_pair_");
    Require(start != string::npos, item.text);
    const auto call = item.text.substr(start, item.text.find(';', start) - start);
    Require(call.find("s.x") == string::npos, item.text);
  }
  const auto check_pairs = [&](Outputs results, bool big_endian) {
    for (std::size_t i = 0; i < pair_transfers.size(); ++i) {
      const auto& probe = pair_transfers[i];
      const auto& [row, text] = results[i];
      const auto& fields = row.at("address_fields");
      const bool live = probe.faults == FaultOrder::LiveAcrossPairLoad;
      if (probe.result_bits > probe.field_bits) {
        const Json extension{{"offset", live ? 4 : 0}, {"bits", probe.field_bits},
                             {"result_bits", probe.result_bits}, {"sign", true}, {"elements", 2}};
        Require(row.at("field_extensions") == Json::array({extension}), row.dump());
      } else {
        Require(!row.contains("field_extensions"), row.dump());
      }
      const bool sum = probe.faults == FaultOrder::PairSum;
      if (sum)
        Require(text.find("u64(int(pair_at_1[0]))") != string::npos &&
                text.find("u64(int(pair_at_1[1]))") != string::npos, text);
      string operation = live || sum || probe.faults == FaultOrder::PairLoad ? "s.load_pair_" : "s.store_pair_";
      if (live)
        Require(text.find("s.x2 = value1;") < text.find(operation) &&
                    text.find(" ^ value1") != string::npos, text);
      if (probe.faults == FaultOrder::ComputedPairStore)
        Require(text.find(".address, value2, value1,") != string::npos, text);
      operation += big_endian ? "be" : "le";
      const string location = "<" + std::to_string(probe.field_bits) + ">(record3.field_" +
                              std::to_string(probe.transfer_offset) + ".address";
      Require(fields.size() == 2 && fields[0].at("displacement") == probe.transfer_offset &&
                  fields[1].at("displacement") == probe.transfer_offset + probe.field_bits / 8 &&
                  text.find(operation + location) != string::npos &&
                  text.find(operation) == text.rfind(operation), text);
    }
  };
  check_pairs(Outputs(output).subspan(pairs, pair_transfers.size()), false);
  Compare(probes, output, host, state, include);
  const auto ordinary = transfers.size();
  transfers.insert(transfers.end(), pair_transfers.begin(), pair_transfers.end());
  transfers.insert(transfers.end(), repeated.begin(), repeated.end());
  Assemble(transfers, true);
  const auto big = Export(engine, transfers.size(), true);
  check_transfers(Outputs(big).first(ordinary), true);
  check_pairs(Outputs(big).subspan(ordinary, pair_transfers.size()), true);
  for (const auto& item : Outputs(big).last(repeated.size())) {
    const auto op = item.row.at("address_inputs").at(0).at("read").get<bool>()
                        ? "field3.load_be(s)" : "field3.store_be(s, ";
    Require(item.text.find(op) < item.text.rfind(op), item.text);
  }
  Compare(transfers, big, host, state, include, true);
  std::cout << probes.size() << " little-endian address programs match QEMU\n"
            << transfers.size() << " big-endian field and array programs match the byte oracle"
            << (cli_fixture::Available("qemu-aarch64_be") ? " and QEMU\n" : " (qemu-aarch64_be missing)\n");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

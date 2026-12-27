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
        for (const auto* key : {"field_extensions", "field_updates", "indexed_accesses"}) {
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
    const auto store = text.find("array3[index2].store_" + order + "(s, ");
    const auto load = text.find(probe.field_bits == 64 ? "array3[index2].load_" + order + "(s)"
        : "array3[index2].load_signed_" + order + "<" + std::to_string(probe.result_bits) + ">(s)");
    const auto publish = text.find("s.store_" + order + "<64>(");
    Require(store < load && load < publish && publish != string::npos &&
                text.find("array3[") == store && text.find("array3[", store + 1) == load &&
                text.rfind("array3[") == load &&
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
  Require(fields == 33 && indices.size() == 58, "incomplete address probe set");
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
  // Same nominal stride, but different widths, transfer ordering or
  // privilege. None is a uniform array of ordinary scalar elements.
  const auto incompatible = probes.size();
  probes.push_back({"add x8,x3,x2,lsl #2\nldr w0,[x8]\nldrh w1,[x8]"});
  probes.push_back({"add x8,x3,x2,lsl #2\nldr w0,[x8]\nldar w1,[x8]"});
  probes.push_back({"add x8,x3,x2,lsl #2\nldr w0,[x8]\nldtr w1,[x8]"});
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
  const auto check_transfers = [&](Outputs results, bool big) {
    CheckTransfers(std::span<const Probe>(transfers).first(field_count), results.first(field_count), big);
    CheckArrayTransfers(results.subspan(field_count), big);
  };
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
  const auto store = same.find("array3[index2].store_le(s, ");
  const auto reload = same.find("array3[index2].load_le(s)");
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
  Compare(probes, output, host, state, include);
  Assemble(transfers, true);
  const auto big = Export(engine, transfers.size(), true);
  check_transfers(big, true);
  Compare(transfers, big, host, state, include, true);
  std::cout << probes.size() << " little-endian address programs match QEMU\n"
            << transfers.size() << " big-endian field and array programs match the byte oracle"
            << (cli_fixture::Available("qemu-aarch64_be") ? " and QEMU\n" : " (qemu-aarch64_be missing)\n");
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

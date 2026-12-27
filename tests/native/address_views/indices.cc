// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "contract.h"

#include <cstdint>
#include <iterator>
#include <string_view>

namespace address_views {
namespace {
using cli_fixture::Require;

struct Access {
  unsigned offset;
  int displacement;
  unsigned width;  // Zero means that the original index is not proven.
  bool sign_extend, subtract;
  std::uint64_t stride;
};

struct IndexedStore {
  const char* body;
  std::uint64_t index;
  Access expected;
};

constexpr IndexedStore stores[] = {
    // Compare fused and split extensions, including high bits discarded by W reads.
    {"str x0,[x3,w2,sxtw #3]", 0xffffffff, {0, 0, 32, true, false, 8}},
    {"add x8,x3,w2,sxtw #3\nstr x0,[x8]", 0xffffffff, {4, 0, 32, true, false, 8}},
    {"str x0,[x3,w2,uxtw #3]", 0xf000000000000001ull, {0, 0, 32, false, false, 8}},
    {"sub x8,x3,w2,uxtw #3\nstr x0,[x8,#8]", 0xf000000000000001ull, {4, 8, 32, false, true, 8}},
    {"add x8,x3,x2,lsl #3\nadd x8,x8,#8\nstr x0,[x8]", 1, {8, 8, 64, false, false, 8}},
    {"mov x9,x2\nadd x8,x3,w9,sxtw #3\nmov x2,#0\nstr x0,[x8]", 0xffffffff,
     {12, 0, 32, true, false, 8}},
    {"cbz x0,1f\nadd x8,x3,x2,lsl #3\nb 2f\n1: add x8,x3,x2,lsl #3\n2: str x0,[x8]",
     1, {16, 0, 64, false, false, 8}},
    {"cbz x0,1f\nadd x8,x3,x2,lsl #3\nb 2f\n1: add x8,x3,x2,lsl #2\n2: str x0,[x8]", 1, {}},
    {"cbz x0,1f\nadd x8,x3,w2,uxtw #3\nb 2f\n1: add x8,x3,w2,sxtw #3\n2: str x0,[x8]", 1, {}},
    {"add x8,x3,x2,lsl #3\nadd x8,x8,x2,lsl #3\nstr x0,[x8]", 1, {}},

    // Constant offsets can move between address arithmetic and the store.
    {"add x8,x3,x2,lsl #3\nmov x9,#1\nstr x0,[x8,x9,lsl #3]",
     0, {8, 8, 64, false, false, 8}},
    {"add x8,x3,x2,lsl #3\nmov w9,#-1\nstr x0,[x8,w9,sxtw #3]",
     1, {8, -8, 64, false, false, 8}},
    {"mov x9,#1\nadd x8,x3,x2,lsl #3\nadd x8,x8,x9,lsl #3\nstr x0,[x8]",
     0, {12, 8, 64, false, false, 8}},
    {"mov x9,#8\nadd x8,x3,x2,lsl #3\nsub x8,x8,x9\nstr x0,[x8]",
     1, {12, -8, 64, false, false, 8}},
    {"add x8,x3,x2,lsl #3\nadd x9,x3,x2,lsl #3\ncsel x8,x8,x9,eq\nstr x0,[x8]",
     1, {12, 0, 64, false, false, 8}},
    {"add x8,x3,x2,lsl #3\nadd x9,x3,x2,lsl #2\ncsel x8,x8,x9,eq\nstr x0,[x8]",
     0, {}},

    // Preserve the placement of truncation and reject changing loop indices.
    {"lsl x8,x2,#3\nstr x0,[x3,x8]", 1, {4, 0, 64, false, false, 8}},
    {"lsl x8,x2,#1\nadd x9,x3,x8,lsl #2\nstr x0,[x9]",
     1, {8, 0, 64, false, false, 8}},
    {"sxtw x8,w2\nlsl x8,x8,#3\nadd x9,x8,x3\nstr x0,[x9]",
     0xffffffff, {12, 0, 32, true, false, 8}},
    {"ubfx x8,x2,#0,#32\nsub x9,x3,x8,lsl #3\nstr x0,[x9]",
     0xf000000000000001ull, {8, 0, 32, false, true, 8}},
    {"sbfiz x8,x2,#3,#16\nstr x0,[x3,x8]",
     0xffff, {4, 0, 16, true, false, 8}},
    {"ubfiz x8,x2,#3,#8\nstr x0,[x3,x8]",
     0x101, {4, 0, 8, false, false, 8}},
    {"add x8,x2,#1\nstr x0,[x3,x8,lsl #3]",
     0xffffffffffffffffull, {4, 8, 64, false, false, 8}},
    {"add x8,x2,#1\nsub x9,x3,x8,lsl #3\nstr x0,[x9]",
     0, {8, -8, 64, false, true, 8}},
    {"sxtw x8,w2\nadd x8,x8,#1\nlsl x8,x8,#3\nstr x0,[x3,x8]",
     0xffffffff, {12, 8, 32, true, false, 8}},
    {"cbz x0,1f\nadd x8,x3,w2,sxtw #3\nb 2f\n"
     "1: sxtw x8,w2\nadd x8,x3,x8,lsl #3\n2: str x0,[x8]",
     1, {20, 0, 32, true, false, 8}},
    {"lsl x8,x2,#3\nmov x9,#2\n1: str x0,[x3,x8]\nadd x8,x8,#0\n"
     "sub x9,x9,#1\ncbnz x9,1b", 1, {8, 0, 64, false, false, 8}},
    {"lsl x8,x2,#3\nmov x9,#2\n1: str x0,[x3,x8]\nadd x8,x8,#8\n"
     "sub x9,x9,#1\ncbnz x9,1b", 0, {}},
    {"add x8,x2,#1\nstr x0,[x3,w8,uxtw #3]", 0xffffffff, {}},
    {"add x8,x2,#1\nsxtw x8,w8\nstr x0,[x3,x8,lsl #3]", 0xffffffff, {}},
    {"lsl w8,w2,#3\nstr x0,[x3,x8]", 0x20000001, {}},
    {"lsl x8,x2,#63\nlsl x8,x8,#1\nstr x0,[x3,x8]", 1, {}},
    {"cbz x0,1f\nsxtw x8,w2\nb 2f\n1: ubfx x8,x2,#0,#32\n"
     "2: str x0,[x3,x8,lsl #3]", 1, {}},

    // Variable shifts, widening multiplies and multiply-adds.
    {"mov x9,#67\nlsl x8,x2,x9\nstr x0,[x3,x8]",
     1, {8, 0, 64, false, false, 8}},
    {"mov x9,#8\nmadd x8,x2,x9,x3\nstr x0,[x8]",
     1, {8, 0, 64, false, false, 8}},
    {"mov x9,#8\nmsub x8,x9,x2,x3\nstr x0,[x8]",
     1, {8, 0, 64, false, true, 8}},
    {"mov w9,#-8\nsmaddl x8,w2,w9,x3\nstr x0,[x8]",
     0xffffffff, {8, 0, 32, true, true, 8}},
    {"mov w9,#8\numaddl x8,w9,w2,x3\nstr x0,[x8]",
     0xf000000000000001ull, {8, 0, 32, false, false, 8}},
    {"mov x9,#8\nmul x8,x2,x9\nstr x0,[x3,x8]",
     1, {8, 0, 64, false, false, 8}},
    {"mov x9,#8\nadd x8,x2,#1\nmadd x8,x8,x9,x3\nstr x0,[x8]",
     0, {12, 8, 64, false, false, 8}},
    {"mov x9,#3\nmadd x8,x2,x9,x3\nstr x0,[x8]", 1, {8, 0, 64, false, false, 3}},
    {"madd x8,x2,x1,x3\nstr x0,[x8]", 0, {}},
    {"mov x9,#8\nadd x8,x3,x2,lsl #3\nmadd x8,x2,x9,x8\nstr x0,[x8]", 0, {}},

    // Keep the full stride through modular arithmetic and control-flow joins.
    {"mov x9,#12\nmadd x8,x2,x9,x3\nstr x0,[x8]", 1, {8, 0, 64, false, false, 12}},
    {"mov x9,#0x100000000\nadd x9,x9,#12\nmadd x8,x2,x9,x3\nstr x0,[x8]",
     0, {12, 0, 64, false, false, 0x10000000cull}},
    {"mov x9,#0x8000000000000000\nmadd x8,x2,x9,x3\nstr x0,[x8]",
     2, {8, 0, 64, false, false, 1ull << 63}},
    {"mov x9,#0x8000000000000000\nadd x9,x9,#3\nmul x8,x2,x9\n"
     "add x8,x3,x8,lsl #2\nstr x0,[x8]", 1, {16, 0, 64, false, false, 12}},
    {"mov x9,#24\nmsub x8,x9,x2,x3\nstr x0,[x8]", 0, {8, 0, 64, false, true, 24}},
    {"mov w9,#-12\nsmaddl x8,w2,w9,x3\nstr x0,[x8]",
     0xffffffff, {8, 0, 32, true, true, 12}},
    {"mov w9,#12\numaddl x8,w2,w9,x3\nstr x0,[x8]",
     0x100000001ull, {8, 0, 32, false, false, 12}},
    {"add x8,x2,x2,lsl #1\nadd x8,x3,x8,lsl #2\nstr x0,[x8]",
     1, {8, 0, 64, false, false, 12}},
    {"add x8,x2,x2,lsl #1\nstr x0,[x3,x8,lsl #3]",
     1, {4, 0, 64, false, false, 24}},
    {"sub x8,x2,x2,lsl #2\nadd x8,x3,x8,lsl #2\nstr x0,[x8]",
     1, {8, 0, 64, false, true, 12}},
    {"mov x9,#3\nadd x8,x2,#1\nmul x8,x8,x9\nadd x8,x3,x8,lsl #2\nstr x0,[x8]",
     0xffffffffffffffffull, {16, 12, 64, false, false, 12}},
    {"cbz x0,1f\nmov x9,#12\nmadd x8,x2,x9,x3\nb 2f\n"
     "1: add x8,x2,x2,lsl #1\nadd x8,x3,x8,lsl #2\n2: str x0,[x8]",
     1, {24, 0, 64, false, false, 12}},
    {"cbz x0,1f\nmov x9,#12\nb 2f\n1: mov x9,#20\n2: madd x8,x2,x9,x3\nstr x0,[x8]",
     1, {}},
    {"mov x9,#0\nmadd x8,x2,x9,x3\nstr x0,[x8]", 1, {}},
    {"add x8,x2,w2,sxtw #1\nstr x0,[x3,x8,lsl #3]", 1, {}},
    {"add x8,x3,x2,lsl #4\nstr x0,[x8,#8]", 0, {4, 8, 64, false, false, 16}},
    {"sub x8,x3,x2,lsl #4\nadd x8,x8,#8\nstr x0,[x8]", 1, {8, 8, 64, false, true, 16}},
    {"add x8,x3,x2,lsl #4\nadd x8,x8,#4\nstur x0,[x8,#4]", 0, {8, 8, 64, false, false, 16}},
    {"add x8,x3,x2,lsl #4\nstur x0,[x8,#12]", 0, {4, 12, 64, false, false, 16}},
};
static_assert(std::size(stores) == 62);

string IndexOperand(const Access& access) {
  if (access.width == 64) return "index2";
  if (access.width == 32) return access.sign_extend ? "u64(int(index2))" : "u64(u32(index2))";
  if (access.width == 16 && access.sign_extend) return "u64(short(index2))";
  Require(access.width == 8 && !access.sign_extend, "unexpected index width");
  return "(index2 & 255ull)";
}

bool FitsStep(const Access& access) {
  return access.displacement >= 0 && std::uint64_t(access.displacement) + 8 <= access.stride;
}

bool MatchesAddress(const Access& access, std::string_view address, const string& text) {
  const auto index = IndexOperand(access);
  if (FitsStep(access)) {
    const auto stride = std::to_string(access.stride) + (access.stride > INT64_MAX ? "ull" : "");
    const auto type = access.displacement ? "InputElement3" : "abcd::native::GuestField<64>";
    const string array = access.stride == 8 ? "GuestArray<64>" : "AddressArray<" + stride + ", " + type + ">";
    if (text.find("const abcd::native::" + array + " array3{address3};") == string::npos) return false;
    if (access.displacement) {
      const auto delta = std::to_string(access.displacement);
      const auto suffix = ".field_" + delta;
      if (!address.ends_with(suffix) ||
          text.find("GuestField<64> field_" + delta + "{address + " + delta + "ull};") == string::npos)
        return false;
      address.remove_suffix(suffix.size());
    }
    if (!access.subtract) return address == "array3[" + index + "]";
    return address == "array3[-" + index + "]" || address == "array3[-(" + index + ")]" ||
           address == "array3[0ull - " + index + "]";
  }
  string expected = access.subtract ? "address3 - " : "address3 + ";
  expected += index + " * " + std::to_string(access.stride) + "ull";
  if (access.displacement > 0)
    expected += " + " + std::to_string(access.displacement) + "ull";
  if (access.displacement < 0)
    expected += " - " + std::to_string(-access.displacement) + "ull";
  return address == expected && text.find("AddressArray<") == string::npos &&
         text.find("GuestArray<") == string::npos;
}
}  // namespace

Cases Indices() {
  Cases cases;
  cases.reserve(std::size(stores));
  for (const auto& store : stores) cases.push_back({store.body, store.index});
  return cases;
}

void CheckIndices(Outputs output) {
  Require(output.size() == std::size(stores), "incomplete indexed store set");
  constexpr std::string_view raw = "s.store_le<64>(";
  constexpr std::string_view typed = ".store_le(s, ";
  for (std::size_t i = 0; i < output.size(); ++i) {
    const auto& [row, text] = output[i];
    const auto& access = stores[i].expected;
    const string context = "indexed store " + std::to_string(i) + "\n" + stores[i].body + "\n";
    Require(row.value("frame_slots", Json::array()) == Json::array(), context + row.dump());
    const auto store = text.find(".store_");
    Require(store != string::npos && store == text.rfind(".store_"), context + text);
    if (!access.width) {
      Require(!row.contains("indexed_accesses") && text.find("const u64 index2") == string::npos &&
                  text.find("AddressArray<") == string::npos && text.find("GuestArray<") == string::npos &&
                  text.find(raw) != string::npos,
              context + row.dump() + "\n" + text);
      continue;
    }

    const Json expected = Json::array({{{"offset", access.offset},
                                        {"displacement", access.displacement},
                                        {"base_register", 3},
                                        {"index_register", 2},
                                        {"index_bits", access.width},
                                        {"sign_extend", access.sign_extend},
                                        {"subtract", access.subtract},
                                        {"stride_bytes", access.stride},
                                        {"element_bits", 64}}});
    Require(row.contains("indexed_accesses") && row.at("indexed_accesses") == expected,
            context + row.dump());
    // A direct W-indexed STR can receive the entry word as a typed writer
    // parameter. Split address calculations capture the whole X2 snapshot.
    const bool writer = access.offset == 0 && access.width == 32 &&
                        text.find("void write_") != string::npos &&
                        text.find("const u64 address3, const u32 index2, const u64 input0)") !=
                            string::npos &&
                        text.find("(s, s.x3, u32(s.x2), s.x0);") != string::npos;
    Require(writer || text.find("const u64 index2 = s.x2;") != string::npos, context + text);
    const std::string_view code = text;
    if (FitsStep(access)) {
      const auto begin = code.find("array3[");
      Require(begin < store && begin == code.rfind("array3[") && code.substr(store).starts_with(typed) &&
                  MatchesAddress(access, code.substr(begin, store - begin), text), context + text);
    } else {
      const auto site = code.find(raw);
      Require(site != code.npos, context + text);
      const auto begin = site + raw.size();
      const auto end = code.find(',', begin);
      Require(end != code.npos && MatchesAddress(access, code.substr(begin, end - begin), text),
              context + text);
    }
  }
}
}  // namespace address_views

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "contract.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <map>
#include <span>
#include <string_view>
#include <tuple>

namespace address_views {
namespace {
using cli_fixture::Require;
using std::string_view;
using std::to_string;

constexpr string_view shared =
    "sub sp,sp,#16\nmov x8,sp\nmov x9,#1\nstr x0,[x8,x9,lsl #3]\n"
    "ldr x1,[x3,x9,lsl #3]\nldr x2,[x8,#8]\nadd sp,sp,#16";

constexpr string_view folded[]{
    "mov x9,#2\nstr w1,[x3,x9,lsl #2]\nldr x1,[x3,xzr]\nldr w0,[x3,#8]",
    "mov w9,#-1\nadd x8,x3,#12\nstr w1,[x8,w9,sxtw #2]\nldr x1,[x3]\nldr w0,[x3,#8]",
    "mov x9,#8\nstr w1,[x3,x9]\nldr x1,[x3]\nldr w9,[x3,x9]",
    "cbz x0,1f\nmov x9,#2\nb 2f\n1: mov x9,#2\n2: str w1,[x3,w9,uxtw #2]\n"
    "ldr x1,[x3]\nldr w0,[x3,#8]",
};

constexpr string_view dynamic[]{
    "cbz x0,1f\nmov x9,#2\nb 2f\n1: mov x9,#3\n2: str w1,[x3,x9,lsl #2]\n"
    "ldr x1,[x3]\nldr w0,[x3,#8]",
    "mov x9,#2\n1: str w1,[x3,x9,lsl #2]\nsub x9,x9,#1\ncbnz x9,1b\n"
    "ldr x1,[x3]\nldr w0,[x3,#8]",
    "add x8,x3,x2,lsl #3\nstr w1,[x8,x2,lsl #2]\nldr w0,[x8,#4]",
};

// Equal runtime addresses do not prove equal entry origins. Overlapping
// ranges, pairs and ordered transfers also constrain eligible fields.
constexpr string_view records[]{
    "str w1,[x3,#8]\nldr x1,[x3]\nldr w0,[x3,#8]",
    "add x8,x3,#8\nstr w1,[x8]\nldr x1,[x3]\nldr w0,[x3,#8]",
    "mov x8,x3\nldr x1,[x8],#8\nstr w1,[x8]\nldr w0,[x3,#8]",
    "mov x8,x3\nldr x1,[x3]\nstr w1,[x8,#8]!\nldr w0,[x8]",
    "mov x8,x3\nmov x2,#2\n1: ldr w0,[x8],#4\nsub x2,x2,#1\ncbnz x2,1b\nldr w1,[x3]",
    "ldr w0,[x3]\nldur w1,[x3,#3]\nldur w2,[x3,#6]\nldr w0,[x3,#12]",
    "ldr w0,[x3]\nldr w1,[x3,#8]\nldp x0,x1,[x3]",
    "ldr w0,[x3]\nldr w1,[x3,#8]\nldrb w0,[x3,x2]",
    "ldr w0,[x3]\nldr w1,[x4,#8]",
    "ldr w0,[x3]\nldar w1,[x3]\nldr w1,[x3,#8]",
    "ldr x0,[x3]\nldr w1,[x3]\nldrh w1,[x3,#8]\nldrb w0,[x3,#10]",
};

constexpr string_view stride12[]{
    "mov x9,#12\nmadd x8,x2,x9,x3\nstr w1,[x8,#8]\nldr x0,[x8]\nldr w1,[x8,#8]",
    "add x8,x2,x2,lsl #1\nadd x8,x3,x8,lsl #2\nstr w1,[x8,#8]\nldr x0,[x8]\nldr w1,[x8,#8]",
    "mov x9,#12\nmadd x8,x2,x9,x3\nldr x0,[x8]\nldr x1,[x8,#8]",
};

constexpr string_view stride8[]{
    "add x8,x3,x2,lsl #3\nstr w1,[x8,#4]\nldr w0,[x8]\nldr w1,[x8,#4]",
    "add x8,x3,w2,sxtw #3\nmov x2,#0\nstr w1,[x8,#4]\nldr w0,[x8]\nldr w1,[x8,#4]",
    "sub x8,x3,x2,lsl #3\nstr w1,[x8,#4]\nldr w0,[x8]\nldr w1,[x8,#4]",
    "add x8,x3,x2,lsl #3\nldr w0,[x8]\nldrh w1,[x8,#4]\nldrh w2,[x8,#6]",
    "add x8,x3,x2,lsl #3\nldr w0,[x8]\nldr w1,[x8,#4]\nldrb w2,[x8,#8]",
    "add x8,x3,x2,lsl #3\nldr w0,[x8]\nldr w1,[x8,#4]\nldurh w2,[x8,#7]",
    "add x8,x3,x2,lsl #3\nldr w0,[x8]\nldr w1,[x8,#4]\nldrb w2,[x3]",
    "add x8,x3,w2,sxtw #3\nadd x9,x3,w2,uxtw #3\nldr w0,[x8]\nldr w1,[x9,#4]",
    "add x8,x3,x2,lsl #3\nsub x9,x3,x2,lsl #3\nldr w0,[x8]\nldr w1,[x9,#4]",
    "add x8,x3,x2,lsl #3\nadd x9,x3,x2,lsl #2\nldr w0,[x8]\nldr w1,[x9,#4]",
    "add x8,x3,x2,lsl #3\nldr w0,[x8]\nldr w1,[x8,#4]\nldur w2,[x8,#1]",
};

constexpr auto count = 1 + std::size(folded) + std::size(dynamic) + std::size(records) +
                       std::size(stride12) + std::size(stride8);

Json Field(unsigned displacement, unsigned bits, unsigned stores = 0) {
  return {{"base_register", 3}, {"displacement", displacement}, {"bits", bits},
          {"loads", 1}, {"stores", stores}};
}

std::size_t Count(string_view text, string_view token) {
  std::size_t matches = 0;
  for (auto at = text.find(token); at != text.npos; at = text.find(token, at + token.size()))
    ++matches;
  return matches;
}

void Ordered(const string& text, std::initializer_list<string_view> parts) {
  std::size_t start = 0;
  for (auto part : parts) {
    const auto at = text.find(part, start);
    Require(at != string::npos, text);
    start = at + part.size();
  }
}

void NoRecord(const Recovered& output, std::initializer_list<string_view> accesses) {
  Require(!output.row.contains("address_fields"), output.row.dump());
  const auto& text = output.text;
  Require(text.find(".field_") == string::npos && text.find("field3_at_") == string::npos &&
          text.find("element3_address") == string::npos && text.find("InputElement3") == string::npos, text);
  Require(Count(text, "s.load_") + Count(text, "s.store_") == accesses.size(), text);
  Ordered(text, accesses);
}

void SetIndex(Json& fields, unsigned stride, bool sign = false, bool subtract = false) {
  const Json term{{"index_register", 2}, {"index_bits", sign ? 32 : 64},
                  {"sign_extend", sign}, {"subtract", subtract}, {"stride_bytes", stride}};
  for (auto& field : fields) field.update(term);
}

// A view binds addresses once. Every transfer remains a separate callback,
// including the store and the later reload of the very same field.
void CheckRecord(const Recovered& output, Json fields, unsigned stride = 0,
                 bool sign = false, bool subtract = false) {
  const auto& [row, text] = output;
  if (stride) {
    SetIndex(fields, stride, sign, subtract);
    const auto at = text.find("array3[");
    if (sign)
      Require(text.find("array3[u64(int(index2))]") == at, text);
    else if (subtract)
      Require(text.find("array3[-index2]") == at || text.find("array3[0ull - index2]") == at, text);
    else
      Require(text.find("array3[index2]") == at, text);
  }
  Require(row.at("address_fields") == fields, row.dump());
  std::size_t loads = 0, stores = 0;
  for (const auto& field : fields) {
    const auto name = "record3.field_" + to_string(field.at("displacement").get<unsigned>());
    const auto reads = field.at("loads").get<unsigned>();
    const auto writes = field.at("stores").get<unsigned>();
    Require(Count(text, name) == reads + writes &&
            Count(text, name + ".load_le(s)") == reads &&
            Count(text, name + ".store_le(s, ") == writes, text);
    loads += reads;
    stores += writes;
  }
  Require(Count(text, "record3") == 1 + loads + stores + (stride ? Count(text, "record3.address") : 0) &&
          Count(text, "record3.field_") == loads + stores &&
          text.find("record3") < text.find("record3.field_"), text);
}

void CheckPair(const Recovered& output, unsigned stride = 0) {
  CheckRecord(output, Json::array({Field(0, 64), Field(8, 32, 1)}), stride);
  Require(Count(output.text, ".load_") == 2 && Count(output.text, ".store_") == 1, output.text);
}
}  // namespace

static bool SameSelection(const Json& accesses) {
  return accesses.size() > 1 && std::ranges::all_of(accesses, [&](const auto& access) {
    for (const auto key : {"index_register", "index_bits", "sign_extend", "subtract"})
      if (access.at(key) != accesses.front().at(key)) return false;
    return true;
  });
}

void CheckView(const Recovered& output, bool big) {
  const auto& [row, text] = output;
  constexpr string_view header = "#include \"abcd/native/guest_field.h\"";
  constexpr string_view array = "#include \"abcd/native/address_array.h\"";
  const string suffix = big ? "be" : "le";
  if (!row.contains("address_fields")) {
    Require(!row.contains("field_extensions") && !row.contains("field_updates"), row.dump());
    if (row.contains("indexed_accesses") && Count(text, "GuestField<")) {
      const auto& accesses = row.at("indexed_accesses");
      const auto& first = accesses.at(0);
      const auto bits = first.at("element_bits").get<unsigned>();
      const auto stride = first.at("stride_bytes").get<std::uint64_t>();
      const auto offset = first.at("displacement").get<std::int64_t>();
      Require(offset >= 0 && stride > bits / 8 && std::uint64_t(offset) <= stride - bits / 8, row.dump());
      for (const auto& access : accesses)
        Require(access.at("base_register") == 3 && access.at("displacement") == offset &&
                    access.at("element_bits") == bits && access.at("stride_bytes") == stride, row.dump());
      const bool shared = SameSelection(accesses);
      const string owner = shared ? "element3" : "]";
      const auto member = offset ? owner + ".field_" + to_string(offset) : owner;
      Require(Count(text, header) == 1 && Count(text, array) == 1 && !Count(text, "record3") &&
                  !Count(text, "GuestArray<") && Count(text, "GuestField<" + to_string(bits) + ">") == 1 &&
                  Count(text, "array3[") == (shared ? 1 : accesses.size()) &&
                  Count(text, "const auto element3 = array3[") == std::size_t(shared) &&
                  Count(text, member + ".load_" + suffix) + Count(text, member + ".store_" + suffix) +
                      Count(text, member + ".load_signed_" + suffix) == accesses.size(), text);
      Ordered(text, {array, header, "AddressArray<", "array3["});
      return;
    }
    Require(!Count(text, ".field_") && !Count(text, "InputElement3"), text);
    if (Count(text, "GuestField<") || Count(text, "field3.")) {
      // A scalar view is anchored at the entry itself, with its offset
      // carried by the sole locally observed member, never by a record.
      Require(!row.contains("indexed_accesses") && !Count(text, "record3") &&
                  !Count(text, "GuestArray<") && Count(text, "GuestField<") == 1 &&
                  Count(text, header) == 1, text);
      const auto& layout = row.at("parameter_layouts").at(0);
      const auto& members = layout.at("members");
      Require(layout.at("base_register") == 3 && layout.at("displacement") == 0 &&
                  !layout.contains("index_register") && layout.at("through_call") == false &&
                  members.size() == 1, row.dump());
      const auto& member = members.front();
      const auto offset = member.at("displacement").get<std::int64_t>();
      const auto bits = member.at("bits").get<unsigned>();
      const auto delta = offset < 0 ? " - " + to_string(0ull - static_cast<std::uint64_t>(offset)) + "ull"
                                    : offset ? " + " + to_string(offset) + "ull" : "";
      const auto declaration = "const abcd::native::GuestField<" + to_string(bits) +
                               "> field3{address3" + delta + "};";
      Ordered(text, {header, declaration, "field3."});
      const auto loads = Count(text, "field3.load_" + suffix + "(s)") +
                         Count(text, "field3.load_signed_" + suffix + "<32>(s)") +
                         Count(text, "field3.load_signed_" + suffix + "<64>(s)");
      const auto stores = Count(text, "field3.store_" + suffix + "(s, ");
      Require(loads + stores == 2 && Count(text, "field3.") == 2 &&
                  member.at("read") == (loads != 0) && member.at("write") == (stores != 0), text);
      return;
    }
    if (!Count(text, "GuestArray<")) {
      Require(!Count(text, header), text);
      return;
    }
    // These probes have one entry base. Different index extensions may
    // share its element width, but each transfer keeps its own subscript.
    const auto& accesses = row.at("indexed_accesses");
    Require(!accesses.empty(), row.dump());
    const auto bits = accesses.front().at("element_bits").get<unsigned>();
    for (const auto& access : accesses)
      Require(access.at("base_register") == 3 && access.at("index_register") == 2 &&
                  access.at("displacement") == 0 &&
                  access.at("element_bits") == bits && access.at("stride_bytes") == bits / 8,
              row.dump());
    const auto declaration = "const abcd::native::GuestArray<" + to_string(bits) + "> array3{address3};";
    Require(Count(text, header) == 1 && Count(text, "GuestArray<") == 1 &&
                Count(text, declaration) == 1 && !Count(text, "AddressArray<"), text);
    Ordered(text, {header, declaration, "array3["});
    std::map<std::tuple<unsigned, bool, bool>, std::size_t> counts;
    for (const auto& access : accesses)
      ++counts[{access.at("index_bits").get<unsigned>(), access.at("sign_extend").get<bool>(),
                access.at("subtract").get<bool>()}];
    auto transfers = [&](const string& owner) {
      return Count(text, owner + ".load_" + suffix + "(s)") + Count(text, owner + ".store_" + suffix + "(s, ") +
             Count(text, owner + ".load_signed_" + suffix + "<32>(s)") +
             Count(text, owner + ".load_signed_" + suffix + "<64>(s)");
    };
    std::size_t singles = 0, groups = 0;
    for (const auto& [key, count] : counts) {
      if (count == 1) {
        ++singles;
        continue;
      }
      ++groups;
      const string owner = counts.size() == 1 ? "element3" : "element3_" + to_string(groups);
      Require(Count(text, "const auto " + owner + " = array3[") == 1 && transfers(owner) == count, text);
    }
    Require(Count(text, "array3[") == counts.size() && transfers("]") == singles, text);
    return;
  }
  Require(!Count(text, "GuestArray<"), text);
  // Check each translation unit before concatenation can hide a missing include.
  const auto& fields = row.at("address_fields");
  const auto include = text.find(header);
  Require(!fields.empty() && Count(text, header) == 1 && include < text.find("GuestField<") &&
              Count(text, "GuestField<") == fields.size(), text);
  if (text.find("AddressArray<") != string::npos)
    Require(Count(text, array) == 1 && text.find(array) < include, text);
  std::size_t signed_loads = 0;
  if (row.contains("field_extensions")) {
    const auto& extensions = row.at("field_extensions");
    Require(extensions.is_array() && !extensions.empty(), row.dump());
    for (const auto& extension : extensions) {
      // A pair performs one ordered request and extends its two results
      // separately, without using the scalar GuestField helper.
      if (!extension.contains("elements")) {
        signed_loads += extension.at("sign").get<bool>();
        continue;
      }
      Require(extension.at("elements") == 2 && extension.at("sign") == true &&
              extension.at("bits") == 32 && extension.at("result_bits") == 64 &&
              Count(text, "s.load_pair_" + suffix + "<32>("), row.dump());
    }
  }
  Require(Count(text, ".load_signed_" + suffix + "<") == signed_loads, text);
  const bool indexed = fields.front().contains("index_register");
  const bool nested = row.contains("subobjects");
  Require(!nested || indexed, row.dump());
  if (indexed) {
    Require(Count(text, "InputElement3") == 2 && Count(text, "array3") == 2 &&
                Count(text, "array3[") == 1 && !Count(text, "element3_address") &&
                Count(text, "const auto record3 = array3[") == 1, text);
  } else {
    Require(!Count(text, "InputElement3"), text);
  }
  string declaration = indexed ? "struct InputElement3 {\n    u64 address;" : "const struct {";
  string values;
  for (const auto& field : fields) {
    Require(field.at("base_register") == 3, row.dump());
    const auto offset = field.at("displacement").get<unsigned>();
    Require(field.contains("index_register") == indexed, row.dump());
    const bool child = nested && offset >= 8;
    if (child && offset == 8) declaration += "\n    struct {\n      u64 address;";
    const auto relative = child ? offset - 8 : offset;
    const string member = "field_" + to_string(relative);
    declaration += child ? "\n      " : "\n    ";
    declaration += "abcd::native::GuestField<" + to_string(field.at("bits").get<unsigned>()) +
                   "> " + member;
    const string delta = relative ? " + " + to_string(relative) + "ull" : "";
    if (indexed) {
      declaration += "{address" + delta + "};";
    } else {
      declaration += ";";
      if (!values.empty()) values += ", ";
      values += "{address3" + delta + "}";
    }
    const string target = (child ? "record3.child_8." : "record3.") + member + ".";
    const auto loads = Count(text, target + "load_" + suffix + "(s)") +
                       Count(text, target + "load_signed_" + suffix + "<32>(s)") +
                       Count(text, target + "load_signed_" + suffix + "<64>(s)");
    const auto stores = Count(text, target + "store_" + suffix + "(s, ");
    // The two adjacent fields of a pair share one request at the lower
    // address. Check both intervals rather than demanding scalar calls.
    const auto paired = [&](const string& action) {
      const auto bits = field.at("bits").get<unsigned>();
      const auto prefix = "s." + action + "_pair_" + suffix + "<" + to_string(bits) + ">(record3.field_";
      auto count = Count(text, prefix + to_string(offset) + ".address,");
      if (offset >= bits / 8)
        count += Count(text, prefix + to_string(offset - bits / 8) + ".address,");
      return count;
    };
    Require(loads + paired("load") == field.at("loads").get<unsigned>() &&
                stores + paired("store") == field.at("stores").get<unsigned>(),
            text);
  }
  if (indexed) {
    if (nested) declaration += "\n    } child_8{address + 8ull};";
    declaration += "\n  };";
    const auto stride = fields.front().at("stride_bytes").get<unsigned>();
    Ordered(text, {declaration, "const abcd::native::AddressArray<" + to_string(stride) +
                                ", InputElement3> array3{address3};",
                   "const auto record3 = array3[", "record3.field_"});
  } else {
    declaration += "\n  } record3{" + values + "};";
  }
  Require(Count(text, declaration) == 1 && text.find(declaration) < text.find("record3.field_"), text);
}

void CheckNested(Outputs output) {
  const Json window = Json::array({{{"base", 3}, {"displacement", 8}, {"first_member", 1},
                                    {"member_count", 2}, {"rendered", true}}});
  auto fields = Json::array({Field(0, 64), Field(8, 32), Field(12, 32)});
  SetIndex(fields, 16);
  Require(output.size() == 2, "missing nested array index probe");
  for (const auto& [row, text] : output) {
    Require(row.at("subobjects") == window && row.at("address_fields") == fields, row.dump());
    Ordered(text, {"const auto record3 = array3[index2];", "record3.address",
                   "record3.field_0.load_le(s)", "record3.child_8.field_0.load_le(s)",
                   "record3.child_8.field_4.load_le(s)", "member_8_address5 = record3.child_8.address;",
                   "s.x3 = member_8_address5;", "member_8_address5)"});
    Require(Count(text, ".load_") == 3 && !Count(text, ".store_"), text);
  }
}

void CheckTransfers(std::span<const Probe> cases, Outputs output, bool big) {
  Require(cases.size() == output.size(), "incomplete field transfer set");
  const string suffix = big ? "be" : "le";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto& [row, text] = output[i];
    const auto bits = cases[i].field_bits;
    auto last = Field(8, 64, 1);
    last["loads"] = 0;
    Require(row.at("address_fields") == Json::array({Field(0, bits, 1), last}), row.dump());
    Require(!row.contains("field_updates"), row.dump());
    string load = "record3.field_0.load_" + suffix + "(s)";
    if (bits < 64) {
      const auto result = cases[i].result_bits;
      const Json extension{{"offset", 4}, {"bits", bits}, {"result_bits", result}, {"sign", true}};
      Require(row.at("field_extensions") == Json::array({extension}), row.dump());
      load = "record3.field_0.load_signed_" + suffix + "<" + to_string(result) + ">(s)";
      Require(text.find("static_cast<signed char>") == string::npos &&
              text.find("short(" + load) == string::npos && text.find("int(" + load) == string::npos,
              text);
    } else {
      Require(!row.contains("field_extensions"), row.dump());
    }
    Require(Count(text, ".load_") == 1 && Count(text, ".store_") == 2, text);
    Ordered(text, {"record3.field_0.store_" + suffix + "(s, ", load,
                   "record3.field_8.store_" + suffix + "(s, "});
  }
}

Cases Fields() {
  Cases cases;
  cases.reserve(count);
  cases.push_back({string(shared)});
  for (auto group : {std::span<const string_view>(folded), std::span<const string_view>(dynamic),
                     std::span<const string_view>(records), std::span<const string_view>(stride12),
                     std::span<const string_view>(stride8)})
    for (auto body : group) cases.push_back({string(body)});
  return cases;
}

void CheckFields(Outputs output) {
  Require(output.size() == count, "wrong field probe count");
  const auto& first = output.front();
  const auto slots = Json::array({{{"entry_sp_offset", -8}, {"bits", 64}, {"stores", 1}, {"loads", 1}}});
  Require(first.row.at("frame_slots") == slots, first.row.dump());
  Require(Count(first.text, "stack_8_address") == 3, first.text);
  Ordered(first.text, {"s.store_le<64>(stack_8_address,", "s.load_le<64>(address3 + 8ull,",
                       "s.load_le<64>(stack_8_address,"});
  output = output.subspan(1);

  constexpr string_view store = "record3.field_8.store_le(s, ";
  constexpr string_view load = "record3.field_0.load_le(s)";
  constexpr string_view reload = "record3.field_8.load_le(s)";
  for (const auto& probe : output.first(std::size(folded))) {
    CheckPair(probe);
    const auto& row = probe.row;
    Require(!row.contains("indexed_accesses") && row.at("address_inputs").at(0).at("indexed") == false &&
            row.value("frame_slots", Json::array()) == Json::array(), row.dump());
    Ordered(probe.text, {store, load, reload});
  }
  output = output.subspan(std::size(folded));
  constexpr string_view read32 = "s.load_le<32>(";
  constexpr string_view read64 = "s.load_le<64>(";
  constexpr string_view write32 = "s.store_le<32>(";
  NoRecord(output[0], {write32, read64, read32});
  NoRecord(output[1], {write32, read64, read32});
  // Only the load has a single proven affine index. Do not move or
  // reinterpret the store through the other computed address.
  Require(!output[2].row.contains("address_fields") && Count(output[2].text, ".store_") == 1 &&
              Count(output[2].text, ".load_") == 1, output[2].text);
  Ordered(output[2].text, {write32, "array3[index2].field_4.load_le(s)"});
  output = output.subspan(std::size(dynamic));

  for (unsigned i = 0; i < std::size(records); ++i) {
    const auto& probe = output[i];
    const auto& text = probe.text;
    if (i < 4) {
      CheckPair(probe);
      // Both post-index load and pre-index store update X8 only on success.
      constexpr string_view writeback = "s.x8 = address3 + 8ull;";
      if (i == 2) Ordered(text, {load, writeback, store, reload});
      else if (i == 3) Ordered(text, {load, store, writeback, reload});
      else Ordered(text, {store, load, reload});
    } else if (i == 4) {
      NoRecord(probe, {"s.load_le<32>(s.x8,", read32});
    } else if (i == 5) {
      NoRecord(probe, {read32, read32, read32, read32});
    } else if (i == 6) {
      NoRecord(probe, {read32, read32, "s.load_pair_le<64>("});
    } else if (i == 7) {
      NoRecord(probe, {read32, read32, "s.load_le<8>("});
    } else if (i == 8) {
      NoRecord(probe, {read32, read32});
    } else if (i == 9) {
      NoRecord(probe, {read32, "s.load_acquire_le<32>(", read32});
    } else {
      // Conflicting accesses at offset zero retain their original base.
      CheckRecord(probe, Json::array({Field(8, 16), Field(10, 8)}));
      Require(probe.row.at("field_extensions") == Json::array({
                  {{"offset", 8}, {"bits", 16}, {"result_bits", 32}, {"sign", false}},
                  {{"offset", 12}, {"bits", 8}, {"result_bits", 32}, {"sign", false}}}),
              probe.row.dump());
      Require(Count(text, ".load_") == 4 && Count(text, ".store_") == 0, text);
      Ordered(text, {"s.load_le<64>(address3,", "s.load_le<32>(address3,",
                     "record3.field_8.load_le(s)", "record3.field_10.load_le(s)"});
    }
  }
  output = output.subspan(std::size(records));

  for (const auto& probe : output.first(std::size(stride12) - 1)) {
    CheckPair(probe, 12);
    Ordered(probe.text, {store, load, reload});
  }
  // The second load crosses the element boundary.
  NoRecord(output[std::size(stride12) - 1], {read64, read64});
  output = output.subspan(std::size(stride12));

  for (unsigned i = 0; i < output.size(); ++i) {
    const auto& probe = output[i];
    if (i >= 4) {
      if (i == 4 || i == 6) NoRecord(probe, {read32, read32, "s.load_le<8>("});
      else if (i == 5) NoRecord(probe, {read32, read32, "s.load_le<16>("});
      else if (i == 10) NoRecord(probe, {read32, read32, read32});
      else NoRecord(probe, {read32, read32});
      continue;
    }
    const auto& text = probe.text;
    Require(Count(text, ".load_") == (i == 3 ? 3u : 2u) &&
            Count(text, ".store_") == (i == 3 ? 0u : 1u), text);
    if (i == 3) {
      CheckRecord(probe, Json::array({Field(0, 32), Field(4, 16), Field(6, 16)}), 8);
      Ordered(text, {"record3.field_0.load_le(s)", "record3.field_4.load_le(s)",
                     "record3.field_6.load_le(s)"});
    } else {
      CheckRecord(probe, Json::array({Field(0, 32), Field(4, 32, 1)}), 8, i == 1, i == 2);
      Ordered(text, {"record3.field_4.store_le(s, ", "record3.field_0.load_le(s)",
                     "record3.field_4.load_le(s)"});
    }
  }
}
}  // namespace address_views

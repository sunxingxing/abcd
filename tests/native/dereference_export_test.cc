// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

Json Member(int displacement, unsigned bits, bool read, bool write, const char* use = nullptr) {
  Json item{{"displacement", displacement}, {"bits", bits}, {"read", read}, {"write", write}};
  if (use) item["uses"][use] = true;
  return item;
}

Json Site(unsigned definition, unsigned offset, Json member) {
  member["definition"] = definition;
  member["offset"] = offset;
  return member;
}

Json Indexed(Json site, unsigned reg, unsigned bits, bool sign, unsigned stride) {
  site.update({{"index_register", reg}, {"index_role", "physical"}, {"index_bits", bits},
               {"sign_extend", sign}, {"subtract", false}, {"stride_bytes", stride}});
  return site;
}

Json Layout(unsigned definition, unsigned stride, const Json& members) {
  return {{"definition", definition}, {"stride_bytes", stride}, {"members", members}};
}

struct Example {
  string body;
  Json sites = Json::array();
  Json layouts = Json::array();
  bool checked = false;
};
using Examples = std::map<string, Example>;

Examples Cases() {
  const auto word = Member(0, 32, true, false);
  const auto pointer = Member(8, 64, true, false, "address");
  const auto byte = Member(0, 8, true, false, "zero_to_32");
  const auto half = Member(0, 16, true, false, "sign_to_64");
  const auto put_half = Member(0, 16, false, true);
  const auto put_word = Member(8, 32, false, true);
  const auto wide = Member(8, 64, true, false);
  const auto signed_word = Member(4, 32, true, false, "sign_to_64");
  auto element = [](unsigned use, const Json& field, unsigned stride = 16) {
    auto site = Indexed(Site(0, use, field), 4, 32, true, stride);
    site["index_offset"] = 4;
    site["subtract"] = true;
    return site;
  };
  return {
      // Both transfers use the address calculated before W4 changes.
      {"computed_half", {"ldr x8,[x3]\nsub x8,x8,w4,sxtw #1\nadd w4,w4,#1\n"
                         "ldrsh x0,[x8]\nstrh w1,[x8]\nret",
                         Json::array({element(12, half, 2), element(16, put_half, 2)}),
                         Json::array({Layout(0, 2, Json::array({Member(0, 16, true, true, "sign_to_64")}))})}},
      {"computed", {"ldr x8,[x3,#8]\nsub x8,x8,w4,sxtw #4\nadd w4,w4,#1\n"
                    "ldr w9,[x8]\nldr x0,[x8,#8]\nret",
                    Json::array({element(12, word), element(16, wide)}),
                    Json::array({Layout(0, 16, Json::array({word, wide}))})}},
      // The X9 load reads a field of X8. Dereferences of X9 have their
      // own coordinates, even where the offsets coincide with X8's.
      {"nested", {"ldr x8,[x3,#16]\nldr w4,[x8]\nldr x9,[x8,#8]\nmov x10,x9\n"
                  "str w1,[x10,#8]\nldrb w0,[x9]\nret",
                  Json::array({Site(0, 4, word), Site(0, 8, pointer),
                               Site(8, 16, put_word), Site(8, 20, byte)}),
                  Json::array({Layout(0, 0, Json::array({word, pointer})),
                               Layout(8, 0, Json::array({byte, put_word}))})}},
      // A shared address and data dependence do not publish an update proof.
      {"rewrite", {"ldr x8,[x3]\nldrsh x0,[x8]\nadd x0,x0,#1\nstrh w0,[x8]\nldr x1,[x8,#8]\nret",
                   Json::array({Site(0, 4, half), Site(0, 12, put_half), Site(0, 16, wide)}),
                   Json::array({Layout(0, 0, Json::array({Member(0, 16, true, true, "sign_to_64"), wide}))})}},
      // W12 is a physical index, outside the ABI inputs. Its second value
      // and extension differ; neither belongs to the aggregate layout.
      {"array", {"ldr x8,[x3,w4,uxtw #3]\nmov w12,w2\nldrsh x0,[x8,w12,sxtw #1]\n"
                 "add w12,w12,#1\nstrh w1,[x8,w12,uxtw #1]\nret",
                 Json::array({Indexed(Site(0, 8, half), 12, 32, true, 2),
                              Indexed(Site(0, 16, put_half), 12, 32, false, 2)}),
                 Json::array({Layout(0, 2, Json::array({Member(0, 16, true, true, "sign_to_64")}))})}},
      {"single", {"ldr x8,[x3]\nldrsw x0,[x8,#4]\nret", Json::array({Site(0, 4, signed_word)})}},
      // Read the old X8 as base before the successful load replaces it.
      {"in_place", {"ldr x8,[x3]\nldr x8,[x8,#8]\nldrsb w0,[x8]\nret",
                    Json::array({Site(0, 4, pointer), Site(4, 8, Member(0, 8, true, false, "sign_to_32"))}),
                    Json::array({Layout(0, 0, Json::array({pointer}))})}},
      {"negative", {"ldr x8,[x3]\nldur w1,[x8,#-4]\nldr x0,[x8,#8]\nret",
                    Json::array({Site(0, 4, Member(-4, 32, true, false)), Site(0, 8, wide)})}},
      {"overlap", {"ldr x8,[x3]\nldr x1,[x8]\nldrsw x0,[x8,#4]\nret",
                   Json::array({Site(0, 4, Member(0, 64, true, false)), Site(0, 8, signed_word)})}},
      {"mixed", {"ldr x8,[x3]\nldr w1,[x8,x2,lsl #2]\nldr x0,[x8,#8]\nret",
                 Json::array({Indexed(Site(0, 4, word), 2, 64, false, 4), Site(0, 8, wide)})}},
      {"unscaled", {"ldr x8,[x3]\nldr w0,[x8,x2]\nret",
                    Json::array({Indexed(Site(0, 4, word), 2, 64, false, 1)})}},
      // Reloading the same address twice cannot join two single-field views.
      {"separate", {"ldr x8,[x3]\nldr w1,[x8]\nldr x8,[x3]\nldr x0,[x8,#8]\nret",
                    Json::array({Site(0, 4, word), Site(8, 12, wide)})}},
      {"entry", {"mov x8,x3\nldr w0,[x8]\nret"}},
      {"extended", {"ldrsw x8,[x3]\nldr w0,[x8]\nret"}},
      {"truncated", {"ldr x8,[x3]\nmov w9,w8\nldr w0,[x9]\nret"}},
      {"base_writeback", {"ldr x8,[x3],#8\nldr w0,[x8]\nret"}},
      {"use_writeback", {"ldr x8,[x3]\nldr w0,[x8],#4\nret"}},
      {"phi", {"cbz x1,1f\nldr x8,[x3]\nb 2f\n1: ldr x8,[x4]\n2: ldr w0,[x8]\nret"}},

      // An unknown write may alter either saved slot. All later accesses
      // depend on the actual pointer reload, with no new entry provenance.
      {"checked_reload", {"str x30,[sp,#-16]!\nstr x3,[sp,#8]\nstrb w1,[x3]\n"
                          "ldr x8,[sp,#8]\nldrsh x0,[x8]\nstr w2,[x8,#8]\nldr x30,[sp],#16\nret",
                          Json::array({Site(12, 16, half), Site(12, 20, put_word)}),
                          Json::array({Layout(12, 0, Json::array({half, put_word}))}), true}},
      {"checked_word", {"str x30,[sp,#-16]!\nldr w8,[x3]\nstr w1,[x8]\nldr x30,[sp],#16\nret",
                        Json::array(), Json::array(), true}},
  };
}

void Assemble(const Examples& cases) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("dereference.S");
  out << ".text\n";
  for (const auto& [name, example] : cases)
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << example.body << "\n.size " << name << ",.-" << name << '\n';
  out.close();
  RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
              "-c", "dereference.S", "-o", "dereference.o"});
  RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "nested",
              "-o", "sample", "dereference.o"});
}

void CheckBody(const Json& row, const Example& example) {
  Require(row.contains("checked_return") == example.checked &&
              row.contains("source") != example.checked, row.dump());
  if (example.checked)
    Require(row.at("refused") == "link_register_modified" && !row.contains("local_dereferences") &&
                !row.contains("pointee_layouts") && !row.contains("parameter_layouts"), row.dump());
  const auto& body = example.checked ? row.at("checked_return") : row;
  Require(body.contains("local_dereferences") == !example.sites.empty() &&
              body.contains("pointee_layouts") == !example.layouts.empty() &&
              !body.contains("local_address_uses") && !body.contains("field_updates"), row.dump());
  if (!example.sites.empty()) Require(body.at("local_dereferences") == example.sites, row.dump());
  if (!example.layouts.empty()) Require(body.at("pointee_layouts") == example.layouts, row.dump());

  const auto path = body.at(example.checked ? "path" : "source").get<string>();
  const auto text = Read(std::filesystem::path("out") / path);
  const bool array = !example.layouts.empty() && example.layouts.at(0).at("stride_bytes") != 0;
  const bool scalar_array = array && example.layouts.at(0).at("members").size() == 1;
  Require((text.find("GuestArray<") != string::npos) == scalar_array, text);
  if (scalar_array) {
    const auto header = text.find("#include \"abcd/native/guest_field.h\"");
    const auto load = text.find("const u64 loaded_address1 = ");
    const auto view = text.find("const abcd::native::GuestArray<16> elements1{loaded_address1};");
    Require(header < load && load < view && view < text.find("elements1[") &&
                text.find("AddressArray<2>") == string::npos, text);
  }
  const bool cell = row.at("symbol") == "in_place";
  if (cell) {
    const auto slot = text.find("GuestAddressField cell1{loaded_address1 + 8ull};");
    const auto read = text.find("loaded_address2 = cell1.load_le(s);");
    Require(slot < read && read != string::npos, text);
  }
  Require((text.find("loaded_address") != string::npos) == !example.sites.empty() &&
              (text.find("pointee") != string::npos) == (!example.layouts.empty() && !array && !cell) &&
              (text.find("elements1[") != string::npos) == array, text);
  for (const auto& site : example.sites) {
    const auto name = "loaded_address" + std::to_string(site.at("definition").get<unsigned>() / 4 + 1);
    const auto declaration = "const u64 " + name + " = ";
    Require(text.find(declaration) != string::npos && text.find(declaration) == text.rfind(declaration), text);
  }
  if (row.at("symbol") == "nested") {
    const Json source{{"base_register", 3}, {"through_call", false}, {"displacement", 0},
                      {"members", Json::array({Member(16, 64, true, false, "address")})}};
    Require(row.at("parameter_layouts") == Json::array({source}) && !row.contains("address_fields") &&
                text.find("loaded_address3 = pointee1.field_8.load_le(s)") != string::npos &&
                text.find("pointee3.field_8.store_le(s,") < text.find("pointee3.field_0.load_le(s)") &&
                text.find("pointee3.field_0.load_le(s)") != string::npos, row.dump() + text);
  }
  if (row.at("symbol") == "computed") {
    const auto index = text.find("elements1[");
    const auto first = text.find(".field_0.load_le(s)");
    const auto last = text.find(".field_8.load_le(s)");
    Require(index == text.rfind("elements1[") && index < first && first < last && last != string::npos &&
                !row.contains("indexed_accesses"), row.dump() + text);
  } else if (row.at("symbol") == "computed_half") {
    const auto index = text.find("const auto item2 = elements1[");
    const auto address = text.find("s.x8 = item2.address;");
    const string field = "item2";
    const auto load = text.find(field + ".load_signed_le<64>(s)");
    const auto store = text.find(field + ".store_le(s, ");
    Require(index < address && address < load && load < store && store != string::npos &&
                text.find("elements1[") == text.rfind("elements1[") &&
                !row.contains("indexed_accesses"), row.dump() + text);
  } else if (array) {
    // Only the first load indexes an entry argument. The pointer read
    // there is indexed twice through W12, with no new ABI input.
    const Json source{{"base_register", 3}, {"through_call", false}, {"displacement", 0},
                      {"index_register", 4}, {"index_bits", 32}, {"sign_extend", false},
                      {"subtract", false}, {"stride_bytes", 8},
                      {"members", Json::array({Member(0, 64, true, false, "address")})}};
    const auto first = text.find("elements1[");
    const auto load = text.find("].load_signed_le<64>(s)");
    const auto second = text.rfind("elements1[");
    const auto store = text.find("].store_le(s, ");
    Require(row.at("parameter_layouts") == Json::array({source}) &&
                row.at("indexed_accesses").size() == 1 &&
                row.at("indexed_accesses").at(0).at("index_register") == 4 &&
                first < load && load < second && second < store && store != string::npos &&
                text.find("elements1[", first + 1) == second, row.dump() + text);
  }
  if (row.at("symbol") == "checked_reload")
    Require(text.find("loaded_address4 = s.load_le<64>(") < text.find("pointee4.field_0.load_signed_le<64>(s)") &&
                text.find("pointee4.field_0.load_signed_le<64>(s)") < text.find("pointee4.field_8.store_le(s,") &&
                text.find("pointee4.field_8.store_le(s,") != string::npos, text);
}

void CheckExport(const string& cli, Examples cases) {
  const auto report = Json::parse(RunChecked({cli, "d", "--json", "sample", "-o", "out"}));
  const auto entries = Json::parse(Read("out/manifest.json")).at("entries");
  Require(entries.size() == cases.size() && report.at("written") == cases.size() - 2 &&
              report.at("refused") == 2 && report.at("checked_returns") == 2, report.dump());
  for (const auto& row : entries) {
    const auto name = row.at("symbol").get<string>();
    CheckBody(row, cases.at(name));
    cases.erase(name);
  }
  Require(cases.empty(), "missing function in dereference export");
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: dereference_export_test abcd");
  for (const auto* tool : {"ccache", "clang", "aarch64-linux-gnu-ld"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto cli = std::filesystem::absolute(argv[1]).string();
  cli_fixture::Workspace workspace;
  auto cases = Cases();
  Assemble(cases);
  CheckExport(cli, std::move(cases));
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Export;
using floating_guest::Source;
using floating_guest::Tools;
using Json = nlohmann::json;
using std::string;

void Assemble(const string& stem, const string& program, bool big) {
  floating_guest::Write(stem + ".S", program);
  RunChecked({"ccache", "aarch64-linux-gnu-gcc", big ? "-mbig-endian" : "-mlittle-endian",
              "-c", stem + ".S", "-o", stem + ".o"});
}

void Link(const string& stem, const string& name, bool big, bool strip) {
  std::vector<string> args{"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "--no-eh-frame-hdr",
                           "-o", name, stem + ".o"};
  if (strip) args.push_back("-s");
  RunChecked(args);
}

std::vector<string> Sources(const string& folder, const Json& rows) {
  std::vector<string> result;
  for (const auto& row : rows) result.push_back(Source(folder, row));
  return result;
}

string Function(const string& name, const string& body) {
  return ".balign 32\n.type " + name + ",%function\n" + name + ":\n" + body + "\n.size " + name + ",.-" + name + "\n";
}

string Caller(const string& body) {
  return "str x30,[sp,#-16]!\n" + body + "\nldr x30,[sp],#16\nret";
}

void CheckTail(const Tools& tools, bool big, const string& tag, const string& program, bool valid) {
  const string name = (big ? "tails-be-" : "tails-le-") + tag;
  Assemble("tails", ".text\n.global _start\n" + program, big);
  Json reference;
  std::vector<string> expected;
  if (valid) {
    Link("tails", name, big, false);
    reference = Export(tools, name, name + "-symbols", 0);
    expected = Sources(name + "-symbols", reference);
    std::map<string, std::size_t> indices;
    for (std::size_t i = 0; i < reference.size(); ++i)
      indices.emplace(reference.at(i).at("symbol").get<string>(), i);
    auto target = reference.at(indices.at("shared")).at("id").get<string>();
    target.replace(target.find("function_"), sizeof("function_") - 1, "scalar_");
    const auto& left = expected.at(indices.at("left"));
    Require(left.find("return " + target + "(result);") != string::npos, name + ": left\n" + left);
    // Both the register jump and the caller that saves LR retain the state adapter.
    const auto& adapter = expected.at(indices.at(indices.contains("right") ? "right" : "_start"));
    string argument = "s.x0";
    std::size_t tail = 0;
    if (!indices.contains("right")) {
      // Restoring LR with post-index addressing may fault. The result of
      // BL left must already be published and still feed the tail on success.
      const auto publish = adapter.find("s.x0 = ");
      tail = adapter.find("s.x30 = s.load_", publish);
      Require(publish < tail && tail != string::npos, name + ": missing publication\n" + adapter);
      const auto start = publish + sizeof("s.x0 = ") - 1;
      const auto end = adapter.find(';', start);
      Require(start < end && end < tail, name + ": invalid publication\n" + adapter);
      argument = adapter.substr(start, end - start);
      auto callee = reference.at(indices.at("left")).at("id").get<string>();
      callee.replace(callee.find("function_"), sizeof("function_") - 1, "scalar_");
      Require(adapter.find("const u64 " + argument + " = " + callee + "(") < publish,
              name + ": wrong reaching call result\n" + adapter);
    }
    Require(adapter.find("s.x0 = " + target + "(" + argument + ");\n    return;", tail) != string::npos,
            name + ": state adapter\n" + adapter);
  }

  Link("tails", name, big, true);
  for (bool bare : {false, true}) {
    if (bare) {
      auto image = cli_fixture::Read(name);
      Require(image.size() >= 64, name + ": short ELF64 header");
      // Zero e_shoff, e_shentsize, e_shnum and e_shstrndx in either byte order.
      std::fill_n(image.begin() + 40, 8, '\0');
      std::fill_n(image.begin() + 58, 6, '\0');
      floating_guest::Write(name, image);
    }
    const auto output = name + (bare ? "-bare" : "-sections");
    const auto rows = Export(tools, name, output, valid ? 0 : 3);
    if (!valid) {
      Require(rows.empty(), output + ": " + rows.dump());
      continue;
    }
    Require(rows.size() == reference.size(), output + ": " + rows.dump());
    for (std::size_t i = 0; i < rows.size(); ++i) {
      const auto& row = rows.at(i);
      const auto& original = reference.at(i);
      Require(row.at("va") == original.at("va") && row.at("size") == original.at("size") &&
                  Source(output, row) == expected.at(i),
              output + ": " + row.dump() + " differs from " + original.dump());
    }
  }
}

void TailEntries(const Tools& tools, bool big) {
  const auto shared = Function("shared", "add x0,x0,#3\nret");
  const auto witness = Function("witness", Caller("bl shared"));
  const auto left = Function("left", "add x0,x0,#1\nb shared");
  const auto right = Function("right", "adr x9,shared\nbr x9");
  const auto early = Function("_start", Caller("bl left\nbl right\nbl witness"));
  const auto late = Function("_start", Caller("bl witness\nbl left\nbl right"));
  CheckTail(tools, big, "early", early + witness + left + right + shared, true);
  CheckTail(tools, big, "late", late + witness + left + right + shared, true);
  CheckTail(tools, big, "backward", shared + left + right + witness + late, true);
  const auto interior = Function("left", "add x0,x0,#1\nb shared+4");
  CheckTail(tools, big, "interior", shared + interior + right + witness + late, false);
  CheckTail(tools, big, "orphan", Function("_start", "b ghost") + Function("ghost", Caller("bl ghost")), false);
  const auto same = Function("_start", "str x30,[sp,#-16]!\nbl shared\nbl left\nldr x30,[sp],#16\nb shared");
  CheckTail(tools, big, "same", same + shared + left, true);
}

string RegisterProgram(const string& transfer) {
  return R"(.text
.global _start
.type _start,%function
_start:
str x30,[sp,#-16]!
adr x9,helper
)" + transfer + R"(
ldr x30,[sp],#16
ret
.size _start,.-_start
.balign 64
.type helper,%function
helper:
add x0,x0,#5
ret
.size helper,.-helper
)";
}

void RegisterEntries(const Tools& tools, bool big) {
  const auto split = [](const string& other) {
    return "cbz x0,1f\nadr x8,3f\n2: nop\nbr x8\n1: adr x8," + other + "\nadr x10,2b\nbr x10\n3: blr x9";
  };
  // One new run enters the same visited block twice in descending address order.
  const auto cuts = [](const string& other) {
    return "cbz x0,1f\nadr x8,4f\n2: nop\n3: nop\nbr x8\n1: adr x8," + other +
           "\nadr x10,5f\nbr x10\n5: cbz x1,3b\nb 2b\n4: blr x9";
  };
  struct Case {
    string tag;
    string transfer;
    const char* evidence;
    const char* profile = "";
  };
  const Case cases[]{
      {"cuts", cuts("4f"), "register_call"},
      {"cuts-conflict", cuts("2b"), nullptr},
      {"jump", "adr x8,1f\nbr x8\n1: bl helper", "direct_call"},
      {"chain", "adr x8,1f\nbr x8\n1: adr x8,2f\nbr x8\n2: blr x9", "register_call"},
      {"split", split("3f"), "register_call"},
      {"conflict", split("2b"), nullptr},
      {"lost", "adr x8,1f\n2: br x8\n1: mov x8,x0\ncbnz x1,2b\nblr x9", nullptr},
      {"jump-cycle", "adr x8,1f\n1: br x8", nullptr},
      {"jump-gap", "adr x8,1f\nbr x8\nnop\n1: bl helper", "direct_call"},
      {"runs", "b 1f\n.quad 0xffffffffffffffff\n1: adr x8,2f\nbr x8\n.fill 5,4,-1\n2: bl helper", "direct_call"},
      {"enters-gap", "b 1f\n.quad 0xffffffffffffffff\n1: b 1b-4", nullptr},
      {"jump-bad", "adr x8,1f\nbr x8\n1: .inst 0xffffffff", nullptr},
      {"jump-unknown", "br x0", nullptr},
      {"jump-escape", "adr x8,_start+4096\nbr x8", nullptr},
      {"join", "cbz x0,1f\nadr x9,helper\n1: blr x9", "register_call"},
      {"scaled", "adr x9,helper-8\nmov x10,#2\nadd x9,x9,x10,lsl #2\nblr x9", "register_call"},
      {"signed", "adr x9,helper+8\nmov w10,#255\nadd x9,x9,w10,sxtb #3\nblr x9", "register_call"},
      {"arithmetic", "adr x9,helper+4\nmov x10,#-8\nadd x9,x9,x10,asr #1\nblr x9", "register_call"},
      {"zero-extract", "extr x9,x0,x9,#0\nblr x9", "register_call"},
      {"unknown-extract", "extr x9,x0,x9,#1\nblr x9", nullptr},
      {"shift-pair", "mov x10,#65\nlsl x9,x9,x10\nlsr x9,x9,x10\nblr x9", "register_call"},
      {"product-accumulate", "mov x10,#3\nmov x11,#5\nmadd x9,x10,x11,x9\nsub x9,x9,#15\nblr x9", "register_call"},
      {"product-widen", "mov w10,#-1\nmov w11,#7\nsmsubl x9,w10,w11,x9\nsub x9,x9,#7\nblr x9", "register_call"},
      {"product-high", "mov x10,#-1\nsmulh x11,x10,x9\nadd x9,x9,x11\nadd x9,x9,#1\nblr x9", "register_call"},
      // Updating low then high words must match one X update in both data byte orders.
      {"checksum", R"(.arch_extension crc
mov x10,#1
movk x10,#0x8000,lsl #48
crc32cx w11,wzr,x10
crc32cw w12,wzr,w10
lsr x10,x10,#32
crc32cw w12,w12,w10
sub w11,w11,w12
add x9,x9,x11
blr x9)", "register_call", "arm64+crc"},
      {"checksum-unknown", ".arch_extension crc\ncrc32x w10,wzr,x0\nadd x9,x9,x10\nblr x9", nullptr, "arm64+crc"},
      {"product-unknown", "mov x10,#1\nmadd x9,x9,x10,x0\nblr x9", nullptr},
      {"unknown-shift", "lsl x9,x9,x0\nblr x9", nullptr},
      {"unknown-add", "add x9,x9,x0\nblr x9", nullptr},
      {"copy", "mov x10,x9\nblr x10", "register_call"},
      {"mixed", "blr x9\nbl helper", "direct_call"},
      {"disagree", "cbz x0,1f\nadr x9,helper+4\n1: blr x9", nullptr},
      {"withdraw", "1: cbz x0,2f\nadr x9,helper+4\nb 1b\n2: blr x9", nullptr},
      {"clobber", "bl helper\nblr x9", nullptr},
      {"inside", "adr x9,_start+8\nblr x9", nullptr},
      {"outside", "adr x9,_start+4096\nblr x9", nullptr},
      {"unaligned", "add x9,x9,#1\nblr x9", nullptr},
  };
  for (const auto& test : cases) {
    const string name = (big ? "reg-entry-be-" : "reg-entry-le-") + test.tag;
    Assemble("reg", RegisterProgram(test.transfer), big);
    std::vector<string> expected;
    if (test.evidence) {
      Link("reg", name, big, false);
      const auto folder = name + "-full";
      expected = Sources(folder, Export(tools, name, folder, 0, test.profile));
    }
    Link("reg", name, big, true);
    const auto output = name + "-out";
    const auto rows = Export(tools, name, output, test.evidence ? 0 : 3, test.profile);
    if (!test.evidence) {
      Require(rows.empty(), name + ": " + rows.dump());
      continue;
    }
    Require(rows.size() == 2 && rows.at(0).at("evidence") == "entry" && rows.at(1).at("evidence") == test.evidence,
            name + ": " + rows.dump());
    Require(Sources(output, rows) == expected, name + ": stripped and symbolized sources differ");
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: native_call_entries_test abcd");
  const Tools tools{std::filesystem::absolute(argv[1]).string(), {}, {}, {}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  for (bool big : {false, true}) {
    TailEntries(tools, big);
    RegisterEntries(tools, big);
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

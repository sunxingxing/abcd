// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;
using Json = nlohmann::json;

void Write(const string& name, const string& data) {
  std::ofstream file(name, std::ios::binary);
  file << data;
  file.close();
  Require(file.good(), "failed to write " + name);
}

string Function(const string& name, const string& body) {
  return ".text\n.global " + name + "\n.type " + name + ", %function\n" + name +
         ":\n" + body + "\n.size " + name + ", .-" + name + "\n";
}

void Assemble(const string& name, const string& program, bool big = false,
              const string& architecture = "armv8-a") {
  Write(name + ".S", program);
  std::vector<string> args{"ccache", "aarch64-linux-gnu-gcc"};
  if (big) args.push_back("-mbig-endian");
  args.insert(args.end(), {"-Wa,-march=" + architecture, "-c", name + ".S", "-o", name + ".o"});
  RunChecked(args);
}

Json Export(const string& cli, const string& image, const string& output, int expected,
            const string& profile = {}) {
  std::vector<string> args{cli, "d", "--json", image, "-o", output, "--require-complete"};
  if (!profile.empty()) args.insert(args.end(), {"--target-profile", profile});
  const auto report = Json::parse(RunChecked(args, expected));
  const auto entries = Json::parse(Read(fs::path(output) / "manifest.json")).at("entries");
  Require(entries.is_array(), output + ": missing entries array");
  std::size_t written = 0;
  for (const auto& row : entries) {
    if (row.contains("source")) ++written;
  }
  Require(report.at("written") == written, output + ": inconsistent source count");
  return entries;
}

using Entries = std::map<string, Json>;

Entries PartialExport(const string& cli, const string& image, const string& output) {
  Entries entries;
  for (const auto& row : Export(cli, image, output, 3)) {
    entries[row.at("symbol").get<string>()] = row;
  }
  return entries;
}

void Profile(const string& cli) {
  Assemble("probe", Function("probe", "cnt x0,x1\nret"), false, "armv8-a+cssc");
  fs::rename("probe.o", "probe.abc");
  const string profile = "arm64+cssc";
  const auto report = Json::parse(RunChecked({cli, "i", "--json", "probe.abc", "--target-profile", profile}));
  Require(report.at("profile") == profile && report.at("functions") == 1, "probe profile");
  const auto rows = Export(cli, "probe.abc", "probe-source", 0, profile);
  Require(rows.size() == 1 && rows.at(0).contains("source"), "expected one probe source");
  RunChecked({cli, "i", "--target-profile=arm64", "--target-profile", profile, "probe.abc"}, 2);
}

void TruncatedFormat(const string& cli) {
  const string magic = "\x7f" "ELF";
  for (std::size_t size = 1; size <= magic.size(); ++size) {
    Write("truncated.abc", magic.substr(0, size));
    for (const auto& args : {std::vector<string>{cli, "i", "--json", "truncated.abc"},
                             std::vector<string>{cli, "d", "-o", "unused", "--json", "truncated.abc"}}) {
      const auto report = Json::parse(RunChecked(args, 1));
      const auto context = args[1] + " truncated ELF size " + std::to_string(size);
      Require(report.at("format") == "elf" && report.at("error") == "truncated_elf", context);
      Require(!fs::exists("unused"), context + ": unexpected output");
    }
  }
}

void CheckCall(const Entries& entries, const string& output, const string& name, const Json& reason) {
  const auto& row = entries.at(name);
  Require(row.value("refused", Json(nullptr)) == reason, output + ": wrong refusal for " + name);
  Require(row.contains("source") == reason.is_null(), output + ": wrong source presence for " + name);
}

void IndirectCalls(const string& cli) {
  // Equality implies carry for CMP. CMN can produce zero with either carry.
  // Even a resolved call must restore the saved register on every return path.
  struct Case {
    string name, compare, restored;
    Json reason;
  };
  const Case cases[] = {{"resolved", "cmp", "x19", nullptr},
                        {"ambiguous", "cmn", "x19", "unproven_register_target"},
                        {"clobbered", "cmp", "x9", "unrestored_register"}};
  string program = Function("leaf", ".Lcallee: ret");
  for (const auto& test : cases) {
    program += Function(test.name, test.compare + " x0,x1\nb.ne 1f\nstp x19,x30,[sp,#-16]!\n"
                        "adr x19,.Lcallee\ncsel x8,x19,x1,cs\nblr x8\nldp " +
                        test.restored + ",x30,[sp],#16\n1: ret");
  }
  for (bool big : {false, true}) {
    Assemble("paths", program, big);
    RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-e", "resolved", "paths.o", "-o", "paths"});
    for (const string image : {"paths.o", "paths"}) {
      const auto output = (big ? "paths-be-" : "paths-le-") + image;
      const auto entries = PartialExport(cli, image, output);
      Require(entries.size() == 1 + std::size(cases), output + ": unexpected symbol set");
      Require(entries.at("leaf").contains("source"), output + ": missing leaf source");
      for (const auto& test : cases) CheckCall(entries, output, test.name, test.reason);
    }
  }
}

void ExclusiveSave(const string& cli) {
  // Equal addends make carry imply signed LT. An exclusive store may preserve
  // the prior X19 save, but cannot establish a save or replace it with another value.
  struct Case {
    string name, addend, saved;
    Json reason;
  };
  const Case cases[] = {{"same", "x0", "x19", nullptr},
                        {"other_value", "x0", "x1", "preserved_register_modified"},
                        {"other_addend", "x1", "x19", "unproven_register_target"}};
  string program = Function("leaf", ".Lleaf: ret");
  for (const auto& test : cases) {
    program += Function(test.name, "cmn x0," + test.addend + "\nb.cc 1f\nstp x19,x30,[sp,#-16]!\n"
                        "ldxr x10,[sp]\nstxr w9," + test.saved + ",[sp]\nadr x19,.Lleaf\n"
                        "csel x8,x19,x1,lt\nblr x8\nldp x19,x30,[sp],#16\n1: ret");
  }
  for (bool big : {false, true}) {
    Assemble("exclusive", program, big);
    const string output = big ? "exclusive-be" : "exclusive-le";
    const auto entries = PartialExport(cli, "exclusive.o", output);
    for (const auto& test : cases) CheckCall(entries, output, test.name, test.reason);
  }
}

void RecordOptions(const string& cli) {
  Assemble("leaf", Function("leaf", "ret"));
  Write("ids", "1\n");
  for (const string option : {"--shard=0/2", "--entities=ids", "--performance-method=0", "-j2",
                              "--cpu-policy=auto", "--debug-artifacts", "--performance-summary",
                              "--bundle-anonymous-buffer", "--language-source", "--value-source"}) {
    const auto report = Json::parse(RunChecked({cli, "d", "--json", "leaf.o", option, "-o", "unused"}, 2));
    Require(report.at("error") == "option_requires_abc_input", option);
    Require(!fs::exists("unused"), option + ": unexpected output");
  }
}

void VariantCallingConvention(const string& cli) {
  // The variant alias has no size. Identical bytes in a separate section
  // remain eligible for recovery under the standard procedure call convention.
  const string variant = ".global alt\n.type alt,%function\n.variant_pcs alt\nalt:\n";
  const string normal = ".global plain\n.type plain,%function\nplain:\n";
  for (bool first : {true, false}) {
    string program = ".text\n" + (first ? variant + normal : normal + variant);
    program += ".Ltarget:\nadd x0,x0,#1\nret\n.size plain,.-plain\n";
    program += Function("caller", "stp x29,x30,[sp,#-16]!\nbl .Ltarget\nldp x29,x30,[sp],#16\nret");
    program += Function("tail", "b .Ltarget");
    program += ".section .text.other,\"ax\"\n.type other,%function\nother:\n"
               "add x0,x0,#1\nret\n.size other,.-other\n";
    for (bool big : {false, true}) {
      Assemble("alias", program, big);
      RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-e", "caller", "alias.o", "-o", "linked"});
      for (const string image : {"alias.o", "linked"}) {
        const string output = string(first ? "variant-first-" : "plain-first-") +
                              (big ? "be-" : "le-") + image;
        const auto entries = PartialExport(cli, image, output);
        Require(entries.at("plain").at("refused") == "unsupported_variant_pcs", output + ": plain");
        Require(entries.at("caller").at("refused") == "unresolved_call_target", output + ": caller");
        Require(entries.at("tail").at("refused") == "external_target", output + ": tail");
        Require(entries.at("other").contains("source"), output + ": other");
      }
    }
  }
}
}  // namespace

int main(int argc, char** argv) try {
  for (const auto* tool : {"aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld", "ccache"}) {
    if (!cli_fixture::Available(tool)) {
      std::cout << "missing: " << tool << '\n';
      return 77;
    }
  }
  Require(argc == 2, "usage: frontend_dispatch_test <cli>");
  const auto cli = fs::canonical(argv[1]).string();
  cli_fixture::Workspace workspace;
  Profile(cli);
  TruncatedFormat(cli);
  IndirectCalls(cli);
  ExclusiveSave(cli);
  RecordOptions(cli);
  VariantCallingConvention(cli);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

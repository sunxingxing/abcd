// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "open_trace.h"

#include <iomanip>
#include <iostream>
#include <vector>

namespace {
using open_trace::Address;
using cli_fixture::Require;

// Distinct high and low halves, with unrelated upper Z lanes. The base
// register and SP must not supply the data for a store of XZR.
std::string Dump(char view) {
  std::ostringstream cpu;
  cpu << "PC=400000 ";
  for (unsigned i = 0; i < 31; ++i)
    cpu << "X" << (i < 10 ? "0" : "") << i << "=12000 ";
  cpu << "SP=13000 PSTATE=60000000 -ZC- EL0t ";
  for (unsigned i = 0; i < 32; ++i) {
    cpu << view << (i < 10 ? "0" : "") << i << '=';
    if (view == 'Z') cpu << "1234567890abcdef:aaaaaaaaaaaaaaaa:";
    cpu << std::hex << std::setfill('0') << std::setw(16) << (0x100 + i)
        << ':' << std::setw(16) << (0x200 + i) << std::dec << ' ';
  }
  return cpu.str();
}

std::vector<Address> Decode(const std::string& dump, unsigned word) {
  std::istringstream log(dump);
  std::stringstream events;
  open_trace::Access(log, events, 0x400000, word, 3);
  std::vector<Address> fields;
  for (Address value; events >> value;) fields.push_back(value);
  Require(events.eof(), "bad event serialization");
  return fields;
}
}  // namespace

int main() try {
  {
    using open_trace::Json;
    constexpr Address base = open_trace::text;
    const open_trace::Entries symbols{{base, {"callee", 4}}, {base + 4, {"caller", 16}}};
    std::string image;
    // RET, BL -4, BLR X30, B -4 (local), B -16 (tail).
    for (auto word : {0xd65f03c0u, 0x97ffffffu, 0xd63f03c0u, 0x17ffffffu, 0x17fffffcu})
      for (unsigned i = 0; i < 4; ++i) image.push_back(static_cast<char>(word >> (8 * i)));
    const Json calls = Json::array({
        {{"byte_offset", 0}, {"tail", false}, {"target_source", "direct"}, {"target_va", base}},
        {{"byte_offset", 4}, {"tail", false}, {"target_source", "indirect"}, {"target_register", 30}},
        {{"byte_offset", 12}, {"tail", true}, {"target_source", "direct"}, {"target_va", base}}});
    Json row = {{"va", base + 4}, {"size", 16}, {"reading", {{"calls", calls}}},
                {"call_summary", {{"calls", calls}}}};
    open_trace::CheckTransfers(symbols, image, "caller", row);
    auto reject = [&](Json changed) {
      try {
        open_trace::CheckTransfers(symbols, image, "caller", changed);
      } catch (const std::exception&) {
        return;
      }
      throw std::runtime_error("accepted incorrect transfer evidence");
    };
    for (const auto* key : {"reading", "call_summary"}) {
      auto changed = row;
      changed[key]["calls"][1]["target_register"] = 29;
      reject(changed);
      changed[key]["calls"] = calls;
      changed[key]["calls"].push_back(calls[2]);
      reject(changed);
    }
    for (const auto* key : {"reading", "call_summary"}) row[key]["calls"].erase(1);
    reject(row);  // Both projections silently dropped the same call.
  }
  constexpr unsigned header = 7, row = header + 32 + 64, store = row + 2;
  for (char view : {'Q', 'Z'}) {
    const auto cpu = Dump(view);
    for (auto word : {0x39801060u, 0x39c01060u, 0x79800460u, 0xb9800460u}) {
      const auto load = Decode(cpu, word);
      Require(load.size() == row && !load[4] && !load[5], "signed load direction");
    }
    const auto pair = Decode(cpu, 0xad0007feu);  // STP Q30,Q1,[SP]
    Require(pair.size() == 2 * store && pair[2] == 0x13000 && pair[3] == 16 &&
            pair[4] && !pair[5] && pair[row] == 0x21e && pair[row + 1] == 0x11e &&
            pair[store + 2] == 0x13010 && pair[store + 5] == 1 &&
            pair[store + row] == 0x201 && pair[store + row + 1] == 0x101,
            "vector pair order");
    const auto zero = Decode(cpu, 0xf900007fu);  // STR XZR,[X3]
    Require(zero.size() == store && zero[2] == 0x12000 && !zero[row], "zero store");
    const auto broken = cpu.substr(0, cpu.find(std::string(1, view) + "31="));
    try {
      Decode(broken + "Trace 0: " + cpu, 0xf900007fu);
    } catch (const std::exception&) {
      continue;
    }
    throw std::runtime_error("accepted vector state across instruction boundary");
  }
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}

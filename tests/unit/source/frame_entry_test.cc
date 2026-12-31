// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#include "../../../src/source/frame_entry.h"
#include "analysis/ssa_fixture.h"

using namespace abcd;
using test::Check;
using O = abc::Opcode;
constexpr auto B(O op) { return static_cast<std::uint8_t>(op); }

abc::MethodBody Example(unsigned reg, unsigned key) {
  const auto slot = static_cast<std::uint8_t>(reg);
  const auto value = static_cast<std::uint8_t>(key);
  auto body = test::Body({B(O::kLDA_V8), 0, B(O::kLDAI_IMM32), value, 0, 0, 0, B(O::kSTA_V8), slot,
      B(O::kJMP_IMM8), 6, B(O::kCALLARG0_IMM8), 0, B(O::kSTA_V8), slot,
      B(O::kLDAI_IMM32), value, 0, 0, 0, B(O::kSTRICTNOTEQ_IMM8_V8), 0, slot,
      B(O::kJEQZ_IMM8), 3, B(O::kRETURNUNDEFINED), B(O::kNEWLEXENV_IMM8), 1, B(O::kJMP_IMM8), 239});
  body.instructions[0].decoded = {.opcode=O::kNOP,.size=2};
  return body;
}

int main() {
  auto initialized = Example(1,42);
  auto fragment = test::Body({B(O::kLDA_STR_ID16), 1, 0, B(O::kSTLEXVAR_IMM4_IMM4), 0,
                              B(O::kJMP_IMM8), 234});
  initialized.instructions.pop_back();
  for (auto insn : fragment.instructions) {
    insn.offset.value += 28;
    if(insn.decoded.opcode == O::kJMP_IMM8) insn.branch_target = initialized.instructions[4].offset;
    initialized.instructions.push_back(insn);
  }
  auto candidate = initialized;
  auto attempt = [&] { return source::ProjectInvariantFrame(candidate,8,9); };
  Check(attempt() == initialized.instructions[10].offset);
  Check(candidate.instructions[0].decoded.opcode==O::kNEWLEXENV_IMM8);
  Check(candidate.instructions[10].decoded.opcode==O::kNOP);
  Check(!attempt());
  candidate = initialized;
  candidate.instructions[9].decoded.opcode = O::kDEBUGGER;
  Check(!attempt());
  candidate = initialized;
  auto padding = candidate.instructions[0];
  for (const unsigned count : {1, 200, 201, 402}) {
    candidate = initialized;
    candidate.instructions.insert(candidate.instructions.begin() + 11, count, padding);
    for (auto i = 11u; i < candidate.instructions.size(); ++i)
      candidate.instructions[i].offset.value = candidate.instructions[i - 1].offset.value +
          candidate.instructions[i - 1].decoded.size;
    Check(attempt() == initialized.instructions[10].offset);
  }
  for (auto i : {11u,12u}) {
    candidate = initialized;
    candidate.instructions[8].branch_target = candidate.instructions[i].offset;
    Check(!attempt());
  }
  candidate = initialized;
  candidate.instructions[10].decoded.operands[0].raw_bits = 2;
  Check(!attempt());
  candidate = initialized;
  candidate.instructions[11].decoded = candidate.instructions[4].decoded;
  Check(!attempt());
  candidate = initialized;
  candidate.instructions[12].decoded.operands[0].raw_bits = 1;
  Check(!attempt());
  candidate = initialized;
  candidate.instructions[9].decoded = candidate.instructions[12].decoded;
  Check(!attempt());
  for (const auto key : {0, 99, 255}) for (const auto reg : {0, 3, 7}) {
    auto body = Example(reg, key);
    const auto probe = [&] {return source::FindInitialFrameEntry(body, 8, 9);};
    const auto entry = probe();
    Check(entry && entry->preheader == 0 && entry->allocation == 10);
    body.instructions[6].decoded.operands[0].raw_bits ^= 1;
    Check(!probe());
    body = Example(reg,key);
    body.instructions[7].decoded.operands[1].raw_bits = 8;
    Check(!probe());
    body = Example(reg,key);
    body.instructions[3].branch_target = body.instructions[4].offset;
    Check(!probe());
    body = Example(reg,key);
    body.instructions.back().branch_target = body.instructions.front().offset;
    Check(!probe());
    body = Example(reg,key);
    body.instructions[8].branch_target = body.instructions[6].offset;
    Check(!probe());
    body = Example(reg,key);
    body.handlers.emplace_back();
    Check(!probe());
    body = Example(reg,key);
    body.instructions[9].decoded = body.instructions[10].decoded;
    Check(!probe());
  }
}

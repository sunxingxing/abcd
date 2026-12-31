// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#include "../../../src/source/frame_entry.h"
#include "analysis/ssa_fixture.h"
#include "abcd/analysis/dominators.h"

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

// A constant first dispatch must initialize the captured slot before the
// class arm. Later dispatches use an actual call result. Neither control
// flow edge may be specialized on those later visits.
void CheckEntryDispatch(bool fallthrough, bool save) {
  using namespace analysis;
  std::vector<std::uint8_t> bytes{
      B(O::kLDA_V8), 0, B(O::kLDAI_IMM32), 7, 0, 0, 0, B(O::kSTA_V8), 1,
      B(O::kJMP_IMM8), 8, B(O::kLDA_V8), 3, B(O::kCALLARG0_IMM8), 0, B(O::kSTA_V8), 1};
  // A write between dispatch and comparison cannot be bypassed, even
  // when this first comparison is decidable.
  if (save) bytes.insert(bytes.end(), {B(O::kSTA_V8), 5});
  bytes.insert(bytes.end(), {B(O::kLDAI_IMM32), 7, 0, 0, 0,
      B(fallthrough ? O::kSTRICTEQ_IMM8_V8 : O::kSTRICTNOTEQ_IMM8_V8), 0, 1,
      B(O::kJEQZ_IMM8), 0});
  const auto branch = bytes.size() - 2;
  const auto install = [&] {
    bytes.insert(bytes.end(), {B(O::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8),
        0, 0, 0, 1, 0, 0, 0, 2, B(O::kRETURNUNDEFINED)});
  };
  if (!fallthrough) install();
  const auto arm = bytes.size();
  bytes.insert(bytes.end(), {B(O::kNEWLEXENV_IMM8), 1, B(O::kLDA_STR_ID16), 1, 0,
      B(O::kSTLEXVAR_IMM4_IMM4), 0, B(O::kJMP_IMM8), 0});
  bytes.back() = static_cast<std::uint8_t>(11 - (bytes.size() - 2));
  bytes[branch + 1] = static_cast<std::uint8_t>((fallthrough ? bytes.size() : arm) - branch);
  if (fallthrough) install();
  auto body = test::Body(bytes);
  body.instructions.front().decoded = {.opcode = O::kNOP, .size = 2};
  const auto dominates = [&] {
    const auto flow = std::get<NormalFlow>(BuildNormalFlow(body));
    const auto tree = std::get<DominatorTree>(BuildNormalDominators(flow));
    const auto block = [&](O op) {
      for (std::uint32_t i = 0; i < flow.blocks.size(); ++i) {
        const auto& b = flow.blocks[i];
        for (std::uint32_t j = 0; j < b.instruction_count; ++j)
          if (body.instructions[b.first_instruction + j].decoded.opcode == op) return BlockId{i};
      }
      std::abort();
    };
    const auto store = block(O::kSTLEXVAR_IMM4_IMM4);
    const auto creation = block(O::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8);
    return store != creation && tree.Dominates(store, creation);
  };
  Check(!dominates());
  const auto original = body;
  Check(source::ProjectInvariantFrame(body, 8, 9) == abc::CodeOffset{static_cast<std::uint32_t>(arm)});
  Check(body.instructions.front().decoded.opcode == O::kNEWLEXENV_IMM8);
  const auto& jump = body.instructions[3];
  const auto target = save ? 17U : static_cast<std::uint32_t>(arm);
  Check(jump.branch_target == abc::CodeOffset{target});
  Check(jump.decoded.branch_delta == target - jump.offset.value);
  Check(jump.decoded.operands[0].raw_bits == target - jump.offset.value);
  Check(dominates() == !save);
  for (std::size_t i = 4; i < body.instructions.size(); ++i) {
    const auto& before = original.instructions[i];
    const auto& after = body.instructions[i];
    Check(after.branch_target == before.branch_target && after.offset == before.offset);
    Check(after.decoded.opcode == (before.offset.value == arm ? O::kNOP : before.decoded.opcode));
  }
}
int main() {
  for (bool fallthrough : {false, true}) {
    CheckEntryDispatch(fallthrough, false);
    CheckEntryDispatch(fallthrough, true);
  }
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

// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/frame_entry.h"
#include "../../../src/analysis/derived_activation.h"
#include "analysis/ssa_fixture.h"

namespace {
using namespace abcd;
using test::Check;
using O = abc::Opcode;
constexpr auto B(O op) { return static_cast<std::uint8_t>(op); }

abc::MethodBody Example(std::uint8_t receiver, std::uint8_t key) {
  return test::Body({
      B(O::kLDA_V8), 0, B(O::kLDAI_IMM32), key, 0, 0, 0, B(O::kSTA_V8), 1,
      B(O::kJMP_IMM8), 6, B(O::kCALLARG0_IMM8), 0, B(O::kSTA_V8), 1,
      B(O::kLDAI_IMM32), key, 0, 0, 0, B(O::kSTRICTNOTEQ_IMM8_V8), 0, 1,
      B(O::kJEQZ_IMM8), 5, B(O::kLDLEXVAR_IMM4_IMM4), 0, B(O::kRETURN),
      B(O::kLDA_V8), 0, B(O::kNEWLEXENV_IMM8), 1, B(O::kLDA_V8), receiver,
      B(O::kSTLEXVAR_IMM4_IMM4), 0, B(O::kJMP_IMM8), 231});
}
void Verify(std::uint8_t receiver, std::uint8_t key) {
  const auto original = Example(receiver, key);
  const abc::FrameLayout frame{.locals = 2, .this_value = abc::RegisterId{receiver}, .registers = 6};
  auto body = original;
  auto& code = body.instructions;
  const auto apply = [&] { return source::ProjectReceiverFrame(body, frame); };
  const auto reject = [&] {
    Check(!apply());
    Check(code.front().decoded.opcode == O::kLDA_V8 && code[12].decoded.opcode == O::kNEWLEXENV_IMM8);
    body = original;
  };
  Check(apply() == code[12].offset && code.front().decoded.opcode == O::kNEWLEXENV_IMM8);
  Check(code[11].decoded.opcode == O::kNOP && code[12].decoded.opcode == O::kNOP && !apply());
  for (std::size_t i = 0; i < code.size(); ++i) {
    Check(code[i].offset == original.instructions[i].offset);
    if (i == 3) {
      Check(code[i].branch_target == code[11].offset && code[i].decoded.branch_delta == 19);
    } else Check(code[i].branch_target == original.instructions[i].branch_target);
    Check(code[i].decoded.size == original.instructions[i].decoded.size);
    if (i != 0 && i != 11 && i != 12) Check(code[i].decoded.opcode == original.instructions[i].decoded.opcode);
  }
  body = original;
  code[15].branch_target = code[3].offset;
  reject();
  body.handlers.push_back({{}, code[3].offset, 1});
  reject();
  code[11].decoded = code[2].decoded;
  reject();
  code[13].decoded.operands[0].raw_bits = 1;
  reject();
  code[5].decoded.operands[0].raw_bits = receiver;
  reject();
  code[9].decoded = code[14].decoded;
  reject();
  code[9].decoded.operands[0].raw_bits = 1;
  reject();
  code[6].decoded.operands[0].raw_bits ^= 1;
  reject();
  code[3].branch_target = code[4].offset;
  reject();
  code[15].branch_target = code[13].offset;
  reject();
  body.handlers.push_back({{}, code[14].offset, 1});
  reject();
  body.handlers.push_back({{}, code[0].offset, 1});
  reject();
  body.tries.push_back({code[6].offset, 5});
  reject();
  body.tries.push_back({code[13].offset, 2});
  reject();
  body.tries.push_back({code[4].offset, 2, 0, 1});
  body.handlers.push_back({{}, code[10].offset, 1});
  Check(apply() == code[12].offset);
}
void Snapshot(std::uint8_t scratch, std::uint8_t key) {
  const auto original = test::Body({
      B(O::kSTA_V8), scratch, B(O::kLDA_V8), scratch,
      B(O::kLDAI_IMM32), key, 0, 0, 0, B(O::kSTA_V8), 1,
      B(O::kJMP_IMM8), 6, B(O::kCALLARG0_IMM8), 0, B(O::kSTA_V8), 1,
      B(O::kLDAI_IMM32), key, 0, 0, 0, B(O::kSTRICTNOTEQ_IMM8_V8), 0, 1,
      B(O::kJEQZ_IMM8), 5, B(O::kLDA_V8), scratch, B(O::kRETURN),
      B(O::kLDA_V8), scratch, B(O::kLDAI_IMM32), 3, 0, 0, 0,
      B(O::kSTA_V8), scratch, B(O::kJMP_IMM8), 230});
  const abc::FrameLayout frame{.locals = 4, .registers = 6};
  auto body = original;
  auto& code = body.instructions;
  const auto apply = [&](unsigned i) { return source::ProjectInitialSnapshot(body, frame, code[i].offset); };
  for (auto failure : {10, 12}) {
    Check(apply(failure));
    Check(code[1].decoded.opcode == O::kNOP && code[12].decoded.opcode == O::kNOP);
    Check(code[4].branch_target == code[12].offset && code[4].decoded.branch_delta == 19);
    for (unsigned i = 0; i < code.size(); ++i) {
      Check(code[i].offset == original.instructions[i].offset);
      Check(code[i].decoded.size == original.instructions[i].decoded.size);
      if (i != 4) Check(code[i].branch_target == original.instructions[i].branch_target);
      if (i != 1 && i != 12) Check(code[i].decoded.opcode == original.instructions[i].decoded.opcode);
    }
    body = original;
  }
  const auto reject = [&] {
    Check(!apply(12));
    Check(code[4].branch_target == original.instructions[4].branch_target);
    Check(code[1].decoded.opcode == O::kLDA_V8 && code[12].decoded.opcode == O::kLDA_V8);
    body = original;
  };
  code[13].decoded = code[5].decoded;
  reject();
  code[7].decoded.operands[0].raw_bits ^= 1;
  reject();
  code[15].branch_target = code[4].offset;
  reject();
  code[1].decoded.operands[0].raw_bits = 1;
  reject();
  body.tries.push_back({code[8].offset, 3});
  reject();
  body.handlers.push_back({{}, code[4].offset, 1});
  reject();
  Check(!apply(7));
}

void DerivedFrame(std::uint8_t key) {
  constexpr auto profile = abc::ProfileId::kDynamic1206;
  constexpr auto guard = O::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8;
  constexpr auto high = static_cast<std::uint8_t>(static_cast<unsigned>(guard) >> 8);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(4, 3, {true, true, false, true}));
  const auto example = [&](std::uint8_t back) {
    // The first jump bypasses the opaque dispatcher. Only a normal loop
    // iteration may call it. Its result selects a new binding or return.
    auto body = test::Body({
        B(O::kSTA_V8), 2, B(O::kLDA_V8), 2,
        B(O::kLDAI_IMM32), key, 0, 0, 0, B(O::kSTA_V8), 1, B(O::kJMP_IMM8), 11,
        B(O::kLDA_V8), 0, B(O::kCALLTHIS2_IMM8_V8_V8_V8), 0, 0, 1, 0, B(O::kSTA_V8), 1,
        B(O::kLDAI_IMM32), key, 0, 0, 0, B(O::kSTRICTNOTEQ_IMM8_V8), 0, 1,
        B(O::kJEQZ_IMM8), 5, B(O::kLDA_V8), 0, B(O::kRETURN),
        B(O::kLDA_V8), 2, B(O::kNEWLEXENV_IMM8), 1, B(O::kLDA_V8), 6, B(O::kSTLEXVAR_IMM4_IMM4), 0,
        B(O::kCOPYRESTARGS_IMM8), 0, B(O::kSTA_V8), 0,
        B(O::kLDA_V8), 4, B(O::kSUPERCALLSPREAD_IMM8_V8), 0, 0, B(O::kSTA_V8), 0,
        B(O::kLDLEXVAR_IMM4_IMM4), 0, B(guard), high, 1, B(O::kLDA_V8), 0, B(O::kSTLEXVAR_IMM4_IMM4), 0,
        B(O::kLDA_V8), 0, B(guard), high, 0, B(O::kSTOBJBYNAME_IMM8_ID16_V8), 0, 0, 0, 0,
        B(O::kJMP_IMM8), back, B(O::kTHROW_PREF_NONE), 0});
    body.tries.push_back({body.instructions[26].offset, 5, 0, 1});
    body.handlers.push_back({{}, body.instructions[30].offset, 0});
    return body;
  };
  const auto original = example(196);
  const auto proof = analysis::AnalyzeActivations(original, frame, profile);
  Check(proof && proof->may_repeat && proof->first_only.size() == 1 && proof->first_only.front().taken);
  Check(proof->commit == original.instructions[25].offset && proof->initialized_checks.size() == 1 &&
        proof->initialized_checks.front() == original.instructions[27].offset);
  auto body = original;
  Check(!source::ProjectReceiverFrame(body, frame));
  Check(source::ProjectDerivedFrame(body, frame, *proof));
  const auto& code = body.instructions;
  Check(body.tries.empty() && body.handlers.empty() && code.size() == original.instructions.size());
  Check(code[1].decoded.opcode == O::kNEWLEXENV_IMM8 && code[1].decoded.operands[0].raw_bits == 1);
  Check(code[13].decoded.opcode == O::kNOP && code[14].decoded.opcode == O::kNOP);
  Check(code[4].branch_target == code[13].offset && code[4].decoded.branch_delta == 24 &&
        code[4].decoded.operands[0].raw_bits == 24);
  Check(code[29].branch_target == code[5].offset && code[25].decoded.opcode == O::kSTLEXVAR_IMM4_IMM4);
  const auto unchanged = [](const abc::BodyInstruction& a, const abc::BodyInstruction& b) {
    Check(a.offset == b.offset && a.branch_target == b.branch_target);
    const auto& x = a.decoded;
    const auto& y = b.decoded;
    Check(x.size == y.size && x.opcode == y.opcode && x.branch_delta == y.branch_delta &&
          x.operand_count == y.operand_count && x.jump == y.jump && x.conditional == y.conditional &&
          x.accumulator_read == y.accumulator_read && x.accumulator_write == y.accumulator_write);
    for (unsigned i = 0; i < x.operand_count; ++i) {
      const auto& u = x.operands[i];
      const auto& v = y.operands[i];
      Check(u.raw_bits == v.raw_bits && u.kind == v.kind && u.access == v.access &&
            u.width_bits == v.width_bits && u.is_signed == v.is_signed && u.is_float == v.is_float);
    }
  };
  for (std::size_t i = 0; i < code.size(); ++i) {
    Check(code[i].offset == original.instructions[i].offset && code[i].decoded.size == original.instructions[i].decoded.size);
    if (i != 1 && i != 4 && i != 13 && i != 14) unchanged(code[i], original.instructions[i]);
  }
  const auto refuse = [&](abc::MethodBody trial, const analysis::ActivationProof& evidence) {
    const auto before = trial;
    Check(!source::ProjectDerivedFrame(trial, frame, evidence));
    Check(trial.instructions.size() == before.instructions.size() && trial.tries.size() == 1 && trial.handlers.size() == 1);
    for (std::size_t i = 0; i < trial.instructions.size(); ++i) unchanged(trial.instructions[i], before.instructions[i]);
    const auto& t = trial.tries.front();
    const auto& h = trial.handlers.front();
    Check(t.offset == before.tries.front().offset && t.length == before.tries.front().length &&
          t.first_handler == 0 && t.handler_count == 1);
    Check(!h.type && h.offset == before.handlers.front().offset && h.length == before.handlers.front().length);
  };
  // New try coverage invalidates the evidence. Reusing old offsets cannot
  // erase the exceptional edge of the property write or the base call.
  for (auto start : {20, 26}) {
    auto trial = original;
    auto& region = trial.tries.front();
    region.offset = trial.instructions[start].offset;
    region.length = trial.instructions[start == 20 ? 28 : 29].offset.value - region.offset.value;
    Check(!analysis::AnalyzeActivations(trial, frame, profile));
    refuse(trial, *proof);
  }
  // An otherwise valid activation proof does not make a re-entered jump
  // exclusive to the initial dispatch.
  const auto reentered = example(194);
  const auto again = analysis::AnalyzeActivations(reentered, frame, profile);
  Check(again && again->may_repeat);
  refuse(reentered, *again);
  // An old guard address must not authorize a same-width replacement call.
  auto changed = original;
  auto& old = changed.instructions[27].decoded;
  const auto call = test::Body({B(O::kCALLARG1_IMM8_V8), 0, 0, B(O::kRETURN)});
  Check(old.size == call.instructions.front().decoded.size);
  old = call.instructions.front().decoded;
  Check(!analysis::AnalyzeActivations(changed, frame, profile));
  refuse(changed, *proof);
}
void BranchingSnapshot() {
  // The first arm tests a dynamic value. Both paths define the scratch
  // local before any read, including the loop's live return path.
  const auto original = test::Body({
      B(O::kSTA_V8), 2, B(O::kLDA_V8), 2,
      B(O::kLDAI_IMM32), 4, 0, 0, 0, B(O::kSTA_V8), 1,
      B(O::kJMP_IMM8), 6, B(O::kCALLARG0_IMM8), 0, B(O::kSTA_V8), 1,
      B(O::kLDAI_IMM32), 4, 0, 0, 0, B(O::kSTRICTNOTEQ_IMM8_V8), 0, 1,
      B(O::kJEQZ_IMM8), 5, B(O::kLDA_V8), 2, B(O::kRETURN),
      B(O::kLDA_V8), 2, B(O::kLDA_V8), 3, B(O::kJEQZ_IMM8), 6,
      B(O::kSTA_V8), 2, B(O::kJMP_IMM8), 231,
      B(O::kSTA_V8), 2, B(O::kJMP_IMM8), 227});
  auto body = original;
  auto& code = body.instructions;
  const abc::FrameLayout frame{.locals = 3, .registers = 6};
  const auto apply = [&] { return source::ProjectInitialSnapshot(body, frame, code[10].offset); };
  Check(apply());
  for (unsigned i = 0; i < code.size(); ++i) {
    Check(code[i].branch_target == original.instructions[i].branch_target);
    Check(code[i].decoded.opcode == ((i == 0 || i == 1 || i == 12) ? O::kNOP : original.instructions[i].decoded.opcode));
  }
  const auto retain = [&] {
    Check(apply());
    Check(code[0].decoded.opcode == O::kSTA_V8 && code[4].branch_target == code[12].offset);
    body = original;
  };
  body = original;
  code[14].branch_target = code[10].offset;
  retain();
  code[15].decoded = code[10].decoded;
  retain();
  code[17].decoded = test::Body({B(O::kCALLRANGE_IMM8_IMM8_V8), 0, 3, 0, B(O::kRETURN)}).instructions[0].decoded;
  retain();
  body.tries.push_back({code[13].offset, 2, 0, 1});
  body.handlers.push_back({{}, code[10].offset, 0});
  retain();
}
}  // namespace

int main() {
  for (auto key : {0, 11, 255}) DerivedFrame(key);
  BranchingSnapshot();
  for (auto scratch : {0, 2, 3})
    for (auto key : {0, 9, 255}) Snapshot(scratch, key);
  for (auto receiver : {2, 4, 5})
    for (auto key : {0, 7, 255}) Verify(receiver, key);
}

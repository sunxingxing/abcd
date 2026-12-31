// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#include "derived_activation.h"
#include <cstdio>
#include <cstdlib>
#include <source_location>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>
using namespace abcd;
using O = abc::Opcode;
using U = std::uint8_t;
constexpr auto profile = abc::ProfileId::kDynamic2400;
void Check(bool ok, std::source_location where = std::source_location::current()) {
  if (!ok) {
    std::fprintf(stderr, "failed line %u\n", where.line());
    std::abort();
  }
}
enum Fault {
  None,
  WrongInitial,
  UnknownInitial,
  ClobberTarget,
  WrongSeed,
  WrongArgument,
  EarlyGuard,
  BadGuard,
  MissingGuard,
  WrongCommit,
  StaleReturn,
  StaleThrow,
  CaughtCall,
  CaughtGuard,
  EarlyChild,
  Child,
  StrictBool,
  MissingCall,
  ReadParent,
  Cycle,
  LostAlias,
  ExtraStore,
  BadFrame,
  HugeFrame,
  ChangedGuardOperand,
  ReuseStale,
  CopyCycle,
  BadCycle,
  HeaderCycle,
  EnterAtCommit,
  BadCycleGuard,
  GoodDiamond,
  LongCopies,
  WideFrame
};
auto Trial(U locals, U saved, Fault fault, bool loop = true) {
  const auto arguments = fault == WideFrame ? (1u << 24) : 3u;
  auto f = std::get<abc::FrameLayout>(abc::BuildFrameLayout(locals, arguments, {true, true, false, true}));
  auto tmp = static_cast<U>((saved + 1) % locals);
  auto stale = static_cast<U>((saved + 2) % locals);
  std::vector<U> bytes;
  const auto emit = [&](O op, std::initializer_list<U> operands = {}) {
    const auto pc = bytes.size();
    const auto raw = static_cast<unsigned>(op);
    bytes.push_back(static_cast<U>(raw));
    if (raw > 255 || op == O::kTHROW_PREF_NONE) bytes.push_back(static_cast<U>(raw >> 8));
    bytes.insert(bytes.end(), operands);
    return pc;
  };
  // Test assembler never takes a target from a real method.
  auto patch = [&](std::size_t from, std::size_t to) {
    const auto delta = static_cast<int>(to) - static_cast<int>(from);
    Check(-128 <= delta && delta <= 127);
    bytes.at(from + 1) = static_cast<U>(delta);
  };
  emit(O::kNOP);
  if (loop) {
    if (fault == UnknownInitial)
      emit(O::kLDEXTERNALMODULEVAR_IMM8, {4});
    else if (fault == StrictBool)
      emit(O::kLDTRUE);
    else
      emit(O::kLDAI_IMM32, {1, 0, 0, 0});
    emit(O::kSTA_V8, {tmp});
    emit(O::kLDAI_IMM32, {static_cast<U>(fault == WrongInitial ? 2 : 1), 0, 0, 0});
    emit(O::kSTRICTNOTEQ_IMM8_V8, {0, tmp});
    auto enter = emit(O::kJEQZ_IMM8, {0});
    emit(O::kRETURN);
    patch(enter, fault == Cycle ? enter : bytes.size());
  }
  if (fault == ClobberTarget) emit(O::kSTA_V8, {static_cast<U>(f.new_target->value)});
  const auto begin = emit(O::kNEWLEXENV_IMM8, {1});
  if (fault == ReuseStale) {
    emit(O::kLDA_V8, {saved});
    emit(O::kSTA_V8, {stale});
  }
  emit(O::kLDA_V8, {static_cast<U>(fault == WrongSeed ? tmp : f.this_value->value)});
  emit(O::kSTLEXVAR_IMM4_IMM4, {0});
  if (fault == EarlyChild) emit(O::kDEFINEFUNC_IMM8_ID16_IMM8, {0, 0, 0, 0});
  if (fault == EarlyGuard) emit(O::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8, {1});
  emit(O::kCOPYRESTARGS_IMM8, {0});
  emit(O::kSTA_V8, {tmp});
  emit(O::kLDA_V8, {static_cast<U>(f.function->value)});
  auto call = bytes.size();
  if (fault != MissingCall) emit(O::kSUPERCALLSPREAD_IMM8_V8, {0, fault == WrongArgument ? stale : tmp});
  emit(O::kSTA_V8, {saved});
  if (fault == ChangedGuardOperand)
    emit(O::kLDA_V8, {saved});
  else
    emit(O::kLDLEXVAR_IMM4_IMM4, {0});
  if (fault != MissingGuard)
    emit(O::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8, {static_cast<U>(fault != BadGuard)});
  emit(O::kLDA_V8, {fault == WrongCommit ? stale : saved});
  const auto store = emit(O::kSTLEXVAR_IMM4_IMM4, {0});
  const auto header = bytes.size();
  if (fault == ExtraStore) emit(O::kSTLEXVAR_IMM4_IMM4, {0});
  if (fault == Child) emit(O::kDEFINEFUNC_IMM8_ID16_IMM8, {0, 0, 0, 0});
  emit(O::kLDLEXVAR_IMM4_IMM4, {static_cast<U>(fault == ReadParent ? 1 : 0)});
  auto guard = emit(O::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8, {0});
  if (fault == EnterAtCommit) patch(emit(O::kJEQZ_IMM8, {0}), store);
  if (fault == HeaderCycle || fault == CopyCycle || fault == BadCycle || fault == BadCycleGuard) {
    auto start = emit(O::kLDA_V8, {saved});
    if (fault == BadCycleGuard) emit(O::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8, {0});
    if (fault == BadCycle || fault == BadCycleGuard) emit(O::kLDA_V8, {stale});
    emit(O::kSTA_V8, {saved});
    emit(O::kLDEXTERNALMODULEVAR_IMM8, {0});
    patch(emit(O::kJNEZ_IMM8, {0}), fault == HeaderCycle ? header : start);
    if (fault == BadCycleGuard) {
      emit(O::kLDLEXVAR_IMM4_IMM4, {0});
      emit(O::kSTA_V8, {saved});
    }
  }
  if (fault == GoodDiamond) {
    emit(O::kLDEXTERNALMODULEVAR_IMM8, {0});
    auto path = emit(O::kJEQZ_IMM8, {0});
    emit(O::kLDLEXVAR_IMM4_IMM4, {0});
    emit(O::kSTA_V8, {saved});
    patch(path, bytes.size());
  }
  if (fault == LongCopies || fault == WideFrame) {
    const unsigned copies = fault == LongCopies ? 50000 : 4096;
    for (unsigned i = 0; i < copies; ++i) {
      emit(O::kLDA_V8, {saved});
      emit(O::kSTA_V8, {saved});
      if (!(i % 8)) emit(O::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8, {0});
    }
  }
  if (loop) {
    emit(O::kLDEXTERNALMODULEVAR_IMM8, {3});
    auto back = emit(O::kJNEZ_IMM8, {0});
    patch(back, begin);
    emit(O::kLDEXTERNALMODULEVAR_IMM8, {1});
    auto exit = emit(O::kJEQZ_IMM8, {0});
    emit(O::kLDA_V8, {fault == StaleThrow ? stale : saved});
    emit(O::kTHROW_PREF_NONE);
    patch(exit, bytes.size());
  }
  if (fault == LostAlias) {
    emit(O::kLDEXTERNALMODULEVAR_IMM8, {2});
    auto skip = emit(O::kJEQZ_IMM8, {0});
    emit(O::kSTA_V8, {saved});
    patch(skip, bytes.size());
  }
  emit(O::kLDA_V8, {fault == StaleReturn || fault == ReuseStale ? stale : saved});
  auto ret = emit(O::kRETURN);
  abc::MethodBody b;
  for (unsigned i = 0; i < bytes.size();) {
    auto decoded = abc::DecodeInstruction(std::span(bytes).subspan(i), profile);
    if (decoded.index()) {
      std::fprintf(stderr, "decode %u byte %u error %u\n", i, bytes[i],
                   unsigned(std::get<abc::InstructionError>(decoded)));
      std::abort();
    }
    auto d = std::get<abc::DecodedInstruction>(decoded);
    abc::BodyInstruction ins{{i}, d, {}};
    if (d.branch_delta) ins.branch_target = abc::CodeOffset{static_cast<unsigned>(i + *d.branch_delta)};
    b.instructions.push_back(ins);
    i += d.size;
  }
  if (fault == CaughtCall || fault == CaughtGuard) {
    auto start = static_cast<unsigned>(fault == CaughtCall ? call : guard);
    b.tries.push_back({{start}, 3, 0, 1});
    b.handlers.push_back({{}, {static_cast<unsigned>(ret)}, 0});
  }
  if (fault == BadFrame) f.new_target = f.function;
  if (fault == HugeFrame) f.registers = UINT32_MAX;
  return analysis::AnalyzeActivations(b, f, profile);
}
int main() {
  auto leaf = [](O op, U address) {
    auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 3, {true, true, false, true}));
    abc::MethodBody b;
    U code[]{static_cast<U>(op), address, static_cast<U>(O::kRETURN)};
    b.instructions.push_back(
        {{0}, std::get<abc::DecodedInstruction>(abc::DecodeInstruction(code, profile)), {}});
    b.instructions.push_back(
        {{2},
         std::get<abc::DecodedInstruction>(abc::DecodeInstruction(std::span(code).subspan(2), profile)),
         {}});
    return analysis::ReadOnlyActivationLeaf(b, frame, profile);
  };
  auto local = leaf(O::kLDLEXVAR_IMM4_IMM4, 0);
  auto parent = leaf(O::kLDLEXVAR_IMM4_IMM4, 1);
  Check(local && local->local.size() == 1 && local->previous.empty());
  Check(parent && parent->previous.size() == 1 && parent->local.empty());
  Check(!leaf(O::kLDLEXVAR_IMM4_IMM4, 2));
  Check(!leaf(O::kLDLEXVAR_IMM4_IMM4, 16));
  Check(!leaf(O::kSTLEXVAR_IMM4_IMM4, 0));
  Check(!leaf(O::kSTLEXVAR_IMM4_IMM4, 1));
  Check(!leaf(O::kNEWLEXENV_IMM8, 1));
  puts("passed 7 leaf variants");
  unsigned count = 0;
  for (U locals : {4, 9, 16})
    for (U saved : {0, 3}) {
      auto good = Trial(locals, saved, None);
      Check(good && good->may_repeat && good->first_only.size() == 1 && good->first_only.front().taken);
      Check(good->returns.size() == 1 && good->throws.size() == 1 && good->initialized_checks.size() == 1);
      auto direct = Trial(locals, saved, None, false);
      Check(direct && !direct->may_repeat && direct->first_only.empty() && direct->throws.empty());
      auto child = Trial(locals, saved, Child);
      Check(child && child->requires_read_only_child.size() == 1);
      Check(Trial(locals, saved, CaughtGuard).has_value());
      count += 4;
      for (auto bad :
           {WrongInitial, UnknownInitial, ClobberTarget, WrongSeed,           WrongArgument, EarlyGuard,
            BadGuard,     MissingGuard,   WrongCommit,   StaleReturn,         StaleThrow,    CaughtCall,
            EarlyChild,   StrictBool,     MissingCall,   ReadParent,          Cycle,         LostAlias,
            ExtraStore,   BadFrame,       HugeFrame,     ChangedGuardOperand, ReuseStale}) {
        Check(!Trial(locals, saved, bad));
        ++count;
      }
    }
  printf("passed %u activation variants\n", count);
  for (auto good : {CopyCycle, HeaderCycle, GoodDiamond}) Check(Trial(4, 1, good, false).has_value());
  for (auto bad : {EnterAtCommit, BadCycle, BadCycleGuard}) Check(!Trial(4, 1, bad, false));
  auto wide = Trial(4, 1, WideFrame, false);
  Check(wide && wide->initialized_checks.size() == 513);
  auto deep = Trial(4, 1, LongCopies, false);
  Check(deep && deep->initialized_checks.size() == 6251);
  puts("passed activation boundaries, Phi cycles, 16M-register frame and 100k-copy chain");
}

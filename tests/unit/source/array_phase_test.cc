// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/analysis/phased_value_import.h"
#include "../../../src/source/evaluation_plan.h"
#include "../../../src/source/phase_evaluation.h"
#include "../../../src/source/exception_tree.h"
#include "../../../src/source/module_guards.h"
#include "abcd/analysis/exception_modules.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/recovery_flow.h"
#include "analysis/ssa_fixture.h"
#include "analysis/guarded_fixture.h"
#include "abcd/source/tree_printer.h"
#include <algorithm>
#include <sstream>
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;
template<class T, class... V> T Take(std::variant<V...> result, const char* stage) {
  if (!std::holds_alternative<T>(result)) { std::cerr << stage << " variant " << result.index() << "\n"; std::abort(); }
  return std::get<T>(std::move(result));
}
enum class CatchSelection { kNone, kLexicalCall, kLexicalCallChanged, kUniform, kChanged, kBeforeSpread, kAfterSpread,
                            kSavedPredicate, kSavedPredicateChanged, kPattern,
                            kModuleCall, kModuleChanged, kFallback, kFallbackChanged,
                            kSpreadPredicate, kSpreadPredicateChanged, kGuard, kGuardChanged, kGuardCompare, kGuardCompareChanged,
                            kNested, kNestedPublished, kReceiver, kOtherReceiver, kField, kFieldPublished };
bool LexicalCall(CatchSelection mode) {
  return mode == CatchSelection::kLexicalCall || mode == CatchSelection::kLexicalCallChanged;
}
bool SpreadPredicate(CatchSelection mode) {
  return mode == CatchSelection::kSpreadPredicate || mode == CatchSelection::kSpreadPredicateChanged;
}
bool GuardCompare(CatchSelection mode) {
  return SpreadPredicate(mode) || mode == CatchSelection::kGuardCompare || mode == CatchSelection::kGuardCompareChanged;
}
bool ModuleCall(CatchSelection mode) {
  return mode == CatchSelection::kModuleCall || mode == CatchSelection::kModuleChanged;
}
bool Receiver(CatchSelection mode) {
  return mode == CatchSelection::kReceiver || mode == CatchSelection::kOtherReceiver;
}
bool NestedField(CatchSelection mode) {
  return mode == CatchSelection::kField || mode == CatchSelection::kFieldPublished;
}
bool Nested(CatchSelection mode) {
  return NestedField(mode) || mode == CatchSelection::kNested || mode == CatchSelection::kNestedPublished;
}
bool Guarded(CatchSelection mode) {
  return GuardCompare(mode) || mode == CatchSelection::kGuard || mode == CatchSelection::kGuardChanged;
}
std::vector<std::uint8_t> SelectedArray(CatchSelection mode) {
  // The first call changes the value returned by the handler. All throws
  // during [source ? source() : undefined, ...source] must see that result.
  using abc::Opcode;
  std::vector<std::uint8_t> bytes;
  const auto emit = [&](Opcode code, std::initializer_list<std::uint8_t> args = {}) {
    const auto wire = static_cast<std::uint16_t>(code);
    bytes.push_back(static_cast<std::uint8_t>(wire));
    if (wire > UINT8_MAX) bytes.push_back(static_cast<std::uint8_t>(wire >> 8));
    bytes.insert(bytes.end(), args);
  };
  constexpr std::uint8_t array = 0, cursor = 1, saved = 2, predicate = 3;
  const std::uint8_t source = Nested(mode) || ModuleCall(mode) || GuardCompare(mode) ? 5 : 4;
  const auto choose = [&](std::uint8_t test, std::uint8_t slot) {
    if (LexicalCall(mode)) {
      // [capture(source, source.read || source.read, source).read ? [] : undefined, ...source]
      emit(Opcode::kLDLEXVAR_IMM4_IMM4, {0});
      emit(Opcode::kSTA_V8, {cursor});
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {1, 0, 0});
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kISTRUE);
      emit(Opcode::kJNEZ_IMM8, {10});
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {2, 0, 0});
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kLDA_V8, {cursor});
      emit(Opcode::kCALLARGS3_IMM8_V8_V8_V8, {3, source, predicate, source});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {4, 0, 0});
      emit(Opcode::kISTRUE);
      emit(Opcode::kJEQZ_IMM8, {6});
      emit(Opcode::kCREATEEMPTYARRAY_IMM8, {5});
      emit(Opcode::kJMP_IMM8, {3});
      emit(Opcode::kLDUNDEFINED);
      return;
    }
    if (ModuleCall(mode)) {
      // [module(source(source ? source.read : undefined)).read || [], ...source]
      constexpr std::uint8_t callee = 4;
      emit(Opcode::kLDEXTERNALMODULEVAR_IMM8, {0});
      emit(Opcode::kSTA_V8, {callee});
      emit(Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16, {0, 0});
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kISTRUE);
      emit(Opcode::kJEQZ_IMM8, {10});
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {3, 0, 0});
      emit(Opcode::kJMP_IMM8, {3});
      emit(Opcode::kLDUNDEFINED);
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kCALLARG1_IMM8_V8, {4, predicate});
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kLDA_V8, {callee});
      emit(Opcode::kCALLARG1_IMM8_V8, {5, predicate});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {6, 0, 0});
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kISTRUE);
      emit(Opcode::kJEQZ_IMM8, {6});
      emit(Opcode::kLDA_V8, {predicate});
      emit(Opcode::kJMP_IMM8, {4});
      emit(Opcode::kCREATEEMPTYARRAY_IMM8, {7});
      return;
    }
    if (mode == CatchSelection::kFallback || mode == CatchSelection::kFallbackChanged) {
      // [(source ? source.read : undefined) || [], ...source]. The getter
      // and the spread must both see the original value of saved on throw.
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kISTRUE);
      emit(Opcode::kJEQZ_IMM8, {10});
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {3, 0, 0});
      emit(Opcode::kJMP_IMM8, {3});
      emit(Opcode::kLDUNDEFINED);
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kISTRUE);
      emit(Opcode::kJEQZ_IMM8, {6});
      emit(Opcode::kLDA_V8, {predicate});
      emit(Opcode::kJMP_IMM8, {4});
      emit(Opcode::kCREATEEMPTYARRAY_IMM8, {5});
      return;
    }

    if (SpreadPredicate(mode)) {
      // source.read(1, ...(source(1, 1) === 1 ? [] : capture.read()))
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kCALLARGS2_IMM8_V8_V8, {3, cursor, cursor});
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kLDA_V8, {cursor});
      emit(Opcode::kSTRICTEQ_IMM8_V8, {4, predicate});
      emit(Opcode::kJEQZ_IMM8, {6});
      emit(Opcode::kCREATEEMPTYARRAY_IMM8, {5});
      emit(Opcode::kJMP_IMM8, {19});
      emit(Opcode::kLDLEXVAR_IMM4_IMM4, {0});
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16, {0, 0});
      emit(Opcode::kLDA_V8, {predicate});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {6, 0, 0});
      emit(Opcode::kCALLTHIS0_IMM8_V8, {7, predicate});
      return;
    }
    if (GuardCompare(mode)) {
      // The left operand chooses a getter before the right reads a guarded
      // lexical. Both complete before the selected array value can run.
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kISTRUE);
      emit(Opcode::kJEQZ_IMM8, {10});
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {3, 0, 0});
      emit(Opcode::kJMP_IMM8, {3});
      emit(Opcode::kLDUNDEFINED);
      emit(Opcode::kSTA_V8, {cursor});
      emit(Opcode::kLDLEXVAR_IMM4_IMM4, {0});
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16, {0, 0});
      emit(Opcode::kLDA_V8, {predicate});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {4, 0, 0});
      emit(Opcode::kEQ_IMM8_V8, {5, cursor});
      emit(Opcode::kJEQZ_IMM8, {8});
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kCALLARG0_IMM8, {6});
      emit(Opcode::kJMP_IMM8, {3});
      emit(Opcode::kLDUNDEFINED);
      return;
    }
    if (Guarded(mode)) {
      // Preserve both the guarded receiver and the result of capture.read()
      // in [capture.read() || [], ...source]. Changing the handler's saved
      // input between the elements must prevent a shared snapshot.
      emit(Opcode::kLDLEXVAR_IMM4_IMM4, {0});
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16, {0, 0});
      emit(Opcode::kLDA_V8, {predicate});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {3, 0, 0});
      emit(Opcode::kCALLTHIS0_IMM8_V8, {4, predicate});
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kISTRUE);
      emit(Opcode::kJEQZ_IMM8, {6});
      emit(Opcode::kLDA_V8, {predicate});
      emit(Opcode::kJMP_IMM8, {4});
      emit(Opcode::kCREATEEMPTYARRAY_IMM8, {5});
      return;
    } else emit(Opcode::kLDA_V8, {test});
    emit(Opcode::kISTRUE);
    emit(Opcode::kJEQZ_IMM8, {8});
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kCALLARG0_IMM8, {slot});
    emit(Opcode::kJMP_IMM8, {3});
    emit(Opcode::kLDUNDEFINED);
  };
  emit(Opcode::kLDAI_IMM32, {0, 0, 0, 0});
  emit(Opcode::kSTA_V8, {saved});
  if (!ModuleCall(mode)) {
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kCALLARG0_IMM8, {0});
    emit(Opcode::kSTA_V8, {saved});
  }
  const bool retained = mode == CatchSelection::kSavedPredicate || mode == CatchSelection::kSavedPredicateChanged;
  if (SpreadPredicate(mode)) {
    // Two guarded calls supply the subtraction. The comparison retains the
    // second result on its false edge. Rediscovering those calls must keep
    // the comparison's existing selection when the later spread needs one.
    const auto conditional_call = [&](std::uint8_t destination, std::uint8_t skip) {
      emit(Opcode::kLDA_V8, {source});
      emit(Opcode::kISTRUE);
      const auto branch = bytes.size();
      emit(Opcode::kJEQZ_IMM8, {0});
      emit(Opcode::kLDLEXVAR_IMM4_IMM4, {0});
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16, {0, 0});
      emit(Opcode::kLDA_V8, {predicate});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {1, 0, 0});
      emit(Opcode::kCALLTHIS0_IMM8_V8, {3, predicate});
      emit(Opcode::kSTA_V8, {destination});
      emit(Opcode::kJMP_IMM8, {skip});
      bytes[branch + 1] = static_cast<std::uint8_t>(bytes.size() - branch);
    };
    conditional_call(array, 5);
    emit(Opcode::kMOV_V8_V8, {array, source});
    conditional_call(cursor, 8);
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kNEG_IMM8, {4});
    emit(Opcode::kSTA_V8, {cursor});
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kLESS_IMM8_V8, {5, cursor});
    emit(Opcode::kJEQZ_IMM8, {10});
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {6, 0, 0});
    emit(Opcode::kSTA_V8, {cursor});
    emit(Opcode::kLDA_V8, {array});
    emit(Opcode::kSUB2_IMM8_V8, {7, cursor});
    emit(Opcode::kSTA_V8, {cursor});
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kCALLARG1_IMM8_V8, {8, cursor});
  }
  if (retained) {
    // The first decision can call user code. It completes before allocation
    // and its saved result alone is tested inside the array expression.
    choose(source, 3);
    emit(Opcode::kSTA_V8, {predicate});
  }
  if (GuardCompare(mode)) {
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {7, 0, 0});
    emit(Opcode::kSTA_V8, {4});
  }
  emit(Opcode::kCREATEEMPTYARRAY_IMM8, {0});
  emit(Opcode::kSTA_V8, {array});
  if (GuardCompare(mode)) {
    if (SpreadPredicate(mode)) {
      emit(Opcode::kLDAI_IMM32, {1, 0, 0, 0});
      emit(Opcode::kSTA_V8, {cursor});
      emit(Opcode::kSTOWNBYINDEX_IMM8_V8_IMM16, {2, array, 0, 0});
      if (mode == CatchSelection::kSpreadPredicateChanged) {
        emit(Opcode::kLDAI_IMM32, {2, 0, 0, 0});
        emit(Opcode::kSTA_V8, {saved});
      }
      choose(source, 1);
    } else {
      choose(source, 1);
      emit(Opcode::kSTA_V8, {predicate});
      if (mode == CatchSelection::kGuardCompareChanged) {
        emit(Opcode::kLDAI_IMM32, {2, 0, 0, 0});
        emit(Opcode::kSTA_V8, {saved});
      }
      emit(Opcode::kLDAI_IMM32, {0, 0, 0, 0});
      emit(Opcode::kSTA_V8, {cursor});
      emit(Opcode::kLDA_V8, {predicate});
    }
    emit(Opcode::kSTARRAYSPREAD_V8_V8, {array, cursor});
    emit(Opcode::kLDA_V8, {4});
    emit(Opcode::kAPPLY_IMM8_V8_V8, {8, source, array});
    emit(Opcode::kRETURN);
    return bytes;
  }
  choose(retained ? predicate : source, 1);
  emit(Opcode::kSTOWNBYINDEX_IMM8_V8_IMM16, {2, array, 0, 0});
  if (mode == CatchSelection::kLexicalCallChanged ||
      mode == CatchSelection::kModuleChanged || mode == CatchSelection::kFallbackChanged || mode == CatchSelection::kChanged ||
      mode == CatchSelection::kSavedPredicateChanged ||
      mode == CatchSelection::kGuardChanged) {
    emit(Opcode::kLDAI_IMM32, {2, 0, 0, 0});
    emit(Opcode::kSTA_V8, {saved});
  }
  emit(Opcode::kLDAI_IMM32, {1, 0, 0, 0});
  emit(Opcode::kSTA_V8, {cursor});
  // Publishing before the spread exposes a partial array if iteration
  // throws. Publishing after it lets only the later call expose the array.
  const auto publish = [&] {
    emit(Opcode::kLDA_V8, {array});
    emit(Opcode::kSTA_V8, {saved});
  };
  if (mode == CatchSelection::kBeforeSpread) publish();
  if (Receiver(mode)) {
    // Spread (source ? (source.read || []).read() : []).read().
    const auto invoke = [&](std::uint8_t slot, std::uint8_t receiver) {
      emit(Opcode::kSTA_V8, {predicate});
      emit(Opcode::kLDA_V8, {predicate});
      emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {slot, 0, 0});
      emit(Opcode::kCALLTHIS0_IMM8_V8, {slot, receiver});
    };
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kISTRUE);
    const auto branch = bytes.size();
    emit(Opcode::kJEQZ_IMM8, {0});
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kLDOBJBYNAME_IMM8_ID16, {3, 0, 0});
    emit(Opcode::kSTA_V8, {predicate});
    emit(Opcode::kISTRUE);
    emit(Opcode::kJEQZ_IMM8, {6});
    emit(Opcode::kLDA_V8, {predicate});
    emit(Opcode::kJMP_IMM8, {4});
    emit(Opcode::kCREATEEMPTYARRAY_IMM8, {5});
    invoke(6, mode == CatchSelection::kReceiver ? predicate : source);
    emit(Opcode::kJMP_IMM8, {4});
    bytes[branch + 1] = static_cast<std::uint8_t>(bytes.size() - branch);
    emit(Opcode::kCREATEEMPTYARRAY_IMM8, {7});
    invoke(8, predicate);
  } else if (Nested(mode)) {
    // [source ? source() : undefined, ...(source ? [[source ? source() : undefined]] : [])]
    constexpr std::uint8_t arm = predicate, child = 4;
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kISTRUE);
    const auto branch = bytes.size();
    emit(Opcode::kJEQZ_IMM8, {0});
    emit(Opcode::kCREATEEMPTYARRAY_IMM8, {6});
    emit(Opcode::kSTA_V8, {arm});
    if (NestedField(mode)) emit(Opcode::kCREATEEMPTYOBJECT);
    else emit(Opcode::kCREATEEMPTYARRAY_IMM8, {7});
    emit(Opcode::kSTA_V8, {child});
    if (mode == CatchSelection::kNestedPublished || mode == CatchSelection::kFieldPublished) {
      emit(Opcode::kLDA_V8, {child});
      emit(Opcode::kSTA_V8, {saved});
    }
    choose(source, 8);
    if (NestedField(mode)) emit(Opcode::kSTOWNBYNAME_IMM8_ID16_V8, {9, 0, 0, child});
    else emit(Opcode::kSTOWNBYINDEX_IMM8_V8_IMM16, {9, child, 0, 0});
    emit(Opcode::kLDA_V8, {child});
    emit(Opcode::kSTOWNBYINDEX_IMM8_V8_IMM16, {10, arm, 0, 0});
    emit(Opcode::kLDA_V8, {arm});
    emit(Opcode::kJMP_IMM8, {4});
    bytes[branch + 1] = static_cast<std::uint8_t>(bytes.size() - branch);
    emit(Opcode::kCREATEEMPTYARRAY_IMM8, {11});
  } else emit(Opcode::kLDA_V8, {source});
  emit(Opcode::kSTARRAYSPREAD_V8_V8, {array, cursor});
  if (mode == CatchSelection::kAfterSpread) publish();
  if (mode == CatchSelection::kBeforeSpread || mode == CatchSelection::kAfterSpread) {
    emit(Opcode::kLDA_V8, {source});
    emit(Opcode::kCALLARG0_IMM8, {3});
  }
  emit(Opcode::kLDA_V8, {array});
  emit(Opcode::kRETURN);
  return bytes;
}
std::vector<std::uint8_t> SpreadArray(bool rhs, bool staging, std::uint32_t& begin) {
  const auto op=[](abc::Opcode opcode){return static_cast<std::uint8_t>(opcode);};
  // A fresh array and numeric cursor exist before the throwing operation.
  // Handler observation is an independent use, not a compiler-shape predicate.
  std::vector<std::uint8_t> bytes{op(abc::Opcode::kCREATEEMPTYARRAY_IMM8),0,
      op(abc::Opcode::kSTA_V8),0,op(abc::Opcode::kLDAI_IMM32),0,0,0,0,
      op(abc::Opcode::kSTA_V8),1,op(abc::Opcode::kLDA_V8),2};
  if (staging) {
    bytes.back() = 4; // sole parameter follows four local registers
    bytes.insert(bytes.begin(), {op(abc::Opcode::kLDAI_IMM32),0,0,0,0,op(abc::Opcode::kSTA_V8),2});
  }
  begin=static_cast<std::uint32_t>(bytes.size());
  if (rhs) bytes.insert(bytes.end(), {op(abc::Opcode::kCALLARG0_IMM8),0});
  if (staging) bytes.insert(bytes.end(), {op(abc::Opcode::kSTA_V8),3,
      op(abc::Opcode::kLDAI_IMM32),1,0,0,0,op(abc::Opcode::kSTA_V8),2,op(abc::Opcode::kLDA_V8),3});
  bytes.insert(bytes.end(),{op(abc::Opcode::kSTARRAYSPREAD_V8_V8),0,1,
      op(abc::Opcode::kLDA_V8),0,op(abc::Opcode::kRETURN)});
  return bytes;
}
std::vector<std::uint8_t> ProtectedPattern(std::vector<PatternSite>& sites) {
  using Op = abc::Opcode;
  const auto byte = [](Op code) { return static_cast<std::uint8_t>(code); };
  constexpr std::uint8_t record = 0, item = 1;
  // Destructure the array under the same catch as its throwing initializer.
  // No surrounding iterator supplies an exception port for these actions.
  auto bytes = SelectedArray(CatchSelection::kUniform);
  bytes.pop_back();  // Keep the array value instead of returning it.
  const auto action = [&](PatternAction kind, Op opcode) {
    sites.push_back({{static_cast<std::uint32_t>(bytes.size())}, kind, {record}, opcode});
    bytes.insert(bytes.end(), {byte(opcode), record});
  };
  action(PatternAction::kAcquire, Op::kGETITERATOR_IMM8);
  bytes.insert(bytes.end(), {byte(Op::kSTA_V8), record});
  action(PatternAction::kStep, Op::kLDA_V8);
  bytes.insert(bytes.end(), {byte(Op::kSTA_V8), item});
  action(PatternAction::kClose, Op::kLDA_V8);
  bytes.insert(bytes.end(), {byte(Op::kLDA_V8), item, byte(Op::kRETURN)});
  return bytes;
}
void Run(bool observe, bool outside = false, bool rhs = false, bool staging = false,
         CatchSelection selection = CatchSelection::kNone) {
  const auto op=[](abc::Opcode opcode){return static_cast<std::uint8_t>(opcode);};
  std::uint32_t begin = 0;
  const bool selected = selection != CatchSelection::kNone;
  std::vector<PatternSite> sites;
  const bool pattern = selection == CatchSelection::kPattern;
  const auto contract = (pattern || GuardCompare(selection)) ? SourceContract::kLanguageSourceV10 : SourceContract::kLanguageSourceV1;
  auto bytes = pattern ? ProtectedPattern(sites) :
      selected ? SelectedArray(selection) : SpreadArray(rhs, staging, begin);
  const auto handler=static_cast<std::uint32_t>(bytes.size());
  if(staging || selected)bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),2});
  if(observe)bytes.insert(bytes.end(),{op(abc::Opcode::kLDA_V8),0});
  bytes.push_back(op(abc::Opcode::kRETURN));
  auto body=test::Body(bytes);
  abc::TryRegion region;region.offset={outside ? begin : 0};region.length=handler-region.offset.value;region.handler_count=1;
  abc::CatchHandler caught;caught.offset={handler};caught.length=bytes.size()-handler;
  body.tries.push_back(region);body.handlers.push_back(caught);
  const auto frame=std::get<abc::FrameLayout>(abc::BuildFrameLayout(
      (Nested(selection) || ModuleCall(selection) || GuardCompare(selection)) ? 5 : staging || selected ? 4 : 2,1,{}));
  const auto flow=Take<ExceptionFlow>(BuildExceptionFlow(body,abc::ProfileId::kDynamic1206,
      frame.registers, {}, nullptr, {}, sites), "flow");

  const auto ssa=Take<ExceptionSsa>(ExceptionSsa::Build(flow,frame.registers), "ssa");
  std::vector<EntryValueFact> entries;
  for(std::size_t i=0;i<ssa.Values().size();++i) {
    const auto& value=ssa.Values()[i];const auto* reg=std::get_if<abc::RegisterId>(&value.slot);
    if(reg&&reg->value>=frame.locals&&std::holds_alternative<MethodEntry>(value.origin))
      entries.push_back({{static_cast<std::uint32_t>(i)},ValueKinds::Language()});
  }
  const auto env=std::get<EnvironmentFlow>(AnalyzeExceptionEnvironments(flow));

  const auto captures = Take<ExceptionCaptures>(PlanExceptionCaptures(flow, env), "captures");
  const auto modules = Take<ExceptionModules>(ProveExceptionModules(flow, ssa), "modules");
  const auto arithmetic = SpreadPredicate(selection) ? ArithmeticSemantics::kSourceNumeric : ArithmeticSemantics::kPinnedRuntime;
  const auto values=Take<ExceptionValueFlow>(ExceptionValueFlow::Build(flow,ssa,entries,PendingExceptionValues::kLanguage,
      ModuleCall(selection) ? modules.loads : captures.loads, {}, CallResultValues::kLanguage, FrameReceiver::kUnknown, arithmetic), "values");
  const auto proof=Take<ExceptionInputProof>(VerifyExceptionInputs(flow,ssa,env,values), "proof");
  const PhasedValueInput input{flow,ssa,env,values,proof,frame};
  const auto graph=Take<ValueProgram>(ImportPhasedValues(input), "import");
  std::vector<ExpressionConstant> constants(graph.ops.size());
  std::vector<std::u16string> names{u"source"};
  if (NestedField(selection)) {
    names.push_back(u"choice");
    for (std::size_t i = 0; i < graph.ops.size(); ++i)
      if (std::holds_alternative<ValueOwnWrite>(graph.ops[i].operation)) constants[i] = NameId{1};
  }
  if (LexicalCall(selection) || Receiver(selection) || ModuleCall(selection) || Guarded(selection) ||
      selection == CatchSelection::kFallback ||
      selection == CatchSelection::kFallbackChanged) {
    names.push_back(u"capture");
    names.push_back(u"read");
    for (std::size_t i = 0; i < graph.ops.size(); ++i)
      if (std::holds_alternative<ValueNamedRead>(graph.ops[i].operation)) constants[i] = NameId{2};
  }
  std::vector<ModuleEvaluation> bindings;
  if (ModuleCall(selection)) {
    const auto pairs = Take<ModuleGuards>(BuildPhasedModuleGuards(input, graph), "module guards");
    for (const auto& pair : pairs.pairs) {
      const auto read = std::get<ValueModuleRead>(graph.ops[pair.read.value].operation);
      bindings.push_back({pair, read, {{1}, {read.slot.value}}});
    }
  }
  const ExpressionConstants resolved{constants,names.size()};
  const auto guards = Take<GuardedReads>(ProveGuardedReads(graph), "guards");
  const auto result = LexicalCall(selection) || Guarded(selection) ?
      BuildPhasedEvaluationPlan(graph, IncomingCells::kConditional, {}, {}, {}, {}, ClosureWrites::kLanguage,
          {contract, resolved, names}, guards.reads) :
      BuildPhasedEvaluationPlan(graph,IncomingCells::kReject,{},bindings,{},{},ClosureWrites::kUnknown,
          {contract,resolved,names});
  if (selection == CatchSelection::kNestedPublished || selection == CatchSelection::kFieldPublished) {
    test::Check(std::holds_alternative<EvaluationFailure>(result));
    return;
  }
  if (selection == CatchSelection::kBeforeSpread) {
    const auto& failure = std::get<EvaluationFailure>(result);
    const auto cause = std::get<ArrayInitializationError>(failure.evaluation.plan_cause);
    test::Check(cause == ArrayInitializationError::kCatch || cause == ArrayInitializationError::kCatchStaging);
    return;
  }
  if (selection == CatchSelection::kSpreadPredicateChanged) {
    test::Check(std::get<ArrayInitializationError>(std::get<EvaluationFailure>(result).evaluation.plan_cause) == ArrayInitializationError::kCatchStaging);
    return;
  }
  if (selection == CatchSelection::kGuardCompareChanged) {
    // The catch reads a different register value if spread throws.
    test::Check(std::get<EvaluationFailure>(result).kind == EvaluationError::kCatchState);
    return;
  }
  if (selection == CatchSelection::kLexicalCallChanged || selection == CatchSelection::kModuleChanged ||
      selection == CatchSelection::kFallbackChanged || selection == CatchSelection::kChanged ||
      selection == CatchSelection::kSavedPredicateChanged ||
      selection == CatchSelection::kGuardChanged) {
    const auto& failure = std::get<EvaluationFailure>(result);
    const auto* cause = std::get_if<ArrayInitializationError>(&failure.evaluation.plan_cause);
    test::Check((cause && *cause == ArrayInitializationError::kCatchStaging) ||
        failure.evaluation.input_check == EvaluationInputCheck::kArrayOperandUse);
    return;
  }
  if(staging || observe) {
    const auto& failure = std::get<EvaluationFailure>(result);
    const auto cause = std::get<ArrayInitializationError>(failure.evaluation.plan_cause);
    test::Check(cause==ArrayInitializationError::kCatchStaging ||
        (!staging && (cause==ArrayInitializationError::kEscape || cause==ArrayInitializationError::kCatch)));
    return;
  }
  if(const auto* error=std::get_if<EvaluationFailure>(&result))std::cerr<<"eval "<<unsigned(error->kind)<<'\n';
  test::Check(std::holds_alternative<EvaluationPlan>(result));
  const auto& evaluation=std::get<EvaluationPlan>(result);
  if (LexicalCall(selection)) {
    test::Check(evaluation.phase_selections.size() == 2 && HasArraySelections(evaluation));
    // The inner selection owns its callee. Moving the same read into the
    // outer predicate would duplicate it before the selected argument.
    const auto inner = std::ranges::find_if(evaluation.phase_selections, [](const auto& selected) {
      return std::holds_alternative<PhaseCallReference>(selected.owner);
    });
    test::Check(inner != evaluation.phase_selections.end());
    const auto& reference = std::get<PhaseCallReference>(inner->owner);
    test::Check(std::holds_alternative<ValueLexicalLoad>(graph.ops[reference.callee.value].operation));
    test::Check(evaluation.phase_references.at(reference.callee.value) == graph.ops[reference.call.value].first_use);
    test::Check(!evaluation.phase_prefixes.at(reference.callee.value));
  }
  if (Receiver(selection)) {
    std::size_t members = 0;
    for (const auto& use : graph.uses)
      if (use.role == OperandRole::kReceiver && IsMemberReceiver(graph, evaluation, use, true)) ++members;
    // Only the outer call can consume a member reference when the inner
    // call explicitly binds source instead of the selected base.
    test::Check(members == (selection == CatchSelection::kReceiver ? 2U : 1U));
    if (selection == CatchSelection::kOtherReceiver) return;
  }
  if (SpreadPredicate(selection)) {
    test::Check(evaluation.phase_selections.size() == 2 && HasArraySelections(evaluation));
  } else if (GuardCompare(selection)) {
    test::Check(guards.reads.size() == 1 && evaluation.phase_selections.size() == 2);
    const auto use = evaluation.phase_references.at(guards.reads.front().read.value);
    test::Check(use && graph.uses[use->value].role == OperandRole::kBase);
  } else if (Guarded(selection)) {
    test::Check(guards.reads.size() == 1 && evaluation.phase_selections.size() == 1);
    const auto& choice = evaluation.phase_selections.front();
    test::Check(choice.input && SelectedArrayInput(evaluation, *choice.input) == choice.value);
    test::Check(evaluation.phase_prefixes.at(guards.reads.front().read.value) == choice.branch);
  } else if (selected && !pattern && !ModuleCall(selection)) test::Check(evaluation.exception_stage_domain == ExceptionStageDomain::kUniform);
  if (ModuleCall(selection)) test::Check(evaluation.phase_selections.size() == 2);
  if (selection == CatchSelection::kFallback) test::Check(evaluation.phase_selections.size() == 2);
  if (Nested(selection)) test::Check(evaluation.phase_selections.size() == 3);
  if (selection == CatchSelection::kSavedPredicate) {
    test::Check(evaluation.phase_selections.size() == 1 && HasArraySelections(evaluation));
    const auto& choice = evaluation.phase_selections.front();
    test::Check(choice.input && SelectedArrayInput(evaluation, *choice.input) == choice.value);
  }
  const auto regions=std::get<ExceptionPlan>(BuildExceptionPlan(body,graph,input));
  const auto control=std::get<ExceptionControl>(BuildExceptionControl(body,graph,input,regions));
  const ExceptionTreeInput context{body,input,regions,control};
  FunctionSyntax syntax{};syntax.callable=CallableKind::kFunction;syntax.strictness=Strictness::kStrict;
  syntax.identity.contract=contract;syntax.names=names;
  syntax.parameters={{NameId{0},NameEvidence::kDebugRange}};
  if (ModuleCall(selection)) syntax.modules = {{{{1}, {0}}, {1}, ModuleAccess::kReadOnly, NameEvidence::kSynthesized}};
  if (LexicalCall(selection) || Guarded(selection)) {
    syntax.owner = {2};
    syntax.captures.push_back({CellId{0}, {{1}, {0}}, {1}});
  }
  auto built=BuildExceptionFunctionDraft(graph,context,evaluation,syntax,resolved);
  if(outside) { test::Check(std::holds_alternative<FunctionTreeFailure>(built)); return; }
  if(const auto* error=std::get_if<FunctionTreeFailure>(&built))std::cerr<<"tree "<<unsigned(error->kind)<<"\n";
  test::Check(std::holds_alternative<ExceptionFunctionDraft>(built));
  const auto& tree=std::get<ExceptionFunctionDraft>(built).tree;
  const auto verified = Take<TreeSemantics>(VerifyExceptionTreeSemantics(
      graph, context, evaluation, tree, resolved), "tree semantics");
  auto changed=tree;
  if (pattern) {
    const auto& original = verified.flow.original;
    test::Check(original && !original->iterations && original->has_array_patterns);
    std::size_t staged = 0;
    for (const auto& stage : original->exception_stages) {
      if (std::holds_alternative<ValueArrayPattern>(graph.ops[stage.operation.value].operation)) ++staged;
    }
    test::Check(staged != 0);
    std::size_t count = 0;
    for (const auto& op : original->operations) {
      if (!op.expression) continue;
      auto* node = std::get_if<ArrayPatternExpr>(&changed.expressions[op.expression->value].expression);
      if (!node) continue;
      test::Check(op.intrinsic_expression == op.expression &&
                  op.completion == OriginalCompletionBoundary::kIntrinsicAction);
      if (node->action == PatternAction::kStep) node->action = PatternAction::kClose;
      ++count;
    }
    test::Check(count == sites.size());
    test::Check(std::holds_alternative<TreeSemanticError>(
        VerifyExceptionTreeSemantics(graph, context, evaluation, changed, resolved)));
    return;
  }
  for(auto& node:changed.expressions)if(auto* element=std::get_if<ArrayElement>(&node.expression))
    if(auto* spread=std::get_if<ArraySpreadElement>(&element->element)) {element->element=ArrayValueElement{spread->iterable};break;}
  test::Check(std::holds_alternative<TreeSemanticError>(VerifyExceptionTreeSemantics(graph,context,evaluation,changed,resolved)));
}
int main() {
  Run(false, false, false, false, CatchSelection::kLexicalCall);
  Run(false, false, false, false, CatchSelection::kLexicalCallChanged);
  Run(false, false, false, false, CatchSelection::kSpreadPredicate);
  Run(false, false, false, false, CatchSelection::kSpreadPredicateChanged);
  Run(false, false, false, false, CatchSelection::kGuardCompare);
  Run(false, false, false, false, CatchSelection::kGuardCompareChanged);
  Run(false, false, false, false, CatchSelection::kReceiver);
  Run(false, false, false, false, CatchSelection::kOtherReceiver);
  Run(false, false, false, false, CatchSelection::kModuleCall);
  Run(false, false, false, false, CatchSelection::kModuleChanged);
  Run(false, false, false, false, CatchSelection::kFallback);
  Run(false, false, false, false, CatchSelection::kFallbackChanged);
  Run(false, false, false, false, CatchSelection::kNested);
  Run(false, false, false, false, CatchSelection::kNestedPublished);
  Run(false, false, false, false, CatchSelection::kField);
  Run(false, false, false, false, CatchSelection::kFieldPublished);
  Run(false, false, false, false, CatchSelection::kGuard);
  Run(false, false, false, false, CatchSelection::kGuardChanged);
  Run(false, false, false, false, CatchSelection::kPattern);
  Run(false, false, false, false, CatchSelection::kSavedPredicate);
  Run(false, false, false, false, CatchSelection::kSavedPredicateChanged);
  Run(false, false, false, false, CatchSelection::kBeforeSpread);
  Run(false, false, false, false, CatchSelection::kAfterSpread);
  Run(false, false, false, false, CatchSelection::kUniform);
  Run(false, false, false, false, CatchSelection::kChanged);
  Run(false); Run(true); Run(false,true); Run(false,false,true); Run(false,true,true); Run(false,false,true,true);
}

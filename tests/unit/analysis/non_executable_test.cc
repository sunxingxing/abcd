// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/semantic_ir.h"
#include "abcd/analysis/environment_flow.h"
#include "abcd/analysis/isa_catalog.h"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <variant>
#include <vector>
#include "analysis/ssa_fixture.h"
#include "skipped_branches.h"

namespace {
using namespace abcd;
using Op = abc::Opcode;
using test::Check;
constexpr auto Byte(Op opcode) { return static_cast<std::uint8_t>(opcode); }
constexpr auto kUnsupported = Byte(Op::kJSTRICTEQNULL_IMM8);
void CheckDeadDispatchSnapshot() {
  // Both arms kill the local reload, including the normal edge of a
  // possibly throwing environment allocation. Keep the call and its PC.
  const std::vector<std::uint8_t> bytes{
      Byte(Op::kSTA_V8), 2, Byte(Op::kLDTRUE),
      Byte(Op::kSTRICTNOTEQ_IMM8_V8), 0, 1, Byte(Op::kJEQZ_IMM8), 9,
      Byte(Op::kLDA_V8), 2, Byte(Op::kNEWLEXENV_IMM8), 1,
      Byte(Op::kLDA_V8), 2, Byte(Op::kRETURNUNDEFINED),
      Byte(Op::kLDA_V8), 2, Byte(Op::kLDA_V8), 0, Byte(Op::kCALLARG0_IMM8), 0,
      Byte(Op::kSTA_V8), 2, Byte(Op::kJMP_IMM8), 235};
  const auto original = test::Body(bytes);
  const auto copy = analysis::CopyWithSkippedBranches(original, 3, 4);
  Check(copy.has_value());
  auto direct = original;
  analysis::ProjectSkippedBranches(direct, 3, 4);
  Check(original.instructions.front().decoded.opcode == Op::kSTA_V8);
  for (const auto* result : std::array<const abc::MethodBody*, 2>{&*copy, &direct}) {
    Check(result->instructions.size() == original.instructions.size());
    for (std::size_t i = 0; i < original.instructions.size(); ++i) {
      const auto& before = original.instructions[i];
      const auto& after = result->instructions[i];
      Check(before.offset == after.offset && before.branch_target == after.branch_target);
      Check(before.decoded.size == after.decoded.size);
      const auto pc = before.offset.value;
      const bool dead = pc == 0 || pc == 8 || pc == 12 || pc == 15 || pc == 21;
      Check(after.decoded.opcode == (dead ? Op::kNOP : before.decoded.opcode));
    }
    Check(!analysis::CopyWithSkippedBranches(*result, 3, 4));
    Check(std::holds_alternative<analysis::SemanticMethod>(
        analysis::BuildSemanticMethod(*result, abc::ProfileId::kDynamic1206, 4)));
  }
  Check(!analysis::CopyWithSkippedBranches(original, 2, 4));  // Snapshot aliases a parameter.
  Check(!analysis::CopyWithSkippedBranches(original, 3, 2));
  auto different = bytes;
  different[3] = Byte(Op::kSTRICTEQ_IMM8_V8);
  Check(analysis::CopyWithSkippedBranches(test::Body(different), 3, 4).has_value());
  auto caught = original;
  caught.handlers.emplace_back();
  Check(!analysis::CopyWithSkippedBranches(caught, 3, 4));
  auto changed = bytes;
  changed[14] = Byte(Op::kRETURN);  // Live return value.
  Check(!analysis::CopyWithSkippedBranches(test::Body(changed), 3, 4));
  changed = bytes;
  changed[17] = Byte(Op::kCALLARG0_IMM8);  // A read/write of the accumulator.
  Check(!analysis::CopyWithSkippedBranches(test::Body(changed), 3, 4));
  changed = bytes;
  changed[2] = Byte(Op::kDEBUGGER);
  Check(!analysis::CopyWithSkippedBranches(test::Body(changed), 3, 4));
  changed = bytes;
  changed[19] = Byte(Op::kCALLRANGE_IMM8_IMM8_V8);
  changed.insert(changed.begin() + 21, {2, 1});  // Arguments v1..v2.
  changed.back() -= 2;
  Check(!analysis::CopyWithSkippedBranches(test::Body(changed), 3, 4));
}
void CheckClosureLoopEntry() {
  // The first branch may enter the suffix before the first header visit.
  // Both arms create closures. One form also writes a local on each edge.
  for (const bool stored : {false, true}) {
    std::vector<std::uint8_t> bytes{Byte(Op::kLDA_V8), 0, Byte(Op::kJEQZ_IMM16),
        static_cast<std::uint8_t>(stored ? 26 : 19), 0, Byte(Op::kLDA_V8), 2};
    if (stored) bytes.insert(bytes.end(), {Byte(Op::kSTA_V8), 3, Byte(Op::kJMP_IMM32), 33, 0, 0, 0,
        Byte(Op::kNOP), Byte(Op::kNOP)});
    else bytes.insert(bytes.end(), {Byte(Op::kJMP_IMM8), 2});
    const auto header = bytes.size();
    bytes.insert(bytes.end(), {Byte(Op::kLDA_V8), 2, Byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 1, 0, 0,
        Byte(Op::kLDA_V8), 1, Byte(Op::kJEQZ_IMM8), 3, Byte(Op::kRETURN),
        Byte(Op::kLDA_V8), 2, Byte(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 2, 0, 0});
    if (stored) bytes.insert(bytes.end(), {Byte(Op::kSTA_V8), 3, Byte(Op::kJMP_IMM32), 10, 0, 0, 0,
        Byte(Op::kLDA_V8), 3, Byte(Op::kJMP_IMM16), 228, 255,
        Byte(Op::kLDA_V8), 3, Byte(Op::kJMP_IMM16), 223, 255});
    else bytes.insert(bytes.end(), {Byte(Op::kJMP_IMM16), 237, 255});
    const auto original = test::Body(bytes);
    const auto run = [](const abc::MethodBody& body, bool initial, unsigned loops) {
      std::array<unsigned, 4> reg{initial, 0, 7, 0};
      std::vector<std::pair<unsigned, unsigned>> events;
      unsigned acc = 0;
      auto pc = body.instructions.begin();
      for (unsigned steps = 0; steps < 150; ++steps) {
        Check(pc != body.instructions.end());
        const auto& op = pc->decoded;
        const auto arg = op.operands[0].raw_bits;
        switch (op.opcode) {
          case Op::kLDA_V8:
            if (arg == 1) { acc = loops == 0; if (loops) --loops; }
            else acc = reg.at(arg);
            break;
          case Op::kSTA_V8:
            reg.at(arg) = acc;
            events.emplace_back(pc->offset.value, acc);
            break;
          case Op::kLDTRUE: acc = 1; break;
          case Op::kDEFINEFUNC_IMM8_ID16_IMM8:
            acc = 10 + op.operands[1].raw_bits;
            events.emplace_back(pc->offset.value, acc);
            break;
          case Op::kRETURN: return events;
          case Op::kJEQZ_IMM16: case Op::kJEQZ_IMM8:
            if (acc) break;
            [[fallthrough]];
          case Op::kJMP_IMM8: case Op::kJMP_IMM16: case Op::kJMP_IMM32:
            pc = std::ranges::lower_bound(body.instructions, *pc->branch_target, {}, &abc::BodyInstruction::offset);
            continue;
          default: Check(false);
        }
        ++pc;
      }
      Check(false);
      return events;
    };
    const auto copy = analysis::CopyWithSkippedBranches(original);
    Check(copy.has_value());
    auto in_place = original;
    analysis::ProjectSkippedBranches(in_place);
    for (const auto* result : std::array<const abc::MethodBody*, 2>{&*copy, &in_place}) {
      Check(std::ranges::count_if(result->instructions, [](const auto& op) {
        return op.decoded.opcode == Op::kDEFINEFUNC_IMM8_ID16_IMM8;
      }) == 2);
      Check(!analysis::CopyWithSkippedBranches(*result));
      Check(std::holds_alternative<analysis::SemanticMethod>(
          analysis::BuildSemanticMethod(*result, abc::ProfileId::kDynamic1206, 4)));
      for (bool initial : {false, true}) for (unsigned loops : {0U, 1U, 3U})
        Check(run(*result, initial, loops) == run(original, initial, loops));
    }
    for (auto index : {header, header + 12}) {
      auto reads = bytes;
      reads[index] = Byte(Op::kSTA_V8);
      Check(!analysis::CopyWithSkippedBranches(test::Body(reads)));
    }
    auto growing = bytes;
    growing[header] = growing[header + 12] = Byte(Op::kNEWLEXENV_IMM8);
    auto unjoined = test::Body(growing);
    Check(!analysis::CopyWithSkippedBranches(unjoined));
    analysis::ProjectSkippedBranches(unjoined);
    Check(unjoined.instructions.size() == original.instructions.size() &&
          unjoined.instructions[1].branch_target == original.instructions[1].branch_target);
    auto caught = original;
    caught.handlers.emplace_back();
    Check(!analysis::CopyWithSkippedBranches(caught));
    if (stored) {
      bytes[50] = 235;  // Backedge reload now reaches the other arm.
      Check(!analysis::CopyWithSkippedBranches(test::Body(bytes)));
    }
  }
}
void CheckShortLoopEntry() {
  // The first branch cannot reach the end with a signed eight-bit offset.
  // A copy for the later edge must include the accumulator reload.
  for (const auto branch : {Op::kJEQZ_IMM8, Op::kJNEZ_IMM8}) {
    std::vector<std::uint8_t> bytes{Byte(Op::kLDTRUE), Byte(branch), 123};
    bytes.resize(119, Byte(Op::kNOP));
    bytes.insert(bytes.end(), {Byte(Op::kLDA_V8), 0, Byte(branch), 3, Byte(Op::kRETURN),
        Byte(Op::kLDNULL), Byte(Op::kSTRICTEQ_IMM8_V8), 0, 1, Byte(Op::kJMP_IMM8), 2,
        Byte(Op::kLDA_V8), 1, Byte(Op::kJMP_IMM8), 243});
    auto body = test::Body(bytes);
    const auto size = body.instructions.size();
    const auto copy = analysis::CopyWithSkippedBranches(body);
    Check(copy && body.instructions.size() == size);
    analysis::ProjectSkippedBranches(body);
    for (const auto* result : std::array<const abc::MethodBody*, 2>{&*copy, &body}) {
      const auto& code = result->instructions;
      Check(code.size() == size + 4 && code[1].branch_target == abc::CodeOffset{124});
      Check(code[size - 7].branch_target == abc::CodeOffset{134});
      Check(code[size - 7].decoded.branch_delta == 13 && code[size - 7].decoded.operands[0].raw_bits == 13);
      Check(code[size].decoded.opcode == Op::kLDNULL && code[size + 1].decoded.opcode == Op::kSTRICTEQ_IMM8_V8);
      Check(code[size + 2].decoded.opcode == Op::kLDA_V8 && code[size + 2].decoded.operands[0].raw_bits == 1);
      Check(code.back().branch_target == abc::CodeOffset{119} && code.back().decoded.branch_delta == -21);
      Check(!analysis::CopyWithSkippedBranches(*result));
    }
    // The later branch also falls out of range. Never truncate either offset.
    bytes.insert(bytes.end(), 120, Byte(Op::kRETURN));
    Check(!analysis::CopyWithSkippedBranches(test::Body(bytes)));
  }
}
void CheckSplitLoopEntry() {
  // Three independent tests enter overlapping suffixes of one loop arm.
  // A shared suffix must not make any earlier split disappear.
  for (const unsigned length : {200u, 201u, 400u, 800u}) {
    std::vector<std::uint8_t> bytes{
        Byte(Op::kJEQZ_IMM16), 21, 0, Byte(Op::kJEQZ_IMM16), 19, 0, Byte(Op::kJEQZ_IMM16), 17, 0,
        Byte(Op::kLDA_V8), 0,
        Byte(Op::kJEQZ_IMM16), 10, 0, Byte(Op::kJEQZ_IMM16), 8, 0, Byte(Op::kJEQZ_IMM16), 6, 0,
        Byte(Op::kRETURN)};
    bytes.insert(bytes.end(), length, Byte(Op::kLDTRUE));
    const auto back = static_cast<std::uint16_t>(9 - bytes.size());
    bytes.insert(bytes.end(), {Byte(Op::kJMP_IMM16), static_cast<std::uint8_t>(back),
                              static_cast<std::uint8_t>(back >> 8)});
    auto body = test::Body(bytes);
    const auto original = body.instructions.size();
    const auto copy = analysis::CopyWithSkippedBranches(body);
    Check(copy && copy->instructions.size() == original + 3 * length);
    analysis::ProjectSkippedBranches(body);
    for (const auto* result : std::array<const abc::MethodBody*, 2>{&*copy, &body}) {
      const auto& code = result->instructions;
      auto next = original;
      for (unsigned arm = 0; arm < 3; ++arm) {
        Check(code[arm].branch_target == code[next].offset);
        Check(code[arm + 4].branch_target == abc::CodeOffset{21 + arm});
        next += length - arm + 1;
        Check(code[next - 1].branch_target == code[3].offset);
      }
      Check(next == code.size());
    }
  }
  // The call may run on entry, then again after each failed header test.
  const std::vector<std::uint8_t> program{
      Byte(Op::kLDTRUE), Byte(Op::kJEQZ_IMM16), 9, 0,
      Byte(Op::kLDA_V8), 0, Byte(Op::kJEQZ_IMM16), 4, 0, Byte(Op::kRETURN),
      Byte(Op::kCALLTHIS0_IMM8_V8), 0, 1, Byte(Op::kJMP_IMM8), 247};
  for (auto entry : {Op::kJEQZ_IMM16, Op::kJNEZ_IMM16}) {
    auto bytes = program;
    bytes[1] = Byte(entry);
    auto body = test::Body(bytes);
    const auto copy = analysis::CopyWithSkippedBranches(body);
    Check(copy && body.instructions.size() == 7);
    analysis::ProjectSkippedBranches(body);
    for (const auto* result : std::array<const abc::MethodBody*, 2>{&*copy, &body}) {
      const auto& code = result->instructions;
      Check(code.size() == 9 && code[1].decoded.opcode == entry);
      Check(code[1].branch_target == code[7].offset && code[7].offset.value == 15);
      Check(code[1].decoded.branch_delta == 14 && code[1].decoded.operands[0].raw_bits == 14);
      Check(code[3].branch_target == code[5].offset && code[5].offset.value == 10);
      Check(code[7].decoded.opcode == Op::kCALLTHIS0_IMM8_V8 &&
            code[7].decoded.operands[1].raw_bits == 1);
      Check(code[8].branch_target == code[2].offset && code[6].branch_target == code[2].offset);
      Check(code[8].decoded.opcode == Op::kJMP_IMM32 && code[8].decoded.branch_delta == -14);
      Check(!analysis::CopyWithSkippedBranches(*result));
      Check(std::holds_alternative<analysis::SemanticMethod>(
          analysis::BuildSemanticMethod(*result, abc::ProfileId::kDynamic1206, 2)));
    }
  }
  auto caught = test::Body(program);
  caught.handlers.emplace_back();
  Check(!analysis::CopyWithSkippedBranches(caught));
  const auto reject = [&](std::size_t index, std::initializer_list<std::uint8_t> replacement) {
    auto changed = program;
    std::copy(replacement.begin(), replacement.end(), changed.begin() + index);
    auto input = test::Body(changed);
    Check(!analysis::CopyWithSkippedBranches(input));
    analysis::ProjectSkippedBranches(input);
    Check(input.instructions[1].branch_target == abc::CodeOffset{10});
    Check(input.instructions.back().offset.value == 13);
  };
  reject(0, {Byte(Op::kASYNCFUNCTIONENTER)});
  reject(0, {Byte(Op::kDEBUGGER)});
  reject(10, {Byte(Op::kNEWLEXENV_IMM8), 1, Byte(Op::kNOP)});
  reject(13, {Byte(Op::kJNEZ_IMM8), 247});
  reject(14, {252});  // Exits instead of returning to the header.
  reject(13, {Byte(Op::kLDA_V8), 1});  // Fallthrough at the boundary.
}
void CheckIntegerDispatch() {
  // Two arms share a private local store. Each destination restores a
  // different value. A preceding range read ends just before the state.
  const std::vector<std::uint8_t> bytes{
      Byte(Op::kCALLRANGE_IMM8_IMM8_V8), 0, 1, 0,
      Byte(Op::kLDTRUE), Byte(Op::kJNEZ_IMM8), 9,
      Byte(Op::kLDAI_IMM32), 11, 0, 0, 0, Byte(Op::kJMP_IMM8), 7,
      Byte(Op::kLDAI_IMM32), 22, 0, 0, 0, Byte(Op::kSTA_V8), 1,
      Byte(Op::kJMP_IMM8), 10,
      Byte(Op::kLDA_V8), 0, Byte(Op::kRETURN),
      Byte(Op::kLDA_V8), 2, Byte(Op::kRETURN), Byte(Op::kJMP_IMM8), 250,
      Byte(Op::kLDAI_IMM32), 11, 0, 0, 0, Byte(Op::kSTRICTNOTEQ_IMM8_V8), 0, 1,
      Byte(Op::kJEQZ_IMM8), 240,
      Byte(Op::kLDAI_IMM32), 22, 0, 0, 0, Byte(Op::kSTRICTNOTEQ_IMM8_V8), 0, 1,
      Byte(Op::kJEQZ_IMM8), 233, Byte(Op::kJMP_IMM8), 2, Byte(Op::kJMP_IMM8), 226};
  auto body = test::Body(bytes);
  Check(!analysis::CopyWithSkippedBranches(body, 1, 3));
  const auto copy = analysis::CopyWithSkippedBranches(body, 3, 3);
  Check(copy && body.instructions[3].decoded.opcode == Op::kLDAI_IMM32);
  analysis::ProjectSkippedBranches(body, 3, 3);
  for (const auto* projected : std::array<const abc::MethodBody*, 2>{&*copy, &body}) {
    const auto& code = projected->instructions;
    Check(code[3].decoded.opcode == Op::kJMP_IMM32 && code[3].branch_target == abc::CodeOffset{23});
    Check(code[3].decoded.branch_delta == 16 && code[3].decoded.operands[0].raw_bits == 16);
    Check(code[5].decoded.opcode == Op::kJMP_IMM32 && code[5].branch_target == abc::CodeOffset{26});
    Check(code[5].decoded.branch_delta == 12 && code[5].decoded.size == 5);
    Check(code[2].branch_target == code[5].offset && code[8].decoded.opcode == Op::kLDA_V8);
    Check(!analysis::CopyWithSkippedBranches(*projected, 3, 3));
    Check(std::holds_alternative<analysis::SemanticMethod>(
        analysis::BuildSemanticMethod(*projected, abc::ProfileId::kDynamic1206, 3)));
  }
  const auto reject = [&](unsigned index, std::uint8_t replacement) {
    auto changed = bytes;
    changed[index] = replacement;
    auto input = test::Body(changed);
    Check(!analysis::CopyWithSkippedBranches(input, 3, 3));
    analysis::ProjectSkippedBranches(input, 3, 3);
    Check(input.instructions[3].decoded.opcode == Op::kLDAI_IMM32);
    Check(input.instructions[5].decoded.opcode == Op::kLDAI_IMM32);
  };
  reject(2, 2);   // Range includes the state.
  reject(4, Byte(Op::kDEBUGGER));
  reject(6, 7);   // Independent entry at the jump to the store.
  reject(6, 14);  // Another entry at the shared store.
  reject(6, 16);  // Bypass the store.
  reject(6, 36);  // Enter the second comparison.
  reject(8, 33);  // Unknown state.
  reject(24, 1);  // Destination reads the state.
  reject(40, 242);  // Destination skips the accumulator restore.
  reject(42, 11);  // Duplicate case.
  reject(49, Byte(Op::kJNEZ_IMM8));
  auto caught = test::Body(bytes);
  caught.tries.emplace_back();
  Check(!analysis::CopyWithSkippedBranches(caught, 3, 3));
}
void CheckSkippedLoop() {
  const auto environment = [](const abc::MethodBody& body) {
    const auto result = analysis::BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, 4);
    const auto* method = std::get_if<analysis::SemanticMethod>(&result);
    Check(method != nullptr);
    return analysis::AnalyzeEnvironments(body, method->flow, 4);
  };
  // The impossible fallthrough creates a lexical frame on the backedge.
  const auto loop = [](std::uint8_t value, Op entry = Op::kNEWLEXENV_IMM8) {
    return test::Body({Byte(Op::kLDAI_IMM32), value, 0, 0, 0, Byte(Op::kJEQZ_IMM8), 6,
                       Byte(entry), 1, Byte(Op::kJNEZ_IMM8), 0xfe, Byte(Op::kRETURN)});
  };
  auto body = loop(0);
  const auto borrowed = analysis::CopyWithSkippedBranches(body);
  Check(borrowed && borrowed->instructions[2].decoded.opcode == Op::kNOP);
  Check(body.instructions[2].decoded.opcode == Op::kNEWLEXENV_IMM8);
  Check(body.instructions[3].branch_target == abc::CodeOffset{7});
  Check(!analysis::CopyWithSkippedBranches(*borrowed));
  Check(std::holds_alternative<analysis::EnvironmentFlowFailure>(environment(body)));
  analysis::ProjectSkippedBranches(body);
  const auto& code = body.instructions;
  Check(code[0].decoded.opcode == Op::kLDAI_IMM32 && code[1].decoded.opcode == Op::kJEQZ_IMM8);
  Check(code[1].branch_target == abc::CodeOffset{11} && code[1].decoded.branch_delta == 6);
  Check(code[2].decoded.opcode == Op::kNOP && code[3].decoded.opcode == Op::kNOP);
  Check(!code[3].branch_target && code[4].decoded.opcode == Op::kRETURN);
  Check(std::holds_alternative<analysis::EnvironmentFlow>(environment(body)));

  const auto unchanged = [](abc::MethodBody input) {
    Check(!analysis::CopyWithSkippedBranches(input));
    analysis::ProjectSkippedBranches(input);
    Check(input.instructions[3].decoded.opcode == Op::kJNEZ_IMM8);
    Check(input.instructions[3].branch_target == abc::CodeOffset{7});
  };
  unchanged(loop(1));
  unchanged(loop(0, Op::kSUSPENDGENERATOR_V8));
  auto caught = loop(0);
  caught.handlers.push_back({{}, {11}, 1});
  unchanged(caught);
  for (const std::uint8_t delta : {0xfa, 0xfc}) {
    // The suffix can reenter at the guard (without its load) or in the loop.
    unchanged(test::Body({Byte(Op::kLDAI_IMM32), 0, 0, 0, 0, Byte(Op::kJEQZ_IMM8), 6,
                          Byte(Op::kNEWLEXENV_IMM8), 1, Byte(Op::kJNEZ_IMM8), 0xfe,
                          Byte(Op::kJNEZ_IMM8), delta, Byte(Op::kRETURN)}));
  }
  unchanged(test::Body({Byte(Op::kLDAI_IMM32), 0, 0, 0, 0, Byte(Op::kJEQZ_IMM8), 6,
                        Byte(Op::kNEWLEXENV_IMM8), 1, Byte(Op::kJNEZ_IMM8), 0xfe,
                        Byte(Op::kRESUMEGENERATOR), Byte(Op::kRETURN)}));
}

void CheckSkippedBranches() {
  const auto lift = [](const abc::MethodBody& body) {
    return analysis::BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, 4);
  };
  const auto refuses = [&](const abc::MethodBody& body) {
    const auto result = lift(body);
    const auto* error = std::get_if<analysis::SemanticFailure>(&result);
    return error && error->kind == analysis::SemanticError::kNonExecutableInstruction;
  };
  for (const auto jump : {Op::kJEQZ_IMM8, Op::kJNEZ_IMM8}) {
    for (const std::uint8_t value : {0, 1}) {
      auto body = test::Body({Byte(Op::kLDAI_IMM32), value, 0, 0, 0,
                              Byte(jump), 4, kUnsupported, 0, Byte(Op::kRETURN)});
      Check(refuses(body));
      analysis::ProjectSkippedBranches(body);
      const auto& code = body.instructions;
      Check(code.size() == 4 && code.front().decoded.opcode == Op::kLDAI_IMM32);
      Check(code.back().offset.value == 9 && code.back().decoded.opcode == Op::kRETURN);
      if ((value == 0) == (jump == Op::kJEQZ_IMM8)) {
        Check(std::holds_alternative<analysis::SemanticMethod>(lift(body)));
        for (const auto i : {1, 2}) {
          Check(code[i].decoded.opcode == Op::kNOP && code[i].decoded.size == 2);
          Check(!code[i].branch_target && !code[i].decoded.branch_delta);
        }
      } else {
        Check(refuses(body) && code[1].decoded.opcode == jump);
      }
    }
  }
  for (const std::uint8_t entry : {7, 9}) {
    // A second edge can bypass the load or enter the skipped region.
    auto body = test::Body({Byte(Op::kJNEZ_IMM8), entry, Byte(Op::kLDAI_IMM32), 0, 0, 0, 0,
                            Byte(Op::kJEQZ_IMM8), 4, kUnsupported, 0, Byte(Op::kRETURN)});
    analysis::ProjectSkippedBranches(body);
    Check(refuses(body));
    auto caught = test::Body({Byte(Op::kLDAI_IMM32), 0, 0, 0, 0, Byte(Op::kJEQZ_IMM8), 4,
                              kUnsupported, 0, Byte(Op::kRETURN)});
    caught.handlers.push_back({{}, {static_cast<std::uint32_t>(entry - 2)}, 2});
    analysis::ProjectSkippedBranches(caught);
    Check(caught.instructions[1].decoded.opcode == Op::kJEQZ_IMM8);
    Check(caught.instructions[2].decoded.opcode == Op::kJSTRICTEQNULL_IMM8);
  }
  // An incoming edge at an unconditional guard does not change its target.
  auto body = test::Body({Byte(Op::kJEQZ_IMM8), 2, Byte(Op::kJMP_IMM16), 5, 0,
                          kUnsupported, 0, Byte(Op::kRETURNUNDEFINED)});
  analysis::ProjectSkippedBranches(body);
  Check(body.instructions[0].branch_target == abc::CodeOffset{2});
  Check(body.instructions[1].decoded.opcode == Op::kNOP);
  Check(body.instructions[2].decoded.opcode == Op::kNOP);
}
}  // namespace
int main() {
  CheckSkippedBranches();
  CheckSkippedLoop();
  CheckSplitLoopEntry();
  CheckShortLoopEntry();
  CheckClosureLoopEntry();
  CheckDeadDispatchSnapshot();
  CheckIntegerDispatch();
  using namespace abcd;
  static_assert(static_cast<unsigned>(analysis::SemanticError::kResourceLimit) == 6);
  static_assert(static_cast<unsigned>(analysis::SemanticError::kNonExecutableInstruction) == 7);
  for (const auto n : {200,201,400,800}) {
    std::vector<std::uint8_t> loops;
    for (int i = 0; i < n; ++i)
      loops.insert(loops.end(), {Byte(Op::kJMP_IMM8), 5, Byte(Op::kLDTRUE), Byte(Op::kJEQZ_IMM8), 0xff});
    loops.push_back(Byte(Op::kRETURNUNDEFINED));
    auto skipped = test::Body(loops);
    analysis::ProjectSkippedBranches(skipped);
    for (int i = 0; i < n; ++i) {
      Check(skipped.instructions[3 * i].decoded.opcode == Op::kJMP_IMM8);
      Check(skipped.instructions[3 * i + 2].decoded.opcode == Op::kNOP);
    }
    std::vector<std::uint8_t> islands;
    for (int i = 0; i < n; ++i)
      islands.insert(islands.end(), {Byte(Op::kJMP_IMM8), 4, kUnsupported, 0});
    islands.push_back(Byte(Op::kRETURNUNDEFINED));
    auto repeated = test::Body(islands);
    analysis::ProjectSkippedBranches(repeated);
    for (int i = 0; i < n * 2; ++i) Check(repeated.instructions[i].decoded.opcode == Op::kNOP);
    for (int i=0;i<n;++i) for (const auto opcode : analysis::kNonExecutableBranches) {
      const auto* spec = analysis::FindPinnedInstruction(opcode);
      Check(spec != nullptr);
      std::array<std::uint8_t, 8> bytes{};
      bytes[0] = static_cast<std::uint8_t>(opcode);
      const auto decoded = abc::DecodeInstruction(std::span(bytes).first(spec->size), abc::ProfileId::kDynamic1206);
      const auto* instruction = std::get_if<abc::DecodedInstruction>(&decoded);
      Check(instruction != nullptr);
      abc::BodyInstruction site{{0}, *instruction, abc::CodeOffset{0}};
      const auto lifted = analysis::LiftSemanticInstruction(site, abc::ProfileId::kDynamic1206, 4);
      const auto* failure = std::get_if<analysis::SemanticFailure>(&lifted);
      Check(failure && failure->kind == analysis::SemanticError::kNonExecutableInstruction);
      Check(failure->pc.value == 0 && failure->non_executable == analysis::NonExecutable(opcode));
      // A missing resolved target is malformed input, not runtime evidence.
      site.branch_target.reset();
      Check(std::get<analysis::SemanticFailure>(analysis::LiftSemanticInstruction(site,
          abc::ProfileId::kDynamic1206,4)).kind == analysis::SemanticError::kMalformedInstruction);
    }
  }
  Check(!analysis::NonExecutable(abc::Opcode::kJEQZ_IMM8));
  Check(!analysis::NonExecutable(abc::Opcode::kJNEZ_IMM16));
  Check(!analysis::NonExecutable(abc::Opcode::kDYNAMICIMPORT));
}

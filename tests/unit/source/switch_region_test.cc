// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include "../../../src/source/switch_region.h"
#include "../../../src/source/loop_forest.h"
#include "../../../src/source/execution_index.h"
#include "../../../src/analysis/method_analysis_context.h"

#include <iostream>

#include "../../../src/source/function_tree.h"
#include "../../../src/source/function_values.h"
#include "../../../src/source/switch_syntax.h"
#include "../../../src/source/tree_flow.h"
#include "../../../src/source/tree_labels.h"
#include "../../../src/source/tree_semantics.h"
#include "../../../src/source/tree_structure.h"
#include "../../support/analysis/ssa_fixture.h"
using namespace abcd;
using namespace abcd::source;
using test::Check;
namespace {
template <class T, class V>
T Take(V v, std::source_location at = std::source_location::current()) {
  if (!std::holds_alternative<T>(v)) {
    std::cerr << "at " << at.line() << " take " << typeid(T).name()
              << " variant " << v.index() << "\n";
    std::visit(
        [](const auto& x) {
          if constexpr (std::is_enum_v<std::decay_t<decltype(x)>>)
            std::cerr << unsigned(x) << "\n";
        },
        v);
    std::abort();
  }
  return std::get<T>(std::move(v));
}
enum class Targets {
  kDistinct, kAdjacent, kSeparated, kSharedDefault, kSharedJump, kDefaultBeforeGroup,
  kAbruptCase, kAbruptDefault, kSideEntry, kSelectorChange, kNestedSideEntry, kDeepSideEntry, kPrivateSuffix, kLoopBeforeSuffix,
  kLoopInSuffix, kRepeatedLoopExit, kCompetingExits, kCrossedExits, kJoinForest, kIndependentPairs, kWeightedJoins, kLandingRuns,
  kKeyedRuns, kKeyedMissFirst, kKeyedMissSecond, kBodyLoops, kSiblingLoops, kOuterContinue, kOuterBreak, kTerminalArm, kSharedTerminal,
  kKeyedReturn, kBreakDiamond, kIndependentReturns, kOuterMissReturns, kOuterDefaultReturns, kOuterDiamonds,
  kDefaultJoin, kDefaultAfterJoin, kMixedJoins, kBypassReverse, kRejectFirst, kRejectMiddle, kRejectLast
};
enum class OperandOrder { kLeft, kRight, kMixed, kSharedPair };
analysis::ValueProgram Graph(unsigned count, bool copies = false,
                             bool split = false, unsigned width = 2,
                             bool nonadjacent = false, Targets targets = Targets::kDistinct,
                             OperandOrder order = OperandOrder::kLeft,
                             bool crossed_alias = false, bool external_entry = false,
                             bool header_entries = false, int add_at = -1) {
  std::vector<std::uint8_t> code;
  const auto byte = [&](unsigned n) {
    Check(n <= 255);
    code.push_back(n);
  };
  const auto op = [&](abc::Opcode x) { byte(static_cast<unsigned>(x)); };
  const auto jump = [&](abc::Opcode x) {
    const auto pc = code.size();
    op(x);
    byte(0);
    byte(0);
    return pc;
  };
  const auto bind = [&](std::size_t pc, std::size_t target) {
    Check(target >= pc && target - pc < 32768);
    const auto n = target - pc;
    code[pc + 1] = n;
    code[pc + 2] = n >> 8;
  };
  const auto number = [&](unsigned n) {
    op(abc::Opcode::kLDAI_IMM32);
    for (unsigned b = 0; b < 4; ++b) byte((n >> (8 * b)) & 255);
  };
  const auto backward = [&](abc::Opcode opcode, std::size_t header) {
    const auto back = jump(opcode);
    const auto distance = static_cast<std::uint16_t>(header - back);
    code[back + 1] = distance & 255;
    code[back + 2] = distance >> 8;
  };
  const bool diamonds = targets == Targets::kOuterDiamonds;
  const bool outer_default = diamonds || targets == Targets::kOuterDefaultReturns;
  const bool outer_returns = outer_default || targets == Targets::kOuterMissReturns;
  const bool shared_miss = targets == Targets::kDefaultJoin || targets == Targets::kDefaultAfterJoin;
  const bool value_miss = shared_miss && copies;
  const bool breaking = targets == Targets::kOuterBreak;
  const bool shared_terminal = targets == Targets::kSharedTerminal;
  const bool keyed_return = targets == Targets::kKeyedReturn;
  const bool diamond = targets == Targets::kBreakDiamond;
  const bool terminal = targets == Targets::kTerminalArm || shared_terminal || keyed_return;
  std::optional<std::size_t> bypass;
  if ((shared_terminal || keyed_return || diamond) && external_entry) {
    op(abc::Opcode::kLDA_V8);
    byte(3);
    bypass = jump(abc::Opcode::kJEQZ_IMM16);
  }
  const bool enclosing = targets == Targets::kOuterContinue || breaking || terminal || diamond;
  std::vector<std::size_t> outer_breaks;
  const bool repeated = targets == Targets::kRepeatedLoopExit;
  if (enclosing) op(abc::Opcode::kDEBUGGER);
  const auto outer = code.size();
  std::vector<std::size_t> private_breaks;
  const auto loop = [&] {
    const auto header = code.size();
    op(abc::Opcode::kLDA_V8);
    byte(3);
    const auto leave = jump(abc::Opcode::kJEQZ_IMM16);
    op(abc::Opcode::kDEBUGGER);
    if (enclosing) {
      number(1);
      op(abc::Opcode::kSTRICTNOTEQ_IMM8_V8);
      byte(0);
      byte(3);
      if (diamond) {
        backward(abc::Opcode::kJEQZ_IMM16,header);
        // Both arms end in the same switch break. A shared prefix
        // after the diamond still belongs to this activation.
        op(abc::Opcode::kLDA_V8);
        byte(3);
        const auto right = jump(abc::Opcode::kJEQZ_IMM16);
        op(abc::Opcode::kDEBUGGER);
        const auto join = jump(abc::Opcode::kJMP_IMM16);
        bind(right,code.size());
        op(abc::Opcode::kDEBUGGER);
        bind(join,code.size());
        if (bypass && private_breaks.empty()) bind(*bypass,code.size());
        op(abc::Opcode::kDEBUGGER);
        private_breaks.push_back(jump(abc::Opcode::kJMP_IMM16));
      } else if (breaking) outer_breaks.push_back(jump(abc::Opcode::kJEQZ_IMM16));
      else backward(abc::Opcode::kJEQZ_IMM16,outer);
    }
    std::optional<std::size_t> alternate;
    if (repeated) {
      number(9);
      op(abc::Opcode::kSTA_V8);
      byte(2);
      number(1);
      op(abc::Opcode::kSTRICTNOTEQ_IMM8_V8);
      byte(0);
      byte(3);
      alternate = jump(abc::Opcode::kJEQZ_IMM16);
    }
    if (!diamond) backward(abc::Opcode::kJMP_IMM16,header);
    if (alternate) bind(*alternate,code.size());
    bind(leave,code.size());
  };
  if (targets == Targets::kNestedSideEntry || targets == Targets::kDeepSideEntry) {
    // A bypass enters the second action or its suffix. The first
    // action contains a complete dispatch with its own continuation.
    op(abc::Opcode::kLDA_V8);
    byte(3);
    const auto bypass_action = jump(abc::Opcode::kJEQZ_IMM16);
    op(abc::Opcode::kSTA_V8);
    byte(0);
    const auto compare = [&](unsigned key) {
      number(key);
      op(abc::Opcode::kSTRICTNOTEQ_IMM8_V8);
      byte(0);
      byte(0);
      return jump(abc::Opcode::kJEQZ_IMM16);
    };
    const auto inner = compare(11);
    const auto second = compare(12);
    op(abc::Opcode::kDEBUGGER);
    bind(second,code.size());
    // With a private prefix, all action entries pass preflight. Only
    // the body walk discovers the external arrival after claiming the
    // inner dispatch, its joins and their terminal continuation.
    if (targets == Targets::kDeepSideEntry) op(abc::Opcode::kDEBUGGER);
    bind(bypass_action,code.size());
    number(13);
    op(abc::Opcode::kRETURN);
    bind(inner,code.size());
    targets = Targets::kWeightedJoins;
  }
  if (targets == Targets::kLoopBeforeSuffix) {
    op(abc::Opcode::kDEBUGGER);
    loop();
  }
  for (unsigned i = 0; i < count; ++i) {
    op(abc::Opcode::kLDA_V8);
    byte(3);
    op(abc::Opcode::kSTA_V8);
    byte(0);
    if (copies) {
      op(abc::Opcode::kMOV_V8_V8);
      byte(1);
      byte(0);
      op(abc::Opcode::kMOV_V8_V8);
      byte(0);
      byte(1);
    }
    const bool special = targets == Targets::kBypassReverse ||
        (targets == Targets::kRejectFirst && i == 0) ||
        (targets == Targets::kRejectMiddle && i == count/2) ||
        (targets == Targets::kRejectLast && i+1 == count);
    if (value_miss) {
      number(99);
      op(abc::Opcode::kSTA_V8);
      byte(2);
    }
    std::optional<std::size_t> outside;
    const bool change = targets == Targets::kSelectorChange;
    if (change || (targets == Targets::kSideEntry && i == count / 2) || (special && external_entry) ||
        ((shared_miss || outer_returns || targets == Targets::kIndependentReturns || targets == Targets::kWeightedJoins || targets == Targets::kMixedJoins) && external_entry) || targets == Targets::kBypassReverse) {
      op(abc::Opcode::kLDA_V8);
      byte(3);
      outside = jump(abc::Opcode::kJEQZ_IMM16);
    }
    std::vector<std::size_t> matches;
    for (unsigned c = 0; c < width; ++c) {
      if (static_cast<int>(c) == add_at) {
        op(abc::Opcode::kLDA_V8);
        byte(3);
        op(abc::Opcode::kADD2_IMM8_V8);
        byte(0);
        byte(3);
        op(abc::Opcode::kSTA_V8);
        byte(2);
      }
      const bool pair = order == OperandOrder::kSharedPair && (change ? c == 1 : c + 1 < width);
      if (pair) {
        // Alternate x === key and key === x. Only the last comparison
        // against a literal exposes the common selector.
        op(abc::Opcode::kLDA_V8);
        byte(c % 2 ? 4 : 0);
      } else number(c);
      const bool right = order == OperandOrder::kRight ||
                         (order == OperandOrder::kMixed && c % 2);
      if (right) {
        op(abc::Opcode::kSTA_V8);
        byte(1);
        op(abc::Opcode::kLDA_V8);
        byte(0);
      }
      op(abc::Opcode::kSTRICTNOTEQ_IMM8_V8);
      byte(0);
      byte(change && c >= 2 ? 4 : pair ? (c % 2 ? 0 : 4) : (right ? 1 : 0));
      matches.push_back(jump(abc::Opcode::kJEQZ_IMM16));
      if (split) {
        const auto edge = jump(abc::Opcode::kJMP_IMM16);
        bind(edge, code.size());
      }
    }
    if (value_miss) {
      // The final miss feeds a Phi via a split critical edge. Do not
      // introduce an extra bytecode jump before the SSA transfer.
      Check(!split && !outside && count == 1);
      const auto landing = code.size();
      op(abc::Opcode::kDEBUGGER);
      const auto done = jump(abc::Opcode::kJMP_IMM16);
      std::vector<std::size_t> arrivals;
      for (unsigned k = 0; k < width; ++k) {
        bind(matches[k],code.size());
        number(10+k);
        op(abc::Opcode::kSTA_V8);
        byte(2);
        if (k+1 == width || targets == Targets::kDefaultAfterJoin)
          arrivals.push_back(jump(abc::Opcode::kJMP_IMM16));
        else backward(abc::Opcode::kJMP_IMM16,landing);
      }
      const auto skip = arrivals.back();
      arrivals.pop_back();
      if (!arrivals.empty()) {
        for (auto edge : arrivals) bind(edge,code.size());
        op(abc::Opcode::kDEBUGGER);
        backward(abc::Opcode::kJMP_IMM16,landing);
      }
      bind(done,code.size());
      bind(skip,code.size());
      continue;
    }
    if (targets == Targets::kSiblingLoops && copies) op(abc::Opcode::kDEBUGGER);
    if (outer_default) {
      // A bypass into one arm must not be confused with a bypass
      // around the entire default. Keep all calls on the miss path.
      for (unsigned k = 0; k < (diamonds ? 3U : 1U); ++k) {
        op(abc::Opcode::kLDA_V8);
        byte(3);
        std::optional<std::size_t> skip;
        if (diamonds) {
          skip = jump(abc::Opcode::kJEQZ_IMM16);
          if (!k && crossed_alias) {
            bind(*outside,code.size());
            outside.reset();
          }
          op(abc::Opcode::kLDA_V8);
          byte(3);
        }
        op(abc::Opcode::kCALLARG0_IMM8);
        byte(0);
        if (skip) bind(*skip,code.size());
      }
    }
    const auto miss = jump(abc::Opcode::kJMP_IMM16);
    if (change) {
      Check(count == 1 && width >= 4 && order == OperandOrder::kSharedPair);
      // The first x action also has an external predecessor. Neither
      // x action enters the y dispatch. All actions rejoin at return.
      bind(*outside,code.size());
      std::vector<std::size_t> done;
      for (auto edge : matches) {
        bind(edge,code.size());
        op(abc::Opcode::kDEBUGGER);
        done.push_back(jump(abc::Opcode::kJMP_IMM16));
      }
      for (auto edge : done) bind(edge,code.size());
      bind(miss,code.size());
      continue;
    }
    if (targets == Targets::kSiblingLoops) {
      // A loop exit is also the next key's entry. The miss skips the
      // whole chain and starts a separate common continuation loop.
      for (auto edge : matches) {
        bind(edge,code.size());
        loop();
      }
      bind(miss,code.size());
      loop();
      continue;
    }
    if (shared_miss) {
      // The last case bypasses default. The others enter it either
      // directly or through an intermediate action skipped by the miss.
      std::vector<std::size_t> arrivals;
      for (auto edge : matches) {
        bind(edge,code.size());
        op(abc::Opcode::kDEBUGGER);
        arrivals.push_back(jump(abc::Opcode::kJMP_IMM16));
      }
      const auto skip = arrivals.back();
      arrivals.pop_back();
      for (auto edge : arrivals) bind(edge,code.size());
      if (targets == Targets::kDefaultAfterJoin) op(abc::Opcode::kDEBUGGER);
      if (outside) bind(*outside,code.size());
      bind(miss,code.size());
      op(abc::Opcode::kDEBUGGER);
      bind(skip,code.size());
      continue;
    }
    if (targets == Targets::kKeyedRuns || targets == Targets::kKeyedMissFirst ||
        targets == Targets::kKeyedMissSecond) {
      // A, B and C have separated aliases. D stays in the switch.
      // B always has four physical inputs but only two or three
      // disjoint groups, depending on adjacency.
      Check(count == 1 && width == 9);
      const auto groups = crossed_alias ? std::array<unsigned,9>{0,1,0,1,1,1,2,3,2} :
                                         std::array<unsigned,9>{0,1,0,1,1,2,1,2,3};
      std::array<std::size_t,4> exits{};
      for (unsigned group = 0; group < exits.size(); ++group) {
        if ((targets == Targets::kKeyedMissFirst && group == 0) ||
            (targets == Targets::kKeyedMissSecond && group == 1)) bind(miss,code.size());
        for (unsigned key = 0; key < width; ++key)
          if (groups[key] == group) bind(matches[key],code.size());
        op(abc::Opcode::kDEBUGGER);
        exits[group] = jump(abc::Opcode::kJMP_IMM16);
      }
      for (auto edge : exits) bind(edge,code.size());
      if (targets == Targets::kKeyedRuns) bind(miss,code.size());
      continue;
    }
    if (targets == Targets::kLandingRuns) {
      // A(2), B(4), C(1), D(3). B flows into C. A either skips
      // that run entirely or enters C from outside the run.
      Check(count == 1 && width == 10);
      std::vector<std::size_t> edges;
      for (auto edge : matches) {
        bind(edge,code.size());
        op(abc::Opcode::kDEBUGGER);
        edges.push_back(jump(abc::Opcode::kJMP_IMM16));
      }
      bind(edges[0],code.size());
      bind(edges[1],code.size());
      op(abc::Opcode::kDEBUGGER);
      const auto a = jump(abc::Opcode::kJMP_IMM16);
      for (unsigned j = 2; j < 6; ++j) bind(edges[j],code.size());
      op(abc::Opcode::kDEBUGGER);
      if (crossed_alias) bind(a,code.size());
      bind(edges[6],code.size());
      op(abc::Opcode::kDEBUGGER);
      const auto c = jump(abc::Opcode::kJMP_IMM16);
      for (unsigned j = 7; j < 10; ++j) bind(edges[j],code.size());
      op(abc::Opcode::kDEBUGGER);
      if (!crossed_alias) bind(a,code.size());
      bind(c,code.size());
      bind(miss,code.size());
      continue;
    }
    if (targets == Targets::kMixedJoins) {
      // Keys 0 and 1 join before key 2. Its action and key 3 join
      // before key 4, and so on. A miss skips every action.
      Check(count == 1 && width >= 3 && width % 2 == 1);
      const auto prefix = [&](unsigned key) {
        bind(matches[key],code.size());
        op(abc::Opcode::kDEBUGGER);
        return jump(abc::Opcode::kJMP_IMM16);
      };
      const auto initial = prefix(0);
      std::vector<std::size_t> arrivals;
      for (unsigned key = 1; key < width; key += 2) arrivals.push_back(prefix(key));
      bind(initial,code.size());
      for (unsigned key = 2; key < width; key += 2) {
        bind(arrivals[key/2-1],code.size());
        op(abc::Opcode::kDEBUGGER);
        if (outside && key == 2) bind(*outside,code.size());
        bind(matches[key],code.size());
        op(abc::Opcode::kDEBUGGER);
      }
      bind(miss,code.size());
      continue;
    }
    if (repeated && i != 0) {
      // A later independent dispatch has both a direct matching exit
      // and a miss bypassing the body shared by its other two keys.
      Check(width == 3);
      bind(matches[1],code.size());
      op(abc::Opcode::kDEBUGGER);
      const auto first = jump(abc::Opcode::kJMP_IMM16);
      bind(matches[2],code.size());
      op(abc::Opcode::kDEBUGGER);
      bind(first,code.size());
      op(abc::Opcode::kDEBUGGER);
      bind(matches[0],code.size());
      bind(miss,code.size());
      continue;
    }
    if (targets == Targets::kWeightedJoins || targets == Targets::kBodyLoops || enclosing) {
      const bool single = shared_terminal && width == 6;
      const bool keyed = shared_terminal && width == 14;
      Check((count == 1 || targets == Targets::kWeightedJoins) &&
            (single || keyed || width == (shared_terminal ? 13U : terminal ? 10U : 9U)));
      const auto terminal_entry = code.size();
      if (keyed_return && bypass) bind(*bypass,terminal_entry);
      if (terminal) {
        // Four private prefixes feed two intermediate joins and then
        // one return/throw decision. No path returns to the dispatch.
        if (shared_terminal) {
          const auto decision = matches.back();
          if (keyed) matches.pop_back();
          std::array<std::size_t,2> joins{};
          for (auto& join : joins) {
            bind(matches.back(),code.size());
            matches.pop_back();
            op(abc::Opcode::kDEBUGGER);
            const auto edge = jump(abc::Opcode::kJMP_IMM16);
            bind(matches.back(),code.size());
            matches.pop_back();
            op(abc::Opcode::kDEBUGGER);
            bind(edge,code.size());
            op(abc::Opcode::kDEBUGGER);
            join = jump(abc::Opcode::kJMP_IMM16);
          }
          for (auto edge : joins) bind(edge,code.size());
          if (keyed) bind(decision,code.size());
          if (bypass) bind(*bypass,code.size());
        } else {
          bind(matches.back(),code.size());
          matches.pop_back();
        }
        op(abc::Opcode::kLDA_V8);
        byte(3);
        const auto fail = jump(abc::Opcode::kJEQZ_IMM16);
        number(41);
        op(abc::Opcode::kRETURN);
        bind(fail,code.size());
        number(42);
        constexpr auto raise = static_cast<std::uint16_t>(abc::Opcode::kTHROW_PREF_NONE);
        byte(raise & 255);
        byte(raise >> 8);
      }
      std::vector<std::size_t> transfers, completions;
      for (auto match : matches) {
        bind(match,code.size());
        if (!header_entries || !transfers.empty()) op(abc::Opcode::kDEBUGGER);
        if ((targets == Targets::kBodyLoops || enclosing) && transfers.empty()) {
          loop();
          op(abc::Opcode::kDEBUGGER);
        }
        if (keyed_return && match == matches.back()) {
          op(abc::Opcode::kLDA_V8);
          byte(3);
          backward(abc::Opcode::kJEQZ_IMM16,terminal_entry);
        }
        transfers.push_back(jump(abc::Opcode::kJMP_IMM16));
      }
      unsigned cursor = 0;
      for (unsigned size : {2U,4U,3U}) {
        if (single && cursor) break;
        if (outside && crossed_alias && size == 4) bind(*outside,code.size());
        for (unsigned j = 0; j < size; ++j) bind(transfers[cursor++],code.size());
        if (!header_entries || size != 4) op(abc::Opcode::kDEBUGGER);
        if ((targets == Targets::kBodyLoops || enclosing) && size == 4) {
          loop();
          op(abc::Opcode::kDEBUGGER);
        }
        completions.push_back(jump(abc::Opcode::kJMP_IMM16));
      }
      if (outside && !crossed_alias) bind(*outside,code.size());
      if (breaking) {
        bind(miss,code.size());
        op(abc::Opcode::kDEBUGGER);
      }
      for (auto edge : completions) bind(edge,code.size());
      for (auto edge : private_breaks) bind(edge,code.size());
      if (!breaking) bind(miss,code.size());
      if (enclosing) {
        op(abc::Opcode::kLDA_V8);
        byte(3);
        backward(abc::Opcode::kJEQZ_IMM16,outer);
        for (auto edge : outer_breaks) bind(edge,code.size());
      }
      continue;
    }
    if (targets == Targets::kIndependentPairs) {
      Check(count == 1 && width % 2 == 1);
      matches.push_back(miss);
      std::vector<std::size_t> transfers;
      for (auto edge : matches) {
        bind(edge,code.size());
        op(abc::Opcode::kDEBUGGER);
        transfers.push_back(jump(abc::Opcode::kJMP_IMM16));
      }
      if (crossed_alias) std::swap(transfers[width-2],transfers[width-1]);
      for (unsigned k = 0; k < width; k += 2) {
        bind(transfers[k],code.size());
        bind(transfers[k+1],code.size());
        if (k+1 == width) break;  // Use the function's final return.
        op(abc::Opcode::kLDUNDEFINED);
        op(abc::Opcode::kRETURN);
      }
      continue;
    }
    if (targets == Targets::kIndependentReturns || outer_returns) {
      // Interleaved keys share two separate returns and the normal miss.
      // Neither the key order nor the order of terminal blocks constrains
      // which of these independent joins can become the follow.
      std::vector<std::size_t> arrivals[3];
      for (unsigned key = 0; key < width; ++key) {
        bind(matches[key],code.size());
        op(abc::Opcode::kDEBUGGER);
        arrivals[(key + unsigned(copies)) % 3].push_back(jump(abc::Opcode::kJMP_IMM16));
      }
      for (unsigned group : {1U,2U}) {
        if (outside && targets == Targets::kIndependentReturns && group == 1) bind(*outside,code.size());
        for (auto edge : arrivals[group]) bind(edge,code.size());
        op(abc::Opcode::kDEBUGGER);
        number(group);
        op(abc::Opcode::kRETURN);
      }
      for (auto edge : arrivals[0]) bind(edge,code.size());
      if (outside && outer_returns) bind(*outside,code.size());
      bind(miss,code.size());
      op(abc::Opcode::kDEBUGGER);
      if (outer_default) {
        const auto later = jump(abc::Opcode::kJMP_IMM16);
        bind(later,code.size());
      }
      continue;
    }
    if (targets == Targets::kJoinForest) {
      // Nonadjacent pairs converge repeatedly. The miss skips every
      // tail and has to reach the real follow even through inert jumps.
      std::vector<std::size_t> jumps;
      for (auto match : matches) {
        bind(match,code.size());
        op(abc::Opcode::kDEBUGGER);
        jumps.push_back(jump(abc::Opcode::kJMP_IMM16));
      }
      while (jumps.size() > 1) {
        const auto half = jumps.size()/2;
        for (std::size_t c = 0; c < half; ++c) {
          bind(jumps[c],code.size());
          bind(jumps[c+half],code.size());
          op(abc::Opcode::kDEBUGGER);
          jumps[c] = jump(abc::Opcode::kJMP_IMM16);
        }
        jumps.resize(half);
      }
      bind(jumps.front(),code.size());
      bind(miss,code.size());
      continue;
    }
    if (targets != Targets::kDistinct) {
      if (targets == Targets::kBypassReverse || targets == Targets::kRejectFirst || targets == Targets::kRejectMiddle ||
          targets == Targets::kRejectLast) {
        // The selected dispatch has reverse-order actions, an external
        // predecessor, or a separated alias. Others are A, A, follow.
        if (special && !crossed_alias && !external_entry) {
          // The miss executes every action. Key k executes the last
          // k actions, with no subsequent key evaluation.
          bind(miss, code.size());
          for (unsigned b = 0; b < width; ++b) {
            op(abc::Opcode::kDEBUGGER);
            number(b + 4);
            op(abc::Opcode::kSTA_V8);
            byte(2);
            bind(matches[width - 1 - b], code.size());
          }
          if (outside) bind(*outside,code.size());
          continue;
        }
        Check(width == 3);
        if (outside) bind(*outside,code.size());
        const bool reject = special && crossed_alias;
        bind(matches[0], code.size());
        bind(matches[reject ? 2 : 1], code.size());
        op(abc::Opcode::kDEBUGGER);
        number(i + 3);
        op(abc::Opcode::kSTA_V8);
        byte(2);
        bind(matches[reject ? 1 : 2], code.size());
        bind(miss, code.size());
        continue;
      }
      Check(width == 3 || (targets == Targets::kSeparated && width > 3));
      // A, A, B and A, ..., A, B, A differ in dispatch order. Each body
      // leaves the switch except for an explicit default fall-through.
      const bool shared_default = targets == Targets::kSharedDefault ||
                                  targets == Targets::kSharedJump;
      const bool before = targets == Targets::kDefaultBeforeGroup;
      // For a sequence only the middle dispatch has competing exits.
      const bool competing = (targets == Targets::kCompetingExits ||
                              targets == Targets::kCrossedExits) && i == count / 2;
      const bool separate = shared_default || targets == Targets::kAbruptCase || competing;
      std::vector<std::size_t> exits;
      if (before) {
        bind(miss, code.size());
        op(abc::Opcode::kDEBUGGER);
      }
      for (unsigned b=0; b<(separate ? 3U : 2U); ++b) {
        if (!b && outside) bind(*outside, code.size());
        if (!b && shared_default) bind(miss, code.size());
        for (unsigned c=0; c<width; ++c) {
          const auto target = separate ? c :
              targets == Targets::kSeparated ? unsigned(c+2 == width) : unsigned(c == 2);
          if (target == b) bind(matches[c], code.size());
        }
        if (!b && targets == Targets::kSharedJump) {
          const auto shared = jump(abc::Opcode::kJMP_IMM16);
          bind(shared, code.size());
        }
        op(abc::Opcode::kDEBUGGER);
        number(b+3);
        op(abc::Opcode::kSTA_V8);
        byte(2);
        if (b == 2 && targets == Targets::kAbruptCase) {
          op(abc::Opcode::kLDUNDEFINED);
          op(abc::Opcode::kRETURN);
        } else {
          exits.push_back(jump(abc::Opcode::kJMP_IMM16));
        }
      }
      if (!shared_default && !before) bind(miss,code.size());
      if (targets == Targets::kPrivateSuffix || targets == Targets::kLoopBeforeSuffix ||
          targets == Targets::kLoopInSuffix || repeated) {
        // The final key and default each have an effect before their
        // shared action. Earlier keys skip the action entirely.
        op(abc::Opcode::kDEBUGGER);
        if (repeated) {
          number(7);
          op(abc::Opcode::kSTA_V8);
          byte(2);
        }
        if (targets == Targets::kLoopInSuffix || repeated) loop();
        bind(exits.back(), code.size());
        exits.pop_back();
        op(abc::Opcode::kDEBUGGER);
      }
      if (targets == Targets::kAbruptDefault) {
        op(abc::Opcode::kLDUNDEFINED);
        op(abc::Opcode::kRETURN);
      }
      if (competing) {
        // Pair the default with C (private suffix) or B (side entry).
        op(abc::Opcode::kDEBUGGER);
        const auto returning = targets == Targets::kCrossedExits ? 1U : 2U;
        bind(exits[returning],code.size());
        exits.erase(exits.begin()+returning);
        op(abc::Opcode::kLDUNDEFINED);
        op(abc::Opcode::kRETURN);
      }
      for (auto edge : exits) bind(edge,code.size());
      continue;
    }
    std::optional<std::size_t> skipped;
    for (unsigned c = 0; c < width; ++c) {
      bind(matches[c], code.size());
      if (skipped && c == 2) bind(*skipped, code.size());
      op(abc::Opcode::kDEBUGGER);
      number(c + 3);
      op(abc::Opcode::kSTA_V8);
      byte(2);
      if (nonadjacent && c == 0) skipped = jump(abc::Opcode::kJMP_IMM16);
    }
    bind(miss, code.size());
  }
  if (repeated || value_miss) {
    op(abc::Opcode::kLDA_V8);
    byte(2);
  } else op(abc::Opcode::kLDUNDEFINED);
  op(abc::Opcode::kRETURN);
  const auto body = test::Body(code);
  const auto frame =
      Take<abc::FrameLayout>(abc::BuildFrameLayout(2 + 1, order == OperandOrder::kSharedPair ? 2 : 1, {}));
  RouteInputIdentity identity;
  identity.profile = abc::ProfileId::kDynamic1206;
  const auto input = Take<FunctionInput>(FunctionInput::Build(
      identity, {100}, {200}, body, frame, InputCaptureMode::kClosed));
  return Take<FunctionValues>(BuildFunctionValues(input, body, frame)).graph;
}
ConstructedFunction VerifiedTree(const analysis::ValueProgram& graph,
                                 const ControlPlan& control,
                                 const EvaluationPlan& plan, bool pair = false) {
  FunctionSyntax syntax{};
  syntax.identity.profile = abc::ProfileId::kDynamic1206;
  syntax.method = {100};
  syntax.strictness = Strictness::kStrict;
  syntax.callable = CallableKind::kFunction;
  syntax.names = {u"kind"};
  syntax.parameters = {{NameId{0}, NameEvidence::kDebugRange}};
  if (pair) {
    syntax.names.push_back(u"key");
    syntax.parameters.push_back({NameId{1}, NameEvidence::kDebugRange});
  }
  std::vector<ExpressionConstant> entries(graph.ops.size());
  ExpressionConstants constants{entries, syntax.names.size(), 0};
  auto built = Take<ConstructedFunction>(
      BuildFunctionTree(graph, control, plan, syntax, constants));
  Take<TreeSemantics>(
      VerifyTreeSemantics(graph, control, plan, built.tree, constants));
  Take<TreeFlow>(VerifyTreeFlow(graph, control, plan, built.tree));
  return built;
}

ControlFailure UnrelatedConflict() {
  // A refusal elsewhere in the method supplies no usable join here.
  ControlFailure seed{ControlError::kCrossEntry,ControlOwnershipError::kDuplicate,{}};
  seed.control.node.origin = ControlOriginKind::kPhase;
  return seed;
}

void SharedCaseEntries() {
  const auto seed = UnrelatedConflict();
  for (auto shape : {Targets::kAdjacent, Targets::kSharedDefault, Targets::kSharedJump,
                     Targets::kDefaultBeforeGroup}) {
    const auto graph = Graph(1,false,false,3,false,shape);
    const auto plan = BuildSwitchControl(graph,seed);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    const auto evaluation = Take<EvaluationPlan>(BuildEvaluationPlan(graph));
    const auto built = VerifiedTree(graph, plan, evaluation);
    const auto& clauses = plan.switches->clauses;
    if (shape == Targets::kAdjacent) {
      // Exercise the tree verifier without rerunning layout discovery.
      // The first empty label now claims a non-adjacent destination.
      auto stale = std::make_shared<SwitchRegions>(*plan.switches);
      stale->clauses.front().test->match = clauses.back().test->match;
      auto bad = plan;
      bad.switches = stale;
      Check(std::holds_alternative<TreeFlowError>(VerifyTreeFlow(
          graph, bad, evaluation, built.tree, nullptr, nullptr, nullptr,
          TreeControlCheck::kReuseInBuild)));
    }
    Check(clauses.size() == (shape == Targets::kAdjacent ? 3U : 4U));
    if (shape == Targets::kSharedDefault || shape == Targets::kSharedJump)
      Check(!clauses[1].test && clauses[1].body);
    if (shape == Targets::kDefaultBeforeGroup) Check(!clauses[0].test && clauses[0].body);
    // Interpret the emitted empty labels independently of the layout pass.
    unsigned tests = 0;
    for (std::size_t i=0; i<clauses.size(); ++i) {
      if (!clauses[i].test) continue;
      ++tests;
      auto next = i;
      while (next < clauses.size() && !SwitchClauseEntry(plan,clauses[next],graph.blocks.size())) ++next;
      Check(next < clauses.size() &&
            clauses[next].body == graph.edges[clauses[i].test->match.value].target);
    }
    Check(tests == 3);
  }
  // A, B, A must never run B on the first match. Both A edges now
  // leave the switch to the same single body, with distinct programs.
  for (const bool split : {false,true}) {
    const auto graph = Graph(1,false,split,3,false,Targets::kSeparated);
    const auto plan = BuildSwitchControl(graph,seed);
    const auto& proof = *plan.switches;
    const auto& region = proof.regions.front();
    Check(region.tails.size() == 1 && region.miss_break && proof.clauses[1].body);
    for (const auto c : {0U,2U}) {
      const auto& clause = proof.clauses[c];
      Check(clause.test && !clause.body && clause.entry_break);
      const auto& match = proof.ports[clause.entry_break->port];
      Check(match.kind == SwitchPortKind::kMatchBreak && match.clause == c &&
            match.edge == clause.test->match && graph.edges[match.edge.value].target == region.tails[0]);
    }
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    const auto evaluation = Take<EvaluationPlan>(BuildEvaluationPlan(graph));
    const auto built = VerifiedTree(graph,plan,evaluation);
    auto stale = std::make_shared<SwitchRegions>(proof);
    stale->clauses.front().entry_break = stale->clauses[2].entry_break;
    auto bad = plan;
    bad.switches = stale;
    Check(std::holds_alternative<TreeFlowError>(VerifyTreeFlow(
        graph,bad,evaluation,built.tree,nullptr,nullptr,nullptr,TreeControlCheck::kReuseInBuild)));
  }
}
void GroupedMatchBreaks() {
  for (const auto width : {4U,5U,12U}) for (const bool split : {false,true}) {
    const auto graph = Graph(1,false,split,width,false,Targets::kSeparated);
    const auto control = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *control.switches;
    Check(proof.regions.size() == 1 && proof.clauses.size() == width);
    const auto& region = proof.regions.front();
    Check(region.tails.size() == 1 && region.miss_break);
    const auto last = width-3;
    for (unsigned i = 0; i <= last; ++i) {
      const auto& key = proof.clauses[i];
      Check(key.test && !key.body && key.entry_break.has_value() == (i == last));
      Check(graph.edges[key.test->match.value].target == region.tails.front());
    }
    const auto grouped = proof.clauses[last].entry_break->port;
    Check(proof.ports[grouped].kind == SwitchPortKind::kGroupBreak);
    // The action of B must still separate the two transfers to A.
    Check(proof.clauses[width-2].body && proof.clauses.back().entry_break);
    Check(proof.ports[proof.clauses.back().entry_break->port].kind == SwitchPortKind::kMatchBreak);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,control)));
    const auto evaluation = Take<EvaluationPlan>(BuildEvaluationPlan(graph));
    const auto built = VerifiedTree(graph,control,evaluation);
    auto stale = std::make_shared<SwitchRegions>(proof);
    stale->ports[grouped].kind = SwitchPortKind::kMatchBreak;
    auto bad = control;
    bad.switches = stale;
    Check(std::holds_alternative<TreeFlowError>(VerifyTreeFlow(
        graph,bad,evaluation,built.tree,nullptr,nullptr,nullptr,TreeControlCheck::kReuseInBuild)));
  }
}

void KeyedContinuationChain() {
  // Both cases 0 and 1 jump to the action of case 2. Its suffix
  // continues through the remaining keys without evaluating them.
  for (auto width : {3U,4U,9U}) for (const bool split : {false,true}) {
    const auto graph = Graph(1,false,split,width,true);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    const auto& region = proof.regions.front();
    Check(region.tails.size() == width-2 && region.clause_count == width);
    Check(proof.clauses[0].body && proof.clauses[1].body && region.miss_break);
    for (unsigned c = 2; c < width; ++c) {
      const auto& key = proof.clauses[c];
      Check(key.test && key.entry_break && !key.body);
      Check(graph.edges[key.test->match.value].target == region.tails[c-2]);
    }
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
  }
}
void MultipleCompletions() {
  const auto seed = UnrelatedConflict();
  for (auto shape : {Targets::kAbruptCase,Targets::kAbruptDefault}) {
    const auto graph = Graph(1,false,false,3,false,shape);
    const auto plan = BuildSwitchControl(graph,seed);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph, plan, Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1);
    const auto& region = proof.regions.front();
    Check(region.follow && !region.shared_follow && !proof.blocks[region.follow->value]);
    Check(region.clause_count == (shape == Targets::kAbruptCase ? 3U : 4U));
    unsigned breaks = 0;
    for (const auto& port : proof.ports) {
      if (port.kind != SwitchPortKind::kBreak) continue;
      ++breaks;
      Check(graph.edges[port.edge.value].target == *region.follow);
    }
    Check(breaks == 2);
    auto stale = std::make_shared<SwitchRegions>(proof);
    stale->regions.front().follow.reset();
    auto bad = plan;
    bad.switches = stale;
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph,bad)));
  }
  for (bool split : {false,true}) {
    // B enters the C/default suffix from outside that suffix, but
    // not from outside the dispatch. Keep both independent destinations.
    const auto crossed = Graph(1,false,split,3,false,Targets::kCrossedExits);
    const auto separated = BuildSwitchControl(crossed,seed);
    const auto& group = separated.switches->regions.front();
    Check(group.tails.size() == 1 && group.follow && group.follow != group.tails.front());
    Check(group.clause_count == 4 && !group.miss_break);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(crossed,separated)));
    VerifiedTree(crossed,separated,Take<EvaluationPlan>(BuildEvaluationPlan(crossed)));

    for (const auto count : {1U,3U}) {
      const auto chain = Graph(count,false,split,3,false,Targets::kCompetingExits);
      const auto control = BuildSwitchControl(chain,seed);
      const auto& proof = *control.switches;
      Check(proof.regions.size() == count && proof.clauses.size() == 3*count);
      const auto middle = count/2;
      const auto& region = proof.regions[middle];
      Check(region.first_clause == 3*middle && region.clause_count == 3 && region.follow);
      const auto& second = proof.clauses[region.first_clause+1];
      const auto& tail = proof.clauses[region.first_clause+2];
      Check(second.test && !tail.test && tail.body == chain.edges[second.test->miss.value].target);
      unsigned breaks = 0;
      for (const auto& port : proof.ports) {
        const auto& edge = chain.edges[port.edge.value];
        Check(proof.blocks[edge.source.value] && proof.blocks[edge.source.value]->region == port.region);
        Check(port.region < count && port.clause / 3 == port.region);
        if (port.region == middle && port.kind == SwitchPortKind::kBreak) {
          Check(edge.target == *region.follow);
          ++breaks;
        }
      }
      Check(breaks == 2);
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(chain,control)));
      VerifiedTree(chain,control,Take<EvaluationPlan>(BuildEvaluationPlan(chain)));
    }
  }
}
void TerminalCaseScope() {
  for (bool split : {false,true}) for (auto width : {6U,10U,13U,14U}) {
    const bool shared = width != 10;
    const auto shape = shared ? Targets::kSharedTerminal : Targets::kTerminalArm;
    const auto graph = Graph(1,false,split,width,false,shape);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1);
    const auto& region = proof.regions.front();
    const auto normal = width == 6 ? 1U : 3U;
    Check(region.clause_count == width && region.tails.size() == normal + (shared ? 3U : 0U));
    Check(region.miss_break && region.follow && !region.enclosing_exit);
    const auto& arm = proof.clauses[width == 6 ? 2 : 9];
    Check(arm.test && arm.body);
    const auto& last = proof.clauses.back();
    const bool keyed = width == 14;
    Check(last.test && last.entry_break.has_value() == keyed);
    const auto forest = Take<LoopForest>(BuildLoopForest(graph));
    const auto scope = forest.owners[region.entry.value];
    Check(scope && !forest.owners[arm.body->value]);
    unsigned abrupt = 0;
    for (auto tail : region.tails) {
      if (forest.owners[tail.value]) continue;
      ++abrupt;
      unsigned incoming = 0;
      for (const auto& port : proof.ports)
        if (graph.edges[port.edge.value].target == tail) ++incoming;
      const bool direct = keyed && graph.edges[last.test->match.value].target == tail;
      Check(incoming == (direct ? 3U : 2U));
    }
    Check(abrupt == (shared ? 3U : 0U));
    if (shared) {
      const auto crossed = Graph(1,false,split,width,false,shape,OperandOrder::kLeft,false,true);
      bool refused = false;
      try { (void)BuildSwitchControl(crossed,UnrelatedConflict()); }
      catch (const ControlFailure& failure) { refused = failure.kind == ControlError::kCrossEntry; }
      Check(refused);
    }
    auto stale = std::make_shared<SwitchRegions>(proof);
    bool found = false;
    for (auto& entry : stale->entries) {
      if (entry.node.value != arm.body->value) continue;
      Check(entry.scope == scope);
      entry.scope.reset();
      found = true;
    }
    Check(found && std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    auto bad = plan;
    bad.switches = stale;
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph,bad)));
  }
}
void EnclosingLoopBreaks() {
  for (bool split : {false,true}) {
    const auto graph = Graph(1,false,split,9,false,Targets::kOuterBreak);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1 && plan.loops.size() == 3);
    const auto& region = proof.regions.front();
    Check(region.enclosing_exit && region.follow && region.enclosing_exit != region.follow);
    Check(region.tails.size() == 3 && !proof.blocks[region.enclosing_exit->value]);
    unsigned early = 0;
    for (const auto& node : plan.nodes) {
      const auto* jump = std::get_if<LoopTransfer>(&node.synthetic);
      if (!jump || jump->kind != LoopTransferKind::kBreak) continue;
      const auto* edge = std::get_if<analysis::EdgeId>(&jump->source);
      if (!edge || graph.edges[edge->value].target != region.enclosing_exit) continue;
      const auto& loop = plan.loops[jump->loop.value];
      Check(!loop.parent && loop.exit == region.enclosing_exit);
      if (proof.blocks[graph.edges[edge->value].source.value]) ++early;
    }
    Check(early == 2);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    auto stale = std::make_shared<SwitchRegions>(proof);
    stale->regions.front().enclosing_exit = region.follow;
    auto bad = plan;
    bad.switches = stale;
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph,bad)));
  }
}
void MultipleLoopCompletions() {
  for (bool split : {false,true}) for (auto shape : {Targets::kKeyedReturn,Targets::kBreakDiamond}) {
    const auto width = shape == Targets::kKeyedReturn ? 10U : 9U;
    const auto graph = Graph(1,false,split,width,false,shape);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(plan.loops.size() == 3 && proof.regions.size() == 1);
    const auto& region = proof.regions.front();
    Check(region.follow && !region.enclosing_exit && region.clause_count == width);
    if (shape == Targets::kKeyedReturn) {
      const auto body = proof.clauses.back().body;
      Check(body && std::ranges::any_of(proof.ports,[&](const auto& port) {
        return port.kind == SwitchPortKind::kFallThrough &&
            graph.edges[port.edge.value].target == body;
      }));
    }
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    const auto crossed = Graph(1,false,split,width,false,shape,OperandOrder::kLeft,false,true);
    bool refused = false;
    try { (void)BuildSwitchControl(crossed,UnrelatedConflict()); }
    catch (const ControlFailure& failure) { refused = failure.kind == ControlError::kCrossEntry; }
    Check(refused);
  }
}
void ClosedSwitchLoops() {
  for (bool split : {false,true}) for (auto shape : {Targets::kBodyLoops,Targets::kOuterContinue}) {
    const auto graph = Graph(1,false,split,9,false,shape);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(plan.loops.size() == (shape == Targets::kOuterContinue ? 3U : 2U) && proof.regions.size() == 1);
    Check(proof.regions.front().tails.size() == 3);
    const auto forest = Take<LoopForest>(BuildLoopForest(graph));
    unsigned cases = 0, tails = 0;
    for (const auto& loop : forest.loops) {
      if (shape == Targets::kOuterContinue && !loop.parent) continue;
      const auto& owner = proof.blocks[loop.header.value];
      Check(owner && !owner->Dispatch());
      cases += owner->clause.has_value();
      tails += owner->tail.has_value();
    }
    Check(cases == 1 && tails == 1);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
  }
}
void HeaderEntries() {
  for (auto shape : {Targets::kBodyLoops,Targets::kOuterContinue,Targets::kOuterBreak})
  for (bool split : {false,true}) {
    const bool nested = shape != Targets::kBodyLoops;
    const auto graph = Graph(1,false,split,9,false,shape,OperandOrder::kLeft,false,false,true);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.loop_entries.size() == 2 && plan.loops.size() == 2U+nested);
    unsigned cases = 0, shared = 0;
    for (const auto& [header,id] : proof.loop_entries) {
      const auto& loop = plan.loops[id.value];
      Check(loop.header == header && loop.parent.has_value() == nested &&
            SwitchBodyEntry(plan,header) == loop.wrapper);
      const auto& owner = *proof.blocks[header.value];
      if (owner.clause) {
        ++cases;
        Check(proof.clauses[*owner.clause].body == header);
      } else {
        ++shared;
        Check(owner.tail && proof.regions[owner.region].tails[*owner.tail] == header);
      }
    }
    Check(cases == 1 && shared == 1);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    auto bad = plan;
    auto stale = std::make_shared<SwitchRegions>(proof);
    stale->loop_entries.front().second = stale->loop_entries.back().second;
    bad.switches = stale;
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph,bad)));
    *stale = proof;
    for (auto& entry : stale->entries)
      if (entry.node.value == proof.loop_entries.front().first.value)
        entry.scope = proof.loop_entries.front().second;
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph,bad)));
  }
}
void SiblingLoopLandings() {
  for (bool split : {false,true}) for (unsigned width : {2U,5U,13U})
  for (bool miss_effect : {false,true}) {
    const auto graph = Graph(1,miss_effect,split,width,false,Targets::kSiblingLoops);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1 && proof.clauses.size() == width+miss_effect);
    const auto& region = proof.regions.front();
    Check(region.follow && !region.shared_follow && region.tails.empty());
    Check(proof.loop_entries.size() == width+1 && plan.loops.size() == width+1);
    unsigned transfers = 0;
    for (const auto& [header,id] : proof.loop_entries) {
      const auto& loop = plan.loops[id.value];
      if (header == region.follow) {
        Check(SwitchContinuation(plan,region) == loop.wrapper);
        continue;
      }
      const auto& owner = proof.blocks[header.value];
      Check(owner && owner->clause && *owner->clause < width);
      const auto key = *owner->clause;
      Check(SwitchClauseEntry(plan,proof.clauses[key],graph.blocks.size()) == loop.wrapper);
      if (key+1 == width && miss_effect) {
        Check(std::ranges::any_of(proof.ports,[&](const auto& port) {
          return port.clause == key && port.kind == SwitchPortKind::kBreak &&
              graph.edges[port.edge.value].target == region.follow;
        }));
        continue;
      }
      Check(loop.exit && loop.exit->value >= graph.blocks.size());
      const auto& port = proof.ports.at(loop.exit->value-graph.blocks.size());
      Check(port.kind == SwitchPortKind::kFallThrough && port.clause == key &&
            graph.edges[port.edge.value].target == (key+1 == width ? region.follow : proof.clauses[key+1].body));
      ++transfers;
    }
    Check(transfers == width-miss_effect);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    auto stale = plan;
    std::swap(stale.loops[0].wrapper,stale.loops[1].wrapper);
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph,stale)));
  }
}
void SharedOuterContinuation() {
  for (bool split : {false,true}) {
    const auto bypass = Graph(1,false,split,9,false,Targets::kWeightedJoins,
                              OperandOrder::kLeft,false,true);
    const auto plan = BuildSwitchControl(bypass,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1);
    const auto& region = proof.regions.front();
    Check(region.shared_follow && region.follow && !proof.blocks[region.follow->value]);
    Check(region.tails.size() == 3 && region.miss_break);
    const auto& miss = proof.ports[region.miss_break->port];
    Check(miss.kind == SwitchPortKind::kMissBreak &&
          bypass.edges[miss.edge.value].target == region.follow);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(bypass,plan)));
    VerifiedTree(bypass,plan,Take<EvaluationPlan>(BuildEvaluationPlan(bypass)));

    // A shared outer join also bounds a reverse chain of keyed actions.
    // The bypass must skip every one of them, including the final tail.
    const auto keyed = Graph(1,false,split,6,false,Targets::kBypassReverse);
    const auto lifted = BuildSwitchControl(keyed,UnrelatedConflict());
    const auto& chain = lifted.switches->regions.front();
    Check(chain.shared_follow && chain.follow && chain.tails.size() == 4);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(keyed,lifted)));
    VerifiedTree(keyed,lifted,Take<EvaluationPlan>(BuildEvaluationPlan(keyed)));

    // Redirect the same bypass into one of the three shared actions.
    // No dispatch may claim a tail that runs without evaluating its keys.
    const auto crossed = Graph(1,false,split,9,false,Targets::kWeightedJoins,
                               OperandOrder::kLeft,true,true);
    bool refused = false;
    try { (void)BuildSwitchControl(crossed,UnrelatedConflict()); }
    catch (const ControlFailure& failure) { refused = failure.kind == ControlError::kCrossEntry; }
    Check(refused);
  }
}
// Ordinary planning may encounter any of the joins first. This must
// not change the switch boundary, port targets or original edge copies.
void CheckInteriorConflicts(const abcd::analysis::ValueProgram& graph, const SwitchRegions& expected) {
  for (const auto& region : expected.regions) for (const auto landing : region.tails) {
    auto seed = UnrelatedConflict();
    seed.control.node.origin = ControlOriginKind::kBlock;
    seed.control.node.source = landing.value;
    Check(region.follow.has_value());
    if (landing == region.tails.front()) {
      seed.control.current.stop = seed.control.node;
      seed.control.current.stop->source = region.follow->value;
    }
    const auto plan = BuildSwitchControl(graph,seed);
    const auto& actual = *plan.switches;
    Check(actual.regions == expected.regions && actual.clauses == expected.clauses &&
          actual.blocks == expected.blocks && actual.ports == expected.ports &&
          actual.wrapper_count == expected.wrapper_count);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
  }
}
void NativeBreakPlacement() {
  for (bool second : {false,true}) {
    // The miss aliases A or B. An already implicit miss stays at A.
    // A miss to B can become implicit with its entire matching group.
    const auto graph = Graph(1,false,false,9,false,
                             second ? Targets::kKeyedMissSecond : Targets::kKeyedMissFirst);
    const auto control = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *control.switches;
    Check(proof.regions.size() == 1 && proof.clauses.size() == 9);
    const auto& region = proof.regions.front();
    Check(!region.miss_break && region.tails.size() == 3);
    const auto landing = graph.edges[proof.clauses[unsigned(second)].test->match.value].target;
    Check(region.tails.front() == landing);
    unsigned misses = 0;
    for (const auto& port : proof.ports) {
      if (port.kind != SwitchPortKind::kMiss) continue;
      Check(graph.edges[port.edge.value].target == landing);
      ++misses;
    }
    Check(misses == 1);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,control)));
    VerifiedTree(graph,control,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
  }
  for (bool tied : {false,true}) for (bool split : {false,true}) {
    const auto graph = Graph(1,false,split,9,false,Targets::kKeyedRuns,
                             OperandOrder::kLeft,tied);
    const auto control = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *control.switches;
    Check(proof.regions.size() == 1 && proof.clauses.size() == 9);
    const auto& region = proof.regions.front();
    Check(region.tails.size() == 3 && region.miss_break);
    const auto preferred = proof.clauses[tied ? 0 : 1].test->match;
    Check(region.tails.front() == graph.edges[preferred.value].target);
    unsigned native = 0, transfers = 0;
    for (const auto& clause : proof.clauses) {
      if (!clause.entry_break) continue;
      const auto& port = proof.ports[clause.entry_break->port];
      Check(port.edge == clause.test->match);
      const auto target = graph.edges[port.edge.value].target;
      Check(proof.BreakSlot(0,target).has_value());
      native += proof.BreakSlot(0,target) == 0;
      ++transfers;
    }
    Check(native == (tied ? 2U : 3U) && transfers == (tied ? 6U : 7U));
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,control)));
    VerifiedTree(graph,control,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
  }
  for (bool crossed : {false,true}) for (bool split : {false,true}) {
    const auto graph = Graph(1,false,split,10,false,Targets::kLandingRuns,
                             OperandOrder::kLeft,crossed);
    const auto control = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *control.switches;
    const auto& region = proof.regions.front();
    Check(region.tails.size() == 4 && region.follow);
    std::array<unsigned,4> hits{};
    unsigned implicit = 0;
    for (const auto& port : proof.ports) {
      const auto& edge = graph.edges[port.edge.value];
      const auto& from = *proof.blocks[edge.source.value];
      const auto& to = proof.blocks[edge.target.value];
      if (from.clause && to && to->tail) ++hits[*to->tail];
      if (from.tail && port.kind == SwitchPortKind::kFallThrough) {
        ++implicit;
        Check(edge.target == region.follow || (to && to->tail && *to->tail == *from.tail+1));
      }
    }
    Check(implicit == 2);
    Check(hits == (crossed ? std::array<unsigned,4>{2,4,1,3} :
                             std::array<unsigned,4>{4,1,2,3}));
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,control)));
    VerifiedTree(graph,control,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
  }
  for (bool split : {false,true}) {
    const auto graph = Graph(1,false,split,9,false,Targets::kWeightedJoins);
    const auto control = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *control.switches;
    CheckInteriorConflicts(graph,proof);
    const auto& region = proof.regions.front();
    Check(region.tails.size() == 3 && region.miss_break && region.follow);
    std::array<unsigned,3> incoming{};
    unsigned implicit = 0;
    for (const auto& port : proof.ports) {
      const auto& edge = graph.edges[port.edge.value];
      const auto& from = *proof.blocks[edge.source.value];
      if (from.clause && port.kind == SwitchPortKind::kBreak) {
        const auto& to = proof.blocks[edge.target.value];
        Check(to && to->tail && *to->tail < incoming.size());
        ++incoming[*to->tail];
      } else if (from.tail && port.kind == SwitchPortKind::kFallThrough) {
        Check(*from.tail == 2 && edge.target == region.follow);
        ++implicit;
      }
    }
    Check(implicit == 1 && incoming[0] > incoming[1] &&
          incoming[0]+incoming[1]+incoming[2] == 9);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,control)));
    VerifiedTree(graph,control,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
  }
}
void IndependentPairs() {
  for (const auto width : {5U,7U,11U}) for (bool split : {false,true}) {
    for (bool crossed : {false,true}) {
      const auto graph = Graph(1,false,split,width,false,Targets::kIndependentPairs,
                               OperandOrder::kLeft,crossed);
      const auto control = BuildSwitchControl(graph,UnrelatedConflict());
      const auto& proof = *control.switches;
      Check(proof.regions.size() == 1);
      const auto& region = proof.regions.front();
      CheckInteriorConflicts(graph,proof);
      // A private final pair stays inside default. A side entry from
      // the preceding pair requires both original destinations.
      Check(region.clause_count == width + crossed);
      Check(region.follow && !region.miss_break && region.tails.size() == width/2-1 + crossed);
      const auto& last = proof.clauses.back();
      Check(!last.test && last.body && proof.wrapper_count == region.tails.size());
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,control)));
      VerifiedTree(graph,control,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    }
  }
}
void SharedDefaultLanding() {
  // A query at the outer Phi must not consume the match evidence
  // needed later for the inner landing with its own miss-edge copies.
  for (unsigned width : {4U,17U,65U}) for (auto shape : {Targets::kDefaultJoin,Targets::kDefaultAfterJoin}) {
    const auto graph = Graph(1,true,false,width,false,shape);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    const auto& region = proof.regions.front();
    Check(region.clause_count == width+1 && !proof.clauses.back().test && !region.miss_break);
    const auto transfer = proof.clauses.back().body;
    Check(transfer && graph.blocks[transfer->value].edge_count == 1);
    Check(graph.edges[proof.clauses[width-1].test->miss.value].target == transfer);
    const auto miss = graph.blocks[transfer->value].first_edge;
    Check(!region.tails.empty() && graph.edges[miss.value].target == region.tails.back());
    bool phi = false;
    for (const auto& use : graph.uses) {
      if (use.life != analysis::ValueLife::kLive || !use.incoming) continue;
      const auto* incoming = std::get_if<analysis::EdgeId>(&*use.incoming);
      if (incoming && *incoming == miss) phi = true;
    }
    Check(phi && std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
  }
  for (bool split : {false,true}) for (auto width : {3U,8U}) {
    for (auto shape : {Targets::kDefaultJoin,Targets::kDefaultAfterJoin}) {
      const auto graph = Graph(1,false,split,width,false,shape);
      const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
      const auto& proof = *plan.switches;
      Check(proof.regions.size() == 1);
      const auto& region = proof.regions.front();
      const bool bypass = shape == Targets::kDefaultAfterJoin;
      Check(region.follow && region.clause_count == width && region.tails.size() == 1U+bypass);
      Check(region.miss_break.has_value() == bypass);
      unsigned misses = 0, arrivals = 0;
      for (const auto& port : proof.ports) {
        const auto& edge = graph.edges[port.edge.value];
        if (port.kind == SwitchPortKind::kMiss || port.kind == SwitchPortKind::kMissBreak) {
          Check(edge.target == region.tails.back());
          Check(port.kind == (bypass ? SwitchPortKind::kMissBreak : SwitchPortKind::kMiss));
          ++misses;
        }
        if (port.kind == SwitchPortKind::kBreak && edge.target == region.tails.front())
          ++arrivals;
      }
      Check(misses == 1 && arrivals == width-1);
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
      VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
      const auto crossed = Graph(1,false,split,width,false,shape,OperandOrder::kLeft,false,true);
      bool refused = false;
      try { (void)BuildSwitchControl(crossed,UnrelatedConflict()); }
      catch (const ControlFailure& failure) { refused = failure.kind == ControlError::kCrossEntry; }
      Check(refused);
    }
  }
}
void MixedJoinOrder() {
  for (auto width : {3U,7U,17U}) for (bool split : {false,true}) {
    const auto graph = Graph(1,false,split,width,false,Targets::kMixedJoins);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1);
    const auto& region = proof.regions.front();
    Check(region.tails.size() == width-1 && region.clause_count == width);
    Check(region.miss_break && region.follow);
    for (unsigned key = 0; key < width; ++key) {
      const auto& clause = proof.clauses[key];
      Check(clause.test.has_value());
      if (key && key % 2 == 0) {
        Check(clause.entry_break && !clause.body);
        const auto& port = proof.ports[clause.entry_break->port];
        Check(port.kind == SwitchPortKind::kMatchBreak && port.edge == clause.test->match);
        Check(graph.edges[port.edge.value].target == region.tails[key-1]);
      } else Check(clause.body && !clause.entry_break);
    }
    unsigned implicit = 0;
    for (const auto& port : proof.ports) {
      const auto& edge = graph.edges[port.edge.value];
      const auto& owner = proof.blocks[edge.source.value];
      if (!owner || !owner->tail) continue;
      const auto next = *owner->tail+1;
      Check(port.kind == SwitchPortKind::kFallThrough);
      Check(edge.target == (next == region.tails.size() ? region.follow : region.tails[next]));
      ++implicit;
    }
    Check(implicit == region.tails.size());
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    const auto external = Graph(1,false,split,width,false,Targets::kMixedJoins,
                                OperandOrder::kLeft,false,true);
    bool refused = false;
    try { (void)BuildSwitchControl(external,UnrelatedConflict()); }
    catch (const ControlFailure& failure) { refused = failure.kind == ControlError::kCrossEntry; }
    Check(refused);
  }
}
void IndependentReturnLandings() {
  for (bool split : {false,true}) for (bool rotate : {false,true}) {
    const auto graph = Graph(1,rotate,split,12,false,Targets::kIndependentReturns);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1);
    const auto& region = proof.regions.front();
    Check(region.follow && region.tails.size() >= 2 && region.clause_count >= 12);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    // Only the miss and normal completions share the bypass. Both
    // independent return joins stay private even with a virtual ipdom.
    for (auto width : {6U,12U,30U}) {
      const auto bypass = Graph(1,rotate,split,width,false,Targets::kOuterMissReturns,
                                OperandOrder::kLeft,false,true);
      const auto shared = BuildSwitchControl(bypass,UnrelatedConflict());
      const auto& layout = *shared.switches;
      Check(layout.regions.size() == 1);
      const auto& outer = layout.regions.front();
      Check(outer.shared_follow && outer.follow && !layout.blocks[outer.follow->value]);
      Check(outer.clause_count == width && outer.tails.size() == 2 && outer.miss_break);
      const auto& port = layout.ports[outer.miss_break->port];
      Check(port.kind == SwitchPortKind::kMissBreak &&
            bypass.edges[port.edge.value].target == outer.follow);
      CheckInteriorConflicts(bypass,layout);
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(bypass,shared)));
      VerifiedTree(bypass,shared,Take<EvaluationPlan>(BuildEvaluationPlan(bypass)));
    }
    for (auto shape : {Targets::kOuterDefaultReturns,Targets::kOuterDiamonds}) {
      const auto action = Graph(1,rotate,split,12,false,shape,
                                OperandOrder::kLeft,false,true);
      const auto plan_with_action = BuildSwitchControl(action,UnrelatedConflict());
      const auto& layout = *plan_with_action.switches;
      Check(layout.regions.size() == 1);
      const auto& outer = layout.regions.front();
      Check(outer.shared_follow && outer.follow && !layout.blocks[outer.follow->value]);
      Check(outer.clause_count == 13 && outer.tails.size() == 2 && !outer.miss_break);
      const auto& fallback = layout.clauses.back();
      Check(!fallback.test && fallback.body && fallback.body != outer.follow);
      CheckInteriorConflicts(action,layout);
      // A lexical stop one block downstream cannot displace the actual
      // boundary or pull the shared action into the private default.
      const auto& boundary = action.blocks[outer.follow->value];
      Check(boundary.edge_count == 1);
      auto seed = UnrelatedConflict();
      seed.control.node.origin = ControlOriginKind::kBlock;
      seed.control.node.source = outer.tails.back().value;
      seed.control.current.stop = seed.control.node;
      seed.control.current.stop->source = action.edges[boundary.first_edge.value].target.value;
      const auto replay = BuildSwitchControl(action,seed);
      Check(replay.switches->regions == layout.regions && replay.switches->blocks == layout.blocks &&
            replay.switches->clauses == layout.clauses && replay.switches->ports == layout.ports);
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(action,replay)));
      VerifiedTree(action,replay,Take<EvaluationPlan>(BuildEvaluationPlan(action)));
    }
    const auto ingress = Graph(1,rotate,split,12,false,Targets::kOuterDiamonds,
                               OperandOrder::kLeft,true,true);
    bool side_entry = false;
    try { (void)BuildSwitchControl(ingress,UnrelatedConflict()); }
    catch (const ControlFailure& failure) { side_entry = failure.kind == ControlError::kCrossEntry; }
    Check(side_entry);
    // Moving that same bypass into a private return must still fail.
    const auto crossed = Graph(1,rotate,split,12,false,Targets::kIndependentReturns,
                               OperandOrder::kLeft,false,true);
    bool refused = false;
    try { (void)BuildSwitchControl(crossed,UnrelatedConflict()); }
    catch (const ControlFailure& failure) { refused = failure.kind == ControlError::kCrossEntry; }
    Check(refused);
  }
}
void SharedJoinForest() {
  for (const auto width : {4U,8U,16U}) for (bool split : {false,true}) {
    const auto graph = Graph(1,false,split,width,false,Targets::kJoinForest);
    const auto control = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *control.switches;
    Check(proof.regions.size() == 1);
    CheckInteriorConflicts(graph,proof);
    const auto& region = proof.regions.front();
    Check(region.tails.size() == width-1 && region.clause_count == width);
    Check(region.follow && region.miss_break && proof.wrapper_count == region.tails.size());
    const auto& miss = proof.ports[region.miss_break->port];
    Check(miss.kind == SwitchPortKind::kMissBreak && graph.edges[miss.edge.value].target == region.follow);
    std::vector<unsigned> arrivals(region.tails.size());
    for (const auto& port : proof.ports) {
      const auto& edge = graph.edges[port.edge.value];
      const auto from = proof.blocks[edge.source.value], to = proof.blocks[edge.target.value];
      if (!to || !to->tail || from == to) continue;
      Check(from && (from->clause || (from->tail && *from->tail < *to->tail)));
      Check(region.tails[*to->tail] == edge.target);
      ++arrivals[*to->tail];
    }
    for (auto count : arrivals) Check(count == 2);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,control)));
    auto built = VerifiedTree(graph,control,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    auto stale = std::make_shared<SwitchRegions>(proof);
    std::swap(stale->regions.front().tails[0],stale->regions.front().tails[1]);
    auto bad = control;
    bad.switches = stale;
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph,bad)));
    // The independent tree verifier must also reject jumping to a
    // different valid wrapper without changing any original edge.
    std::optional<StmtId> earlier;
    bool mutated = false;
    for (auto& statement : built.tree.statements) {
      auto* jump = std::get_if<BreakStmt>(&statement.statement);
      if (!jump || !std::holds_alternative<BlockStmt>(built.tree.statements[jump->target.value].statement)) continue;
      if (!earlier) earlier = jump->target;
      else if (*earlier != jump->target) {
        jump->target = *earlier;
        mutated = true;
        break;
      }
    }
    Check(mutated);
    const auto evaluation = Take<EvaluationPlan>(BuildEvaluationPlan(graph));
    Check(!std::holds_alternative<TreeFlow>(VerifyTreeFlow(graph,control,evaluation,built.tree)));
  }
}

void PrivateDispatchSuffix() {
  for (bool split : {false,true}) for (auto shape : {Targets::kPrivateSuffix, Targets::kLoopBeforeSuffix}) {
    const auto graph = Graph(1,false,split,3,false,shape);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1 && proof.clauses.size() == 3);
    Check(proof.clauses[0].test && proof.clauses[1].test && !proof.clauses[2].test);
    const auto miss = proof.clauses[1].test->miss;
    Check(proof.clauses[2].body == graph.edges[miss.value].target);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
  }
  // A potentially spinning default cannot be folded into a private
  // suffix. Keep the last key and its shared landing, with an explicit
  // loop break before default can fall through into that landing.
  for (bool split : {false,true}) for (auto shape : {Targets::kLoopInSuffix,Targets::kRepeatedLoopExit}) {
    const auto graph = Graph(1,false,split,3,false,shape);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1 && proof.clauses.size() == 4);
    Check(proof.clauses[2].test && !proof.clauses[3].test);
    const auto& region = proof.regions.front();
    Check(region.tails.size() == 1 && plan.loops.size() == 1);
    const auto exit = plan.loops.front().exit;
    Check(exit && exit->value >= graph.blocks.size());
    const auto slot = exit->value - graph.blocks.size();
    Check(slot < proof.ports.size());
    const auto& landing = proof.ports[slot];
    Check(landing.kind == SwitchPortKind::kFallThrough && landing.clause == 3 &&
          graph.edges[landing.edge.value].target == region.tails.front());
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    // Two loop exits can carry distinct values into the same phi.
    // Only the silent landing is shared, never their transfer origins.
    std::optional<analysis::EdgeId> first;
    auto invalid = plan;
    unsigned transfers = 0;
    for (auto& node : invalid.nodes) {
      auto* jump = std::get_if<LoopTransfer>(&node.synthetic);
      if (!jump || jump->kind != LoopTransferKind::kBreak) continue;
      const auto edge = std::get<analysis::EdgeId>(jump->source);
      Check(graph.edges[edge.value].target == region.tails.front());
      if (!first) first = edge;
      else {
        Check(edge != *first);
        jump->source = *first;
      }
      ++transfers;
    }
    Check(transfers == (shape == Targets::kRepeatedLoopExit ? 2U : 1U));
    if (transfers > 1) Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph,invalid)));
    invalid = plan;
    invalid.loops.front().exit.reset();
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph,invalid)));
  }
}
void RemappedLandings() {
  for (bool split : {false,true}) {
    const auto graph = Graph(2,false,split,3,false,Targets::kRepeatedLoopExit);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 2);
    const auto& region = proof.regions.back();
    const auto& clause = proof.clauses[region.first_clause];
    Check(region.miss_break && clause.entry_break && region.tails.size() == 1);
    Check(region.miss_break->port < proof.ports.size() && clause.entry_break->port < proof.ports.size());
    const auto& miss = proof.ports[region.miss_break->port];
    const auto& match = proof.ports[clause.entry_break->port];
    Check(miss.kind == SwitchPortKind::kMissBreak && match.kind == SwitchPortKind::kMatchBreak);
    Check(clause.test && clause.test->match == match.edge);
    Check(graph.edges[miss.edge.value].target == region.follow &&
          graph.edges[match.edge.value].target == region.follow);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
  }
}
void NestedSideEntry() {
  for (auto shape : {Targets::kNestedSideEntry,Targets::kDeepSideEntry}) for (bool split : {false,true}) {
    // The following dispatch is dominated by every earlier one,
    // but begins at the exclusive follow of its predecessor.
    for (unsigned count : {1U,2U,7U}) {
      const auto graph = Graph(count,false,split,9,false,shape);
      const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
      const auto& proof = *plan.switches;
      Check(proof.regions.size() == count && !proof.blocks.front());
      for (unsigned i = 0; i < count; ++i) {
        const auto& inner = proof.regions[i];
        Check(inner.clause_count == 9 && inner.tails.size() == 3 && inner.miss_break);
        if (i) Check(proof.regions[i-1].follow == inner.entry);
      }
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
      VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    }
  }
}
void IndependentSideEntry() {
  for (bool split : {false,true}) {
    // The middle dispatch shares its first action with an earlier
    // guard. Only that dispatch must stay in the ordinary graph.
    const auto graph = Graph(3,false,split,3,false,Targets::kSideEntry);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 2 && proof.clauses.size() == 6);
    Check(proof.blocks.front() && proof.regions[0].follow &&
          !proof.blocks[proof.regions[0].follow->value]);
    Check(proof.regions[1].first_clause == 3);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
  }
}
void ReverseCaseActions() {
  for (auto shape : {Targets::kRejectFirst, Targets::kRejectMiddle, Targets::kRejectLast}) {
    const auto selected = shape == Targets::kRejectFirst ? 0U : shape == Targets::kRejectMiddle ? 1U : 2U;
    for (const auto width : {3U,5U,12U}) for (bool split : {false,true}) {
      if (width != 3 && selected != 0) continue;
      const auto count = width == 3 ? 3U : 1U;
      const auto graph = Graph(count,false,split,width,false,shape);
      const auto control = BuildSwitchControl(graph,UnrelatedConflict());
      const auto& proof = *control.switches;
      Check(proof.regions.size() == count);
      const auto& region = proof.regions[count == 1 ? 0 : selected];
      Check(region.clause_count == width+1 && region.tails.size() == width-2);
      // Tests retain their source order. The default runs the first
      // action and falls into the last key. Shared suffixes execute
      // in reverse key order, each exactly once.
      unsigned key = 0;
      for (unsigned i = 0; i < region.clause_count; ++i) {
        const auto& clause = proof.clauses[region.first_clause+i];
        if (!clause.test) {
          Check(i == width-1 && clause.body);
          continue;
        }
        const auto target = graph.edges[clause.test->match.value].target;
        if (!key) Check(clause.entry_break && target == region.follow);
        else if (key+1 == width) Check(clause.body == target);
        else Check(clause.entry_break && target == region.tails[width-2-key]);
        ++key;
      }
      Check(key == width);
      // Independently follow the original action edges. Each tail
      // ends at its immediate successor without a new labelled jump.
      unsigned implicit = 0;
      std::optional<std::size_t> landing;
      for (const auto& port : proof.ports) {
        const auto& edge = graph.edges[port.edge.value];
        const auto& owner = proof.blocks[edge.source.value];
        if (!owner || owner->region != selected) continue;
        if (owner->clause == region.first_clause+width) {
          Check(!landing && port.kind == SwitchPortKind::kFallThrough &&
                edge.target == region.tails.front());
          landing = &port - proof.ports.data();
        }
        if (!owner->tail) continue;
        const auto next = *owner->tail+1;
        Check(port.kind == SwitchPortKind::kFallThrough &&
              edge.target == (next == region.tails.size() ? region.follow : region.tails[next]));
        ++implicit;
      }
      Check(landing && implicit == region.tails.size());
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,control)));
      const auto evaluation = Take<EvaluationPlan>(BuildEvaluationPlan(graph));
      const auto built = VerifiedTree(graph,control,evaluation);
      auto stale = std::make_shared<SwitchRegions>(proof);
      stale->ports[*landing].edge = proof.clauses[region.first_clause].test->match;
      auto bad = control;
      bad.switches = stale;
      Check(std::holds_alternative<TreeFlowError>(VerifyTreeFlow(
          graph,bad,evaluation,built.tree,nullptr,nullptr,nullptr,TreeControlCheck::kReuseInBuild)));
    }
  }
}
void IndependentLayouts() {
  for (auto shape : {Targets::kRejectFirst, Targets::kRejectMiddle, Targets::kRejectLast}) {
    const auto graph = Graph(3, false, false, 3, false, shape, OperandOrder::kLeft, false, true);
    const auto control = BuildSwitchControl(graph, UnrelatedConflict());
    const auto& proof = *control.switches;
    Check(proof.regions.size() == 2 && proof.clauses.size() == 6);
    Check(proof.blocks.front().has_value() == (shape != Targets::kRejectFirst));
    for (std::uint32_t i = 0; i < proof.regions.size(); ++i) {
      const auto& region = proof.regions[i];
      Check(region.first_clause == 3 * i && region.clause_count == 3);
      const auto& last = proof.clauses[region.first_clause + 2];
      Check(last.entry_break && last.entry_break->port < proof.ports.size());
      const auto& port = proof.ports[last.entry_break->port];
      Check(port.kind == SwitchPortKind::kMatchBreak && port.region == i &&
            port.clause == region.first_clause + 2 && last.test &&
            port.edge == last.test->match && graph.edges[port.edge.value].target == region.follow);
    }
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, control)));
    VerifiedTree(graph, control, Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    auto stale = std::make_shared<SwitchRegions>(proof);
    stale->clauses.back().entry_break = stale->clauses[2].entry_break;
    auto bad = control;
    bad.switches = stale;
    Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, bad)));

    // A, follow, A can still have an ownership conflict after local
    // rejection. The public planner must produce a verified fallback.
    const auto crossed = Graph(3, false, false, 3, false, shape, OperandOrder::kLeft, true);
    const auto fallback = Take<ControlPlan>(BuildControlPlan(crossed));
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(crossed, fallback)));
    VerifiedTree(crossed, fallback, Take<EvaluationPlan>(BuildEvaluationPlan(crossed)));
  }
}

void ConditionalCasePrelude() {
  for (const bool split : {false, true}) {
    for (int add_at : {0, 1}) {
      const auto graph = Graph(1, false, split, 2, false, Targets::kDistinct,
          OperandOrder::kLeft, false, false, false, add_at);
      const auto control = Take<ControlPlan>(BuildControlPlan(graph));
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, control)));
      Check(bool(control.switches) == (add_at == 0));
      VerifiedTree(graph, control, Take<EvaluationPlan>(BuildEvaluationPlan(graph)));
    }
  }
}
void OrderedComparisons() {
  for (auto order : {OperandOrder::kRight, OperandOrder::kMixed}) {
    const auto graph = Graph(1, false, false, 3, false, Targets::kDistinct, order);
    const auto control = BuildSwitchControl(graph, UnrelatedConflict());
    const auto plan = Take<EvaluationPlan>(BuildEvaluationPlan(graph));
    auto built = VerifiedTree(graph, control, plan);
    SwitchStmt* dispatch = nullptr;
    SwitchCaseStmt* reversed = nullptr;
    unsigned keys = 0;
    for (auto& statement : built.tree.statements) {
      if (auto* sw = std::get_if<SwitchStmt>(&statement.statement)) dispatch = sw;
      auto* clause = std::get_if<SwitchCaseStmt>(&statement.statement);
      if (!clause || !clause->condition) continue;
      const bool left = order == OperandOrder::kMixed && keys % 2 == 0;
      Check(clause->discriminant_on_left == left);
      if (!left) reversed = clause;
      ++keys;
    }
    Check(keys == 3 && dispatch && dispatch->predicate_cases && reversed);
    dispatch->predicate_cases = false;
    Check(std::holds_alternative<TreeFlowError>(
        VerifyTreeFlow(graph, control, plan, built.tree)));
    dispatch->predicate_cases = true;
    reversed->discriminant_on_left = true;
    Check(std::holds_alternative<TreeFlowError>(
        VerifyTreeFlow(graph, control, plan, built.tree)));
  }
}

void SharedOperandPrefix() {
  for (unsigned width : {3U,4U,9U}) for (bool split : {false,true}) {
    const auto graph = Graph(1,false,split,width,false,Targets::kDistinct,OperandOrder::kSharedPair);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1 && proof.clauses.size() == width);
    for (unsigned i = 0; i < width; ++i) {
      const auto& test = proof.clauses[i].test;
      Check(test && test->discriminant == proof.regions.front().discriminant);
      Check(test->discriminant_on_left == (i + 1 == width || i % 2 != 0));
    }
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)),true);
  }
}
void ChangedSelector() {
  for (unsigned width : {4U,7U,17U}) for (bool split : {false,true}) {
    const auto graph = Graph(1,false,split,width,false,Targets::kSelectorChange,OperandOrder::kSharedPair);
    const auto plan = BuildSwitchControl(graph,UnrelatedConflict());
    const auto& proof = *plan.switches;
    Check(proof.regions.size() == 1 && proof.clauses.size() == width - 2);
    for (const auto& clause : proof.clauses)
      Check(clause.test && clause.test->discriminant == proof.regions.front().discriminant);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph,plan)));
    VerifiedTree(graph,plan,Take<EvaluationPlan>(BuildEvaluationPlan(graph)),true);
  }
}
void SharedDispatchFacts() {
  const auto graph = Graph(2, false, false, 4);
  const auto cold = Take<ControlPlan>(BuildControlPlan(graph));
  Check(cold.switches != nullptr);
  analysis::MethodAnalysisContext owner(graph);
  Check(!analysis::CheckNormalValueFlow(graph));
  const auto tree = analysis::MethodAnalysisContext::ShareNormalDominators(graph);
  Check(tree != nullptr);
  source::detail::ExecutionDominance order;
  Check(!order.Index(graph) && &order.Tree() == tree.get());
  source::detail::ExecutionCommits commits;
  using Missing = source::detail::ExecutionCommits::MissingOperation;
  Check(commits.Index(graph, Missing::kReject) && !commits[0]);
  analysis::EdgeDominance local;
  const auto ingress = [&](const analysis::ValueProgram& input) {
    return std::get<const analysis::EdgeDominance*>(
        analysis::MethodAnalysisContext::ExecutionIngress(input, *tree, local));
  };
  const auto check_plan = [&](const analysis::ValueProgram& input) {
    const auto plan = Take<ControlPlan>(BuildControlPlan(input));
    Check(plan.switches != nullptr && plan.nodes == cold.nodes && plan.edges == cold.edges);
    Check(plan.switches->regions == cold.switches->regions &&
          plan.switches->clauses == cold.switches->clauses &&
          plan.switches->ports == cold.switches->ports &&
          plan.switches->blocks == cold.switches->blocks);
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(input, plan)));
  };
  constexpr ControlNodeId entry{0};
  const auto discover = [&](const analysis::ValueProgram& input) {
    return Take<LoopDiscovery>(DiscoverControlLoops(ControlGraphView{input},{&entry,1}));
  };
  const auto loops = discover(graph);
  Check(loops.shared && loops.shared_dominance == tree.get());
  const auto order_before = loops.Forest().forward_order;
  const auto owners_before = loops.Forest().owners;
  const auto edges_before = loops.Forest().backedges;
  const std::array<ControlNodeId,2> roots{{{0},{1}}};
  const auto multiple = Take<LoopDiscovery>(DiscoverControlLoops(ControlGraphView{graph},roots));
  Check(!multiple.shared && !multiple.shared_dominance);
  const ControlNodeId wrong{1};
  Check(std::get<LoopError>(DiscoverControlLoops(ControlGraphView{graph},{&wrong,1})) ==
        LoopError::kUnreachable);
  const std::array<ControlVertex,1> nodes{};
  const ControlProjection projection{graph.revision,graph.cfg_revision,nodes,{}};
  const auto projected = Take<LoopDiscovery>(DiscoverControlLoops(ControlGraphView{projection},{&entry,1}));
  Check(!projected.shared && projected.Forest().owners.size() == 1);
  check_plan(graph);
  Check(discover(graph).shared == loops.shared &&
        loops.Forest().forward_order == order_before &&
        loops.Forest().owners == owners_before && loops.Forest().backedges == edges_before);
  Check(analysis::MethodAnalysisContext::ShareNormalDominators(graph) == tree);
  const auto* shared = ingress(graph);
  Check(shared != &local && ingress(graph) == shared);
  const auto other = graph;
  Check(ingress(other) == &local && shared->entry_edges == local.entry_edges);
  Check(!analysis::MethodAnalysisContext::ShareNormalDominators(other));
  source::detail::ExecutionDominance independent;
  Check(!independent.Index(other) && &independent.Tree() != tree.get());
  check_plan(other);
  Check(!discover(other).shared);
  {
    analysis::MethodAnalysisContext nested(other);
    const auto early = discover(other);
    Check(early.shared && early.shared_dominance);
    Check(!analysis::MethodAnalysisContext::ShareNormalDominators(other));
    Check(!analysis::CheckNormalValueFlow(other));
    Check(analysis::MethodAnalysisContext::ShareNormalDominators(other).get() == early.shared_dominance);
    Check(discover(other).shared == early.shared);
    Check(discover(other).shared && !discover(graph).shared);
  }
  Check(discover(graph).shared == loops.shared);
  owner.ReleaseFlow();
  Check(&order.Tree() == tree.get());
  Check(ingress(graph) == &local);
  Check(!analysis::MethodAnalysisContext::ShareNormalDominators(graph));
  check_plan(graph);
  Check(!analysis::MethodAnalysisContext::ShareNormalDominators(graph));
  {
    // The endpoints are valid, but the first branch now has two
    // fallthrough edges. A CFG index cannot certify a terminator.
    auto malformed = graph;
    const auto branch = std::ranges::find_if(malformed.blocks,
        [](const auto& block) { return block.edge_count == 2; });
    Check(branch != malformed.blocks.end());
    malformed.edges[branch->first_edge.value].kind = analysis::FlowEdgeKind::kFallthrough;
    const auto expected = analysis::CheckNormalValueFlow(malformed);
    Check(expected.has_value());
    analysis::MethodAnalysisContext invalid(malformed);
    Check(discover(malformed).shared != nullptr);
    Check(analysis::CheckNormalValueFlow(malformed) == expected);
    Check(!analysis::MethodAnalysisContext::ShareNormalDominators(malformed));
  }
  {
    const auto cyclic = Graph(1,false,false,9,false,Targets::kBodyLoops);
    const auto independent = discover(cyclic);
    Check(!independent.shared && !independent.Forest().loops.empty());
    analysis::MethodAnalysisContext active(cyclic);
    const auto cached = discover(cyclic);
    Check(cached.shared && cached.shared->owners == independent.Forest().owners &&
          cached.shared->forward_order == independent.Forest().forward_order &&
          cached.shared->backedges == independent.Forest().backedges);
    const auto planned = BuildSwitchControl(cyclic,UnrelatedConflict());
    Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(cyclic,planned)));
    Check(discover(cyclic).shared == cached.shared &&
          cached.shared->owners == independent.Forest().owners &&
          cached.shared->backedges == independent.Forest().backedges);
  }
  auto changed = graph;
  analysis::MethodAnalysisContext revised(changed);
  Check(discover(changed).shared != nullptr);
  ++changed.cfg_revision.value;
  Check(!discover(changed).shared);
  --changed.cfg_revision.value;
  ++changed.revision.value;
  Check(!discover(changed).shared);
}
void CheckGraph(unsigned count, unsigned width = 2) {
  const auto graph = Graph(count, false, false, width);
  const auto result = BuildControlPlan(graph);
  if (!std::holds_alternative<ControlPlan>(result))
    std::cerr << "control " << unsigned(ControlResultError(result)) << " count "
              << count << '\n';
  const auto plan = Take<ControlPlan>(result);
  Check(plan.switches && plan.switches->regions.size() == count);
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(graph, plan)));
  auto bad = plan;
  auto proof = std::make_shared<SwitchRegions>(*plan.switches);
  proof->ports.front().edge.value++;
  bad.switches = proof;
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, bad)));
  bad = plan;
  proof = std::make_shared<SwitchRegions>(*plan.switches);
  proof->clauses.front().test->discriminant.value++;
  bad.switches = proof;
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, bad)));
  bad = plan;
  bad.edges.front().owner.value++;
  Check(std::holds_alternative<ControlError>(VerifyControlPlan(graph, bad)));
}
void Tree(unsigned count, unsigned width = 2) {
  const auto graph = Graph(count, false, false, width);
  const auto control = Take<ControlPlan>(BuildControlPlan(graph));
  const auto plan = Take<EvaluationPlan>(BuildEvaluationPlan(graph));
  const auto built = VerifiedTree(graph, control, plan);
  std::optional<StmtId> first;
  for (std::uint32_t i = 0; i < built.tree.statements.size(); ++i)
    if (std::holds_alternative<SwitchStmt>(
            built.tree.statements[i].statement)) {
      first = StmtId{i};
      break;
    }
  Check(first.has_value());
  const auto& sw =
      std::get<SwitchStmt>(built.tree.statements[first->value].statement);
  const auto& clauses =
      std::get<BlockStmt>(built.tree.statements[sw.body.value].statement);
  auto bad = built.tree;
  std::swap(bad.children[clauses.first_child],
            bad.children[clauses.first_child + 1]);
  Check(std::holds_alternative<TreeFlowError>(
      VerifyTreeFlow(graph, control, plan, bad)));
  bad = built.tree;
  const auto case_id = bad.children[clauses.first_child];
  auto& clause =
      std::get<SwitchCaseStmt>(bad.statements[case_id.value].statement);
  clause.condition.reset();
  Check(std::holds_alternative<TreeFlowError>(
      VerifyTreeFlow(graph, control, plan, bad)));
}

void Labels() {
  FunctionTree tree;
  tree.body = {0};
  tree.statements = {
      {BlockStmt{{0}, 0, 1}, {}}, {LoopStmt{{2}}, {}},
      {BlockStmt{{1}, 1, 1}, {}}, {SwitchStmt{{4}, {}}, {}},
      {BlockStmt{{2}, 2, 1}, {}}, {SwitchCaseStmt{{}, {6}}, {}},
      {BlockStmt{{3}, 3, 2}, {}}, {BreakStmt{{1}}, {}},
      {ContinueStmt{{1}}, {}},
  };
  tree.children = {{1}, {3}, {5}, {7}, {8}};
  Take<TreeStorage>(AssignTreeLabels(tree));
  const auto label = std::get<LoopStmt>(tree.statements[1].statement).label;
  Check(label &&
        std::get<BreakStmt>(tree.statements[7].statement).label == label);
  Check(!std::get<ContinueStmt>(tree.statements[8].statement).label);
  std::get<BreakStmt>(tree.statements[7].statement).target = {3};
  Take<TreeStorage>(AssignTreeLabels(tree));
  Check(std::get<BreakStmt>(tree.statements[7].statement).label ==
        std::get<SwitchStmt>(tree.statements[3].statement).label);
  Check(!std::get<LoopStmt>(tree.statements[1].statement).label);
}

}  // namespace
int main() {
  ConditionalCasePrelude();
  Labels();
  SharedCaseEntries();
  GroupedMatchBreaks();
  KeyedContinuationChain();
  MultipleCompletions();
  TerminalCaseScope();
  EnclosingLoopBreaks();
  MultipleLoopCompletions();
  ClosedSwitchLoops();
  HeaderEntries();
  SiblingLoopLandings();
  SharedOuterContinuation();
  NativeBreakPlacement();
  IndependentPairs();
  SharedDefaultLanding();
  MixedJoinOrder();
  IndependentReturnLandings();
  SharedJoinForest();
  PrivateDispatchSuffix();
  RemappedLandings();
  NestedSideEntry();
  IndependentSideEntry();
  ReverseCaseActions();
  IndependentLayouts();
  OrderedComparisons();
  SharedOperandPrefix();
  ChangedSelector();
  SharedDispatchFacts();
  Tree(1);
  for (auto n : {1U, 200U, 201U, 400U, 800U}) {
    CheckGraph(n);
    if (n > 1) {
      Tree(n);
      CheckGraph(1, n);
      Tree(1, n);
    }
  }
  const auto nonadjacent = BuildControlPlan(Graph(1, false, false, 3, true));
  const auto* keyed = std::get_if<ControlPlan>(&nonadjacent);
  Check(keyed && !keyed->forward_regions && keyed->switches);
  Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(Graph(1,false,false,3,true),*keyed)));
  for (bool c : {false, true})
    for (bool s : {false, true}) {
      const auto g = Graph(1, c, s);
      const auto p = Take<ControlPlan>(BuildControlPlan(g));
      Check(std::holds_alternative<std::uint64_t>(VerifyControlPlan(g, p)));
    }
}

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "array_pattern_normalize.h"
#include "array_pattern_close.h"
#include "array_pattern_flow.h"
#include "array_pattern_regions.h"
#include "array_pattern_step.h"

#include <algorithm>
#include <array>
#include <limits>
#include <map>
#include <memory_resource>
#include <new>
#include <optional>
#include <ranges>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "abcd/abc/control_transfer.h"
#include "abcd/abc/pool_reference.h"
#include "abcd/abc/string_entity.h"
#include "abcd/analysis/lexical.h"
#include "abcd/analysis/scalar.h"
#include "method_timing.h"

namespace abcd::source {
namespace {
using abc::Opcode;
struct Mismatch {};
void Require(bool condition) { if (!condition) throw Mismatch{}; }

using LiveWord = std::uint32_t;
constexpr auto kLiveWordBits = std::numeric_limits<LiveWord>::digits;
constexpr LiveWord LiveBit(std::size_t slot) { return LiveWord{1} << (slot % kLiveWordBits); }

struct Region { std::size_t index; abc::CodeOffset begin, end, handler; };
struct StepMatch {
  std::size_t first;
  std::optional<analysis::PatternDefault> fallback = {};
};

// Module stores consume the accumulator and leave it intact (v7.0
// LiftModuleStore). Keep the write at its original Step, including its
// export identity. This says nothing about declaration hoisting.
bool AccumulatorBinding(const analysis::SemanticOperation& operation) {
  if (const auto* store = std::get_if<analysis::LexicalStore>(&operation))
    return std::holds_alternative<analysis::Accumulator>(store->value);
  return std::holds_alternative<analysis::ModuleStore>(operation);
}

std::size_t MemberWriteInputs(const analysis::SemanticOperation& operation,
    std::array<abc::RegisterId, 2>& inputs) {
  if (const auto* write = std::get_if<analysis::NamedWrite>(&operation);
      write && write->lookup == analysis::PropertyLookup::kObject) {
    inputs[0] = write->object;
    return 1;
  }
  if (const auto* write = std::get_if<analysis::ValueWrite>(&operation);
      write && write->lookup == analysis::PropertyLookup::kObject) {
    inputs[0] = write->object;
    if (const auto* key = std::get_if<abc::RegisterId>(&write->key)) {
      inputs[1] = *key;
      return 2;
    }
    if (std::holds_alternative<analysis::IntegerLiteral>(write->key) ||
        std::holds_alternative<analysis::Float64Bits>(write->key)) return 1;
  }
  return 0;
}
struct ResultTransport {
  std::size_t instruction;
  std::optional<std::size_t> source_copy;
  bool retained = false;
};
struct ResultBinding {
  abc::RegisterId slot;
  std::size_t copy;
};
struct StepPrefixCopy {
  std::size_t step, anchor, copy;
};
struct ResultCopies {
  std::size_t first, last;
};
struct ScalarSeed {
  abc::RegisterId slot;
  std::int32_t value;
  std::size_t load, store;
  struct ResultTransport {
    std::size_t save, reload;
    abc::RegisterId slot;
  };
  std::optional<ResultTransport> result_transport;
  // A following Step or Close reads the iterator record, never acc.
  std::optional<std::size_t> accumulator_end;
};
struct PatternMatch {
  explicit PatternMatch(std::pmr::memory_resource* memory)
      : register_positions(memory), normal_writes(memory), normal_bindings(memory), result_copies(memory),
        live_result_candidates(memory), step_prefix_copies(memory), scalar_seeds(memory) {}
  std::size_t begin = 0, end = 0;  // [begin, end) instruction indices.
  abc::RegisterId iterator{};
  std::vector<StepMatch> steps;
  std::vector<std::size_t> children;
  std::vector<std::size_t> kept;   // Kept instruction indices, increasing.
  std::vector<std::size_t> regions;
  std::vector<abc::RegisterId> registers;  // Protocol registers (with iterator).
  std::pmr::map<abc::RegisterId, std::size_t> register_positions;
  std::size_t abrupt_registers = 0; // The suffix is tracked only on mixed normal exits.
  // Slots whose current normal-path value was written by removed code.
  // The protocol register census above also covers historical/abrupt writes.
  std::pmr::set<abc::RegisterId> normal_writes;
  std::pmr::set<abc::RegisterId> normal_bindings;
  std::pmr::vector<ResultTransport> result_copies;
  std::pmr::map<abc::RegisterId, ResultCopies> live_result_candidates;
  // Pure saves from a proved, previously bound value at a later Step entry.
  // They remain candidates until the original handler makes their slot live.
  std::pmr::vector<StepPrefixCopy> step_prefix_copies;
  std::vector<ArrayCloseExitDifference> close_exit_differences;
  ArrayCloseNumbers close_numbers;
  std::size_t close = 0;
  std::optional<std::size_t> continuation;
  std::optional<std::size_t> redirect;
  std::optional<ArrayCloseBypass> bypass;
  std::pmr::vector<ScalarSeed> scalar_seeds;
  std::optional<std::size_t> rest;
  std::optional<std::size_t> rest_store_in_step;

  std::size_t RegisterIndex(abc::RegisterId reg) const {
    if (!register_positions.empty()) {
      const auto found = register_positions.find(reg);
      Require(found != register_positions.end());
      return found->second;
    }
    const auto at = std::ranges::find(registers, reg);
    Require(at != registers.end());
    return static_cast<std::size_t>(at - registers.begin());
  }
  void RecordResultBinding(abc::RegisterId slot, std::size_t copy) {
    live_result_candidates.try_emplace(slot, ResultCopies{copy, copy}).first->second.last = copy;
  }
};

// Both a retained consumer and a live normal exit can need the same Step
// version. Its original transfer chain is retained at most once.
void KeepResultCopies(PatternMatch& match, std::size_t copy) {
  for (std::optional<std::size_t> next = copy; next;) {
    Require(*next < match.result_copies.size());
    auto& transport = match.result_copies[*next];
    if (transport.retained) return;
    transport.retained = true;
    match.kept.push_back(transport.instruction);
    next = transport.source_copy;
  }
}

// One index over the original instruction edges serves all checked patterns.
// A catch edge observes the register file before the normal write.
class ReplayTopology {
 public:
  struct Node {
    std::array<std::size_t, 2> normal{};
    std::uint8_t count = 0;
    std::optional<std::size_t> raised, predecessor;
  };
  struct Incoming {
    std::size_t source;
    std::optional<std::size_t> previous;
    bool abrupt;
  };
  struct Equality {
    std::size_t instruction;
    abc::RegisterId left, right;
  };

  ReplayTopology(const abc::MethodBody& body, const abc::FrameLayout& frame,
      abc::ProfileId profile, const analysis::ExceptionDispatch& dispatch,
      std::pmr::memory_resource& memory)
      : body_(body), frame_(frame), memory_(memory),
        nodes_(body.instructions.size(), {}, &memory), incoming_(&memory), proofs_(&memory),
        integers_(&memory) {
    const auto find = [&](abc::CodeOffset pc) {
      const auto at = std::lower_bound(body.instructions.begin(), body.instructions.end(), pc,
          [](const auto& site, auto key) { return site.offset < key; });
      Require(at != body.instructions.end() && at->offset == pc);
      return static_cast<std::size_t>(at - body.instructions.begin());
    };
    const auto add = [&](std::size_t i, std::size_t target, bool abrupt) {
      Require(target < nodes_.size());
      incoming_.push_back({i, nodes_[target].predecessor, abrupt});
      nodes_[target].predecessor = incoming_.size() - 1;
    };
    for (std::size_t i = nodes_.size(); i-- > 0;) {
      auto& node = nodes_[i];
      const auto& site = body.instructions[i];
      const auto flow = abc::GetControlTransfer(site.decoded.opcode);
      complete_ &= flow.has_value();
      if (flow == abc::ControlTransfer::kBranch || flow == abc::ControlTransfer::kJump)
        complete_ &= site.branch_target.has_value();
      const auto normal = [&](std::size_t target) { node.normal[node.count++] = target; add(i, target, false); };
      if (i + 1 < nodes_.size() && (flow == abc::ControlTransfer::kFallthrough ||
          flow == abc::ControlTransfer::kBranch || flow == abc::ControlTransfer::kSuspend)) normal(i + 1);
      if (site.branch_target) normal(find(*site.branch_target));
      const auto lifted = analysis::LiftSemanticInstruction(site, profile, frame.registers, &frame);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      if (!instruction || instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) {
        if (const auto target = dispatch.Find(site.offset)) {
          node.raised = find(target->handler_pc);
          add(i, *node.raised, true);
        }
      }
    }
  }

  std::span<const Node> Nodes() const { return nodes_; }
  std::span<const Incoming> Predecessors() const { return incoming_; }

  bool SameEntryValue(std::size_t entry, abc::RegisterId left, abc::RegisterId right) {
    return Holds({entry, std::min(left.value, right.value), FrameSlot{std::max(left.value, right.value)}});
  }

  bool SameEntryValues(std::span<const Equality> equalities) const {
    if (!complete_) return false;
    std::pmr::vector<Obligation> pending(&memory_);
    pending.reserve(equalities.size());
    for (const auto& [instruction, left, right] : equalities) {
      pending.push_back({instruction, std::min(left.value, right.value),
                         FrameSlot{std::max(left.value, right.value)}});
    }
    return Prove(pending, true);
  }

  bool IntegerAt(std::size_t entry, abc::RegisterId slot, std::int32_t number) {
    return IntegerValueAt(entry, slot) == number;
  }

  std::optional<std::int32_t> IntegerValueAt(std::size_t entry, abc::RegisterId slot) {
    if (!complete_) return {};
    const auto key = std::pair{entry, slot};
    if (const auto row = integers_.find(key); row != integers_.end()) return row->second;
    std::optional<std::int32_t> value;
    std::pmr::vector<Obligation> pending(&memory_);
    pending.push_back({entry, slot.value, IntegerValue{}});
    // A predecessor cycle alone cannot create an integer. A defining
    // store or an established version must ground the replay.
    if (!Prove(pending, false, &value)) value.reset();
    integers_.emplace(key, value);
    return value;
  }

 private:
  struct FrameSlot {
    std::uint32_t value;
    auto operator<=>(const FrameSlot&) const = default;
  };
  struct IntegerValue {
    auto operator<=>(const IntegerValue&) const = default;
  };
  struct Obligation {
    std::size_t instruction;
    std::uint32_t slot;
    std::variant<FrameSlot, IntegerValue> expected;
    auto operator<=>(const Obligation&) const = default;
  };
  enum class TransferResult { kContinue, kProved, kUnknown };

  bool Holds(Obligation state) {
    if (!complete_) return false;
    if (const auto found = proofs_.find(state); found != proofs_.end()) return found->second;
    return proofs_.emplace(state, Prove(state)).first->second;
  }
  std::uint32_t Slot(const analysis::ScalarSlot& slot) const {
    const auto* reg = std::get_if<abc::RegisterId>(&slot);
    return reg ? reg->value : frame_.registers;
  }

  TransferResult Transfer(const Incoming& edge, Obligation& state,
      std::optional<std::int32_t>* integer) const {
    auto* peer = std::get_if<FrameSlot>(&state.expected);
    const auto reads_accumulator = state.slot == frame_.registers ||
        (peer && peer->value == frame_.registers);
    state.instruction = edge.source;
    if (edge.abrupt)
      return reads_accumulator ? TransferResult::kUnknown : TransferResult::kContinue;
    const auto& decoded = body_.instructions[edge.source].decoded;
    if (reads_accumulator && abc::GetControlTransfer(decoded.opcode) == abc::ControlTransfer::kSuspend)
      return TransferResult::kUnknown;
    const auto lifted = analysis::LiftRegisterEffect(decoded, frame_.registers);
    const auto* effect = std::get_if<analysis::RegisterEffect>(&lifted);
    if (!effect) return TransferResult::kUnknown;
    if (!effect->write) return TransferResult::kContinue;
    const auto written = Slot(*effect->write);
    if (written != state.slot && (!peer || written != peer->value)) return TransferResult::kContinue;
    const auto scalar = analysis::LiftScalarInstruction(decoded, frame_.registers);
    const auto* assignment = std::get_if<analysis::ScalarAssignment>(&scalar);
    const auto* value = assignment ? std::get_if<analysis::ScalarValue>(&assignment->expression) : nullptr;
    if (!value || assignment->completion != analysis::CompletionEffect::kNormal ||
        Slot(assignment->destination) != written) return TransferResult::kUnknown;
    if (!peer) {
      if (const auto* known = std::get_if<analysis::IntegerLiteral>(value)) {
        Require(integer);
        if (*integer && **integer != known->value) return TransferResult::kUnknown;
        *integer = known->value;
        return TransferResult::kProved;
      }
    }
    const auto* source = std::get_if<abc::RegisterId>(value);
    if (!source && !std::holds_alternative<analysis::Accumulator>(*value)) return TransferResult::kUnknown;
    (written == state.slot ? state.slot : peer->value) = source ? source->value : frame_.registers;
    if (peer && state.slot > peer->value) std::swap(state.slot, peer->value);
    return TransferResult::kContinue;
  }

  bool Prove(Obligation entry) const {
    std::pmr::vector<Obligation> pending(&memory_);
    pending.push_back(entry);
    return Prove(pending, true);
  }

  bool Prove(std::pmr::vector<Obligation>& pending, bool grounded,
      std::optional<std::int32_t>* integer = nullptr) const {
    std::pmr::set<Obligation> seen(&memory_);
    while (!pending.empty()) {
      const auto current = pending.back();
      pending.pop_back();
      if (const auto* peer = std::get_if<FrameSlot>(&current.expected); peer && current.slot == peer->value) continue;
      if (!seen.insert(current).second) continue;
      if (integer && current.slot < frame_.registers) {
        const auto key = std::pair{current.instruction, abc::RegisterId{current.slot}};
        if (const auto row = integers_.find(key); row != integers_.end() && row->second) {
          if (*integer && *integer != row->second) return false;
          *integer = row->second;
          grounded = true;
          continue;
        }
      }
      const auto predecessor = nodes_[current.instruction].predecessor;
      if (!current.instruction || !predecessor) return false;
      for (auto at = predecessor; at; at = incoming_[*at].previous) {
        auto earlier = current;
        switch (Transfer(incoming_[*at], earlier, integer)) {
          case TransferResult::kContinue: pending.push_back(earlier); break;
          case TransferResult::kProved: grounded = true; break;
          case TransferResult::kUnknown: return false;
        }
      }
    }
    return grounded;
  }

  const abc::MethodBody& body_;
  const abc::FrameLayout& frame_;
  std::pmr::memory_resource& memory_;
  std::pmr::vector<Node> nodes_;
  std::pmr::vector<Incoming> incoming_;
  std::pmr::map<Obligation, bool> proofs_;
  std::pmr::map<std::pair<std::size_t, abc::RegisterId>, std::optional<std::int32_t>> integers_;
  bool complete_ = true;
};

struct ReplayContext {
  // Maximal verified intervals to the right of the current acquisition.
  struct Binding {
    std::size_t end;
    std::set<abc::RegisterId> outputs;
    bool independent;
  };
  std::map<std::size_t, Binding> bindings;
  std::map<abc::RegisterId, std::size_t> first_store;
  explicit ReplayContext() : entries(&memory), aliases(&memory) {}

  // Only bindings with no external register inputs can be composed using
  // the enclosing Step value alone. Publish after the exit checks succeed.
  void Publish(const abc::MethodBody& body, const abc::FrameLayout& frame,
      abc::ProfileId profile, const PatternMatch& match) {
    Binding binding{match.end, {}, !match.rest && !match.continuation};
    auto step = match.steps.begin();
    for (const auto k : match.kept) {
      if (k == match.begin || k == match.close) continue;
      if (step != match.steps.end() && k == step->first) { ++step; continue; }
      const auto lifted = analysis::LiftSemanticInstruction(body.instructions[k], profile, frame.registers, &frame);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      if (!instruction) { binding.independent = false; continue; }
      const auto& operation = instruction->operation;
      if (const auto* store = std::get_if<analysis::LexicalStore>(&operation)) {
        binding.independent &= std::holds_alternative<analysis::Accumulator>(store->value);
        continue;
      }
      const auto* copy = std::get_if<analysis::ScalarAssignment>(&operation);
      const auto* input = copy ? std::get_if<analysis::ScalarValue>(&copy->expression) : nullptr;
      const auto* slot = copy ? std::get_if<abc::RegisterId>(&copy->destination) : nullptr;
      if (!slot || !input || !std::holds_alternative<analysis::Accumulator>(*input)) {
        binding.independent = false;
        continue;
      }
      binding.outputs.insert(*slot);
      first_store.insert_or_assign(*slot, match.begin);
    }
    // Move the largest set intact. Deep nesting must not copy every
    // descendant's bindings into every ancestor.
    for (const auto child : match.children) {
      auto& outputs = bindings.at(child).outputs;
      if (outputs.size() > binding.outputs.size()) outputs.swap(binding.outputs);
      binding.outputs.merge(outputs);
      bindings.erase(child);
    }
    bindings.emplace(match.begin, std::move(binding));
  }

  const ArrayPatternIncomingAliases& AliasesBefore(const abc::MethodBody& body,
      const abc::FrameLayout& frame, std::size_t begin) {
    Require(begin < body.instructions.size());
    if (entries.empty()) {
      entries.push_back(body.instructions.front().offset);
      for (const auto& site : body.instructions) {
        if (site.branch_target) entries.push_back(*site.branch_target);
      }
      for (const auto& handler : body.handlers) entries.push_back(handler.offset);
      std::sort(entries.begin(), entries.end());
    }
    // Children are proved before parents. Restart at the last entry to the
    // acquisition's corridor, where no earlier alias is assumed to dominate.
    if (cursor > begin) {
      aliases.Clear();
      entry = std::upper_bound(entries.begin(), entries.end(), body.instructions[begin].offset) - entries.begin();
      cursor = std::lower_bound(body.instructions.begin(), body.instructions.end(), entries[entry - 1],
          [](const auto& site, auto pc) { return site.offset < pc; }) - body.instructions.begin();
    }
    for (; cursor <= begin; ++cursor) {
      const auto& site = body.instructions[cursor];
      while (entry < entries.size() && entries[entry] <= site.offset) {
        if (entries[entry] == site.offset) aliases.Clear();
        ++entry;
      }
      if (cursor == begin) break;
      if (abc::GetControlTransfer(site.decoded.opcode) != abc::ControlTransfer::kFallthrough) {
        aliases.Clear();
        continue;
      }
      const auto scalar = analysis::LiftScalarInstruction(site.decoded, frame.registers);
      if (const auto* copy = std::get_if<analysis::ScalarAssignment>(&scalar);
          copy && copy->completion == analysis::CompletionEffect::kNormal) {
        if (const auto* input = std::get_if<analysis::ScalarValue>(&copy->expression)) {
          if (const auto* reg = std::get_if<abc::RegisterId>(input)) {
            aliases.Copy(copy->destination, *reg, cursor + 1);
            continue;
          }
          if (std::holds_alternative<analysis::Accumulator>(*input)) {
            aliases.Copy(copy->destination, analysis::Accumulator{}, cursor + 1);
            continue;
          }
        }
        aliases.Define(copy->destination, cursor + 1);
        continue;
      }
      const auto lifted = analysis::LiftRegisterEffect(site.decoded, frame.registers);
      if (const auto* effect = std::get_if<analysis::RegisterEffect>(&lifted)) {
        if (effect->write) aliases.Define(*effect->write, cursor + 1);
      } else aliases.Clear();
    }
    return aliases;
  }

  ReplayTopology& Flow(const abc::MethodBody& body, const abc::FrameLayout& frame,
                       abc::ProfileId profile) {
    Require(dispatch.has_value());
    if (!topology) topology.emplace(body, frame, profile, *dispatch, memory);
    return *topology;
  }

  std::pmr::memory_resource& memory = *std::pmr::new_delete_resource();
  std::optional<analysis::ExceptionDispatch> dispatch;
  std::optional<ReplayTopology> topology;
  std::pmr::vector<abc::CodeOffset> entries;
  ArrayPatternIncomingAliases aliases;
  std::size_t cursor = 0, entry = 0;
};

// One es2panda DestructuringIterator/Context occurrence.
class PatternParser {
 public:
  PatternParser(const abc::MethodBody& body, std::size_t begin, const abc::FrameLayout& frame,
                const GeneratorNames& names,
                ArrayPatternRegions& regions, ReplayContext* replay = nullptr)
      : body_(body), next_(begin), begin_(begin), frame_(frame), names_(names), regions_index_(regions), replay_(replay),
        abrupt_aliases_(replay ? &replay->memory : std::pmr::get_default_resource()),
        register_positions_(abrupt_aliases_.get_allocator().resource()),
        retained_writes_(abrupt_aliases_.get_allocator().resource()),
        target_done_(abrupt_aliases_.get_allocator().resource()) {}
  PatternMatch Parse() {
    PatternMatch match{replay_ ? &replay_->memory : std::pmr::get_default_resource()};
    match.begin = begin_;
    const auto& acquire = Next();
    Require(acquire.decoded.opcode == Opcode::kGETITERATOR_IMM8 || acquire.decoded.opcode == Opcode::kGETITERATOR_IMM16);
    Keep(match, begin_);
    const auto saved = Store();
    Keep(match, next_ - 1);
    AcquireNext();
    method_ = Store();
    if (replay_ && method_ == saved) {
      // A narrow STA can shuttle successive protocol values to wide locals.
      // AcquireNext proved both slots alias the iterator until the next read.
      // Keep the initial transfer; the original Step/Close replay and exit
      // liveness still see every subsequent write to the shared scratch.
      wide_scratch_ = saved;
      const auto transfer = begin_ + 2;
      Require(registers_.size() == 2 && WideTarget(body_.instructions[transfer]) == registers_[1]);
      Keep(match, transfer);
      std::swap(registers_[0], registers_[1]);
      method_ = WideTarget(Next());
      Use(method_);
    }
    match.iterator = iterator();
    SkipStableCopies();
    closed_ = Constant(Opcode::kLDFALSE);
    SkipStableCopies();
    done_ = Constant(Opcode::kLDFALSE);
    Require(next_ < body_.instructions.size() && Distinct({iterator(), method_, closed_, done_}));
    if (!replay_) {
      result_ = Constant(Opcode::kLDUNDEFINED);
      Require(Distinct({iterator(), method_, closed_, done_, result_}));
    } else {
      // The prelude may refresh an already saved outer register version
      // before entering the step. Keep the protected entry as its anchor.
      SkipStableCopies(true);
      if (next_ < body_.instructions.size() && body_.instructions[next_].decoded.opcode == Opcode::kLDUNDEFINED) {
        // The accumulator is unknown at replay entry. A proven register
        // initializer can still supply the exhausted route's exact value.
        Next();
        if (next_ < body_.instructions.size() && body_.instructions[next_].decoded.opcode == Opcode::kSTA_V8) {
          const auto slot = wide_scratch_ ? Store() : BindingOperand(Next());
          Use(slot);
          Require(Distinct({iterator(), method_, closed_, done_, slot}));
          initialized_undefined_ = slot;
        }
      }
    }
    if (replay_) match.normal_writes.insert(registers_.begin(), registers_.end());
    const auto context = Pc();
    // Elements: each starts with a protected Step; a binding is one store.
    std::optional<abc::CodeOffset> context_end;
    if (const auto* outer = RegionAt(context,false)) { outer_ = *outer; context_end = outer_.end; }
    while (true) {
      Require(next_ < body_.instructions.size());
      const auto pc = Pc();
      if (replay_ && context_end && !rest_prelude_) rest_prelude_ = RestPreludeAt(next_);
      if (rest_prelude_) { ReplayRest(match); break; }
      const auto* found = RegionAt(pc, true);
      const bool prepares_target = replay_ && context_end && (!found || found->index == outer_.index);
      const auto first = next_;
      std::optional<Region> prepared;
      if (prepares_target) prepared = PrepareMemberStep(match);
      Require(prepared || next_ == first);
      if (!found && !prepared) break;
      const auto step = prepared ? *prepared : *found;
      Require(context_end && step.index != outer_.index);
      match.steps.push_back({next_}); Keep(match, next_);
      if (replay_) {
        if (!prepared) target_done_.assign(normal_done_.begin(), normal_done_.end());
        ReplayStep(step, match);
      } else Step(step, match);
      if (prepares_target) Require(throwing_binding_ == next_);
      if (replay_ && replay_->bindings.contains(next_)) {
        NestedBinding(match, Site(*context_end));
      } else if (next_ < body_.instructions.size() && Pc() != *context_end && !StepStart(Pc()) && !rest_prelude_) {
        const auto& binding = Next();
        const auto opcode = binding.decoded.opcode;
        if (opcode == Opcode::kSTA_V8) {
          const auto slot = BindingOperand(binding);
          Require(!Protocol(slot));
          if (replay_) retained_writes_.insert(slot);
        } else if (throwing_binding_ != next_ - 1) {
          const auto lifted = analysis::LiftSemanticInstruction(binding, names_.header.profile, frame_.registers, &frame_);
          const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
          Require(instruction && AccumulatorBinding(instruction->operation) &&
              instruction->effects.exceptional == analysis::ExceptionalCompletion::kImpossible);
        }
        Keep(match, next_ - 1);
      }
      if (Pc() == *context_end) break;
    }
    Require(context_end && Pc() == *context_end && (match.rest || !match.steps.empty()));
    match.regions.push_back(outer_.index);
    // Context end: normal completion close, then the abrupt handler.
    if (replay_ && !match.rest) KeepCloseEntryCopies(match);
    match.close = next_; if (!match.rest) Keep(match, next_);
    if (replay_) {
      ReplayClose(match);
    } else {
      Load(done_); Boolean(true); const auto finished = Branch(true);
      Close(false, match);
      const auto after_normal = Jump();
      Require(Pc() == outer_.handler);
      Register(Opcode::kSTA_V8, result_); Load(done_); Boolean(true); const auto rethrow = Branch(true);
      Load(result_); Close(true, match);
      Require(Pc() == rethrow); Load(result_); Expect(Opcode::kTHROW_PREF_NONE);
      Require(Pc() == finished && Pc() == after_normal);
      // The folded pattern leaves acc unspecified. Legacy continuations
      // carry no read of the original completion register or accumulator.
      Require(next_ < body_.instructions.size() && !body_.instructions[next_].decoded.accumulator_read);
    }
    match.end = next_;
    if (!replay_) match.abrupt_registers = registers_.size();
    for (const auto& difference : match.close_exit_differences) Use(difference.slot);
    match.registers = std::move(registers_);
    match.register_positions = std::move(register_positions_);
    return match;
  }

 private:
  const abc::BodyInstruction& Next() { Require(next_ < body_.instructions.size()); return body_.instructions[next_++]; }
  std::size_t Site(abc::CodeOffset pc) const {
    const auto it = std::lower_bound(body_.instructions.begin(), body_.instructions.end(), pc,
        [](const auto& instruction, auto key) { return instruction.offset < key; });
    Require(it != body_.instructions.end() && it->offset == pc);
    return static_cast<std::size_t>(it - body_.instructions.begin());
  }
  abc::CodeOffset Pc() const { Require(next_ < body_.instructions.size()); return body_.instructions[next_].offset; }
  const abc::BodyInstruction& Expect(Opcode opcode) { const auto& site = Next(); Require(site.decoded.opcode == opcode); return site; }
  abc::RegisterId RegisterOperand(const abc::BodyInstruction& site, std::size_t operand) const {
    Require(operand < site.decoded.operand_count && site.decoded.operands[operand].kind == abc::OperandKind::kRegister &&
        site.decoded.operands[operand].raw_bits < frame_.registers);
    return {static_cast<std::uint32_t>(site.decoded.operands[operand].raw_bits)};
  }
  abc::RegisterId Operand(const abc::BodyInstruction& site, std::size_t operand = 0) const {
    const auto reg = RegisterOperand(site, operand);
    Require(reg.value < frame_.locals);
    return reg;
  }
  abc::RegisterId BindingOperand(const abc::BodyInstruction& site) const {
    const auto reg = RegisterOperand(site, 0);
    Require(reg.value < frame_.locals || reg.value >= frame_.first_parameter.value);
    return reg;
  }
  void Use(abc::RegisterId reg) {
    Require(reg.value < frame_.registers);
    if (Protocol(reg)) return;
    if (registers_.size() == kLiveWordBits) {
      // Keep the legacy match on its single-word adapter. The typed replay
      // handles wider sets without repeated linear membership scans.
      Require(replay_);
      for (std::size_t i = 0; i < registers_.size(); ++i)
        register_positions_.emplace(registers_[i], i);
    }
    registers_.push_back(reg);
    if (!register_positions_.empty())
      register_positions_.emplace(reg, registers_.size() - 1);
  }
  bool Protocol(abc::RegisterId reg) const {
    if (!register_positions_.empty())
      return register_positions_.contains(reg);
    return std::find(registers_.begin(), registers_.end(), reg) != registers_.end();
  }
  static bool Distinct(std::initializer_list<abc::RegisterId> regs) {
    for (auto a = regs.begin(); a != regs.end(); ++a)
      for (auto b = a + 1; b != regs.end(); ++b) if (*a == *b) return false;
    return true;
  }
  abc::RegisterId WideTarget(const abc::BodyInstruction& site) const {
    Require(site.decoded.opcode == Opcode::kMOV_V16_V16 && Operand(site, 1) == wide_scratch_);
    const auto dest = Operand(site);
    Require(dest.value > UINT8_MAX);
    return dest;
  }
  abc::RegisterId Store() {
    auto reg = Operand(Expect(Opcode::kSTA_V8));
    if (wide_scratch_) {
      Require(reg == *wide_scratch_);
      reg = WideTarget(Next());
    }
    Use(reg);
    return reg;
  }
  void Register(Opcode opcode, abc::RegisterId reg) { Require(Operand(Expect(opcode)) == reg); }
  void Load(abc::RegisterId reg) { Register(Opcode::kLDA_V8, reg); }
  abc::RegisterId Constant(Opcode opcode) { Expect(opcode); return Store(); }
  void Constant(Opcode opcode, abc::RegisterId reg) { Expect(opcode); Register(Opcode::kSTA_V8, reg); }
  void Keep(PatternMatch& match, std::size_t index) {
    const auto& site = body_.instructions[index];
    Require(!site.branch_target && abc::GetControlTransfer(site.decoded.opcode) == abc::ControlTransfer::kFallthrough);
    match.kept.push_back(index);
  }
  void Boolean(bool positive) {
    const auto& site = Next();
    Require(site.decoded.opcode == (positive ? Opcode::kISTRUE : Opcode::kISFALSE) ||
        site.decoded.opcode == (positive ? Opcode::kCALLRUNTIME_ISTRUE_PREF_IMM8 : Opcode::kCALLRUNTIME_ISFALSE_PREF_IMM8));
    const auto lifted = analysis::LiftScalarInstruction(site.decoded, frame_.registers);
    const auto* assignment = std::get_if<analysis::ScalarAssignment>(&lifted); Require(assignment != nullptr);
    const auto* unary = std::get_if<analysis::UnaryExpression>(&assignment->expression);
    Require(unary && unary->op == (positive ? analysis::UnaryOperator::kToBoolean : analysis::UnaryOperator::kLogicalNot) &&
        std::holds_alternative<analysis::Accumulator>(unary->input));
  }
  // Branch on acc != 0 (JNEZ) or == 0 (JEQZ); returns the target.
  abc::CodeOffset Branch(bool nonzero) {
    const auto& site = Next(); const auto opcode = site.decoded.opcode;
    Require(nonzero ? (opcode == Opcode::kJNEZ_IMM8 || opcode == Opcode::kJNEZ_IMM16 || opcode == Opcode::kJNEZ_IMM32) :
        (opcode == Opcode::kJEQZ_IMM8 || opcode == Opcode::kJEQZ_IMM16 || opcode == Opcode::kJEQZ_IMM32));
    Require(site.branch_target.has_value()); return *site.branch_target;
  }
  abc::CodeOffset Jump() {
    const auto& site = Next(); const auto opcode = site.decoded.opcode;
    Require(opcode == Opcode::kJMP_IMM8 || opcode == Opcode::kJMP_IMM16 || opcode == Opcode::kJMP_IMM32);
    Require(site.branch_target.has_value()); return *site.branch_target;
  }
  void Name(analysis::NamedRead property, std::u16string_view expected) {
    const auto resolved = abc::ResolvePoolReference(names_.file, names_.header, names_.index, names_.method,
        property.name, abc::PoolEntityKind::kString);
    const auto* reference = std::get_if<abc::PoolReference>(&resolved);
    if (!reference) throw std::get<abc::MetadataError>(resolved);
    const auto read = abc::ReadStringEntity(names_.file, names_.header, reference->offset);
    const auto* name = std::get_if<std::u16string>(&read);
    if (!name) throw std::get<abc::MetadataError>(read);
    Require(*name == expected);
  }
  void Name(abc::RegisterId object, std::u16string_view expected) {
    Load(object);
    const auto lifted = analysis::LiftNamedRead(Next().decoded, frame_.registers);
    const auto* read = std::get_if<analysis::NamedRead>(&lifted);
    Require(read && read->lookup == analysis::PropertyLookup::kObject && !read->receiver);
    Name(*read, expected);
  }
  void AcquireNext() {
    // Every tracked slot holds the result of GetIterator. An accumulator
    // store does not destroy that version, and pure copies can give it more
    // names before the `next` read. The discarded aliases are subsequently
    // checked for observations at the original normal and abrupt exits.
    for (;;) {
      const auto& site = Next();
      const auto lifted = analysis::LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      Require(instruction && abc::GetControlTransfer(site.decoded.opcode) == abc::ControlTransfer::kFallthrough);
      if (const auto* read = std::get_if<analysis::NamedRead>(&instruction->operation)) {
        Require(read->lookup == analysis::PropertyLookup::kObject &&
            (!read->receiver || Protocol(*read->receiver)));
        Name(*read, u"next");
        return;
      }
      Require(instruction->effects.normal == analysis::LanguageEffect::kNone &&
          instruction->effects.exceptional == analysis::ExceptionalCompletion::kImpossible);
      if (std::holds_alternative<analysis::NoOperation>(instruction->operation)) continue;
      const auto* copy = std::get_if<analysis::ScalarAssignment>(&instruction->operation);
      Require(copy && copy->completion == analysis::CompletionEffect::kNormal);
      if (StableCopy(*copy)) continue;
      const auto* input = std::get_if<analysis::ScalarValue>(&copy->expression);
      Require(input);
      const auto* source = std::get_if<abc::RegisterId>(input);
      Require(std::holds_alternative<analysis::Accumulator>(*input) || (source && Protocol(*source)));
      if (const auto* target = std::get_if<abc::RegisterId>(&copy->destination)) {
        Require(target->value < frame_.locals);
        Use(*target);
      }
    }
  }
  bool StableCopy(const analysis::ScalarAssignment& copy) {
    if (!replay_ || copy.completion != analysis::CompletionEffect::kNormal) return false;
    const auto* target = std::get_if<abc::RegisterId>(&copy.destination);
    const auto* scalar = std::get_if<analysis::ScalarValue>(&copy.expression);
    const auto* source = scalar ? std::get_if<abc::RegisterId>(scalar) : nullptr;
    if (!target || !source || Protocol(*target) || Protocol(*source)) return false;
    const auto& aliases = replay_->AliasesBefore(body_, frame_, begin_);
    return aliases.Origin(*target) == aliases.Origin(*source);
  }
  void SkipStableCopies(bool stop_at_protected_entry = false) {
    if (!replay_) return;
    while (next_ < body_.instructions.size()) {
      const auto& site = body_.instructions[next_];
      if (abc::GetControlTransfer(site.decoded.opcode) != abc::ControlTransfer::kFallthrough) break;
      const auto lifted = analysis::LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      const auto* copy = instruction ? std::get_if<analysis::ScalarAssignment>(&instruction->operation) : nullptr;
      if (!copy || instruction->effects.normal != analysis::LanguageEffect::kNone ||
          instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible || !StableCopy(*copy)) break;
      if (stop_at_protected_entry) {
        const auto selected = Dispatch().Find(site.offset);
        if (selected && body_.tries[selected->region.value].offset == site.offset) break;
      }
      ++next_;
    }
  }
  void Call(abc::RegisterId method) {
    Load(method); const auto& site = Expect(Opcode::kCALLTHIS0_IMM8_V8);
    Require(Operand(site, 1) == iterator());
  }
  abc::RegisterId iterator() const { return registers_.front(); }
  // A catch-all try region beginning at `pc`: the innermost (step) one or the
  // outermost (context) one when several begin together.
  const Region* RegionAt(abc::CodeOffset pc, bool innermost) {
    std::optional<Region> found;
    for (const auto& entry : regions_index_.StartingAt(pc)) {
      const auto i = entry.region;
      const auto& region = body_.tries[i];
      if (region.handler_count != 1 || region.first_handler >= body_.handlers.size()) continue;
      const auto& handler = body_.handlers[region.first_handler];
      if (handler.type) continue;
      const Region candidate{i, region.offset, {region.offset.value + region.length}, handler.offset};
      if (!found || (innermost ? candidate.end.value < found->end.value : candidate.end.value > found->end.value))
        found = candidate;
    }
    if (!found) return nullptr;
    scratch_ = *found; return &scratch_;
  }
  bool StepStart(abc::CodeOffset pc) {
    const auto* region = RegionAt(pc, true);
    return region && region->end.value < outer_.end.value && (replay_ || body_.instructions[next_].decoded.opcode == Opcode::kLDA_V8);
  }
  const analysis::ExceptionDispatch& Dispatch() {
    if (!replay_->dispatch) {
      auto built = analysis::BuildExceptionDispatch(body_, names_.header.profile);
      if (auto* value = std::get_if<analysis::ExceptionDispatch>(&built)) {
        replay_->dispatch.emplace(std::move(*value));
      }
      else if (std::get<analysis::DispatchFailure>(built).kind == analysis::DispatchError::kResourceLimit)
        throw abc::MetadataError::kResourceLimit;
      else throw Mismatch{};
    }
    return *replay_->dispatch;
  }
  // Use selected dispatch, not a region scan per transparent join copy.
  std::optional<Region> ProtectedStepAt(abc::CodeOffset pc) {
    const auto target = Dispatch().Find(pc);
    if (!target || target->region.value == outer_.index ||
        target->region.value >= body_.tries.size() || target->handler.value >= body_.handlers.size()) return {};
    const auto& region = body_.tries[target->region.value];
    if (region.offset != pc || region.handler_count != 1 || body_.handlers[target->handler.value].type ||
        std::uint64_t(region.offset.value) + region.length > outer_.end.value) return {};
    return Region{target->region.value, region.offset, {region.offset.value + region.length}, target->handler_pc};
  }
  std::optional<Region> PrepareMemberStep(PatternMatch& match) {
    // The preceding member Set leaves the register file unchanged.
    // Carry its shared active/exhausted flag slots to this preparation.
    std::pmr::set<abc::RegisterId> done_slots(target_done_.begin(), target_done_.end(), &replay_->memory);
    done_slots.insert(done_);
    std::optional<std::pmr::set<abc::RegisterId>> throwing_done;
    bool has_accumulator = false;
    while (Pc() < outer_.end) {
      if (auto step = ProtectedStepAt(Pc())) {
        target_done_.assign(done_slots.begin(), done_slots.end());
        if (throwing_done) {
          has_target_preparation_throw_ = true;
          // The first element cannot start exhausted. Later targets still
          // execute after exhaustion, but their failure then skips close.
          ArrayWriteFailure failure;
          failure.done_slots.assign(throwing_done->begin(), throwing_done->end());
          if (!match.steps.empty()) RecordWriteFailure(exhausted_write_failure_, failure);
          RecordWriteFailure(active_write_failure_, std::move(failure));
        }
        return step;
      }
      const auto& site = body_.instructions[next_];
      const auto lifted = analysis::LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      if (!instruction || abc::GetControlTransfer(site.decoded.opcode) != abc::ControlTransfer::kFallthrough)
        return {};
      const auto& effects = instruction->effects;
      const auto& registers = effects.normal_registers;
      const auto* copy = std::get_if<analysis::ScalarAssignment>(&instruction->operation);
      const auto* value = copy ? std::get_if<analysis::ScalarValue>(&copy->expression) : nullptr;
      const auto* source = value ? std::get_if<abc::RegisterId>(value) : nullptr;
      const auto* dest = registers.write ? std::get_if<abc::RegisterId>(&*registers.write) : nullptr;
      // A copy of the current done flag belongs to the protocol. Its
      // original value survives in the proof, not as a source-language read.
      if (source && dest && done_slots.contains(*source) &&
          copy->completion == analysis::CompletionEffect::kNormal &&
          effects.normal == analysis::LanguageEffect::kNone &&
          effects.before_throw == analysis::LanguageEffect::kNone &&
          effects.exceptional == analysis::ExceptionalCompletion::kImpossible) {
        if (*dest == iterator() || *dest == method_ || *dest == closed_ || dest->value >= frame_.locals)
          return {};
        done_slots.insert(*dest);
        Use(*dest);
        match.normal_writes.insert(*dest);
        ++next_;
        continue;
      }
      const auto* guard = std::get_if<analysis::HoleGuard>(&instruction->operation);
      const bool named_guard = guard && std::holds_alternative<analysis::HoleNameSlot>(guard->name);
      // A source binding check can contribute an abrupt completion without
      // defining a register. Retain the check and its actual handler. The
      // later binding/evaluation proof still has to pair it with its read.
      if ((!registers.write && !named_guard) || registers.range ||
          effects.exceptional == analysis::ExceptionalCompletion::kAlwaysThrow)
        return {};
      for (const auto& input : std::span(registers.reads).first(registers.read_count)) {
        if (const auto* reg = std::get_if<abc::RegisterId>(&input)) {
          if (match.normal_writes.contains(*reg) || done_slots.contains(*reg)) return {};
        } else if (!has_accumulator) return {};
      }
      if (dest && (dest->value >= frame_.locals || *dest == iterator() || *dest == method_ ||
          *dest == done_ || *dest == closed_)) return {};
      if (effects.exceptional == analysis::ExceptionalCompletion::kMayThrow) {
        if (Dispatch().Find(site.offset) != Target(outer_)) return {};
        if (!throwing_done)
          throwing_done.emplace(done_slots.begin(), done_slots.end(), &replay_->memory);
      }
      if (dest) {
        done_slots.erase(*dest);
        // Account for every potentially observed completion without copying
        // the flag set at each throwing operation.
        if (throwing_done) throwing_done->erase(*dest);
        // A retained definition kills the old normal-path scratch value.
        // Keep the historical slot in the original abrupt-exit census.
        match.normal_writes.erase(*dest);
        retained_writes_.insert(*dest);
      } else if (registers.write) has_accumulator = true;
      Keep(match, next_++);
    }
    return {};
  }
  ArrayPatternAliases ReplayAliases(ArrayPatternAliases::ReplacedSlots replaced) {
    return {replay_->AliasesBefore(body_, frame_, begin_), replaced, retained_writes_, &replay_->first_store, next_};
  }
  void KeepCloseEntryCopies(PatternMatch& match) {
    std::pmr::set<abc::RegisterId> published(&replay_->memory);
    // Bindings completed by Step may be published by copies on the normal
    // edge into Close. Keep their stores ahead of the first throwing close
    // operation. A Step failure still enters the original abrupt replay.
    while (next_ < body_.instructions.size()) {
      const auto& site = body_.instructions[next_];
      const auto lifted = analysis::LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      const auto* assignment = instruction ? std::get_if<analysis::ScalarAssignment>(&instruction->operation) : nullptr;
      const auto* value = assignment ? std::get_if<analysis::ScalarValue>(&assignment->expression) : nullptr;
      const auto* source = value ? std::get_if<abc::RegisterId>(value) : nullptr;
      const auto* target = assignment ? std::get_if<abc::RegisterId>(&assignment->destination) : nullptr;
      if (!source || !target || assignment->completion != analysis::CompletionEffect::kNormal ||
          instruction->effects.normal != analysis::LanguageEffect::kNone ||
          instruction->effects.before_throw != analysis::LanguageEffect::kNone ||
          instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible ||
          (target->value >= frame_.locals && target->value < frame_.first_parameter.value) ||
          *target == iterator() || *target == done_ || *target == closed_ ||
          std::ranges::binary_search(normal_done_, *target)) break;
      if (!published.contains(*source) && !match.normal_bindings.contains(*source)) {
        const auto found = match.live_result_candidates.find(*source);
        if (found == match.live_result_candidates.end()) break;
        KeepResultCopies(match, found->second.last);
        match.normal_writes.erase(*source);
        retained_writes_.insert(*source);
        published.insert(*source);
      }
      Keep(match, next_++);
      match.normal_writes.erase(*target);
      saved_literals_.erase(*target);
      retained_writes_.insert(*target);
      published.insert(*target);
    }
  }
  void ReplayClose(PatternMatch& match) {
    const auto normal = ReplayAliases(std::cref(match.normal_writes));
    const auto abrupt = ReplayAliases(std::span<const abc::RegisterId>{registers_});
    // Each replayed step proves its own abrupt aliases at the actual rethrow.
    // A change exclusive to a failing step cannot reach a later normal step
    // and cannot invalidate the external version saved before that failure.
    std::erase_if(abrupt_aliases_, [&](const auto& alias) { return normal.Invalidated(alias.origin); });
    const auto& dispatch = Dispatch();
    ArrayCloseInput input{begin_, next_, Site(outer_.handler), iterator(), done_, closed_, exhausted_, normal, abrupt, abrupt_aliases_};
    const auto write_view = [&](std::optional<ArrayWriteFailure>& facts) -> std::optional<ArrayWriteFailureView> {
      if (!facts) return {};
      std::erase_if(facts->aliases, [&](const auto& alias) { return normal.Invalidated(alias.origin); });
      return ArrayWriteFailureView{facts->done_slots, facts->aliases, facts->iterator_slots};
    };
    Require(!rest_proof_ || !active_write_failure_);
    input.normal_done = normal_done_;
    input.active_write_failure = write_view(active_write_failure_);
    input.exhausted_write_failure = write_view(exhausted_write_failure_);
    input.same_at_entry = [&](auto entry, auto slot, auto source) {
      return replay_->Flow(body_, frame_, names_.header.profile).SameEntryValue(entry, slot, source);
    };
    if (!has_target_preparation_throw_ && !binding_sites_.empty() && !rest_proof_) {
      input.same_at_binding = [&](auto slot, auto expected) {
        if (normal.Retained(slot)) return false;
        auto& flow = replay_->Flow(body_, frame_, names_.header.profile);
        return std::ranges::all_of(binding_sites_, [&](auto site) {
          return flow.SameEntryValue(site, slot, expected);
        });
      };
    }
    if (rest_proof_) {
      if (const auto* facts = std::get_if<ArrayWriteFailure>(&rest_proof_->store_failure))
        input.active_write_failure = ArrayWriteFailureView{facts->done_slots, facts->aliases, facts->iterator_slots};
      else match.rest_store_in_step = std::get<ArrayRestStoreStepThrow>(rest_proof_->store_failure).instruction;
    }
    auto proof = rest_proof_ ? ProveArrayPatternRestClose(body_, frame_, names_, dispatch, input) :
        ProveArrayPatternClose(body_, frame_, names_, dispatch, input);
    Require(proof.has_value());
    for (const auto reg : proof->abrupt_writes) Use(reg);
    std::pmr::vector<abc::RegisterId> normal_restores(&replay_->memory);
    for (const auto& restore : proof->restores) {
      if (replay_->Flow(body_, frame_, names_.header.profile).SameEntryValue(begin_, restore.before, restore.after))
        continue;
      if (restore.normal) normal_restores.push_back(restore.slot);
      else Use(restore.slot);
    }
    // Stage writes before Close and its actual abrupt differences may be
    // observed by the enclosing catch. The replay already proved that any
    // remaining Close writes leave those exceptional versions unchanged.
    match.abrupt_registers = registers_.size();
    for (const auto reg : proof->normal_writes) Use(reg);
    for (const auto reg : normal_restores) Use(reg);
    NormalWrites(match, proof->normal_writes);
    NormalWrites(match, normal_restores);
    match.close_exit_differences = std::move(proof->exit_differences);
    match.close_numbers = std::move(proof->numbers);
    match.regions.insert(match.regions.end(), proof->regions.begin(), proof->regions.end());
    if (proof->continuation_jump) {
      const auto jump = *proof->continuation_jump;
      const auto& exit = body_.instructions[jump];
      Require(jump < proof->end && exit.branch_target &&
          abc::GetControlTransfer(exit.decoded.opcode) == abc::ControlTransfer::kJump);
      match.continuation = Site(*exit.branch_target);
      if (proof->retained_target) {
        Require(*proof->retained_target < match.begin);
        if (match.continuation != proof->retained_target) match.redirect = jump;
        match.continuation = proof->retained_target;
      } else Require(*match.continuation > proof->end);
      match.kept.push_back(jump);
    }
    match.bypass = proof->bypass;
    next_ = proof->end;
  }
  analysis::DispatchTarget Target(Region region) const {
    return {{static_cast<std::uint32_t>(region.index)}, {body_.tries[region.index].first_handler}, region.handler};
  }
  void NormalWrites(PatternMatch& match, std::span<const abc::RegisterId> writes) {
    for (const auto reg : writes) {
      saved_literals_.erase(reg);
      match.normal_writes.insert(reg);
      match.normal_bindings.erase(reg);
      match.live_result_candidates.erase(reg);
    }
  }
  void RecordResultCopies(PatternMatch& match, std::span<const ArrayStepResultCopy> copies) {
    // A transfer depends on the last retained definition in this Step.
    // A direct binding already lives in match.kept.
    std::pmr::map<abc::RegisterId, std::size_t> definitions(&replay_->memory);
    for (const auto& copy : copies) {
      std::optional<std::size_t> source;
      if (copy.source) {
        const auto origin = definitions.find(*copy.source);
        if (origin != definitions.end()) source = origin->second;
      }
      if (!copy.temporary) match.RecordResultBinding(copy.target, match.result_copies.size());
      definitions.insert_or_assign(copy.target, match.result_copies.size());
      match.result_copies.push_back({copy.instruction, source});
    }
  }
  std::size_t StepBindingEntry(std::size_t entry, std::size_t limit,
      std::pmr::vector<ScalarSeed>& seeds,
      std::optional<std::pair<std::size_t, abc::RegisterId>>& reload) {
    bool independent_accumulator = false;
    std::optional<std::pair<std::int32_t, std::size_t>> integer;
    for (auto i = entry; i < limit; ++i) {
      if (ProtectedStepAt(body_.instructions[i].offset)) return i;
      const auto lifted = analysis::LiftSemanticInstruction(body_.instructions[i],
          names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      if (!instruction) break;
      if (AccumulatorBinding(instruction->operation)) return i;
      std::array<abc::RegisterId, 2> member_inputs{};
      if (MemberWriteInputs(instruction->operation, member_inputs)) return i;
      const auto* assignment = std::get_if<analysis::ScalarAssignment>(&instruction->operation);
      if (!assignment) break;
      const auto* source = std::get_if<analysis::ScalarValue>(&assignment->expression);
      if (!source || instruction->effects.normal != analysis::LanguageEffect::kNone ||
          instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) break;
      const bool reads_accumulator = std::holds_alternative<analysis::Accumulator>(*source);
      if (const auto* slot = std::get_if<abc::RegisterId>(&assignment->destination)) {
        // A setup value can be parked while the actual element waits in a
        // register. Boundary discovery still leaves every copy to Step replay.
        if (reads_accumulator && !independent_accumulator) return i;
        if (reads_accumulator && integer && slot->value < frame_.locals)
          seeds.push_back({*slot, integer->first, integer->second, i});
      } else if (!reads_accumulator) {
        const auto* reg = std::get_if<abc::RegisterId>(source);
        independent_accumulator = !reg;
        reload = reg ? std::optional{std::pair{i, *reg}} : std::nullopt;
        if (const auto* literal = std::get_if<analysis::IntegerLiteral>(source))
          integer = std::pair{literal->value, i};
        else integer.reset();
      }
    }
    return entry;
  }
  struct RestPrelude {
    std::size_t anchor, store, loop;
    Region step;
    abc::RegisterId array;
    std::vector<abc::RegisterId> writes, zeros, units;
    std::pmr::vector<ResultTransport> transports;
    std::pmr::vector<ResultBinding> live_candidates;
  };
  std::optional<RestPrelude> RestPreludeAt(std::size_t begin) {
    enum class Kind : std::uint8_t { kUnknown, kArray, kZero, kUnit };
    struct Slot { Kind kind; std::size_t written; std::optional<std::size_t> transport; };
    std::pmr::map<abc::RegisterId,Slot> slots(&replay_->memory);
    // Preserve only scalar definitions rooted in a literal from this
    // prelude. An entry fact used to prove the cursor may have been changed
    // by a previous Step and is not a retained producer here.
    std::pmr::vector<ResultTransport> transports(&replay_->memory);
    Kind acc=Kind::kUnknown;
    std::optional<std::size_t> acc_transport;
    std::optional<std::size_t> allocated;
    const auto outer=Target(outer_);
    for(auto i=begin;i<Site(outer_.end);++i) {
      const auto& raw=body_.instructions[i];
      const auto handler=Dispatch().Find(raw.offset);
      if(handler!=outer){
        if (!allocated) return {};
        const auto iteration = ProtectedStepAt(raw.offset);
        if (!iteration) return {};
        RestPrelude out{*allocated,0,i,*iteration,{},{},{},{},std::move(transports),
            std::pmr::vector<ResultBinding>(&replay_->memory)};
        std::optional<abc::RegisterId> array;
        for(const auto& [reg,v]:slots) {
          out.writes.push_back(reg);
          if (v.transport) out.live_candidates.push_back({reg, *v.transport});
          switch(v.kind) {
            case Kind::kArray: if(array) return {}; array=reg;out.store=v.written;break;
            case Kind::kZero: out.zeros.push_back(reg);break;
            case Kind::kUnit: out.units.push_back(reg);break;
            case Kind::kUnknown: break;
          }
        }
        if (!array || out.store <= *allocated || out.store >= i) return {};
        out.array = *array;
        return out;
      }
      const auto lifted=analysis::LiftSemanticInstruction(raw,names_.header.profile,frame_.registers,&frame_);
      const auto* instruction=std::get_if<analysis::SemanticInstruction>(&lifted);
      if(!instruction || abc::GetControlTransfer(raw.decoded.opcode)!=abc::ControlTransfer::kFallthrough)return {};
      if(std::holds_alternative<analysis::NoOperation>(instruction->operation))continue;
      const auto* assignment=std::get_if<analysis::ScalarAssignment>(&instruction->operation);
      const auto* from=assignment?std::get_if<analysis::ScalarValue>(&assignment->expression):nullptr;
      if(!from)return {};
      Kind value=Kind::kUnknown;
      std::optional<std::size_t> source;
      bool retain = false;
      if(std::holds_alternative<analysis::EmptyArray>(*from)) {
        if(allocated || !std::holds_alternative<analysis::Accumulator>(assignment->destination) ||
            (instruction->effects.normal!=analysis::LanguageEffect::kAllocation || instruction->effects.exceptional!=analysis::ExceptionalCompletion::kImpossible)) return {};
        value=Kind::kArray;allocated=i;
      } else {
        if(instruction->effects.normal!=analysis::LanguageEffect::kNone ||
            instruction->effects.exceptional!=analysis::ExceptionalCompletion::kImpossible)return {};
        if(const auto* integer=std::get_if<analysis::IntegerLiteral>(from)){
          if(integer->value==0)value=Kind::kZero;
          else if(integer->value==1)value=Kind::kUnit;
          else return {};
          retain = true;
        } else if(std::holds_alternative<analysis::Accumulator>(*from)) {
          value=acc; source=acc_transport;
        } else if(const auto* reg=std::get_if<abc::RegisterId>(from)){
          if(const auto observed=slots.find(*reg);observed!=slots.end()) {
            value=observed->second.kind; source=observed->second.transport;
          } else if(allocated && replay_->Flow(body_,frame_,names_.header.profile).IntegerAt(begin,*reg,0))value=Kind::kZero;
        } else return {};
      }
      const auto* register_ = std::get_if<abc::RegisterId>(&assignment->destination);
      std::optional<std::size_t> retained;
      if (retain || source) {
        retained = transports.size();
        transports.push_back({i, source});
      }
      if(register_) {
        if(register_->value>=frame_.locals || *register_==iterator() || *register_==method_ ||
            *register_==done_ || *register_==closed_ ||
            (value==Kind::kUnknown && std::holds_alternative<analysis::Accumulator>(*from)))return {};
        slots.insert_or_assign(*register_,Slot{value,i,retained});
      } else {
        acc=value;
        acc_transport=retained;
      }
    }
    return {};
  }
  struct ElementBinding {
    std::size_t begin, end;
    std::set<abc::RegisterId> inputs, outputs;
    std::vector<std::size_t> throwing_sites;
    std::optional<std::vector<std::size_t>> lexical_sites;
  };
  struct StepContinuation {
    std::size_t index;
    bool next_step, prefer_replay;
    std::optional<RestPrelude> rest;
    std::optional<ElementBinding> binding = {};
  };
  std::optional<ElementBinding> PropertyBindingAt(std::size_t begin, std::size_t limit) {
    enum class Value { kElement, kProperty };
    ElementBinding binding{begin, begin};
    std::map<abc::RegisterId, Value> slots;
    auto acc = Value::kElement;
    const auto read = [&](abc::RegisterId reg) {
      const auto found = slots.find(reg);
      if (found != slots.end()) return found->second;
      // The enclosing Step must independently prove every incoming read.
      binding.inputs.insert(reg);
      return Value::kElement;
    };
    for (; binding.end < limit; ++binding.end) {
      const auto& site = body_.instructions[binding.end];
      if (ProtectedStepAt(site.offset)) break;
      const auto lifted = analysis::LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      if (!instruction || abc::GetControlTransfer(site.decoded.opcode) != abc::ControlTransfer::kFallthrough) return {};
      const auto& op = instruction->operation;
      if (const auto* property = std::get_if<analysis::NamedRead>(&op)) {
        if (property->lookup != analysis::PropertyLookup::kObject ||
            (property->receiver ? read(*property->receiver) : acc) != Value::kElement ||
            Dispatch().Find(site.offset) != Target(outer_)) return {};
        binding.throwing_sites.push_back(binding.end);
        acc = Value::kProperty;
      } else if (const auto* store = std::get_if<analysis::LexicalStore>(&op)) {
        if (!std::holds_alternative<analysis::Accumulator>(store->value) || acc != Value::kProperty ||
            instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) return {};
      } else if (const auto* copy = std::get_if<analysis::ScalarAssignment>(&op)) {
        const auto* operand = std::get_if<analysis::ScalarValue>(&copy->expression);
        if (!operand || copy->completion != analysis::CompletionEffect::kNormal ||
            instruction->effects.normal != analysis::LanguageEffect::kNone ||
            instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) return {};
        const auto* reg = std::get_if<abc::RegisterId>(operand);
        if (!reg && !std::holds_alternative<analysis::Accumulator>(*operand)) return {};
        const auto value = reg ? read(*reg) : acc;
        if (const auto* dest = std::get_if<abc::RegisterId>(&copy->destination)) {
          if (dest->value >= frame_.registers || *dest == iterator() || *dest == done_ || *dest == closed_) return {};
          if (dest->value >= frame_.locals && (dest->value < frame_.first_parameter.value || value != Value::kProperty)) return {};
          binding.outputs.insert(*dest);
          slots.insert_or_assign(*dest, value);
        } else acc = value;
      } else if (!std::holds_alternative<analysis::NoOperation>(op)) return {};
    }
    if (binding.throwing_sites.empty() || (binding.end != limit && binding.outputs.contains(method_))) return {};
    return binding;
  }
  std::optional<ElementBinding> CheckedElementStoreAt(std::size_t begin, std::size_t limit) {
    // A lexical assignment can check its binding after IteratorValue. Keep
    // that check and the store at their original sites. Track their inputs
    // across pure transports with distinct identities for the binding read
    // and the yielded value. The source cell analysis still owns the binding.
    enum class Value { kElement, kBinding };
    ElementBinding binding{begin, begin};
    auto& sites = binding.lexical_sites.emplace();
    std::map<abc::RegisterId, Value> slots;
    auto accumulator = Value::kElement;
    std::optional<analysis::LexicalAddress> address;
    std::optional<analysis::ModuleSlot> module;
    bool checked = false;
    const auto read = [&](analysis::ScalarSlot slot) {
      const auto* reg = std::get_if<abc::RegisterId>(&slot);
      if (!reg) return accumulator;
      if (const auto found = slots.find(*reg); found != slots.end()) return found->second;
      binding.inputs.insert(*reg);
      return Value::kElement;
    };
    const auto topology = replay_->Flow(body_, frame_, names_.header.profile).Nodes();
    for (auto i = begin; i < limit;) {
      const auto& site = body_.instructions[i];
      const auto& edges = topology[i];
      // Retained operations stay in original instruction order. Transparent
      // forwarding can skip instructions or split the normal continuation.
      if (ProtectedStepAt(site.offset) || edges.count != 1 ||
          edges.normal[0] <= i || edges.normal[0] > limit) return {};
      const auto next = edges.normal[0];
      const auto lifted = analysis::LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      if (!instruction) return {};
      const auto& operation = instruction->operation;
      if (std::holds_alternative<analysis::JumpOperation>(operation) &&
          instruction->effects.normal == analysis::LanguageEffect::kNone &&
          instruction->effects.exceptional == analysis::ExceptionalCompletion::kImpossible) {
        i = next;
        continue;
      }
      sites.push_back(i);
      if (const auto* load = std::get_if<analysis::LexicalLoad>(&operation)) {
        if (address || module || instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) return {};
        address = load->address;
        accumulator = Value::kBinding;
      } else if (const auto* load = std::get_if<analysis::ModuleLoad>(&operation)) {
        if (address || module || load->space != analysis::ModuleSpace::kLocal ||
            load->domain != analysis::ModuleDomain::kOrdinary ||
            load->loading != analysis::ModuleLoading::kOrdinary || load->request_namespace ||
            Dispatch().Find(site.offset) != Target(outer_)) return {};
        module = load->slot;
        accumulator = Value::kBinding;
        binding.throwing_sites.push_back(i);
      } else if (const auto* guard = std::get_if<analysis::HoleGuard>(&operation)) {
        if ((!address && !module) || checked ||
            !std::holds_alternative<analysis::HoleNameSlot>(guard->name) ||
            read(guard->value) != Value::kBinding || Dispatch().Find(site.offset) != Target(outer_)) return {};
        binding.throwing_sites.push_back(i);
        checked = true;
      } else if (const auto* store = std::get_if<analysis::LexicalStore>(&operation)) {
        if (!address || !checked || address->depth != store->address.depth ||
            address->slot != store->address.slot || read(store->value) != Value::kElement ||
            instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) return {};
        binding.end = next;
        return binding;
      } else if (const auto* store = std::get_if<analysis::ModuleStore>(&operation)) {
        if (!module || *module != store->slot || !checked || accumulator != Value::kElement ||
            Dispatch().Find(site.offset) != Target(outer_)) return {};
        binding.throwing_sites.push_back(i);
        binding.end = next;
        return binding;
      } else if (const auto* copy = std::get_if<analysis::ScalarAssignment>(&operation)) {
        const auto* input = std::get_if<analysis::ScalarValue>(&copy->expression);
        const auto* reg = input ? std::get_if<abc::RegisterId>(input) : nullptr;
        if (!input || (!reg && !std::holds_alternative<analysis::Accumulator>(*input)) ||
            instruction->effects.normal != analysis::LanguageEffect::kNone ||
            instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) return {};
        const auto value = read(reg ? analysis::ScalarSlot{*reg} : analysis::ScalarSlot{analysis::Accumulator{}});
        if (const auto* dest = std::get_if<abc::RegisterId>(&copy->destination)) {
          if (dest->value >= frame_.locals || *dest == iterator() || *dest == done_ || *dest == closed_) return {};
          binding.outputs.insert(*dest);
          slots.insert_or_assign(*dest, value);
        } else accumulator = value;
      } else if (!std::holds_alternative<analysis::NoOperation>(operation) ||
                 instruction->effects.normal != analysis::LanguageEffect::kNone ||
                 instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) return {};
      i = next;
    }
    return {};
  }
  void KeepElementBinding(PatternMatch& match, const ElementBinding& binding,
      const ArrayStepProof& proof) {
    Require(binding.lexical_sites || (proof.accumulator_value && !proof.fallback));
    // Trace required input slots through the already verified transfers.
    // Only their final definitions must themselves be published results.
    auto required = binding.inputs;
    std::pmr::set<abc::RegisterId> dependencies(&replay_->memory);
    std::vector<std::size_t> transports;
    for (const auto& copy : std::views::reverse(proof.result_copies)) {
      const bool requested = required.erase(copy.target) != 0;
      const bool used = dependencies.erase(copy.target) != 0;
      if (!requested && !used) continue;
      Require(!requested || !copy.temporary);
      transports.push_back(copy.instruction);
      if (copy.source) dependencies.insert(*copy.source);
    }
    if (proof.binding) {
      const auto root = BindingOperand(body_.instructions[*proof.binding]);
      const bool requested = required.erase(root) != 0;
      const bool used = dependencies.erase(root) != 0;
      if (requested || used) transports.push_back(*proof.binding);
    }
    Require(required.empty() && dependencies.empty());
    const auto retained = [&](abc::RegisterId reg) {
      match.normal_writes.erase(reg);
      saved_literals_.erase(reg);
      retained_writes_.insert(reg);
    };
    for (const auto reg : binding.inputs) retained(reg);
    std::ranges::sort(transports);
    for (const auto at : transports) Keep(match, at);
    if (binding.lexical_sites) {
      for (const auto at : *binding.lexical_sites) Keep(match, at);
    } else {
      for (auto at = binding.begin; at < binding.end; ++at) Keep(match, at);
    }
    for (const auto reg : binding.outputs) retained(reg);
  }
  std::optional<StepContinuation> ExtendedStepContinuation(std::size_t from, std::size_t limit) {
    // This is boundary discovery only. Replay follows the original edges
    // and must prove all normal and exceptional routes to the chosen limit.
    bool branched = false;
    for (auto i = from; i < limit; ++i) {
      const auto& raw = body_.instructions[i];
      if (ProtectedStepAt(raw.offset)) return StepContinuation{i, true, branched, {}};
      if (replay_->bindings.contains(i)) return StepContinuation{i, false, true, {}};
      const auto lifted = analysis::LiftSemanticInstruction(raw, names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      if (!instruction) return {};
      // A captured target can receive the value through a temporary. Let
      // replay prove that the accumulator still carries this Step at Store.
      if (AccumulatorBinding(instruction->operation))
        return StepContinuation{i, false, true, {}};
      if (const auto* assignment = std::get_if<analysis::ScalarAssignment>(&instruction->operation)) {
        const auto* value = std::get_if<analysis::ScalarValue>(&assignment->expression);
        if (value && std::holds_alternative<analysis::EmptyArray>(*value)) {
          if (auto prelude = RestPreludeAt(i)) return StepContinuation{i, false, branched, std::move(prelude)};
          return {};
        }
      }
      if (const auto* read = std::get_if<analysis::NamedRead>(&instruction->operation);
          read && read->lookup == analysis::PropertyLookup::kObject)
        return StepContinuation{i, false, true, {}};
      if (std::holds_alternative<analysis::LexicalLoad>(instruction->operation) ||
          std::holds_alternative<analysis::ModuleLoad>(instruction->operation)) {
        if (auto binding = CheckedElementStoreAt(i, limit))
          return StepContinuation{i, false, true, {}, std::move(binding)};
      }
      if (instruction->effects.normal != analysis::LanguageEffect::kNone ||
          instruction->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) return {};
      branched |= std::holds_alternative<analysis::BranchOperation>(instruction->operation);
    }
    return StepContinuation{limit, false, branched, {}};
  }
  void RecordStepExits(const ArrayStepProof& proof, bool first) {
    if (first) abrupt_aliases_.assign(proof.abrupt_aliases.begin(), proof.abrupt_aliases.end());
    else std::erase_if(abrupt_aliases_, [&](const auto& alias) {
      const auto other = std::lower_bound(proof.abrupt_aliases.begin(), proof.abrupt_aliases.end(), alias.slot,
          [](const auto& entry, auto slot) { return entry.slot < slot; });
      return other == proof.abrupt_aliases.end() || *other != alias;
    });
    if (first) exhausted_ = proof.exhausted_on_throw;
    else std::erase_if(exhausted_, [&](auto reg) {
      return !std::binary_search(proof.exhausted_on_throw.begin(), proof.exhausted_on_throw.end(), reg);
    });
  }
  void RecordWriteFailure(std::optional<ArrayWriteFailure>& combined, ArrayWriteFailure facts) {
    if (!combined) {
      combined = std::move(facts);
      return;
    }
    std::erase_if(combined->done_slots, [&](auto reg) {
      return !std::binary_search(facts.done_slots.begin(), facts.done_slots.end(), reg);
    });
    std::erase_if(combined->iterator_slots, [&](auto reg) {
      return !std::ranges::binary_search(facts.iterator_slots, reg);
    });
    std::erase_if(combined->aliases, [&](const auto& alias) {
      return ArrayPatternAliasOrigin(facts.aliases, alias.slot) != alias.origin;
    });
  }
  abc::RegisterId RestDone(const RestPrelude& rest, std::span<const abc::RegisterId> flags,
                           std::size_t context_end) const {
    // A preceding Step may move the done flag. The collector can reuse
    // its former aliases as cursor or exception scratch. Only a surviving
    // incoming value can seed replay of the rest loop.
    std::set<abc::RegisterId> incoming(flags.begin(), flags.end());
    for (auto slot : rest.writes) incoming.erase(slot);
    Require(!incoming.empty());
    if (incoming.size() == 1) {
      return *incoming.begin();
    } else {
      std::optional<abc::RegisterId> candidate;
      for (auto i = rest.loop; i < context_end && !candidate; ++i) {
        const auto& site = body_.instructions[i];
        const auto lifted = analysis::LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
        const auto* operation = std::get_if<analysis::SemanticInstruction>(&lifted);
        Require(operation);
        const auto& regs = operation->effects.normal_registers;
        for (std::size_t n = 0; n < regs.read_count; ++n) {
          const auto* slot = std::get_if<abc::RegisterId>(&regs.reads[n]);
          if (slot && incoming.contains(*slot)) { candidate = *slot; break; }
        }
        if (regs.write) {
          if (const auto* slot = std::get_if<abc::RegisterId>(&*regs.write)) incoming.erase(*slot);
        }
        if (abc::GetControlTransfer(site.decoded.opcode) != abc::ControlTransfer::kFallthrough) break;
      }
      Require(candidate.has_value());
      return *candidate;
    }
  }
  void ReplayRest(PatternMatch& match) {
    normal_done_.clear();
    const auto& rest=*rest_prelude_;
    for(const auto write:rest.writes)Use(write);
    NormalWrites(match,rest.writes);
    const auto base = match.result_copies.size();
    for (const auto& dependency : rest.transports) {
      match.result_copies.push_back({dependency.instruction,
          dependency.source_copy ? std::optional{base + *dependency.source_copy} : std::nullopt});
    }
    for (const auto& binding : rest.live_candidates) {
      match.RecordResultBinding(binding.slot, base + binding.copy);
    }
    const auto end=Site(outer_.end);
    const ArrayStepInput input{rest.loop,end,Target(rest.step),Target(outer_),iterator(),method_,done_,closed_,true,
        ReplayAliases(std::cref(match.normal_writes))};
    const auto unit = [&](abc::RegisterId slot) {
      return replay_->Flow(body_, frame_, names_.header.profile).IntegerAt(rest.loop, slot, 1);
    };
    const auto zero = [&](abc::RegisterId slot) {
      return std::ranges::find(rest.zeros, slot) != rest.zeros.end() ||
          (std::ranges::find(rest.writes, slot) == rest.writes.end() &&
           replay_->Flow(body_, frame_, names_.header.profile).IntegerAt(rest.anchor, slot, 0));
    };
    rest_proof_ = ProveArrayPatternRestStep(body_, frame_, names_, Dispatch(),
        {input, rest.array, rest.units, unit, zero});
    Require(rest_proof_.has_value());
    RecordStepExits(rest_proof_->step,match.steps.empty());
    for(auto reg:rest_proof_->step.removed_writes)Use(reg);
    NormalWrites(match,rest_proof_->step.normal_writes);
    Keep(match, rest.anchor);
    const auto& binding = rest_proof_->result_binding;
    const auto target = binding ? binding->instruction : rest.store;
    Keep(match, target);
    if (!binding) {
      Require(body_.instructions[target].decoded.opcode == Opcode::kSTA_V8);
      match.normal_bindings.insert(BindingOperand(body_.instructions[target]));
    } else if (binding->register_slot) {
      Require(body_.instructions[target].decoded.opcode == Opcode::kSTA_V8 &&
          BindingOperand(body_.instructions[target]) == *binding->register_slot);
      match.normal_bindings.insert(*binding->register_slot);
    }
    match.rest=rest.anchor;match.regions.push_back(rest.step.index);next_=end;
  }
  std::size_t BindingResume(std::size_t from, std::size_t limit) {
    Require(from <= limit);
    while (from < limit && !ProtectedStepAt(body_.instructions[from].offset)) {
      const auto& raw = body_.instructions[from++];
      const auto lifted = analysis::LiftSemanticInstruction(raw, names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<analysis::SemanticInstruction>(&lifted);
      Require(instruction && instruction->effects.normal == analysis::LanguageEffect::kNone &&
          instruction->effects.exceptional == analysis::ExceptionalCompletion::kImpossible);
      const auto* copy = std::get_if<analysis::ScalarAssignment>(&instruction->operation);
      Require(copy && copy->completion == analysis::CompletionEffect::kNormal &&
          std::holds_alternative<analysis::ScalarValue>(copy->expression));
    }
    return from;
  }

  void IndexStepPrefixCopies(Region region, PatternMatch& match) {
    if (match.live_result_candidates.empty() && match.normal_bindings.empty()) return;
    const auto nodes = replay_->Flow(body_, frame_, names_.header.profile).Nodes();
    const auto limit = Site(region.end);
    // These operations execute before the Step can observe an iterator or
    // transfer to its handler. SSA-compatible copies can carry an already
    // published element to a register later read on exceptional completion.
    std::pmr::map<abc::RegisterId, std::optional<std::size_t>> writes(&replay_->memory);
    for (auto i = next_; i < limit;) {
      const auto& node = nodes[i];
      if (node.raised || node.count != 1 || node.normal[0] <= i || node.normal[0] >= limit) break;
      const auto next = node.normal[0];
      const auto& site = body_.instructions[i];
      const auto lifted = analysis::LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
      const auto* operation = std::get_if<analysis::SemanticInstruction>(&lifted);
      if (!operation || operation->effects.normal != analysis::LanguageEffect::kNone ||
          operation->effects.exceptional != analysis::ExceptionalCompletion::kImpossible) break;
      if (std::holds_alternative<analysis::NoOperation>(operation->operation) ||
          std::holds_alternative<analysis::JumpOperation>(operation->operation)) {
        i = next;
        continue;
      }
      const auto* assignment = std::get_if<analysis::ScalarAssignment>(&operation->operation);
      const auto* value = assignment ? std::get_if<analysis::ScalarValue>(&assignment->expression) : nullptr;
      if (!value || assignment->completion != analysis::CompletionEffect::kNormal) break;
      const auto* source = std::get_if<abc::RegisterId>(value);
      const auto* target = std::get_if<abc::RegisterId>(&assignment->destination);
      if (target) {
        std::optional<std::size_t> dependency;
        bool available = false;
        if (source) {
          if (const auto from = writes.find(*source); from != writes.end()) {
            dependency = from->second;
            available = dependency.has_value();
          } else if (const auto from = match.live_result_candidates.find(*source);
                     from != match.live_result_candidates.end()) {
            dependency = from->second.first;
            available = true;
          } else {
            available = match.normal_bindings.contains(*source);
          }
        }
        const auto& anchor = body_.instructions[next];
        std::optional<std::size_t> retained;
        if (available && target->value < frame_.locals && *source != *target &&
            *target != iterator() && *target != done_ && *target != closed_ &&
            !anchor.branch_target &&
            abc::GetControlTransfer(anchor.decoded.opcode) == abc::ControlTransfer::kFallthrough &&
            Dispatch().Find(anchor.offset) == Target(region)) {
          retained = match.result_copies.size();
          match.result_copies.push_back({i, dependency});
          match.step_prefix_copies.push_back({match.steps.size() - 1, next, *retained});
        }
        writes.insert_or_assign(*target, retained);
      }
      i = next;
    }
  }

  void NestedBinding(PatternMatch& match, std::size_t limit) {
    const auto& nested = replay_->bindings.at(next_);
    Require(throwing_binding_ == next_ && nested.independent && nested.end <= limit);
    match.children.push_back(next_);
    next_ = nested.end;
    const auto resume = BindingResume(next_, limit);
    // A child has already proved the deadness of its removed writes on
    // both exits. Its retained bindings must not overwrite parent state.
    const auto& outputs = nested.outputs;
    Require(!outputs.contains(iterator()) && !outputs.contains(done_) && !outputs.contains(closed_) &&
        (resume == limit || !outputs.contains(method_)));
    if (outputs.size() < match.normal_writes.size()) {
      for (const auto reg : outputs) match.normal_writes.erase(reg);
    } else {
      std::erase_if(match.normal_writes, [&](auto reg) { return outputs.contains(reg); });
    }
    // An assignment may reload its unused result. Only discard inert
    // accumulator definitions before a consumer that ignores the old acc.
    while (next_ < resume) {
      const auto& raw = body_.instructions[next_];
      const auto lifted = analysis::LiftScalarInstruction(raw.decoded, frame_.registers);
      const auto* copy = std::get_if<analysis::ScalarAssignment>(&lifted);
      Require(copy);
      if (const auto* dest = std::get_if<abc::RegisterId>(&copy->destination)) {
        const auto* value = std::get_if<analysis::ScalarValue>(&copy->expression);
        const auto* source = value ? std::get_if<abc::RegisterId>(value) : nullptr;
        Require(source && dest->value < frame_.locals &&
            *dest != iterator() && *dest != done_ && *dest != closed_ && (*dest != method_ || resume == limit));
        // A register shuffle can consume a previous Step result or just
        // park a dead scratch value. Propagate the latter as a removed
        // write so the ordinary and abrupt exit checks still see it.
        bool available = !match.normal_writes.contains(*source) || match.normal_bindings.contains(*source);
        if (!available) {
          if (const auto saved = match.live_result_candidates.find(*source);
              saved != match.live_result_candidates.end()) {
            KeepResultCopies(match, saved->second.last);
            match.normal_bindings.insert(*source);
            available = true;
          }
        }
        NormalWrites(match, std::span(dest, 1));
        if (available) {
          match.normal_writes.erase(*dest);
          retained_writes_.insert(*dest);
          Keep(match, next_);
        } else {
          Use(*dest);
        }
      }
      ++next_;
    }
  }
  void ReplayStep(Region region, PatternMatch& match) {
    throwing_binding_.reset();
    // The original normal exit supplies a candidate continuation. Replay must
    // reach it from every normal outcome, and prove every exceptional outcome
    // reaches the original enclosing handler with the original exception.
    Require(region.index != outer_.index && region.end < region.handler && region.handler < outer_.end);
    IndexStepPrefixCopies(region, match);
    // A nonthrowing tail can lie outside the protected range. Use the
    // earliest exit across the handler as a candidate only. Replay still
    // checks every intervening operation and every route to this boundary.
    std::optional<abc::CodeOffset> continuation;
    const auto handler = Site(region.handler);
    for (auto i = Site(region.end); i < handler; ++i) {
      const auto target = body_.instructions[i].branch_target;
      if (target && region.handler < *target && (!continuation || *target < *continuation))
        continuation = target;
    }
    Require(continuation && *continuation <= outer_.end);
    auto end = Site(*continuation);
    bool next_step = *continuation != outer_.end && ProtectedStepAt(*continuation).has_value();
    // A normal join can reorder register copies before the element store.
    // Replay the same routes through those copies, including the resulting
    // accumulator and removed writes, before committing to a new boundary.
    const auto context_end = Site(outer_.end);
    const auto first_seed = match.scalar_seeds.size();
    std::optional<std::pair<std::size_t, abc::RegisterId>> reload;
    if (!next_step && end != context_end) {
      end = StepBindingEntry(end, context_end, match.scalar_seeds, reload);
      next_step = ProtectedStepAt(body_.instructions[end].offset).has_value();
      if (!next_step) rest_prelude_ = RestPreludeAt(end);
    }
    // The cached next method may become dead after the last element store.
    const auto& dispatch = Dispatch();
    const auto aliases = ReplayAliases(std::cref(match.normal_writes));
    const auto initialized = match.steps.size() == 1 ? initialized_undefined_ : std::nullopt;
    std::optional<ElementBinding> element_binding;
    bool retains_registers = false;
    const auto replay = [&](std::size_t boundary, bool another_step,
                            std::optional<ElementBinding> checked_binding = {}, bool retain_default = false) {
      retains_registers = false;
      const bool nested = replay_->bindings.contains(boundary);
      element_binding = std::move(checked_binding);
      if (!element_binding && !another_step && !nested && boundary < context_end) {
        const auto lifted = analysis::LiftSemanticInstruction(body_.instructions[boundary],
            names_.header.profile, frame_.registers, &frame_);
        const auto* operation = std::get_if<analysis::SemanticInstruction>(&lifted);
        if (operation && std::holds_alternative<analysis::NamedRead>(operation->operation))
          element_binding = PropertyBindingAt(boundary, context_end);
        else if (operation && (std::holds_alternative<analysis::LexicalLoad>(operation->operation) ||
                               std::holds_alternative<analysis::ModuleLoad>(operation->operation)))
          element_binding = CheckedElementStoreAt(boundary, context_end);
      }
      auto resume = boundary;
      if (element_binding) resume = element_binding->end;
      else if (nested) resume = BindingResume(replay_->bindings.at(boundary).end, context_end);
      else if (boundary < context_end) ++resume;
      const bool needs_next = another_step || resume < context_end;
      bool throwing_binding = nested || element_binding.has_value();
      std::array<abc::RegisterId, 2> inputs{};
      std::size_t count = 0;
      if (!another_step && boundary < context_end) {
        const auto& site = body_.instructions[boundary];
        const auto decoded = analysis::LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
        if (const auto* operation = std::get_if<analysis::SemanticInstruction>(&decoded)) {
          count = MemberWriteInputs(operation->operation, inputs);
          // Preserve the original dispatch even for an accumulator store:
          // module writes can fail after the iterator has yielded a value.
          throwing_binding |= AccumulatorBinding(operation->operation) &&
              operation->effects.exceptional != analysis::ExceptionalCompletion::kImpossible;
          retains_registers = !nested && !element_binding &&
              (count || AccumulatorBinding(operation->operation));
        }
        if (count || (throwing_binding && !element_binding)) {
          Require(dispatch.Find(site.offset) == Target(outer_));
          for (const auto reg : std::span(inputs).first(count))
            Require(!match.normal_writes.contains(reg));
        }
      }
      return ProveArrayPatternStep(body_, frame_, names_, dispatch,
          {next_, boundary, Target(region), Target(outer_), iterator(), method_, done_, closed_,
              needs_next, aliases, initialized, std::span(inputs).first(count), target_done_, throwing_binding,
              [&](auto slot, auto origin) {
                return !aliases.Invalidated(slot) && !aliases.Invalidated(origin) &&
                    replay_->Flow(body_, frame_, names_.header.profile).SameEntryValue(begin_, slot, origin);
              },
              [&](auto slot) -> std::optional<analysis::PatternDefault> {
                if (aliases.Retained(slot)) return {};
                const auto found = saved_literals_.find(slot);
                if (found != saved_literals_.end()) return found->second;
                // A default may be copied from the frame before acquisition.
                // Query that version only if no preceding Step replaced it.
                if (aliases.Invalidated(slot)) return {};
                auto& topology = replay_->Flow(body_, frame_, names_.header.profile);
                if (const auto integer = topology.IntegerValueAt(begin_, slot))
                  return analysis::IntegerLiteral{*integer};
                return {};
              }, match.steps.size() == 1, retain_default});
    };
    auto extension = !next_step && !rest_prelude_ && end < context_end ?
        ExtendedStepContinuation(end, context_end) : std::nullopt;
    auto replay_extension = [&]() -> std::optional<ArrayStepProof> {
      auto proof = replay(extension->index, extension->next_step, std::move(extension->binding));
      if (proof) {
        end = extension->index;
        next_step = extension->next_step;
        rest_prelude_ = std::move(extension->rest);
      }
      return proof;
    };
    std::optional<ArrayStepProof> proof;
    const bool prefer_extension = extension && (extension->prefer_replay || wide_scratch_);
    if (prefer_extension && extension->index != end) proof = replay_extension();
    if (!proof) proof = replay(end, next_step, extension && extension->index == end
        ? std::move(extension->binding) : std::nullopt);
    if (!proof && extension && !prefer_extension && extension->index != end) proof = replay_extension();
    // A scalar replay can end before the strict undefined test. Retain
    // the selection through its consumer only if the same step proof also
    // covers the initializer's register inputs and exceptional exits.
    if (!next_step && !rest_prelude_ && end < context_end && !element_binding && !retains_registers) {
      auto boundary = end;
      bool guarded = false;
      while (boundary < context_end && !replay_->bindings.contains(boundary) &&
             !ProtectedStepAt(body_.instructions[boundary].offset)) {
        const auto& site = body_.instructions[boundary++];
        guarded |= abc::GetControlTransfer(site.decoded.opcode) == abc::ControlTransfer::kBranch;
      }
      if (guarded) {
        const bool another = boundary < context_end && !replay_->bindings.contains(boundary);
        if (auto guarded_step = replay(boundary, another, {}, true)) {
          next_step = another;
          end = boundary;
          proof = std::move(guarded_step);
        } else retains_registers = false;
      }
    }
    Require(proof.has_value());
    normal_done_.clear();
    // Member and lexical stores preserve register bindings on success. Carry
    // every common done alias to the next step or close. The throwing path
    // still needs its independent active/exhausted snapshots below.
    const bool preserves_flags = next_step || end == context_end || retains_registers || rest_prelude_;
    if (rest_prelude_) done_ = RestDone(*rest_prelude_, proof->normal_done, context_end);
    if (!std::ranges::binary_search(proof->normal_done, done_)) {
      Require(preserves_flags || body_.instructions[end].decoded.opcode == Opcode::kSTA_V8);
      if (!preserves_flags)
        std::erase(proof->normal_done, BindingOperand(body_.instructions[end]));
      Require(!proof->normal_done.empty());
      done_ = proof->normal_done.front();
    }
    if (preserves_flags) normal_done_ = std::move(proof->normal_done);
    match.steps.back().fallback = proof->fallback;
    while (match.scalar_seeds.size() > first_seed && match.scalar_seeds.back().store >= end)
      match.scalar_seeds.pop_back();
    if (next_step || end == context_end) {
      for (auto& seed : std::span(match.scalar_seeds).subspan(first_seed))
        seed.accumulator_end = end;
    }
    if (reload && proof->accumulator_value && reload->first < end && proof->binding &&
        body_.instructions[*proof->binding].decoded.opcode == Opcode::kSTA_V8 &&
        reload->second == BindingOperand(body_.instructions[*proof->binding])) {
      for (auto& seed : std::span(match.scalar_seeds).subspan(first_seed)) {
        if (seed.slot != reload->second && *proof->binding < seed.load && seed.store < reload->first)
          seed.result_transport = ScalarSeed::ResultTransport{*proof->binding, reload->first, reload->second};
      }
    }
    for (const auto reg : proof->removed_writes) Use(reg);
    // Resolve incoming reads before this step kills earlier result versions.
    if (proof->selection) {
      for (const auto reg : proof->selection->inputs) {
        if (!match.normal_writes.contains(reg) || match.normal_bindings.contains(reg)) continue;
        const auto found = match.live_result_candidates.find(reg);
        Require(found != match.live_result_candidates.end());
        KeepResultCopies(match, found->second.last);
        match.normal_bindings.insert(reg);
      }
    }
    NormalWrites(match, proof->normal_writes);
    for (const auto& [slot, literal] : proof->saved_literals) saved_literals_.insert_or_assign(slot, literal);
    // The context catch is shared by every step. It may only rely on
    // a snapshot fact common to all of their original exceptional exits.
    RecordStepExits(*proof,match.steps.size()==1);
    target_done_.clear();
    if (proof->selection) {
      const auto& flow = *proof->selection;
      match.kept.insert(match.kept.end(), flow.sites.begin(), flow.sites.end());
      for (const auto reg : flow.outputs) {
        match.normal_bindings.insert(reg);
        retained_writes_.insert(reg);
      }
      binding_sites_.insert(binding_sites_.end(), flow.throwing.begin(), flow.throwing.end());
    }
    if (proof->active_write_failure) {
      Require((proof->accumulator_value || (proof->selection && !replay_->bindings.contains(end)) ||
          (element_binding && element_binding->lexical_sites)) &&
          proof->exhausted_write_failure.has_value());
      if (!proof->selection || replay_->bindings.contains(end)) {
        throwing_binding_ = end;
        if (!element_binding) binding_sites_.push_back(end);
      }
      // A throw can occur after any child binding. Only facts still true
      // after those retained stores are usable by the parent handler.
      const auto invalidate = [&](const auto& outputs) {
        const auto changed = [&](auto reg) { return outputs.contains(reg); };
        for (auto* facts : {&*proof->active_write_failure, &*proof->exhausted_write_failure}) {
          std::erase_if(facts->done_slots, changed);
          std::erase_if(facts->iterator_slots, changed);
          std::erase_if(facts->aliases, [&](const auto& alias) {
            return changed(alias.slot) || changed(alias.origin);
          });
        }
      };
      if (const auto child = replay_->bindings.find(end); child != replay_->bindings.end())
        invalidate(child->second.outputs);
      if (element_binding) {
        binding_sites_.insert(binding_sites_.end(), element_binding->throwing_sites.begin(),
                              element_binding->throwing_sites.end());
        invalidate(element_binding->outputs);
      }
      std::ranges::set_intersection(proof->active_write_failure->done_slots,
          proof->exhausted_write_failure->done_slots, std::back_inserter(target_done_));
      RecordWriteFailure(active_write_failure_, std::move(*proof->active_write_failure));
      RecordWriteFailure(exhausted_write_failure_, std::move(*proof->exhausted_write_failure));
    }
    if (proof->selection) {
      match.regions.push_back(region.index);
      next_ = end;
      return;
    }
    if (element_binding) {
      KeepElementBinding(match, *element_binding, *proof);
      match.regions.push_back(region.index);
      next_ = element_binding->end;
      return;
    }
    if (!next_step && !rest_prelude_ && end != context_end) {
      Require(proof->accumulator_value &&
          (!proof->binding || BindingOperand(body_.instructions[*proof->binding]).value < frame_.locals));
    } else if (proof->binding) {
      const auto at = *proof->binding;
      Require(next_ < at && at < end && body_.instructions[at].decoded.opcode == Opcode::kSTA_V8);
      Keep(match, at);
      match.normal_bindings.insert(BindingOperand(body_.instructions[at]));
    }
    if (next_step || rest_prelude_ || end == context_end) RecordResultCopies(match, proof->result_copies);
    match.regions.push_back(region.index);
    next_ = end;
  }
  void Step(Region region, PatternMatch& match) {
    match.regions.push_back(region.index);
    Load(done_); Boolean(true); const auto no_close = Branch(true);
    Call(method_);
    const auto next_result = Store(); Register(Opcode::kTHROW_IFNOTOBJECT_PREF_V8, next_result);
    Require(next_result != done_ && next_result != result_ && next_result != method_);
    Name(next_result, u"done"); Register(Opcode::kSTA_V8, done_);
    Boolean(false); const auto normal = Branch(true);
    Constant(Opcode::kLDTRUE, done_); Expect(Opcode::kLDUNDEFINED); Require(Jump() == no_close);
    Require(Pc() == normal); Name(next_result, u"value"); Register(Opcode::kSTA_V8, result_);
    const auto value_end = Jump();
    Require(Pc() == no_close); Expect(Opcode::kLDUNDEFINED);
    Require(Pc() == region.end);
    Require(Jump() == value_end);
    Require(Pc() == region.handler);
    Register(Opcode::kSTA_V8, result_); Constant(Opcode::kLDTRUE, done_); Load(result_); Expect(Opcode::kTHROW_PREF_NONE);
    Require(Pc() == value_end);
  }
  void Close(bool abrupt, PatternMatch& match) {
    const auto completion = Store();
    Load(closed_); Boolean(true); const auto no_return = Branch(true);
    Constant(Opcode::kLDTRUE, closed_);
    const auto inner_result = Constant(Opcode::kLDUNDEFINED);
    const auto inner_exception = Constant(Opcode::kLDHOLE);
    Require(Distinct({completion, inner_result, inner_exception}));
    const auto* region = RegionAt(Pc(), true);
    Require(region != nullptr); const auto close = *region;
    match.regions.push_back(close.index);
    Name(iterator(), u"return"); Register(Opcode::kSTA_V8, method_);
    const auto test = Store(); Expect(Opcode::kLDUNDEFINED);
    Require(Operand(Expect(Opcode::kEQ_IMM8_V8), 1) == test); Require(Branch(true) == no_return);
    Call(method_); Register(Opcode::kSTA_V8, inner_result);
    Require(Pc() == close.end);
    const auto catch_end = Jump();
    Require(Pc() == close.handler); Register(Opcode::kSTA_V8, inner_exception);
    Require(Pc() == catch_end);
    if (abrupt) {
      Load(completion); Expect(Opcode::kTHROW_PREF_NONE);
      // es2panda keeps the unreachable result check after the throw.
      Load(inner_result); Register(Opcode::kTHROW_IFNOTOBJECT_PREF_V8, inner_result);
      Require(Pc() == no_return); Load(completion); Expect(Opcode::kTHROW_PREF_NONE);
      return;
    }
    // EmitRethrow: rethrow the caught close error unless it is the Hole.
    Load(inner_exception); const auto saved = Store();
    Expect(Opcode::kLDHOLE); const auto hole = Store();
    Load(saved); Require(Operand(Expect(Opcode::kNOTEQ_IMM8_V8), 1) == hole);
    const auto skip = Branch(false); Load(saved); Expect(Opcode::kTHROW_PREF_NONE);
    Require(Pc() == skip); Load(inner_result); Register(Opcode::kTHROW_IFNOTOBJECT_PREF_V8, inner_result);
    Require(Pc() == no_return); Load(completion);
  }

  const abc::MethodBody& body_;
  std::size_t next_, begin_;
  const abc::FrameLayout& frame_;
  const GeneratorNames& names_;
  ArrayPatternRegions& regions_index_;
  abc::RegisterId method_{}, closed_{}, done_{}, result_{};
  std::optional<abc::RegisterId> wide_scratch_;
  std::vector<abc::RegisterId> registers_;
  ReplayContext* replay_;
  std::vector<abc::RegisterId> exhausted_;
  std::pmr::vector<ArrayPatternAlias> abrupt_aliases_;
  std::pmr::map<abc::RegisterId, std::size_t> register_positions_;
  std::pmr::set<abc::RegisterId> retained_writes_;
  std::pmr::vector<abc::RegisterId> target_done_;
  std::vector<abc::RegisterId> normal_done_;
  std::optional<abc::RegisterId> initialized_undefined_;
  std::map<abc::RegisterId, analysis::PatternDefault> saved_literals_;
  std::optional<std::size_t> throwing_binding_;
  std::vector<std::size_t> binding_sites_;
  bool has_target_preparation_throw_ = false;
  std::optional<ArrayWriteFailure> active_write_failure_, exhausted_write_failure_;
  std::optional<RestPrelude> rest_prelude_;
  std::optional<ArrayRestStepProof> rest_proof_;
  Region outer_{}, scratch_{};
};

std::optional<std::size_t> InstructionAt(const abc::MethodBody& body, abc::CodeOffset pc) {
  const auto at = std::lower_bound(body.instructions.begin(), body.instructions.end(), pc,
      [](const auto& site, auto key) { return site.offset < key; });
  if (at == body.instructions.end() || at->offset != pc) return {};
  return static_cast<std::size_t>(at - body.instructions.begin());
}

bool AnyLive(std::span<const LiveWord> words) {
  return std::ranges::any_of(words, [](auto word) { return word != 0; });
}

// Solve independent register words over the shared replay topology. Keep
// the continuation and observable exceptional bits. Check mixed exits before
// reusing the instruction workspace for the next word. A null result
// means at least one removed write is observable outside the pattern.
std::optional<std::pmr::vector<LiveWord>> ReplayLiveness(const abc::MethodBody& body,
    std::pmr::vector<LiveWord>& abrupt_live,
    const abc::FrameLayout& frame, const ReplayTopology& topology,
    const PatternMatch& match, std::pmr::memory_resource& memory) {
  const auto& registers = match.registers;
  const auto count = body.instructions.size();
  const auto nodes = topology.Nodes();
  const auto incoming = topology.Predecessors();
  Require(!registers.empty());
  const auto words = (registers.size() - 1) / kLiveWordBits + 1;
  std::pmr::vector<LiveWord> result(words, 0, &memory);

  // Sorting physical slots makes each encoded range a single interval.
  // Preserve the original protocol order only at the output boundary.
  std::pmr::vector<std::size_t> sorted(&memory);
  sorted.reserve(registers.size());
  if (!match.register_positions.empty()) {
    for (const auto& [slot, index] : match.register_positions) sorted.push_back(index);
  } else {
    for (std::size_t r = 0; r < registers.size(); ++r) sorted.push_back(r);
    std::ranges::sort(sorted, {}, [&](auto index) { return registers[index]; });
  }
  const auto lower = [&](std::uint64_t slot) {
    const auto at = std::ranges::lower_bound(sorted, slot, {},
        [&](auto index) { return registers[index].value; });
    return static_cast<std::size_t>(at - sorted.begin());
  };
  const auto position = [&](abc::RegisterId slot) {
    const auto at = lower(slot.value);
    return at != sorted.size() && registers[sorted[at]] == slot ? at : sorted.size();
  };
  struct Event { std::size_t site; LiveWord mask; };
  struct Range { std::size_t site, first, end; };
  struct State { LiveWord live = 0, pending = 0; std::size_t write = 0; };
  std::pmr::vector<State> states(count, {}, &memory);
  std::pmr::vector<std::pmr::vector<Event>> reads(&memory), exits(&memory);
  reads.resize(words);
  exits.resize(words);
  std::pmr::vector<Range> ranges(&memory);
  std::pmr::vector<std::size_t> abrupt(&memory), work(&memory);
  for (const auto& difference : match.close_exit_differences) {
    Require(difference.instruction < count);
    const auto bit = position(difference.slot);
    Require(bit < sorted.size());
    exits[bit / kLiveWordBits].push_back({difference.instruction, LiveBit(bit)});
  }
  for (auto i = match.begin; i < match.end; ++i) {
    if (const auto target = nodes[i].raised;
        target && (*target < match.begin || *target >= match.end))
      abrupt.push_back(*target);
  }
  for (std::size_t i = 0; i < count; ++i) {
    const auto effects = analysis::LiftRegisterEffect(body.instructions[i].decoded, frame.registers);
    const auto* effect = std::get_if<analysis::RegisterEffect>(&effects);
    if (!effect) {
      ranges.push_back({i, 0, sorted.size()});
      continue;
    }
    for (std::size_t r = 0; r < effect->read_count; ++r) {
      if (const auto* reg = std::get_if<abc::RegisterId>(&effect->reads[r])) {
        const auto bit = position(*reg);
        if (bit < sorted.size()) reads[bit / kLiveWordBits].push_back({i, LiveBit(bit)});
      }
    }
    if (effect->range) {
      const auto start = std::uint64_t{effect->range->first.value};
      const auto first = lower(start), end = lower(start + effect->range->count);
      if (first != end) ranges.push_back({i, first, end});
    }
    if (effect->write) {
      if (const auto* reg = std::get_if<abc::RegisterId>(&*effect->write)) {
        const auto bit = position(*reg);
        if (bit < sorted.size()) states[i].write = bit + 1;
      }
    }
  }
  const auto offer = [&](std::size_t site, LiveWord bits) {
    auto& state = states[site];
    const auto added = bits & ~state.live;
    if (!added) return;
    if (!state.pending) work.push_back(site);
    state.pending |= added;
    state.live |= added;
  };
  for (std::size_t word = 0; word < words; ++word) {
    const auto begin = word * kLiveWordBits;
    const auto end = begin + std::min<std::size_t>(kLiveWordBits, sorted.size() - begin);
    if (reads[word].empty() && ranges.empty()) continue;
    for (auto& state : states) state.live = 0;
    for (const auto read : reads[word]) states[read.site].live |= read.mask;
    for (const auto range : ranges) {
      const auto left = std::max(begin, range.first), right = std::min(end, range.end);
      if (left >= right) continue;
      const LiveWord upper = right - begin == kLiveWordBits ? ~LiveWord{0} : LiveBit(right) - 1;
      states[range.site].live |= upper & ~(LiveBit(left) - 1);
    }
    // Fallthrough and forward branches are solved in one reverse sweep.
    // Only a change to an already visited predecessor needs queue space.
    const auto propagate = [&](std::size_t i, LiveWord bits, bool sweep) {
      for (auto link = nodes[i].predecessor; link; link = incoming[*link].previous) {
        const auto& edge = incoming[*link];
        const auto write = states[edge.source].write;
        // The exceptional edge observes the frame before a normal write.
        const bool kill = !edge.abrupt && write > begin && write <= end;
        const auto value = kill ? bits & ~LiveBit(write - 1) : bits;
        if (sweep && edge.source < i) states[edge.source].live |= value;
        else offer(edge.source, value);
      }
    };
    for (auto i = count; i-- > 0;)
      if (states[i].live) propagate(i, states[i].live, true);
    while (!work.empty()) {
      const auto i = work.back();
      work.pop_back();
      propagate(i, std::exchange(states[i].pending, LiveWord{0}), false);
    }
    for (const auto exit : exits[word])
      if (states[exit.site].live & exit.mask) return {};
    const auto normal = states[match.continuation.value_or(match.end)].live;
    LiveWord observed = 0;
    for (auto bit = begin; bit < end; ++bit) {
      const auto index = sorted[bit];
      if (index < match.abrupt_registers) observed |= LiveBit(bit);
      if (normal & LiveBit(bit)) result[index / kLiveWordBits] |= LiveBit(index);
    }
    if (observed && !abrupt.empty()) {
      LiveWord live = 0;
      for (const auto target : abrupt) live |= states[target].live;
      live &= observed;
      if (!live) continue;
      if (abrupt_live.empty()) abrupt_live.resize(words);
      for (auto bit = begin; bit < end; ++bit) {
        const auto index = sorted[bit];
        if (live & LiveBit(bit)) abrupt_live[index / kLiveWordBits] |= LiveBit(index);
      }
    }
  }
  return result;
}

// The semantic lifter replaces protocol anchors. Their original register
// effects do not survive, even when a scratch slot later holds a live scalar.
std::pmr::set<std::size_t> RetainedInstructions(const PatternMatch& match,
    std::pmr::memory_resource& memory) {
  std::pmr::set<std::size_t> retained(match.kept.begin(), match.kept.end(), &memory);
  retained.erase(match.begin);
  retained.erase(match.rest.value_or(match.close));
  for (const auto& step : match.steps) retained.erase(step.first);
  return retained;
}

// Retain the original non-redundant saves before their throwing Step. Other
// writes to the observed slots must be exact identities on all original
// incoming paths, including internal handler paths. A projected site is
// treated as erased for this check, even when its encoding survives.
bool RetainAbruptCopies(const abc::MethodBody& body, const abc::FrameLayout& frame,
    const ReplayTopology& topology, PatternMatch& match, std::span<const LiveWord> abrupt,
    std::pmr::memory_resource& memory) {
  if (!AnyLive(abrupt)) return true;
  std::pmr::set<abc::RegisterId> observed(&memory);
  for (std::size_t r = 0; r < match.abrupt_registers; ++r)
    if (abrupt[r / kLiveWordBits] & LiveBit(r)) observed.insert(match.registers[r]);
  const auto retained = RetainedInstructions(match, memory);

  std::pmr::map<std::size_t, const StepPrefixCopy*> prefix(&memory);
  for (const auto& copy : match.step_prefix_copies)
    prefix.emplace(match.result_copies[copy.copy].instruction, &copy);
  std::pmr::vector<const StepPrefixCopy*> saves(&memory);
  std::pmr::vector<ReplayTopology::Equality> equalities(&memory);
  for (auto i = match.begin; i < match.end; ++i) {
    if (retained.contains(i)) continue;
    const auto& site = body.instructions[i];
    const auto lifted = analysis::LiftRegisterEffect(site.decoded, frame.registers);
    const auto* effect = std::get_if<analysis::RegisterEffect>(&lifted);
    if (!effect) return false;
    const auto* target = effect->write ? std::get_if<abc::RegisterId>(&*effect->write) : nullptr;
    if (!target || !observed.contains(*target)) continue;
    if (const auto found = prefix.find(i); found != prefix.end()) {
      saves.push_back(found->second);
      continue;
    }
    const auto scalar = analysis::LiftScalarInstruction(site.decoded, frame.registers);
    const auto* assignment = std::get_if<analysis::ScalarAssignment>(&scalar);
    const auto* value = assignment ? std::get_if<analysis::ScalarValue>(&assignment->expression) : nullptr;
    const auto* source = value ? std::get_if<abc::RegisterId>(value) : nullptr;
    const auto* destination = assignment ? std::get_if<abc::RegisterId>(&assignment->destination) : nullptr;
    if (!source || !destination || *destination != *target ||
        assignment->completion != analysis::CompletionEffect::kNormal) return false;
    equalities.push_back({i, *target, *source});
  }
  if (!topology.SameEntryValues(equalities)) return false;

  std::pmr::vector<std::size_t> anchors(match.steps.size(), 0, &memory);
  for (const auto* save : saves) anchors[save->step] = std::max(anchors[save->step], save->anchor);
  std::pmr::map<std::size_t, std::size_t> replacements(&memory);
  for (std::size_t i = 0; i < anchors.size(); ++i) {
    if (!anchors[i]) continue;
    if (retained.contains(anchors[i])) return false;
    replacements.emplace(match.steps[i].first, anchors[i]);
  }
  for (auto& i : match.kept) {
    if (const auto found = replacements.find(i); found != replacements.end()) i = found->second;
  }
  for (std::size_t i = 0; i < anchors.size(); ++i)
    if (anchors[i]) match.steps[i].first = anchors[i];
  for (const auto* save : saves) KeepResultCopies(match, save->copy);
  return true;
}

// Each candidate has the same proved value on every normal completion.
// Keep its original definition and dependencies only when live at the exit.
void RetainLiveResultCopies(PatternMatch& match, std::span<LiveWord> remaining) {
  if (!AnyLive(remaining) || match.live_result_candidates.empty()) return;
  for (const auto& [binding, copies] : match.live_result_candidates) {
    const auto slot = match.RegisterIndex(binding);
    auto& word = remaining[slot / kLiveWordBits];
    const auto bit = LiveBit(slot);
    if (!(word & bit)) continue;
    KeepResultCopies(match, copies.first);
    word &= ~bit;
  }
}

void RetainCloseNumbers(const abc::MethodBody& body, const abc::FrameLayout& frame,
                        PatternMatch& match, std::span<LiveWord> remaining) {
  const auto& numbers = match.close_numbers;
  bool needed = false;
  for (const auto slot : numbers.outputs) {
    const auto bit = match.RegisterIndex(slot);
    needed |= (remaining[bit / kLiveWordBits] & LiveBit(bit)) != 0;
  }
  if (!needed) return;
  // Keep the original instructions and PC mapping. If the previous anchor
  // loads a retained number, use the first discarded site after this prefix.
  // The native Close still needs the original iterator at that boundary.
  auto anchor = match.close;
  if (!match.rest) {
    for (const auto site : numbers.instructions) {
      if (site != anchor) break;
      const auto lifted = analysis::LiftRegisterEffect(body.instructions[site].decoded, frame.registers);
      const auto* effect = std::get_if<analysis::RegisterEffect>(&lifted);
      Require(effect != nullptr);
      if (effect->write) {
        const auto* slot = std::get_if<abc::RegisterId>(&*effect->write);
        Require(!slot || *slot != match.iterator);
      }
      ++anchor;
    }
    Require(anchor < match.end && !body.instructions[anchor].branch_target &&
        abc::GetControlTransfer(body.instructions[anchor].decoded.opcode) == abc::ControlTransfer::kFallthrough);
    if (anchor != match.close) {
      // The old anchor is retained below as a numeric instruction.
      const auto original = std::ranges::find(match.kept, match.close);
      Require(original != match.kept.end());
      *original = anchor;
      match.close = anchor;
    }
  }
  match.kept.insert(match.kept.end(), numbers.instructions.begin(), numbers.instructions.end());
  for (const auto slot : numbers.outputs) {
    const auto bit = match.RegisterIndex(slot);
    remaining[bit / kLiveWordBits] &= ~LiveBit(bit);
  }
}

// Keep an independent setup write at its original position when the register
// is live outside the pattern. A checked save and reload preserve the element
// across the accumulator use by the setup write.
void RestoreLiveScalarSeeds(const abc::MethodBody& body, const abc::FrameLayout& frame,
    PatternMatch& match, std::span<LiveWord> remaining, ReplayTopology& topology) {
  if (!AnyLive(remaining) || match.scalar_seeds.empty()) return;
  // A surviving operation must not see the setup write in place of a
  // different version that existed only in the original protocol.
  struct RegisterRange { std::uint64_t first, end; };
  std::pmr::vector<RegisterRange> accesses(match.scalar_seeds.get_allocator().resource());
  const auto add = [&](abc::RegisterId first, std::uint32_t count) {
    accesses.push_back({first.value, static_cast<std::uint64_t>(first.value) + count});
  };
  const auto add_slot = [&](const auto& slot) {
    if (const auto* reg = std::get_if<abc::RegisterId>(&slot)) add(*reg, 1);
  };
  // Normalized steps read the iterator and write acc. Close reads only
  // the iterator. Keep these effects separate from unmodified instructions.
  const auto retained = RetainedInstructions(match, *match.scalar_seeds.get_allocator().resource());
  add(match.iterator, 1);
  for (const auto& seed : match.scalar_seeds)
    if (seed.result_transport) add(seed.result_transport->slot, 1);
  for (const auto at : retained) {
    const auto lifted = analysis::LiftRegisterEffect(body.instructions[at].decoded, frame.registers);
    const auto* effect = std::get_if<analysis::RegisterEffect>(&lifted);
    if (!effect) return;
    for (const auto& read : std::span(effect->reads).first(effect->read_count)) add_slot(read);
    if (effect->range) add(effect->range->first, effect->range->count);
    if (effect->write) add_slot(*effect->write);
  }
  std::ranges::sort(accesses, {}, &RegisterRange::first);
  std::ranges::sort(match.kept);
  const auto kept_count = match.kept.size();
  std::pmr::vector<std::size_t> accumulator_uses(match.scalar_seeds.get_allocator().resource());
  for (const auto at : match.kept) {
    const auto& decoded = body.instructions[at].decoded;
    const bool uses_accumulator = retained.contains(at)
        ? decoded.accumulator_read || decoded.accumulator_write
        : match.rest || at != match.close;
    if (uses_accumulator) accumulator_uses.push_back(at);
  }
  std::ranges::sort(match.scalar_seeds, [](const auto& a, const auto& b) {
    return a.slot != b.slot ? a.slot < b.slot : a.store > b.store;
  });
  std::optional<abc::RegisterId> previous;
  auto access = accesses.begin();
  std::uint64_t accessed_end = 0;
  for (const auto& seed : match.scalar_seeds) {
    if (previous == seed.slot) continue;
    previous = seed.slot;
    if (!seed.result_transport && !seed.accumulator_end) continue;
    const auto slot = match.RegisterIndex(seed.slot);
    auto& live = remaining[slot / kLiveWordBits];
    if (!(live & LiveBit(slot))) continue;
    while (access != accesses.end() && access->first <= seed.slot.value) {
      accessed_end = std::max(accessed_end, access++->end);
    }
    if (seed.slot.value < accessed_end) continue;
    const auto kept = std::span(match.kept).first(kept_count);
    if (seed.result_transport) {
      const auto next = std::ranges::upper_bound(kept, seed.result_transport->save);
      if (next != kept.end() && *next < seed.result_transport->reload) continue;
    } else {
      // The selected result is already in storage. No surviving operation
      // may consume the old accumulator or replace the literal before Store.
      const auto next = std::ranges::lower_bound(accumulator_uses, seed.load);
      if (next != accumulator_uses.end() && *next < *seed.accumulator_end) continue;
    }
    if (!topology.IntegerAt(match.continuation.value_or(match.end), seed.slot, seed.value)) continue;
    if (seed.result_transport)
      match.kept.insert(match.kept.end(), {seed.result_transport->save, seed.result_transport->reload});
    match.kept.insert(match.kept.end(), {seed.load, seed.store});
    live &= ~LiveBit(slot);
  }
}
}  // namespace

std::variant<NoArrayPatternFold, ArrayPatternBody, abc::MetadataError> NormalizeArrayPatterns(
    const abc::MethodBody& body, std::span<const abc::CodeOffset> pcs,
    const abc::FrameLayout& frame, const GeneratorNames& names,
    std::optional<ArrayRestStoreGap>* store_gap, RestClosePolicy rest_close) {
  try {
    ArrayPatternBody result;
    ReplayContext replay;
    ArrayPatternRegions regions(body);
    std::vector<PatternMatch> matches;
    std::vector<bool> folded_regions(body.tries.size());
    std::size_t remaining = body.instructions.size();
    for (ArrayPatternFlow edges(body, &replay.memory); remaining;) {
      const auto i = --remaining;
      const auto opcode = body.instructions[i].decoded.opcode;
      if (opcode != Opcode::kGETITERATOR_IMM8 && opcode != Opcode::kGETITERATOR_IMM16) continue;
      try {
        bool checked_replay = false;
        auto match = [&] {
          try { return PatternParser(body, i, frame, names, regions).Parse(); }
          catch (const Mismatch&) {
            checked_replay = true;
            return PatternParser(body, i, frame, names, regions, &replay).Parse();
          }
        }();
        // A separately reachable arm may lie between the close and its
        // verified continuation. Preserve the arm and recheck all incoming
        // edges against the shorter fold, including edges from that arm.
        if (const auto entry = edges.ExternalEntry(match.begin, match.end)) {
          const auto boundary = InstructionAt(body, *entry);
          if (!match.bypass || !boundary || *boundary < match.bypass->required_end ||
              *boundary <= match.bypass->jump || edges.ExternalEntry(match.begin, *boundary)) continue;
          // The original close interval may span another entry's try and
          // handler. Preserve that pair in the retained arm. A pair split
          // across the new boundary still prevents the fold.
          std::erase_if(match.regions, [&](std::size_t r) {
            const auto& region = body.tries[r];
            const auto handler = body.handlers[region.first_handler].offset;
            if (region.offset >= *entry && handler >= *entry) return true;
            Require(std::uint64_t{region.offset.value} + region.length <= entry->value && handler < *entry);
            return false;
          });
          match.continuation = match.end;
          match.end = *boundary;
          match.redirect = match.bypass->jump;
          match.kept.push_back(*match.redirect);
        }
        const auto begin = body.instructions[match.begin].offset, end = body.instructions[match.end].offset;
        auto contained = replay.bindings.begin();
        for (const auto child : match.children) {
          Require(contained != replay.bindings.end() && contained->first == child);
          ++contained;
        }
        Require(contained == replay.bindings.end() || contained->first >= match.end);
        if (!regions.Closed(begin, end, match.regions, folded_regions)) continue;
        // Removed register writes must be dead at the pattern's exits.
        std::span<const LiveWord> ordinary;
        LiveWord first_word = 0;
        std::pmr::vector<LiveWord> replay_exit(&replay.memory), abrupt_live(&replay.memory);
        if (checked_replay) {
          const auto& topology = replay.Flow(body, frame, names.header.profile);
          auto exits = ReplayLiveness(body, abrupt_live, frame, topology, match, replay.memory);
          if (!exits || (!abrupt_live.empty() &&
              !RetainAbruptCopies(body, frame, topology, match, abrupt_live, replay.memory))) continue;
          replay_exit = std::move(*exits);
        } else {
          ordinary = edges.Live(match.registers);
          first_word = ordinary[match.continuation.value_or(match.end)];
        }
        auto remaining_live = checked_replay ? std::span(replay_exit) : std::span(&first_word, 1);
        if (checked_replay) {
          for (std::size_t r = 0; r < match.registers.size(); ++r) {
            const auto reg = match.registers[r];
            if (!match.normal_writes.contains(reg) || match.normal_bindings.contains(reg) ||
                (!abrupt_live.empty() && (abrupt_live[r / kLiveWordBits] & LiveBit(r))))
              remaining_live[r / kLiveWordBits] &= ~LiveBit(r);
          }
        }
        RetainLiveResultCopies(match, remaining_live);
        if (AnyLive(remaining_live)) RetainCloseNumbers(body, frame, match, remaining_live);
        if (checked_replay && AnyLive(remaining_live) && !match.scalar_seeds.empty())
          RestoreLiveScalarSeeds(body, frame, match, remaining_live,
              replay.Flow(body, frame, names.header.profile));
        if (AnyLive(remaining_live)) continue;
        const bool mixed_exit = !checked_replay && std::any_of(match.close_exit_differences.begin(), match.close_exit_differences.end(),
            [&](const auto& difference) {
              Require(difference.instruction < body.instructions.size());
              const auto bit = match.RegisterIndex(difference.slot);
              return (ordinary[difference.instruction] & LiveBit(bit)) != 0;
            });
        if (mixed_exit) continue;
        bool dead = true;
        for (const auto r : regions.Enclosing()) {
          if (checked_replay || !dead) break;
          const auto& region = body.tries[r];
          for (std::uint32_t h = 0; h < region.handler_count && region.first_handler + h < body.handlers.size(); ++h) {
            const auto handler = body.handlers[region.first_handler + h].offset;
            if (const auto at = InstructionAt(body, handler); at && ordinary[*at] != 0) dead = false;
          }
        }
        if (!dead) continue;
        if (match.rest_store_in_step && rest_close == RestClosePolicy::kExact) {
          // The verified Step handler propagates the Set error without close.
          // The current strict-rest surface writes inside a native for-of,
          // which would close on the same error. Preserve the original body.
          const auto original = [&](std::size_t site) {
            return pcs.empty() ? body.instructions[site].offset : pcs[site];
          };
          if (store_gap && !*store_gap)
            store_gap->emplace(ArrayRestStoreGap{original(match.begin), original(*match.rest_store_in_step), original(match.end)});
          continue;
        }
        replay.Publish(body, frame, names.header.profile, match);
        // All other replay checks apply unchanged. Only a published fold
        // may transfer the exceptional Set/IteratorClose difference.
        result.approximate_rest_close |= match.rest_store_in_step.has_value();
        for (const auto r : match.regions) folded_regions[r] = true;
        // The rewrite retains instruction indices. Neither slot index is used after replay.
        match.normal_writes.clear();
        match.register_positions.clear();
        matches.push_back(std::move(match));
      } catch (const Mismatch&) {}
    }
    if (matches.empty()) return NoArrayPatternFold{};
    result.folds.reserve(matches.size());
    std::vector<bool> drop(body.instructions.size()), consumed(body.tries.size());
    std::map<std::size_t, abc::CodeOffset> redirects;
    for (const auto& match : std::views::reverse(matches)) {
      if (match.redirect) redirects.emplace(*match.redirect, body.instructions[*match.continuation].offset);
      if (replay.bindings.contains(match.begin)) {
        result.folds.push_back({body.instructions[match.begin].offset,
                               body.instructions[match.end].offset});
        for (std::size_t k = match.begin; k < match.end; ++k) drop[k] = true;
      }
      for (const auto k : match.kept) drop[k] = false;
      for (const auto r : match.regions) consumed[r] = true;
      const auto add_site = [&](std::size_t index, analysis::PatternAction action,
                                std::optional<analysis::PatternDefault> fallback = {}) {
        const auto& anchor = body.instructions[index];
        result.sites.push_back({anchor.offset, action, match.iterator, anchor.decoded.opcode, fallback});
      };
      add_site(match.begin, analysis::PatternAction::kAcquire);
      for (const auto& step : match.steps)
        add_site(step.first, analysis::PatternAction::kStep, step.fallback);
      if (match.rest) add_site(*match.rest, analysis::PatternAction::kCollectRest);
      else add_site(match.close, analysis::PatternAction::kClose);
    }
    // Rebase kept instructions to contiguous offsets. Every surviving branch
    // target, region boundary and handler must name a kept instruction (or the
    // body end); a dropped target means the fold was not closed.
    std::vector<std::uint32_t> rebased(body.instructions.size() + 1);
    std::uint32_t next = 0;
    for (std::size_t k = 0; k < body.instructions.size(); ++k) {
      rebased[k] = next;
      if (!drop[k]) next += body.instructions[k].decoded.size;
    }
    rebased[body.instructions.size()] = next;
    const auto map = [&](abc::CodeOffset pc) -> abc::CodeOffset {
      if (!body.instructions.empty()) {
        const auto& last = body.instructions.back();
        if (pc.value == last.offset.value + last.decoded.size) return {next};
      }
      const auto at = std::lower_bound(body.instructions.begin(), body.instructions.end(), pc,
          [](const auto& site, abc::CodeOffset wanted) { return site.offset.value < wanted.value; });
      if (at == body.instructions.end() || at->offset != pc) throw abc::MetadataError::kRead;
      const auto k = static_cast<std::size_t>(at - body.instructions.begin());
      if (drop[k]) throw abc::MetadataError::kRead;
      return {rebased[k]};
    };
    for (std::size_t k = 0; k < body.instructions.size(); ++k) {
      if (drop[k]) continue;
      auto site = body.instructions[k];
      site.offset = {rebased[k]};
      if (site.branch_target) {
        const auto redirect = redirects.find(k);
        site.branch_target = map(redirect == redirects.end() ? *site.branch_target : redirect->second);
        site.decoded.branch_delta = static_cast<std::int64_t>(site.branch_target->value) - site.offset.value;
      }
      result.body.instructions.push_back(site);
      result.source_pcs.push_back(pcs.empty() ? body.instructions[k].offset : pcs[k]);
    }
    for (std::size_t r = 0; r < body.tries.size(); ++r) {
      if (consumed[r]) continue;
      auto region = body.tries[r];
      const auto first_pc = map(region.offset);
      const auto last_pc = map({region.offset.value + region.length});
      const auto first = static_cast<std::uint32_t>(result.body.handlers.size());
      for (std::uint32_t h = 0; h < region.handler_count; ++h) {
        auto handler = body.handlers.at(region.first_handler + h);
        handler.offset = map(handler.offset);
        result.body.handlers.push_back(handler);
      }
      region.offset = first_pc; region.length = last_pc.value - first_pc.value;
      region.first_handler = first;
      result.body.tries.push_back(region);
    }
    for (auto& site : result.sites) site.pc = map(site.pc);
    std::sort(result.sites.begin(), result.sites.end(),
        [](const auto& a, const auto& b) { return a.pc.value < b.pc.value; });
    return result;
  } catch (abc::MetadataError error) { return error;
  } catch (const std::bad_alloc&) { return abc::MetadataError::kResourceLimit;
  } catch (const std::length_error&) { return abc::MetadataError::kResourceLimit;
  } catch (const std::out_of_range&) { return abc::MetadataError::kRead; }
}
}  // namespace abcd::source

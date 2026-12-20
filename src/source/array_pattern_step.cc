// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include "array_pattern_step.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>

#include "abcd/abc/control_transfer.h"
#include "abcd/abc/string_entity.h"
#include "method_timing.h"

namespace abcd::source {
namespace {
using namespace analysis;
struct Unproved {};
void Require(bool condition) { if (!condition) throw Unproved{}; }

enum class Kind : std::uint8_t {
  kExternal, kUnknown, kIterator, kNext, kResult, kUndefined, kFalse, kTrue,
  kFalsyDone, kTruthyDone, kElement, kException, kCollector, kIndex, kNextIndex, kOne, kOtherInteger,
  kLiteral, kComputed
};
struct Value {
  Kind kind;
  abc::RegisterId origin{};
  std::optional<PatternDefault> literal = {};
  bool operator==(const Value&) const = default;
  bool operator==(Kind other) const { return kind == other; }
};
std::optional<PatternDefault> DefaultValue(const Value& value) {
  if (value == Kind::kFalse) return SpecialValue::kFalse;
  if (value == Kind::kTrue) return SpecialValue::kTrue;
  return value.literal;
}
enum class Event : std::uint8_t { kNext, kObject, kDone, kValue, kStore, kEnd };
constexpr std::array kEvents{Event::kNext, Event::kObject, Event::kDone, Event::kValue, Event::kStore, Event::kEnd};

struct Scenario {
  bool already_done, finishes;
  std::optional<Event> fails;
  bool undefined_element = false;
};

bool Truth(Value value) {
  switch (value.kind) {
    case Kind::kUndefined: case Kind::kFalse: case Kind::kFalsyDone:
      return false;
    case Kind::kTrue: case Kind::kTruthyDone:
      return true;
    default: throw Unproved{};
  }
}

class StepReplay {
 public:
  StepReplay(const abc::MethodBody& body, const abc::FrameLayout& frame,
      const GeneratorNames& names, const ExceptionDispatch& dispatch,
      ArrayStepInput input, std::optional<ArrayRestStepInput> rest = {})
      : body_(body), frame_(frame), names_(names), dispatch_(dispatch),
        input_(input), rest_(rest), slots_(&memory_), seen_(&memory_),
        names_cache_(&memory_), writes_(&memory_), exhausted_(&memory_) {}

  ArrayStepProof Prove() {
    Require(!rest_);
    return ProveSteps();
  }

  ArrayRestStepProof ProveRest() {
    Require(rest_ && rest_->array.value < frame_.locals);
    auto proof = ProveSteps();
    if (store_in_step_) return {std::move(proof), ArrayRestStoreStepThrow{*store_in_step_}, result_binding_};
    // The write alone may run user code after a successful step. A throw
    // from this operation closes the still-unexhausted iterator.
    Replay({false, false, Event::kStore});
    std::optional<ArrayWriteFailure> failure;
    RecordWriteFailure(failure, false);
    // A slot changed in any earlier iteration cannot inherit an incoming
    // frame alias. The common exit-liveness check still sees that write.
    std::erase_if(failure->aliases, [&](const auto& alias) { return writes_.contains(alias.origin); });
    ArrayRestStepProof result{std::move(proof), std::move(*failure), result_binding_};
    result.step.removed_writes.assign(writes_.begin(), writes_.end());
    return result;
  }

 private:
  ArrayStepProof ProveSteps() {
    // Partition a yielded value only when the route observes whether it is
    // undefined. An exhausted iteration has the same value, but no value read.
    auto& proof = proof_;
    if (input_.retain_default) proof.selection.emplace();
    Replay({false, false, {}});
    // Allocation may reuse the incoming done register for the element.
    // Intersect exact completion flags across all reachable normal outcomes.
    for (const auto& [reg, state] : slots_) {
      if (reg.value < frame_.locals && (state.value == Kind::kFalse || state.value == Kind::kFalsyDone))
        proof.normal_done.push_back(reg);
    }
    const bool throwing_binding = input_.throwing_binding || !input_.member_inputs.empty();
    if (throwing_binding) RecordWriteFailure(proof.active_write_failure, false);
    const auto parameter = parameter_write_;
    bool accumulator_value = acc_ == Kind::kElement;
    std::optional<Value> absent_acc;
    struct BindingSites {
      std::optional<std::size_t> success;
      std::optional<std::size_t> alternate;
      std::optional<Value> absent;
    };
    const auto agree = [&](std::optional<Value>& previous, Value observed) {
      if (observed == Kind::kExternal && input_.saved_literal && undefined_partition_) {
        if (const auto value = input_.saved_literal(observed.origin)) observed = {Kind::kLiteral, {}, *value};
      }
      if (proof_.selection) return observed == Kind::kComputed;
      if (observed != Kind::kUndefined && (rest_ || !undefined_partition_ || !DefaultValue(observed)))
        return false;
      if (previous) return *previous == observed;
      previous = observed;
      return true;
    };
    std::pmr::map<abc::RegisterId, BindingSites> bindings(&memory_);
    std::pmr::vector<ArrayStepResultCopy> copies(&memory_);
    for (const auto& [reg, state] : slots_) {
      if (!rest_ && state.written && state.value.literal)
        proof.saved_literals.push_back({reg, *state.value.literal});
      if (state.value != Kind::kElement) continue;
      bindings.emplace(reg, BindingSites{state.copy_source ? std::nullopt : state.store, {}, {}});
      if (state.store && reg.value < frame_.locals)
        copies.push_back({*state.store, reg, state.copy_source});
    }
    for (const Scenario done : {Scenario{false, true, {}}, Scenario{true, true, {}}, Scenario{false, false, {}, true}}) {
      if (done.undefined_element && !undefined_partition_) continue;
      if (done.already_done && input_.initially_active) continue;
      Replay(done);
      std::erase_if(proof.normal_done, [&](auto reg) {
        const auto value = Read(reg);
        return done.finishes ? value != Kind::kTrue && value != Kind::kTruthyDone :
            value != Kind::kFalse && value != Kind::kFalsyDone;
      });
      std::erase_if(proof.saved_literals, [&](const auto& saved) {
        return Read(saved.slot).literal != saved.value;
      });
      if (throwing_binding) RecordWriteFailure(
          done.finishes ? proof.exhausted_write_failure : proof.active_write_failure, done.finishes);
      Require(!parameter_write_ || parameter_write_ == parameter);
      accumulator_value = accumulator_value && agree(absent_acc, acc_);
      if (rest_ && !done.undefined_element) {
        // Both exhaustion routes must deliver the array to the same
        // original binding. The collector can otherwise stay in its slot.
        const auto binding = [&]() -> std::optional<ArrayRestBinding> {
          // A temporary register may carry the collector to a lexical store.
          // The lexical effect must survive. Exit liveness checks that the
          // removed register transports have no independent observer.
          if (lexical_result_) return lexical_result_;
          std::optional<ArrayRestBinding> found;
          for (const auto& [reg, slot] : slots_) {
            if (reg == rest_->array || slot.value != Kind::kCollector || !slot.store || slot.copy_source) continue;
            Require(!found);
            found = ArrayRestBinding{*slot.store, reg};
          }
          return found;
        }();
        if (done.already_done) Require(result_binding_ == binding);
        else result_binding_ = binding;
      }
      for (auto binding = bindings.begin(); binding != bindings.end();) {
        auto& [reg, sites] = *binding;
        if (!agree(sites.absent, Read(reg))) {
          binding = bindings.erase(binding);
          continue;
        }
        if (!sites.success && !sites.alternate) {
          const auto at = slots_.find(reg);
          if (at != slots_.end() && !at->second.copy_source) sites.alternate = at->second.store;
        }
        ++binding;
      }
    }
    // A certified Step publishes one result. Any raw or different result
    // left in a register must pass the enclosing exit-liveness check.
    const auto merge_default = [&](const Value& value) {
      if (const auto fallback = DefaultValue(value)) {
        Require(!proof.fallback || *proof.fallback == *fallback);
        proof.fallback = fallback;
      }
    };
    if (proof_.selection) {
      // The original arm remains in the value graph. Computed means
      // "defined by that arm", never a constant shared between outcomes.
      // An unused element can still run a throwing default. Keep the
      // original guard and arm, without publishing a fictitious result.
      Require(guard_ && undefined_partition_ &&
              (!bindings.empty() || accumulator_value || (!throwing_binding && !parameter)));
      for (const auto& [reg, sites] : bindings) proof.selection->outputs.push_back(reg);
      for (const auto& saved : proof.saved_literals) {
        const auto found = prefix_.find(saved.slot);
        if (found != prefix_.end() && found->second.literal == saved.value)
          proof.selection->outputs.push_back(saved.slot);
      }
      auto& sites = proof.selection->sites;
      for (auto i = *guard_; i < input_.end; ++i) sites.push_back(i);
      // Only language throws require a close snapshot. A pure initializer
      // still owns a fresh value on each missing-element path.
      if (!proof.selection->throwing.empty() || throwing_binding)
        Require(proof.active_write_failure && proof.exhausted_write_failure);
    } else {
      if (accumulator_value) merge_default(*absent_acc);
      for (const auto& [reg, sites] : bindings) merge_default(*sites.absent);
    }
    if (proof.fallback) {
      accumulator_value = accumulator_value && DefaultValue(*absent_acc) == proof.fallback;
      std::erase_if(bindings, [&](const auto& binding) {
        return DefaultValue(*binding.second.absent) != proof.fallback;
      });
    }
    Require(!proof.normal_done.empty());
    proof.normal_writes.assign(writes_.begin(), writes_.end());
    std::pmr::vector<ArrayPatternAlias> abrupt_aliases(&memory_);
    const auto record_abrupt = [&](Event event) {
      Replay({false, false, event});
      if (event == Event::kNext) {
        for (const auto& [reg, state] : slots_) {
          if (state.value == Kind::kTrue) exhausted_.insert(reg);
          if (state.value == Kind::kExternal && state.value.origin != reg)
            abrupt_aliases.push_back({reg, state.value.origin});
        }
      } else {
        std::erase_if(exhausted_, [&](auto reg) { return Read(reg) != Kind::kTrue; });
        std::erase_if(abrupt_aliases, [&](const auto& alias) {
          return Read(alias.slot) != Value{Kind::kExternal, alias.origin};
        });
      }
    };
    for (const auto event : {Event::kNext, Event::kObject, Event::kDone, Event::kValue}) record_abrupt(event);
    if (store_in_step_) record_abrupt(Event::kStore);
    if (rest_) std::erase_if(abrupt_aliases, [&](const auto& alias) { return writes_.contains(alias.origin); });
    proof.accumulator_value = accumulator_value;
    std::optional<abc::RegisterId> root;
    const auto formal = parameter ? bindings.find(*parameter) : bindings.end();
    if (formal != bindings.end()) {
      // A formal slot is a binding only when every successful path leaves
      // the selected value there. Its prior uses as scratch still reach
      // the enclosing normal and exceptional exit-liveness proof.
      Require(formal->second.success.has_value());
      proof.binding = formal->second.success;
      root = formal->first;
    } else {
      for (const auto& [reg, sites] : bindings) {
        if (!sites.success) continue;
        if (root) { root.reset(); proof.binding.reset(); break; }
        root = reg;
        proof.binding = sites.success;
      }
    }
    // A default can be selected into a copy while the original store still
    // holds the raw element. Retain the store only as transport to a proven
    // destination. Its own value is checked separately at every exit.
    std::erase_if(copies, [&](const auto& copy) {
      return copy.target == root || (rest_ && (!copy.source || !bindings.contains(copy.target)));
    });
    for (auto& copy : copies) copy.temporary = !bindings.contains(copy.target);
    if (!rest_) {
      // A continuation may materialize the same result on different arms. A
      // local accumulator store is reusable only after all routes agree on
      // its destination's final value. Liveness decides which stores survive.
      for (const auto& [reg, sites] : bindings) {
        if (sites.alternate && reg != root && reg.value < frame_.locals)
          copies.push_back({*sites.alternate, reg, {}});
      }
    }
    if (!copies.empty()) {
      std::ranges::sort(copies, {}, &ArrayStepResultCopy::instruction);
      std::pmr::set<abc::RegisterId> bound(&memory_);
      proof.result_copies.reserve(copies.size());
      for (const auto& copy : copies) {
        if (root && *proof.binding < copy.instruction) bound.insert(*root);
        if (copy.source && !bound.contains(*copy.source)) continue;
        bound.insert(copy.target);
        proof.result_copies.push_back(copy);
      }
    }
    proof.removed_writes.assign(writes_.begin(), writes_.end());
    proof.exhausted_on_throw.assign(exhausted_.begin(), exhausted_.end());
    proof.abrupt_aliases.assign(abrupt_aliases.begin(), abrupt_aliases.end());
    return std::move(proof_);
  }

  void RecordWriteFailure(std::optional<ArrayWriteFailure>& facts, bool exhausted) {
    for (const auto reg : input_.member_inputs) Require(Read(reg) == Incoming(reg));
    const auto done = [&](Value value) {
      return exhausted ? value == Kind::kTrue || value == Kind::kTruthyDone :
          value == Kind::kFalse || value == Kind::kFalsyDone;
    };
    if (facts) {
      std::erase_if(facts->done_slots, [&](auto reg) { return !done(Read(reg)); });
      std::erase_if(facts->iterator_slots, [&](auto reg) { return Read(reg) != Kind::kIterator; });
      std::erase_if(facts->aliases, [&](const auto& alias) {
        return Read(alias.slot) != Value{Kind::kExternal, alias.origin};
      });
      return;
    }
    facts.emplace();
    for (const auto& [reg, state] : slots_) {
      if (done(state.value)) facts->done_slots.push_back(reg);
      if (reg != input_.iterator && state.value == Kind::kIterator) facts->iterator_slots.push_back(reg);
      if (state.value == Kind::kExternal && state.value.origin != reg)
        facts->aliases.push_back({reg, state.value.origin});
    }
  }

  struct Slot {
    Value value;
    std::optional<std::size_t> store;
    bool written = false;
    std::optional<abc::RegisterId> copy_source = {};
  };

  Value Incoming(abc::RegisterId reg) const {
    // A preheader equality need not survive the collector's backedge.
    // Inside a rest cycle, retain exact copies of its own incoming slots.
    return {Kind::kExternal, rest_ ? reg : input_.aliases.Origin(reg)};
  }
  void RecordWrites() {
    // Only an exact external version can discharge a discarded write.
    // Matching protocol kinds alone do not prove identity.

    for (const auto& [reg, slot] : slots_) {
      if (!slot.written) continue;
      if (slot.value.kind == Kind::kExternal) {
        if (slot.value == Incoming(reg)) continue;
        if (input_.same_entry && input_.same_entry(reg, slot.value.origin)) continue;
      }
      writes_.insert(reg);
    }
  }
  Value Read(abc::RegisterId reg) const {
    const auto found = slots_.find(reg);
    return found == slots_.end() ? Incoming(reg) : found->second.value;
  }
  Value Read(ScalarSlot slot) const {
    if (const auto* reg = std::get_if<abc::RegisterId>(&slot)) return Read(*reg);
    return acc_;
  }
  Value RefineIndex(Value value) const {
    if (rest_index_ && value == Kind::kExternal && value.origin == *rest_index_)
      return {Kind::kIndex};
    return value;
  }
  Value Read(ScalarValue value, bool after_step = false) const {
    if (const auto* reg = std::get_if<abc::RegisterId>(&value)) return RefineIndex(Read(*reg));
    if (std::holds_alternative<Accumulator>(value)) return RefineIndex(acc_);
    if (const auto* literal = std::get_if<IntegerLiteral>(&value)) {
      if (after_step) return {Kind::kLiteral, {}, *literal};
      return {literal->value == 1 ? Kind::kOne : Kind::kOtherInteger};
    }
    if (const auto* literal = std::get_if<Float64Bits>(&value); after_step && literal)
      return {Kind::kLiteral, {}, *literal};
    const auto* special = std::get_if<SpecialValue>(&value);
    Require(special);
    switch (*special) {
      case SpecialValue::kUndefined: return {Kind::kUndefined};
      case SpecialValue::kTrue: return {Kind::kTrue};
      case SpecialValue::kFalse: return {Kind::kFalse};
      case SpecialValue::kNull: case SpecialValue::kNaN: case SpecialValue::kInfinity:
        Require(after_step);
        return {Kind::kLiteral, {}, *special};
    }
    throw Unproved{};
  }
  Value Unary(const UnaryExpression& expression) const {
    const auto value = Read(expression.input);
    if (expression.op == UnaryOperator::kToBoolean || expression.op == UnaryOperator::kLogicalNot)
      return {Truth(value) == (expression.op == UnaryOperator::kToBoolean) ? Kind::kTrue : Kind::kFalse};
    // JEQZ/JNEZ use the VM boolean-or-number predicate. A merely truthy or
    // falsy user-provided `done` is only valid after explicit ToBoolean.
    Require(value == Kind::kTrue || value == Kind::kFalse);
    Require(expression.op == UnaryOperator::kFalseOrZero || expression.op == UnaryOperator::kTrueOrNonzeroNumber);
    return {(value == Kind::kTrue) == (expression.op == UnaryOperator::kTrueOrNonzeroNumber) ? Kind::kTrue : Kind::kFalse};
  }
  Value Binary(const BinaryExpression& expression, bool pure, bool may_increment) {
    const auto left = Read(expression.left);
    const auto right = Read(expression.right);
    if (pure && (expression.op == BinaryOperator::kStrictEqual || expression.op == BinaryOperator::kStrictNotEqual)) {
      Require(left == Kind::kUndefined || right == Kind::kUndefined);
      const auto compared = left == Kind::kUndefined ? right : left;
      Require(compared == Kind::kElement || compared == Kind::kUndefined);
      if (compared == Kind::kElement) undefined_partition_ = true;
      const bool equal = compared == Kind::kUndefined;
      return {equal == (expression.op == BinaryOperator::kStrictEqual) ? Kind::kTrue : Kind::kFalse};
    }
    Require(may_increment && expression.op == BinaryOperator::kAdd && left == Kind::kIndex && Unit(expression.right));
    return {Kind::kNextIndex};
  }
  std::size_t Site(abc::CodeOffset pc) const {
    const auto it = std::lower_bound(body_.instructions.begin(), body_.instructions.end(), pc,
        [](const auto& site, auto key) { return site.offset < key; });
    Require(it != body_.instructions.end() && it->offset == pc);
    return static_cast<std::size_t>(it - body_.instructions.begin());
  }
  Event Property(abc::PoolIndex pool) {
    if (const auto it = names_cache_.find(pool.value); it != names_cache_.end()) return it->second;
    const auto resolved = abc::ResolvePoolReference(names_.file, names_.header, names_.index, names_.method,
        pool, abc::PoolEntityKind::kString);
    const auto* reference = std::get_if<abc::PoolReference>(&resolved);
    if (!reference) throw std::get<abc::MetadataError>(resolved);
    const auto text = abc::ReadStringEntity(names_.file, names_.header, reference->offset);
    const auto* name = std::get_if<std::u16string>(&text);
    if (!name) throw std::get<abc::MetadataError>(text);
    const auto event = *name == u"done" ? Event::kDone : *name == u"value" ? Event::kValue : Event::kEnd;
    names_cache_.emplace(pool.value, event);
    return event;
  }
  bool Unit(const ScalarValue& value) const {
    const auto fact=Read(value);
    return fact==Kind::kOne || (fact==Kind::kExternal && rest_->is_unit && rest_->is_unit(fact.origin));
  }
  // A computed initializer stays in the original conditional CFG. Prove
  // the retained reads see the same frame on every incoming Step outcome.
  void RetainDefault(std::size_t i, const SemanticInstruction& instruction, Scenario scenario) {
    const bool missing = scenario.finishes || scenario.undefined_element;
    const auto& effects = instruction.effects;
    const auto& registers = effects.normal_registers;
    if (!guard_) {
      const auto* assignment = std::get_if<ScalarAssignment>(&instruction.operation);
      if (assignment && std::holds_alternative<BinaryExpression>(assignment->expression)) guard_ = i;
      else {
        Require(!missing);
        if (std::holds_alternative<JumpOperation>(instruction.operation)) return;
        Require(assignment && effects.normal == LanguageEffect::kNone &&
                effects.exceptional == ExceptionalCompletion::kImpossible);
        const auto* source = std::get_if<ScalarValue>(&assignment->expression);
        Require(source);
        const auto value = Read(*source, true);
        // Copies of the iterator state are proved by close replay, not
        // inputs to the projected expression. Track only actual data.
        if (value == Kind::kTruthyDone || value == Kind::kFalsyDone) return;
        if (const auto* reg = std::get_if<abc::RegisterId>(source)) {
          const auto found = prefix_.find(*reg);
          Require(found != prefix_.end() && found->second == value);
        }
        if (std::holds_alternative<Accumulator>(*source)) Require(prefix_acc_ == value);
        Require(value == Kind::kElement || value == Kind::kUndefined || DefaultValue(value));
        auto& sites = proof_.selection->sites;
        Require(sites.empty() || sites.back() < i);
        sites.push_back(i);
        if (const auto* reg = std::get_if<abc::RegisterId>(&assignment->destination)) {
          Require(reg->value < frame_.locals);
          prefix_.insert_or_assign(*reg, value);
        } else prefix_acc_ = value;
        return;
      }
    }
    if (!in_selection_) {
      if (i != *guard_) return;
      const auto& sites = proof_.selection->sites;
      Require(sites.empty() || sites.back() < i);
      in_selection_ = true;
    }
    // Range operands still need a compact reaching-definition proof.
    Require(i >= *guard_ && !registers.range);
    for (std::size_t j = 0; j < registers.read_count; ++j) {
      const auto slot = registers.reads[j];
      auto expected = prefix_acc_;
      if (const auto* reg = std::get_if<abc::RegisterId>(&slot)) {
        if (written_.contains(*reg)) continue;
        const auto found = prefix_.find(*reg);
        if (found == prefix_.end()) {
          Require(Read(*reg) == Incoming(*reg));
          proof_.selection->inputs.push_back(*reg);
          continue;
        }
        expected = found->second;
      } else if (acc_written_) continue;
      if (missing && expected == Kind::kElement) expected = Value{Kind::kUndefined};
      Require(Read(slot) == expected);
    }
    if (effects.exceptional != ExceptionalCompletion::kImpossible) {
      Require(missing && dispatch_.Find(instruction.pc) == input_.context_handler);
      if (!throw_seen_) {
        RecordWriteFailure(scenario.finishes ? proof_.exhausted_write_failure :
            proof_.active_write_failure, scenario.finishes);
        throw_seen_ = true;
      }
      if (scenario.undefined_element) proof_.selection->throwing.push_back(i);
    }
    if (registers.write) {
      if (const auto* reg = std::get_if<abc::RegisterId>(&*registers.write)) {
        Require(reg->value < frame_.locals);
        Require(*reg != input_.iterator && *reg != input_.closed);
        written_.insert(*reg);
      } else acc_written_ = true;
    }
  }
  // The same throw snapshot covers later operations only for slots
  // preserved by the entire arm. Intersect once per route, not per call.
  void FinishDefault(Scenario scenario) {
    Require(in_selection_);
    if (!throw_seen_) return;
    auto& facts = scenario.finishes ? *proof_.exhausted_write_failure : *proof_.active_write_failure;
    const auto changed = [&](auto reg) { return written_.contains(reg); };
    std::erase_if(facts.done_slots, changed);
    std::erase_if(facts.iterator_slots, changed);
    std::erase_if(facts.aliases, [&](auto alias) { return changed(alias.slot) || changed(alias.origin); });
  }
  void Replay(Scenario scenario) {
    if (proof_.selection) {
      in_selection_ = acc_written_ = throw_seen_ = false;
      written_.clear();
    }
    slots_.clear(); seen_.clear(); acc_ = {Kind::kUnknown};
    parameter_write_.reset();
    lexical_result_.reset();
    slots_.emplace(input_.iterator, Slot{{Kind::kIterator}, {}});
    slots_.emplace(input_.next, Slot{{Kind::kNext}, {}});
    const Value incoming_done{scenario.already_done ? Kind::kTruthyDone : Kind::kFalsyDone};
    slots_.emplace(input_.done, Slot{incoming_done, {}});
    slots_.emplace(input_.closed, Slot{{Kind::kFalse}, {}});
    for (const auto alias : input_.prepared_done)
      if (alias != input_.done) Require(slots_.emplace(alias, Slot{incoming_done, {}}).second);
    if (input_.initialized_undefined)
      Require(slots_.emplace(*input_.initialized_undefined, Slot{{Kind::kUndefined}, {}}).second);
    if (rest_) {
      Require(slots_.emplace(rest_->array, Slot{{Kind::kCollector}, {}}).second);
      if (rest_index_) Require(slots_.emplace(*rest_index_, Slot{{Kind::kIndex}, {}}).second);
      for (const auto reg : rest_->unit_values)
        Require(slots_.emplace(reg, Slot{{Kind::kOne}, {}}).second);
    }
    const auto expected = scenario.already_done ? Event::kNext : scenario.finishes ? Event::kValue :
        rest_ ? Event::kEnd : Event::kStore;
    bool raised = false;
    auto event = kEvents.begin();
    for (std::size_t i = input_.begin;;) {
      if (rest_ && i == input_.begin && !seen_.empty()) {
        Require(!scenario.fails && !scenario.finishes && *event == Event::kEnd &&
            Read(input_.iterator) == Kind::kIterator && Read(input_.next) == Kind::kNext &&
            Read(input_.closed) == Kind::kFalse && !Truth(Read(input_.done)) &&
            Read(rest_->array) == Kind::kCollector && rest_index_ && Read(*rest_index_) == Kind::kNextIndex);
        for (const auto reg : rest_->unit_values) Require(Read(reg) == Kind::kOne);
        RecordWrites();
        return;
      }
      if (i == input_.end) {
        Require(!rest_ || (scenario.finishes && Read(rest_->array) == Kind::kCollector));
        Require(!scenario.fails && *event == expected && Read(input_.iterator) == Kind::kIterator &&
            Read(input_.closed) == Kind::kFalse && (!rest_ || Truth(Read(input_.done)) == scenario.finishes));
        if (proof_.selection) FinishDefault(scenario);
        Require(!input_.needs_next || scenario.finishes || Read(input_.next) == Kind::kNext);
        RecordWrites();
        return;
      }
      Require(i >= input_.begin && i < input_.end && seen_.insert(i).second);
      const auto& site = body_.instructions[i];
      const auto lifted = LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
      const auto* value = std::get_if<SemanticInstruction>(&lifted);
      Require(value);
      const auto& op = value->operation;
      std::size_t next = i + 1;
      const bool after_step = !rest_ && !raised && !scenario.fails && *event == expected;
      if (proof_.selection && after_step) RetainDefault(i, *value, scenario);
      if (proof_.selection && in_selection_ && i != *guard_ &&
          (scenario.finishes || scenario.undefined_element) &&
          abc::GetControlTransfer(site.decoded.opcode) == abc::ControlTransfer::kFallthrough) {
        if (const auto& output = value->effects.normal_registers.write) {
          if (const auto* reg = std::get_if<abc::RegisterId>(&*output))
            slots_.insert_or_assign(*reg, Slot{{Kind::kComputed}, i, true});
          else acc_ = {Kind::kComputed};
        }
      } else if (const auto* branch = std::get_if<BranchOperation>(&op)) {
        if (Unary(branch->predicate) == Kind::kTrue) next = Site(branch->target);
      } else if (const auto* jump = std::get_if<JumpOperation>(&op)) {
        next = Site(jump->target);
      } else if (const auto* assignment = std::get_if<ScalarAssignment>(&op)) {
        const auto* source = std::get_if<ScalarValue>(&assignment->expression);
        const auto* unary = std::get_if<UnaryExpression>(&assignment->expression);
        const auto* binary = std::get_if<BinaryExpression>(&assignment->expression);
        const bool pure = value->effects.normal == LanguageEffect::kNone &&
            value->effects.exceptional == ExceptionalCompletion::kImpossible;
        Require(source || unary || binary);
        if (source || unary) Require(pure);
        const auto result = source ? Read(*source, after_step) : unary ? Unary(*unary) :
            Binary(*binary, pure, rest_ && !raised && *event == Event::kEnd);
        if (const auto* dest = std::get_if<abc::RegisterId>(&assignment->destination)) {
          const bool from_acc = source && std::holds_alternative<Accumulator>(*source);
          if (dest->value >= frame_.locals) {
            // Hidden ABI slots cannot become pattern bindings or scratch.
            // Track writes to ordinary formals like other frame versions.
            Require(dest->value >= frame_.first_parameter.value && dest->value < frame_.registers);
            if (!raised && from_acc && *event == expected &&
                (scenario.finishes || scenario.undefined_element
                    ? result == Kind::kUndefined || (!rest_ && DefaultValue(result).has_value())
                    : result == Kind::kElement)) {
              Require(!parameter_write_ || parameter_write_ == *dest);
              parameter_write_ = *dest;
            }
          }
          const auto* copy = source ? std::get_if<abc::RegisterId>(source) : nullptr;
          slots_.insert_or_assign(*dest, Slot{result, from_acc || copy ? std::optional{i} : std::nullopt, true,
              copy ? std::optional{*copy} : std::nullopt});
        } else acc_ = result;
      } else if (const auto* string = std::get_if<StringLoad>(&op); string && after_step) {
        Require(string->kind == PoolTextKind::kString && value->effects.normal == LanguageEffect::kNone &&
            value->effects.before_throw == LanguageEffect::kNone &&
            value->effects.exceptional == ExceptionalCompletion::kImpossible);
        acc_ = {Kind::kLiteral, {}, string->value};
      } else if (const auto* store = std::get_if<LexicalStore>(&op)) {
        // The original lexical store remains after collection. Only exact
        // normal exhaustion can enter it, including an already-done iterator.
        Require(rest_ && !raised && !scenario.fails && scenario.finishes && *event == expected &&
            !lexical_result_ && Truth(Read(input_.done)) &&
            std::holds_alternative<Accumulator>(store->value) && acc_ == Kind::kCollector &&
            value->effects.exceptional == ExceptionalCompletion::kImpossible);
        lexical_result_ = ArrayRestBinding{i, std::nullopt};
      } else if (const auto* thrown = std::get_if<ThrowOperation>(&op)) {
        Require(raised && thrown->kind == ThrowKind::kValue && Read(thrown->value) == Kind::kException &&
            dispatch_.Find(site.offset) == input_.context_handler && Read(input_.closed) == Kind::kFalse);
        RecordWrites();
        return;
      } else if (!std::holds_alternative<NoOperation>(op)) {
        Require(!raised && *event != expected && *event != Event::kEnd);
        const auto check = *event++;
        const bool store = check == Event::kStore;
        const auto handler = dispatch_.Find(site.offset);
        if (store && handler == input_.step_handler) {
          Require(!store_in_step_ || *store_in_step_ == i);
          store_in_step_ = i;
        } else Require(handler == (store ? input_.context_handler : input_.step_handler));
        switch (check) {
          case Event::kNext: {
            const auto* call = std::get_if<ReceiverCall>(&op);
            Require(call && call->form == CallArgumentForm::kRegisters && call->Count() == 0 &&
                Read(call->receiver) == Kind::kIterator && Read(call->callee) == Kind::kNext);
            acc_ = {Kind::kResult};
            break;
          }
          case Event::kObject: {
            const auto* guard = std::get_if<ObjectCheck>(&op);
            Require(guard && Read(guard->value) == Kind::kResult);
            break;
          }
          case Event::kDone: case Event::kValue: {
            const auto* read = std::get_if<NamedRead>(&op);
            Require(read && read->lookup == PropertyLookup::kObject && Property(read->name) == check &&
                (read->receiver ? Read(*read->receiver) : acc_) == Kind::kResult);
            acc_ = {check == Event::kValue ? (scenario.undefined_element ? Kind::kUndefined : Kind::kElement) :
                scenario.finishes ? Kind::kTruthyDone : Kind::kFalsyDone};
            break;
          }
          case Event::kStore: {
            const auto* write = std::get_if<ValueWrite>(&op);
            Require(rest_ && write && write->lookup == PropertyLookup::kObject && Read(write->object) == Kind::kCollector);
            if (!rest_index_) {
              // The original preheader establishes zero. Discover the index
              // from its actual write use, then prove each later update.
              const auto key = Read(write->key);
              Require(key == Kind::kExternal && key.origin != rest_->array && key.origin.value < frame_.locals &&
                  rest_->is_zero && rest_->is_zero(key.origin));
              rest_index_ = key.origin;
            }
            Require(Read(write->key) == Kind::kIndex && acc_ == Kind::kElement && !Truth(Read(input_.done)));
            break;
          }
          case Event::kEnd: throw Unproved{};
        }
        if (scenario.fails == check) {
          if (store && !store_in_step_) { RecordWrites(); return; }
          raised = true;
          acc_ = {Kind::kException};
          next = Site(input_.step_handler.handler_pc);
        }
      }
      i = next;
    }
  }

  const abc::MethodBody& body_;
  const abc::FrameLayout& frame_;
  const GeneratorNames& names_;
  const ExceptionDispatch& dispatch_;
  ArrayStepInput input_;
  std::optional<ArrayRestStepInput> rest_;
  std::optional<abc::RegisterId> rest_index_;
  std::optional<std::size_t> store_in_step_;
  std::optional<ArrayRestBinding> result_binding_, lexical_result_;
  bool undefined_partition_ = false;
  ArrayStepProof proof_;
  std::optional<std::size_t> guard_;
  std::map<abc::RegisterId, Value> prefix_;
  Value prefix_acc_{Kind::kElement};
  bool in_selection_ = false, acc_written_ = false, throw_seen_ = false;
  std::set<abc::RegisterId> written_;
  std::pmr::memory_resource& memory_ = *std::pmr::new_delete_resource();
  std::pmr::map<abc::RegisterId, Slot> slots_;
  std::pmr::set<std::size_t> seen_;
  std::pmr::map<std::uint32_t, Event> names_cache_;
  std::pmr::set<abc::RegisterId> writes_;
  std::pmr::set<abc::RegisterId> exhausted_;
  std::optional<abc::RegisterId> parameter_write_;
  Value acc_{Kind::kUnknown};
};
}  // namespace

std::optional<ArrayStepProof> ProveArrayPatternStep(const abc::MethodBody& body,
    const abc::FrameLayout& frame, const GeneratorNames& names, const analysis::ExceptionDispatch& dispatch,
    ArrayStepInput input) {
  try {
    return StepReplay(body, frame, names, dispatch, input).Prove();
  } catch (const Unproved&) {
    return {};
  }
}
std::optional<ArrayRestStepProof> ProveArrayPatternRestStep(const abc::MethodBody& body,
    const abc::FrameLayout& frame, const GeneratorNames& names,
    const analysis::ExceptionDispatch& dispatch, ArrayRestStepInput input) {
  try {
    return StepReplay(body, frame, names, dispatch, input.step, input).ProveRest();
  } catch (const Unproved&) {
    return {};
  }
}

}  // namespace abcd::source

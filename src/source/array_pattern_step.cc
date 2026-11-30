#include "array_pattern_step.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>

#include "abcd/abc/string_entity.h"
#include "abcd/analysis/detail/idf_scratch.h"
#include "abcd/analysis/semantic_ir.h"
#include "method_timing.h"

namespace abcd::source {
namespace {
using namespace analysis;
struct Unproved {};
void Require(bool condition) { if (!condition) throw Unproved{}; }

enum class Kind : std::uint8_t {
  kExternal, kUnknown, kIterator, kNext, kResult, kUndefined, kFalse, kTrue,
  kFalsyDone, kTruthyDone, kElement, kException, kCollector, kIndex, kNextIndex, kOne
};
struct Value {
  Kind kind;
  abc::RegisterId origin{};
  bool operator==(const Value&) const = default;
  bool operator==(Kind other) const { return kind == other; }
};
enum class Event : std::uint8_t { kNext, kObject, kDone, kValue, kStore, kEnd };
constexpr std::array kEvents{Event::kNext, Event::kObject, Event::kDone, Event::kValue, Event::kStore, Event::kEnd};

struct Scenario {
  bool already_done, finishes;
  std::optional<Event> fails;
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
      ArrayStepInput input, std::size_t bytes, std::optional<ArrayRestStepInput> rest = {})
      : body_(body), frame_(frame), names_(names), dispatch_(dispatch),
        input_(input), rest_(rest), memory_(bytes), slots_(&memory_), seen_(&memory_),
        names_cache_(&memory_), writes_(&memory_), bindings_(&memory_), exhausted_(&memory_) {}

  ArrayStepProof Prove() {
    Require(!rest_);
    return ProveSteps();
  }

  ArrayRestStepProof ProveRest() {
    Require(rest_ && rest_->array != rest_->index && rest_->array.value < frame_.locals && rest_->index.value < frame_.locals);
    auto proof = ProveSteps();
    // The write alone may run user code after a successful step. A throw
    // from this operation closes the still-unexhausted iterator.
    Replay({false, false, Event::kStore});
    memory_.Observe(2 * slots_.size() * sizeof(ArrayPatternAlias));
    ArrayRestStepProof result{std::move(proof), {}, {}, result_store_};
    for (const auto& [reg, slot] : slots_) {
      if (slot.value == Kind::kFalse || slot.value == Kind::kFalsyDone)
        result.unexhausted_on_throw.push_back(reg);
    }
    // A slot changed in any earlier iteration cannot inherit an incoming
    // frame alias. The common exit-liveness check still sees that write.
    for (const auto& [reg, slot] : slots_) {
      if (slot.value == Kind::kExternal && slot.value.origin != reg &&
          !writes_.contains(slot.value.origin)) result.store_failure_aliases.push_back({reg, slot.value.origin});
    }
    result.step.removed_writes.assign(writes_.begin(), writes_.end());
    return result;
  }

 private:
  ArrayStepProof ProveSteps() {
    // Each concrete route represents an entire class of language values. No
    // opcode can inspect a symbolic element, next method, or thrown value.
    Replay({false, false, {}});
    const auto parameter = parameter_write_;
    bool accumulator_value = acc_ == Kind::kElement;
    std::pmr::vector<ArrayStepResultCopy> copies(&memory_);
    for (const auto& [reg, state] : slots_) {
      if (state.value != Kind::kElement || !state.store) continue;
      if (state.copy_source) copies.push_back({*state.store, reg, *state.copy_source});
      else bindings_.emplace(reg, *state.store);
    }
    for (const Scenario done : {Scenario{false, true, {}}, Scenario{true, true, {}}}) {
      Replay(done);
      Require(parameter_write_ == parameter);
      accumulator_value &= acc_ == Kind::kUndefined;
      if (rest_) {
        // A final result transport is optional in optimized bytecode. When
        // present both exhaustion routes must perform the same pure copy.
        const auto store = [&]() -> std::optional<std::size_t> {
          std::optional<std::size_t> found;
          for (const auto& [reg, slot] : slots_) {
            if (reg == rest_->array || slot.value != Kind::kCollector || !slot.store || slot.copy_source) continue;
            Require(!found);
            found = slot.store;
          }
          return found;
        }();
        if (done.already_done) Require(result_store_ == store);
        else result_store_ = store;
      }
      std::erase_if(bindings_, [&](const auto& binding) { return Read(binding.first) != Kind::kUndefined; });
      std::erase_if(copies, [&](const auto& copy) { return Read(copy.target) != Kind::kUndefined; });
    }
    ArrayStepProof proof;
    memory_.Observe(writes_.size() * sizeof(abc::RegisterId));
    proof.normal_writes.assign(writes_.begin(), writes_.end());
    memory_.Retain(proof.normal_writes.capacity() * sizeof(abc::RegisterId));
    std::pmr::vector<ArrayPatternAlias> abrupt_aliases(&memory_);
    for (const auto event : {Event::kNext, Event::kObject, Event::kDone, Event::kValue}) {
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
    }
    if (rest_) std::erase_if(abrupt_aliases, [&](const auto& alias) { return writes_.contains(alias.origin); });
    proof.accumulator_value = accumulator_value;
    if (parameter) {
      // The parameter is an actual write in the source pattern. Other
      // scratch copies are subject to the enclosing exit-liveness proof.
      const auto binding = bindings_.find(*parameter);
      Require(binding != bindings_.end());
      proof.binding = binding->second;
    } else if (bindings_.size() == 1) proof.binding = bindings_.begin()->second;
    if (proof.binding && !copies.empty()) {
      std::ranges::sort(copies, {}, &ArrayStepResultCopy::instruction);
      const auto root = std::ranges::find_if(bindings_, [&](const auto& binding) { return binding.second == *proof.binding; });
      Require(root != bindings_.end());
      std::pmr::set<abc::RegisterId> bound(&memory_);
      bound.insert(root->first);
      memory_.Observe(copies.size() * sizeof(ArrayStepResultCopy));
      proof.result_copies.reserve(copies.size());
      for (const auto& copy : copies) {
        MethodTiming::Poll();
        if (copy.instruction <= *proof.binding || !bound.contains(copy.source)) continue;
        bound.insert(copy.target);
        proof.result_copies.push_back(copy);
      }
      memory_.Retain(proof.result_copies.capacity() * sizeof(ArrayStepResultCopy));
    }
    memory_.Observe((writes_.size() + exhausted_.size()) * sizeof(abc::RegisterId) +
        abrupt_aliases.size() * sizeof(ArrayPatternAlias));
    proof.removed_writes.assign(writes_.begin(), writes_.end());
    proof.exhausted_on_throw.assign(exhausted_.begin(), exhausted_.end());
    proof.abrupt_aliases.assign(abrupt_aliases.begin(), abrupt_aliases.end());
    return proof;
  }

  struct Slot {
    Value value;
    std::optional<std::size_t> store;
    bool written = false;
    std::optional<abc::RegisterId> copy_source = {};
  };

  Value Incoming(abc::RegisterId reg) const {
    return {Kind::kExternal, input_.aliases.Origin(reg)};
  }
  void RecordWrites() {
    // Only an exact external version can discharge a discarded write.
    // Matching protocol kinds alone do not prove identity.

    for (const auto& [reg, slot] : slots_) {
      MethodTiming::Poll();
      if (slot.written && (slot.value.kind != Kind::kExternal || slot.value != Incoming(reg)))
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
  Value Read(ScalarValue value) const {
    if (const auto* reg = std::get_if<abc::RegisterId>(&value)) return Read(*reg);
    if (std::holds_alternative<Accumulator>(value)) return acc_;
    if (const auto* literal = std::get_if<IntegerLiteral>(&value); rest_ && literal && literal->value == 1)
      return {Kind::kOne};
    const auto* special = std::get_if<SpecialValue>(&value);
    Require(special);
    switch (*special) {
      case SpecialValue::kUndefined: return {Kind::kUndefined};
      case SpecialValue::kTrue: return {Kind::kTrue};
      case SpecialValue::kFalse: return {Kind::kFalse};
      default: throw Unproved{};
    }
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
    const auto text = abc::ReadStringEntity(names_.file, names_.header, reference->offset, {memory_.Available()});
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
  void Replay(Scenario scenario) {
    slots_.clear(); seen_.clear(); acc_ = {Kind::kUnknown};
    parameter_write_.reset();
    slots_.emplace(input_.iterator, Slot{{Kind::kIterator}, {}});
    slots_.emplace(input_.next, Slot{{Kind::kNext}, {}});
    slots_.emplace(input_.done, Slot{{scenario.already_done ? Kind::kTruthyDone : Kind::kFalsyDone}, {}});
    slots_.emplace(input_.closed, Slot{{Kind::kFalse}, {}});
    if (rest_) {
      Require(slots_.emplace(rest_->array, Slot{{Kind::kCollector}, {}}).second);
      Require(slots_.emplace(rest_->index, Slot{{Kind::kIndex}, {}}).second);
      for (const auto reg : rest_->unit_values)
        Require(slots_.emplace(reg, Slot{{Kind::kOne}, {}}).second);
    }
    const auto expected = scenario.already_done ? Event::kNext : scenario.finishes ? Event::kValue :
        rest_ ? Event::kEnd : Event::kStore;
    bool raised = false;
    auto event = kEvents.begin();
    for (std::size_t i = input_.begin;;) {
      MethodTiming::Poll();
      if (rest_ && i == input_.begin && !seen_.empty()) {
        Require(!scenario.fails && !scenario.finishes && *event == Event::kEnd &&
            Read(input_.iterator) == Kind::kIterator && Read(input_.next) == Kind::kNext &&
            Read(input_.closed) == Kind::kFalse && !Truth(Read(input_.done)) &&
            Read(rest_->array) == Kind::kCollector && Read(rest_->index) == Kind::kNextIndex);
        for (const auto reg : rest_->unit_values) Require(Read(reg) == Kind::kOne);
        RecordWrites();
        return;
      }
      if (i == input_.end) {
        Require(!rest_ || (scenario.finishes && Read(rest_->array) == Kind::kCollector));
        Require(!scenario.fails && *event == expected && Read(input_.iterator) == Kind::kIterator &&
            Read(input_.closed) == Kind::kFalse && Truth(Read(input_.done)) == scenario.finishes);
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
      if (const auto* branch = std::get_if<BranchOperation>(&op)) {
        if (Unary(branch->predicate) == Kind::kTrue) next = Site(branch->target);
      } else if (const auto* jump = std::get_if<JumpOperation>(&op)) {
        next = Site(jump->target);
      } else if (const auto* assignment = std::get_if<ScalarAssignment>(&op)) {
        const auto* source = std::get_if<ScalarValue>(&assignment->expression);
        const auto* unary = std::get_if<UnaryExpression>(&assignment->expression);
        const auto* binary = std::get_if<BinaryExpression>(&assignment->expression);
        if (source || unary) Require(value->effects.normal == LanguageEffect::kNone &&
            value->effects.exceptional == ExceptionalCompletion::kImpossible);
        else Require(rest_ && !raised && *event == Event::kEnd && binary && binary->op == BinaryOperator::kAdd &&
            Read(binary->left) == Kind::kIndex && Unit(binary->right));
        const auto result = source ? Read(*source) : unary ? Unary(*unary) : Value{Kind::kNextIndex};
        if (const auto* dest = std::get_if<abc::RegisterId>(&assignment->destination)) {
          const bool from_acc = source && std::holds_alternative<Accumulator>(*source);
          if (dest->value >= frame_.locals) {
            // Preserve one assignment after the step's last observable
            // event. A throw or a hidden ABI slot cannot perform it.
            Require(dest->value >= frame_.first_parameter.value && dest->value < frame_.registers &&
                !raised && !parameter_write_ && from_acc && *event == expected &&
                result == (scenario.finishes ? Kind::kUndefined : Kind::kElement));
            parameter_write_ = *dest;
          }
          const auto* copy = source ? std::get_if<abc::RegisterId>(source) : nullptr;
          slots_.insert_or_assign(*dest, Slot{result, from_acc || copy ? std::optional{i} : std::nullopt, true,
              copy ? std::optional{*copy} : std::nullopt});
        } else acc_ = result;
      } else if (const auto* thrown = std::get_if<ThrowOperation>(&op)) {
        Require(raised && thrown->kind == ThrowKind::kValue && Read(thrown->value) == Kind::kException &&
            dispatch_.Find(site.offset) == input_.context_handler && Read(input_.closed) == Kind::kFalse);
        RecordWrites();
        return;
      } else if (!std::holds_alternative<NoOperation>(op)) {
        Require(!raised && *event != expected && *event != Event::kEnd);
        const auto check = *event++;
        const bool store = check == Event::kStore;
        Require(dispatch_.Find(site.offset) == (store ? input_.context_handler : input_.step_handler));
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
            acc_ = {check == Event::kValue ? Kind::kElement : scenario.finishes ? Kind::kTruthyDone : Kind::kFalsyDone};
            break;
          }
          case Event::kStore: {
            const auto* write = std::get_if<ValueWrite>(&op);
            Require(rest_ && write && write->lookup == PropertyLookup::kObject &&
                Read(write->object) == Kind::kCollector && Read(write->key) == Kind::kIndex &&
                acc_ == Kind::kElement && !Truth(Read(input_.done)));
            break;
          }
          case Event::kEnd: throw Unproved{};
        }
        if (scenario.fails == check) {
          if (store) { RecordWrites(); return; }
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
  std::optional<std::size_t> result_store_;
  detail::IdfScratch memory_;
  std::pmr::map<abc::RegisterId, Slot> slots_;
  std::pmr::set<std::size_t> seen_;
  std::pmr::map<std::uint32_t, Event> names_cache_;
  std::pmr::set<abc::RegisterId> writes_;
  std::pmr::map<abc::RegisterId, std::size_t> bindings_;
  std::pmr::set<abc::RegisterId> exhausted_;
  std::optional<abc::RegisterId> parameter_write_;
  Value acc_{Kind::kUnknown};
};
}  // namespace

std::optional<ArrayStepProof> ProveArrayPatternStep(const abc::MethodBody& body,
    const abc::FrameLayout& frame, const GeneratorNames& names, const analysis::ExceptionDispatch& dispatch,
    ArrayStepInput input, std::size_t bytes) {
  try {
    return StepReplay(body, frame, names, dispatch, input, bytes).Prove();
  } catch (const Unproved&) {
    return {};
  }
}
std::optional<ArrayRestStepProof> ProveArrayPatternRestStep(const abc::MethodBody& body,
    const abc::FrameLayout& frame, const GeneratorNames& names,
    const analysis::ExceptionDispatch& dispatch, ArrayRestStepInput input, std::size_t bytes) {
  try {
    return StepReplay(body, frame, names, dispatch, input.step, bytes, input).ProveRest();
  } catch (const Unproved&) {
    return {};
  }
}

}  // namespace abcd::source

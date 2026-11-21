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

enum class Value : std::uint8_t {
  kUnknown, kIterator, kNext, kResult, kUndefined, kFalse, kTrue,
  kFalsyDone, kTruthyDone, kElement, kException
};
enum class Event : std::uint8_t { kNext, kObject, kDone, kValue, kEnd };
constexpr std::array kEvents{Event::kNext, Event::kObject, Event::kDone, Event::kValue, Event::kEnd};

struct Scenario {
  bool already_done, finishes;
  std::optional<Event> fails;
};

bool Truth(Value value) {
  switch (value) {
    case Value::kUndefined: case Value::kFalse: case Value::kFalsyDone:
      return false;
    case Value::kTrue: case Value::kTruthyDone:
      return true;
    default: throw Unproved{};
  }
}

class StepReplay {
 public:
  StepReplay(const abc::MethodBody& body, const abc::FrameLayout& frame,
      const GeneratorNames& names, const ExceptionDispatch& dispatch,
      ArrayStepInput input, std::size_t bytes)
      : body_(body), frame_(frame), names_(names), dispatch_(dispatch),
        input_(input), memory_(bytes), slots_(&memory_), seen_(&memory_),
        names_cache_(&memory_), writes_(&memory_), bindings_(&memory_), exhausted_(&memory_) {}

  ArrayStepProof Prove() {
    // Each concrete route represents an entire class of language values. No
    // opcode can inspect a symbolic element, next method, or thrown value.
    Replay({false, false, {}});
    bool accumulator_value = acc_ == Value::kElement;
    for (const auto& [reg, state] : slots_)
      if (state.value == Value::kElement && state.store) bindings_.emplace(reg, *state.store);
    for (const Scenario done : {Scenario{false, true, {}}, Scenario{true, true, {}}}) {
      Replay(done);
      accumulator_value &= acc_ == Value::kUndefined;
      std::erase_if(bindings_, [&](const auto& binding) { return Read(binding.first) != Value::kUndefined; });
    }
    ArrayStepProof proof;
    memory_.Observe(writes_.size() * sizeof(abc::RegisterId));
    proof.normal_writes.assign(writes_.begin(), writes_.end());
    memory_.Retain(proof.normal_writes.capacity() * sizeof(abc::RegisterId));
    for (const auto event : {Event::kNext, Event::kObject, Event::kDone, Event::kValue}) {
      Replay({false, false, event});
      if (event == Event::kNext) {
        for (const auto& [reg, state] : slots_)
          if (state.value == Value::kTrue) exhausted_.insert(reg);
      } else {
        std::erase_if(exhausted_, [&](auto reg) { return Read(reg) != Value::kTrue; });
      }
    }
    proof.accumulator_value = accumulator_value;
    if (bindings_.size() == 1) proof.binding = bindings_.begin()->second;
    memory_.Observe((writes_.size() + exhausted_.size()) * sizeof(abc::RegisterId));
    proof.removed_writes.assign(writes_.begin(), writes_.end());
    proof.exhausted_on_throw.assign(exhausted_.begin(), exhausted_.end());
    return proof;
  }

 private:
  struct Slot { Value value; std::optional<std::size_t> store; };

  Value Read(abc::RegisterId reg) const {
    const auto found = slots_.find(reg);
    return found == slots_.end() ? Value::kUnknown : found->second.value;
  }
  Value Read(ScalarSlot slot) const {
    if (const auto* reg = std::get_if<abc::RegisterId>(&slot)) return Read(*reg);
    return acc_;
  }
  Value Read(ScalarValue value) const {
    if (const auto* reg = std::get_if<abc::RegisterId>(&value)) return Read(*reg);
    if (std::holds_alternative<Accumulator>(value)) return acc_;
    const auto* special = std::get_if<SpecialValue>(&value);
    Require(special);
    switch (*special) {
      case SpecialValue::kUndefined: return Value::kUndefined;
      case SpecialValue::kTrue: return Value::kTrue;
      case SpecialValue::kFalse: return Value::kFalse;
      default: throw Unproved{};
    }
  }
  Value Unary(const UnaryExpression& expression) const {
    const auto value = Read(expression.input);
    if (expression.op == UnaryOperator::kToBoolean || expression.op == UnaryOperator::kLogicalNot)
      return Truth(value) == (expression.op == UnaryOperator::kToBoolean) ? Value::kTrue : Value::kFalse;
    // JEQZ/JNEZ use the VM boolean-or-number predicate. A merely truthy or
    // falsy user-provided `done` is only valid after explicit ToBoolean.
    Require(value == Value::kTrue || value == Value::kFalse);
    Require(expression.op == UnaryOperator::kFalseOrZero || expression.op == UnaryOperator::kTrueOrNonzeroNumber);
    return (value == Value::kTrue) == (expression.op == UnaryOperator::kTrueOrNonzeroNumber) ? Value::kTrue : Value::kFalse;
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
  void Replay(Scenario scenario) {
    slots_.clear(); seen_.clear(); acc_ = Value::kUnknown;
    slots_.emplace(input_.iterator, Slot{Value::kIterator, {}});
    slots_.emplace(input_.next, Slot{Value::kNext, {}});
    slots_.emplace(input_.done, Slot{scenario.already_done ? Value::kTruthyDone : Value::kFalsyDone, {}});
    slots_.emplace(input_.closed, Slot{Value::kFalse, {}});
    const auto expected = scenario.already_done ? Event::kNext : scenario.finishes ? Event::kValue : Event::kEnd;
    bool raised = false;
    auto event = kEvents.begin();
    for (std::size_t i = input_.begin;;) {
      MethodTiming::Poll();
      if (i == input_.end) {
        Require(!scenario.fails && *event == expected && Read(input_.iterator) == Value::kIterator &&
            Read(input_.closed) == Value::kFalse && Truth(Read(input_.done)) == scenario.finishes);
        Require(!input_.needs_next || scenario.finishes || Read(input_.next) == Value::kNext);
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
        if (Unary(branch->predicate) == Value::kTrue) next = Site(branch->target);
      } else if (const auto* jump = std::get_if<JumpOperation>(&op)) {
        next = Site(jump->target);
      } else if (const auto* assignment = std::get_if<ScalarAssignment>(&op)) {
        Require(value->effects.normal == LanguageEffect::kNone &&
            value->effects.exceptional == ExceptionalCompletion::kImpossible);
        const auto* source = std::get_if<ScalarValue>(&assignment->expression);
        const auto* unary = std::get_if<UnaryExpression>(&assignment->expression);
        Require(source || unary);
        const auto result = source ? Read(*source) : Unary(*unary);
        if (const auto* dest = std::get_if<abc::RegisterId>(&assignment->destination)) {
          Require(dest->value < frame_.locals);
          writes_.insert(*dest);
          const bool from_acc = source && std::holds_alternative<Accumulator>(*source);
          slots_.insert_or_assign(*dest, Slot{result, from_acc ? std::optional{i} : std::nullopt});
        } else acc_ = result;
      } else if (const auto* thrown = std::get_if<ThrowOperation>(&op)) {
        Require(raised && thrown->kind == ThrowKind::kValue && Read(thrown->value) == Value::kException &&
            dispatch_.Find(site.offset) == input_.context_handler && Read(input_.closed) == Value::kFalse);
        return;
      } else if (!std::holds_alternative<NoOperation>(op)) {
        Require(!raised && *event != expected && *event != Event::kEnd &&
            dispatch_.Find(site.offset) == input_.step_handler);
        const auto check = *event++;
        switch (check) {
          case Event::kNext: {
            const auto* call = std::get_if<ReceiverCall>(&op);
            Require(call && call->form == CallArgumentForm::kRegisters && call->Count() == 0 &&
                Read(call->receiver) == Value::kIterator && Read(call->callee) == Value::kNext);
            acc_ = Value::kResult;
            break;
          }
          case Event::kObject: {
            const auto* guard = std::get_if<ObjectCheck>(&op);
            Require(guard && Read(guard->value) == Value::kResult);
            break;
          }
          case Event::kDone: case Event::kValue: {
            const auto* read = std::get_if<NamedRead>(&op);
            Require(read && read->lookup == PropertyLookup::kObject && Property(read->name) == check &&
                (read->receiver ? Read(*read->receiver) : acc_) == Value::kResult);
            acc_ = check == Event::kValue ? Value::kElement : scenario.finishes ? Value::kTruthyDone : Value::kFalsyDone;
            break;
          }
          case Event::kEnd: throw Unproved{};
        }
        if (scenario.fails == check) {
          raised = true;
          acc_ = Value::kException;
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
  detail::IdfScratch memory_;
  std::pmr::map<abc::RegisterId, Slot> slots_;
  std::pmr::set<std::size_t> seen_;
  std::pmr::map<std::uint32_t, Event> names_cache_;
  std::pmr::set<abc::RegisterId> writes_;
  std::pmr::map<abc::RegisterId, std::size_t> bindings_;
  std::pmr::set<abc::RegisterId> exhausted_;
  Value acc_ = Value::kUnknown;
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
}  // namespace abcd::source

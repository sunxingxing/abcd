// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <memory_resource>
#include "array_pattern_close.h"

#include <algorithm>
#include <bit>
#include <map>
#include <set>

#include "abcd/abc/string_entity.h"
#include "abcd/analysis/semantic_ir.h"
#include "method_timing.h"

namespace abcd::source {
namespace {
using namespace analysis;

struct Unproved {};
void Require(bool condition) {
  if (!condition) throw Unproved{};
}

// These are semantic classes, not concrete JS samples. Arbitrary language
// payloads may be copied but only compared against the VM-private Hole.
enum class Kind : std::uint8_t {
  kExternal, kUnknown, kIterator, kFalsy, kTruthy, kTrue, kFalse, kUndefined, kNull,
  kHole, kCallable, kNonCallable, kObject, kPrimitive, kStepError, kLookupError,
  kCallError, kTypeError, kNumber
};
struct Value {
  Kind kind;
  abc::RegisterId external{};
  std::uint64_t number_bits = 0;
  bool operator==(const Value&) const = default;
};
enum class Route : std::uint8_t {
  kDone, kMissing, kNull, kObject, kPrimitive, kLookupError, kCallError,
  kNonCallable, kStepError
};
enum class Event : std::uint8_t { kLookup, kCall, kCheck, kComplete };

Kind ExpectedError(Route route) {
  switch (route) {
    case Route::kLookupError: return Kind::kLookupError;
    case Route::kCallError: return Kind::kCallError;
    case Route::kNonCallable:
    case Route::kPrimitive: return Kind::kTypeError;
    case Route::kStepError: return Kind::kStepError;
    default: return Kind::kUnknown;
  }
}
Event ExpectedEvent(Route route) {
  switch (route) {
    case Route::kDone:
    case Route::kStepError: return Event::kLookup;
    case Route::kMissing:
    case Route::kNull:
    case Route::kLookupError: return Event::kCall;
    case Route::kCallError:
    case Route::kNonCallable: return Event::kCheck;
    case Route::kObject:
    case Route::kPrimitive: return Event::kComplete;
  }
  throw Unproved{};
}

bool Truth(Value value) {
  switch (value.kind) {
    case Kind::kFalse:
    case Kind::kFalsy:
    case Kind::kUndefined:
    case Kind::kNull: return false;
    case Kind::kTruthy:
    case Kind::kTrue: return true;
    default: throw Unproved{};
  }
}

bool LanguageValue(Kind value) {
  switch (value) {
    case Kind::kIterator:
    case Kind::kFalsy:
    case Kind::kTruthy:
    case Kind::kTrue:
    case Kind::kFalse:
    case Kind::kUndefined:
    case Kind::kNull:
    case Kind::kCallable:
    case Kind::kNonCallable:
    case Kind::kObject:
    case Kind::kPrimitive:
    case Kind::kStepError:
    case Kind::kLookupError:
    case Kind::kCallError:
    case Kind::kTypeError:
    case Kind::kNumber: return true;
    default: return false;
  }
}

class CloseReplay {
 public:
  CloseReplay(const abc::MethodBody& body, const abc::FrameLayout& frame,
      const GeneratorNames& names, const ExceptionDispatch& dispatch,
      ArrayCloseInput input, bool rest = false)
      : body_(body), frame_(frame), names_(names), dispatch_(dispatch), input_(input), rest_(rest),
        slots_(&memory_), visited_(&memory_),
        writes_(&memory_), normal_writes_(&memory_), abrupt_writes_(&memory_),
        regions_(&memory_), names_cache_(&memory_), exit_differences_(&memory_), restores_(&memory_) {}

  ArrayCloseProof Prove() {
    Require(input_.begin < input_.abrupt && input_.abrupt < body_.instructions.size());
    Require(input_.iterator != input_.done && input_.iterator != input_.closed &&
        input_.done != input_.closed && input_.iterator.value < frame_.locals &&
        input_.done.value < frame_.locals && input_.closed.value < frame_.locals);
    Require(std::is_sorted(input_.exhausted_on_throw.begin(), input_.exhausted_on_throw.end()));
    for (const auto reg : input_.exhausted_on_throw) {
      Require(reg != input_.closed && reg.value < frame_.locals);
    }
    enclosing_ = dispatch_.Find(body_.instructions[input_.begin].offset);
    Replay(Route::kDone);
    Require(end_.has_value());
    for (const auto route : {Route::kMissing, Route::kNull, Route::kObject, Route::kPrimitive,
             Route::kLookupError, Route::kCallError, Route::kNonCallable}) {
      if (!rest_) Replay(route);
      if (input_.active_write_failure) Replay(route, &*input_.active_write_failure);
    }
    Replay(Route::kStepError);
    if (input_.exhausted_write_failure) Replay(Route::kStepError, &*input_.exhausted_write_failure);
    CheckAccumulator();
    // The first normal continuation is a live CFG destination. It can be
    // physically beyond another arm. Only the instructions on the replayed
    // close routes need to belong to this fold. Preserve a real jump when
    // every normal route reaches that destination with the same live state.
    const bool detached = Backward() || (shared_exit_ && continuation_jump_ && last_ + 1 < *end_);
    if (Backward()) Require(continuation_jump_ && numbers_.empty());
    const auto fold_end = detached ? last_ + 1 : *end_;
    Require(fold_end < body_.instructions.size());
    if (enclosing_) {
      const auto handler = Site(enclosing_->handler_pc);
      Require(handler < input_.begin || handler >= fold_end);
    }
    IndexRegions(fold_end);
    if (!numbers_.empty()) {
      Require(same_numbers_ && (!detached || numeric_sites_.back() < *continuation_jump_));
    }
    ArrayCloseProof proof{fold_end, detached ? continuation_jump_ : std::nullopt};
    if (Backward()) proof.retained_target = end_;
    if (!detached && forward_jump_ && numbers_.empty())
      proof.bypass = ArrayCloseBypass{*forward_jump_, required_end_};
    proof.regions.assign(regions_.begin(), regions_.end());
    proof.normal_writes.assign(normal_writes_.begin(), normal_writes_.end());
    proof.abrupt_writes.assign(abrupt_writes_.begin(), abrupt_writes_.end());
    proof.exit_differences.assign(exit_differences_.begin(), exit_differences_.end());
    proof.restores.assign(restores_.begin(), restores_.end());
    if (!numbers_.empty()) {
      proof.numbers.instructions.assign(numeric_sites_.begin(), numeric_sites_.end());
      proof.numbers.outputs.reserve(numbers_.size());
      for (const auto& [slot, value] : numbers_) {
        proof.numbers.outputs.push_back(slot);
      }
    }
    return proof;
  }

 private:
  Value Initial(abc::RegisterId reg, Route route) const {
    // A failed step must propagate without IteratorClose. Its handler may
    // reuse the iterator slot for the exhausted flag before the rethrow.
    if (route == Route::kStepError && !write_failure_) {
      if (std::ranges::binary_search(input_.exhausted_on_throw, reg)) return {Kind::kTrue};
      if (reg == input_.iterator) return {Kind::kUnknown};
    }
    if (reg == input_.iterator) return {Kind::kIterator};
    if (reg == input_.closed) return {Kind::kFalse};
    if (write_failure_) {
      if (std::ranges::binary_search(write_failure_->iterator_slots, reg)) return {Kind::kIterator};
      if (std::binary_search(write_failure_->done_slots.begin(), write_failure_->done_slots.end(), reg))
        return {route == Route::kStepError ? Kind::kTruthy : Kind::kFalsy};
      if (input_.same_at_binding) {
        if (input_.same_at_binding(reg, input_.closed)) return {Kind::kFalse};
        if (input_.same_at_binding(reg, input_.iterator)) return {Kind::kIterator};
      }
      const auto origin = ArrayPatternAliasOrigin(write_failure_->aliases, reg);
      if (origin != reg) return {Kind::kExternal, origin};
      return {Kind::kExternal, input_.abrupt_incoming.Origin(reg)};
    }
    if (route != Route::kStepError && (reg == input_.done || std::ranges::binary_search(input_.normal_done, reg))) {
      return {route == Route::kDone ? Kind::kTruthy : Kind::kFalsy};
    }
    if (route == Route::kStepError) {
      const auto origin = ArrayPatternAliasOrigin(input_.abrupt_aliases, reg);
      if (origin != reg) return {Kind::kExternal, origin};
      return {Kind::kExternal, input_.abrupt_incoming.Origin(reg)};
    }
    return {Kind::kExternal, input_.normal_aliases.Origin(reg)};
  }
  Value Read(abc::RegisterId reg) const {
    const auto found = slots_.find(reg);
    return found == slots_.end() ? Initial(reg, route_) : found->second;
  }
  Value Read(const ScalarSlot& slot) const {
    const auto* reg = std::get_if<abc::RegisterId>(&slot);
    return reg ? Read(*reg) : acc_;
  }
  Value Read(const ScalarValue& value) const {
    if (const auto* reg = std::get_if<abc::RegisterId>(&value)) return Read(*reg);
    if (std::holds_alternative<Accumulator>(value)) return acc_;
    // An independent numeric setup may cross a close. Compare its exact
    // representation at retained exits, including negative zero.
    if (const auto* integer = std::get_if<IntegerLiteral>(&value))
      return {Kind::kNumber, {}, std::bit_cast<std::uint64_t>(static_cast<double>(integer->value))};
    if (const auto* number = std::get_if<Float64Bits>(&value))
      return {Kind::kNumber, {}, number->value};
    const auto* special = std::get_if<SpecialValue>(&value);
    Require(special);
    switch (*special) {
      case SpecialValue::kUndefined: return {Kind::kUndefined};
      case SpecialValue::kNull: return {Kind::kNull};
      case SpecialValue::kTrue: return {Kind::kTrue};
      case SpecialValue::kFalse: return {Kind::kFalse};
      default: throw Unproved{};
    }
  }
  Value Boolean(bool condition) const {
    return {condition ? Kind::kTrue : Kind::kFalse};
  }
  Value Unary(const UnaryExpression& expression) const {
    const auto value = Read(expression.input);
    switch (expression.op) {
      case UnaryOperator::kToBoolean: return Boolean(Truth(value));
      case UnaryOperator::kLogicalNot: return Boolean(!Truth(value));
      case UnaryOperator::kFalseOrZero:
      case UnaryOperator::kTrueOrNonzeroNumber:
        Require(value.kind == Kind::kTrue || value.kind == Kind::kFalse);
        return Boolean((value.kind == Kind::kTrue) == (expression.op == UnaryOperator::kTrueOrNonzeroNumber));
      default: throw Unproved{};
    }
  }
  Value Compare(const BinaryExpression& expression) const {
    const auto left = Read(expression.left).kind;
    const auto right = Read(expression.right).kind;
    const bool strict = expression.op == BinaryOperator::kStrictEqual || expression.op == BinaryOperator::kStrictNotEqual;
    const bool negate = expression.op == BinaryOperator::kNotEqual || expression.op == BinaryOperator::kStrictNotEqual;
    Require(strict || negate || expression.op == BinaryOperator::kEqual);
    bool equal;
    if (left == Kind::kHole || right == Kind::kHole) {
      // The pinned VM never exposes Hole as an exception payload.
      Require((left == Kind::kHole || LanguageValue(left)) && (right == Kind::kHole || LanguageValue(right)));
      equal = left == right;
    } else {
      const auto nullish = [](Kind kind) { return kind == Kind::kUndefined || kind == Kind::kNull; };
      Require((nullish(left) && (nullish(right) || right == Kind::kCallable || right == Kind::kNonCallable)) ||
          (nullish(right) && (left == Kind::kCallable || left == Kind::kNonCallable)));
      equal = left == right || (!strict && nullish(left) && nullish(right));
    }
    return Boolean(equal != negate);
  }
  std::size_t Site(abc::CodeOffset pc) const {
    const auto it = std::lower_bound(body_.instructions.begin(), body_.instructions.end(), pc,
        [](const auto& site, auto key) { return site.offset < key; });
    Require(it != body_.instructions.end() && it->offset == pc);
    return static_cast<std::size_t>(it - body_.instructions.begin());
  }
  bool Backward() const { return end_ && *end_ < input_.begin; }
  bool Inside(std::size_t site) const {
    return site >= input_.begin && (!end_ || Backward() || site < *end_);
  }
  Kind CompletionError() const { return write_failure_ ? Kind::kStepError : ExpectedError(route_); }
  Event CompletionEvent() const {
    if (write_failure_ && (route_ == Route::kPrimitive || route_ == Route::kObject)) return Event::kCheck;
    return ExpectedEvent(route_);
  }
  void AtExit(bool normal) {
    // Project the exhausted path's pure numeric assignments. A copied
    // constant has no external inputs. Any overwritten or path-dependent
    // output disqualifies the projection, even on the exhausted path itself.
    if (normal && same_numbers_) {
      for (const auto& [slot, expected] : numbers_) {
        if (Read(slot) != expected) { same_numbers_ = false; break; }
      }
    }
    const auto& incoming = (write_failure_ || route_ == Route::kStepError) ? input_.abrupt_incoming : input_.normal_aliases;
    for (const auto reg : writes_) {
      const auto before = Initial(reg, route_), after = Read(reg);
      if (before == after) continue;
      // A saved outer value can have been established several steps ago.
      // Compare the actual slots at this close's entry. Earlier writes
      // remain subject to their own normal and exceptional liveness checks.
      if (before.kind == Kind::kExternal && after.kind == Kind::kExternal &&
          Initial(after.external, route_) == after && input_.same_at_entry &&
          input_.same_at_entry(write_failure_ || route_ == Route::kStepError ? input_.abrupt : input_.begin,
              reg, after.external)) continue;
      if (before.kind == Kind::kExternal && after.kind == Kind::kExternal &&
          !incoming.Invalidated(before.external) && !incoming.Invalidated(after.external)) {
        restores_.insert({reg, before.external, after.external, normal});
        continue;
      }
      (normal ? normal_writes_ : abrupt_writes_).insert(reg);
    }
  }
  std::optional<std::size_t> Raise(abc::CodeOffset pc, Kind error) {
    const auto target = dispatch_.Find(pc);
    if (target && target != enclosing_ && Inside(Site(target->handler_pc))) {
      Require(!raised_ && target->region.value < body_.tries.size() && target->handler.value < body_.handlers.size());
      const auto& region = body_.tries[target->region.value];
      Require(region.offset >= body_.instructions[input_.begin].offset &&
          region.handler_count == 1 && !body_.handlers[target->handler.value].type);
      raised_ = true;
      acc_ = {error};
      return Site(target->handler_pc);
    }
    const auto expected = CompletionError();
    Require(expected != Kind::kUnknown && target == enclosing_ && error == expected &&
        event_ == CompletionEvent());
    AtExit(false);
    return std::nullopt;
  }
  void Property(const NamedRead& read) {
    Require(read.lookup == PropertyLookup::kObject && (read.receiver ? Read(*read.receiver) : acc_).kind == Kind::kIterator);
    if (!names_cache_.insert(read.name.value).second) return;
    const auto resolved = abc::ResolvePoolReference(names_.file, names_.header, names_.index, names_.method,
        read.name, abc::PoolEntityKind::kString);
    const auto* reference = std::get_if<abc::PoolReference>(&resolved);
    if (!reference) throw std::get<abc::MetadataError>(resolved);
    const auto text = abc::ReadStringEntity(names_.file, names_.header, reference->offset);
    const auto* name = std::get_if<std::u16string>(&text);
    if (!name) throw std::get<abc::MetadataError>(text);
    Require(*name == u"return");
  }
  // Follow only local copy transport outside the close. Leave all
  // observable operations at the original common continuation.
  std::size_t CopyExit(std::size_t i) {
    std::pmr::set<std::size_t> seen(&memory_);
    while (i < input_.acquisition) {
      Require(seen.insert(i).second);
      const auto lifted = LiftSemanticInstruction(body_.instructions[i], names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<SemanticInstruction>(&lifted);
      if (!instruction || instruction->effects.normal != LanguageEffect::kNone ||
          instruction->effects.exceptional != ExceptionalCompletion::kImpossible) break;
      const auto& operation = instruction->operation;
      if (const auto* jump = std::get_if<JumpOperation>(&operation)) {
        i = Site(jump->target);
        continue;
      }
      if (const auto* assignment = std::get_if<ScalarAssignment>(&operation)) {
        const auto* source = std::get_if<ScalarValue>(&assignment->expression);
        const auto* reg = std::get_if<abc::RegisterId>(&assignment->destination);
        if (!source || !reg || reg->value >= frame_.locals || !std::holds_alternative<abc::RegisterId>(*source)) break;
        slots_.insert_or_assign(*reg, Read(*source));
      } else if (!std::holds_alternative<NoOperation>(operation)) break;
      ++i;
    }
    Require(i < input_.acquisition);
    return i;
  }
  void VerifyRetainedContinuation(std::size_t arrival) {
    if (Backward()) arrival = CopyExit(arrival);
    // Run the retained prefix on the state left by the native pattern. The
    // original close route may have overwritten temporary inputs to this
    // prefix, so its live versions must be compared at its actual exit.
    std::pmr::map<abc::RegisterId, Value> original(&memory_);
    original.swap(slots_);
    // This continuation executes after the retained setup. A bypass may
    // forward one of its values through a different copy. Compare at the
    // actual arrival, where the caller checks which differences are live.
    slots_.insert(numbers_.begin(), numbers_.end());
    const auto accumulator = acc_;
    acc_ = {Kind::kUnknown};
    if (Backward()) Require(CopyExit(*end_) == arrival);
    else for (auto i = *end_; i != arrival;) {
      Require(i >= *end_ && i < arrival && visited_.insert(i).second);
      const auto lifted = LiftSemanticInstruction(body_.instructions[i], names_.header.profile, frame_.registers, &frame_);
      const auto* instruction = std::get_if<SemanticInstruction>(&lifted);
      Require(instruction && instruction->effects.normal == LanguageEffect::kNone &&
          instruction->effects.exceptional == ExceptionalCompletion::kImpossible);
      const auto& operation = instruction->operation;
      auto next = i + 1;
      if (const auto* branch = std::get_if<BranchOperation>(&operation)) {
        if (Truth(Unary(branch->predicate))) next = Site(branch->target);
      } else if (const auto* jump = std::get_if<JumpOperation>(&operation)) {
        next = Site(jump->target);
      } else if (const auto* assignment = std::get_if<ScalarAssignment>(&operation)) {
        const auto* source = std::get_if<ScalarValue>(&assignment->expression);
        Require(source);
        const auto value = Read(*source);
        if (const auto* reg = std::get_if<abc::RegisterId>(&assignment->destination))
          slots_.insert_or_assign(*reg, value);
        else acc_ = value;
      } else Require(std::holds_alternative<NoOperation>(operation));
      i = next;
    }
    if (acc_ != accumulator) accumulator_exits_.insert(arrival);
    for (const auto& [reg, value] : original) {
      if (Read(reg) != value) exit_differences_.push_back({arrival, reg});
    }
    for (const auto& [reg, value] : slots_) {
      if (!original.contains(reg) && Initial(reg, route_) != value)
        exit_differences_.push_back({arrival, reg});
    }
  }
  void Replay(Route route, const ArrayWriteFailureView* write_failure = nullptr) {
    route_ = route;
    write_failure_ = write_failure;
    const bool abrupt = write_failure || route == Route::kStepError;
    event_ = Event::kLookup;
    raised_ = false;
    slots_.clear();
    writes_.clear();
    visited_.clear();
    acc_ = {abrupt ? Kind::kStepError : Kind::kUnknown};
    for (auto i = abrupt ? input_.abrupt : input_.begin;;) {
      Require(i < body_.instructions.size());
      if (!end_ && (i > input_.abrupt || i < input_.begin)) end_ = i;
      if (end_ && (Backward() ? i < input_.acquisition : i >= *end_)) {
        Require(!abrupt && !raised_ && CompletionError() == Kind::kUnknown && event_ == CompletionEvent());
        if (i != *end_) {
          shared_exit_ = false;
          VerifyRetainedContinuation(i);
        } else AtExit(true);
        return;
      }
      Require(Inside(i) && (i != input_.abrupt || abrupt) && visited_.insert(i).second);
      last_ = std::max(last_, i);
      const auto& site = body_.instructions[i];
      const auto lifted = LiftSemanticInstruction(site, names_.header.profile, frame_.registers, &frame_);
      const auto* value = std::get_if<SemanticInstruction>(&lifted);
      Require(value);
      const auto& operation = value->operation;
      // Replay has already accounted for pure transport at each arrival.
      // Never split off an exceptional route or an observable close event.
      if (abrupt || i <= input_.abrupt || value->effects.normal != LanguageEffect::kNone ||
          value->effects.exceptional != ExceptionalCompletion::kImpossible)
        required_end_ = std::max(required_end_, i + 1);
      std::optional<std::size_t> next = i + 1;
      if (const auto* branch = std::get_if<BranchOperation>(&operation)) {
        if (Truth(Unary(branch->predicate))) next = Site(branch->target);
      } else if (const auto* jump = std::get_if<JumpOperation>(&operation)) {
        next = Site(jump->target);
        if (!abrupt && *next > input_.abrupt && (!forward_jump_ || i < *forward_jump_)) forward_jump_ = i;
        if (!abrupt && (*next < input_.acquisition ||
            (*next > input_.abrupt && (!end_ || *next == *end_)))) continuation_jump_ = i;
      } else if (const auto* assignment = std::get_if<ScalarAssignment>(&operation)) {
        const auto* scalar = std::get_if<ScalarValue>(&assignment->expression);
        const auto* unary = std::get_if<UnaryExpression>(&assignment->expression);
        const auto* binary = std::get_if<BinaryExpression>(&assignment->expression);
        Require(scalar || unary || binary);
        if (!binary) Require(value->effects.normal == LanguageEffect::kNone &&
            value->effects.exceptional == ExceptionalCompletion::kImpossible);
        const auto result = scalar ? Read(*scalar) : unary ? Unary(*unary) : Compare(*binary);
        if (route == Route::kDone && !abrupt && result.kind == Kind::kNumber) {
          if (!numeric_sites_.empty() && numeric_sites_.back() >= i) same_numbers_ = false;
          numeric_sites_.push_back(i);
          if (const auto* reg = std::get_if<abc::RegisterId>(&assignment->destination)) {
            if (reg->value >= frame_.locals) same_numbers_ = false;
            numbers_.insert_or_assign(*reg, result);
          }
        }
        if (const auto* reg = std::get_if<abc::RegisterId>(&assignment->destination)) {
          // Declared parameters are writable register storage. Compare their
          // versions at the actual close exits, just as for locals. Hidden
          // ABI slots still require an identity-preserving restore.
          if (reg->value >= frame_.locals && reg->value < frame_.first_parameter.value) {
            Require(scalar && result.kind == Kind::kExternal && result == Read(*reg));
          }
          writes_.insert(*reg);
          slots_.insert_or_assign(*reg, result);
        } else acc_ = result;
      } else if (std::holds_alternative<LoadHole>(operation)) {
        acc_ = {Kind::kHole};
      } else if (const auto* read = std::get_if<NamedRead>(&operation)) {
        Require(!raised_ && event_ == Event::kLookup && event_ != CompletionEvent());
        Property(*read);
        event_ = Event::kCall;
        if (route == Route::kLookupError) next = Raise(site.offset, Kind::kLookupError);
        else if (route == Route::kMissing) acc_ = {Kind::kUndefined};
        else if (route == Route::kNull) acc_ = {Kind::kNull};
        else if (route == Route::kNonCallable) acc_ = {Kind::kNonCallable};
        else acc_ = {Kind::kCallable};
      } else if (const auto* call = std::get_if<ReceiverCall>(&operation)) {
        Require(!raised_ && event_ == Event::kCall && event_ != CompletionEvent() &&
            call->form == CallArgumentForm::kRegisters && call->Count() == 0 &&
            Read(call->receiver).kind == Kind::kIterator);
        const auto method = Read(call->callee).kind;
        Require(method == Kind::kCallable || method == Kind::kNonCallable);
        event_ = Event::kCheck;
        if (method == Kind::kNonCallable) next = Raise(site.offset, Kind::kTypeError);
        else if (route == Route::kCallError) next = Raise(site.offset, Kind::kCallError);
        else acc_ = {route == Route::kPrimitive ? Kind::kPrimitive : Kind::kObject};
      } else if (const auto* check = std::get_if<ObjectCheck>(&operation)) {
        Require(!raised_ && event_ == Event::kCheck && event_ != CompletionEvent());
        const auto result = Read(check->value).kind;
        Require(result == Kind::kObject || result == Kind::kPrimitive);
        event_ = Event::kComplete;
        if (result == Kind::kPrimitive) next = Raise(site.offset, Kind::kTypeError);
      } else if (const auto* thrown = std::get_if<ThrowOperation>(&operation)) {
        Require(thrown->kind == ThrowKind::kValue);
        next = Raise(site.offset, Read(thrown->value).kind);
      } else Require(std::holds_alternative<NoOperation>(operation));
      if (!next) return;
      i = *next;
    }
  }

  void CheckAccumulator() {
    // Close has no language result. The continuation may start with register
    // copies before defining acc; prove deadness on its actual normal edges.
    std::pmr::vector<std::size_t> pending(&memory_);
    pending.push_back(*end_);
    pending.insert(pending.end(), accumulator_exits_.begin(), accumulator_exits_.end());
    visited_.clear();
    while (!pending.empty()) {
      const auto i = pending.back();
      pending.pop_back();
      Require(i < body_.instructions.size());
      if (!visited_.insert(i).second) continue;
      const auto& site = body_.instructions[i];
      const auto lifted = LiftRegisterEffect(site.decoded, frame_.registers);
      const auto* effect = std::get_if<RegisterEffect>(&lifted);
      Require(effect);
      for (std::size_t read = 0; read < effect->read_count; ++read)
        Require(!std::holds_alternative<Accumulator>(effect->reads[read]));
      if (effect->write && std::holds_alternative<Accumulator>(*effect->write)) continue;
      const auto control = abc::GetControlTransfer(site.decoded.opcode);
      Require(control && *control != abc::ControlTransfer::kSuspend);
      if (*control == abc::ControlTransfer::kBranch || *control == abc::ControlTransfer::kFallthrough)
        pending.push_back(i + 1);
      if (*control == abc::ControlTransfer::kBranch || *control == abc::ControlTransfer::kJump) {
        Require(site.branch_target.has_value());
        pending.push_back(Site(*site.branch_target));
      }
    }
  }
  void IndexRegions(std::size_t fold_end) {
    const auto begin = body_.instructions[input_.begin].offset;
    const auto end = body_.instructions[fold_end].offset;
    auto span = std::lower_bound(dispatch_.spans.begin(), dispatch_.spans.end(), begin,
        [](const auto& item, auto pc) { return item.end <= pc; });
    for (; span != dispatch_.spans.end() && span->begin < end; ++span) {
      const auto target = span->target;
      const auto handler = Site(target.handler_pc);
      if (handler < input_.begin || handler >= fold_end) continue;
      Require(target.region.value < body_.tries.size());
      const auto& region = body_.tries[target.region.value];
      Require(region.offset >= begin && std::uint64_t(region.offset.value) + region.length <= end.value &&
          region.handler_count == 1 && target.handler.value < body_.handlers.size() &&
          !body_.handlers[target.handler.value].type);
      regions_.insert(target.region.value);
    }
  }

  const abc::MethodBody& body_;
  const abc::FrameLayout& frame_;
  const GeneratorNames& names_;
  const ExceptionDispatch& dispatch_;
  ArrayCloseInput input_;
  bool rest_;
  const ArrayWriteFailureView* write_failure_ = nullptr;
  std::pmr::memory_resource& memory_ = *std::pmr::new_delete_resource();
  std::pmr::map<abc::RegisterId, Value> slots_;
  std::pmr::set<std::size_t> visited_;
  std::pmr::set<abc::RegisterId> writes_, normal_writes_, abrupt_writes_;
  std::pmr::set<std::size_t> regions_;
  std::pmr::set<std::uint32_t> names_cache_;
  std::pmr::vector<ArrayCloseExitDifference> exit_differences_;
  std::pmr::set<ArrayCloseRestore> restores_;
  std::pmr::set<std::size_t> accumulator_exits_{&memory_};
  std::pmr::vector<std::size_t> numeric_sites_{&memory_};
  std::pmr::map<abc::RegisterId, Value> numbers_{&memory_};
  bool same_numbers_ = true;
  std::optional<std::size_t> end_;
  std::optional<std::size_t> continuation_jump_;
  std::optional<std::size_t> forward_jump_;
  std::size_t required_end_ = 0;
  std::size_t last_ = 0;
  bool shared_exit_ = true;
  std::optional<DispatchTarget> enclosing_;
  Value acc_{Kind::kUnknown};
  Route route_ = Route::kDone;
  Event event_ = Event::kLookup;
  bool raised_ = false;
};
}  // namespace

std::optional<ArrayCloseProof> ProveArrayPatternClose(const abc::MethodBody& body,
    const abc::FrameLayout& frame, const GeneratorNames& names,
    const analysis::ExceptionDispatch& dispatch, ArrayCloseInput input) {
  try {
    return CloseReplay(body, frame, names, dispatch, input).Prove();
  } catch (const Unproved&) {
    return {};
  }
}
std::optional<ArrayCloseProof> ProveArrayPatternRestClose(const abc::MethodBody& body,
    const abc::FrameLayout& frame, const GeneratorNames& names,
    const analysis::ExceptionDispatch& dispatch, ArrayCloseInput input) {
  try {
    // A store handled by the step handler shares the proved StepError state.
    // Only a store that leaves the iterator active needs a separate arm.
    Require(!input.exhausted_write_failure);
    return CloseReplay(body, frame, names, dispatch, input, true).Prove();
  } catch (const Unproved&) { return {}; }
}

}  // namespace abcd::source

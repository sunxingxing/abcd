// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generator_delegate_flow.h"

#include <algorithm>
#include <array>
#include <map>
#include <memory_resource>
#include <set>
#include <stdexcept>
#include <string_view>

#include "abcd/abc/string_entity.h"
#include "abcd/analysis/coroutine.h"
#include "method_timing.h"
#include "register_copy_facts.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = FunctionEmitError;
using Mode = CoroutineResumeMode;
using abc::RegisterId;
using Offset = abc::CodeOffset;

void Require(bool condition) {
  if (!condition) throw Error::kKind;
}

enum class Value : std::uint8_t {
  kUnknown, kState, kIterator, kNext, kThrow, kReturn, kClose, kPayload,
  kResumeMode, kResult, kCloseResult, kDone, kValue, kException, kHole,
  kUndefined, kTrue, kFalse, kReturnMode, kThrowMode, kNextMode,
  kAwaitableResult, kAwaitableClose, kAwaitedValue, kUnawaitedReturn,
  kAwaitSuspension, kAwaitRejection, kSettlement,
};
enum class Name { kNext, kThrow, kReturn, kDone, kValue };
enum class Close { kAbsent, kPresent, kLookupThrows, kCallThrows };
enum class WalkTo { kEffect, kFeedback, kReturn };
constexpr std::array kModes{Mode::kNext, Mode::kThrow, Mode::kReturn};

Value ModeValue(std::int32_t mode) {
  if (mode == static_cast<std::int32_t>(Mode::kNext)) return Value::kNextMode;
  if (mode == static_cast<std::int32_t>(Mode::kThrow)) return Value::kThrowMode;
  if (mode == static_cast<std::int32_t>(Mode::kReturn)) return Value::kReturnMode;
  return Value::kUnknown;
}
bool IsMode(Value value) {
  return value == Value::kNextMode || value == Value::kThrowMode || value == Value::kReturnMode;
}
Value Bool(bool value) { return value ? Value::kTrue : Value::kFalse; }

struct Path {
  Path(std::size_t at, std::pmr::memory_resource* memory)
      : at(at), registers(memory), visited(memory), writes(memory) {}
  Path(const Path& other, std::pmr::memory_resource* memory)
      : at(other.at), acc(other.acc), registers(other.registers, memory),
        visited(other.visited, memory), writes(other.writes, memory),
        mode(other.mode), done(other.done), track_entry(other.track_entry),
        acc_written(other.acc_written), previous(other.previous), arrival(other.arrival),
        original_reads(other.original_reads), trace_tail(other.trace_tail) {}
  std::size_t at;
  Value acc = Value::kUnknown;
  std::pmr::map<RegisterId, Value> registers;
  std::pmr::set<std::size_t> visited;
  std::pmr::set<RegisterId> writes;
  Mode mode = Mode::kNext;
  bool done = false;
  bool track_entry = false;
  bool acc_written = false;
  std::optional<std::size_t> previous;
  std::optional<ExceptionArcKind> arrival;
  struct OriginalRead {
    SsaValueId value;
    Value meaning;
  };
  std::span<const OriginalRead> original_reads;
  bool trace_tail = false;
};

class DelegateFlow {
 public:
  DelegateFlow(const abc::MethodBody& body, std::size_t begin, std::size_t limit,
      RegisterId state, const abc::FrameLayout& frame, const GeneratorNames& names,
      const ExceptionFlow& flow, const ExceptionDispatch& dispatch,
      const ExceptionSsa& ssa, std::span<DelegateModeFact> constants,
      YieldExecution execution, DelegateOrigins* origins = nullptr)
      : body_(body), begin_(begin), limit_(limit), state_(state), frame_(frame),
        names_(names), flow_(flow), dispatch_(dispatch), ssa_(ssa),
        constants_(constants), execution_(execution), origins_(origins), visited_(&memory_),
        initial_prefix_(&memory_), entry_reads_(&memory_), names_cache_(&memory_),
        tail_rejections_(&memory_) {}

  DelegateProofResult Prove();
  DelegateReturnTail ProveTail(const DelegateReturnPort&, CompletionEdge);

 private:
  const abc::BodyInstruction& Site(std::size_t at) const {
    Require(at >= begin_ && at < limit_);
    return body_.instructions[at];
  }
  std::size_t At(Offset target) const;
  bool Asynchronous() const { return execution_ == YieldExecution::kAsynchronous; }
  void Visit(Path&);
  Value Read(Path&, const ScalarSlot&);
  Value Read(Path&, const ScalarValue&);
  bool IsState(Path&, const ScalarSlot&);
  Value ReadOriginal(const Path&, const ScalarSlot&);
  Value OriginalConstant(std::size_t at, RegisterId);
  void Write(Path&, const ScalarSlot&, Value);
  void NextEffect(Path&, WalkTo = WalkTo::kEffect);
  std::optional<bool> Compare(Path&, const BinaryExpression&);
  void Property(Path&, Value receiver, Name, Value result, bool close = false);
  void Invoke(Path&, Value callee, std::optional<Value> payload, Value result, bool close = false);
  void Guard(Path&, Value);
  void Return(Path&, Value, bool without_method = false);
  std::size_t FinishReturn(Path&, Value);
  void OpenReturn(const Path&, Value, bool without_method, bool pending_await);
  void ProveReturnTransport(DelegateReturnPort&, std::size_t end);
  void Throw(Path&, bool missing, Value reason = Value::kException, bool closing = false);
  void ObserveEffect(Path&, bool close);
  void EnterCatch(Path&);
  void Start(Path&);
  void ReadResume(Path&, CoroutineReadKind, Value);
  void Resume(Path&, Mode = Mode::kNext, bool rejected_return = false);
  void Await(Path&, Value operand, Value result, std::optional<Value> rejection, bool closing);
  void AwaitWithThrow(Path&, Value operand, Value result, bool closing = false);
  std::size_t Settle(Path&, Value payload, bool done);
  void Iterate(Path&, Value payload, bool present = true);
  void MissingThrow(Path&, Close);
  Name PropertyName(abc::PoolIndex);

  const abc::MethodBody& body_;
  std::size_t begin_, limit_;
  RegisterId state_;
  const abc::FrameLayout& frame_;
  const GeneratorNames& names_;
  const ExceptionFlow& flow_;
  const ExceptionDispatch& dispatch_;
  const ExceptionSsa& ssa_;
  std::span<DelegateModeFact> constants_;
  YieldExecution execution_;
  DelegateOrigins* origins_;
  std::pmr::memory_resource& memory_ = *std::pmr::new_delete_resource();
  std::pmr::set<std::size_t> visited_, initial_prefix_;
  std::pmr::set<RegisterId> entry_reads_;
  std::pmr::map<std::size_t, std::optional<ExceptionArcKind>> decisions_{&memory_};
  std::pmr::map<abc::PoolIndex, Name> names_cache_;
  std::pmr::set<CompletionExit> tail_rejections_;
  bool reads_entry_accumulator_ = false;
  std::optional<std::size_t> suspend_, resume_, resume_mode_, result_store_, mode_store_;
  std::optional<std::size_t> feedback_, loop_, continuation_, reject_;
  std::optional<DispatchTarget> close_;
  std::optional<DelegateReturnPort::Dispatch> return_dispatch_;
  std::optional<DelegateReturnPort> without_method_, completed_method_;
  RegisterId iterator_{}, result_{}, mode_{};
};

std::size_t DelegateFlow::At(Offset target) const {
  const auto first = body_.instructions.begin() + begin_;
  const auto last = body_.instructions.begin() + limit_;
  const auto at = std::lower_bound(first, last, target,
      [](const auto& site, auto pc) { return site.offset < pc; });
  Require(at != last && at->offset == target);
  return static_cast<std::size_t>(at - body_.instructions.begin());
}

void DelegateFlow::Visit(Path& path) {
  Site(path.at);
  Require(path.visited.insert(path.at).second);
  visited_.insert(path.at);
  path.previous = path.at;
  path.arrival.reset();
}

Value DelegateFlow::OriginalConstant(std::size_t at, RegisterId reg) {
  const auto values = ssa_.Values();
  const auto read = [&](std::size_t site, const ScalarSlot& slot) {
    for (const auto& use : ssa_.Reads(OriginalNode(flow_, site, ExceptionPhase::kBefore))) {
      const auto& actual = values[use.value.value].slot;
      if (const auto* requested = std::get_if<RegisterId>(&slot)) {
        if (const auto* current = std::get_if<RegisterId>(&actual); current && *current == *requested)
          return std::optional{use.value};
      } else if (std::holds_alternative<Accumulator>(actual)) {
        return std::optional{use.value};
      }
    }
    return std::optional<SsaValueId>{};
  };
  const auto root = read(at, reg);
  if (!root) return Value::kUnknown;
  const auto known = [](DelegateModeFact fact) {
    switch (fact) {
      case DelegateModeFact::kReturn: return Value::kReturnMode;
      case DelegateModeFact::kThrow: return Value::kThrowMode;
      case DelegateModeFact::kNext: return Value::kNextMode;
      case DelegateModeFact::kTrue: return Value::kTrue;
      case DelegateModeFact::kFalse: return Value::kFalse;
      case DelegateModeFact::kUnseen:
      case DelegateModeFact::kUnproved: return Value::kUnknown;
    }
    std::terminate();
  };
  auto& answer = constants_[root->value];
  if (answer != DelegateModeFact::kUnseen) return known(answer);
  answer = DelegateModeFact::kUnproved;
  std::pmr::set<SsaValueId> seen(&memory_);
  std::pmr::vector<SsaValueId> pending(&memory_);
  const auto push = [&](SsaValueId value) { if (seen.insert(value).second) pending.push_back(value); };
  push(*root);
  Value result = Value::kUnknown;
  for (std::size_t i = 0; i < pending.size(); ++i) {
    const auto id = pending[i];
    Value literal = Value::kUnknown;
    if (id != *root && constants_[id.value] != DelegateModeFact::kUnseen) {
      literal = known(constants_[id.value]);
    } else if (const auto* def = std::get_if<InstructionValue>(&values[id.value].origin)) {
      const auto& definition = flow_.nodes[def->instruction.value];
      if (definition.phase != ExceptionPhase::kCommit) return Value::kUnknown;
      const auto site = definition.instruction.value;
      // Optimized code can load a mode or settlement flag outside the tail
      // and preserve it through the original copies and phi inputs.
      const auto* assignment = std::get_if<ScalarAssignment>(&flow_.instructions[site].operation);
      const auto* value = assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
      if (const auto* integer = value ? std::get_if<IntegerLiteral>(value) : nullptr) {
        literal = ModeValue(integer->value);
      } else if (const auto* special = value ? std::get_if<SpecialValue>(value) : nullptr) {
        if (*special == SpecialValue::kTrue || *special == SpecialValue::kFalse)
          literal = Bool(*special == SpecialValue::kTrue);
      } else {
        std::optional<SsaValueId> source;
        if (const auto* r = value ? std::get_if<RegisterId>(value) : nullptr) source = read(site, *r);
        else if (value && std::holds_alternative<Accumulator>(*value)) source = read(site, Accumulator{});
        if (!source) return Value::kUnknown;
        push(*source);
        continue;
      }
    } else if (std::holds_alternative<PhiValue>(values[id.value].origin)) {
      const auto inputs = ssa_.Inputs(id);
      if (inputs.empty()) return Value::kUnknown;
      for (const auto& input : inputs) push(input.value);
      continue;
    }
    if (literal == Value::kUnknown || (result != Value::kUnknown && literal != result))
      return Value::kUnknown;
    result = literal;
  }
  const auto fact = [&] {
    switch (result) {
      case Value::kReturnMode: return DelegateModeFact::kReturn;
      case Value::kThrowMode: return DelegateModeFact::kThrow;
      case Value::kNextMode: return DelegateModeFact::kNext;
      case Value::kTrue: return DelegateModeFact::kTrue;
      case Value::kFalse: return DelegateModeFact::kFalse;
      default: return DelegateModeFact::kUnproved;
    }
  }();
  if (fact != DelegateModeFact::kUnproved)
    for (auto value : seen) constants_[value.value] = fact;
  return result;
}

bool SameSlot(const ScalarSlot& left, const ScalarSlot& right) {
  const auto* a = std::get_if<RegisterId>(&left);
  const auto* b = std::get_if<RegisterId>(&right);
  return a ? b && *a == *b : !b;
}

bool DelegateFlow::IsState(Path& path, const ScalarSlot& slot) {
  const auto value = Read(path, slot);
  if (value == Value::kState) return true;
  if (value != Value::kUnknown || !origins_ || Asynchronous()) return false;
  // A catch may receive the original generator via a saved copy or phi.
  // Check the particular SSA use, never the recycled physical slot.
  for (const auto& use : ssa_.Reads(OriginalNode(flow_, path.at, ExceptionPhase::kBefore))) {
    if (!SameSlot(ssa_.Values()[use.value.value].slot, slot)) continue;
    auto& facts = origins_->values;
    if (facts.empty()) facts = ProveGeneratorOrigins(body_, frame_, flow_, ssa_, origins_->creation);
    return use.value.value < facts.size() && facts[use.value.value].kind == GeneratorOriginKind::kGenerator;
  }
  return false;
}

Value DelegateFlow::ReadOriginal(const Path& path, const ScalarSlot& slot) {
  if (path.original_reads.empty()) return Value::kUnknown;
  for (const auto& use : ssa_.Reads(OriginalNode(flow_, path.at, ExceptionPhase::kBefore))) {
    if (!SameSlot(ssa_.Values()[use.value.value].slot, slot)) continue;
    const auto read = std::ranges::lower_bound(path.original_reads, use.value, {}, &Path::OriginalRead::value);
    if (read != path.original_reads.end() && read->value == use.value) return read->meaning;
  }
  return Value::kUnknown;
}

Value DelegateFlow::Read(Path& path, const ScalarSlot& slot) {
  const auto* reg = std::get_if<RegisterId>(&slot);
  if (!reg) {
    if (path.track_entry && !path.acc_written) reads_entry_accumulator_ = true;
    return path.acc == Value::kUnknown ? ReadOriginal(path, slot) : path.acc;
  }
  if (path.track_entry && !path.writes.contains(*reg)) entry_reads_.insert(*reg);
  const auto value = path.registers.find(*reg);
  if (value != path.registers.end() && value->second != Value::kUnknown) return value->second;
  if (const auto original = ReadOriginal(path, slot); original != Value::kUnknown) return original;
  if (value != path.registers.end()) return Value::kUnknown;
  // Prove the reaching value at this read. The allocator can reuse the
  // constant's slot on a terminal path without affecting this definition.
  const auto constant = OriginalConstant(path.at, *reg);
  return path.trace_tail || IsMode(constant) ? constant : Value::kUnknown;
}

Value DelegateFlow::Read(Path& path, const ScalarValue& value) {
  if (const auto* reg = std::get_if<RegisterId>(&value)) return Read(path, ScalarSlot{*reg});
  if (std::holds_alternative<Accumulator>(value)) return Read(path, ScalarSlot{Accumulator{}});
  if (const auto* integer = std::get_if<IntegerLiteral>(&value)) return ModeValue(integer->value);
  if (const auto* special = std::get_if<SpecialValue>(&value)) {
    if (*special == SpecialValue::kUndefined) return Value::kUndefined;
    if (*special == SpecialValue::kTrue || *special == SpecialValue::kFalse)
      return Bool(*special == SpecialValue::kTrue);
  }
  return Value::kUnknown;
}

void DelegateFlow::Write(Path& path, const ScalarSlot& dest, Value value) {
  if (const auto* reg = std::get_if<RegisterId>(&dest)) {
    // A terminal sync path can recycle the state slot. Track the new
    // binding, so every later coroutine use must still prove kState.
    // Synchronous delegation uses definition-level privacy. The allocator
    // can reuse dead incoming slots too. Retained reads still require the
    // original SSA version, including reads reached via a handler.
    Require(reg->value < frame_.registers &&
        (!Asynchronous() || (reg->value < frame_.locals && *reg != state_)));
    if (path.track_entry) path.writes.insert(*reg);
    path.registers.insert_or_assign(*reg, value);
    if (value == Value::kPayload && resume_ && path.at > *resume_ && !result_store_) {
      result_store_ = path.at;
      result_ = *reg;
    }
    if (value == Value::kResumeMode && resume_mode_ && path.at > *resume_mode_ && !mode_store_) {
      mode_store_ = path.at;
      mode_ = *reg;
    }
  } else {
    path.acc = value;
    path.acc_written = true;
  }
}

std::optional<bool> DelegateFlow::Compare(Path& path, const BinaryExpression& binary) {
  auto left = Read(path, binary.left), right = Read(path, binary.right);
  const auto mode = [&](Value value) {
    return value == Value::kResumeMode ? ModeValue(static_cast<std::int32_t>(path.mode)) : value;
  };
  left = mode(left); right = mode(right);
  if (IsMode(left) && IsMode(right)) {
    if (binary.op == BinaryOperator::kEqual || binary.op == BinaryOperator::kStrictEqual)
      return left == right;
    if (binary.op == BinaryOperator::kNotEqual || binary.op == BinaryOperator::kStrictNotEqual)
      return left != right;
    return {};
  }
  const auto other = [&](Value value) { return left == value ? right : left; };
  if (binary.op == BinaryOperator::kEqual && (left == Value::kUndefined || right == Value::kUndefined)) {
    const auto operand = other(Value::kUndefined);
    if (operand == Value::kUndefined || operand == Value::kReturn ||
        operand == Value::kThrow || operand == Value::kClose) return operand == Value::kUndefined;
  }
  if (binary.op == BinaryOperator::kNotEqual && (left == Value::kHole || right == Value::kHole)) {
    const auto operand = other(Value::kHole);
    if (operand == Value::kHole || operand == Value::kException) return operand != Value::kHole;
  }
  return {};
}

void DelegateFlow::NextEffect(Path& path, WalkTo boundary) {
  while (true) {
    const auto at = path.at;
    if (Asynchronous() && boundary == WalkTo::kFeedback &&
        (loop_ ? *loop_ == at : initial_prefix_.contains(at))) {
      loop_ = at;
      if (!feedback_) feedback_ = path.previous;
      return;
    }
    const auto& site = Site(at);
    const auto& op = flow_.instructions[at].operation;
    if (const auto* jump = std::get_if<JumpOperation>(&op)) {
      Visit(path);
      path.at = At(jump->target);
      if (boundary == WalkTo::kFeedback && !Asynchronous() && path.at < at) {
        Require(!feedback_ || (*feedback_ == at && *loop_ == path.at));
        feedback_ = at; loop_ = path.at;
        return;
      }
      continue;
    }
    if (const auto* branch = std::get_if<BranchOperation>(&op)) {
      const auto value = Read(path, branch->predicate.input);
      if (boundary == WalkTo::kReturn && value != Value::kTrue && value != Value::kFalse) return;
      Require(value == Value::kTrue || value == Value::kFalse);
      const auto predicate = branch->predicate.op;
      Require(predicate == UnaryOperator::kFalseOrZero || predicate == UnaryOperator::kTrueOrNonzeroNumber);
      Visit(path);
      const bool taken = (value == Value::kTrue) == (predicate == UnaryOperator::kTrueOrNonzeroNumber);
      path.arrival = taken ? ExceptionArcKind::kTaken : ExceptionArcKind::kFallthrough;
      const auto [decision, inserted] = decisions_.try_emplace(at, path.arrival);
      if (!inserted && decision->second != path.arrival) decision->second.reset();
      path.at = taken ? At(branch->target) : at + 1;
      if (boundary == WalkTo::kReturn) return_dispatch_ = DelegateReturnPort::Dispatch{at, path.at};
      continue;
    }
    if (const auto* scalar = std::get_if<ScalarAssignment>(&op)) {
      Value value = Value::kUnknown;
      if (const auto* copy = std::get_if<ScalarValue>(&scalar->expression)) {
        Require(scalar->completion == CompletionEffect::kNormal);
        value = Read(path, *copy);
      } else if (const auto* binary = std::get_if<BinaryExpression>(&scalar->expression)) {
        const auto test = Compare(path, *binary);
        if (boundary == WalkTo::kReturn && !test) return;
        Require(test.has_value());
        value = Bool(*test);
      } else if (const auto* unary = std::get_if<UnaryExpression>(&scalar->expression)) {
        const auto input = Read(path, unary->input);
        const bool truth_test = unary->op == UnaryOperator::kToBoolean || unary->op == UnaryOperator::kLogicalNot;
        const bool proved = truth_test && (input == Value::kTrue || input == Value::kFalse ||
            input == Value::kDone || input == Value::kUndefined);
        if (boundary == WalkTo::kReturn && !proved) return;
        Require(proved);
        const auto truth = input == Value::kDone ? path.done : input == Value::kTrue;
        value = Bool(truth == (unary->op == UnaryOperator::kToBoolean));
      } else return;
      Visit(path);
      Write(path, scalar->destination, value);
    } else if (std::holds_alternative<LoadHole>(op)) {
      Visit(path); Write(path, Accumulator{}, Value::kHole);
    } else if (site.decoded.opcode == abc::Opcode::kNOP) {
      Visit(path);
    } else return;
    ++path.at;
  }
}

Name DelegateFlow::PropertyName(abc::PoolIndex index) {
  if (const auto known = names_cache_.find(index); known != names_cache_.end()) return known->second;
  const auto resolved = abc::ResolvePoolReference(names_.file, names_.header, names_.index, names_.method,
      index, abc::PoolEntityKind::kString);
  const auto* reference = std::get_if<abc::PoolReference>(&resolved);
  if (!reference) throw std::get<abc::MetadataError>(resolved);
  const auto read = abc::ReadStringEntity(names_.file, names_.header, reference->offset);
  const auto* text = std::get_if<std::u16string>(&read);
  if (!text) throw std::get<abc::MetadataError>(read);
  constexpr std::array<std::pair<std::u16string_view, Name>, 5> names{{
      {u"next", Name::kNext}, {u"throw", Name::kThrow}, {u"return", Name::kReturn},
      {u"done", Name::kDone}, {u"value", Name::kValue}}};
  const auto match = std::ranges::find_if(names, [&](const auto& item) { return item.first == *text; });
  Require(match != names.end());
  names_cache_.emplace(index, match->second);
  return match->second;
}

void DelegateFlow::ObserveEffect(Path& path, bool closing) {
  Visit(path);
  const auto target = dispatch_.Find(Site(path.at).offset);
  if (path.trace_tail) {
    const auto before = OriginalNode(flow_, path.at, ExceptionPhase::kBefore);
    const auto& node = flow_.nodes[before.value];
    Require(!closing && node.exception && node.exception->target == target);
    if (!target) {
      tail_rejections_.insert(CompletionCallerExit{before});
    } else {
      const auto arcs = std::span(node.successors).first(node.successor_count);
      const auto thrown = std::ranges::find(arcs, ExceptionArcKind::kException, &ExceptionArc::kind);
      Require(thrown != arcs.end());
      tail_rejections_.insert(CompletionEdge{before, static_cast<std::uint8_t>(thrown - arcs.begin())});
    }
  } else if (closing) {
    Require(target && target != dispatch_.Find(Site(begin_).offset));
    Require(!close_ || *close_ == *target);
    close_ = target;
  } else {
    Require(target == dispatch_.Find(Site(begin_).offset));
  }
}

void DelegateFlow::Property(Path& path, Value receiver, Name name, Value result, bool closing) {
  NextEffect(path);
  const auto* read = std::get_if<NamedRead>(&flow_.instructions[path.at].operation);
  Require(read && read->lookup == PropertyLookup::kObject && PropertyName(read->name) == name);
  const auto slot = read->receiver ? ScalarSlot{*read->receiver} : ScalarSlot{Accumulator{}};
  Require(Read(path, slot) == receiver);
  ObserveEffect(path, closing);
  Write(path, Accumulator{}, result);
  ++path.at;
}

void DelegateFlow::Invoke(Path& path, Value callee, std::optional<Value> payload, Value result, bool closing) {
  NextEffect(path);
  const auto* call = std::get_if<ReceiverCall>(&flow_.instructions[path.at].operation);
  Require(call && call->Count() == payload.has_value() && Read(path, call->callee) == callee &&
      Read(path, ScalarSlot{call->receiver}) == Value::kIterator);
  if (payload) {
    const auto argument = call->At(0);
    Require(argument && Read(path, ScalarSlot{*argument}) == *payload);
  }
  if (Asynchronous() && initial_prefix_.empty()) initial_prefix_ = path.visited;
  ObserveEffect(path, closing);
  iterator_ = call->receiver;
  Write(path, Accumulator{}, result);
  ++path.at;
}

void DelegateFlow::Guard(Path& path, Value value) {
  NextEffect(path);
  const auto* guard = std::get_if<ObjectCheck>(&flow_.instructions[path.at].operation);
  Require(guard && Read(path, ScalarSlot{guard->value}) == value);
  ObserveEffect(path, false);
  ++path.at;
}

void DelegateFlow::OpenReturn(const Path& path, Value value, bool without_method, bool pending_await) {
  auto& port = without_method ? without_method_ : completed_method_;
  Require(!port && path.previous);
  // Match the actual Commit-to-Before edge. A coincident target may still
  // carry different predicate outcomes and SSA phi arms.
  const auto source = OriginalNode(flow_, *path.previous, ExceptionPhase::kCommit);
  const auto target = OriginalNode(flow_, path.at, ExceptionPhase::kBefore);
  const auto& from = flow_.nodes[source.value];
  std::optional<CompletionEdge> edge;
  for (std::uint8_t i = 0; i < from.successor_count; ++i) {
    const auto& arc = from.successors[i];
    if (arc.target != target || (path.arrival && arc.kind != *path.arrival)) continue;
    Require(!edge);
    edge = CompletionEdge{source, i};
  }
  Require(edge.has_value());
  const auto count = [&](Value wanted) {
    return static_cast<std::size_t>(std::ranges::count_if(path.registers, [&](const auto& binding) {
      return binding.second == wanted;
    })) + (path.acc == wanted);
  };
  const auto payload = count(value), state = count(Value::kState);
  port = DelegateReturnPort{*edge, Site(path.at).offset, {}, pending_await};
  port->dispatch = return_dispatch_;
  port->payload.reserve(payload);
  port->state.reserve(state);
  if (path.acc == value) port->payload.emplace_back(Accumulator{});
  if (path.acc == Value::kState) port->state.emplace_back(Accumulator{});
  for (const auto& [slot, binding] : path.registers) {
    if (binding == value) port->payload.emplace_back(slot);
    if (binding == Value::kState) port->state.emplace_back(slot);
  }
}

void DelegateFlow::ProveReturnTransport(DelegateReturnPort& port, std::size_t end) {
  std::pmr::vector<RegisterTransportRead> reads(&memory_);
  for (auto i = begin_; i < end; ++i) {
    const auto& code = body_.instructions[i].decoded;
    std::optional<ScalarSlot> slot;
    if (!Asynchronous()) {
      if (const auto* ret = std::get_if<ReturnOperation>(&flow_.instructions[i].operation)) {
        if (const auto* reg = std::get_if<abc::RegisterId>(&ret->value)) slot = *reg;
        else if (std::holds_alternative<Accumulator>(ret->value)) slot = Accumulator{};
      }
    } else if (port.pending_await) {
      const auto lifted = LiftCoroutineInstruction(code, frame_.registers);
      if (const auto* wait = std::get_if<CoroutineTransfer>(&lifted);
          wait && wait->kind == CoroutineTransferKind::kAwait)
        slot = wait->value;
    } else if (const auto settle = LiftGeneratorResolution(code, frame_.registers)) {
      slot = settle->payload;
    }
    if (slot) reads.push_back({OriginalNode(flow_, i, ExceptionPhase::kBefore), *slot});
  }
  const auto values = ProveRegisterValueTransport(body_, frame_, flow_, ssa_, port.edge, port.payload,
      begin_, end, reads, Asynchronous() ? nullptr : &port.exits);
  const auto count = static_cast<std::size_t>(std::ranges::count_if(values, [](const auto& value) {
    return value.has_value();
  }));
  port.transported.reserve(count);
  for (std::size_t i = 0; i < reads.size(); ++i)
    if (values[i]) port.transported.push_back({reads[i].before, *values[i]});
}

void DelegateFlow::Return(Path& path, Value value, bool without_method) {
  return_dispatch_.reset();
  if (Asynchronous()) {
    // ControlFlowChangeReturn can execute the surrounding loop or finalizer
    // before the absent-method arm's final wait or either arm's settlement.
    // Seal only the known protocol prefix, carrying the actual pending value.
    if (without_method) {
      NextEffect(path, WalkTo::kReturn);
      const auto lifted = LiftCoroutineInstruction(Site(path.at).decoded, frame_.registers);
      const auto* awaited = std::get_if<CoroutineTransfer>(&lifted);
      if (!awaited || awaited->kind != CoroutineTransferKind::kAwait ||
          Read(path, awaited->state) != Value::kState || Read(path, awaited->value) != value) {
        OpenReturn(path, value, true, true);
        return;
      }
      AwaitWithThrow(path, value, value);
    }
    NextEffect(path, WalkTo::kReturn);
    if (Site(path.at).decoded.opcode != abc::Opcode::kSETGENERATORSTATE_IMM8) {
      OpenReturn(path, value, without_method, false);
      return;
    }
    Settle(path, value, true);
    value = Value::kSettlement;
  } else {
    NextEffect(path, WalkTo::kReturn);
    if (!std::holds_alternative<ReturnOperation>(flow_.instructions[path.at].operation)) {
      OpenReturn(path, value, without_method, false);
      return;
    }
  }
  (void)FinishReturn(path, value);
}

std::size_t DelegateFlow::FinishReturn(Path& path, Value value) {
  NextEffect(path);
  Visit(path);
  const auto* ret = std::get_if<ReturnOperation>(&flow_.instructions[path.at].operation);
  Require(ret && Read(path, ret->value) == value);
  return path.at;
}

void DelegateFlow::Throw(Path& path, bool missing, Value reason, bool closing) {
  NextEffect(path);
  const auto* op = std::get_if<ThrowOperation>(&flow_.instructions[path.at].operation);
  Require(op && (missing ? Site(path.at).decoded.opcode == abc::Opcode::kTHROW_NOTEXISTS_PREF_NONE
      : op->kind == ThrowKind::kValue && Read(path, op->value) == reason));
  ObserveEffect(path, closing);
  if (missing) {
    Require(!reject_ || *reject_ == path.at);
    reject_ = path.at;
  }
}

void DelegateFlow::EnterCatch(Path& path) {
  Require(close_.has_value());
  path.at = At(close_->handler_pc);
  Write(path, Accumulator{}, Value::kException);
}

void DelegateFlow::Start(Path& path) {
  Visit(path);
  const auto* acquire = std::get_if<AcquireIterator>(&flow_.instructions[path.at].operation);
  Require(acquire && acquire->mode == (Asynchronous() ? IteratorMode::kAsync : IteratorMode::kSync));
  path.registers.emplace(state_, Value::kState);
  path.acc = Value::kIterator;
  ++path.at;
  Property(path, Value::kIterator, Name::kNext, Value::kNext);
}

void DelegateFlow::ReadResume(Path& path, CoroutineReadKind kind, Value output) {
  NextEffect(path);
  Visit(path);
  const auto value = LiftCoroutineInstruction(Site(path.at).decoded, frame_.registers);
  const auto* op = std::get_if<CoroutineRead>(&value);
  Require(op && op->kind == kind && IsState(path, op->state));
  Write(path, Accumulator{}, output);
  ++path.at;
}

void DelegateFlow::Await(Path& path, Value operand, Value result, std::optional<Value> rejection, bool closing) {
  const auto transfer = [&](CoroutineTransferKind kind, Value input, bool observes_exception) {
    NextEffect(path);
    const auto value = LiftCoroutineInstruction(Site(path.at).decoded, frame_.registers);
    const auto* op = std::get_if<CoroutineTransfer>(&value);
    Require(op && op->kind == kind && IsState(path, op->state) &&
        Read(path, op->value) == input);
    if (observes_exception || path.trace_tail) ObserveEffect(path, closing);
    else Visit(path);
    ++path.at;
  };
  transfer(CoroutineTransferKind::kAwait, operand, true);
  Write(path, Accumulator{}, Value::kAwaitSuspension);
  transfer(CoroutineTransferKind::kSuspend, Value::kAwaitSuspension, false);
  Write(path, Accumulator{}, Value::kUnknown);
  ReadResume(path, CoroutineReadKind::kResumeValue, rejection.value_or(result));
  ReadResume(path, CoroutineReadKind::kResumeMode, rejection ? Value::kThrowMode : Value::kNextMode);
}

void DelegateFlow::AwaitWithThrow(Path& path, Value operand, Value result, bool closing) {
  Path rejected(path, &memory_);
  Await(rejected, operand, result, Value::kAwaitRejection, closing);
  Throw(rejected, false, Value::kAwaitRejection, closing);
  if (closing) {
    EnterCatch(rejected);
    Throw(rejected, false);
  }
  Await(path, operand, result, {}, closing);
}

std::size_t DelegateFlow::Settle(Path& path, Value payload, bool done) {
  NextEffect(path);
  const auto& set = Site(path.at).decoded;
  const auto expected = done ? GeneratorState::kCompleted : GeneratorState::kSuspendedYield;
  Require(UpdatesGeneratorState(set, expected) &&
      Read(path, ScalarSlot{Accumulator{}}) == Value::kState);
  Visit(path);
  ++path.at;
  NextEffect(path);
  const auto settle = LiftGeneratorResolution(Site(path.at).decoded, frame_.registers);
  Require(settle && Read(path, ScalarSlot{settle->state}) == Value::kState &&
      Read(path, ScalarSlot{settle->payload}) == payload &&
      Read(path, ScalarSlot{settle->done}) == Bool(done));
  ObserveEffect(path, false);
  if (!done) {
    Require(!suspend_ || *suspend_ == path.at);
    suspend_ = path.at;
  }
  Write(path, Accumulator{}, done ? Value::kSettlement : Value::kUnknown);
  return path.at++;
}

void DelegateFlow::Resume(Path& path, Mode request, bool rejected_return) {
  // A new request has fresh method lookups, payload, and result. Retire
  // those observations before checking the feedback edge. Cached NEXT and
  // the iterator itself retain their identities across requests.
  const auto previous_request = [](Value value) {
    return value == Value::kThrow || value == Value::kReturn || value == Value::kClose ||
        value == Value::kPayload || value == Value::kResumeMode || value == Value::kResult ||
        value == Value::kCloseResult || value == Value::kDone || value == Value::kValue ||
        value == Value::kException || value == Value::kAwaitableResult || value == Value::kAwaitableClose ||
        value == Value::kAwaitedValue || value == Value::kAwaitRejection || value == Value::kAwaitSuspension;
  };
  for (auto& [slot, value] : path.registers) {
    if (previous_request(value)) value = Value::kUnknown;
  }
  Write(path, Accumulator{}, Value::kUnknown);
  path.mode = request;
  const bool assimilate = Asynchronous() && request == Mode::kReturn;
  NextEffect(path);
  Require(!resume_ || *resume_ == path.at);
  resume_ = path.at;
  ReadResume(path, CoroutineReadKind::kResumeValue, assimilate ? Value::kUnawaitedReturn : Value::kPayload);
  NextEffect(path);
  Require(!resume_mode_ || *resume_mode_ == path.at);
  resume_mode_ = path.at;
  ReadResume(path, CoroutineReadKind::kResumeMode, Value::kResumeMode);
  if (assimilate) {
    Await(path, Value::kUnawaitedReturn, Value::kPayload,
        rejected_return ? std::optional{Value::kPayload} : std::nullopt, false);
    if (rejected_return) path.mode = Mode::kThrow;
  }
  NextEffect(path, WalkTo::kFeedback);
  Require(loop_ && path.at == *loop_ && result_store_ && mode_store_);
}

void DelegateFlow::Iterate(Path& path, Value payload, bool present) {
  Value callee = Value::kNext;
  if (path.mode == Mode::kThrow || path.mode == Mode::kReturn) {
    const bool throwing = path.mode == Mode::kThrow;
    callee = throwing ? Value::kThrow : Value::kReturn;
    Property(path, Value::kIterator, throwing ? Name::kThrow : Name::kReturn,
        present ? callee : Value::kUndefined);
    if (!present) {
      Require(!throwing);
      Return(path, payload, true);
      return;
    }
  }
  Invoke(path, callee, payload, Asynchronous() ? Value::kAwaitableResult : Value::kResult);
  if (Asynchronous()) AwaitWithThrow(path, Value::kAwaitableResult, Value::kResult);
  Guard(path, Value::kResult);
  Property(path, Value::kResult, Name::kDone, Value::kDone);
  if (path.done) {
    Property(path, Value::kResult, Name::kValue, Value::kValue);
    if (path.mode == Mode::kReturn) Return(path, Value::kValue);
    else {
      Require(!continuation_ || *continuation_ == path.at);
      continuation_ = path.at;
    }
    return;
  }
  if (Asynchronous()) {
    Property(path, Value::kResult, Name::kValue, Value::kValue);
    AwaitWithThrow(path, Value::kValue, Value::kAwaitedValue);
    Settle(path, Value::kAwaitedValue, false);
    return;
  }
  NextEffect(path);
  Visit(path);
  const auto value = LiftCoroutineInstruction(Site(path.at).decoded, frame_.registers);
  const auto* op = std::get_if<CoroutineTransfer>(&value);
  Require(op && op->kind == CoroutineTransferKind::kSuspend && IsState(path, op->state) &&
      Read(path, op->value) == Value::kResult);
  Require(!suspend_ || *suspend_ == path.at);
  suspend_ = path.at++;
}

void DelegateFlow::MissingThrow(Path& path, Close close) {
  Property(path, Value::kIterator, Name::kThrow, Value::kUndefined);
  Property(path, Value::kIterator, Name::kReturn,
      close == Close::kAbsent ? Value::kUndefined : Value::kClose, true);
  if (close == Close::kLookupThrows) {
    EnterCatch(path);
    Throw(path, false);
    return;
  }
  if (close != Close::kAbsent) {
    Invoke(path, Value::kClose, std::nullopt,
        Asynchronous() ? Value::kAwaitableClose : Value::kCloseResult, true);
    if (close == Close::kCallThrows) {
      EnterCatch(path);
      Throw(path, false);
      return;
    }
    if (Asynchronous()) AwaitWithThrow(path, Value::kAwaitableClose, Value::kCloseResult, true);
    Guard(path, Value::kCloseResult);
  }
  Throw(path, true);
}

DelegateReturnTail DelegateFlow::ProveTail(const DelegateReturnPort& port, CompletionEdge exit) {
  Require(Asynchronous() && !port.transported.empty() && !port.state.empty() &&
      exit.source.value < flow_.nodes.size());
  const auto& from = flow_.nodes[exit.source.value];
  Require(from.phase == ExceptionPhase::kCommit && exit.successor < from.successor_count);
  const auto& edge = from.successors[exit.successor];
  Require(edge.kind != ExceptionArcKind::kException);
  const auto& entry = flow_.nodes[edge.target.value];
  Require(entry.phase == ExceptionPhase::kBefore);
  Site(entry.instruction.value);

  std::pmr::vector<RegisterTransportRead> state_reads(&memory_);
  for (auto i = begin_; i < limit_; ++i) {
    const auto& code = body_.instructions[i].decoded;
    std::optional<ScalarSlot> state;
    const auto lifted = LiftCoroutineInstruction(code, frame_.registers);
    if (const auto* transfer = std::get_if<CoroutineTransfer>(&lifted)) state = transfer->state;
    else if (const auto* read = std::get_if<CoroutineRead>(&lifted)) state = read->state;
    else if (const auto settle = LiftGeneratorResolution(code, frame_.registers)) state = settle->state;
    else if (code.opcode == abc::Opcode::kSETGENERATORSTATE_IMM8) state = Accumulator{};
    if (state) state_reads.push_back({OriginalNode(flow_, i, ExceptionPhase::kBefore), *state});
  }
  std::pmr::vector<Path::OriginalRead> original(&memory_);
  {
    const auto states = ProveRegisterValueTransport(body_, frame_, flow_, ssa_, port.edge,
        port.state, begin_, limit_, state_reads);
    for (const auto state : states) if (state) original.push_back({*state, Value::kState});
  }
  for (const auto& value : port.transported) original.push_back({value.value, Value::kPayload});
  std::ranges::sort(original, {}, &Path::OriginalRead::value);
  Require(std::adjacent_find(original.begin(), original.end(), [](const auto& a, const auto& b) {
    return a.value == b.value && a.meaning != b.meaning;
  }) == original.end());

  Path tail(entry.instruction.value, &memory_);
  tail.original_reads = original;
  tail.trace_tail = true;
  const auto payload = port.pending_await ? Value::kAwaitedValue : Value::kPayload;
  if (port.pending_await) AwaitWithThrow(tail, Value::kPayload, payload);
  const auto settlement = Settle(tail, payload, true);
  const auto completion = FinishReturn(tail, Value::kSettlement);
  // Resolve suspends the saved frame. Its terminal caller return may not
  // enter normal source continuation or forward a different value.
  DelegateReturnTail proof{Site(settlement).offset, Site(completion).offset};
  proof.members.reserve(visited_.size());
  for (auto i : visited_) proof.members.push_back(Site(i).offset);
  proof.rejections.assign(tail_rejections_.begin(), tail_rejections_.end());
  return proof;
}

DelegateProofResult DelegateFlow::Prove() {
  Path initial(begin_, &memory_);
  Start(initial);
  Iterate(initial, Value::kUndefined);
  Resume(initial);
  Path completed(begin_, &memory_);
  completed.done = true;
  Start(completed);
  Iterate(completed, Value::kUndefined);

  initial.visited.clear();
  initial.writes.clear();
  std::pmr::vector<Path> feedback(&memory_);
  const auto run = [&](Mode mode, bool done) {
    Path path(initial, &memory_);
    path.track_entry = true;
    path.acc_written = false;
    path.mode = mode;
    path.done = done;
    return path;
  };
  for (auto mode : kModes) {
    auto suspended = run(mode, false);
    Iterate(suspended, Value::kPayload);
    suspended.track_entry = false;
    const auto repeat = [&](Path path, Mode request, bool rejected_return = false) {
      Resume(path, request, rejected_return);
      path.visited.clear();
      path.writes.clear();
      feedback.push_back(std::move(path));
    };
    if (Asynchronous()) {
      for (auto request : kModes) repeat(Path(suspended, &memory_), request);
      repeat(std::move(suspended), Mode::kReturn, true);
    } else repeat(std::move(suspended), Mode::kNext);
    auto normal = run(mode, true);
    Iterate(normal, Value::kPayload);
  }
  auto no_return = run(Mode::kReturn, false);
  Iterate(no_return, Value::kPayload, false);
  for (auto close : {Close::kAbsent, Close::kPresent, Close::kLookupThrows, Close::kCallThrows}) {
    auto path = run(Mode::kThrow, false);
    MissingThrow(path, close);
  }
  for (auto reg : entry_reads_) {
    const auto value = [](const Path& frame, RegisterId reg) {
      const auto found = frame.registers.find(reg);
      return found == frame.registers.end() ? Value::kUnknown : found->second;
    };
    for (const auto& path : feedback) {
      const auto source = value(initial, reg), carried = value(path, reg);
      Require(source == carried || (source == Value::kResumeMode &&
          carried == ModeValue(static_cast<std::int32_t>(path.mode))));
    }
  }
  if (reads_entry_accumulator_)
    for (const auto& path : feedback) Require(path.acc == initial.acc);

  Require(suspend_ && close_ && continuation_ && *continuation_ <= limit_ &&
      *continuation_ < body_.instructions.size() && reject_ &&
      feedback_ && *visited_.rbegin() < *continuation_);
  const auto continuation_pc = body_.instructions[*continuation_].offset;
  // The existing projection removes this half-open interval. Every interior
  // instruction must be accounted for by one of the protocol outcomes.
  const auto& region = body_.tries[close_->region.value];
  const auto& caught = body_.handlers[close_->handler.value];
  Require(!caught.type && region.handler_count == 1 && region.first_handler == close_->handler.value &&
      region.offset > Site(begin_).offset && caught.offset == close_->handler_pc);
  const auto close_end = Offset{static_cast<std::uint32_t>(std::uint64_t(region.offset.value) + region.length)};
  const auto catch_end = Offset{static_cast<std::uint32_t>(std::uint64_t(caught.offset.value) + caught.length)};
  Require(close_end >= region.offset && close_end <= caught.offset &&
      catch_end >= caught.offset && catch_end < continuation_pc);
  YieldRegion origin{Site(begin_).offset, Site(*suspend_).offset, Site(*resume_).offset, Site(*result_store_).offset,
      Site(*resume_mode_).offset, Site(*mode_store_).offset, continuation_pc, state_, iterator_,
      result_, mode_, Site(*feedback_).offset, Site(*reject_).offset};
  origin.form = YieldForm::kDelegate;
  origin.execution = execution_;
  origin.private_registers = DelegateErasedDefinitions{};
  const GeneratorDelegate delegate{origin, begin_, *continuation_, region.offset, close_end, caught.offset, catch_end};
  if (!without_method_ && !completed_method_ && visited_.size() == *continuation_ - begin_) return delegate;
  std::vector<DelegateDecision> decisions;
  for (const auto& [site, outcome] : decisions_)
    if (outcome) decisions.push_back({site, *outcome});
  if (without_method_ || completed_method_) {
    Require((!without_method_ || without_method_->entry < continuation_pc) &&
        (!completed_method_ || completed_method_->entry < continuation_pc));
    if (without_method_) ProveReturnTransport(*without_method_, *continuation_);
    if (completed_method_) ProveReturnTransport(*completed_method_, *continuation_);
    return DelegateOpenReturns{delegate, std::move(without_method_), std::move(completed_method_),
        {visited_.begin(), visited_.end()}, std::move(decisions)};
  }
  std::vector<std::uint8_t> covered(*continuation_ - begin_);
  for (auto site : visited_) covered[site - begin_] = 1;
  Require(DelegateCoverageClosed(flow_, begin_, covered, decisions));
  return delegate;
}
}  // namespace

bool DelegateCoverageClosed(const analysis::ExceptionFlow& flow, std::size_t begin,
    std::span<const std::uint8_t> covered, std::span<const DelegateDecision> decisions) {
  using namespace analysis;
  if (covered.empty() || !covered.front() || begin > flow.instructions.size() ||
      covered.size() > flow.instructions.size() - begin) return false;
  if (std::ranges::find(covered, 0) == covered.end()) return true;
  // Any path to an uncovered instruction must cross a first edge from
  // the proved set. MarkDelegateDefinitions independently seals external
  // entries. Never suppress a Before exception or a source branch.
  auto decision = decisions.begin();
  for (std::size_t i = 0; i < covered.size(); ++i) {
    if (!covered[i]) continue;
    const auto site = begin + i;
    while (decision != decisions.end() && decision->site < site) ++decision;
    for (auto phase : {ExceptionPhase::kBefore, ExceptionPhase::kCommit}) {
      const auto& node = flow.nodes[OriginalNode(flow, site, phase).value];
      for (std::uint8_t j = 0; j < node.successor_count; ++j) {
        const auto& edge = node.successors[j];
        const auto target = flow.nodes[edge.target.value].instruction.value;
        if (target < begin || target - begin >= covered.size() || covered[target - begin]) continue;
        if (phase != ExceptionPhase::kCommit || decision == decisions.end() || decision->site != site ||
            !((decision->selected == ExceptionArcKind::kTaken && edge.kind == ExceptionArcKind::kFallthrough) ||
              (decision->selected == ExceptionArcKind::kFallthrough && edge.kind == ExceptionArcKind::kTaken)))
          return false;
      }
    }
  }
  return true;
}

DelegateExitKind DelegateReturnPort::Classify(const ExceptionFlow& flow, CompletionExit exit) const {
  if (const auto* edge = std::get_if<CompletionEdge>(&exit)) {
    const auto& arc = flow.nodes[edge->source.value].successors[edge->successor];
    return arc.kind == ExceptionArcKind::kException ? DelegateExitKind::kThrow : DelegateExitKind::kNormal;
  }
  const auto& node = flow.nodes[std::get<CompletionCallerExit>(exit).source.value];
  if (node.phase == ExceptionPhase::kBefore) return DelegateExitKind::kThrow;
  // The caller receives the value at Commit. The physical operand must
  // carry this port's pending return at the matching Before, on every path.
  const auto before = OriginalNode(flow, node.instruction.value, ExceptionPhase::kBefore);
  return std::ranges::binary_search(transported, before, {}, &Use::before)
      ? DelegateExitKind::kForwardedReturn : DelegateExitKind::kUnprovedReturn;
}

std::variant<DelegateReturnTail, FunctionEmitError> ProveDelegateReturnTail(
    const abc::MethodBody& body, std::size_t begin, std::size_t end, abc::RegisterId state,
    const abc::FrameLayout& frame, const GeneratorNames& names, const ExceptionFlow& flow,
    const ExceptionDispatch& dispatch, const ExceptionSsa& ssa, std::span<DelegateModeFact> constants,
    const DelegateReturnPort& port, CompletionEdge exit) {
  try {
    if (begin >= end || end > body.instructions.size() || constants.size() != ssa.Values().size())
      return Error::kKind;
    return DelegateFlow(body, begin, end, state, frame, names, flow, dispatch, ssa,
        constants, YieldExecution::kAsynchronous).ProveTail(port, exit);
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}

DelegateProofResult ProveGeneratorDelegateFlow(const abc::MethodBody& body, std::size_t begin,
    std::size_t limit, RegisterId state, const abc::FrameLayout& frame, const GeneratorNames& names,
    const ExceptionFlow& flow, const ExceptionDispatch& dispatch, const ExceptionSsa& ssa,
    std::span<DelegateModeFact> constants, YieldExecution execution, DelegateOrigins* origins) {
  try {
    return DelegateFlow(body, begin, limit, state, frame, names, flow, dispatch, ssa, constants, execution, origins).Prove();
  } catch (Error error) {
    return error;
  } catch (abc::MetadataError error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source

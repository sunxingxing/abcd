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
#include "abcd/analysis/detail/idf_scratch.h"
#include "method_timing.h"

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
};
enum class Name { kNext, kThrow, kReturn, kDone, kValue };
enum class Close { kAbsent, kPresent, kLookupThrows, kCallThrows };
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
  Path(std::size_t at, std::pmr::memory_resource* memory) : at(at), registers(memory) {}
  Path(const Path& other, std::pmr::memory_resource* memory)
      : at(other.at), acc(other.acc), registers(other.registers, memory) {}
  std::size_t at;
  Value acc = Value::kUnknown;
  std::pmr::map<RegisterId, Value> registers;
  Mode mode = Mode::kNext;
  bool done = false;
  bool track_entry = false;
  bool acc_written = false;
};

class DelegateFlow {
 public:
  DelegateFlow(const abc::MethodBody& body, std::size_t begin, std::size_t limit,
      RegisterId state, const abc::FrameLayout& frame, const GeneratorNames& names,
      const ExceptionFlow& flow, const ExceptionDispatch& dispatch,
      const ExceptionSsa& ssa, std::span<DelegateModeFact> constants, std::size_t bytes)
      : body_(body), begin_(begin), limit_(limit), state_(state), frame_(frame),
        names_(names), flow_(flow), dispatch_(dispatch), ssa_(ssa),
        constants_(constants), memory_(bytes), visited_(&memory_), external_(&memory_),
        entry_reads_(&memory_), run_writes_(&memory_), writes_(&memory_), names_cache_(&memory_) {}

  GeneratorDelegate Prove();

 private:
  const abc::BodyInstruction& Site(std::size_t at) const {
    Require(at >= begin_ && at < limit_);
    return body_.instructions[at];
  }
  std::size_t At(Offset target) const;
  void Visit(std::size_t at);
  Value Read(Path&, const ScalarSlot&);
  Value Read(Path&, const ScalarValue&);
  Value OriginalConstant(std::size_t at, RegisterId);
  void Write(Path&, const ScalarSlot&, Value);
  void NextEffect(Path&, bool stop_at_feedback = false);
  bool Compare(Path&, const BinaryExpression&);
  void Property(Path&, Value receiver, Name, Value result, bool close = false);
  void Invoke(Path&, Value callee, std::optional<Value> payload, Value result, bool close = false);
  void Guard(Path&, Value);
  void Return(Path&, Value);
  void Throw(Path&, bool missing);
  void ObserveEffect(std::size_t, bool close);
  void EnterCatch(Path&);
  void Start(Path&);
  void Resume(Path&);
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
  detail::IdfScratch memory_;
  std::pmr::map<std::size_t, unsigned> visited_;
  std::pmr::set<RegisterId> external_, entry_reads_, run_writes_, writes_;
  std::pmr::map<abc::PoolIndex, Name> names_cache_;
  unsigned run_ = 0;
  bool reads_entry_accumulator_ = false;
  std::optional<std::size_t> suspend_, resume_, resume_mode_, result_store_, mode_store_;
  std::optional<std::size_t> feedback_, loop_, continuation_, reject_;
  std::optional<DispatchTarget> close_;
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

void DelegateFlow::Visit(std::size_t at) {
  MethodTiming::Poll();
  Site(at);
  auto& run = visited_[at];
  Require(run != run_);
  run = run_;
}

Value DelegateFlow::OriginalConstant(std::size_t at, RegisterId reg) {
  const auto values = ssa_.Values();
  const auto read = [&](std::size_t site, const ScalarSlot& slot) {
    for (const auto& use : ssa_.Reads({static_cast<std::uint32_t>(site * 2)})) {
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
    MethodTiming::Poll();
    const auto id = pending[i];
    Value literal = Value::kUnknown;
    if (id != *root && constants_[id.value] != DelegateModeFact::kUnseen) {
      literal = known(constants_[id.value]);
    } else if (const auto* def = std::get_if<InstructionValue>(&values[id.value].origin)) {
      const auto site = flow_.nodes[def->instruction.value].instruction.value;
      // The original SSA can prove a mode literal, even if the optimizer
      // loaded it outside the protocol and transported it through the loop.
      const auto* assignment = std::get_if<ScalarAssignment>(&flow_.instructions[site].operation);
      const auto* value = assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
      if (const auto* integer = value ? std::get_if<IntegerLiteral>(value) : nullptr) {
        literal = ModeValue(integer->value);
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
  if (result != Value::kUnknown) {
    const auto fact = result == Value::kReturnMode ? DelegateModeFact::kReturn :
        result == Value::kThrowMode ? DelegateModeFact::kThrow : DelegateModeFact::kNext;
    for (auto value : seen) constants_[value.value] = fact;
  }
  return result;
}

Value DelegateFlow::Read(Path& path, const ScalarSlot& slot) {
  const auto* reg = std::get_if<RegisterId>(&slot);
  if (!reg) {
    if (path.track_entry && !path.acc_written) reads_entry_accumulator_ = true;
    return path.acc;
  }
  if (path.track_entry && !run_writes_.contains(*reg)) entry_reads_.insert(*reg);
  const auto value = path.registers.find(*reg);
  if (value != path.registers.end()) return value->second;
  const auto constant = OriginalConstant(path.at, *reg);
  if (constant != Value::kUnknown) external_.insert(*reg);
  return constant;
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
    Require(reg->value < frame_.locals && *reg != state_);
    writes_.insert(*reg);
    if (path.track_entry) run_writes_.insert(*reg);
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

bool DelegateFlow::Compare(Path& path, const BinaryExpression& binary) {
  auto left = Read(path, binary.left), right = Read(path, binary.right);
  const auto mode = [&](Value value) {
    return value == Value::kResumeMode ? ModeValue(static_cast<std::int32_t>(path.mode)) : value;
  };
  left = mode(left); right = mode(right);
  if (binary.op == BinaryOperator::kStrictEqual || binary.op == BinaryOperator::kStrictNotEqual) {
    Require(IsMode(left) && IsMode(right));
    return (left == right) == (binary.op == BinaryOperator::kStrictEqual);
  }
  const auto other = [&](Value value) { return left == value ? right : left; };
  if (binary.op == BinaryOperator::kEqual) {
    Require(left == Value::kUndefined || right == Value::kUndefined);
    const auto operand = other(Value::kUndefined);
    Require(operand == Value::kUndefined || operand == Value::kReturn ||
        operand == Value::kThrow || operand == Value::kClose);
    return operand == Value::kUndefined;
  }
  Require(binary.op == BinaryOperator::kNotEqual && (left == Value::kHole || right == Value::kHole));
  const auto operand = other(Value::kHole);
  Require(operand == Value::kHole || operand == Value::kException);
  return operand != Value::kHole;
}

void DelegateFlow::NextEffect(Path& path, bool stop_at_feedback) {
  while (true) {
    const auto at = path.at;
    const auto& site = Site(at);
    const auto& op = flow_.instructions[at].operation;
    if (const auto* jump = std::get_if<JumpOperation>(&op)) {
      Visit(at);
      path.at = At(jump->target);
      if (stop_at_feedback && path.at < at) {
        Require(!feedback_ || (*feedback_ == at && *loop_ == path.at));
        feedback_ = at; loop_ = path.at;
        return;
      }
      continue;
    }
    if (const auto* branch = std::get_if<BranchOperation>(&op)) {
      Visit(at);
      const auto value = Read(path, branch->predicate.input);
      Require(value == Value::kTrue || value == Value::kFalse);
      const auto predicate = branch->predicate.op;
      Require(predicate == UnaryOperator::kFalseOrZero || predicate == UnaryOperator::kTrueOrNonzeroNumber);
      path.at = ((value == Value::kTrue) == (predicate == UnaryOperator::kTrueOrNonzeroNumber))
          ? At(branch->target) : at + 1;
      continue;
    }
    if (const auto* scalar = std::get_if<ScalarAssignment>(&op)) {
      Value value = Value::kUnknown;
      if (const auto* copy = std::get_if<ScalarValue>(&scalar->expression)) {
        Require(scalar->completion == CompletionEffect::kNormal);
        value = Read(path, *copy);
      } else if (const auto* binary = std::get_if<BinaryExpression>(&scalar->expression)) {
        value = Bool(Compare(path, *binary));
      } else if (const auto* unary = std::get_if<UnaryExpression>(&scalar->expression)) {
        Require(unary->op == UnaryOperator::kToBoolean || unary->op == UnaryOperator::kLogicalNot);
        const auto input = Read(path, unary->input);
        Require(input == Value::kTrue || input == Value::kFalse || input == Value::kDone);
        const auto truth = input == Value::kDone ? path.done : input == Value::kTrue;
        value = Bool(truth == (unary->op == UnaryOperator::kToBoolean));
      } else return;
      Visit(at);
      Write(path, scalar->destination, value);
    } else if (std::holds_alternative<LoadHole>(op)) {
      Visit(at); Write(path, Accumulator{}, Value::kHole);
    } else if (site.decoded.opcode == abc::Opcode::kNOP) {
      Visit(at);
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
  const auto read = abc::ReadStringEntity(names_.file, names_.header, reference->offset, {memory_.Available()});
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

void DelegateFlow::ObserveEffect(std::size_t at, bool closing) {
  Visit(at);
  const auto target = dispatch_.Find(Site(at).offset);
  if (closing) {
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
  ObserveEffect(path.at, closing);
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
  ObserveEffect(path.at, closing);
  iterator_ = call->receiver;
  Write(path, Accumulator{}, result);
  ++path.at;
}

void DelegateFlow::Guard(Path& path, Value value) {
  NextEffect(path);
  const auto* guard = std::get_if<ObjectCheck>(&flow_.instructions[path.at].operation);
  Require(guard && Read(path, ScalarSlot{guard->value}) == value);
  ObserveEffect(path.at, false);
  ++path.at;
}

void DelegateFlow::Return(Path& path, Value value) {
  NextEffect(path);
  Visit(path.at);
  const auto* ret = std::get_if<ReturnOperation>(&flow_.instructions[path.at].operation);
  Require(ret && Read(path, ret->value) == value);
}

void DelegateFlow::Throw(Path& path, bool missing) {
  NextEffect(path);
  const auto* op = std::get_if<ThrowOperation>(&flow_.instructions[path.at].operation);
  Require(op && (missing ? Site(path.at).decoded.opcode == abc::Opcode::kTHROW_NOTEXISTS_PREF_NONE
      : op->kind == ThrowKind::kValue && Read(path, op->value) == Value::kException));
  ObserveEffect(path.at, false);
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
  ++run_;
  Visit(path.at);
  const auto* acquire = std::get_if<AcquireIterator>(&flow_.instructions[path.at].operation);
  Require(acquire && acquire->mode == IteratorMode::kSync);
  path.registers.emplace(state_, Value::kState);
  path.acc = Value::kIterator;
  ++path.at;
  Property(path, Value::kIterator, Name::kNext, Value::kNext);
}

void DelegateFlow::Resume(Path& path) {
  const auto read = [&](CoroutineReadKind kind, Value output, std::optional<std::size_t>& site) {
    NextEffect(path);
    Visit(path.at);
    const auto value = LiftCoroutineInstruction(Site(path.at).decoded, frame_.registers);
    const auto* op = std::get_if<CoroutineRead>(&value);
    Require(op && op->kind == kind && Read(path, op->state) == Value::kState);
    Require(!site || *site == path.at);
    site = path.at;
    Write(path, Accumulator{}, output);
    ++path.at;
  };
  // A new request has fresh method lookups, payload, and result. Retire
  // those observations before checking the feedback edge. Cached NEXT and
  // the iterator itself retain their identities across requests.
  const auto previous_request = [](Value value) {
    return value == Value::kThrow || value == Value::kReturn || value == Value::kClose ||
        value == Value::kPayload || value == Value::kResumeMode || value == Value::kResult ||
        value == Value::kCloseResult || value == Value::kDone || value == Value::kValue ||
        value == Value::kException;
  };
  for (auto& [slot, value] : path.registers) {
    if (previous_request(value)) value = Value::kUnknown;
  }
  Write(path, Accumulator{}, Value::kUnknown);
  read(CoroutineReadKind::kResumeValue, Value::kPayload, resume_);
  read(CoroutineReadKind::kResumeMode, Value::kResumeMode, resume_mode_);
  NextEffect(path, true);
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
      Return(path, payload);
      return;
    }
  }
  Invoke(path, callee, payload, Value::kResult);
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
  NextEffect(path);
  Visit(path.at);
  const auto value = LiftCoroutineInstruction(Site(path.at).decoded, frame_.registers);
  const auto* op = std::get_if<CoroutineTransfer>(&value);
  Require(op && op->kind == CoroutineTransferKind::kSuspend && Read(path, op->state) == Value::kState &&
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
    Invoke(path, Value::kClose, std::nullopt, Value::kCloseResult, true);
    if (close == Close::kCallThrows) {
      EnterCatch(path);
      Throw(path, false);
      return;
    }
    Guard(path, Value::kCloseResult);
  }
  Throw(path, true);
}

GeneratorDelegate DelegateFlow::Prove() {
  Path initial(begin_, &memory_);
  Start(initial);
  Iterate(initial, Value::kUndefined);
  Resume(initial);
  Path completed(begin_, &memory_);
  completed.done = true;
  Start(completed);
  Iterate(completed, Value::kUndefined);

  std::array<Path, 3> feedback{Path(initial, &memory_), Path(initial, &memory_), Path(initial, &memory_)};
  const auto run = [&](Mode mode, bool done) {
    ++run_;
    run_writes_.clear();
    Path path(initial, &memory_);
    path.track_entry = true;
    path.mode = mode;
    path.done = done;
    return path;
  };
  for (std::size_t i = 0; i < kModes.size(); ++i) {
    auto suspended = run(kModes[i], false);
    Iterate(suspended, Value::kPayload);
    suspended.track_entry = false;
    Resume(suspended);
    feedback[i] = std::move(suspended);
    auto normal = run(kModes[i], true);
    Iterate(normal, Value::kPayload);
  }
  auto no_return = run(Mode::kReturn, false);
  Iterate(no_return, Value::kPayload, false);
  for (auto close : {Close::kAbsent, Close::kPresent, Close::kLookupThrows, Close::kCallThrows}) {
    auto path = run(Mode::kThrow, false);
    MissingThrow(path, close);
  }
  Require(!std::ranges::any_of(external_, [&](auto reg) { return writes_.contains(reg); }));
  for (auto reg : entry_reads_) {
    const auto value = [](const Path& frame, RegisterId reg) {
      const auto found = frame.registers.find(reg);
      return found == frame.registers.end() ? Value::kUnknown : found->second;
    };
    for (const auto& path : feedback) Require(value(initial, reg) == value(path, reg));
  }
  if (reads_entry_accumulator_)
    for (const auto& path : feedback) Require(path.acc == initial.acc);

  Require(suspend_ && close_ && continuation_ && *continuation_ <= limit_ &&
      *continuation_ < body_.instructions.size() && reject_ &&
      visited_.size() == *continuation_ - begin_ && visited_.rbegin()->first < *continuation_);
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
  origin.private_registers = DelegateErasedDefinitions{};
  return {origin, begin_, *continuation_, region.offset, close_end, caught.offset, catch_end};
}
}  // namespace

DelegateProofResult ProveGeneratorDelegateFlow(const abc::MethodBody& body, std::size_t begin,
    std::size_t limit, RegisterId state, const abc::FrameLayout& frame, const GeneratorNames& names,
    const ExceptionFlow& flow, const ExceptionDispatch& dispatch, const ExceptionSsa& ssa,
    std::span<DelegateModeFact> constants, std::size_t bytes) {
  try {
    return DelegateFlow(body, begin, limit, state, frame, names, flow, dispatch, ssa, constants, bytes).Prove();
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

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "generator_delegate_cleanup.h"

#include <algorithm>
#include <map>
#include <set>

#include "abcd/abc/literal_array.h"
#include "abcd/analysis/value_import.h"
#include "../analysis/capture_flow.h"
#include "../analysis/value_operands.h"

namespace abcd::source {
namespace {
using namespace analysis;

bool SameLiteral(const ScalarValue& a, const ScalarValue& b) {
  if (a.index() != b.index()) return false;
  return std::visit([&](const auto& value) {
    using T = std::decay_t<decltype(value)>;
    if constexpr (std::is_same_v<T, EmptyArray>) return true;
    else if constexpr (std::is_same_v<T, Accumulator> || std::is_same_v<T, abc::RegisterId>) return false;
    else return value == std::get<T>(b);
  }, a);
}

const abc::LiteralArray* Template(const GeneratorNames& names, abc::PoolIndex index) {
  const auto entity = abc::ResolvePoolReference(names.file, names.header, names.index, names.method,
      index, abc::PoolEntityKind::kLiteralArray);
  if (const auto* error = std::get_if<abc::MetadataError>(&entity)) throw *error;
  const auto literal = abc::ReadLiteralArrayView(names.file, names.header, std::get<abc::PoolReference>(entity).offset);
  if (const auto* error = std::get_if<abc::LiteralFailure>(&literal)) {
    if (error->kind == abc::LiteralError::kResourceLimit) throw FunctionEmitError::kResourceLimit;
    if (error->kind == abc::LiteralError::kFileChanged) throw abc::MetadataError::kFileChanged;
    if (error->kind == abc::LiteralError::kRead) throw abc::MetadataError::kRead;
    return nullptr;
  }
  return std::get<const abc::LiteralArray*>(literal);
}

bool SameTemplate(const GeneratorNames& names, abc::PoolIndex a, abc::PoolIndex b) {
  const auto* left = Template(names, a);
  const auto* right = Template(names, b);
  if (!left || !right) return false;
  return std::ranges::equal(left->entries, right->entries, [](const auto& x, const auto& y) {
    if (x.tag != y.tag || x.value.index() != y.value.index()) return false;
    if (const auto* bits = std::get_if<abc::LiteralBits>(&x.value))
      return bits->value == std::get<abc::LiteralBits>(y.value).value;
    return std::get<abc::EntityOffset>(x.value) == std::get<abc::EntityOffset>(y.value);
  });
}

bool SameAction(const GeneratorNames& names, const SemanticInstruction& a, const SemanticInstruction& b) {
  const auto& x = a.effects;
  const auto& y = b.effects;
  if (x.normal != y.normal || x.before_throw != y.before_throw || x.exceptional != y.exceptional ||
      x.exception_cause != y.exception_cause || x.exception_refinement != y.exception_refinement) return false;
  const auto action = ImportValueOperation(a.operation, a.pc);
  auto other = ImportValueOperation(b.operation, b.pc);
  if (action.index() != other.index()) return false;
  // Compare allocation templates, never object identities. Each execution
  // still creates a fresh closure or object. IC positions belong to the site.
  if (const auto* creation = std::get_if<ValueFunctionCreation>(&action))
    std::get<ValueFunctionCreation>(other).cache_slot = creation->cache_slot;
  if (const auto* write = std::get_if<ValueOwnWrite>(&action))
    std::get<ValueOwnWrite>(other).cache_slot = write->cache_slot;
  if (const auto* object = std::get_if<ValueObjectAllocation>(&action)) {
    auto& second = std::get<ValueObjectAllocation>(other);
    if (object->literal && second.literal && object->literal != second.literal &&
        SameTemplate(names, *object->literal, *second.literal)) second.literal = object->literal;
  }
  if (action != other) return false;
  // Calls encode receiver and argument form in ValueInvoke. Their variable
  // length register reads are compared at the original SSA occurrences.
  if (std::holds_alternative<ValueInvoke>(action) || std::holds_alternative<ValueConstruct>(action)) return true;
  const auto left = DescribeValueOperands(a), right = DescribeValueOperands(b);
  const auto* l = std::get_if<ValueOperands>(&left);
  const auto* r = std::get_if<ValueOperands>(&right);
  if (!l || !r || l->count != r->count || bool(l->write) != bool(r->write)) return false;
  for (std::size_t i = 0; i < l->count; ++i) {
    const auto& u = l->operands[i];
    const auto& v = r->operands[i];
    if (u.role != v.role || u.purpose != v.purpose || u.read_ordinal != v.read_ordinal ||
        (!u.read_ordinal && !SameLiteral(u.value, v.value))) return false;
  }
  return true;
}

// Compare reachable effects in lockstep. Pairing is only a correspondence
// proof: retained reads, scope and incoming edges still require projection.
class ReturnPair {
 public:
  ReturnPair(const abc::MethodBody& body, const abc::FrameLayout& frame,
      const GeneratorNames& names, const ExceptionFlow& flow, const ExceptionSsa& ssa, const DelegateOpenReturns& open,
      const ExceptionDispatch& dispatch, std::span<DelegateModeFact> constants, DelegateOrigins& origins)
      : body_(body), frame_(frame), names_(names), flow_(flow), ssa_(ssa), open_(open), dispatch_(dispatch),
        constants_(constants), state_origins_(origins) {}

  // The common completion tree represents one inline RETURN corridor.
  // Only project a closed interval whose other instructions are accounted
  // for by the iterator proof or the equivalent completed-method arm.
  std::optional<DelegateFinalizer> Project() const {
    const auto& port = *open_.without_method;
    if (port.transported.size() != 1) return {};
    const auto begin = open_.delegate.begin, end = open_.delegate.end;
    const auto last = flow_.nodes[port.transported.front().before.value].instruction.value;
    std::vector<std::uint8_t> covered(end - begin), kept(end - begin);
    for (auto i : open_.members) covered[i - begin] = true;
    std::vector<std::size_t> private_sites;
    if (!tails_.empty()) private_sites.assign(open_.members.begin(), open_.members.end());
    for (auto pc : tails_) {
      const auto it = std::ranges::lower_bound(body_.instructions, pc, {}, &abc::BodyInstruction::offset);
      const auto index = static_cast<std::size_t>(it - body_.instructions.begin());
      if (index < begin || index >= end || it->offset != pc) return {};
      private_sites.push_back(index);
      covered[index - begin] = true;
    }
    std::size_t first = last;
    const auto mark = [&](ExceptionNodeId id, bool retain) {
      const auto i = flow_.nodes[id.value].instruction.value;
      covered[i - begin] = true;
      if (retain) {
        kept[i - begin] = true;
        first = std::min(first, std::size_t(i));
      }
    };
    for (auto [a, b] : pairs_) {
      mark(a, true);
      mark(b, false);
    }
    for (const auto& [edge, step] : left_arrivals_) {
      const auto id = flow_.nodes[edge.source.value].successors[edge.successor].target;
      mark(id, true);
    }
    for (const auto& [edge, step] : right_arrivals_)
      mark(flow_.nodes[edge.source.value].successors[edge.successor].target, false);
    for (const auto& [left, right] : peers_) {
      const auto& a = children_.at(left);
      const auto& b = children_.at(right);
      for (auto i = a.begin; i < a.end; ++i) kept[i - begin] = covered[i - begin] = 1;
      for (auto i = b.begin; i < b.end; ++i) covered[i - begin] = 1;
    }
    if (!DelegateCoverageClosed(flow_, begin, covered, open_.decisions) || first >= last || last >= end) return {};
    // The protocol interpreter follows transparent argument transfers up
    // to the first effect. Restore that input prelude as well.
    if (!port.dispatch || port.dispatch->branch <= begin || port.dispatch->branch >= port.dispatch->successor ||
        port.dispatch->successor > first) return {};
    first = port.dispatch->successor;
    for (auto i = first; i <= last; ++i)
      if (!kept[i - begin] && !IsScalarTransport(flow_, i) && !Literal(i)) return {};
    for (auto i = last + 1; i < end; ++i) if (kept[i - begin]) return {};
    // Reuse an unconditional iterator spill. Every original observer of
    // this private definition must still pass the erased-use audit.
    auto save = begin + 1;
    for (; save < port.dispatch->branch; ++save) {
      const auto& op = flow_.instructions[save].operation;
      if (const auto* copy = std::get_if<ScalarAssignment>(&op)) {
        if (std::holds_alternative<abc::RegisterId>(copy->destination) &&
            std::holds_alternative<ScalarValue>(copy->expression) &&
            std::holds_alternative<Accumulator>(std::get<ScalarValue>(copy->expression))) break;
      }
      if (!IsScalarTransport(flow_, save)) return {};
    }
    // The compact projection needs distinct coordinates for NEXT and
    // the restored accumulator. Do not borrow an external continuation.
    if (save + 1 >= port.dispatch->branch || last + 1 >= end) return {};
    DelegateFinalizer result{save, save + 1, port.dispatch->branch, first, last, end - 1, {}, {}, std::move(private_sites)};
    for (const auto& [left, right] : peers_) {
      const auto& nested = children_.at(left);
      if (nested.begin < first || nested.end > last) return {};
      result.nested.push_back(nested);
    }
    // A preserving exit can merge a different payload copy per arm.
    // Follow only the certified terminal value inside this corridor. The
    // retained-use audit still rejects any other observation of a copy.
    std::vector<SsaValueId> pending{port.transported.front().value};
    std::set<SsaValueId> seen;
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto id = pending[i];
      if (!seen.insert(id).second) continue;
      const auto& origin = ssa_.Values()[id.value].origin;
      if (const auto* phi = std::get_if<PhiValue>(&origin)) {
        const auto at = flow_.nodes[phi->block.value].instruction.value;
        if (at >= first && at <= last)
          for (const auto& input : ssa_.Inputs(id)) pending.push_back(input.value);
        continue;
      }
      const auto* def = std::get_if<InstructionValue>(&origin);
      if (!def) continue;
      const auto at = flow_.nodes[def->instruction.value].instruction.value;
      if (at < first || at >= last || !IsScalarTransport(flow_, at)) continue;
      const auto inputs = ssa_.Reads(OriginalNode(flow_, at, ExceptionPhase::kBefore));
      if (inputs.size() != 1) return {};
      result.pending_copies.push_back(at);
      pending.push_back(inputs.front().value);
    }
    return result;
  }

  const ScalarValue* Literal(std::size_t i) const {
    const auto* assign = std::get_if<ScalarAssignment>(&flow_.instructions[i].operation);
    const auto* value = assign && assign->completion == CompletionEffect::kNormal
        ? std::get_if<ScalarValue>(&assign->expression) : nullptr;
    // The dispatch interpreter may have consumed a pure constant before
    // reaching the first effect. Never equate distinct allocations here.
    return value && (std::holds_alternative<IntegerLiteral>(*value) ||
                     std::holds_alternative<Float64Bits>(*value) ||
                     std::holds_alternative<SpecialValue>(*value)) ? value : nullptr;
  }

  bool Check() {
    if (!open_.without_method || !open_.completed_method) return false;
    const bool async = open_.delegate.origin.execution == YieldExecution::kAsynchronous;
    if (async && (!open_.without_method->pending_await || open_.completed_method->pending_await ||
        open_.without_method->transported.size() != 1 || open_.completed_method->transported.size() != 1))
      return false;
    const auto target = [&](CompletionEdge edge) {
      return flow_.nodes[edge.source.value].successors[edge.successor].target;
    };
    pending_.emplace_back(open_.without_method->edge, open_.completed_method->edge);
    for (std::size_t i = 0; i < pending_.size(); ++i) {
      auto [left_edge, right_edge] = pending_[i];
      auto a = target(left_edge), b = target(right_edge);
      if (!Advance(a, left_edge, i, left_arrivals_) || !Advance(b, right_edge, i, right_arrivals_)) return false;
      // A missing return method forwards a pending value through await.
      // A completed method instead settles its already resolved result.
      // Compare source effects only up to this cut and independently certify
      // both tails from the actual paired incoming edges.
      if (async && a == open_.without_method->transported.front().before) {
        if (forwarded_ || !Tail(*open_.without_method, left_edge) ||
            !Tail(*open_.completed_method, right_edge)) return false;
        forwarded_ = true;
        continue;
      }
      if (const auto prior = pairs_.find(a); prior != pairs_.end()) {
        if (prior->second != b) return false;
        continue;
      }
      if (!right_.insert(b).second) return false;
      pairs_.emplace(a, b);
      const auto& x = flow_.nodes[a.value];
      const auto& y = flow_.nodes[b.value];
      if (x.phase != y.phase || x.successor_count != y.successor_count ||
          bool(x.exception) != bool(y.exception)) return false;
      if (x.phase == ExceptionPhase::kBefore) {
        const auto& left = flow_.instructions[x.instruction.value];
        const auto& right = flow_.instructions[y.instruction.value];
        const auto& first = body_.instructions[x.instruction.value];
        const auto& second = body_.instructions[y.instruction.value];
        // Compare suspension kinds here and their ordered SSA inputs below.
        // Register allocation can differ between the two copies. State changes
        // also carry an immediate which is not part of the SSA input list.
        if (ObserveCoroutine(first, frame_.registers) || ObserveCoroutine(second, frame_.registers)) {
          const auto opcode = first.decoded.opcode;
          if (opcode != second.decoded.opcode ||
              !ObserveCoroutine(first, frame_.registers) || !ObserveCoroutine(second, frame_.registers)) return false;
          switch (opcode) {
            case abc::Opcode::kSETGENERATORSTATE_IMM8:
              if (!async || first.decoded.operands[0].raw_bits != second.decoded.operands[0].raw_bits) return false;
              break;
            case abc::Opcode::kASYNCFUNCTIONAWAITUNCAUGHT_V8:
            case abc::Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8:
              if (!async) return false;
              break;
            case abc::Opcode::kCREATEITERRESULTOBJ_V8_V8:
              if (async) return false;
              break;
            case abc::Opcode::kSUSPENDGENERATOR_V8:
            case abc::Opcode::kRESUMEGENERATOR:
            case abc::Opcode::kGETRESUMEMODE:
              break;
            default: return false;
          }
        } else if (!SameAction(names_, left, right)) return false;
        const auto u = ssa_.Reads(a), v = ssa_.Reads(b);
        bool payload = false;
        if (std::holds_alternative<ReturnOperation>(left.operation)) {
          const bool l = std::ranges::binary_search(open_.without_method->transported, a, {}, &DelegateReturnPort::Use::before);
          const bool r = std::ranges::binary_search(open_.completed_method->transported, b, {}, &DelegateReturnPort::Use::before);
          if (l != r) return false;
          payload = l;
          forwarded_ |= payload;
          // An overriding return must forward the paired nested resume.
          const auto resumed = [&](SsaValueId value) {
            const auto* def = std::get_if<InstructionValue>(&ssa_.Values()[Origin(value).value].origin);
            return def && body_.instructions[flow_.nodes[def->instruction.value].instruction.value].decoded.opcode ==
                (async ? abc::Opcode::kASYNCGENERATORRESOLVE_V8_V8_V8 : abc::Opcode::kRESUMEGENERATOR);
          };
          if (!payload && (u.size() != 1 || v.size() != 1 || !resumed(u.front().value) ||
                           !resumed(v.front().value))) return false;
        }
        if (!payload) {
          if (u.size() != v.size()) return false;
          for (std::size_t j = 0; j < u.size(); ++j)
            inputs_.emplace_back(Origin(u[j].value), Origin(v[j].value));
        }
      }
      // The Before pair owns acquisition inputs and the common throw
      // route. A closed delegate owns every inner suspend and overriding
      // RETURN. Continue comparison at each normal result's Commit.
      if (x.phase == ExceptionPhase::kCommit &&
          std::holds_alternative<AcquireIterator>(flow_.instructions[x.instruction.value].operation)) {
        if (async) return false;
        const auto* left = Closed(x.instruction.value);
        const auto* right = Closed(y.instruction.value);
        if (left || right) {
          if (!left || !right || !peers_.emplace(left->begin, right->begin).second) return false;
          const auto u = OriginalNode(flow_, left->end - 1, ExceptionPhase::kCommit);
          const auto v = OriginalNode(flow_, right->end - 1, ExceptionPhase::kCommit);
          if (!pairs_.emplace(u, v).second || !right_.insert(v).second ||
              flow_.nodes[u.value].successor_count != 1 || flow_.nodes[v.value].successor_count != 1) return false;
          pending_.emplace_back(CompletionEdge{u, 0}, CompletionEdge{v, 0});
          continue;
        }
      }
      for (std::uint8_t j = 0; j < x.successor_count; ++j) {
        const auto u = x.successors[j], v = y.successors[j];
        if (u.kind != v.kind) return false;
        if (!Inside(u.target) || !Inside(v.target)) {
          if (u.kind != ExceptionArcKind::kException || u.target != v.target) return false;
        } else pending_.emplace_back(CompletionEdge{a, j}, CompletionEdge{b, j});
      }
    }
    // A merge is correlated by the arriving control edge, never by SSA
    // numbering or the iteration order of predecessor lists.
    std::map<SsaValueId, SsaValueId> joins;
    for (std::size_t i = 0; i < inputs_.size(); ++i) {
      const auto [u, v] = inputs_[i];
      // A common incoming SSA value is shared, but a phi inside the
      // delegate can select different definitions on the two return edges.
      if (u == v) {
        const auto* phi = std::get_if<PhiValue>(&ssa_.Values()[u.value].origin);
        if (!phi || !Inside({phi->block.value})) continue;
      }
      const auto* a = std::get_if<InstructionValue>(&ssa_.Values()[u.value].origin);
      const auto* b = std::get_if<InstructionValue>(&ssa_.Values()[v.value].origin);
      if (!a || !b) {
        const auto* x = std::get_if<PhiValue>(&ssa_.Values()[u.value].origin);
        const auto* y = std::get_if<PhiValue>(&ssa_.Values()[v.value].origin);
        if (!x || !y) return false;
        const auto event = [&](ExceptionNodeId id) {
          const auto it = next_.find(id);
          return it == next_.end() ? id : it->second;
        };
        const auto peer = pairs_.find(event({x->block.value}));
        if (peer == pairs_.end() || peer->second != event({y->block.value})) return false;
        const auto [join, inserted] = joins.emplace(u, v);
        if (join->second != v) return false;
        if (!inserted) continue;
        std::map<std::size_t, SsaValueId> incoming;
        for (const auto& input : ssa_.Inputs(v)) {
          const auto* edge = std::get_if<SsaEdge>(&input.edge);
          if (!edge) return false;
          const auto arrival = right_arrivals_.find({{edge->source.value}, edge->successor});
          if (arrival == right_arrivals_.end() || !incoming.emplace(arrival->second, input.value).second) return false;
        }
        for (const auto& input : ssa_.Inputs(u)) {
          const auto* edge = std::get_if<SsaEdge>(&input.edge);
          if (!edge) return false;
          const auto arrival = left_arrivals_.find({{edge->source.value}, edge->successor});
          if (arrival == left_arrivals_.end()) return false;
          const auto match = incoming.find(arrival->second);
          if (match == incoming.end()) return false;
          inputs_.emplace_back(Origin(input.value), Origin(match->second));
          incoming.erase(match);
        }
        if (!incoming.empty()) return false;
        continue;
      }
      const auto peer = pairs_.find({a->instruction.value});
      if (peer == pairs_.end()) {
        const auto* l = Literal(flow_.nodes[a->instruction.value].instruction.value);
        const auto* r = Literal(flow_.nodes[b->instruction.value].instruction.value);
        if (l && r && SameLiteral(*l, *r)) continue;
        return false;
      }
      if (peer->second.value != b->instruction.value) return false;
    }
    return forwarded_;
  }

 private:
  bool Tail(const DelegateReturnPort& port, CompletionEdge edge) {
    const auto& delegate = open_.delegate;
    auto proof = ProveDelegateReturnTail(body_, delegate.begin, delegate.end,
        delegate.origin.state, frame_, names_, flow_, dispatch_, ssa_, constants_, port, edge);
    if (const auto* error = std::get_if<FunctionEmitError>(&proof)) {
      if (*error != FunctionEmitError::kKind) throw *error;
      return false;
    }
    const auto& tail = std::get<DelegateReturnTail>(proof);
    // Projected rejection must use the same handler as delegation.
    // A surrounding iterator's close handler requires a separate proof.
    for (const auto& rejection : tail.rejections) {
      const auto source = std::visit([](const auto& exit) { return exit.source; }, rejection);
      const auto pc = body_.instructions[flow_.nodes[source.value].instruction.value].offset;
      if (dispatch_.Find(pc) != dispatch_.Find(body_.instructions[delegate.begin].offset)) return false;
    }
    tails_.insert(tails_.end(), tail.members.begin(), tail.members.end());
    return true;
  }

  const GeneratorDelegate* Closed(std::size_t start) {
    const auto next = children_.lower_bound(start);
    if (next != children_.end() && next->first == start) return &next->second;
    if (next != children_.begin() && std::prev(next)->second.end > start) return nullptr;
    const auto limit = next == children_.end() ? open_.delegate.end : next->first;
    auto proof = ProveGeneratorDelegateFlow(body_, start, limit, open_.delegate.origin.state, frame_, names_,
        flow_, dispatch_, ssa_, constants_, YieldExecution::kSynchronous, &state_origins_);
    if (const auto* error = std::get_if<abc::MetadataError>(&proof)) throw *error;
    if (const auto* error = std::get_if<FunctionEmitError>(&proof); error && *error != FunctionEmitError::kKind)
      throw *error;
    auto* result = std::get_if<GeneratorDelegate>(&proof);
    if (!result || result->end <= start || result->end > limit) return nullptr;
    return &children_.emplace_hint(next, start, std::move(*result))->second;
  }

  bool Inside(ExceptionNodeId id) const {
    const auto i = flow_.nodes[id.value].instruction.value;
    return i >= open_.delegate.begin && i < open_.delegate.end;
  }
  SsaValueId Origin(SsaValueId value) {
    trail_.clear();
    for (;;) {
      if (auto it = origins_.find(value); it != origins_.end()) { value = it->second; break; }
      const auto* def = std::get_if<InstructionValue>(&ssa_.Values()[value.value].origin);
      if (!def) break;
      const auto& node = flow_.nodes[def->instruction.value];
      if (node.phase != ExceptionPhase::kCommit || !IsScalarTransport(flow_, node.instruction.value)) break;
      const auto reads = ssa_.Reads(OriginalNode(flow_, node.instruction.value, ExceptionPhase::kBefore));
      if (reads.size() != 1) break;
      trail_.push_back(value);
      value = reads.front().value;
    }
    for (const auto item : trail_) origins_.emplace(item, value);
    return value;
  }
  using Arrivals = std::map<CompletionEdge, std::size_t>;
  bool Advance(ExceptionNodeId& id, CompletionEdge edge, std::size_t step, Arrivals& arrivals) {
    // A phi can land on a copy before the next event. Keep the incoming
    // edge's paired departure through each transparent transfer.
    arrivals.emplace(edge, step);
    path_.clear();
    while (Inside(id)) {
      const auto& node = flow_.nodes[id.value];
      const auto at = node.instruction.value;
      if (node.phase == ExceptionPhase::kCatch ||
          (!IsScalarTransport(flow_, at) && !std::holds_alternative<JumpOperation>(flow_.instructions[at].operation))) break;
      if (auto it = next_.find(id); it != next_.end()) { id = it->second; break; }
      if (node.exception || node.successor_count != 1 || !path_.insert(id).second) return false;
      arrivals.emplace(CompletionEdge{id, 0}, step);
      id = node.successors.front().target;
    }
    if (!Inside(id)) return false;
    for (auto item : path_) next_.emplace(item, id);
    return true;
  }
  const abc::MethodBody& body_;
  const abc::FrameLayout& frame_;
  const GeneratorNames& names_;
  const ExceptionFlow& flow_;
  const ExceptionSsa& ssa_;
  const DelegateOpenReturns& open_;
  const ExceptionDispatch& dispatch_;
  std::span<DelegateModeFact> constants_;
  DelegateOrigins& state_origins_;
  std::map<std::size_t, GeneratorDelegate> children_;
  std::map<std::size_t, std::size_t> peers_;
  std::vector<abc::CodeOffset> tails_;
  bool forwarded_ = false;
  std::map<ExceptionNodeId, ExceptionNodeId> pairs_;
  std::map<ExceptionNodeId, ExceptionNodeId> next_;
  Arrivals left_arrivals_, right_arrivals_;
  std::set<ExceptionNodeId> right_, path_;
  std::map<SsaValueId, SsaValueId> origins_;
  std::vector<SsaValueId> trail_;
  std::vector<std::pair<SsaValueId, SsaValueId>> inputs_;
  std::vector<std::pair<CompletionEdge, CompletionEdge>> pending_;
};
}  // namespace

bool MatchDelegateReturnEffects(const abc::MethodBody& body, const abc::FrameLayout& frame,
    const GeneratorNames& names, const ExceptionFlow& flow, const ExceptionSsa& ssa, const DelegateOpenReturns& open,
    const ExceptionDispatch& dispatch, std::span<DelegateModeFact> constants, DelegateOrigins& origins,
    std::optional<DelegateFinalizer>* projection) {
  try {
    ReturnPair pair(body, frame, names, flow, ssa, open, dispatch, constants, origins);
    if (!pair.Check()) return false;
    if (projection) *projection = pair.Project();
    return true;
  } catch (const ValueImportFailure& error) {
    if (error.kind == ValueImportError::kResourceLimit) throw FunctionEmitError::kResourceLimit;
    return false;
  }
}
}  // namespace abcd::source

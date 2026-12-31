// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phased_parameter_defaults.h"

#include <bit>
#include <cmath>
#include <map>
#include <new>
#include <stdexcept>

#include "../analysis/guarded_reads.h"
#include "../analysis/value_phi.h"
#include "abcd/analysis/dominators.h"
#include "parameter_plan.h"
#include "module_aliases.h"
#include "recovery_scratch.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = PhasedParameterError;
void Need(bool yes, Error e = Error::kInput) {
  if (!yes) throw e;
}
bool SameDefault(const PhasedDefaultValue& a, const PhasedDefaultValue& b) {
  if (a.index() != b.index()) return false;
  return std::visit(
      [&](const auto& x) {
        using T = std::decay_t<decltype(x)>;
        const auto& y = std::get<T>(b);
        if constexpr (std::is_same_v<T, SignatureCapture>)
          return x.parameter == y.parameter && x.read == y.read &&
              x.guard == y.guard && x.site == y.site &&
              x.address.depth.value == y.address.depth.value &&
              x.address.slot.value == y.address.slot.value &&
              x.storage.depth == y.storage.depth &&
              x.storage.slot.value == y.storage.slot.value;
        else if constexpr (std::is_same_v<T, PhasedModuleRead> || std::is_same_v<T, PhasedMemberRead> ||
                      std::is_same_v<T, SpecialValue> ||
                      std::is_same_v<T, PhasedEmptyObject> ||
                      std::is_same_v<T, PhasedEmptyArray>)
          return x == y;
        else
          return x.value == y.value;
      },
      a);
}
template <class V>
bool SameScalar(const V& a, const V& b) {
  if (a.index() != b.index()) return false;
  return std::visit(
      [&](const auto& x) {
        using T = std::decay_t<decltype(x)>;
        const auto& y = std::get<T>(b);
        if constexpr (std::is_enum_v<T>)
          return x == y;
        else if constexpr (requires { x.value; })
          return x.value == y.value;
        else
          return true;
      },
      a);
}
bool SameExpression(const ScalarExpression& a, const ScalarExpression& b) {
  if (a.index() != b.index()) return false;
  return std::visit(
      [&](const auto& x) {
        using T = std::decay_t<decltype(x)>;
        const auto& y = std::get<T>(b);
        if constexpr (std::is_same_v<T, ScalarValue>)
          return SameScalar(x, y);
        else if constexpr (std::is_same_v<T, UnaryExpression>)
          return x.op == y.op && SameScalar(x.input, y.input);
        else if constexpr (std::is_same_v<T, BinaryExpression>)
          return x.op == y.op && SameScalar(x.left, y.left) &&
                 SameScalar(x.right, y.right);
        else
          return false;
      },
      a);
}
bool SamePreludeOperation(const SemanticOperation& a,
                          const SemanticOperation& b) {
  if (a.index() != b.index()) return false;
  return std::visit(
      [&](const auto& x) {
        using T = std::decay_t<decltype(x)>;
        const auto& y = std::get<T>(b);
        if constexpr (std::is_same_v<T, NoOperation>)
          return true;
        else if constexpr (std::is_same_v<T, ScalarAssignment>)
          return SameScalar(x.destination, y.destination) &&
                 SameExpression(x.expression, y.expression) &&
                 x.completion == y.completion;
        else if constexpr (std::is_same_v<T, ModuleLoad>)
          return x.space == y.space && x.slot == y.slot && x.loading == y.loading &&
              x.domain == y.domain && x.request_namespace == y.request_namespace;
        else if constexpr (std::is_same_v<T, NamedRead>)
          return x.lookup == y.lookup && x.receiver == y.receiver && x.name == y.name;
        else if constexpr (std::is_same_v<T, ThisProperty>)
          return x.kind == y.kind && x.name == y.name && x.key == y.key;
        else if constexpr (std::is_same_v<T, BranchOperation>)
          return x.predicate.op == y.predicate.op &&
                 SameScalar(x.predicate.input, y.predicate.input) &&
                 x.target == y.target;
        else if constexpr (std::is_same_v<T, JumpOperation>)
          return x.target == y.target;
        else if constexpr (std::is_same_v<T, LexicalLoad> ||
                           std::is_same_v<T, LexicalStore>) {
          bool same = x.address.depth.value == y.address.depth.value &&
                      x.address.slot.value == y.address.slot.value;
          if constexpr (std::is_same_v<T, LexicalStore>)
            same &= SameScalar(x.value, y.value);
          return same;
        } else if constexpr (std::is_same_v<T, HoleGuard>) {
          const auto* a = std::get_if<HoleNameSlot>(&x.name);
          const auto* b = std::get_if<HoleNameSlot>(&y.name);
          return a && b && a->slot == b->slot && SameScalar(x.value, y.value);
        } else if constexpr (std::is_same_v<T, PushEnvironment>)
          return x.slots == y.slots && x.scope == y.scope;
        else if constexpr (std::is_same_v<T, EmptyObjectCreation>)
          return true;
        else if constexpr (std::is_same_v<T, StringLoad>)
          return x.value == y.value && x.kind == y.kind;
        else
          return false;
      },
      a);
}
enum class AtomKind : std::uint8_t {
  kUnknown,
  kFormal,
  kReceiver,
  kInitialized,
  kInitializer,
  kTest,
  kInvalid
};
struct Atom {
  AtomKind kind = AtomKind::kUnknown;
  std::uint32_t value = 0;
  PhasedDefaultValue fallback = SpecialValue::kUndefined;
  bool equal = true;
};
bool Same(const Atom& a, const Atom& b) {
  return a.kind == b.kind && a.value == b.value && a.equal == b.equal &&
         (a.kind != AtomKind::kInitializer || SameDefault(a.fallback, b.fallback));
}
class Proof {
 public:
  Proof(const PhasedParameterSource& phases, const abc::MethodBody& body,
        const abc::FrameLayout& frame, std::uint32_t length)
      : phases_(phases),
        body_(body),
        g_(phases.Graph()),
        frame_(frame),
        length_(length) {}
  PhasedParameterCertificate Run() {
    Need(length_ < frame_.parameters && !g_.phases.empty() &&
         g_.ops.size() == body_.instructions.size());
    Need(phases_.input.frame == frame_);
    if (phases_.control) {
      const auto checked = VerifyExceptionControl(body_, g_, phases_.input,
          phases_.regions, *phases_.control, phases_.protocols);
      CheckResult(checked);
    } else {
      const auto checked = VerifyExceptionPlan(body_, g_, phases_.input,
          phases_.regions);
      CheckResult(checked);
    }
    c_.formals = frame_.parameters;
    c_.length = length_;
    auto parameters = BuildParameterPlan(g_, frame_.parameters);
    CheckResult(parameters);
    p_ = std::get<ParameterPlan>(std::move(parameters));
    auto ids = AnalyzeValueIdentities(g_);
    CheckResult(ids);
    ids_ = std::get<ValueIdentities>(std::move(ids));
    auto flow = BuildNormalFlow(body_);
    CheckResult(flow);
    flow_ = std::get<NormalFlow>(std::move(flow));
    if (Generator() && phases_.invocation_end) {
      // Normalization proves a single preparation boundary with no return
      // into its prefix. A resumed loop need not terminate, so it cannot
      // serve as the exit for invocation-arm postdominance.
      const auto resume = std::ranges::find_if(flow_.blocks, [&](const FlowBlock& block) {
        return !Invocation({block.first_instruction + block.instruction_count - 1});
      });
      Need(resume != flow_.blocks.end(), Error::kDecision);
      resume->successor_count = 0;
      flow_.blocks.erase(resume + 1, flow_.blocks.end());
    }
    atoms_.resize(g_.values.size());
    known_.resize(g_.values.size());
    visited_.resize(flow_.blocks.size());
    prefix_.resize(g_.ops.size());
    defaulted_.resize(frame_.parameters);
    phi_first_.resize(g_.blocks.size() + 1);
    for (const auto& v : g_.values) {
      if (const auto* phi = std::get_if<PhiDefinition>(&v.origin))
        ++phi_first_[phi->block.value + 1];
    }
    for (std::size_t i = 1; i < phi_first_.size(); ++i) {
      phi_first_[i] += phi_first_[i - 1];
    }
    phis_.resize(phi_first_.back());
    auto cursors = phi_first_;
    for (std::uint32_t i = 0; i < g_.values.size(); ++i) {
      if (const auto* phi = std::get_if<PhiDefinition>(&g_.values[i].origin))
        phis_[cursors[phi->block.value]++] = {i};
    }
    if (const auto* cells = phases_.cells) {
      cells_.resize(cells->cells.size());
      cell_stores_.resize(cells->cells.size());
      for (std::uint32_t i = 0; i < cells_.size(); ++i) cells_[i].value = i;
    }
    Postdominators();
    try {
      Walk();
    } catch (Error e) {
      if (e == Error::kResourceLimit || e == Error::kWorkLimit ||
          e == Error::kInput || e == Error::kCorrespondence || Generator())
        throw;
      c_.defaults.clear();
      c_.prefix.clear();
      c_.length_marker = length_;
    }
    if (!phases_.control) {
      // Native initializer evaluation precedes body handlers. Moving an
      // operation that could enter one needs the legacy whole-body proof.
      for (const auto& exit : g_.exceptional_exits) {
        Need(!exit.handler || !prefix_[exit.op.value], Error::kDecision);
      }
    }
    return std::move(c_);
  }

 private:
  // A generator evaluates its defaults at invocation. Normalization may
  // remove all generator opcodes, so retain the verified callable kind.
  bool Generator() const { return IsGeneratorCallable(phases_.callable); }
  bool Invocation(OpId op) const {
    if (!Generator() || !phases_.invocation_end) return true;
    const auto& origin = g_.origins[g_.ops[op.value].origin.value];
    return origin.original.value_or(origin.pc) < *phases_.invocation_end;
  }
  void Walk() {
    BlockId block{0};
    std::uint32_t next = length_;
    for (;;) {
      Need(block.value < flow_.blocks.size() && !visited_[block.value],
           Error::kOrder);
      visited_[block.value] = 1;
      const auto& b = flow_.blocks[block.value];
      std::optional<OpId> branch;
      for (std::uint32_t i = b.first_instruction;
           i < b.first_instruction + b.instruction_count; ++i) {
        if (!Invocation({i})) goto finished;
        if (std::holds_alternative<ValueBranch>(g_.ops[i].operation)) {
          branch = OpId{i};
          break;
        }
        if (!Execute({i}, false, nullptr)) goto finished;
      }
      if (!branch) {
        if (b.successor_count != 1) break;
        block = b.successors[0].target;
        continue;
      }
      {
        const auto condition = Operand(*branch, OperandRole::kCondition);
        const auto atom = Resolve(condition);
        if (atom.kind != AtomKind::kTest || atom.value < next) break;
        Need(atom.value < frame_.parameters &&
                 (c_.defaults.empty() ? atom.value == length_ : true),
             Error::kOrdinal);
        Need(post_.nodes[block.value].parent.has_value(), Error::kDecision);
        const auto join = *post_.nodes[block.value].parent;
        Need(join.value < flow_.blocks.size() && b.successor_count == 2,
             Error::kDecision);
        const auto* predicate =
            std::get_if<ValueBranch>(&g_.ops[branch->value].operation);
        Need(predicate &&
                 (predicate->predicate == UnaryOperator::kFalseOrZero ||
                  predicate->predicate == UnaryOperator::kTrueOrNonzeroNumber),
             Error::kDecision);
        const bool missing_taken =
            (predicate->predicate == UnaryOperator::kTrueOrNonzeroNumber) ==
            atom.equal;
        const auto missing = b.successors[missing_taken ? 0 : 1].target;
        const auto provided = b.successors[missing_taken ? 1 : 0].target;
        const auto condition_id = std::get_if<ValueId>(&condition);
        Need(condition_id, Error::kDecision);
        const auto comparison_id = ids_.canonical[condition_id->value];
        const auto* comparison =
            std::get_if<OpResult>(&g_.values[comparison_id.value].origin);
        Need(comparison, Error::kDecision);
        PhasedParameterDefault d{};
        d.ordinal = atom.value;
        Need(p_.formals[d.ordinal].entry.has_value(), Error::kOrdinal);
        d.entry = *p_.formals[d.ordinal].entry;
        d.comparison = comparison->op;
        d.decision = *branch;
        const auto& before = g_.blocks[g_.ops[branch->value].block.value];
        Need(before.edge_count == 1, Error::kDecision);
        const auto commit = g_.edges[before.first_edge.value].target;
        Need(g_.phases[commit.value].phase == ExceptionPhase::kCommit,
             Error::kDecision);
        const auto& raw = g_.blocks[commit.value];
        bool have_provided = false, have_missing = false;
        for (std::uint32_t e = 0; e < raw.edge_count; ++e) {
          const EdgeId id{raw.first_edge.value + e};
          const auto kind = g_.edges[id.value].kind;
          if (kind == FlowEdgeKind::kTaken ||
              kind == FlowEdgeKind::kFallthrough) {
            const bool taken = kind == FlowEdgeKind::kTaken;
            if (taken == missing_taken) {
              d.missing = id;
              have_missing = true;
            } else {
              d.provided = id;
              have_provided = true;
            }
          }
        }
        Need(have_provided && have_missing, Error::kDecision);
        d.join = g_.ops[flow_.blocks[join.value].first_instruction].block;
        const auto marked = c_.prefix.size();
        Replay(*branch);
        Mark(*branch);
        // Arms have independent private-cell states. Sparse undo logs charge
        // each actual write, never clone an environment per parameter.
        std::pmr::map<std::uint32_t, Atom> saved,
            provided_cells;
        try {
        Arm(provided, join, false, d, saved);
        for (const auto& [cell, old] : saved) {
          provided_cells.emplace(cell, cells_[cell]);
          cells_[cell] = old;
        }
        capture_.reset();
        member_.reset();
        module_.reset();
        excluded_exit_.reset();
        Arm(missing, join, true, d, saved);
        Need(!d.initializer_ops.empty(), Error::kInitializer);
        std::optional<PhasedDefaultValue> fallback;
        for (std::uint32_t k = phi_first_[d.join.value];
             k < phi_first_[d.join.value + 1]; ++k) {
          const auto value = phis_[k];
          std::optional<Atom> first;
          bool different = false;
          bool formal = false;
          std::optional<PhasedDefaultValue> literal;
          bool alternatives = true, closed = true;
          ForPhi(value, [&](const Atom& a, const OperandUse& use) {
            if (excluded_exit_ && use.incoming) {
              if (const auto* edge = std::get_if<EdgeId>(&*use.incoming);
                  edge && g_.phases[g_.edges[edge->value].source.value].operation == excluded_exit_) return;
            }
            alternatives &=
                (a.kind == AtomKind::kFormal && a.value == d.ordinal) ||
                a.kind == AtomKind::kInitializer;
            const auto* edge =
                use.incoming ? std::get_if<EdgeId>(&*use.incoming) : nullptr;
            if (!edge)
              closed = false;
            else {
              const auto& input = g_.phases[g_.edges[edge->value].source.value];
              closed &= input.operation && prefix_[input.operation->value];
            }
            if (!first)
              first = a;
            else
              different |= !Same(*first, a);
            formal |= a.kind == AtomKind::kFormal && a.value == d.ordinal;
            if (a.kind == AtomKind::kInitializer) {
              if (literal)
                Need(SameDefault(*literal, a.fallback), Error::kInitializer);
              literal = a.fallback;
            }
          });
          if (different && formal && literal && alternatives && closed) {
            if (fallback)
              Need(SameDefault(*fallback, *literal), Error::kInitializer);
            fallback = literal;
            known_[value.value] = 1;
            atoms_[value.value] = {AtomKind::kInitialized, d.ordinal};
            Append(d.initialized, value);
          } else if (different) {
            known_[value.value] = 1;
            atoms_[value.value] = {AtomKind::kInvalid, value.value};
          } else if (first) {
            known_[value.value] = 1;
            atoms_[value.value] = *first;
          }
        }
        for (const auto& [cell, old] : saved) {
          const auto present =
              provided_cells.contains(cell) ? provided_cells.at(cell) : old;
          const auto absent = cells_[cell];
          if (present.kind == AtomKind::kFormal && present.value == d.ordinal &&
              absent.kind == AtomKind::kInitializer) {
            if (fallback)
              Need(SameDefault(*fallback, absent.fallback), Error::kInitializer);
            fallback = absent.fallback;
            cells_[cell] = {AtomKind::kInitialized, d.ordinal};
          } else
            Need(Same(present, absent), Error::kCapture);
        }
        if (!fallback)
          for (const auto op : d.initializer_ops) {
            if (g_.ops[op.value].result) {
              const auto a = Resolve(ValueOperand{*g_.ops[op.value].result});
              if (a.kind == AtomKind::kInitializer) {
                if (fallback)
                  Need(SameDefault(*fallback, a.fallback), Error::kInitializer);
                fallback = a.fallback;
              }
            }
          }
        Need(fallback.has_value(), Error::kInitializer);
        // A native binding reference owns the read and its TDZ check. An
        // initializer that discards this read needs a full expression proof.
        if (capture_) {
          Need(SameDefault(*fallback, *capture_) && capture_->guard &&
              prefix_[capture_->guard->value], Error::kInitializer);
          Need(!Generator() || phases_.invocation_end.has_value(), Error::kInitializer);
        }
        if (module_) Need(SameDefault(*fallback, *module_) &&
            (!module_->guard || prefix_[module_->guard->value]), Error::kInitializer);
        if (member_) Need(SameDefault(*fallback, *member_), Error::kInitializer);
        d.fallback = *fallback;
        if (const auto* number = std::get_if<Float64Bits>(&d.fallback))
          Need(std::isfinite(std::bit_cast<double>(number->value)),
               Error::kInitializer);
        if (const auto* special = std::get_if<SpecialValue>(&d.fallback))
          Need(*special != SpecialValue::kNaN &&
                   *special != SpecialValue::kInfinity,
               Error::kInitializer);
        // Every missing-arm value must be the same initializer, with no other
        // private-state change. A changed accumulator is allowed only if its
        // SSA value is closed by the final use census below.
        for (const auto op : d.initializer_ops) {
          const auto& operation = g_.ops[op.value];
          if (operation.result) {
            const auto a = Resolve(ValueOperand{*operation.result});
            if (a.kind == AtomKind::kInitializer &&
                SameDefault(a.fallback, d.fallback))
              d.initializer = op;
          }
        }
        if (std::holds_alternative<abc::PoolIndex>(d.fallback)) {
          bool found = false;
          for (const auto op : d.initializer_ops) {
            if (const auto* text =
                    std::get_if<ValueString>(&g_.ops[op.value].operation);
                text && text->string == std::get<abc::PoolIndex>(d.fallback)) {
              d.initializer = op;
              found = true;
              break;
            }
          }
          Need(found, Error::kInitializer);
        }
        if (module_) d.initializer = module_->read;
        if (member_) d.initializer = member_->read;
        if (capture_) d.initializer = capture_->read;
        Need(g_.ops[d.initializer.value].result.has_value(),
             Error::kInitializer);
        } catch (Error e) {
          // This and every later default stay in the body; earlier ones hold.
          if ((e != Error::kInitializer && e != Error::kCapture) ||
              c_.defaults.empty() || Generator())
            throw;
          for (const auto& [cell, old] : saved) {
            cells_[cell] = old;
          }
          while (c_.prefix.size() > marked) {
            prefix_[c_.prefix.back().value] = 0;
            c_.prefix.pop_back();
          }
          goto finished;
        }
        defaulted_[d.ordinal] = 1;
        next = d.ordinal + 1;
        Append(c_.defaults, std::move(d));
        block = join;
      }
    }
  finished:
    Need(!c_.defaults.empty(), Error::kInitializer);
    // A native initialized argument cannot replace an escaping raw argument or
    // a branch-private temporary. Use the original phase SSA, including catch
    // snapshots; never a normal-only liveness approximation.
    std::vector<std::uint8_t> tainted, initialized;
    std::vector<ValueId> queue;
    tainted.resize(g_.values.size());
    initialized.resize(g_.values.size());
    queue.reserve(g_.values.size());
    for (const auto& d : c_.defaults)
      for (const auto v : d.initialized) {
        initialized[v.value] = 1;
      }
    const auto seed = [&](ValueId v) {
      if (!initialized[v.value] && !tainted[v.value]) {
        tainted[v.value] = 1;
        queue.push_back(v);
      }
    };
    for (const auto& d : c_.defaults) {
      seed(d.entry);
      if (g_.ops[d.comparison.value].result)
        seed(*g_.ops[d.comparison.value].result);
      for (const auto op : d.initializer_ops)
        if (g_.ops[op.value].result) seed(*g_.ops[op.value].result);
    }
    for (const auto op : c_.prefix)
      if (g_.ops[op.value].result) {
        const auto a = Resolve(ValueOperand{*g_.ops[op.value].result});
        if (a.kind == AtomKind::kFormal && defaulted_[a.value])
          seed(*g_.ops[op.value].result);
      }
    for (std::size_t head = 0; head < queue.size(); ++head) {
      for (auto at = g_.values[queue[head].value].first_use; at;) {
        const auto& use = g_.uses[at->value];
        at = use.next;
        if (use.life != ValueLife::kLive) continue;
        if (const auto* value = std::get_if<ValueId>(&use.owner))
          seed(*value);
        else {
          const auto op = std::get<OpId>(use.owner);
          Need(prefix_[op.value], Error::kEscape);
          if (g_.ops[op.value].result) seed(*g_.ops[op.value].result);
        }
      }
    }
    for (const auto a : cells_) {
      Need(!(a.kind == AtomKind::kFormal && defaulted_[a.value]),
           Error::kCapture);
    }
    // No external normal or catch entry may enter the moved prologue.
    for (const auto& e : g_.edges) {
      const auto& target = g_.phases[e.target.value];
      const auto& source = g_.phases[e.source.value];
      if (target.operation && prefix_[target.operation->value])
        Need(source.operation && prefix_[source.operation->value],
             Error::kDecision);
    }
  }
  template <class T, class E>
  void CheckResult(const std::variant<T, E>& r) {
    if (const auto* e = std::get_if<E>(&r)) {
      if constexpr (std::is_enum_v<E>) {
        if constexpr (requires { E::kResourceLimit; })
          if (*e == E::kResourceLimit) throw Error::kResourceLimit;
        if constexpr (requires { E::kWorkLimit; })
          if (*e == E::kWorkLimit) throw Error::kWorkLimit;
      } else if constexpr (requires { e->kind; }) {
        if (e->kind == FlowError::kResourceLimit) throw Error::kResourceLimit;
      }
      throw Error::kInput;
    }
  }
  template <class T, class U>
  void Append(std::vector<T>& v, U&& x) {
    if (v.size() == v.capacity()) {
      const auto n = std::max<std::size_t>(1, v.capacity() * 2);
      v.reserve(n);
    }
    v.push_back(std::forward<U>(x));
  }
  ValueOperand Operand(OpId op, OperandRole role) {
    const auto& o = g_.ops[op.value];
    for (std::uint32_t i = 0; i < o.use_count; ++i) {
      const auto& u = g_.uses[o.first_use.value + i];
      if (u.role == role) return u.operand;
    }
    throw Error::kInput;
  }
  Atom Resolve(const ValueOperand& operand) {
    if (const auto* s = std::get_if<SpecialValue>(&operand))
      return {AtomKind::kInitializer, 0, *s};
    if (const auto* n = std::get_if<analysis::IntegerLiteral>(&operand))
      return {AtomKind::kInitializer, 0, *n};
    if (const auto* n = std::get_if<Float64Bits>(&operand))
      return {AtomKind::kInitializer, 0, *n};
    const auto id = ids_.canonical[std::get<ValueId>(operand).value];
    if (known_[id.value]) return atoms_[id.value];
    const auto& v = g_.values[id.value];
    Atom result{AtomKind::kUnknown, id.value};
    if (const auto* entry = std::get_if<EntryDefinition>(&v.origin)) {
      if (const auto* p = std::get_if<ParameterEntry>(entry))
        result = {AtomKind::kFormal, p->index};
      else if (std::holds_alternative<ReceiverEntry>(*entry))
        result = {AtomKind::kReceiver};
    } else if (const auto* op = std::get_if<OpResult>(&v.origin)) {
      const auto& o = g_.ops[op->op.value];
      if (std::holds_alternative<ValueCopy>(o.operation) && o.use_count == 1)
        result = Resolve(g_.uses[o.first_use.value].operand);
      else if (const auto* s = std::get_if<ValueString>(&o.operation);
               s && s->kind == PoolTextKind::kString)
        result = {AtomKind::kInitializer, 0, s->string};
      else if (const auto* object = std::get_if<ValueObjectAllocation>(&o.operation);
               object && !object->literal)
        result = {AtomKind::kInitializer, op->op.value, PhasedEmptyObject{}};
      else if (const auto* array = std::get_if<ValueArrayAllocation>(&o.operation);
               array && !array->literal)
        result = {AtomKind::kInitializer, op->op.value, PhasedEmptyArray{}};
    }
    known_[id.value] = 1;
    atoms_[id.value] = result;
    return result;
  }
  void Set(OpId op, Atom a) {
    if (g_.ops[op.value].result) {
      const auto id = ids_.canonical[g_.ops[op.value].result->value];
      known_[id.value] = 1;
      atoms_[id.value] = a;
    }
  }
  void Replay(OpId op) {
    const auto& site = body_.instructions[op.value];
    const auto& expected =
        phases_.input.flow.instructions[op.value];
    Need(site.offset == expected.pc, Error::kCorrespondence);
    const auto lifted = LiftSemanticInstruction(
        site, phases_.Identity().profile, frame_.registers, &frame_);
    const auto* instruction = std::get_if<SemanticInstruction>(&lifted);
    Need(instruction &&
             SamePreludeOperation(instruction->operation, expected.operation),
         Error::kCorrespondence);
  }
  void Mark(OpId op) {
    Need(!prefix_[op.value], Error::kOrder);
    prefix_[op.value] = 1;
    Append(c_.prefix, op);
  }
  std::optional<CellId> CellAt(OpId op) const {
    const auto* p = phases_.cells;
    return p && op.value < p->operations.size() ? p->operations[op.value]
                                                : std::nullopt;
  }
  const GuardedRead* CaptureGuard(OpId read) {
    if (!guarded_) {
      auto result = ProveGuardedReads(g_);
      if (const auto* error = std::get_if<GuardedReadError>(&result)) {
        if (*error == GuardedReadError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == GuardedReadError::kWorkLimit) throw Error::kWorkLimit;
        throw Error::kInitializer;
      }
      guarded_ = std::get<GuardedReads>(std::move(result));
    }
    const auto& reads = guarded_->reads;
    const auto found = std::ranges::lower_bound(reads, read, {}, &GuardedRead::read);
    return found != reads.end() && found->read == read && !found->handler
        ? &*found : nullptr;
  }
  bool AvailableBase(const Atom& base, std::uint32_t ordinal) const {
    if (base.kind == AtomKind::kReceiver) return !IsArrowCallable(phases_.callable);
    return base.value < ordinal &&
        (base.kind == AtomKind::kInitialized ||
         (base.kind == AtomKind::kFormal && !defaulted_[base.value]));
  }
  bool Execute(OpId op, bool initializer, PhasedParameterDefault* d,
               std::pmr::map<std::uint32_t, Atom>* undo = nullptr) {
    const auto& o = g_.ops[op.value];
    if (o.life != ValueLife::kLive) return true;
    const bool push = std::holds_alternative<ValueEnvironmentPush>(o.operation);
    const bool load = std::holds_alternative<ValueLexicalLoad>(o.operation),
               store = std::holds_alternative<ValueLexicalStore>(o.operation);
    const bool paired_guard = initializer &&
        ((capture_ && capture_->guard == op) || (module_ && module_->guard == op));
    const bool pure = o.normal == LanguageEffect::kNone &&
                      o.before_throw == LanguageEffect::kNone &&
                      o.exceptional == ExceptionalCompletion::kImpossible;
    // A fresh empty literal is admitted only as a missing-arm initializer.
    const auto* object = std::get_if<ValueObjectAllocation>(&o.operation);
    const auto* array = std::get_if<ValueArrayAllocation>(&o.operation);
    const bool allocation = initializer && o.result &&
                            ((object && !object->literal) ||
                             (array && !array->literal)) &&
                            o.use_count == 0;
    // A getter must run exactly once on the missing path. Retain its
    // operation identity through copies and demand it at the default join.
    if (initializer && Generator() && phases_.invocation_end && d && o.result) {
      if (const auto* named = std::get_if<ValueNamedRead>(&o.operation)) {
        if (member_ || named->lookup != PropertyLookup::kObject || o.use_count != 1) return false;
        const auto base = Resolve(g_.uses[o.first_use.value].operand);
        if (!AvailableBase(base, d->ordinal)) return false;
        member_ = PhasedMemberRead{op, named->name, std::nullopt};
        if (base.kind != AtomKind::kReceiver) member_->parameter = base.value;
      } else if (const auto* self = std::get_if<ValueThisProperty>(&o.operation)) {
        if (member_ || self->kind != ThisPropertyKind::kReadName || !self->name ||
            IsArrowCallable(phases_.callable)) return false;
        member_ = PhasedMemberRead{op, *self->name, std::nullopt};
      }
    }
    if (const auto* read = std::get_if<ValueModuleRead>(&o.operation); initializer && read) {
      // A guarded local binding is evaluated only on the missing arm.
      // Keep its resolved symbol and guard together across the body rewrite.
      if (!phases_.modules || used_module_ || phases_.modules->identity != phases_.identity ||
          phases_.modules->method != phases_.method || !IsAsyncCallable(phases_.callable) || module_ || !d || !o.result ||
          read->space != ModuleSpace::kLocal || read->loading != ModuleLoading::kOrdinary ||
          read->domain != ModuleDomain::kOrdinary || read->request_namespace) return false;
      const auto& reads = phases_.modules->evaluations;
      const auto found = std::lower_bound(reads.begin(), reads.end(), op,
          [](const ModuleEvaluation& e, OpId id) { return e.pair.read < id; });
      if (found == reads.end() || found->pair.read != op || found->pair.approximate || !found->pair.guard ||
          found->read != *read || found->target.owner != phases_.modules->owner) return false;
      used_module_ = true;  // Only one module alias lookup per signature.
      module_ = PhasedModuleRead{op, found->pair.guard, found->target};
      Set(op, {AtomKind::kInitializer, op.value, *module_});
    } else if (member_ && member_->read == op) {
      Set(op, {AtomKind::kInitializer, op.value, *member_});
    } else if (const auto* predicate = std::get_if<ValueUnary>(&o.operation);
               initializer && predicate && predicate->op == UnaryOperator::kToBoolean &&
               o.result && o.use_count == 1 && pure) {
      const auto operand = Resolve(g_.uses[o.first_use.value].operand);
      const auto* n = std::get_if<analysis::IntegerLiteral>(&operand.fallback);
      if (operand.kind != AtomKind::kInitializer || !n) return false;
      Set(op, {AtomKind::kInitializer, op.value, n->value ? SpecialValue::kTrue : SpecialValue::kFalse});
    } else if (const auto* unary = std::get_if<ValueUnary>(&o.operation);
               initializer && unary && unary->op == UnaryOperator::kNegate && o.result && o.use_count == 1) {
      // A proven positive int32 needs no user conversion and negates exactly.
      // Leave zero (negative zero) and overflow-sensitive inputs unfused.
      const auto operand = Resolve(g_.uses[o.first_use.value].operand);
      const auto* integer = std::get_if<analysis::IntegerLiteral>(&operand.fallback);
      if (operand.kind != AtomKind::kInitializer || !integer || integer->value <= 0) return false;
      Set(op, {AtomKind::kInitializer, op.value, analysis::IntegerLiteral{-integer->value}});
    } else if (!(pure || push || load || store || allocation || paired_guard)) return false;
    else if (push) {
      if (initializer) return false;
      Set(op, {});
    } else if ((load || store) &&
               o.exceptional != ExceptionalCompletion::kImpossible)
      return false;
    else if (load || store) {
      // The initializer can consume an enclosing binding reference or read
      // private frame storage proved initialized on the same entry path.
      const auto cell = CellAt(op);
      if (!cell) return false;
      const auto& storage = phases_.cells->cells[cell->value].storage;
      if (const auto* incoming = std::get_if<IncomingCell>(&storage)) {
        if (!initializer || !load || capture_ || !d) return false;
        const auto* guard = CaptureGuard(op);
        if (!guard) return false;
        const auto& origin = g_.origins[o.origin.value];
        const auto* raw = std::get_if<LexicalLoad>(
            &phases_.input.flow.instructions[origin.site.value].operation);
        Need(raw, Error::kCorrespondence);
        capture_ = SignatureCapture{d->ordinal, op, guard->guard, {origin.site.value}, raw->address, *incoming};
        Set(op, {AtomKind::kInitializer, op.value, *capture_});
      } else if (!prefix_[std::get<AllocatedCell>(storage).allocation.value]) {
        return false;
      } else if (load) {
        Set(op, cells_[cell->value]);
      } else {
        const auto a = Resolve(Operand(op, OperandRole::kStoredValue));
        if (undo && !undo->contains(cell->value)) {
          undo->emplace(cell->value, cells_[cell->value]);
        }
        cells_[cell->value] = a;
        if (a.kind == AtomKind::kFormal) cell_stores_[cell->value] = op;
        if (initializer) {
          Need(d && a.kind == AtomKind::kInitializer, Error::kInitializer);
          const auto& before = g_.blocks[o.block.value];
          std::optional<WorkBlockId> commit;
          for (std::uint32_t e = 0; e < before.edge_count; ++e) {
            const auto target = g_.edges[before.first_edge.value + e].target;
            if (g_.phases[target.value].phase == ExceptionPhase::kCommit)
              commit = target;
          }
          Need(commit.has_value(), Error::kCapture);
          Need(cell_stores_[cell->value].has_value(), Error::kCapture);
          Append(d->captures,
                 PhasedParameterCommit{op, *cell_stores_[cell->value], *cell,
                                       o.block, *commit});
        }
      }
    } else if (const auto* binary = std::get_if<ValueBinary>(&o.operation)) {
      if (initializer) return false;
      if (binary->op != BinaryOperator::kStrictEqual &&
          binary->op != BinaryOperator::kStrictNotEqual)
        return false;
      auto left = Resolve(Operand(op, OperandRole::kLeft)),
           right = Resolve(Operand(op, OperandRole::kRight));
      if (right.kind == AtomKind::kFormal) std::swap(left, right);
      if (left.kind != AtomKind::kFormal || right.kind != AtomKind::kInitializer ||
          !std::holds_alternative<SpecialValue>(right.fallback) ||
          std::get<SpecialValue>(right.fallback) != SpecialValue::kUndefined)
        return false;
      Set(op, {AtomKind::kTest, left.value, SpecialValue::kUndefined,
               binary->op == BinaryOperator::kStrictEqual});
    } else if (allocation) {
      Need(Resolve(ValueOperand{*o.result}).kind == AtomKind::kInitializer,
           Error::kInitializer);
    } else if (std::holds_alternative<ValueCopy>(o.operation) ||
               std::holds_alternative<ValueString>(o.operation)) {
      if (o.result) {
        const auto a = Resolve(ValueOperand{*o.result});
        if (initializer && a.kind != AtomKind::kInitializer &&
            !(Generator() && d && AvailableBase(a, d->ordinal))) return false;
      }
    } else if (!paired_guard && !std::holds_alternative<ValueNop>(o.operation) &&
               !std::holds_alternative<ValueJump>(o.operation))
      return false;
    // Pure body operations can end the preparatory interval. Check raw
    // correspondence only for operations the proof is about to own.
    Replay(op);
    Mark(op);
    if (initializer) {
      Need(d, Error::kInitializer);
      Append(d->initializer_ops, op);
    }
    return true;
  }
  // A compiler may materialize a constant predicate as two literal arms.
  // Only the selected arm contributes an incoming value at the outer join.
  // Keep both arms in the replay and escape census.
  BlockId ConstantArm(const FlowBlock& block, OpId test, BlockId join,
                      PhasedParameterDefault& d) {
    Need(!excluded_exit_ && g_.ops[test.value].life == ValueLife::kLive, Error::kDecision);
    const auto* branch = std::get_if<ValueBranch>(&g_.ops[test.value].operation);
    Need(branch && (branch->predicate == UnaryOperator::kFalseOrZero ||
                    branch->predicate == UnaryOperator::kTrueOrNonzeroNumber), Error::kDecision);
    const auto atom = Resolve(Operand(test, OperandRole::kCondition));
    const auto* flag = std::get_if<SpecialValue>(&atom.fallback);
    Need(atom.kind == AtomKind::kInitializer && flag &&
         (*flag == SpecialValue::kTrue || *flag == SpecialValue::kFalse), Error::kDecision);
    const bool taken = (*flag == SpecialValue::kTrue) ==
                       (branch->predicate == UnaryOperator::kTrueOrNonzeroNumber);
    const auto selected = block.successors[taken ? 0 : 1].target;
    const auto excluded = block.successors[taken ? 1 : 0].target;
    if (incoming_.empty()) {
      incoming_.resize(g_.blocks.size());
      for (const auto& edge : g_.edges) ++incoming_[edge.target.value];
    }
    for (const auto id : {selected, excluded}) {
      Need(id.value < flow_.blocks.size() && id != join && !visited_[id.value], Error::kDecision);
      const auto& arm = flow_.blocks[id.value];
      Need(incoming_[g_.ops[arm.first_instruction].block.value] == 1, Error::kDecision);
      Need(arm.successor_count == 1 && arm.successors[0].target == join, Error::kDecision);
      for (unsigned i = arm.first_instruction; i < arm.first_instruction + arm.instruction_count; ++i) {
        const auto& op = g_.ops[i];
        Need(Invocation({i}) && op.normal == LanguageEffect::kNone &&
             op.before_throw == LanguageEffect::kNone && op.exceptional == ExceptionalCompletion::kImpossible &&
             (std::holds_alternative<ValueCopy>(op.operation) ||
              std::holds_alternative<ValueJump>(op.operation)), Error::kDecision);
      }
    }
    Replay(test);
    Mark(test);
    visited_[excluded.value] = 1;
    const auto& dead = flow_.blocks[excluded.value];
    for (unsigned i = dead.first_instruction; i < dead.first_instruction + dead.instruction_count; ++i)
      Need(Execute({i}, true, &d), Error::kInitializer);
    excluded_exit_ = OpId{dead.first_instruction + dead.instruction_count - 1};
    return selected;
  }
  void Arm(BlockId at, BlockId join, bool missing, PhasedParameterDefault& d,
           std::pmr::map<std::uint32_t, Atom>& undo) {
    while (at != join) {
      Need(at.value < flow_.blocks.size() && !visited_[at.value],
           Error::kDecision);
      visited_[at.value] = 1;
      const auto& b = flow_.blocks[at.value];
      for (std::uint32_t i = b.first_instruction;
           i < b.first_instruction + b.instruction_count; ++i) {
        if (missing && b.successor_count == 2 && i + 1 == b.first_instruction + b.instruction_count) {
          Need(Invocation({i}), Error::kDecision);
          at = ConstantArm(b, {i}, join, d);
          break;
        }
        Need(Invocation({i}) && Execute({i}, missing, &d, &undo), Error::kInitializer);
      }
      if (missing && b.successor_count == 2) continue;
      Need(b.successor_count == 1, Error::kDecision);
      at = b.successors[0].target;
    }
  }
  template <class F>
  void ForPhi(ValueId value, F f) {
    for (const auto u : phi_inputs_[value.value]) {
      f(Resolve(g_.uses[u.value].operand), g_.uses[u.value]);
    }
  }
  void Postdominators() {
    auto built = BuildNormalPostdominators(flow_);
    CheckResult(built);
    post_ = std::get<DominatorTree>(std::move(built));
    // Sparse phi input lists. Every use is visited once, not once per default.
    phi_inputs_.resize(g_.values.size());
    for (std::uint32_t u = 0; u < g_.uses.size(); ++u) {
      if (const auto* v = std::get_if<ValueId>(&g_.uses[u].owner))
        Append(phi_inputs_[v->value], UseId{u});
    }
  }
  const PhasedParameterSource& phases_;
  const abc::MethodBody& body_;
  const ValueProgram& g_;
  const abc::FrameLayout& frame_;
  std::uint32_t length_;

  ParameterPlan p_;
  ValueIdentities ids_;
  NormalFlow flow_;
  DominatorTree post_;
  PhasedParameterCertificate c_;
  std::optional<GuardedReads> guarded_;
  std::optional<SignatureCapture> capture_;
  std::optional<PhasedMemberRead> member_;
  std::optional<PhasedModuleRead> module_;
  bool used_module_ = false;
  std::vector<Atom> atoms_, cells_;
  std::vector<std::optional<OpId>> cell_stores_;
  std::vector<std::uint8_t> known_, visited_, prefix_, defaulted_;
  std::optional<OpId> excluded_exit_;
  std::vector<std::uint32_t> incoming_;
  std::vector<std::uint32_t> phi_first_;
  std::vector<ValueId> phis_;
  std::vector<std::vector<UseId>> phi_inputs_;
};
}  // namespace
std::variant<PhasedParameterCertificate, PhasedParameterError>
ProvePhasedParameterDefaults(const PhasedParameterSource& p, const abc::MethodBody& b,
                             const abc::FrameLayout& f, std::uint32_t l) {
  try {
    return Proof(p, b, f, l).Run();
  } catch (Error e) {
    return e;
  } catch (TreeStructureError e) {
    return e == TreeStructureError::kWorkLimit ? Error::kWorkLimit
                                               : Error::kResourceLimit;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
std::variant<std::uint64_t, PhasedParameterError> VerifyPhasedParameterDefaults(
    const PhasedParameterSource& p, const abc::MethodBody& b, const abc::FrameLayout& f,
    const PhasedParameterCertificate& c) {
  auto fresh = ProvePhasedParameterDefaults(p, b, f, c.length);
  if (const auto* e = std::get_if<Error>(&fresh)) return *e;
  const auto& v = std::get<PhasedParameterCertificate>(fresh);
  if (v.formals != c.formals || v.defaults.size() != c.defaults.size() ||
      v.prefix != c.prefix || v.length_marker != c.length_marker)
    return Error::kCorrespondence;
  for (std::size_t i = 0; i < v.defaults.size(); ++i) {
    const auto& a = v.defaults[i];
    const auto& d = c.defaults[i];
    if (a.ordinal != d.ordinal) return Error::kOrdinal;
    if (a.entry != d.entry || a.initialized != d.initialized)
      return Error::kCorrespondence;
    if (a.comparison != d.comparison || a.decision != d.decision ||
        a.provided != d.provided || a.missing != d.missing || a.join != d.join)
      return Error::kDecision;
    if (a.initializer != d.initializer ||
        a.initializer_ops != d.initializer_ops ||
        !SameDefault(a.fallback, d.fallback))
      return Error::kInitializer;
    if (a.captures.size() != d.captures.size()) return Error::kCapture;
    for (std::size_t k = 0; k < a.captures.size(); ++k) {
      const auto& x = a.captures[k];
      const auto& y = d.captures[k];
      if (x.store != y.store || x.initial_store != y.initial_store ||
          x.cell != y.cell || x.before != y.before || x.commit != y.commit)
        return Error::kCapture;
    }
  }
  return std::uint64_t{};
}
std::variant<std::shared_ptr<const PhasedParameterDefaults>,
             PhasedParameterError>
PhasedParameterDefaults::Build(PhasedBody p, abc::MethodBody b,
                               const abc::FrameLayout& f, std::uint32_t l) {
  const auto protocol = p.ForOfInput();
  auto proof = ProvePhasedParameterDefaults(p.ParameterSource(),
      protocol ? protocol->body : b, f, l);
  if (const auto* e = std::get_if<Error>(&proof)) return *e;
  std::optional<abc::MethodBody> body;
  if (!protocol) body.emplace(std::move(b));
  return Seal(std::move(p), std::move(body), f,
      std::get<PhasedParameterCertificate>(std::move(proof)));
}
std::variant<std::shared_ptr<const PhasedParameterDefaults>, PhasedParameterError>
PhasedParameterDefaults::Build(std::shared_ptr<PhasedParameterPrelude> prelude,
    abc::MethodBody body, const abc::FrameLayout& frame) {
  // The prelude checked original phases and the prefix's own operations
  // before returning to this reader. The same arenas move straight into
  // the owner. The residual is always a separate body and still undergoes
  // independent control, source input and signature verification.
  if (!prelude || !prelude->Matches(body, frame)) return Error::kCorrespondence;
  auto proof = std::move(prelude->certificate_);
  return Seal(std::shared_ptr<const PhasedParameterPrelude>(std::move(prelude)),
      std::move(body), frame, std::move(proof));
}
std::variant<std::shared_ptr<const PhasedParameterDefaults>, PhasedParameterError>
PhasedParameterDefaults::Seal(OriginalInput original, std::optional<abc::MethodBody> body,
    const abc::FrameLayout& f, PhasedParameterCertificate c) {
  const auto count = c.defaults.size();
  try {
    auto owner = std::shared_ptr<PhasedParameterDefaults>(
        new PhasedParameterDefaults(std::move(original), std::move(body), f,
                                    std::move(c)));
    owner->strings_.reserve(count);
    for (const auto& d : owner->evidence_.defaults)
      if (const auto* pool = std::get_if<abc::PoolIndex>(&d.fallback))
        owner->strings_.push_back({d.initializer, *pool});
      else if (const auto* member = std::get_if<PhasedMemberRead>(&d.fallback))
        owner->strings_.push_back({member->read, member->name, SignatureConstantKind::kName});
    // The raw body, phases, frame and certificate stay immutable together.
    // Check the certificate before publishing that owner. Residual creation
    // and signature recovery each verify their own correspondence to it.
    if (std::holds_alternative<PhasedBody>(owner->original_)) {
      const auto checked = VerifyPhasedParameterDefaults(owner->Original(),
          owner->Body(), owner->Frame(), owner->Evidence());
      if (const auto* error = std::get_if<Error>(&checked)) return *error;
    }
    return std::shared_ptr<const PhasedParameterDefaults>(std::move(owner));
  } catch (Error error) {
    return error;
  } catch (const TreeStructureError&) {
    return Error::kResourceLimit;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  }
}
const abc::MethodBody& PhasedParameterDefaults::Body() const {
  return body_ ? *body_ : std::get<PhasedBody>(original_).ForOfInput()->body;
}
PhasedParameterSource PhasedParameterDefaults::Original() const {
  if (const auto* phases = std::get_if<PhasedBody>(&original_))
    return phases->ParameterSource();
  return std::get<std::shared_ptr<const PhasedParameterPrelude>>(original_)->Source();
}

std::variant<PhasedParameterResidual, PhasedParameterError>
PhasedParameterDefaults::Residual() const {
  const auto& body = Body();
  try {
    auto result = body;
    const auto& g = Original().Graph();
    for (const auto& d : evidence_.defaults) {
      auto& site = result.instructions[d.decision.value];
      abc::Opcode jump;
      switch (site.decoded.opcode) {
        case abc::Opcode::kJEQZ_IMM8:
        case abc::Opcode::kJNEZ_IMM8:
          jump = abc::Opcode::kJMP_IMM8;
          break;
        case abc::Opcode::kJEQZ_IMM16:
        case abc::Opcode::kJNEZ_IMM16:
          jump = abc::Opcode::kJMP_IMM16;
          break;
        case abc::Opcode::kJEQZ_IMM32:
        case abc::Opcode::kJNEZ_IMM32:
          jump = abc::Opcode::kJMP_IMM32;
          break;
        default:
          return Error::kDecision;
      }
      const auto target = g.edges[d.provided.value].target;
      const auto instruction = g.phases[target.value].instruction;
      const auto pc = body.instructions[instruction.value].offset;
      const auto delta = std::int64_t(pc.value) - site.offset.value;
      site.decoded.opcode = jump;
      site.decoded.accumulator_read = false;
      site.decoded.accumulator_write = false;
      site.decoded.conditional = false;
      site.decoded.jump = true;
      site.decoded.branch_delta = delta;
      site.branch_target = pc;
      const auto width = site.decoded.operands[0].width_bits;
      if (width == 0 || width > 64) return Error::kDecision;
      const auto mask =
          width == 64 ? UINT64_MAX : (std::uint64_t{1} << width) - 1;
      site.decoded.operands[0].raw_bits =
          static_cast<std::uint64_t>(delta) & mask;
    }
    return PhasedParameterResidual{std::move(result)};
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source

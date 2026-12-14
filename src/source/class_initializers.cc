// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_initializers.h"
#include "caller_exit.h"
#include "../analysis/copy_observations.h"
#include "../analysis/value_edits.h"
#include "../analysis/value_flow.h"
#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>
#include <type_traits>
namespace abcd::source {
namespace {
using namespace analysis;
using Error = ClassInitializerError;
void Require(bool condition, Error error = Error::kInput) { if (!condition) throw error; }
}
ClassInitializerCalls::ClassInitializerCalls(const ValueProgram& graph)
    : operations_(graph.ops), values_(graph.values), uses_(graph.uses),
      revision_(graph.revision), cfg_revision_(graph.cfg_revision), bound_(true) {}
bool ClassInitializerCalls::Matches(const ValueProgram& graph) const {
  return bound_ && revision_ == graph.revision && cfg_revision_ == graph.cfg_revision &&
      operations_.data() == graph.ops.data() && operations_.size() == graph.ops.size() &&
      values_.data() == graph.values.data() && values_.size() == graph.values.size() &&
      uses_.data() == graph.uses.data() && uses_.size() == graph.uses.size();
}
std::span<const ClassInstanceInitializer> InstanceInitializersAt(
    std::span<const ClassInstanceInitializer> instances, analysis::OpId creation) {
  const auto range = std::ranges::equal_range(instances, creation, {}, &ClassInstanceInitializer::creation);
  return {range.begin(), range.end()};
}
std::variant<ClassInitializerCalls, ClassInitializerError> FindClassInitializerCalls(
    const analysis::ValueProgram& graph) {
  try {
    Require(graph.ops.size() <= UINT32_MAX && graph.values.size() <= UINT32_MAX, Error::kResourceLimit);

    const auto links = VerifyValueUses(graph);
    if (links) return *links == ValueGraphError::kResourceLimit ? Error::kResourceLimit : Error::kInput;
    ClassInitializerCalls result{graph};
    std::size_t methods = 0;
    for (const auto& op : graph.ops) {
      const auto* method = std::get_if<ValueFunctionCreation>(&op.operation);
      methods += op.life == ValueLife::kLive && method && method->kind == CreationKind::kMethod;
    }
    if (!methods) {
      return result;
    }
    result.calls.reserve(methods);
    {
      // Common SSA availability validates every actual home/callee occurrence.
      // Numeric operation positions and block membership grant no extra proof.
      // Phased graphs prove the same availability over Before/Commit/Catch.
      const auto proved = [&](const auto& checked) -> std::optional<Error> {
        if (const auto* error = std::get_if<ValueAvailabilityError>(&checked)) {
          if (*error == ValueAvailabilityError::kResourceLimit) return Error::kResourceLimit;
          if (*error == ValueAvailabilityError::kWorkLimit) return Error::kWorkLimit;
          return Error::kFlow;
        }
        std::visit([&](const auto& flow) {
          if constexpr (!std::is_same_v<std::decay_t<decltype(flow)>, ValueAvailabilityError>) {

          }
        }, checked);
        return std::nullopt;
      };
      if (const auto error = graph.phases.empty() ? proved(VerifyValueFlow(graph))
                                                  : proved(VerifyPhasedValueFlow(graph)))
        return *error;
    }
    const auto operand = [&](OpId id, std::uint32_t ordinal, OperandRole role, ReadPurpose purpose) -> const ValueOperand& {
      Require(id.value < graph.ops.size());
      const auto& op = graph.ops[id.value];
      Require(ordinal < op.use_count && op.first_use.value < graph.uses.size() &&
          op.use_count <= graph.uses.size() - op.first_use.value);
      const auto& use = graph.uses[op.first_use.value + ordinal];
      Require(use.life == ValueLife::kLive && use.owner == decltype(use.owner){id} &&
          use.role == role && use.purpose == purpose);
      return use.operand;
    };
    CallerExits exits(graph);
    const auto CallerExit = [&](OpId op) {
      try { return exits(op); }
      catch (const ForInFailure& failure) {
        throw failure.kind == ForInError::kResourceLimit ? Error::kResourceLimit :
            failure.kind == ForInError::kWorkLimit ? Error::kWorkLimit : Error::kFlow;
      }
    };
    for (std::uint32_t i = 0; i < graph.ops.size(); ++i) {
      const OpId id{i}; const auto& op = graph.ops[i];
      const auto* method = std::get_if<ValueFunctionCreation>(&op.operation);
      if (op.life != ValueLife::kLive || !method || method->kind != CreationKind::kMethod) continue;
      Require(method->home_object == HomeObjectInput::kAccumulator && op.result &&
          op.result->value < graph.values.size() && op.use_count == 1);
      const auto* home = std::get_if<ValueId>(&operand(id, 0, OperandRole::kHomeObject, ReadPurpose::kProtocol));
      if (method->length || !home) continue;
      Require(home->value < graph.values.size());
      // Identity is the copy root: phased graphs keep pure register copies.
      const auto root = [&](ValueId value) { const auto found = CopyRoot(graph, value); return found; };
      const auto class_value = root(*home);
      const auto* origin = std::get_if<OpResult>(&graph.values[class_value.value].origin);
      if (!origin) continue;
      Require(origin->op.value < graph.ops.size());
      const auto& owner = graph.ops[origin->op.value];
      if (owner.life != ValueLife::kLive || !std::holds_alternative<ValueClassCreation>(owner.operation)) continue;
      Require(owner.result == class_value);
      auto first = graph.values[op.result->value].first_use;
      // Phased graphs may route the method through single-use pure copies.
      for (std::size_t hops = 0; first && hops < graph.ops.size() && !graph.phases.empty(); ++hops) {
        const auto& through = graph.uses[first->value];
        const auto* copy_id = std::get_if<OpId>(&through.owner);
        if (through.next || !copy_id) break;
        const auto& copy = graph.ops[copy_id->value];
        if (copy.life != ValueLife::kLive || !std::holds_alternative<ValueCopy>(copy.operation) ||
            !CanErasePureOp(copy) || !copy.result) break;
        first = graph.values[copy.result->value].first_use;
      }
      if (!first) continue;
      const auto& use = graph.uses[first->value];
      if (use.next || use.role != OperandRole::kCallee || use.purpose != ReadPurpose::kOperand) continue;
      const auto* call_id = std::get_if<OpId>(&use.owner);
      if (!call_id) continue;
      Require(call_id->value < graph.ops.size());
      const auto& call = graph.ops[call_id->value];
      const auto* invoke = std::get_if<ValueInvoke>(&call.operation);
      if (call.life != ValueLife::kLive || !invoke || invoke->receiver != InvokeReceiver::kExplicit ||
          invoke->arguments) continue;
      Require(call.use_count == 2 && call.result && call.result->value < graph.values.size());
      const auto* callee = std::get_if<ValueId>(&operand(*call_id, 0, OperandRole::kCallee, ReadPurpose::kOperand));
      const auto* receiver = std::get_if<ValueId>(&operand(*call_id, 1, OperandRole::kReceiver, ReadPurpose::kOperand));
      if (!callee || root(*callee) != *op.result || !receiver || root(*receiver) != class_value ||
          graph.values[call.result->value].first_use) continue;
      // A phased projection moves the method creation and call into class
      // syntax; admit it only when neither may throw to a local handler other
      // than one that just rethrows its catch value to the caller (e.g. an
      // environment cleanup `poplexenv; throw`), which is a caller exit.
      if (!graph.phases.empty() && (!CallerExit(id) || !CallerExit(*call_id))) continue;
      result.calls.push_back({origin->op, id, *call_id, *receiver});
    }
    // The same stored method has a class-relative home in either graph.
    // Availability was checked above. Follow the copy forest in the phased
    // graph and keep the method's original creation and store identities.
    {
      auto reads = FindClassPrototypeReads(graph);
      if (const auto* error = std::get_if<ClassPrototypeError>(&reads))
        return *error == ClassPrototypeError::kResourceLimit ? Error::kResourceLimit :
            *error == ClassPrototypeError::kWorkLimit ? Error::kWorkLimit : Error::kFlow;
      const auto& prototypes = std::get<ClassPrototypeReads>(reads);

      struct Home {
        OpId creation;
        std::optional<OpId> prototype;
        bool prototype_home;
      };
      struct HomeMemo {
        std::optional<Home> home;
        bool indexed = false;
      };
      std::vector<HomeMemo> homes;
      std::vector<std::pair<OpId, bool>> chain;
      const auto resolve_home = [&](ValueId value) -> std::optional<Home> {
        if (homes.empty()) homes.resize(graph.ops.size());
        chain.clear();
        std::optional<Home> home;
        while (const auto* origin = std::get_if<OpResult>(&graph.values[value.value].origin)) {
          auto& memo = homes[origin->op.value];
          if (memo.indexed) {
            home = memo.home;
            break;
          }
          memo.indexed = true;
          const auto& definer = graph.ops[origin->op.value];
          if (definer.life != ValueLife::kLive) break;
          if (const auto* cls = std::get_if<ValueClassCreation>(&definer.operation);
              cls && cls->kind == abc::ClassKind::kOrdinary) {
            home = memo.home = Home{origin->op, {}, false};
            break;
          }
          const auto read = std::ranges::lower_bound(prototypes.reads, origin->op, {}, &ClassPrototypeRead::read);
          if (read != prototypes.reads.end() && read->read == origin->op) {
            home = memo.home = Home{read->creation, read->read, true};
            break;
          }
          const ValueId* base = nullptr;
          const auto* member = std::get_if<ValueFunctionCreation>(&definer.operation);
          const bool method_home = member && member->kind == CreationKind::kMethod &&
              member->home_object == HomeObjectInput::kAccumulator;
          if (std::holds_alternative<ValueCopy>(definer.operation) && CanErasePureOp(definer) &&
              definer.use_count == 1) {
            base = std::get_if<ValueId>(&graph.uses[definer.first_use.value].operand);
          } else if (method_home) {
            base = std::get_if<ValueId>(&operand(origin->op, 0, OperandRole::kHomeObject, ReadPurpose::kProtocol));
          } else if (std::holds_alternative<ValueDefineAccessor>(definer.operation)) {
            // RuntimeDefineGetterSetterByValue returns its base object.
            base = std::get_if<ValueId>(&operand(origin->op, 0, OperandRole::kBase, ReadPurpose::kOperand));
          }
          if (!base) break;
          chain.push_back({origin->op, method_home});
          value = *base;
        }
        // Memoize a shared ancestry chain once, retaining the distinction
        // between a method's actual home and the class it came from.
        for (auto current = chain.rbegin(); current != chain.rend(); ++current) {
          if (home && current->second) home->prototype_home = false;
          homes[current->first.value].home = home;
        }
        return home;
      };
      const auto candidate = [&](std::uint32_t i) -> std::optional<ClassInstanceInitializer> {
        const OpId id{i}; const auto& op = graph.ops[i];
        const auto* method = std::get_if<ValueFunctionCreation>(&op.operation);
        if (op.life != ValueLife::kLive || !method || method->kind != CreationKind::kMethod ||
            method->home_object != HomeObjectInput::kAccumulator || method->length || !op.result) return {};
        const auto* home = std::get_if<ValueId>(&operand(id, 0, OperandRole::kHomeObject, ReadPurpose::kProtocol));
        if (!home) return {};
        std::optional<OpId> store_id;
        bool disqualified = false;
        const auto observed = VisitCopyObservations(graph, *op.result, [&](UseId, const OperandUse& use) {
          const auto* owner = std::get_if<OpId>(&use.owner);
          if (store_id || !owner || use.role != OperandRole::kStoredValue) disqualified = true;
          else store_id = *owner;
        });
        if (std::holds_alternative<ValueSimplifyError>(observed)) throw Error::kResourceLimit;
        if (!store_id || disqualified) return {};
        const auto& store = graph.ops[store_id->value];
        const auto* lexical = std::get_if<ValueLexicalStore>(&store.operation);
        if (store.life != ValueLife::kLive || !lexical) return {};
        const auto owner = resolve_home(*home);
        if (!owner || (!graph.phases.empty() && !CallerExit(id))) return {};
        return ClassInstanceInitializer{owner->creation, owner->prototype, id, *store_id, lexical->address,
            owner->prototype_home};
      };
      for (std::uint32_t i = 0; i < graph.ops.size(); ++i) { if (auto found = candidate(i)) result.instances.push_back(*found); }
      std::sort(result.instances.begin(), result.instances.end(), [&](const auto& a, const auto& b) {
        return std::pair{a.creation, a.method} < std::pair{b.creation, b.method};
      });
    }
    return result;
  } catch (Error error) { return error; }
    catch (const std::bad_alloc&) { return Error::kResourceLimit; }
    catch (const std::length_error&) { return Error::kResourceLimit; }
}
}

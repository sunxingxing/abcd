// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_self_order.h"

#include <new>
#include <stdexcept>

#include "class_initializer_file.h"
#include "class_self_deferred.h"
#include "class_self_scope.h"
#include "../analysis/value_edits.h"
#include "closed_class_fields.h"
#include "private_class_receiver.h"
#include "object_buffer.h"

namespace abcd::source {
std::span<const ClassSelfStore> ClassSelfOrder::Stores(const analysis::ValueProgram& graph) const {
  if (graph.ops.data() != operations_ || graph.values.data() != values_ ||
      graph.ops.size() != operation_count_ || graph.values.size() != value_count_ ||
      graph.revision != revision_ || graph.cfg_revision != cfg_) return {};
  return stores_;
}
std::span<const std::optional<analysis::LocalAccessPlan::UnexposedInitialization>> ClassSelfOrder::Prefixes(
    const FunctionInput& input, const analysis::ValueProgram& graph) const {
  if (Stores(graph).empty() || input.Input().instructions.data() != instructions_ ||
      input.Proof().locals.cells.data() != cells_) return {};
  return prefixes_;
}
std::variant<ClassSelfOrder, ClassSelfOrderError> ClassSelfOrder::Build(
    const FileFunction& parent, std::span<const ClassInitializerWitness> witnesses) {
  return Build(ClassCreator{parent}, witnesses, nullptr);
}
std::variant<ClassSelfOrder, ClassSelfOrderError> ClassSelfOrder::Build(
    const ClassCreator& creator, const ReadWitness& read) {
  return Build(creator, {}, &read);
}
std::variant<ClassSelfOrder, ClassSelfOrderError> ClassSelfOrder::Build(
    const ClassCreator& creator, std::span<const ClassInitializerWitness> witnesses, const ReadWitness* read) {
  using namespace analysis;
  using Error = ClassSelfOrderError;
  const auto* normal = creator.Normal();
  if (normal && (normal->values.identity != normal->input.Identity() ||
                 normal->values.method != normal->input.Method()))
    return Error::kOwner;
  try {
    const auto require = [](bool condition, Error error) { if (!condition) throw error; };
    const auto& graph = creator.Graph();
    require(creator.Environments() && creator.Cells(),Error::kOwner);
    // Phased graphs keep pure register copies; identities compare copy roots.
    const auto root = [&](ValueId value) { const auto found = CopyRoot(graph, value); return found; };
    auto found = FindClassSelfStores(graph,*creator.Environments(),*creator.Cells(),
        creator.Initializers());
    if (const auto* error = std::get_if<ClassSelfError>(&found)) {
      if (*error == ClassSelfError::kResourceLimit) return Error::kResourceLimit;
      if (*error == ClassSelfError::kWorkLimit) return Error::kWorkLimit;
      return Error::kInput;
    }
    auto& candidates = std::get<ClassSelfStores>(found);

    if (read && candidates.stores.empty()) {
      ClassSelfOrder empty;
      return empty;
    }
    std::vector<std::optional<std::size_t>> indexed;
    indexed.resize(graph.ops.size());
    for (std::size_t i = 0; i < candidates.stores.size(); ++i) {
      const auto id = candidates.stores[i].initializer;
      require(id.value < indexed.size() && !indexed[id.value],Error::kInput);
      indexed[id.value] = i;
    }
    ClassSelfOrder result;
    const auto count = read ? candidates.stores.size() : witnesses.size();
    result.stores_.reserve(count);
    const auto check_witness = [&](const ClassInitializerCall& call, const ClassInitializerWitness& witness) {
      require(witness.call == call, Error::kInput);
      const auto& body = witness.function.function;
      const auto& context = witness.function.context;
      require(MatchesInitializerCreation(graph, call.method, creator.Method(), context.CreationSite()) &&
          context.Identity() == creator.Identity() &&
          context.Target() == body.input.Method() &&
          body.input.MatchesOwner(context) && body.input.Identity() == creator.Identity() &&
          body.input.Record() == creator.Record() &&
          body.values.identity == body.input.Identity() && body.values.method == body.input.Method(),Error::kOwner);
      require(context.Callable() == CallableKind::kMethod &&
          !context.Length() && !context.Frame().parameters && body.input.Captures().empty(),Error::kOwner);
      auto checked = ClosedClassFields::Build(body.values.graph);
      if (const auto* error = std::get_if<ClosedClassFieldError>(&checked)) {
        if (*error == ClosedClassFieldError::kResourceLimit) throw Error::kResourceLimit;
        if (*error == ClosedClassFieldError::kWorkLimit) throw Error::kWorkLimit;
        if (*error != ClosedClassFieldError::kUnsupported) throw Error::kObservation;

        // A literal is a capture barrier only until its contents prove that
        // it creates no closures. Read data-only buffers through the shared
        // pinned decoder; methods and descriptors retain their own obligation.
        // This proves no environment export, not permission to move effects.
        for (const auto child : body.input.Children()) {
          require(child.value < body.input.Input().instructions.size(), Error::kInput);
          const auto& instruction = body.input.Input().instructions[child.value];
          if (std::holds_alternative<analysis::BufferedArrayCreation>(instruction.operation)) continue;
          const auto* object = std::get_if<analysis::BufferedObjectCreation>(&instruction.operation);
          if (!object || !witness.constants) throw Error::kObservation;
          require(witness.constants->method == body.input.Method(), Error::kOwner);
          auto parsed = ReadObjectBuffer(*object, instruction.pc, *witness.constants);
          if (const auto* failure = std::get_if<BodyEmitFailure>(&parsed)) {
            if (failure->kind == BodyEmitError::kResourceLimit) throw Error::kResourceLimit;
            if (failure->kind == BodyEmitError::kWorkLimit) throw Error::kWorkLimit;
            throw Error::kObservation;
          }
          const auto& buffer = std::get<ObjectBuffer>(parsed);

        }
        // The Closed reader proved this initializer has no incoming captures.
        // Its RHS may still run user code while the fresh class remains private.
        // Do not move those effects: prove its receiver cannot be observed, then
        // let ordinary static-field TreeFlow/recovery retain every RHS event.
        auto private_receiver = BuildPrivateClassReceiver(body.values.graph);
        const auto* proof = std::get_if<PrivateClassReceiverProof>(&private_receiver);
        const auto map = [&](PrivateClassReceiverError e) {
          return e == PrivateClassReceiverError::kResourceLimit ? Error::kResourceLimit :
                 e == PrivateClassReceiverError::kWorkLimit ? Error::kWorkLimit : Error::kObservation;
        };
        if (!proof) throw map(std::get<PrivateClassReceiverError>(private_receiver));

        auto verified = VerifyPrivateClassReceiver(body.values.graph, proof->evidence);
        const auto* fresh = std::get_if<PrivateClassReceiverProof>(&verified);
        if (!fresh) throw map(std::get<PrivateClassReceiverError>(verified));

      } else {
        const auto& fields = std::get<ClosedClassFields>(checked);

      }
    };
    const auto collect = [&](const ClassInitializerCall& call, const ClassInitializerWitness* witness) {
      require(call.call.value < indexed.size() && indexed[call.call.value] && call.method.value < graph.ops.size(),Error::kInput);
      const auto& store = candidates.stores[*indexed[call.call.value]];
      require(store.creation == call.creation && graph.ops[call.creation.value].result == root(call.receiver),Error::kInput);
      const auto& invocation = graph.ops[call.call.value];
      require(invocation.use_count == 2,Error::kInput);
      const auto* callee = std::get_if<ValueId>(&graph.uses[invocation.first_use.value].operand);
      const auto callee_root = callee ? std::optional{root(*callee)} : std::nullopt;
      const auto* definition = callee_root ? std::get_if<OpResult>(&graph.values[callee_root->value].origin) : nullptr;
      require(definition && definition->op == call.method,Error::kInput);
      if (read) {
        // The reader can fall back after inspecting the Closed body. Verify
        // that body at most once and retain its result while the body is live.
        bool checked = false;
        bool closed = false;
        const CheckWitness check = [&](const ClassInitializerWitness& candidate) -> std::optional<Error> {
          require(!checked, Error::kInput);
          checked = true;
          std::optional<Error> failure;
          try {
            check_witness(call, candidate);
            closed = true;
          } catch (Error error) { failure = error; }
          return failure;
        };
        (*read)(call, check);
        const auto* scoped = creator.Self(call.creation);
        require(closed != (scoped != nullptr), Error::kObservation);
        if (scoped) {
          const auto stores = scoped->order.Stores(graph);
          require(scoped->initialization.Evidence().call == call && stores.size() == 1 &&
              stores.front() == store, Error::kOwner);
          const auto installations = scoped->order.Installations(graph);
          // The intervals are disjoint and projected by their original OpId.
          for (const auto installation : installations) {
            if (result.installations_.size() == result.installations_.capacity()) {
              const auto old_size = result.installations_.size();
              const auto capacity = old_size ? old_size * 2 : 1;
              require(capacity > old_size, Error::kResourceLimit);
              result.installations_.reserve(capacity);
            }
            result.installations_.push_back(installation);
          }
        }
      } else {
        require(witness, Error::kInput);
        check_witness(call, *witness);
      }
      result.stores_.push_back(store);
      indexed[call.call.value].reset();
    };
    if (read) {
      for (const auto& call : creator.Initializers()) {
        if (call.call.value < indexed.size() && indexed[call.call.value]) collect(call, nullptr);
      }
      require(result.stores_.size() == count, Error::kInput);
    } else {
      for (const auto& witness : witnesses) collect(witness.call, &witness);
    }
    result.operations_ = graph.ops.data(); result.values_ = graph.values.data();
    result.operation_count_ = graph.ops.size(); result.value_count_ = graph.values.size();
    result.revision_ = graph.revision; result.cfg_ = graph.cfg_revision;
    if (!normal) {
      // Phased creators have no normal LocalAccessPlan; their cells carry the
      // store directly and no unexposed-initialization prefix is published.
      return result;
    }
    const auto& parent = *normal;
    const auto& input = parent.input;
    const auto& locals = input.Proof().locals;

    result.prefixes_.resize(locals.cells.size());
    if (parent.module_capture_prefix) {
      const auto inherited = parent.module_capture_prefix->For(input);
      require(inherited.empty() || inherited.size() == result.prefixes_.size(),Error::kOwner);
      for (std::size_t i = 0; i < inherited.size(); ++i) { result.prefixes_[i] = inherited[i]; }
    }
    std::vector<std::optional<LocalCellId>> stored;

    stored.resize(input.Input().instructions.size());
    for (const auto& site : locals.stores) {
      require(site.instruction.value < stored.size() && !stored[site.instruction.value],Error::kInput);
      stored[site.instruction.value] = site.cell;
    }
    for (const auto& store : result.stores_) {
      const auto allocation = graph.origins[graph.ops[store.allocation.value].origin.value].site.value;
      const auto at = graph.origins[graph.ops[store.store.value].origin.value].site.value;
      const auto capture = graph.origins[graph.ops[store.creation.value].origin.value].site.value;
      require(at < stored.size() && stored[at] && stored[at]->value < locals.cells.size(),Error::kInput);
      require(capture < input.Input().instructions.size() && capture < graph.input.sites.size() &&
          graph.input.sites[capture] == store.creation &&
          std::holds_alternative<ClassCreation>(input.Input().instructions[capture].operation),Error::kInput);
      const auto cell = *stored[at]; const auto& local = locals.cells[cell.value];
      require(local.environment.value < locals.allocations.size() && locals.allocations[local.environment.value] == InstructionId{allocation} &&
          input.Input().instructions[at].pc == graph.origins[graph.ops[store.store.value].origin.value].pc,Error::kInput);
      result.prefixes_[cell.value] = LocalAccessPlan::UnexposedInitialization{{allocation},{at},InstructionId{capture}};
    }
    result.instructions_ = input.Input().instructions.data(); result.cells_ = locals.cells.data();
    result.operations_ = graph.ops.data(); result.values_ = graph.values.data();
    result.operation_count_ = graph.ops.size(); result.value_count_ = graph.values.size();
    result.revision_ = graph.revision; result.cfg_ = graph.cfg_revision;
    return result;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<ClassSelfOrder, ClassSelfOrderError>
ClassSelfOrder::BindInitialization(
    const ClassSelfInitializationInput& original,
    const ClassSelfInitialization& initialization, const ClassSelfScope& scope) {
  using namespace analysis;
  using Error = ClassSelfOrderError;
  try {
    const auto require = [](bool ok, Error e) {
      if (!ok) throw e;
    };
    auto verified =
        VerifyClassSelfScope(original, initialization, scope);
    if (const auto* f =
            std::get_if<ClassSelfInitializationFailure>(&verified)) {
      if (f->kind == ClassSelfInitializationError::kResourceLimit)
        return Error::kResourceLimit;
      if (f->kind == ClassSelfInitializationError::kWorkLimit)
        return Error::kWorkLimit;
      return Error::kInput;
    }
    const auto cost = std::get<ClassSelfInitializationCost>(verified);
    // Verification uses the same allowance and leaves no owned storage.
    const ClassCreator creator = original.creator;
    const auto& graph = creator.Graph();
    const auto cell =
        FindCell(*creator.Cells(),
                 AllocatedCell{initialization.allocation, initialization.slot});
    require(cell.has_value(), Error::kInput);
    ClassSelfOrder result;
    result.stores_.reserve(1);
    result.stores_.push_back({initialization.call.creation,
                              initialization.store, initialization.call.call,
                              *cell, initialization.allocation});
    result.installations_ = scope.installations;
    result.operations_ = graph.ops.data();
    result.values_ = graph.values.data();
    result.operation_count_ = graph.ops.size();
    result.value_count_ = graph.values.size();
    result.revision_ = graph.revision;
    result.cfg_ = graph.cfg_revision;
    if (!creator.Normal()) {
      // As in Build: a phased creator has no LocalAccessPlan to prefix.
      return result;
    }
    const auto& parent = *creator.Normal();
    const auto& input = parent.input;
    const auto& locals = input.Proof().locals;
    result.prefixes_.resize(locals.cells.size());
    if (parent.module_capture_prefix) {
      const auto inherited = parent.module_capture_prefix->For(input);
      require(inherited.empty() || inherited.size() == result.prefixes_.size(),
              Error::kOwner);
      for (std::size_t i = 0; i < inherited.size(); ++i) {
        result.prefixes_[i] = inherited[i];
      }
    }
    const auto allocation =
        graph.origins[graph.ops[initialization.allocation.value].origin.value]
            .site.value;
    const auto store =
        graph.origins[graph.ops[initialization.store.value].origin.value]
            .site.value;
    const auto creation =
        graph
            .origins[graph.ops[initialization.call.creation.value].origin.value]
            .site.value;
    bool found = false;
    for (const auto& write : locals.stores) {
      if (write.instruction.value != store) continue;
      require(!found && write.cell.value < locals.cells.size(), Error::kInput);
      found = true;
      const auto& local = locals.cells[write.cell.value];
      require(local.environment.value < locals.allocations.size() &&
                  locals.allocations[local.environment.value] ==
                      InstructionId{allocation} &&
                  local.slot.value == initialization.slot.value,
              Error::kInput);
      result.prefixes_[write.cell.value] =
          LocalAccessPlan::UnexposedInitialization{
              {allocation}, {store}, InstructionId{creation}};
    }
    require(found, Error::kInput);
    result.instructions_ = input.Input().instructions.data();
    result.cells_ = locals.cells.data();
    return result;
  } catch (Error e) {
    return e;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source

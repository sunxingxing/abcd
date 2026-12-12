// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "phased_parameter_defaults.h"
#include "function_abi.h"
#include "rest_ownership.h"

#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

#include "evaluation_plan.h"
#include "evaluation_aliases.h"
#include "class_inner_scope.h"
#include "parameter_expression_tree.h"
#include "tree_checks.h"
#include "expression_children.h"

namespace abcd::source {
namespace {
using Error = FunctionAbiError;
void Require(bool condition, Error error) { if (!condition) throw error; }
class AbiBuilder {
 public:
  AbiBuilder(const analysis::ValueProgram& graph, const FunctionTree& tree,
             const abc::FrameLayout& frame, analysis::SemanticBudget budget,
             const EvaluationPlan* evaluation, const ForOfEvaluationInput* for_of,
             const RestAbiInput* rest, std::span<const analysis::OpId> lexical_receiver_checks)
      : graph_(graph), tree_(tree), frame_(frame), initial_(budget), remaining_(budget),
        evaluation_(evaluation), for_of_(for_of), rest_(rest),
        lexical_receiver_checks_(lexical_receiver_checks) {}
  ConstructedAbi Build(std::uint32_t length) {
    Require(graph_.revision == tree_.value_revision && graph_.cfg_revision == tree_.cfg_revision, Error::kRevision);
    if (evaluation_ && evaluation_->flow == EvaluationFlow::kPhased) {
      const auto verified = VerifyPhasedEvaluationPlan(graph_, *evaluation_, remaining_,for_of_);
      if (const auto* error = std::get_if<EvaluationFailure>(&verified)) {
        if (*error == EvaluationError::kWorkLimit) throw Error::kWorkLimit;
        if (*error == EvaluationError::kResourceLimit) throw Error::kResourceLimit;
        throw Error::kEvaluation;
      }
      Step(std::get<std::uint64_t>(verified));
    }
    if (evaluation_) {
      Require(evaluation_->revision == graph_.revision &&
          evaluation_->cfg_revision == graph_.cfg_revision &&
          evaluation_->operations.size() == graph_.ops.size() &&
          (evaluation_->aliases.empty() || evaluation_->aliases.size() == graph_.values.size()),
          Error::kEvaluation);
    }
    if (tree_.class_scope) {
      TreeCheckBudget q(remaining_);
      VerifyClassInnerScope(tree_, q);
      remaining_ = q.Remaining();
    }
    if (tree_.phased_defaults) { TreeCheckBudget q(remaining_); VerifyPhasedDefaultInput(graph_, tree_, q); remaining_ = q.Remaining(); }
    if (tree_.parameter_expressions) {
      TreeCheckBudget q(remaining_);
      VerifyParameterExpressionTree(tree_, q);
      remaining_ = q.Remaining();
      if (tree_.parameter_expressions->Certificate().callable_entry)
        Entry(analysis::CallableEntry{});
    }
    switch (tree_.invocation) {
      case InvocationForm::kDeclared: break;
      case InvocationForm::kArrowMethod:
        Require(IsArrowCallable(tree_.callable) && tree_.inferred_name &&
            tree_.strictness == Strictness::kStrict, Error::kSyntax);
        break;
      default: throw Error::kSyntax;
    }
    const bool invocation_rest = tree_.parameter_form == ParameterForm::kInvocationRest;
    switch (tree_.parameter_form) {
      case ParameterForm::kFrameFormals:
        Require(tree_.parameters.size() == frame_.parameters, Error::kParameter); break;
      case ParameterForm::kInvocationRest:
        Require(tree_.callable == CallableKind::kDerivedConstructor && !tree_.ImplicitConstructor() &&
            tree_.strictness == Strictness::kStrict && length == 0 && graph_.arguments &&
            graph_.arguments->frame == frame_ && tree_.parameters.size() == 1 &&
            tree_.parameters.front().rest && !tree_.parameters.front().initializer,
            Error::kParameter);
        break;
      default: throw Error::kParameter;
    }
    if (tree_.self)
      Require((AllowsNamedSelf(tree_.callable) ||
          (IsArrowCallable(tree_.callable) && tree_.self_form == SelfForm::kCreationBinding)) &&
          tree_.self->value < tree_.symbols.size() &&
          tree_.symbols[tree_.self->value].kind == BindingKind::kFunctionSelf, Error::kSyntax);
    Array(result_.parameters, tree_.parameters.size());
    Array(formals_, tree_.symbols.size());
    result_.length = length;
    std::uint32_t source_length = frame_.parameters;
    bool has_defaults = false;
    bool has_rest = false;
    for (std::size_t i = 0; i < tree_.parameters.size(); ++i) {
      Step();
      const auto& parameter = tree_.parameters[i];
      Require(parameter.symbol.value < formals_.size(), Error::kParameter);
      if (parameter.rest) {
        Require(i + 1 == tree_.parameters.size() && !parameter.initializer, Error::kParameter);
        if (!has_defaults) source_length = static_cast<std::uint32_t>(i);
        has_rest = true;
      }
      if (parameter.initializer) {
        Require(parameter.initializer->value < tree_.expressions.size(), Error::kParameter);
        const auto& initializer = tree_.expressions[parameter.initializer->value].expression;
        const auto* captured = std::get_if<SymbolExpr>(&initializer);
        Require(
            tree_.parameter_expressions ||
                std::holds_alternative<TreeLiteral>(initializer) ||
                std::holds_alternative<FunctionExpr>(initializer) ||
                ((tree_.phased_defaults || !tree_.signature.empty()) &&
                 (std::holds_alternative<EmptyObjectExpr>(initializer) ||
                  std::holds_alternative<EmptyArrayExpr>(initializer))) ||
                (captured && captured->symbol.value < tree_.symbols.size() &&
                 tree_.symbols[captured->symbol.value].kind ==
                     BindingKind::kCapture),
            Error::kParameter);
        if (!has_defaults) source_length = static_cast<std::uint32_t>(i);
        has_defaults = true;
      }
      Require(!formals_[parameter.symbol.value] &&
          tree_.symbols[parameter.symbol.value].kind == BindingKind::kParameter, Error::kParameter);
      formals_[parameter.symbol.value] = static_cast<std::uint32_t>(i);
      result_.parameters[i].symbol = parameter.symbol;
    }
    if (has_rest)
      result_.layout = has_defaults ? ParameterLayout::kDefaultsAndRest : ParameterLayout::kRest;
    else if (has_defaults)
      result_.layout = ParameterLayout::kLiteralDefaults;
    Require(tree_.ImplicitConstructor() ? (tree_.callable == CallableKind::kDerivedConstructor && length == 0) :
        length == source_length, Error::kLength);
    // SSA uses carry already-simplified entry identities. Do not count removed
    // MOVs as source ABI uses or use their register destinations as symbols.
    for (const auto& use : graph_.uses) {
      Step();
      if (use.life != analysis::ValueLife::kLive || (evaluation_ && IsIdentityPhiInput(*evaluation_, use))) continue;
      if (evaluation_)
        if (const auto* owner = std::get_if<analysis::OpId>(&use.owner);
            owner && (evaluation_->operations[owner->value].kind == EvaluationKind::kElidedPure ||
                      evaluation_->operations[owner->value].kind == EvaluationKind::kAlias)) continue;
      if (const auto* owner = std::get_if<analysis::OpId>(&use.owner);
          owner && IsReceiverGuard(tree_, *owner)) continue;
      if (const auto* owner = std::get_if<analysis::OpId>(&use.owner);
          owner && tree_.derived_protocol &&
          std::binary_search(tree_.derived_protocol->reads.begin(),
                             tree_.derived_protocol->reads.end(), *owner)) {
        const auto* check = std::get_if<analysis::ValueSuperCheck>(
            &graph_.ops[owner->value].operation);
        Require(
            check &&
                check->kind == analysis::SuperCheckKind::kRequireInitialized &&
                use.role == analysis::OperandRole::kGuardValue &&
                use.purpose == analysis::ReadPurpose::kProtocol,
            Error::kEntry);
        continue;  // Tree operands proved this native checked receiver read.
      }
      if ((tree_.ImplicitConstructor() || invocation_rest) && use.role == analysis::OperandRole::kConstructor &&
          use.purpose == analysis::ReadPurpose::kProtocol) {
        const auto* owner = std::get_if<analysis::OpId>(&use.owner);
        const auto* call = owner ? std::get_if<analysis::ValueSuperCall>(&graph_.ops[owner->value].operation) : nullptr;
        Require(call && call->source == analysis::SuperArgumentSource::kInvocationFrame, Error::kEntry);
        continue; // TreeOperands reproved the native constructor and raw frame.
      }
      if (tree_.callable == CallableKind::kDerivedConstructor &&
          use.role == analysis::OperandRole::kConstructor) {
        const auto* owner = std::get_if<analysis::OpId>(&use.owner);
        if (owner && std::holds_alternative<analysis::ValueSuperSpread>(graph_.ops[owner->value].operation))
          continue; // Original invocation identity is owned by derived projection.
      }
      if(const auto* owner=std::get_if<analysis::OpId>(&use.owner);owner&&tree_.concurrent&&
          std::holds_alternative<analysis::ValueConcurrentNotification>(graph_.ops[owner->value].operation)) continue;
      const auto* id = std::get_if<analysis::ValueId>(&use.operand);
      if (!id) continue;
      Require(id->value < graph_.values.size(), Error::kEntry);
      const auto canonical = evaluation_ ? ResolveEvaluationValue(*evaluation_, *id) : *id;
      Require(canonical.value < graph_.values.size(), Error::kEvaluation);
      const auto& definition = graph_.values[canonical.value];
      Require(definition.life == analysis::ValueLife::kLive, Error::kEntry);
      if (const auto* entry = std::get_if<analysis::EntryDefinition>(&definition.origin)) {
        const auto* owner = std::get_if<analysis::OpId>(&use.owner);
        const bool snapshot = use.purpose == analysis::ReadPurpose::kProtocol && owner &&
            owner->value < graph_.ops.size() && use.role == analysis::OperandRole::kArgument &&
            std::holds_alternative<analysis::ValueArgumentSnapshot>(graph_.ops[owner->value].operation);
        // A class's checked heritage operand is evaluated as an ordinary
        // source expression. Only its internal absent-heritage sentinel is
        // hidden. Entry-backed heritage still counts as a real ABI read.
        const bool heritage = use.purpose == analysis::ReadPurpose::kProtocol && owner &&
            owner->value < graph_.ops.size() && use.role == analysis::OperandRole::kHeritage &&
            std::holds_alternative<analysis::ValueClassCreation>(graph_.ops[owner->value].operation);
        Require(use.purpose == analysis::ReadPurpose::kOperand || snapshot || heritage, Error::kEntry);
        std::visit([&](const auto& value) { Entry(value); }, *entry);
      }
    }
    // Non-literal parameter initializers were moved out of this body graph;
    // VerifyParameterExpressionTree checks their own formal reads. This body
    // census therefore counts only body syntax.
    std::vector<std::uint8_t> signature;
    if (tree_.parameter_expressions) {
      Array(signature, tree_.expressions.size());
      std::vector<ExprId> pending;
      for (const auto& parameter : tree_.parameters) {
        Step();
        if (!parameter.initializer) continue;
        Require(parameter.initializer->value < signature.size(), Error::kParameter);
        Admit(1, sizeof(ExprId)); pending.push_back(*parameter.initializer);
      }
      while (!pending.empty()) {
        Step(); const auto id = pending.back(); pending.pop_back();
        Require(id.value < signature.size() && !signature[id.value], Error::kParameter);
        signature[id.value] = 1;
        VisitExpressionChildren(tree_, tree_.expressions[id.value].expression, [&](ExprId child) {
          Admit(1, sizeof(ExprId)); pending.push_back(child);
        });
      }
    }
    for (std::size_t i = 0; i < tree_.expressions.size(); ++i) {
      Step();
      const auto& expression = tree_.expressions[i];
      if (!signature.empty() && signature[i]) {
        const auto* symbol = std::get_if<SymbolExpr>(&expression.expression);
        if (symbol && tree_.self == symbol->symbol) Symbol(symbol->symbol, false);
        continue;
      }
      if (IsArrowCallable(tree_.callable) && std::holds_alternative<ThisExpr>(expression.expression)) {
        Require(std::get<ThisExpr>(expression.expression).owner == tree_.owner &&
            expression.origin.value < tree_.origins.size(), Error::kReceiver);
        const auto* origin = std::get_if<OriginalSite>(&tree_.origins[expression.origin.value]);
        Require(origin && origin->site.value < graph_.input.sites.size(), Error::kReceiver);
        const auto id = graph_.input.sites[origin->site.value];
        Step(1 + std::bit_width(lexical_receiver_checks_.size()));
        Require(id && std::binary_search(lexical_receiver_checks_.begin(),
            lexical_receiver_checks_.end(), *id), Error::kReceiver);
        continue;  // An enclosing lexical binding does not read this frame.
      }
      std::visit([&](const auto& value) { Expression(value); }, expression.expression);
    }
    for (const auto& capture : tree_.closure_captures) {
      Step();
      if (invocation_rest) Require(capture != tree_.parameters.front().symbol, Error::kParameter);
    }
    std::uint64_t rest_reads = 0, forwarding_calls = 0;
    for (const auto& op : graph_.ops) {
      if (op.life == analysis::ValueLife::kLive) {
        if (const auto* call = std::get_if<analysis::ValueSuperCall>(&op.operation);
            call && call->source == analysis::SuperArgumentSource::kInvocationFrame) Increment(forwarding_calls);
      }
      if (op.life == analysis::ValueLife::kLive)
        if (const auto* rest = std::get_if<analysis::ValueRestArguments>(&op.operation)) {
          Require(!invocation_rest && has_rest &&
              rest->first_argument + 1U == tree_.parameters.size() && op.use_count == 0, Error::kParameter);
          Increment(rest_reads);
        }
      Step();
      if (op.life == analysis::ValueLife::kLive &&
          (std::holds_alternative<analysis::ValueFrameThis>(op.operation)||std::holds_alternative<analysis::ValueThisProperty>(op.operation))) {
        Require(tree_.callable == CallableKind::kFunction || tree_.callable == CallableKind::kAsyncFunction ||
            IsMethodCallable(tree_.callable) ||
            tree_.callable == CallableKind::kBaseConstructor || IsGeneratorCallable(tree_.callable),
            Error::kReceiver);
        Increment(result_.frame_receiver_reads);
      }
      if (op.life == analysis::ValueLife::kLive &&
          std::holds_alternative<analysis::ValueFrameFunction>(op.operation)) {
        Require(tree_.self.has_value(), Error::kEntry);
        Increment(result_.frame_function_reads);
        result_.callable = AbiObservation::kFrameIdentity;
      }
    }
    for (std::size_t i = 0; i < result_.parameters.size(); ++i) {
      Step();
      const auto& parameter = result_.parameters[i];
      if (tree_.parameters[i].rest) {
        // The physical parameter entry is the first actual rest argument, not
        // an array. Only the single checked allocation introduces this symbol.
        // Correspondence also permits its SSA consumers to read that native
        // binding directly; their count is not an ABI admission condition.
        Require(parameter.writes == 0, Error::kParameter);
        if (parameter.reads.operands != 0) {
          Require(!invocation_rest && rest_ && i <= std::numeric_limits<std::uint16_t>::max(),
                  Error::kParameter);
          // The census retains the real scalar reads. Only the common ownership
          // proof may establish that they initialize private cells overwritten
          // before observation; source reference counts alone cannot do so.
          auto checked = ProveRestOwnership(graph_, rest_->body, frame_,
              static_cast<std::uint16_t>(i), remaining_, nullptr,
              rest_->environments, rest_->guarded_reads,
              {tree_.strictness, evaluation_ && evaluation_->cells ? &evaluation_->cells->cells : nullptr});
          if (const auto* error = std::get_if<RestOwnershipError>(&checked)) {
            if (*error == RestOwnershipError::kWorkLimit) throw Error::kWorkLimit;
            if (*error == RestOwnershipError::kResourceLimit) throw Error::kResourceLimit;
            throw Error::kParameter;
          }
          const auto& proof = std::get<RestOwnership>(checked);
          Admit(proof.allocated_bytes, 1); Step(proof.work);
        }
        if (invocation_rest)
          Require(rest_reads == 0 && forwarding_calls != 0 &&
              parameter.reads.references == forwarding_calls, Error::kParameter);
        else Require(rest_reads == 1 && parameter.reads.references >= rest_reads, Error::kParameter);
      } else {
        Require((parameter.reads.operands != 0) == (parameter.reads.references != 0) &&
            parameter.writes == 0, Error::kParameter);
      }
    }
    // This census follows verified value/tree correspondence. In a derived
    // constructor the VM entry is undefined, while successful super results
    // use initialized native this without an ABI-slot read. TreeOperands owns
    // each actual receiver identity; a read-count equality cannot prove it.
    if (tree_.callable != CallableKind::kDerivedConstructor)
      Require((result_.receiver.operands != 0 || result_.frame_receiver_reads != 0) ==
          (result_.receiver.references != 0), Error::kReceiver);
    const bool callable_observed = result_.callable == AbiObservation::kFrameIdentity;
    Require(callable_observed == (result_.self_references != 0) &&
        tree_.self.has_value() == callable_observed, Error::kEntry);
    // An arrow's earlier lexical reads do not contribute to its dynamic ABI.
    Require(!IsArrowCallable(tree_.callable) ||
        (result_.receiver.operands == 0 && result_.frame_receiver_reads == 0 &&
         result_.receiver.references == 0), Error::kReceiver);
    Require(tree_.invocation != InvocationForm::kArrowMethod || snapshot_, Error::kEntry);
    return {std::move(result_), initial_.bytes - remaining_.bytes,
            initial_.work - remaining_.work};
  }
 private:
  void Step(std::uint64_t count = 1) {
    Require(count <= remaining_.work, Error::kWorkLimit); remaining_.work -= count;
  }
  void Admit(std::size_t count, std::size_t width) {
    Require(count <= remaining_.bytes / width, Error::kResourceLimit);
    remaining_.bytes -= count * width;
  }
  template <class T> void Array(std::vector<T>& values, std::size_t count) {
    Admit(count, sizeof(T)); Step(count); values.resize(count);
    Admit(values.capacity() - count, sizeof(T));
  }
  static void Increment(std::uint64_t& count) {
    Require(count != std::numeric_limits<std::uint64_t>::max(), Error::kResourceLimit);
    ++count;
  }
  void Entry(analysis::ParameterEntry value) {
    Require(tree_.parameter_form == ParameterForm::kFrameFormals &&
        value.index < result_.parameters.size(), Error::kParameter);
    Increment(result_.parameters[value.index].reads.operands);
  }
  void Entry(analysis::ReceiverEntry) {
    Require(frame_.this_value.has_value(), Error::kReceiver);
    Increment(result_.receiver.operands);
  }
  void Entry(analysis::CallableEntry) {
    Require(frame_.function && tree_.self, Error::kEntry);
    result_.callable = AbiObservation::kFrameIdentity;
  }
  void Entry(analysis::NewTargetEntry) {
    Require(frame_.new_target && NativeNewTarget(tree_.identity.contract) && !IsArrowCallable(tree_.callable), Error::kEntry);
    result_.new_target=AbiObservation::kFrameIdentity;
  }
  void Entry(analysis::UndefinedLocalEntry value) {
    Require(value.reg.value < frame_.locals, Error::kEntry);
  }
  void Entry(const analysis::UnknownEntry&) { throw Error::kEntry; }
  void Symbol(SymbolId id, bool write) {
    Require(id.value < formals_.size(), Error::kParameter);
    if (const auto ordinal = formals_[id.value]) {
      auto& parameter = result_.parameters[*ordinal];
      Increment(write ? parameter.writes : parameter.reads.references);
    } else {
      // Self needs an explicit immutable-binding census. No implicit arguments
      // binding may appear under an ordinary local spelling.
      const auto kind = tree_.symbols[id.value].kind;
      if (kind == BindingKind::kClassInner) {
        Require(tree_.class_scope && tree_.class_inner && !write, Error::kSyntax);
        return; // Enclosing immutable lexical binding, not a callable ABI input.
      }
      if (kind == BindingKind::kFunctionSelf) {
        Require(tree_.self == id && !write, Error::kSyntax);
        Increment(result_.self_references);
        return;
      }
      Require(kind == BindingKind::kCompilerTemporary || kind == BindingKind::kLocal ||
          kind == BindingKind::kCapture || kind == BindingKind::kModule ||
          kind == BindingKind::kCatchParameter, Error::kSyntax);
    }
  }
  void Expression(SymbolExpr node) { Symbol(node.symbol, false); }
  void Expression(NewTargetExpr node) {
    Require(NativeNewTarget(tree_.identity.contract) && !IsArrowCallable(tree_.callable) && node.owner==tree_.owner, Error::kEntry);
    result_.new_target=AbiObservation::kFrameIdentity;
  }
  void Expression(ThisExpr node) {
    // LDTHIS does not need an ABI register copy. ReceiverEntry still checks
    // its optional slot separately; tree correspondence proves each origin.
    Require(node.owner == tree_.owner, Error::kReceiver);
    Increment(result_.receiver.references);
  }
  void Expression(ArgumentSnapshotExpr node) {
    Require(tree_.parameter_form == ParameterForm::kFrameFormals, Error::kEntry);
    snapshot_ = true;
    // The rest formal names an array. An explicit factory would evaluate
    // that symbol in place of the original scalar frame slot.
    if (result_.layout == ParameterLayout::kRest || result_.layout == ParameterLayout::kDefaultsAndRest)
      Require(node.form == ArgumentSnapshotForm::kNativeEntry, Error::kParameter);
    Require(graph_.arguments && graph_.arguments->frame == frame_ &&
        node.owner == tree_.owner && tree_.strictness == Strictness::kStrict &&
        (!IsArrowCallable(tree_.callable) || tree_.invocation == InvocationForm::kArrowMethod) &&
        node.slots.count == frame_.parameters,
        Error::kEntry);
  }
  void Expression(const AssignmentExpr& node) {
    if (const auto* target = std::get_if<SymbolTarget>(&node.target)) Symbol(target->symbol, true);
  }
  void Expression(const UpdateExpr& node) {
    Symbol(node.symbol, false); Symbol(node.symbol, true);
  }
  template <class T> void Expression(const T&) {
    static_assert((std::is_same_v<T, RegExpExpr> || std::is_same_v<T, TemplateObjectExpr>) || std::is_same_v<T, ObjectRestExpr> || std::is_same_v<T, PatternFailureExpr> || std::is_same_v<T, NamedTdzExpr> || std::is_same_v<T, MemberMutationExpr> || std::is_same_v<T, DynamicImportExpr> || std::is_same_v<T, ArrayPatternExpr> || std::is_same_v<T, NewTargetExpr> || std::is_same_v<T, BigIntExpr> || std::is_same_v<T, TreeLiteral> || std::is_same_v<T, MemberExpr> || std::is_same_v<T, DeleteExpr> ||
        std::is_same_v<T, GlobalNameExpr> ||
        std::is_same_v<T, RealmObjectExpr> ||
        std::is_same_v<T, SymbolConstructorExpr> || std::is_same_v<T, HostIteratorExpr> || std::is_same_v<T, ExplicitReceiverCallExpr> ||
        std::is_same_v<T, UnaryExpr> || std::is_same_v<T, AwaitExpr> || std::is_same_v<T, YieldExpr> || std::is_same_v<T, BinaryExpr> ||
        std::is_same_v<T, SequenceExpr> || std::is_same_v<T, LogicalExpr> || std::is_same_v<T, ConditionalExpr> || std::is_same_v<T, CallExpr> ||
        std::is_same_v<T, ConstructExpr> || std::is_same_v<T, SuperCallExpr> || std::is_same_v<T, EmptyArrayExpr> ||
        std::is_same_v<T, EmptyObjectExpr> || std::is_same_v<T, ObjectExpr> || std::is_same_v<T, ArrayExpr> || std::is_same_v<T, ArrayElement> || std::is_same_v<T, FunctionExpr> || std::is_same_v<T, ClassExpr> || std::is_same_v<T, FieldDefinitionExpr> || std::is_same_v<T, PrivateFieldExpr>);
    // Child expressions are counted once by their arena entries, not recursively.
  }
  const analysis::ValueProgram& graph_;
  const FunctionTree& tree_;
  const abc::FrameLayout& frame_;
  analysis::SemanticBudget initial_;
  analysis::SemanticBudget remaining_;
  const EvaluationPlan* evaluation_;
  const ForOfEvaluationInput* for_of_;
  const RestAbiInput* rest_;
  std::span<const analysis::OpId> lexical_receiver_checks_;
  FunctionAbi result_;
  bool snapshot_ = false;
  std::vector<std::optional<std::uint32_t>> formals_;
};
}  // namespace

std::variant<ConstructedAbi, FunctionAbiError> BuildFunctionAbi(
    const analysis::ValueProgram& graph, const FunctionTree& tree,
    const abc::FrameLayout& frame, std::uint32_t length,
    analysis::SemanticBudget budget, const RestAbiInput* rest,
    const EvaluationPlan* verified_normal, std::span<const analysis::OpId> lexical_receiver_checks) {
  if (verified_normal && verified_normal->flow != EvaluationFlow::kNormal) return Error::kEvaluation;
  try { return AbiBuilder(graph, tree, frame, budget, verified_normal, nullptr, rest, lexical_receiver_checks).Build(length);
  } catch (TreeStructureError e) {
    return e == TreeStructureError::kWorkLimit       ? Error::kWorkLimit
           : e == TreeStructureError::kResourceLimit ? Error::kResourceLimit
                                                     : Error::kParameter;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
std::variant<ConstructedAbi, FunctionAbiError> BuildPhasedFunctionAbi(
    const analysis::ValueProgram& graph, const EvaluationPlan& evaluation, const FunctionTree& tree,
    const abc::FrameLayout& frame, std::uint32_t length, analysis::SemanticBudget budget,
    const ForOfEvaluationInput* for_of, const RestAbiInput* rest,
    std::span<const analysis::OpId> lexical_receiver_checks) {
  if (evaluation.flow != EvaluationFlow::kPhased) return Error::kEvaluation;
  try { return AbiBuilder(graph, tree, frame, budget, &evaluation, for_of, rest, lexical_receiver_checks).Build(length);
  } catch (TreeStructureError e) {
    return e == TreeStructureError::kWorkLimit       ? Error::kWorkLimit
           : e == TreeStructureError::kResourceLimit ? Error::kResourceLimit
                                                     : Error::kParameter;
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::source

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "class_inner_scope.h"

#include <new>
#include <stdexcept>

#include "family_file.h"
#include "abcd/source/scalar_expression.h"
#include "evaluation_liveness.h"
#include "parameter_expression_tree.h"
#include <algorithm>
#include <bit>
#include <limits>
#include <tuple>
#include "recovery_scratch.h"
namespace abcd::source {
std::variant<std::shared_ptr<const ClassInnerScopeProof>,
             ClassSelfInitializationFailure>
ClassInnerScopeProof::Build(const ClassSelfInitializationInput& input,
                            const ClassSelfInitialization& raw,
                            analysis::SemanticBudget budget) {
  using Error = ClassSelfInitializationError;
  ClassSelfInitializationFailure failure{Error::kCorrespondence};
  failure.creator = raw.creator;
  failure.initializer = raw.initializer;
  try {
    auto built = ClassSelfScopeProof::Build(input, raw, budget);
    if (const auto* error = std::get_if<ClassSelfInitializationFailure>(&built))
      return *error;
    auto proof = std::get<ClassSelfScopeProof>(std::move(built));
    TreeCheckBudget q(budget);
    q.Admit(proof.Cost().bytes, 1);
    q.Step(proof.Cost().work);
    const auto checked =
        VerifyClassSelfScope(input, raw, proof.Evidence(), q.Remaining());
    if (const auto* error =
            std::get_if<ClassSelfInitializationFailure>(&checked))
      return *error;
    const auto cost = std::get<ClassSelfInitializationCost>(checked);
    q.Admit(cost.bytes, 1);
    q.Step(cost.work);
    ClassInnerScopeProof result(std::move(proof));
    result.identity_ = raw.identity;
    result.creator_ = raw.creator;
    result.creator_revision_ = raw.revision;
    result.creator_control_ = raw.control_revision;
    RequireTree(!input.families.empty() && !result.Scope().owners.empty(),
                TreeStructureError::kOwnership);
    result.owner_ = result.Scope().owners.front();
    const auto& graph =
        input.families.front().family.members.front().function.Graph();
    result.site_count_ = graph.input.sites.size();
    q.Array(result.reads_, result.Scope().references.size());
    std::size_t n = 0;
    for (const auto& ref : result.Scope().references) {
      q.Step();
      if (ref.owner.family || ref.owner.member) continue;
      RequireTree(ref.read.value < graph.ops.size() &&
                      ref.guard.value < graph.ops.size(),
                  TreeStructureError::kOwnership);
      result.reads_[n++] = {
          {graph.origins[graph.ops[ref.read.value].origin.value].site.value},
          analysis::InputSiteId{graph.origins[graph.ops[ref.guard.value].origin.value].site.value}};
    }
    result.reads_.resize(n);
    auto sealed = std::allocate_shared<ClassInnerScopeProof>(
        RecoveryAllocator<ClassInnerScopeProof>{q}, std::move(result));
    sealed->cost_ = {q.Bytes(), q.Work()};
    return std::shared_ptr<const ClassInnerScopeProof>(std::move(sealed));
  } catch (TreeStructureError e) {
    failure.kind = e == TreeStructureError::kWorkLimit ? Error::kWorkLimit
                   : e == TreeStructureError::kResourceLimit
                       ? Error::kResourceLimit
                       : Error::kCorrespondence;
  } catch (const std::bad_alloc&) {
    failure.kind = Error::kResourceLimit;
  } catch (const std::length_error&) {
    failure.kind = Error::kResourceLimit;
  }
  return failure;
}
bool ClassInnerScopeProof::SelfStorage(IncomingCell address) const {
  if (Sendable()) return false;
  const auto& requirements = Scope().requirements;
  const auto key = std::tuple{owner_.family, owner_.member,
                              address.depth.value, address.slot.value};
  const auto at = std::lower_bound(requirements.begin(), requirements.end(), key,
      [](const auto& r, const auto& k) {
        return std::tuple{r.owner.family, r.owner.member,
                         r.incoming.depth.value, r.incoming.slot.value} < k;
      });
  return at != requirements.end() && at->owner == owner_ &&
         at->incoming.depth == address.depth && at->incoming.slot.value == address.slot.value &&
         at->kind == ClassSelfRequirementKind::kClassInner;
}
bool ClassInnerScopeProof::SameClass(const ClassInnerScopeProof& other) const {
  if (Sendable() || other.Sendable())
    return Sendable() && other.Sendable() && identity_ == other.identity_ &&
           *Sendable() == *other.Sendable();
  return identity_ == other.identity_ && creator_ == other.creator_ &&
         Scope().binding == other.Scope().binding && &Scope() == &other.Scope();
}
bool ClassInnerScopeProof::Inherits(const FunctionTree& parent, const TreeSymbol& source) const {
  return parent.class_scope && parent.class_inner && SameClass(*parent.class_scope) &&
         source.kind == BindingKind::kClassInner && source.scope == parent.class_inner->scope &&
         source.name == parent.class_inner->name;
}
bool ClassInnerScopeProof::NeedsSelfBinding(TreeCheckBudget& q) const {
  if (Sendable()) return !reads_.empty();
  const auto owner = std::pair{owner_.family, owner_.member};
  const auto& requirements = Scope().requirements;
  auto required = std::lower_bound(requirements.begin(), requirements.end(), owner,
      [&](const auto& r, auto key) {
        q.Step();
        return std::pair{r.owner.family, r.owner.member} < key;
      });
  while (required != requirements.end() &&
         std::pair{required->owner.family, required->owner.member} == owner) {
    q.Step();
    if (required->kind == ClassSelfRequirementKind::kClassInner) return true;
    ++required;
  }
  return false;
}
std::variant<std::shared_ptr<const ClassInnerScopeProof>, TreeStructureError>
ClassInnerScopeProof::Select(std::shared_ptr<const ClassInnerScopeProof> root,
    std::uint32_t family, std::uint32_t member,
    const analysis::ValueProgram& graph, TreeCheckBudget& q,
    const EvaluationPlan* evaluation, const DefaultBody* defaults) {
  const auto need = [](bool ok) { RequireTree(ok, TreeStructureError::kBinding); };
  try {
    need(root && !root->Sendable());
    // One root seal per creation; selecting from a selected view cannot grow
    // a recursive owner chain or duplicate the whole certificate per member.
    if (const auto* parent = std::get_if<std::shared_ptr<const ClassInnerScopeProof>>(&root->scope_))
      root = *parent;
    const auto& scope = root->Scope();
    const auto key = std::pair{family, member};
    const auto at = std::lower_bound(scope.owners.begin(), scope.owners.end(), key,
        [&](const auto& owner, auto k) { q.Step(); return std::pair{owner.family, owner.member} < k; });
    need(at != scope.owners.end() && std::pair{at->family, at->member} == key &&
         at->revision == graph.revision && at->control_revision == graph.cfg_revision);
    ClassInnerScopeProof view(root);
    view.identity_ = root->identity_;
    view.creator_ = root->creator_;
    view.creator_revision_ = root->creator_revision_;
    view.creator_control_ = root->creator_control_;
    view.owner_ = *at;
    view.site_count_ = graph.input.sites.size();
    auto first = std::lower_bound(scope.references.begin(), scope.references.end(), key,
        [&](const auto& ref, auto k) { q.Step(); return std::pair{ref.owner.family, ref.owner.member} < k; });
    auto last = first;
    while (last != scope.references.end() && std::pair{last->owner.family, last->owner.member} == key) { q.Step(); ++last; }
    q.Array(view.reads_, static_cast<std::size_t>(last - first));
    std::vector<const analysis::ValueExceptionalExit*> exits;
    q.Array(exits, graph.ops.size());
    for (const auto& exit : graph.exceptional_exits) {
      q.Step();
      need(exit.op.value < exits.size() && !exits[exit.op.value]);
      exits[exit.op.value] = &exit;
    }
    std::size_t n = 0;
    for (auto ref = first; ref != last; ++ref) {
      q.Step();
      need(ref->owner == *at && ref->read.value < graph.ops.size() && ref->guard.value < graph.ops.size());
      const auto& read = graph.ops[ref->read.value];
      const auto& guard = graph.ops[ref->guard.value];
      need(std::holds_alternative<analysis::ValueLexicalLoad>(read.operation) &&
           std::holds_alternative<analysis::ValueGuard>(guard.operation) &&
           read.result == ref->value && guard.use_count == 1 &&
           guard.first_use.value < graph.uses.size());
      const auto* value = std::get_if<analysis::ValueId>(&graph.uses[guard.first_use.value].operand);
      need(value && *value == ref->value &&
           read.life == analysis::ValueLife::kLive &&
           guard.life == analysis::ValueLife::kLive &&
           read.origin.value < graph.origins.size() &&
           guard.origin.value < graph.origins.size());
      const auto* exit = exits[ref->guard.value];
      need(exit && exit->handler == ref->exception &&
           exit->origin == guard.origin && exit->before_throw == guard.before_throw &&
           guard.exceptional == analysis::ExceptionalCompletion::kMayThrow);
      // Tree semantics independently checks the plan against this graph,
      // including the dead use and initialized-cell proofs. Preserve both
      // input events as boundary anchors when the discarded read has no AST.
      std::optional<std::pair<analysis::OpId, analysis::OpId>> elided;
      if (evaluation) {
        need(evaluation->operations.size() == graph.ops.size());
        if (evaluation->operations[ref->read.value].kind == EvaluationKind::kElidedPure &&
            evaluation->operations[ref->guard.value].kind == EvaluationKind::kCellGuard) {
          need(evaluation->cells && CanElideEvaluation(graph, *evaluation, ref->read) &&
              IsInitializedCellGuard(graph, *evaluation->cells, ref->guard));
          elided.emplace(ref->read, ref->guard);
        }
      }
      view.reads_[n++] = {{graph.origins[read.origin.value].site.value},
                         analysis::InputSiteId{graph.origins[guard.origin.value].site.value}, elided};
    }
    if (defaults && defaults->Expressions()) {
      const auto input = defaults->ExpressionInput();
      need(input && input->graph && defaults->Graph().revision == graph.revision &&
           defaults->Graph().cfg_revision == graph.cfg_revision);
      const auto& original = *input->graph;
      q.Array(view.signature_reads_, defaults->SignatureCaptures().size());
      std::size_t count = 0;
      for (const auto& capture : defaults->SignatureCaptures()) {
        q.Step(std::bit_width(scope.requirements.size()) + 1);
        if (!view.SelfStorage(capture.storage)) continue;
        const auto site = capture.site.value;
        need(site < graph.input.sites.size() && !graph.input.sites[site] &&
             site < original.input.sites.size() && original.input.sites[site] == capture.read &&
             capture.read.value < graph.ops.size() && capture.read.value < original.ops.size());
        const auto& read = graph.ops[capture.read.value];
        need(read.life == analysis::ValueLife::kRemoved &&
             std::holds_alternative<analysis::ValueNop>(read.operation) &&
             read.origin == original.ops[capture.read.value].origin &&
             read.origin.value < graph.origins.size() && graph.origins[read.origin.value].site.value == site);
        view.signature_reads_[count++] = {{site}, capture.read};
      }
      view.signature_reads_.resize(count);
    }
    auto sealed = std::allocate_shared<ClassInnerScopeProof>(
        RecoveryAllocator<ClassInnerScopeProof>{q}, std::move(view));
    return std::shared_ptr<const ClassInnerScopeProof>(std::move(sealed));
  } catch (TreeStructureError error) { return error;
  } catch (const std::bad_alloc&) { return TreeStructureError::kResourceLimit;
  } catch (const std::length_error&) { return TreeStructureError::kResourceLimit; }
}
std::variant<std::shared_ptr<const ClassInnerScopeProof>, TreeStructureError>
ClassInnerScopeProof::SelectSendable(SendableClassBinding binding, const FamilyFunction& function,
    analysis::CapturedDepth entry, TreeCheckBudget& q) {
  using namespace analysis;
  const auto need = [](bool ok) { RequireTree(ok, TreeStructureError::kBinding); };
  try {
    const auto* phased = function.Phase();
    const auto& graph = function.Graph();
    const auto read = [](const ValueOp& op) {
      return op.life == ValueLife::kLive && std::holds_alternative<SendableClassLoad>(op.operation);
    };
    q.Step(graph.ops.size());
    const auto count = std::ranges::count_if(graph.ops, read);
    if (!count) return std::shared_ptr<const ClassInnerScopeProof>{};
    const auto& env = phased ? phased->Phases().TreeInput(function.Body()).input.environments :
        function.Normal().input.Proof().environments;
    // A representative catch arrival cannot prove the physical SFunctionEnv.
    need(!env.renewal && (!env.demand || env.demand->alternative_arrivals.empty()));
    ClassInnerScopeProof view(binding);
    view.identity_ = function.Identity();
    view.creator_ = binding.creator;
    view.owner_ = {0, 0, function.Method(), graph.revision, graph.cfg_revision};
    view.site_count_ = graph.input.sites.size();
    q.Array(view.reads_, static_cast<std::size_t>(count));
    std::size_t next = 0;
    for (const auto& op : graph.ops) {
      q.Step();
      if (!read(op)) continue;
      need(op.origin.value < graph.origins.size());
      const auto site = graph.origins[op.origin.value].site;
      auto at = site.value;
      if (phased) {
        need(op.block.value < graph.phases.size());
        const auto& phase = graph.phases[op.block.value];
        need(phase.phase == ExceptionPhase::kBefore && phase.instruction.value == site.value);
        at = phase.input.value;
      }
      need(at < env.before.size());
      const auto& head = env.before[at];
      need(head.has_value());
      q.Step(std::numeric_limits<std::uint32_t>::digits);
      const auto selected = env.environments.Ancestor(*head, std::get<SendableClassLoad>(op.operation).depth);
      const auto* ancestor = std::get_if<EnvironmentRef>(&selected);
      need(ancestor && *ancestor == EnvironmentRef{entry});
      view.reads_[next++].read = site;
    }
    auto sealed = std::allocate_shared<ClassInnerScopeProof>(
        RecoveryAllocator<ClassInnerScopeProof>{q}, std::move(view));
    sealed->cost_ = {q.Bytes(), q.Work()};
    return std::shared_ptr<const ClassInnerScopeProof>(std::move(sealed));
  } catch (TreeStructureError error) { return error; }
  catch (const std::bad_alloc&) { return TreeStructureError::kResourceLimit; }
  catch (const std::length_error&) { return TreeStructureError::kResourceLimit; }
}
namespace {
template<class T>
void ReserveClassBindingEntry(std::vector<T>& values, TreeCheckBudget& q) {
  const auto size = values.size() + 1;
  q.Admit(size, sizeof(T));
  values.reserve(size);
  q.Admit(values.capacity() - size, sizeof(T));
}
void InstallClassScope(FunctionTree& tree, ClassNameBinding binding, std::u16string_view name,
    TreeCheckBudget& q) {
  ReserveClassBindingEntry(tree.names, q);
  q.Admit(name.size() + 1, sizeof(char16_t));
  const auto name_id = NameId{static_cast<std::uint32_t>(tree.names.size())};
  tree.names.emplace_back(name);
  q.Admit(tree.names.back().capacity() - name.size(), sizeof(char16_t));
  ReserveClassBindingEntry(tree.scopes, q);
  const auto scope = ScopeId{static_cast<std::uint32_t>(tree.scopes.size())};
  const auto enclosed = tree.self ? tree.symbols[tree.self->value].scope : tree.parameter_scope;
  tree.scopes.push_back({ScopeKind::kClassInner, tree.scopes[enclosed.value].parent});
  tree.scopes[enclosed.value].parent = scope;
  tree.class_inner = FunctionTree::ClassScope{binding, scope, name_id};
}
}  // namespace
void ClassInnerScopeProof::DeclareSendable(FunctionTree& tree, std::u16string_view name,
    TreeCheckBudget& q) const {
  q.Step(name.size());
  RequireTree(Sendable() && !tree.class_inner && !tree.class_scope &&
      IsSourceIdentifier(name), TreeStructureError::kBinding);
  InstallClassScope(tree, Binding(), name, q);
  ReserveClassBindingEntry(tree.symbols, q);
  tree.symbols.push_back({tree.class_inner->scope, tree.class_inner->name, BindingKind::kClassInner,
                          DeclarationKind::kConst, NameEvidence::kMetadata, {}});
}
void ClassInnerScopeProof::Project(FunctionTree& tree,
    const analysis::ValueProgram& graph, const CellPlan* cells,
    const TreeFlow& flow, std::u16string_view name, TreeCheckBudget& q) const {
  const auto need = [](bool ok) { RequireTree(ok, TreeStructureError::kBinding); };
  need(!Sendable() && tree.method == owner_.method && tree.identity == identity_ &&
       graph.revision == owner_.revision && graph.cfg_revision == owner_.control_revision &&
       !tree.class_inner && !tree.class_scope);
  // Resolve by ORIGINAL incoming address; CellId is used only to query this
  // unchanged plan's checked source binding, never across owners.
  std::optional<SymbolId> binding;
  if (cells) {
    for (std::uint32_t c = 0; c < cells->cells.size(); ++c) {
      q.Step();
      const auto& cell = cells->cells[c];
      const auto* address = std::get_if<IncomingCell>(&cell.storage);
      if (!address) continue;
      q.Step(std::bit_width(Scope().requirements.size()) + 1);
      if (!SelfStorage(*address)) continue;
      need(!binding && c < flow.cells.size() && flow.cells[c]);
      binding = *flow.cells[c];
      for (std::uint32_t a = 0; a < cell.count; ++a) {
        q.Step();
        need(cells->accesses[cell.first + a].kind == CellAccessKind::kLoad);
      }
    }
  }
  // A family member can use the enclosure without capturing its class name.
  need(NeedsSelfBinding(q) == binding.has_value());
  if (!binding) return;
  need(binding->value < tree.symbols.size() &&
       tree.symbols[binding->value].kind == BindingKind::kCapture);
  InstallClassScope(tree, Binding(), name, q);
  auto& symbol = tree.symbols[binding->value];
  symbol.kind = BindingKind::kClassInner;
  symbol.scope = tree.class_inner->scope;
  symbol.name = tree.class_inner->name;
  symbol.declaration = DeclarationKind::kConst;
}
void ClassInnerScopeProof::Verify(const FunctionTree& tree,
                                  TreeCheckBudget& q) const {
  const auto need = [](bool ok) {
    RequireTree(ok, TreeStructureError::kBinding);
  };
  need(tree.class_scope.get() == this && tree.class_inner &&
       tree.capture_requirements.empty() && tree.identity == identity_ &&
       tree.method == owner_.method && tree.value_revision == owner_.revision &&
       tree.cfg_revision == owner_.control_revision &&
       tree.class_inner->binding == Binding());
  std::size_t bindings = 0;
  for (const auto& symbol : tree.symbols) {
    q.Step();
    if (symbol.kind == BindingKind::kClassInner) {
      ++bindings;
      need(symbol.scope == tree.class_inner->scope &&
           symbol.name == tree.class_inner->name &&
           symbol.declaration == DeclarationKind::kConst);
    }
  }
  // The initializer can carry the seal for its family without consuming the
  // class cell itself. Only a certified storage requirement has a symbol.
  need(bindings == static_cast<std::size_t>(NeedsSelfBinding(q)));
  struct Origin {
    std::optional<std::size_t> read;
    bool load = false, guard = false, mixed = false;
  };
  std::vector<Origin> sites, origins;
  q.Array(sites, site_count_);
  q.Array(origins, tree.origins.size());
  std::vector<std::uint32_t> seen;
  RequireTree(signature_reads_.size() <= std::numeric_limits<std::size_t>::max() - reads_.size(),
              TreeStructureError::kResourceLimit);
  q.Array(seen, reads_.size() + signature_reads_.size());
  bool has_elided = false;
  for (std::size_t r = 0; r < reads_.size(); ++r) {
    has_elided |= reads_[r].elided.has_value();
    const auto add = [&](analysis::InputSiteId site, bool guard) {
      q.Step();
      need(site.value < sites.size() &&
           (!sites[site.value].read || sites[site.value].read == r));
      sites[site.value].read = r;
      if (guard) sites[site.value].guard = true;
      else sites[site.value].load = true;
    };
    add(reads_[r].read, false);
    if (reads_[r].guard) add(*reads_[r].guard, true);
  }
  for (std::size_t i = 0; i < signature_reads_.size(); ++i) {
    q.Step(); const auto site = signature_reads_[i].site.value;
    need(site < sites.size() && !sites[site].read);
    sites[site] = {reads_.size() + i, true, false, false};
  }
  for (std::size_t i = 0; i < tree.origins.size(); ++i) {
    q.Step();
    const auto& origin = tree.origins[i];
    if (const auto* s = std::get_if<OriginalSite>(&origin)) {
      if (s->site.value < sites.size()) origins[i] = sites[s->site.value];
    } else if (const auto* c = std::get_if<CombinedOrigin>(&origin)) {
      need(c->first_part <= tree.origin_parts.size() &&
           c->part_count <= tree.origin_parts.size() - c->first_part);
      for (std::size_t p = c->first_part; p < c->first_part + c->part_count;
           ++p) {
        q.Step();
        const auto part = tree.origin_parts[p];
        need(part.value < i);
        const auto& x = origins[part.value];
        origins[i].mixed |= x.mixed;
        origins[i].load |= x.load;
        origins[i].guard |= x.guard;
        if (x.read) {
          if (origins[i].read && origins[i].read != x.read)
            origins[i].mixed = true;
          else
            origins[i].read = x.read;
        }
      }
    }
  }
  for (std::uint32_t i = 0; i < tree.expressions.size(); ++i) {
    q.Step();
    const auto& expression = tree.expressions[i];
    if (const auto* value = std::get_if<SymbolExpr>(&expression.expression)) {
      need(value->symbol.value < tree.symbols.size());
      if (tree.symbols[value->symbol.value].kind != BindingKind::kClassInner)
        continue;
      need(expression.origin.value < origins.size());
      const auto& origin = origins[expression.origin.value];
      // Original expression origins may retain the read OR its guard. The
      // immutable certificate identifies the pair; TreeFlow/operand checking
      // separately reconstructs both physical operations and the throw exit.
      need(origin.read && (origin.load || origin.guard) && !origin.mixed &&
           ++seen[*origin.read] == 1);
      if (*origin.read >= reads_.size()) {
        // A signature-owned read is absent from the residual. Once attached,
        // the signature must supply its exact verified source expression.
        need(bool(tree.parameter_expressions));
        const auto& operations = tree.parameter_expressions->Operations();
        const auto op = signature_reads_[*origin.read - reads_.size()].operation;
        need(op.value < operations.size() && operations[op.value] == ExprId{i});
      }
    }
    if (const auto* assignment =
            std::get_if<AssignmentExpr>(&expression.expression))
      if (const auto* target = std::get_if<SymbolTarget>(&assignment->target))
        need(target->symbol.value < tree.symbols.size() &&
             tree.symbols[target->symbol.value].kind !=
                 BindingKind::kClassInner);
    if (const auto* update = std::get_if<UpdateExpr>(&expression.expression))
      need(update->symbol.value < tree.symbols.size() &&
           tree.symbols[update->symbol.value].kind != BindingKind::kClassInner);
  }
  std::vector<std::optional<analysis::OpId>> anchored;
  if (has_elided) {
    q.Array(anchored, site_count_);
    for (const auto& placement : tree.operations) {
      q.Step();
      const auto* id = std::get_if<AnchorId>(&placement.node);
      if (!id) continue;
      need(id->value < tree.anchors.size());
      const auto origin = tree.anchors[id->value].origin;
      need(origin.value < tree.origins.size());
      const auto* raw = std::get_if<OriginalSite>(&tree.origins[origin.value]);
      if (!raw || raw->site.value >= sites.size()) continue;
      const auto read = sites[raw->site.value].read;
      if (!read || !reads_[*read].elided) continue;
      auto& operation = anchored[raw->site.value];
      need(!operation);
      operation = placement.operation;
    }
  }
  for (std::size_t i = 0; i < reads_.size(); ++i) {
    q.Step();
    const auto& ref = reads_[i];
    if (ref.elided)
      need(ref.guard && seen[i] == 0 && anchored[ref.read.value] == ref.elided->first &&
          anchored[ref.guard->value] == ref.elided->second);
    else need(seen[i] == 1);
  }
  for (const auto count : std::span(seen).subspan(reads_.size())) {
    q.Step(); need(count == static_cast<std::uint32_t>(bool(tree.parameter_expressions)));
  }
}
void VerifyClassInnerScope(const FunctionTree& tree, TreeCheckBudget& q) {
  if (tree.class_inner) {
    RequireTree(bool(tree.class_scope), TreeStructureError::kBinding);
    tree.class_scope->Verify(tree, q);
  } else
    RequireTree(!tree.class_scope, TreeStructureError::kBinding);
}
}  // namespace abcd::source

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <new>
#include <stdexcept>

#include "abcd/source/module_enclosure.h"
#include "class_family_inputs.h"
#include "class_inner_scope.h"
#include "class_self_deferred.h"
#include "class_self_resource.h"
#include "descendant_classes.h"
#include "family_tree.h"
#include "module_aliases.h"
#include "phased_capture_cells.h"
#include "tree_constants.h"
#include "tree_structure.h"

namespace abcd::source {
namespace {
using Error = ClassSelfInitializationError;
class Quota {
 public:
  Quota(const ClassSelfDeferred& preparation, analysis::SemanticBudget budget)
      : left(budget), initial(budget) {
    failure = preparation.diagnostic.recovery.value_or(
        ClassSelfInitializationFailure{Error::kCorrespondence});
  }
  void Require(bool ok, Error kind) const {
    if (!ok) {
      auto f = failure;
      f.kind = kind;
      throw f;
    }
  }
  void Step(std::uint64_t n = 1) {
    Require(n <= left.work, Error::kWorkLimit);
    left.work -= n;
  }
  void Admit(std::size_t n, std::size_t w = 1) {
    Require(w && n <= left.bytes / w, Error::kResourceLimit);
    left.bytes -= n * w;
  }
  template <class T>
  void Reserve(std::vector<T>& v, std::size_t n) {
    Admit(n, sizeof(T));
    v.reserve(n);
    Admit(v.capacity() - n, sizeof(T));
  }
  template <class T, class... U>
  T Take(std::variant<T, U...> value, Error kind) {
    if (auto* t = std::get_if<T>(&value)) return std::move(*t);
    Require(false, ClassSelfResource(value).value_or(kind));
    throw failure;
  }
  void Account(ClassSelfInitializationCost c) {
    Admit(c.bytes);
    Step(c.work);
  }
  ClassSelfInitializationCost Cost() const {
    return {initial.bytes - left.bytes, initial.work - left.work};
  }
  analysis::SemanticBudget left, initial;
  ClassSelfInitializationFailure failure{Error::kCorrespondence};
};
std::vector<ClassSelfFamilyInput> Families(const ClassSelfDeferred& p,
                                           Quota& q) {
  std::vector<ClassSelfFamilyInput> result;
  q.Reserve(result, p.members.bodies.size() + 1 + p.nested.roots.size());
  result.push_back({p.initializer_family, p.context});
  for (const auto& body : p.members.bodies) {
    q.Step();
    const auto* family = std::get_if<FamilyPreparation>(&body);
    q.Require(family, Error::kScope);
    result.push_back({family->Input(), family->Context()});
  }
  for (const auto& root : p.nested.roots) {
    q.Step();
    result.push_back(root);
  }
  return result;
}

DescendantClasses PlaceClassSelfFamilies(ClassSelfDeferred& p,
    std::span<const ClassSelfFamilyInput> families, FunctionOwnerId initializer_start,
    std::optional<FunctionOwnerId> member_start, Quota& q) {
  std::vector<std::optional<FunctionOwnerId>> starts;
  const auto direct = p.members.bodies.size() + 1;
  q.Reserve(starts, direct);
  starts.resize(direct);
  starts.front() = initializer_start;
  if (member_start) {
    auto next = std::uint64_t{member_start->value};
    for (std::size_t i = 1; i < direct; ++i) {
      q.Step();
      q.Require(next <= UINT32_MAX && i < families.size() &&
          (p.nested.owner_counts.empty() || i < p.nested.owner_counts.size()), Error::kScope);
      starts[i] = FunctionOwnerId{static_cast<std::uint32_t>(next)};
      next += p.Owners(i, families[i].family.members.size());
    }
    q.Require(next == initializer_start.value, Error::kScope);
  }
  if (p.nested.owner_counts.empty()) {
    for (std::size_t i = 1; i < direct && member_start; ++i) {
      auto& member = std::get<FamilyPreparation>(p.members.bodies[i - 1]);
      DescendantClasses empty;
      empty.owner_end = std::uint64_t{starts[i]->value} + member.MemberCount();
      const auto cost = q.Take<FamilyCellCost>(member.PlaceClassOwners(*starts[i], std::move(empty), {}, q.left),
          Error::kScope);
      q.Admit(cost.allocated_bytes); q.Step(cost.work);
    }
    return {};
  }
  std::vector<std::uint8_t> inner;
  q.Reserve(inner, families.size());
  inner.resize(families.size());
  for (const auto& requirement : p.scope.Evidence().requirements) {
    q.Step();
    if (requirement.kind == ClassSelfRequirementKind::kClassInner)
      inner[requirement.owner.family] = 1;
  }
  auto placements = PlaceNestedClassOwners(families, p.nested, starts, inner, q.left, q.failure, p.member_names);
  for (std::size_t i = 1; i < direct && member_start; ++i) {
    auto& placed = placements[i];
    q.Require(placed.first && placed.next == placed.classes.owner_end, Error::kScope);
    auto& member = std::get<FamilyPreparation>(p.members.bodies[i - 1]);
    const auto cost = q.Take<FamilyCellCost>(
        member.PlaceClassOwners(*placed.first, std::move(placed.classes), {}, q.left), Error::kScope);
    q.Admit(cost.allocated_bytes); q.Step(cost.work);
  }
  auto& root = placements.front();
  q.Require(root.next == root.classes.owner_end, Error::kScope);
  return std::move(root.classes);
}
ClassSelfInitializationInput Input(
    const corpus::AbcFile& f, const abc::Header& h, const abc::MetadataIndex& i,
    const abc::MethodLookup& l, const analysis::MethodRoleIndex& roles,
    const analysis::ClassMethodSites& classes, ClassCreator creator,
    const ClassSelfDeferred& p,
    std::span<const ClassSelfFamilyInput> families) {
  const auto& raw = p.initialization.Evidence();
  return {f,        h,       i, l, roles, classes, creator, raw.occurrence,
          raw.call, families, p.nested.creators};
}
struct OuterTarget {
  ClassSelfOuterBinding binding;
  SymbolId child;
};
std::vector<OuterTarget> ResolveTargets(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    ClassCreator creator, const ClassSelfDeferred& p, CaptureTree parent,
    const CaptureStorage* storage, Quota& q) {
  const auto& raw = p.initialization.Evidence();
  const auto& scope = p.scope.Evidence();
  const auto& child = p.initializer_family.members[0].function;
  const auto& graph = creator.Graph();
  q.Require(parent.tree.identity == raw.identity &&
                parent.tree.method == raw.creator &&
                parent.flow.value_revision == graph.revision &&
                parent.flow.cfg_revision == graph.cfg_revision &&
                parent.tree.value_revision == graph.revision &&
                parent.tree.cfg_revision == graph.cfg_revision,
            Error::kOccurrence);
  if (creator.Phase() && !std::any_of(scope.requirements.begin(), scope.requirements.end(),
          [&](const auto& requirement) {
            q.Step();
            return !requirement.owner.family && !requirement.owner.member &&
                requirement.kind == ClassSelfRequirementKind::kOuter;
          })) return {};
  const analysis::InstructionId site{
      graph.origins[graph.ops[raw.call.method.value].origin.value].site.value};
  q.Require(p.context.CreationSite() != nullptr, Error::kOccurrence);
  const auto* source = storage ? &storage->cells : creator.Cells();
  const auto cells = [&] {
    if (const auto* phase = creator.Phase()) {
      // The working Before node supplies the actual lexical environment.
      // The shared phased binder verifies that site against the file occurrence.
      const auto block = graph.ops[raw.call.method.value].block;
      q.Require(block.value < graph.phases.size(), Error::kOccurrence);
      const auto input = phase->Phases().TreeInput(phase->Body());
      const auto binding = q.Take<analysis::CreationBinding>(
          analysis::BindExceptionCreation(file, header, index, lookup, creator.Method(), phase->Body(),
              input.input.flow, input.input.environments, graph.phases[block.value].input), Error::kOccurrence);
      const PhasedCreationSite creation{raw.call.method, site, binding};
      auto bound = q.Take<CaptureCells>(BindPhasedCaptureCells(index, lookup, phase->Phases(), phase->Body(),
          phase->Locals(), creation, child.Capture(), p.context, q.left, source), Error::kStorage);
      q.Admit(bound.allocated_bytes);
      q.Step(bound.work);
      q.Step(q.Take<std::uint64_t>(VerifyPhasedCaptureCells(index, lookup, phase->Phases(), phase->Body(),
          phase->Locals(), creation, child.Capture(), p.context, bound, q.left, source), Error::kStorage));
      return bound;
    }
    const auto& normal = *creator.Normal();
    auto creation = q.Take<analysis::CreationBinding>(
        analysis::BindCreation(file, header, index, lookup, normal.input.Method(), normal.body,
                               normal.input.Proof().environments, site.value), Error::kOccurrence);
    q.Require(creation.target.position == p.context.Position() &&
                  creation.creation == p.context.CreationSite()->creation, Error::kOccurrence);
    const CaptureFunction original{normal.input, normal.values, storage,
        normal.module_capture_prefix ? &*normal.module_capture_prefix : nullptr, nullptr,
        normal.self_order ? &*normal.self_order : nullptr};
    auto bound = q.Take<CaptureCells>(
        BindCaptureCells(index, original, child.Capture(), site, creation, q.left), Error::kStorage);
    q.Admit(bound.allocated_bytes);
    q.Step(bound.work);
    q.Step(q.Take<std::uint64_t>(VerifyCaptureCells(index, original, child.Capture(),
        site, creation, bound, q.left), Error::kStorage));
    return bound;
  }();
  q.Step(q.Take<std::uint64_t>(VerifyDeferredCaptureTree(cells, parent, q.left),
                               Error::kScope));
  const auto& bindings = parent.flow.original && parent.flow.original->cells
                             ? parent.flow.original->cells->bindings
                             : parent.flow.cell_bindings;
  std::vector<OuterTarget> result;
  q.Reserve(result, scope.requirements.size());
  for (const auto& requirement : scope.requirements) {
    q.Step();
    if (requirement.owner.family || requirement.owner.member ||
        requirement.kind != ClassSelfRequirementKind::kOuter)
      continue;
    q.Require(source && child.Cells() && p.evaluation.cells, Error::kStorage);
    const auto local = FindCell(*child.Cells(), requirement.incoming);
    const auto rendered =
        FindCell(p.evaluation.cells->cells, requirement.incoming);
    q.Require(local && rendered &&
                  rendered->value < p.initializer.bindings.cells.size(),
              Error::kStorage);
    const auto at =
        std::lower_bound(cells.targets.begin(), cells.targets.end(), *local,
                         [&](const auto& target, CellId id) {
                           q.Step();
                           return target.child < id;
                         });
    q.Require(at != cells.targets.end() && at->child == *local,
              Error::kStorage);
    const auto* target = std::get_if<ParentCell>(&at->target);
    q.Require(target && target->cell.value < source->cells.size() &&
                  target->cell.value < parent.flow.cells.size() &&
                  parent.flow.cells[target->cell.value] &&
                  target->cell.value < bindings.size(),
              Error::kStorage);
    const auto symbol = *parent.flow.cells[target->cell.value];
    q.Require(symbol.value < parent.tree.symbols.size() &&
                  bindings[target->cell.value].binding == symbol,
              Error::kStorage);
    const auto& address = source->cells[target->cell.value].storage;
    const auto& resolved = bindings[target->cell.value].storage;
    q.Require(resolved.slot.value ==
                  std::visit([](const auto& value) { return value.slot.value; },
                             address),
              Error::kStorage);
    if (const auto* allocated = std::get_if<AllocatedCell>(&address)) {
      const auto* environment =
          std::get_if<analysis::EnvironmentId>(&resolved.environment);
      q.Require(
          environment && environment->value < source->allocations.size() &&
              source->allocations[environment->value] == allocated->allocation,
          Error::kStorage);
    } else {
      const auto* depth =
          std::get_if<analysis::CapturedDepth>(&resolved.environment);
      q.Require(depth && *depth == std::get<IncomingCell>(address).depth,
                Error::kStorage);
    }
    const auto& binding = parent.tree.symbols[symbol.value];
    q.Require((binding.kind == BindingKind::kLocal ||
               binding.kind == BindingKind::kCapture) &&
                  binding.name.value < parent.tree.names.size(),
              Error::kScope);
    result.push_back({{requirement.incoming,
                       requirement.domain,
                       {parent.tree.owner, symbol}},
                      p.initializer.bindings.cells[rendered->value]});
  }
  return result;
}
void AvoidCaptureShadowing(FunctionTree& tree, Quota& q) {
  if (tree.captures.empty()) return;
  const auto spelling = [&](NameId id) -> std::u16string_view {
    q.Require(id.value < tree.names.size(), Error::kName);
    return tree.names[id.value];
  };
  const auto less = [&](std::u16string_view a, std::u16string_view b) {
    q.Step(std::min(a.size(), b.size()) + 1);
    return a < b;
  };
  std::vector<NameId> captures;
  q.Reserve(captures, tree.captures.size());
  for (const auto& capture : tree.captures) {
    q.Step();
    captures.push_back(tree.symbols[capture.symbol.value].name);
  }
  std::ranges::sort(captures, less, spelling);

  std::vector<SymbolId> shadowing;
  for (std::size_t i = 0; i < tree.symbols.size(); ++i) {
    q.Step();
    const auto& symbol = tree.symbols[i];
    if (symbol.evidence != NameEvidence::kSynthesized ||
        (symbol.kind != BindingKind::kLocal && symbol.kind != BindingKind::kCompilerTemporary &&
         symbol.kind != BindingKind::kParameter && symbol.kind != BindingKind::kCatchParameter))
      continue;
    if (!std::ranges::binary_search(captures, spelling(symbol.name), less, spelling)) continue;
    if (shadowing.empty()) q.Reserve(shadowing, tree.symbols.size());
    shadowing.push_back({static_cast<std::uint32_t>(i)});
  }
  if (shadowing.empty()) return;

  // The draft chose private spellings before the creator's capture names
  // were available. Retain the SymbolIds used by declaration, references and
  // child creation. Reserve the original name arena, including free names.
  q.Require(shadowing.size() <= UINT32_MAX - tree.names.size(), Error::kResourceLimit);
  std::vector<NameId> original;
  q.Reserve(original, tree.names.size());
  for (std::size_t i = 0; i < tree.names.size(); ++i) {
    q.Step();
    original.push_back({static_cast<std::uint32_t>(i)});
  }
  std::ranges::sort(original, less, spelling);
  const auto count = tree.names.size() + shadowing.size();
  if (tree.names.capacity() < count) q.Reserve(tree.names, count);
  constexpr std::u16string_view prefix = u"$binding";
  constexpr auto kDigits = std::numeric_limits<std::size_t>::digits10 + 1;
  std::array<char, kDigits> digits;
  std::array<char16_t, prefix.size() + kDigits> candidate;
  std::ranges::copy(prefix, candidate.begin());
  std::size_t next = 0;
  for (const auto symbol : shadowing) {
    std::u16string_view name;
    do {
      q.Step();
      q.Require(next != std::numeric_limits<std::size_t>::max(), Error::kResourceLimit);
      const auto formatted = std::to_chars(digits.data(), digits.data() + digits.size(), next++);
      q.Require(formatted.ec == std::errc{}, Error::kName);
      const auto length = formatted.ptr - digits.data();
      q.Step(length);
      std::copy_n(digits.begin(), length, candidate.begin() + prefix.size());
      name = {candidate.data(), prefix.size() + length};
    } while (std::ranges::binary_search(original, name, less, spelling));
    q.Admit(name.size() + 1, sizeof(char16_t));
    const NameId id{static_cast<std::uint32_t>(tree.names.size())};
    tree.names.emplace_back(name);
    q.Admit(tree.names.back().capacity() - name.size(), sizeof(char16_t));
    tree.symbols[symbol.value].name = id;
  }
}
}  // namespace
std::variant<ClassSelfInitializationCost, ClassSelfInitializationFailure>
VerifyDeferredClassSelf(const corpus::AbcFile& f, const abc::Header& h,
                        const abc::MetadataIndex& i, const abc::MethodLookup& l,
                        const analysis::MethodRoleIndex& roles,
                        const analysis::ClassMethodSites& classes,
                        ClassCreator creator, const ClassSelfDeferred& p,
                        analysis::SemanticBudget budget) {
  Quota q(p, budget);
  try {
    const auto families = Families(p, q);
    const auto input = Input(f, h, i, l, roles, classes, creator, p, families);
    q.Account(q.Take<ClassSelfInitializationCost>(
        VerifyClassSelfScope(input, p.initialization.Evidence(),
                             p.scope.Evidence(), q.left),
        Error::kCorrespondence));
    return q.Cost();
  } catch (const ClassSelfInitializationFailure& e) {
    return e;
  } catch (const std::bad_alloc&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  } catch (const std::length_error&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  }
}
std::variant<ClassSelfInitializationCost, ClassSelfInitializationFailure>
VerifyClassSelfEnclosure(
    const corpus::AbcFile& f, const abc::Header& h, const abc::MetadataIndex& i,
    const abc::MethodLookup& l, const analysis::MethodRoleIndex& roles,
    const analysis::ClassMethodSites& classes, ClassCreator creator,
    const ClassSelfDeferred& p, const ClassTree& layout,
    FunctionOwnerId syntax_owner, CaptureTree parent,
    const CaptureStorage* storage, analysis::SemanticBudget budget) {
  Quota q(p, budget);
  try {
    const auto families = Families(p, q);
    const auto input = Input(f, h, i, l, roles, classes, creator, p, families);
    q.Account(q.Take<ClassSelfInitializationCost>(
        VerifyClassSelfScope(input, p.initialization.Evidence(),
                             p.scope.Evidence(), q.left),
        Error::kCorrespondence));
    const auto expected =
        ResolveTargets(f, h, i, l, creator, p, parent, storage, q);
    const auto& tree = p.initializer.tree;
    q.Require(tree.class_inner &&
                  tree.class_inner->name.value < tree.names.size() &&
                  layout.name == tree.names[tree.class_inner->name.value],
              Error::kName);
    q.Require(expected.size() == p.bindings.size() &&
                  expected.size() == tree.captures.size() &&
                  tree.capture_requirements.empty() && layout.class_self &&
                  layout.class_self->outer.size() == expected.size(),
              Error::kScope);
    for (std::size_t n = 0; n < expected.size(); ++n) {
      q.Step();
      const auto& target = expected[n];
      const auto& actual = p.bindings[n];
      q.Require(
          target.binding.storage.depth == actual.storage.depth &&
              target.binding.storage.slot.value == actual.storage.slot.value &&
              target.binding.domain == actual.domain &&
              target.binding.target == actual.target &&
              tree.captures[n].symbol == target.child &&
              tree.captures[n].target == actual.target &&
              layout.class_self->outer[n] == actual.target,
          Error::kStorage);
      q.Require(target.child.value < tree.symbols.size(), Error::kScope);
      const auto& child = tree.symbols[target.child.value];
      const auto& source = parent.tree.symbols[actual.target.symbol.value];
      q.Require(child.name.value < tree.names.size() &&
                    tree.names[child.name.value] ==
                        parent.tree.names[source.name.value],
                Error::kName);
    }
    const auto creation = p.initialization.Evidence().call.creation;
    q.Require(creation.value < parent.flow.expressions.size() &&
                  parent.flow.expressions[creation.value],
              Error::kOccurrence);
    const auto expression = *parent.flow.expressions[creation.value];
    q.Require(expression.value < parent.tree.expressions.size(),
              Error::kOccurrence);
    const auto* original = std::get_if<ClassExpr>(
        &parent.tree.expressions[expression.value].expression);
    q.Require(original && original->definition.get() == &layout &&
                  layout.operation == creation &&
                  layout.identity == creator.Identity(),
              Error::kOccurrence);
    q.Account(q.Take<ClassSelfInitializationCost>(
        VerifyClassSelfClassDraft(input, p.initialization.Evidence(),
                                  p.scope.Evidence(), p.members.layout,
                                  p.evaluation, p.initializer, q.left,
                                  p.bindings, syntax_owner),
        Error::kCorrespondence));
    const auto structure = q.Take<TreeStructure>(
        VerifyTreeStructure(parent.tree, q.left), Error::kName);
    q.Admit(structure.allocated_bytes);
    q.Step(structure.work);
    return q.Cost();
  } catch (const ClassSelfInitializationFailure& e) {
    return e;
  } catch (const std::bad_alloc&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  } catch (const std::length_error&) {
    q.failure.kind = Error::kResourceLimit;
    return q.failure;
  }
}
ClassSelfInitializationDiagnostic BindDeferredClassSelf(
    const corpus::AbcFile& f, const abc::Header& h, const abc::MetadataIndex& i,
    const abc::MethodLookup& l, const analysis::MethodRoleIndex& roles,
    const analysis::ClassMethodSites& classes, ClassCreator creator,
    ClassSelfDeferred& p, ClassTree& layout, FunctionOwnerId syntax_owner,
    CaptureTree parent, const CaptureStorage* storage,
    analysis::SemanticBudget budget, const ModuleEnclosure* module_enclosure,
    const GlobalScope* globals, std::optional<FunctionOwnerId> member_start) {
  auto result = p.diagnostic;
  Quota q(p, budget);
  q.failure.projection.reset();
  try {
    const auto families = Families(p, q);
    const auto input = Input(f, h, i, l, roles, classes, creator, p, families);
    q.Account(q.Take<ClassSelfInitializationCost>(
        VerifyClassSelfScope(input, p.initialization.Evidence(),
                             p.scope.Evidence(), q.left),
        Error::kCorrespondence));
    auto targets = ResolveTargets(f, h, i, l, creator, p, parent, storage, q);
    auto& tree = p.initializer.tree;
    q.Require(syntax_owner != parent.tree.owner, Error::kScope);
    const auto previous_owner = tree.owner;
    const auto count = p.initializer_family.members.size();
    q.Require(count && count - 1 <= UINT32_MAX - syntax_owner.value &&
                  previous_owner == p.initializer_family.first_owner, Error::kScope);
    tree.owner = syntax_owner;
    for (auto& expression : tree.expressions) {
      q.Step();
      if (auto* receiver = std::get_if<ThisExpr>(&expression.expression)) {
        q.Require(receiver->owner == previous_owner, Error::kScope);
        receiver->owner = syntax_owner;
      } else if (auto* target = std::get_if<NewTargetExpr>(&expression.expression)) {
        q.Require(target->owner == previous_owner, Error::kScope);
        target->owner = syntax_owner;
      } else if (auto* function = std::get_if<FunctionExpr>(&expression.expression)) {
        q.Require(function->child.value > previous_owner.value &&
                      function->child.value - previous_owner.value < count, Error::kScope);
        function->child.value = syntax_owner.value + (function->child.value - previous_owner.value);
      }
    }
    for (auto& function : p.evaluation.functions) {
      q.Step();
      q.Require(function.child.value > previous_owner.value &&
                    function.child.value - previous_owner.value < count, Error::kScope);
      function.child.value = syntax_owner.value + (function.child.value - previous_owner.value);
    }
    // Bind references, never values: a still-uninitialized outer declaration
    // must throw natively when this initializer reads it.
    q.Require(tree.capture_requirements.size() == targets.size() &&
                  tree.captures.empty(),
              Error::kScope);
    q.Reserve(tree.captures, targets.size());
    q.Reserve(p.bindings, targets.size());
    q.Require(targets.size() <= UINT32_MAX - tree.names.size(),
              Error::kResourceLimit);
    const auto name_count = tree.names.size() + targets.size();
    q.Admit(name_count, sizeof(std::u16string));
    tree.names.reserve(name_count);
    q.Admit(tree.names.capacity() - name_count, sizeof(std::u16string));
    for (const auto& target : targets) {
      q.Step();
      q.Require(target.child.value < tree.symbols.size(), Error::kScope);
      auto& binding = tree.symbols[target.child.value];
      q.Require(binding.kind == BindingKind::kCaptureRequirement,
                Error::kScope);
      const auto& source =
          parent.tree.symbols[target.binding.target.symbol.value];
      const auto& name = parent.tree.names[source.name.value];
      q.Admit(name.size() + 1, sizeof(char16_t));
      const NameId id{static_cast<std::uint32_t>(tree.names.size())};
      tree.names.push_back(name);
      q.Admit(tree.names.back().capacity() - name.size(), sizeof(char16_t));
      binding.name = id;
      binding.evidence = source.evidence;
      binding.kind = BindingKind::kCapture;
      tree.captures.push_back({target.child, target.binding.target});
      p.bindings.push_back(target.binding);
    }
    tree.capture_requirements.clear();
    AvoidCaptureShadowing(tree, q);
    const auto& function = p.initializer_family.members[0].function;
    const auto* phase = function.Phase();
    if (module_enclosure && !tree.modules.empty()) {
      q.Require(
          module_enclosure->Identity() == tree.identity &&
              module_enclosure->Context().record() == function.Record(),
          Error::kScope);
      if (phase) {
        const auto* aliases = phase->Phases().Modules();
        q.Require(aliases && aliases->owner == module_enclosure->Owner(), Error::kScope);
        q.Step(q.Take<std::uint64_t>(
            VerifyModuleAliasTree(*aliases, p.evaluation, tree, q.left), Error::kScope));
      } else {
        const auto& member = function.Normal();
        auto aliases = q.Take<ModuleAliases>(
            BindModuleAliases(f, h, i, member.input, member.values,
                              module_enclosure->Context(),
                              module_enclosure->Owner(), {}, q.left),
            Error::kScope);
        q.Admit(aliases.allocated_bytes);
        q.Step(aliases.work);
        q.Require(aliases.evaluations.size() == p.evaluation.modules.size() &&
                      aliases.aliases.size() == tree.modules.size(),
                  Error::kScope);
        for (std::size_t n = 0; n < aliases.evaluations.size(); ++n) {
          q.Step();
          auto& old = p.evaluation.modules[n];
          const auto& actual = aliases.evaluations[n];
          q.Require(old.pair == actual.pair && old.read == actual.read &&
                        old.target.symbol == actual.target.symbol,
                    Error::kScope);
          old.target = actual.target;
        }
        for (auto& alias : tree.modules) {
          q.Step();
          alias.target.owner = module_enclosure->Owner();
        }
        q.Step(q.Take<std::uint64_t>(
            VerifyModuleAliasTree(aliases, p.evaluation, tree, q.left),
            Error::kScope));
      }
    }

    q.Require(
        p.members.layout.class_self &&
            layout.operation == p.initialization.Evidence().call.creation &&
            layout.identity == creator.Identity(),
        Error::kOccurrence);
    // The existing structure traversal checks visibility and shadowing at the
    // real ClassExpr, in one pass, including declarations that are still TDZ.
    ClassTreeInitialization initialization{
        {},
        p.scope.Evidence().binding,
        {},
        {},
        p.scope.Evidence().initializer_exception,
        p.members.layout.class_self->first_owner,
        p.members.layout.class_self->owner_end,
        {}};
    q.Reserve(initialization.ports, p.scope.Evidence().ports.size());
    initialization.ports.insert(initialization.ports.end(),
                                p.scope.Evidence().ports.begin(),
                                p.scope.Evidence().ports.end());
    q.Reserve(initialization.cleanup, p.scope.Evidence().cleanup.size());
    initialization.cleanup.insert(initialization.cleanup.end(),
                                  p.scope.Evidence().cleanup.begin(),
                                  p.scope.Evidence().cleanup.end());
    q.Reserve(initialization.outer, p.bindings.size());
    for (const auto& binding : p.bindings)
      initialization.outer.push_back(binding.target);
    layout.class_self.emplace(std::move(initialization));
    const auto verified = q.Take<ClassSelfInitializationCost>(
        VerifyClassSelfEnclosure(f, h, i, l, roles, classes, creator, p, layout,
                                 syntax_owner, parent, storage, q.left),
        Error::kCorrespondence);
    q.Account(verified);
    result.bound_outer = static_cast<std::uint32_t>(p.bindings.size());
    tree.class_scope = q.Take<std::shared_ptr<const ClassInnerScopeProof>>(
        ClassInnerScopeProof::Build(input, p.initialization.Evidence(), q.left),
        Error::kCorrespondence);
    q.Account(tree.class_scope->Cost());
    layout.class_self->certificate = tree.class_scope;
    // Do not equate a native class's whole-expression Commit with the raw
    // self-store / initializer Before / initializer Commit / public-store
    // ports. The common initializer semantics now verifies the sealed inner
    // scope; creator recovery must still match the distinct publication ports.
    q.failure.projection =
        ClassSelfInitializationFailure::Projection::kClassInitializationPorts;
    q.failure.location = OperationLocation(
        creator.Graph(), p.initialization.Evidence().call.call,
        creator.Method());
    const auto& graph = function.Graph();
    auto constants = q.Take<TreeConstants>(
        ResolveTreeConstants(f, h, i, p.context.Target(), graph, q.left),
        Error::kCorrespondence);
    q.Admit(constants.allocated_bytes);
    q.Step(constants.work);
    if (!p.nested.creators.empty() && p.nested.creators.front().Key() == std::pair{0U, 0U}) {
      for (const auto& task : p.nested.creators.front().Plan().tasks) {
        q.Step();
        q.Require(task.operation.value < constants.operations.size(), Error::kOccurrence);
        constants.operations[task.operation.value] = task.tree;
      }
    }
    std::optional<ControlPlan> control;
    std::optional<ExceptionTreeInput> exceptions;
    if (phase) {
      exceptions.emplace(phase->Phases().TreeInput(phase->Body()));
      if (const auto* aliases = phase->Phases().Modules()) {
        for (const auto& store : aliases->writes) {
          q.Step();
          q.Require(store.operation.value < constants.operations.size(), Error::kCorrespondence);
          constants.operations[store.operation.value] = store.binding;
        }
      }
    } else {
      control.emplace(q.Take<ControlPlan>(BuildControlPlan(graph, q.left), Error::kCorrespondence));
      q.Admit(control->allocated_bytes);
      q.Step(control->work);
    }
    auto names = constants.View();
    names.name_count = tree.names.size();
    names.text_count = tree.texts.size();
    names.ark_recompile = IsModuleFamilyDestination(FamilyReadInput(globals).destination);
    const auto verify = [&](const FunctionTree& syntax) {
      return q.Take<TreeSemantics>(
          exceptions ? VerifyExceptionTreeSemantics(graph, *exceptions, p.evaluation, syntax, names, q.left)
                     : VerifyTreeSemantics(graph, *control, p.evaluation, syntax, names, q.left),
          Error::kCorrespondence);
    };
    auto semantics = verify(tree);
    q.Admit(semantics.allocated_bytes);
    q.Step(semantics.work);
    std::optional<DescendantClasses> nested;
    if (member_start || p.InitializerOwners() > count) {
      auto placed = PlaceClassSelfFamilies(p, families, syntax_owner, member_start, q);
      if (p.InitializerOwners() > count) nested.emplace(std::move(placed));
    }
    if (p.InitializerOwners() == 1) {
      p.flow.emplace(std::move(semantics.flow));
    } else {
      // Only syntax-owner IDs move. Keep the original work graphs, capture
      // witnesses and module parent at the verified initialization occurrence.
      const ClassInitializerFamilyRoot root{*tree.class_scope, creator, p.context, layout.name};
      const auto record = p.initializer_family.members.front().function.Record();
      auto built = BuildClassInitializerFamilyTrees(f, h, i, p.initializer_family,
          FamilyMember{std::move(tree), std::move(semantics.flow), {}, {}, {}, record}, root,
          q.left, module_enclosure ? &module_enclosure->Context() : nullptr,
          module_enclosure ? module_enclosure->Owner() : ModuleOwnerId{}, l, globals,
          nested ? &*nested : nullptr);
      q.failure.projection = ClassSelfInitializationFailure::Projection::kInitializerFamily;
      if (const auto* refused = std::get_if<FamilyTreeFailure>(&built)) {
        q.failure.location = {};
        q.failure.location.method = refused->method;
      }
      p.family.emplace(q.Take<ConstructedFamily>(std::move(built), Error::kCorrespondence));
      q.Admit(p.family->allocated_bytes); q.Step(p.family->work);
      q.Require(p.family->OwnerCount() == p.InitializerOwners(), Error::kScope);
      if (nested) {
        auto& member = p.family->members[p.family->root.value];
        auto verified = verify(member.tree);
        q.Admit(verified.allocated_bytes);
        q.Step(verified.work);
        member.flow = std::move(verified.flow);
      }
    }
    result.recovery->projection =
        ClassSelfInitializationFailure::Projection::kClassInitializationPorts;
    result.recovery->location = OperationLocation(
        creator.Graph(), p.initialization.Evidence().call.call,
        creator.Method());
    p.enclosure_cost = q.Cost();
    return result;
  } catch (const ClassSelfInitializationFailure& e) {
    result.recovery = e;
    if (e.kind != Error::kResourceLimit && e.kind != Error::kWorkLimit) {
      result.recovery->kind = Error::kRecoveryGate;
      result.recovery->projection = e.projection.value_or(
          e.kind == Error::kName
              ? ClassSelfInitializationFailure::Projection::kNameResolution
              : ClassSelfInitializationFailure::Projection::kCaptureEnclosure);
    }
  } catch (const std::bad_alloc&) {
    result.recovery = q.failure;
    result.recovery->kind = Error::kResourceLimit;
  } catch (const std::length_error&) {
    result.recovery = q.failure;
    result.recovery->kind = Error::kResourceLimit;
  }
  p.enclosure_cost = q.Cost();
  return result;
}
}  // namespace abcd::source

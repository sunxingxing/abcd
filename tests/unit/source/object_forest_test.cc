#include <filesystem>
#include <iostream>
#include <source_location>

#include "../../../src/source/expression_forest.h"
#include "../../../src/source/family_file.h"
#include "../../../src/source/object_member_placements.h"
#include "../../../src/source/object_installation_ports.h"
#include "../../../src/source/object_property_constants.h"
#include "../../../src/source/runtime_name.h"
#include "../../../src/source/syntax_resolution.h"
#include "analysis/ssa_fixture.h"
using namespace abcd;
using namespace abcd::source;
namespace {
template <class T, class... U>
T Take(std::variant<U...> value,
       std::source_location at = std::source_location::current()) {
  if (auto* result = std::get_if<T>(&value)) return std::move(*result);
  std::cerr << "object forest variant at " << at.line() << '\n';
  std::abort();
}
void Run(const std::filesystem::path& path,
         std::optional<unsigned> scale = {}) {
  auto file =
      Take<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = Take<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = Take<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index =
      Take<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto lookup =
      Take<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = Take<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(*file, header, index, lookup));
  const auto functions = Take<analysis::FunctionCreationSites>(
      analysis::FunctionCreationSites::Build(*file, header, index, lookup));
  auto identity = MakeRouteInputIdentity(hash, header);
  identity.contract = kSourceContract;
  unsigned roots = 0;
  for (std::size_t i = 0; i < index.methods.size(); ++i) {
    const auto name = RuntimeName(index.methods[i]);
    if (scale ? name != "scale" : (name != "create" && name != "replace"))
      continue;
    ++roots;
    const auto occurrences = functions.Find(index.methods[i].offset);
    test::Check(occurrences.count == 1);
    FunctionContext context{Take<CreationTreeContext>(
        CreationTreeContext::Resolve(*file, header, index, lookup, roles,
                                     functions, occurrences.first, identity))};
    auto family = Take<FileFamily>(ReadFunctionFamily(
        *file, header, index, lookup, roles, functions,
        {static_cast<std::uint32_t>(i)}, identity, {}, nullptr, &context));
    const auto& member = family.members.front();
    const auto& parent = member.function.Normal();
    const auto& graph = parent.values.graph;
    const auto& plan = *member.object_descriptors;
    auto syntax = Take<ResolvedSyntax>(ResolveFunctionSyntax(
        *file, header, index, context, parent.body, graph, {}, {}, {},
        parent.values.cells ? &*parent.values.cells : nullptr,
        parent.values.environments ? &*parent.values.environments : nullptr,
        &plan));
    auto evaluation = Take<EvaluationPlan>(
        BuildEvaluationPlan(graph, {}, IncomingCells::kReject, member.children,
                            {}, {}, {}, analysis::ClosureWrites::kLanguage, {},
                            {}, {}, nullptr, {}, {}, nullptr, {}, plan.sites));
    auto constants = syntax.View();
    const auto build = [&](ExpressionConstants input) {
      return BuildExpressionForest(
          graph, evaluation, context.Frame().parameters, {}, input, {}, {},
          RecoveryMode::kCompleteOnly, syntax.syntax.names, {}, {},
          context.Callable());
    };
    auto forest = Take<ExpressionForest>(build(constants));
    test::Check(plan.buffers.size() == 1);
    const auto allocation = plan.buffers.front().allocation;
    test::Check(forest.operations[allocation.value].has_value());
    const auto& node =
        forest.expressions[forest.operations[allocation.value]->value];
    const auto& object = std::get<ObjectExpr>(node.expression);
    test::Check(object.properties.count == (scale ? 2U * *scale : 5U));
    if (scale)
      std::cout << "scale=" << *scale << " work=" << forest.work << '\n';
    if (!scale) {
      const std::array<std::u16string_view, 5> create_keys{
          u"head", u"value", u"readonly", u"tail", u"value"};
      const std::array<std::u16string_view, 5> replace_keys{
          u"head", u"value", u"tail", u"readonly", u"value"};
      const std::array create_kinds{
          ObjectPropertyKind::kData, ObjectPropertyKind::kGetter,
          ObjectPropertyKind::kGetter, ObjectPropertyKind::kData,
          ObjectPropertyKind::kSetter};
      const std::array replace_kinds{
          ObjectPropertyKind::kData, ObjectPropertyKind::kSetter,
          ObjectPropertyKind::kData, ObjectPropertyKind::kGetter,
          ObjectPropertyKind::kGetter};
      for (std::size_t p = 0; p < 5; ++p) {
        const auto& property = forest.properties[object.properties.first + p];
        test::Check(property.key &&
                    syntax.syntax.names[property.key->value] ==
                        (name == "create" ? create_keys[p] : replace_keys[p]));
        test::Check(property.kind ==
                    (name == "create" ? create_kinds[p] : replace_kinds[p]));
      }
    }
    std::size_t functions_seen = 0;
    for (std::size_t p = object.properties.first;
         p < object.properties.first + object.properties.count; ++p) {
      const auto& property = forest.properties[p];
      if (property.kind == ObjectPropertyKind::kData) continue;
      ++functions_seen;
      const auto& created = std::get<FunctionExpr>(
          forest.expressions[property.value.value].expression);
      const auto found = std::find_if(
          member.children.begin(), member.children.end(),
          [&](const auto& child) { return child.child == created.child; });
      test::Check(found != member.children.end() &&
                  created.captures.count == found->captures.size());
      test::Check(forest.operations[found->creation.value] == property.value);
      for (std::size_t c = 0; c < found->captures.size(); ++c)
        test::Check(forest.closure_captures[created.captures.first + c] ==
                    forest.bindings.cells[found->captures[c].value]);
    }
    test::Check(functions_seen == (scale ? 2U * *scale : 3U));
    FunctionTree tree;
    tree.owner = {};
    tree.expressions = forest.expressions;
    tree.properties = forest.properties;
    tree.closure_captures = forest.closure_captures;
    tree.names = syntax.syntax.names;
    const auto placements = [&](const FunctionTree& input,
                                analysis::SemanticBudget limit = {}) {
      TreeFlow flow;
      flow.expressions = forest.operations;
      for (const auto& site : plan.sites)
        for (const auto& method : site.Methods())
          if (method.operation)
            flow.expressions[method.operation->value].reset();
      flow.initializers.resize(graph.ops.size());
      flow.defined_properties.resize(input.properties.size());
      for (auto cell : forest.bindings.cells) flow.cells.push_back(cell);
      std::vector<std::uint8_t> allocations;
      TreeCheckBudget budget(limit);
      const auto count = IndexObjectMemberPlacements(graph, evaluation, input,
                                                     flow, allocations, budget);
      test::Check(count == input.properties.size() &&
                  allocations[allocation.value]);
      for (const auto& site : plan.sites) {
        test::Check(flow.initializers[site.definition.value].has_value());
        for (const auto& method : site.Methods())
          if (method.operation)
            test::Check(flow.expressions[method.operation->value] ==
                        forest.operations[method.operation->value]);
      }
      const auto port_work = budget.Work();
      const auto ports = IndexObjectInstallationPorts(graph, evaluation, input, flow, budget);
      if (scale && limit.work == analysis::SemanticBudget{}.work)
        std::cout << "installation_work=" << budget.Work() - port_work << '\n';
      test::Check(ports.installations.size() == plan.sites.size());
      test::Check(ports.properties.size() == functions_seen);
      for (std::size_t i = 0; i < ports.installations.size(); ++i) {
        const auto& port = ports.installations[i];
        test::Check(port.definition == plan.sites[i].definition && port.allocation == allocation);
        unsigned expected = 0;
        for (const auto& member : plan.sites[i].Methods()) expected += member.operation.has_value();
        test::Check(port.count == expected && port.count > 0);
        for (std::uint32_t j = 1; j < port.count; ++j)
          test::Check(ports.properties[port.first + j - 1] < ports.properties[port.first + j]);
      }
      if (!scale && limit.work == analysis::SemanticBudget{}.work) {
        auto absent = flow;
        std::optional<analysis::OpId> method;
        for (const auto& member : plan.sites.front().Methods()) if (member.operation) method = member.operation;
        test::Check(method.has_value());
        absent.expressions[method->value].reset();
        TreeCheckBudget mutation_budget({});
        bool rejected = false;
        try { (void)IndexObjectInstallationPorts(graph, evaluation, input, absent, mutation_budget); }
        catch (TreeSemanticError) { rejected = true; }
        test::Check(rejected);
      }
      if (scale == 200 && limit.work == analysis::SemanticBudget{}.work) {
        const auto paired = std::find_if(ports.installations.begin(), ports.installations.end(),
            [](const auto& port) { return port.count > 1; });
        test::Check(paired != ports.installations.end());
        const auto second = ports.properties[paired->first + 1].value;
        test::Check(second + 1 < input.properties.size());
        auto interleaved = input;
        std::swap(interleaved.properties[second], interleaved.properties[second + 1]);
        TreeCheckBudget interleaved_budget({});
        const auto actual = IndexObjectInstallationPorts(graph, evaluation, interleaved, flow, interleaved_budget);
        const auto index = static_cast<std::size_t>(paired - ports.installations.begin());
        const auto& retained = actual.installations[index];
        test::Check(actual.properties[retained.first + 1].value > actual.properties[retained.first].value + 1);
      }
      const auto placement_work = budget.Work();
      VerifyObjectPropertyConstants(graph, evaluation, input, flow, constants, budget);
      if (scale && limit.work == analysis::SemanticBudget{}.work)
        std::cout << "constant_work=" << budget.Work() - placement_work << '\n';
      return analysis::SemanticBudget{budget.Bytes(), budget.Work()};
    };
    const auto checked = placements(tree);
    placements(tree, checked);
    const auto refused = [&](const FunctionTree& input,
                             analysis::SemanticBudget limit = {}) {
      try {
        placements(input, limit);
        return false;
      } catch (TreeSemanticError) {
        return true;
      } catch (TreeFlowError) {
        return true;
      } catch (TreeStructureError) {
        return true;
      }
    };
    auto short_work = checked;
    --short_work.work;
    test::Check(refused(tree, short_work));
    auto short_bytes = checked;
    --short_bytes.bytes;
    test::Check(refused(tree, short_bytes));
    if (scale) std::cout << "placement_work=" << checked.work << '\n';
    const auto getter = std::find_if(
        tree.properties.begin(), tree.properties.end(),
        [](const auto& p) { return p.kind == ObjectPropertyKind::kGetter; });
    const auto getter_index =
        static_cast<std::size_t>(getter - tree.properties.begin());
    auto damaged = tree;
    damaged.properties[getter_index].kind = ObjectPropertyKind::kSetter;
    test::Check(refused(damaged));
    damaged = tree;
    std::get<FunctionExpr>(damaged.expressions[getter->value.value].expression)
        .child = tree.owner;
    test::Check(refused(damaged));
    damaged = tree;
    damaged.expressions[getter->value.value].origin =
        tree.expressions[forest.operations[allocation.value]->value].origin;
    test::Check(refused(damaged));
    if (!tree.closure_captures.empty()) {
      damaged = tree;
      damaged.closure_captures.front() = SymbolId{UINT32_MAX};
      test::Check(refused(damaged));
    }
    damaged = tree;
    damaged.properties.front().key = NameId{UINT32_MAX};
    test::Check(refused(damaged));
    damaged = tree;
    damaged.properties.front().value = tree.properties.back().value;
    test::Check(refused(damaged));
    damaged = tree;
    damaged.names[getter->key->value] += u"changed";
    test::Check(refused(damaged));
    if (!scale) {
      damaged = tree;
      const auto value = damaged.properties.front().value;
      damaged.expressions[value.value].expression = TreeLiteral{NumberLiteral{0}};
      test::Check(refused(damaged));
    }
    if (!scale && name == "create") {
      // A different cross-key order is valid when descriptor replay proves it.
      auto alternate = plan;
      std::swap(alternate.property_order.events[3], alternate.property_order.events[4]);
      damaged = tree;
      std::swap(damaged.properties[object.properties.first + 3],
                damaged.properties[object.properties.first + 4]);
      constants.object_descriptors = &alternate;
      placements(damaged);
      constants.object_descriptors = &plan;
      test::Check(refused(damaged)); // The declared correspondence must match.
    }
    auto missing = constants;
    missing.object_descriptors = nullptr;
    test::Check(std::holds_alternative<ExpressionFailure>(build(missing)));
    auto keys = syntax.object_keys;
    keys[0] = keys[1];
    auto wrong = constants;
    wrong.object_keys = keys;
    test::Check(std::holds_alternative<ExpressionFailure>(build(wrong)));
    auto changed = plan;
    std::swap(changed.property_order.events[0],
              changed.property_order.events[1]);
    wrong = constants;
    wrong.object_descriptors = &changed;
    test::Check(std::holds_alternative<ExpressionFailure>(build(wrong)));
  }
  test::Check(roots == (scale ? 1U : 2U));
}
}  // namespace
int main(int argc, char** argv) {
  test::Check(argc == 2 || argc == 3);
  if (argc == 3) {
    Run(argv[1], static_cast<unsigned>(std::stoul(argv[2])));
    return 0;
  }
  Run(std::filesystem::path(argv[1]) / "default.abc");
  Run(std::filesystem::path(argv[1]) / "O0.abc");
}

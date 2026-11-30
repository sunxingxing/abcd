#include "../../../src/source/record_close_frames.h"
#include "../../../src/source/close_frame_receivers.h"
#include "../../../src/source/record_positions.h"
#include "../../../src/source/original_flow.h"
#include "abcd/source/exception_region_failure.h"
#include "analysis/ssa_fixture.h"

using namespace abcd;
using namespace abcd::source;
using test::Check;

namespace {
struct Family {
  std::vector<FunctionTree> trees;
  std::vector<RecordPositionOwner> owners;
  OriginalFlow reader;
  std::shared_ptr<analysis::ValueEnvironments> layout;

  explicit Family(std::size_t siblings) : trees(siblings + 4) {
    // The selected method uses a creator cell. A sibling and its escaping
    // child both bind the same cell, under different source symbol IDs.
    for (std::uint32_t i = 0; i < trees.size(); ++i) {
      trees[i].owner = {i};
      trees[i].symbols.resize(2);
      owners.push_back({&trees[i], nullptr});
    }
    auto selection = std::make_shared<CloseFrameSelection>();
    selection->reads.push_back({{3}, {{0}, {0}}, analysis::SpecialValue::kUndefined});
    selection->returns.push_back({5});
    trees[1].close_frame_selection = std::move(selection);
    trees[1].conditional_binding_join = std::make_shared<ConditionalFrameBinding>();
    trees[2].captures.push_back({{1}, {{0}, {0}}});
    trees[3].captures.push_back({{1}, {{2}, {1}}});
    trees.back().names = {u"$frameClosed", u"$frameClosed$", u"$closeValue"};
    reader.cells.emplace();
    reader.cells->bindings.push_back({{analysis::CapturedDepth{0}, {0}}, {1}, {}});
    reader.operations.resize(1);
    layout = std::make_shared<analysis::ValueEnvironments>(analysis::ValueEnvironments{
      {}, {}, {std::get<analysis::EnvironmentIndex>(analysis::EnvironmentIndex::Build({}))}});
    layout->flow.bindings.push_back({0, {analysis::CapturedDepth{0}, {0}}});
    reader.environments = layout;
    owners[2].original = owners[3].original = &reader;
  }
  std::optional<RecordCloseFrames> Prove() const {
    const HostRealmBinding realm{u"$closeValue$"};
    GlobalScope scope{};
    scope.realm_binding = &realm;
    TreeCheckBudget budget({});
    return RecordCloseFrames::Prove(owners, scope, budget);
  }
};
// Both arms supply a copy to a phi. Only the store/load before the transition
// differs in the negative case. The same dominating fresh load still executes.
void ReceiverCopies() {
  using namespace analysis;
  ExceptionFlow flow;
  flow.nodes.resize(12);
  const auto connect = [&](unsigned from, unsigned to) {
    auto& node = flow.nodes[from];
    node.successors[node.successor_count++] = {{to}, ExceptionArcKind::kNormal};
  };
  connect(0, 1); connect(1, 2); connect(2, 3); connect(3, 4); connect(4, 5);
  connect(5, 6); connect(5, 8); connect(6, 7); connect(8, 9);
  connect(7, 10); connect(9, 10); connect(10, 11);
  flow.nodes[2].successors[0].kind = ExceptionArcKind::kException;
  const EnvironmentFrameEdge transition{{2}, 0, ExceptionArcKind::kException};
  ValueProgram graph;
  graph.phases.resize(flow.nodes.size());
  for (unsigned i = 0; i < graph.phases.size(); ++i) graph.phases[i].input = {i};
  const auto operation = [&](ValueOperation syntax, unsigned before, unsigned commit) {
    const OpId id{static_cast<unsigned>(graph.ops.size())};
    const ValueId value{static_cast<unsigned>(graph.values.size())};
    auto& op = graph.ops.emplace_back();
    op.operation = syntax; op.block = {before}; op.result = value;
    graph.values.push_back({OpResult{id, WorkBlockId{commit}}, ValueKinds::Language()});
    return value;
  };
  const auto old = operation(ValueLexicalLoad{}, 0, 1);
  const auto fresh = operation(ValueLexicalLoad{}, 3, 4);
  const auto copy = [&](unsigned before, unsigned commit) {
    const auto result = operation(ValueCopy{}, before, commit);
    const auto id = std::get<OpResult>(graph.values[result.value].origin).op;
    graph.ops[id.value].first_use = {static_cast<unsigned>(graph.uses.size())};
    graph.ops[id.value].use_count = 1;
    graph.uses.push_back({id, OperandRole::kInput, ReadPurpose::kOperand, fresh});
    return result;
  };
  const auto left = copy(6, 7), right = copy(8, 9);
  const ValueId phi{static_cast<unsigned>(graph.values.size())};
  graph.values.push_back({PhiDefinition{{10}}, ValueKinds::Language()});
  const auto arm = [&](unsigned from, ValueId value) {
    const EdgeId edge{static_cast<unsigned>(graph.edges.size())};
    graph.edges.push_back({{from}, {10}});
    graph.uses.push_back({phi, OperandRole::kInput, ReadPurpose::kOperand, value, IncomingKey{edge}});
  };
  arm(7, left); arm(9, right);
  std::vector<CloseFramePhase> phases(flow.nodes.size());
  phases[3].transition_target = phases[3].selected_read = true;
  CloseReceiverUse use{{11}, phi};
  const auto prove = [&] {
    TreeCheckBudget budget({});
    return VerifyCloseReceivers(flow, graph, phases, {&transition, 1}, {&use, 1}, budget);
  };
  Check(prove());
  graph.uses[1].operand = old;
  Check(!prove());
  graph.uses[1].operand = fresh;
  phases[3].selected_read = false;
  Check(!prove());
  phases[3].selected_read = true;
  Check(prove());
  // The comparison's nominal exceptional arc would bypass both copies.
  // Neither receiver dominance nor selection may follow a proved dead edge.
  const auto ordinal = flow.nodes[3].successor_count;
  connect(3, 11);
  flow.nodes[3].successors[ordinal].kind = ExceptionArcKind::kException;
  Check(!prove());
  phases[3].inactive_edges |= 1U << ordinal;
  Check(prove());
  flow.nodes[3].successors[ordinal].target = {10};
  const EdgeId inactive{static_cast<unsigned>(graph.edges.size())};
  graph.edges.push_back({{3}, {10}, FlowEdgeKind::kException, ordinal});
  graph.uses.push_back({phi, OperandRole::kInput, ReadPurpose::kOperand, old, IncomingKey{inactive}});
  Check(prove()); // A dead phi input still names a reachable Before phase.
  phases[3].inactive_edges = 0;
  Check(!prove());
}
}  // namespace

int main() {
  ReceiverCopies();
  for (const auto size : {0, 200, 201, 400, 800}) {
    Family family(size);
    const auto proof = family.Prove();
    Check(proof.has_value());
    Check(proof->Find(family.trees[1]) == family.trees[1].close_frame_selection.get());
    Check(proof->Marker() == "$frameClosed$$" && proof->Payload() == "$closeValue$$");
    FunctionTree elsewhere{};
    elsewhere.owner = family.trees[1].owner;
    Check(!proof->Find(elsewhere));
    TreeCheckBudget budget({});
    PrintedFunction fragment{};
    Check(!proof->AllEmitted({&fragment, 1}, budget));
    auto& method = fragment.class_members.emplace_back();
    method.owner = family.trees[1].owner; method.method = family.trees[1].method;
    method.identity = family.trees[1].identity;
    method.value_revision = family.trees[1].value_revision; method.cfg_revision = family.trees[1].cfg_revision;
    method.bytes = 1;
    Check(proof->AllEmitted({&fragment, 1}, budget));
    method.incomplete = true;
    Check(!proof->AllEmitted({&fragment, 1}, budget));

    // The immediate sibling only forwards the cell. Its child's store alone
    // must invalidate the closure proof, even if that child escapes.
    auto forwarding = family.reader;
    forwarding.operations[0].normal = analysis::LanguageEffect::kLexicalRead;
    family.owners[2].original = &forwarding;
    family.reader.operations[0].normal = analysis::LanguageEffect::kLexicalWrite;
    Check(!family.Prove());
    family.trees[2].captures[0].target.symbol = {1};
    Check(family.Prove().has_value()); // Same slot ordinal in an unrelated captured binding.
    family.trees[2].captures[0].target.symbol = {0};
    family.reader.operations[0].normal = analysis::LanguageEffect::kLexicalRead;
    family.owners[3].original = nullptr;
    Check(!family.Prove()); // Missing evidence for the transitive alias alone.
    family.owners[3].original = &family.reader;
    family.trees[1].close_frame_selection.reset();
    Check(!family.Prove());
  }
}

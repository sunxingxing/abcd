#include "../../../src/source/environment_renewal_binding.h"
#include "../../../src/source/original_flow.h"
#include "../../../src/source/phased_body.h"

#include <filesystem>
#include <iostream>
#include <string_view>
#include <type_traits>

#include "abcd/abc/call_type.h"
#include "abcd/corpus/abc_file.h"
#include "analysis/ssa_fixture.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
using namespace abcd::source;

// A sealed owner can be moved into its immutable heap allocation. A borrowed
// owner cannot be copied into mutable storage with the seal still attached.
static_assert(!std::is_copy_constructible_v<EnvironmentRenewalEvidence>);
static_assert(!std::is_copy_assignable_v<EnvironmentRenewalEvidence>);
static_assert(std::is_move_constructible_v<EnvironmentRenewalEvidence>);
static_assert(std::is_move_assignable_v<EnvironmentRenewalEvidence>);

void Run(const std::filesystem::path& path, std::optional<abc::EntityOffset> selected) {
  const auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  // The optional single-method corpus diagnostic uses abc_structure's
  // separate index allowance. Every method still uses the standard grant.
  constexpr abc::MetadataBudget kCorpusIndex{256 * 1024 * 1024};
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(
      *file, header, selected ? kCorpusIndex : abc::MetadataBudget{}));
  bool covered = false;
  for (std::uint32_t i = 0; i < index.methods.size(); ++i) {
    const auto& method = index.methods[i];
    if (!method.code || (selected && method.offset != *selected)) continue;
    const auto body = std::get<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method.code));
    if (body.tries.empty()) continue;
    test::Check(!covered);
    covered = true;
    const auto flags = std::get<abc::CallType>(abc::ReadCallType(*file, header, index, method.annotations));
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(
        method.code->registers, method.code->arguments, abc::DecodeCallFlags(flags.value)));
    // These bodies need no inherited module facts; the entry-shaped owner
    // isolates working preparation from actual file/creation publication.
    const FunctionContext context(EntryTreeContext(MakeRouteInputIdentity(hash, header), {i}, method.offset, frame));
    const auto default_route = PhasedBody::Build(context, body, {}, nullptr,
        CapturedValues::kLanguage, ClosureWrites::kLanguage);
    const auto* refusal = std::get_if<PhasedFlowFailure>(&default_route);
    test::Check(refusal && refusal->renewal && refusal->renewal->kind == EnvironmentRenewalError::kSourceScope);
    auto prepared = PhasedBody::Build(context, body, {}, nullptr,
        CapturedValues::kLanguage, ClosureWrites::kLanguage, {}, {}, {}, {}, nullptr, {},
        nullptr, 0, 0, EnvironmentCarryMode::kTopologyOnly);
    if (!std::holds_alternative<PhasedBody>(prepared))
      std::cerr << path << " method " << method.offset.value << " phase preparation alternative " << prepared.index() << '\n';
    auto phases = std::get<PhasedBody>(std::move(prepared));
    const auto& graph = phases.Graph();
    const auto input = phases.TreeInput(body).input;
    const auto& owner = graph.environment_renewal;
    test::Check(owner && owner == input.environments.renewal &&
        owner->flow.get() == &input.flow && owner->ssa.get() == &input.ssa &&
        owner->CarriedTopology() && !owner->proof.carries.empty());
    test::Check(phases.CellEnvironments());
    test::Check(std::holds_alternative<std::uint64_t>(
        VerifyPhasedValueEnvironments(graph, *phases.CellEnvironments())));
    for (const auto& transfer : owner->proof.transfers) {
      test::Check(transfer.old_token != transfer.new_token);
      const auto working = [&](ExceptionNodeId raw) {
        const auto instruction = input.flow.nodes[raw.value].instruction;
        const auto op = graph.input.sites[instruction.value];
        test::Check(op.has_value());
        const auto& site = graph.ops[op->value];
        const auto& origin = graph.origins[site.origin.value];
        test::Check(site.life == ValueLife::kLive && origin.site.value == instruction.value &&
            origin.pc == input.flow.instructions[instruction.value].pc);
        return *op;
      };
      const auto load = working(transfer.read);
      const auto store = working(transfer.store);
      const auto& read = graph.ops[load.value];
      const auto& write = graph.ops[store.value];
      const auto saved = graph.input.values[transfer.saved.value];
      test::Check(std::holds_alternative<ValueLexicalLoad>(read.operation) &&
          std::holds_alternative<ValueLexicalStore>(write.operation) && read.result &&
          write.use_count == 1);
      const auto* stored = std::get_if<ValueId>(&graph.uses[write.first_use.value].operand);
      test::Check(stored && *stored == saved);
      if (selected) {
        const auto pc = [&](ExceptionNodeId node) {
          return input.flow.instructions[input.flow.nodes[node.value].instruction.value].pc.value;
        };
        std::cout << "slot " << transfer.old_slot << " PC " << pc(transfer.read)
                  << " -> " << pc(transfer.store) << " saves raw SSA " << transfer.saved.value << '\n';
      }
    }

    // The same cache cannot bless a changed working store.
    auto changed = graph;
    const auto restore = input.flow.nodes[owner->proof.transfers.front().store.value].instruction;
    const auto restore_op = *changed.input.sites[restore.value];
    ++std::get<ValueLexicalStore>(changed.ops[restore_op.value].operation).address.slot.value;
    test::Check(std::holds_alternative<ValueEnvironmentError>(BuildPhasedValueEnvironments(changed)));

    EnvironmentFlow projection{std::get<EnvironmentIndex>(EnvironmentIndex::Build(owner->proof.definitions))};
    projection.before = input.environments.before;
    projection.allocations = input.environments.allocations;
    projection.bindings = input.environments.bindings;
    const auto compared = std::get<std::uint64_t>(VerifyRenewedEnvironmentFlow(*owner, projection));
    const auto replay_work = std::get<std::uint64_t>(VerifyEnvironmentRenewal(input.flow, input.ssa, owner->proof));
    EnvironmentRenewalEvidence unsealed(owner->flow, owner->ssa, owner->proof);
    test::Check(std::get<EnvironmentRenewalFailure>(VerifyRenewedEnvironmentFlow(unsealed, projection)).kind ==
        EnvironmentRenewalError::kSourceScope);
    test::Check(compared < replay_work);
    test::Check(std::get<EnvironmentRenewalFailure>(
        VerifyRenewedEnvironmentFlow(*owner, projection, {64 * 1024 * 1024, compared - 1})).kind ==
        EnvironmentRenewalError::kWorkLimit);
    ++projection.bindings.front().binding.slot.value;
    test::Check(std::get<EnvironmentRenewalFailure>(VerifyRenewedEnvironmentFlow(*owner, projection)).kind ==
        EnvironmentRenewalError::kSlotMap);
    --projection.bindings.front().binding.slot.value;

    TreeCheckBudget early({});
    VerifyRenewalTopologyInput(graph, early);

    // A new owner assembled from the public raw facts has to replay them,
    // even when it shares the real flow and SSA objects with the sealed owner.
    ++unsealed.proof.transfers.front().saved.value;
    test::Check(std::get<EnvironmentRenewalFailure>(VerifyRenewedEnvironmentFlow(unsealed, projection)).kind ==
        EnvironmentRenewalError::kCopyValue);
    changed.environment_renewal = std::make_shared<const EnvironmentRenewalEvidence>(std::move(unsealed));
    changed.ops[restore_op.value].operation = graph.ops[restore_op.value].operation;
    test::Check(!changed.environment_renewal->CarriedTopology());
    test::Check(std::get<ValueEnvironmentError>(BuildPhasedValueEnvironments(changed)) ==
        ValueEnvironmentError::kState);
    TreeCheckBudget copied({});
    try {
      VerifyRenewalTopologyInput(changed, copied);
      test::Check(false);
    } catch (TreeStructureError error) {
      test::Check(error == TreeStructureError::kOwnership);
    }

    OriginalFlow original;
    original.environment_renewal = owner;
    TreeCheckBudget publication({});
    try {
      VerifyRenewalBindings(FunctionTree{}, original, publication);
      test::Check(false);
    } catch (TreeStructureError error) {
      test::Check(error == TreeStructureError::kOwnership);
    }
    std::cout << path.filename() << " method " << method.offset.value << " retains "
              << owner->proof.transfers.size() << " raw transfers and "
              << owner->proof.restore_frontiers.size() << " restore frontiers; raw verification work "
              << replay_work << " -> " << compared << '\n';
  }
  test::Check(covered);
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 3) {
    Run(argv[1], abcd::abc::EntityOffset{static_cast<std::uint32_t>(std::stoul(argv[2]))});
    return 0;
  }
  test::Check(argc == 2);
  for (const auto* name : {"writable-capture-O0.abc", "writable-capture-O2.abc",
                           "writable-update-O0.abc", "writable-update-O2.abc"})
    Run(std::filesystem::path(argv[1]) / name, {});
}

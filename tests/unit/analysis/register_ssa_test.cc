// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "analysis/ssa_fixture.h"
#include "abcd/analysis/exception_flow.h"

#include <algorithm>
#include <array>

using namespace abcd;
using namespace analysis;
using namespace abcd::test;
namespace {
void CheckWriteOrder(const RegisterSsa& ssa, std::size_t instructions) {
  const auto writes = ssa.AllWrites();
  std::size_t next = 0;
  for (std::size_t i = 0; i < instructions; ++i) {
    const InstructionId site{static_cast<std::uint32_t>(i)};
    const auto value = ssa.Write(site);
    if (!value) continue;
    Check(next < writes.size() && writes[next].instruction == site && writes[next].value == *value);
    Check(std::get<InstructionValue>(ssa.ValueAt(value->value).origin).instruction == site);
    ++next;
  }
  Check(next == writes.size());
  bool entry_prefix = true;
  for (std::size_t i = 0; i < ssa.ValueCount(); ++i) {
    if (std::holds_alternative<MethodEntry>(ssa.ValueAt(i).origin)) Check(entry_prefix);
    else entry_prefix = false;
  }
}

void VerifyPrunedBatch() {
  for (const std::uint32_t count : {200, 201, 4096}) {
    NormalFlow diamonds;
    diamonds.blocks.resize(count);
    std::vector<RegisterSite> sites(count * 3);
    const auto edge = [&](std::uint32_t from, std::uint32_t to) {
      auto& block = diamonds.blocks[from];
      block.successors[block.successor_count++] = {{to}, FlowEdgeKind::kTaken};
    };
    for (std::uint32_t i = 0; i < count; ++i) {
      diamonds.blocks[i].first_instruction = i * 3;
      diamonds.blocks[i].instruction_count = 3;
    }
    // A common chain makes the first binding's sparse scratch large enough
    // to reuse the dense workspace in the next two queries.
    const auto split = count - 7;
    for (std::uint32_t i = 0; i < split; ++i) edge(i, i + 1);
    edge(split, split + 1);
    edge(split, split + 2);
    edge(split + 1, split + 3);
    edge(split + 2, split + 3);
    edge(split + 3, split + 4);
    edge(split + 3, split + 5);
    edge(split + 4, split + 6);
    edge(split + 5, split + 6);
    const auto define = [&](std::uint32_t block, std::uint32_t slot) {
      sites[block * 3 + slot].effect.write = abc::RegisterId{slot};
    };
    const auto read = [&](std::uint32_t block, std::uint32_t slot) {
      auto& effect = sites[block * 3 + slot].effect;
      effect.read_count = 1;
      effect.reads[0] = abc::RegisterId{slot};
    };
    for (std::uint32_t slot = 0; slot < 3; ++slot) {
      define(split + 1, slot);
      define(split + 2, slot);
    }
    read(split, 0);
    for (const auto slot : {0U, 2U}) {
      read(split + 3, slot);
      define(split + 3, slot);
    }
    // Slot 1 needs the second join only. Slot 2 must still get the first join
    // after slot 0 reported it. Both first-join reads precede their own write.
    define(split + 4, 1);
    define(split + 5, 1);
    read(split + 6, 1);


    const auto uses = std::get<RegisterUses>(
        RegisterUses::BuildSites(sites, diamonds, 3));
    const auto index = std::get<IdfIndex>(IdfIndex::Build(diamonds));
    std::array<std::vector<BlockId>, 3> expected;
    for (std::size_t slot = 0; slot < expected.size(); ++slot) {
      const RegisterBindingId binding{slot};
      const auto defs = uses.Definitions(binding);
      const auto live = std::get<BindingLiveness>(
          index.LiveIn(defs, uses.UpwardUses(binding)));
      const auto placed = std::get<PhiPlacement>(index.Place(defs, live.Blocks()));
      expected[slot].assign(placed.Blocks().begin(), placed.Blocks().end());
    }
    Check(expected[0] == std::vector<BlockId>{{split + 3}});
    Check(expected[1] == std::vector<BlockId>{{split + 6}});
    Check(expected[2] == expected[0]);
    const auto verify = [&](const RegisterSsa& built) {
      std::array<std::vector<BlockId>, 3> actual;
      for (const auto& value : built.Values()) {
        if (const auto* phi = std::get_if<PhiValue>(&value.origin))
          actual[std::get<abc::RegisterId>(value.slot).value].push_back(phi->block);
      }
      Check(actual == expected);
      for (const auto slot : {0U, 2U}) {
        const InstructionId at{(split + 3) * 3 + slot};
        Check(std::holds_alternative<PhiValue>(built.Values()[built.Reads(at)[0].value.value].origin));
        Check(built.Reads(at)[0].value != built.Write(at));
      }
    };

    const auto built = std::get<RegisterSsa>(RegisterSsa::BuildSites(sites, diamonds, 3));
    CheckWriteOrder(built, sites.size());
    verify(built);
  }
}
// Splitting a straight line forces general renaming without changing SSA IDs.
void VerifyLinearRanges() {
  std::array<RegisterSite, 4> sites{};
  NormalFlow linear, split;
  linear.blocks.resize(1);
  linear.blocks[0].instruction_count = 4;
  split.blocks.resize(2);
  split.blocks[0].instruction_count = 1;
  split.blocks[0].successor_count = 1;
  split.blocks[0].successors[0] = {{1}, FlowEdgeKind::kFallthrough};
  split.blocks[1].first_instruction = 1;
  split.blocks[1].instruction_count = 3;

  auto& first = sites[0].effect;
  first.read_count = 1;
  first.reads[0] = Accumulator{};
  first.write = abc::RegisterId{10};
  auto& second = sites[1].effect;
  second.read_count = 1;
  second.reads[0] = abc::RegisterId{10};
  second.write = Accumulator{};
  auto& last = sites[2].effect;
  last.read_count = 2;
  last.reads[0] = Accumulator{};
  last.reads[1] = abc::RegisterId{UINT32_MAX};
  last.range = RegisterRange{{UINT32_MAX - 1}, 2};
  sites[3].effect.range = RegisterRange{{5}, 0};
  constexpr auto frame = std::uint64_t{UINT32_MAX} + 1;
  for (const auto count : {1U, 200U, 201U, 400U, 800U, 65536U}) {
    first.range = RegisterRange{{10}, count};
    second.range = RegisterRange{{9}, count + 1};
    const auto a = std::get<RegisterSsa>(RegisterSsa::BuildSites(sites, linear, frame));
    const auto b = std::get<RegisterSsa>(RegisterSsa::BuildSites(sites, split, frame));
    const auto retained = a.AllocatedBytes();
    CheckWriteOrder(a, sites.size());
    CheckWriteOrder(b, sites.size());
    Check(a.ValueCount() == b.Values().size() && a.ReadCount() == b.AllReads().size());
    for (std::size_t i = 0; i < a.ReadCount();) {
      const auto run = a.ReadRun(i);
      Check(run.count && run.count <= a.ReadCount() - i);
      for (std::uint32_t j = 0; j < run.count; ++j) {
        const auto& expected = b.AllReads()[i + j];
        Check(run.first.instruction == expected.instruction &&
              run.first.ordinal + j == expected.ordinal &&
              run.first.value.value + j == expected.value.value);
        const auto actual = a.ValueAt(expected.value.value);
        const auto& other = b.Values()[expected.value.value];
        Check(actual.slot.index() == other.slot.index() && actual.origin.index() == other.origin.index());
        if (const auto* reg = std::get_if<abc::RegisterId>(&actual.slot))
          Check(reg->value == std::get<abc::RegisterId>(other.slot).value);
      }
      i += run.count;
    }
    Check(a.AllocatedBytes() == retained);
    if (count >= 200) Check(retained < b.AllocatedBytes());
    Check(a.Values().size() == b.Values().size());
    for (std::size_t i = 0; i < a.Values().size(); ++i) {
      const auto& x = a.Values()[i];
      const auto& y = b.Values()[i];
      Check(x.slot.index() == y.slot.index() && x.origin.index() == y.origin.index());
      if (const auto* reg = std::get_if<abc::RegisterId>(&x.slot))
        Check(reg->value == std::get<abc::RegisterId>(y.slot).value);
      if (const auto* def = std::get_if<InstructionValue>(&x.origin))
        Check(def->instruction == std::get<InstructionValue>(y.origin).instruction);
    }
    Check(std::ranges::equal(a.AllReads(), b.AllReads(), [](SsaRead x, SsaRead y) {
      return x.instruction == y.instruction && x.ordinal == y.ordinal && x.value == y.value;
    }));
    for (std::uint32_t i = 0; i < sites.size(); ++i)
      Check(a.Write({i}) == b.Write({i}));
  }
  last.range->count = 3;
  Check(std::holds_alternative<RegisterUseFailure>(
      RegisterSsa::BuildSites(sites, linear, frame)));
}
}  // namespace

int main() {
  VerifyLinearRanges();
  const auto body =
      Body({0x60, 0,    0x4f, 11, 0x62, 11, 0,    0, 0,    0x61, 1,   0x4d,
            9,    0x62, 22,   0,  0,    0,  0x61, 1, 0x60, 1,    0x64});
  const auto graph = std::get<NormalFlow>(BuildNormalFlow(body));

  const auto ssa =
      std::get<RegisterSsa>(RegisterSsa::Build(body, graph, 2));
  CheckWriteOrder(ssa, body.instructions.size());
  const auto read = ssa.Reads({7});
  Check(read.size() == 1);
  const auto& value = ssa.Values()[read[0].value.value];
  Check(std::get<PhiValue>(value.origin).block.value == 3);
  Check(std::get<abc::RegisterId>(value.slot).value == 1);
  const auto inputs = ssa.Inputs(read[0].value);
  Check(inputs.size() == 2);
  Check(inputs[0].value == *ssa.Write({3}));
  Check(inputs[1].value == *ssa.Write({6}));
  Check(std::get<SsaEdge>(inputs[0].edge).source.value == 1);
  Check(std::get<SsaEdge>(inputs[1].edge).source.value == 2);
  const auto build = [](const abc::MethodBody& input, std::uint64_t frame = 4) {

    return std::get<RegisterSsa>(RegisterSsa::Build(
        input, std::get<NormalFlow>(BuildNormalFlow(input)), frame));
  };
  auto copy = build(Body({0x45, 1, 1, 0x45, 1, 1, 0x65}));
  Check(std::holds_alternative<MethodEntry>(
      copy.Values()[copy.Reads({0})[0].value.value].origin));
  Check(copy.Reads({1})[0].value == *copy.Write({0}));
  auto owned = std::move(copy);
  Check(copy.Values().empty() && copy.Reads({0}).empty() &&
        copy.Inputs({0}).empty());
  Check(copy.AllocatedBytes() == 0 && !copy.Write({0}));
  copy = build(Body({0x64}));
  copy = std::move(owned);
  Check(copy.Reads({1})[0].value == *copy.Write({0}) && owned.Values().empty());
  Check(copy.Reads({UINT32_MAX}).empty() && !copy.Write({UINT32_MAX}) &&
        copy.Inputs({UINT32_MAX}).empty());
  // Phi at method entry has BOTH initial invocation and backedge inputs.
  const auto entry_loop = build(Body({0x45, 1, 1, 0x4d, 0xfd}));
  const auto entry_phi = entry_loop.Reads({0})[0].value;
  Check(std::get<PhiValue>(entry_loop.Values()[entry_phi.value].origin)
            .block.value == 0);
  const auto entry_inputs = entry_loop.Inputs(entry_phi);
  Check(entry_inputs.size() == 2 &&
        std::holds_alternative<MethodEntry>(entry_inputs[0].edge));
  Check(std::holds_alternative<MethodEntry>(
      entry_loop.Values()[entry_inputs[0].value.value].origin));
  Check(entry_inputs[1].value == *entry_loop.Write({0}));
  // JEQZ target == fallthrough: two incoming edge ordinals, not one block key.
  const auto duplicate =
      build(Body({0x45, 1, 1, 0x4f, 2, 0x45, 1, 1, 0x4d, 0xfd}));
  const auto duplicate_phi = duplicate.Reads({2})[0].value;
  const auto duplicate_inputs = duplicate.Inputs(duplicate_phi);
  Check(duplicate_inputs.size() == 3);
  Check(std::get<SsaEdge>(duplicate_inputs[0].edge).source.value == 0);
  Check(std::get<SsaEdge>(duplicate_inputs[1].edge).source.value == 0);
  Check(std::get<SsaEdge>(duplicate_inputs[0].edge).successor == 0);
  Check(std::get<SsaEdge>(duplicate_inputs[1].edge).successor == 1);
  Check(duplicate_inputs[0].value == duplicate_inputs[1].value);
  // Compare the borrowed phase graph against a copied topology. The Catch
  // bypasses the write, and Commit's parallel edges keep distinct ordinals.
  {
    ExceptionFlow phases;
    phases.instructions.resize(4);
    phases.nodes = {{{0}, ExceptionPhase::kBefore},
                    {{1}, ExceptionPhase::kCommit},
                    {{2}, ExceptionPhase::kCatch},
                    {{3}, ExceptionPhase::kBefore}};
    const auto add = [&](std::uint32_t source, std::uint32_t target, ExceptionArcKind kind) {
      auto& node = phases.nodes[source];
      node.successors[node.successor_count++] = {{target}, kind};
    };
    add(0, 1, ExceptionArcKind::kNormal);
    add(0, 2, ExceptionArcKind::kException);
    add(1, 3, ExceptionArcKind::kTaken);
    add(1, 3, ExceptionArcKind::kFallthrough);
    add(2, 3, ExceptionArcKind::kNormal);
    const std::array<std::uint32_t, 5> offsets{0, 1, 2, 3, 5};
    std::array<RegisterSite, 5> effects{};
    const abc::RegisterId local{0};
    effects[1].effect.write = local;
    effects[3].effect.read_count = 1;
    effects[3].effect.reads[0] = local;
    effects[3].effect.write = local;
    effects[4].effect.read_count = 1;
    effects[4].effect.reads[0] = local;
    NormalFlow copied;
    for (std::size_t i = 0; i < phases.nodes.size(); ++i) {
      const auto& phase = phases.nodes[i];
      auto& block = copied.blocks.emplace_back();
      block.first_instruction = offsets[i];
      block.instruction_count = offsets[i + 1] - offsets[i];
      block.successor_count = phase.successor_count;
      for (std::size_t e = 0; e < phase.successor_count; ++e)
        block.successors[e].target = {phase.successors[e].target.value};
    }

    const auto legacy = std::get<RegisterSsa>(
        RegisterSsa::BuildSites(effects, copied, 1));
    const auto borrowed = std::get<RegisterSsa>(
        RegisterSsa::BuildPhases(effects, phases, offsets, 1));
    Check(borrowed.work.phis == 1 && borrowed.work.phis == legacy.work.phis);
    Check(borrowed.Values().size() == legacy.Values().size());
    const auto incoming = borrowed.Reads({3})[0].value;
    Check(incoming == legacy.Reads({3})[0].value &&
        std::get<PhiValue>(borrowed.Values()[incoming.value].origin).block == BlockId{3});
    Check(borrowed.Reads({4})[0].value == *borrowed.Write({3}) &&
        borrowed.Write({3}) == legacy.Write({3}));
    const auto inputs = borrowed.Inputs(incoming);
    const auto old_inputs = legacy.Inputs(incoming);
    Check(inputs.size() == 3 && inputs.size() == old_inputs.size());
    for (std::size_t i = 0; i < inputs.size(); ++i) {
      const auto edge = std::get<SsaEdge>(inputs[i].edge);
      const auto old_edge = std::get<SsaEdge>(old_inputs[i].edge);
      Check(edge.source == old_edge.source && edge.successor == old_edge.successor &&
          inputs[i].value == old_inputs[i].value);
    }
    Check(inputs[0].value == *borrowed.Write({1}) && inputs[1].value == inputs[0].value);
    Check(std::holds_alternative<MethodEntry>(borrowed.Values()[inputs[2].value.value].origin));
    auto invalid = offsets;
    invalid[3] = invalid[2];

    Check(std::get<RegisterUseFailure>(
        RegisterSsa::BuildPhases(effects, phases, invalid, 1)).kind ==
        RegisterUseError::kInvalidGraph);
    phases.nodes[0].successors[1].target = {4};
    Check(std::get<RegisterUseFailure>(
        RegisterSsa::BuildPhases(effects, phases, offsets, 1)).kind ==
        RegisterUseError::kInvalidGraph);
  }
  // Two-entry SCC: neither cyclic block dominates the other.
  const auto irreducible = build(Body(
      {0x60, 0, 0x4f, 7, 0x45, 1, 0, 0x4d, 2, 0x45, 0, 1, 0x4f, 0xf8, 0x64}));
  const auto left_phi = irreducible.Reads({2})[0].value;
  const auto right_phi = irreducible.Reads({4})[0].value;
  Check(std::get<PhiValue>(irreducible.Values()[left_phi.value].origin)
            .block.value == 1);
  Check(std::get<PhiValue>(irreducible.Values()[right_phi.value].origin)
            .block.value == 2);
  Check(irreducible.Inputs(left_phi).size() == 2 &&
        irreducible.Inputs(right_phi).size() == 2);
  Check(irreducible.Inputs(left_phi)[1].value == *irreducible.Write({4}));
  Check(irreducible.Inputs(right_phi)[1].value == *irreducible.Write({2}));
  const auto range = build(Body({0x73, 0, 255, 255, 0x64}), 510);
  const auto range_reads = range.Reads({0});
  Check(range_reads.size() == 256);
  Check(std::get<abc::RegisterId>(
            range.Values()[range_reads.back().value.value].slot)
            .value == 509);
  for (std::size_t ordinal = 0; ordinal < range_reads.size(); ++ordinal) {
    const auto& read = range_reads[ordinal];
    Check(read.instruction == InstructionId{0} && read.ordinal == ordinal);
  }
  Check(range.Reads({UINT32_MAX}).empty());
  Check(range.Reads({1})[0].value == *range.Write({0}));
  // A compact range plus fixed inputs can exceed the encoded range width.
  // Read occurrences must remain distinct even when their slots are equal.
  {
    constexpr std::uint16_t kLargestEncodedRange = UINT16_MAX;
    const auto flow = std::get<NormalFlow>(BuildNormalFlow(Body({0x65})));
    RegisterSite site{};
    site.effect.read_count = 2;
    site.effect.reads[0] = Accumulator{};
    site.effect.reads[1] = abc::RegisterId{0};
    site.effect.range = RegisterRange{{0}, kLargestEncodedRange};

    const auto large = std::get<RegisterSsa>(RegisterSsa::BuildSites(
        std::span(&site, 1), flow, kLargestEncodedRange));
    const auto reads = large.Reads({0});
    Check(reads.size() == std::size_t(kLargestEncodedRange) + 2);
    for (std::size_t i = 0; i < reads.size(); ++i)
      Check(reads[i].ordinal == i);
    Check(reads[1].value == reads[2].value);
    Check(std::get<abc::RegisterId>(large.Values()[reads.back().value.value].slot)
              .value == kLargestEncodedRange - 1U);
  }
  {
    auto owned = build(Body({0, 0x64}));
    auto moved = std::move(owned);
    Check(owned.AllWrites().empty());
    CheckWriteOrder(moved, 2);
    Check(moved.AllWrites().size() == 1);
    Check(build(Body({0x65})).AllWrites().empty());
  }
  const auto hole = build(Body({0x70, 0xfe, 9, 0, 0, 0x64}));
  Check(hole.Reads({1})[0].value == *hole.Write({0}));
  Check(hole.Reads({2})[0].value == *hole.Write({0}));
  Check(!hole.Write({1}));
  const auto legacy = build(Body({0xfc, 0x20, 0, 2, 0x64}));
  Check(std::get<abc::RegisterId>(
            legacy.Values()[legacy.Reads({0})[0].value.value].slot)
            .value == 2);
  Check(!legacy.Write({0}));
  // This branch encoding is non-executable on the pinned runtime. The same
  // instruction exercises both reachable refusal and unreachable omission.
  constexpr auto kUnsupported =
      static_cast<std::uint8_t>(abc::Opcode::kJSTRICTEQZ_IMM8);
  const auto dead = build(Body({0x65, kUnsupported, 2, 0x65}));
  Check(dead.Values().empty() && dead.Reads({1}).empty());
  const auto sparse = build(body, UINT64_MAX);
  Check(sparse.AllocatedBytes() == ssa.AllocatedBytes() &&
        sparse.work.peak_bytes == ssa.work.peak_bytes);
  const auto rejected = [](const abc::MethodBody& input, NormalFlow flow) {

    return std::get<RegisterUseFailure>(
        RegisterSsa::Build(input, flow, 2));
  };
  auto malformed = body;
  malformed.tries.push_back({});
  Check(rejected(malformed, graph).kind == RegisterUseError::kExceptionRegions);
  auto resume = graph;
  resume.blocks[0].successors[0].kind = FlowEdgeKind::kResume;
  Check(rejected(body, resume).kind == RegisterUseError::kResumeEdge);
  const auto instance = build(Body({0x26, 0, 0, 0x65}));
  Check(instance.Reads({0}).size() == 2 && instance.Write({0}).has_value());
  const auto unknown = Body({kUnsupported, 2, 0x65});
  Check(rejected(unknown, std::get<NormalFlow>(BuildNormalFlow(unknown)))
            .instruction == ScalarError::kUnsupportedOpcode);
  Check(rejected(body, {}).kind == RegisterUseError::kInvalidGraph);

  Check(std::get<RegisterSsa>(
            RegisterSsa::Build(body, graph, 2))
            .AllocatedBytes() == ssa.AllocatedBytes());



  for (const std::size_t count : {200, 201, 4096, 65536}) {
    std::vector<std::uint8_t> code;
    for (std::size_t i = 0; i < count; ++i) {
      const auto low = static_cast<std::uint8_t>(i & UINT8_MAX);
      const auto high = static_cast<std::uint8_t>(i >> 8);
      code.insert(code.end(), {0x8f, low, high, low, high});
    }
    code.push_back(0x65);
    const auto many_slots = build(Body(code), UINT64_MAX);
    Check(many_slots.work.phis == 0 &&
          many_slots.work.rename_instructions == count + 1);
    Check(many_slots.Values().size() == 2 * count);
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto id = many_slots.Reads({i})[0].value;
      Check(std::holds_alternative<MethodEntry>(
          many_slots.Values()[id.value].origin));
      Check(
          std::get<abc::RegisterId>(many_slots.Values()[id.value].slot).value ==
          i);
    }
    code.clear();
    for (std::size_t i = 0; i < count; ++i)
      code.insert(code.end(), {0x45, 0, 0, 0x4d, 2});
    code.push_back(0x65);
    const auto deep = build(Body(code), 1);
    Check(deep.work.phis == 0 &&
          deep.work.rename_instructions == 2 * count + 1);
    Check(deep.Values().size() == count + 1);
    for (std::uint32_t i = 1; i < count; ++i)
      Check(deep.Reads({2 * i})[0].value == *deep.Write({2 * (i - 1)}));
  }
  // Each self-copy on the chain must see its own method-entry binding.
  std::vector<std::uint8_t> repeated;
  constexpr std::size_t kRepeatedBindings = 1024;
  for (std::size_t i = 0; i < kRepeatedBindings; ++i) {
    const auto low = static_cast<std::uint8_t>(i & UINT8_MAX);
    const auto high = static_cast<std::uint8_t>(i >> 8);
    repeated.insert(repeated.end(), {0x8f, low, high, low, high, 0x4d, 2});
  }
  repeated.push_back(0x65);
  const auto chain = build(Body(repeated), kRepeatedBindings);
  Check(chain.work.rename_instructions == 2 * kRepeatedBindings + 1);
  for (std::uint32_t i = 0; i < kRepeatedBindings; ++i) {
    const auto reads = chain.Reads({2 * i});
    Check(reads.size() == 1);
    const auto& entry = chain.Values()[reads[0].value.value];
    Check(std::holds_alternative<MethodEntry>(entry.origin));
    Check(std::get<abc::RegisterId>(entry.slot).value == i);
  }

  VerifyPrunedBatch();
  VerifySsaPaths();
}

#include "abcd/analysis/environment_slot_writes.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <type_traits>

#include "abcd/analysis/detail/idf_scratch.h"

namespace abcd::analysis {
namespace {
using Error = EnvironmentFrameError;
enum class CellKind : std::uint8_t { kSlot, kPrivateWrite, kClass, kInstallation };
struct Cell {
  EnvironmentFrameId frame;
  std::uint16_t slot;
  CellKind kind = CellKind::kSlot;
  bool retained = false;
  auto operator<=>(const Cell& other) const {
    return std::tie(frame, slot, kind) <=> std::tie(other.frame, other.slot, other.kind);
  }
  bool operator==(const Cell& other) const { return (*this <=> other) == 0; }
};
struct CommitWrite {
  InstructionId site;
  ExceptionNodeId phase;
};
struct AmbiguousCommit {};
using ReachingCommit = std::variant<std::monostate, ExceptionNodeId, AmbiguousCommit>;
enum class InstallDemandKind { kInstallation, kClass };
struct InstallRead {
  ExceptionNodeId observer;
  ExceptionNodeId origin;
  InstallDemandKind kind;
  EnvironmentFrameId frame;
  std::optional<LexicalSlot> retained_slot;
  InstructionId site{};
};
struct Reset {
  ExceptionNodeId phase;
  abc::RegisterId cell;
  auto operator<=>(const Reset&) const = default;
};
template <class T>
Error SsaFailure(const T& failure) {
  if constexpr (std::is_enum_v<T>) {
    if constexpr (requires { T::kResourceLimit; })
      if (failure == T::kResourceLimit) return Error::kResourceLimit;
    if constexpr (requires { T::kWorkLimit; })
      if (failure == T::kWorkLimit) return Error::kWorkLimit;
  } else if constexpr (std::is_same_v<T, RegisterUseFailure>) {
    return SsaFailure(failure.kind);
  }
  return Error::kInput;
}
bool CreatesPrivateNames(const SemanticInstruction& instruction) {
  const auto* operation = std::get_if<PrivateNameOperation>(&instruction.operation);
  return operation && std::holds_alternative<CreatePrivateNames>(*operation);
}
bool Captures(const EnvironmentFrameOperation& operation) {
  const auto* use = std::get_if<EnvironmentFrameObserver>(&operation);
  return use && (*use == EnvironmentFrameObserver::kCreateFunction ||
      *use == EnvironmentFrameObserver::kCreateClass || *use == EnvironmentFrameObserver::kCreateObject ||
      *use == EnvironmentFrameObserver::kCreateArray);
}
}  // namespace

std::variant<EnvironmentSlotWrites, EnvironmentFrameError> AnalyzeEnvironmentSlotWrites(
    const ExceptionFlow& flow, const EnvironmentFrames& frames,
    std::span<const EnvironmentCaptureSlot> captures, SemanticBudget budget,
    std::optional<ExceptionNodeId> selected_write, std::span<const EnvironmentSlotCheck> checks,
    std::span<const PrivateNameInstallCheck> install_checks,
    std::span<const PrivateNameClassObservation> class_observations) {
  try {
    detail::IdfScratch memory{budget.bytes};
    auto work = budget.work;
    const auto step = [&](std::uint64_t n = 1) {
      if (n > work) throw Error::kWorkLimit;
      work -= n;
    };
    EnvironmentSlotWrites result;
    if (selected_write) {
      if (selected_write->value >= flow.nodes.size()) return Error::kInput;
      const auto& node = flow.nodes[selected_write->value];
      if (node.phase != ExceptionPhase::kCommit || node.instruction.value >= flow.instructions.size() ||
          !frames.Before(*selected_write) ||
          !std::holds_alternative<LexicalStore>(flow.instructions[node.instruction.value].operation)) return Error::kInput;
    }
    const auto observations = frames.Observations();
    if (observations.size() > UINT32_MAX || captures.size() > UINT32_MAX - observations.size() ||
        checks.size() > UINT32_MAX - observations.size() - captures.size() ||
        flow.nodes.size() > UINT32_MAX) return Error::kResourceLimit;
    const auto count = observations.size() + captures.size() + checks.size();
    if (count > memory.Available() / sizeof(EnvironmentSlotOverwrite)) return Error::kResourceLimit;
    result.uses.reserve(count);
    memory.Retain(result.AllocatedBytes());
    std::pmr::vector<Cell> cells(&memory);
    const auto add = [&](ExceptionNodeId phase, EnvironmentFrameAncestor ancestor, LexicalSlot slot,
                         EnvironmentSlotUse use) {
      if (phase.value >= flow.nodes.size()) throw Error::kInput;
      // Only a selected physical allocation is eligible. A phi or entry
      // ancestor can alias a different instance and grants no local fact.
      if (ancestor.depth.value || !std::holds_alternative<EnvironmentFramePush>(frames.Definition(ancestor.frame)))
        return;
      cells.push_back({ancestor.frame, slot.value});
      result.uses.push_back({phase, ancestor.frame, slot, use, false});
    };
    for (const auto& observation : observations) {
      step();
      const auto* access = std::get_if<EnvironmentFrameCellAccess>(&observation.operation);
      if (access && access->kind == EnvironmentFrameAccessKind::kRead)
        add(observation.phase, observation.ancestor, access->address.slot, EnvironmentSlotUse::kRead);
    }
    for (const auto& capture : captures) {
      step(1 + std::numeric_limits<decltype(CapturedDepth{}.value)>::digits);
      const auto found = std::lower_bound(observations.begin(), observations.end(), capture.creation,
          [&](const auto& a, auto b) { step(); return a.phase < b; });
      if (found == observations.end() || found->phase != capture.creation || !Captures(found->operation))
        return Error::kInput;
      const auto resolved = frames.ResolveCell(found->ancestor, capture.depth, capture.slot);
      if (const auto* error = std::get_if<Error>(&resolved)) return *error;
      add(capture.creation, std::get<EnvironmentFrameAncestor>(resolved), capture.slot, EnvironmentSlotUse::kCapture);
    }
    for (const auto& check : checks) {
      step(1 + std::numeric_limits<decltype(CapturedDepth{}.value)>::digits);
      if (check.before.value >= flow.nodes.size() ||
          flow.nodes[check.before.value].phase != ExceptionPhase::kBefore) return Error::kInput;
      const auto frame = frames.Before(check.before);
      if (!frame) return Error::kInput;
      const auto resolved = frames.ResolveCell({*frame, {}}, check.depth, check.slot);
      if (const auto* error = std::get_if<Error>(&resolved)) return *error;
      add(check.before, std::get<EnvironmentFrameAncestor>(resolved), check.slot, EnvironmentSlotUse::kCheck);
    }
    const auto finish = [&] {
      result.peak_bytes = memory.Peak();
      result.work = budget.work - work;
      return std::move(result);
    };
    const auto local_frame = [&](ExceptionNodeId phase) -> std::optional<EnvironmentFrameId> {
      step(1 + std::numeric_limits<decltype(CapturedDepth{}.value)>::digits);
      const auto allocation = frames.AllocationBefore(phase);
      return allocation ? frames.After(*allocation) : std::nullopt;
    };
    std::pmr::vector<InstallRead> install_reads(&memory);
    if (install_checks.size() > UINT32_MAX ||
        class_observations.size() > UINT32_MAX - install_checks.size()) return Error::kResourceLimit;
    install_reads.reserve(install_checks.size() + class_observations.size());
    const auto valid_phase = [&](ExceptionNodeId id, ExceptionPhase phase) {
      return id.value < flow.nodes.size() && flow.nodes[id.value].phase == phase &&
          flow.nodes[id.value].instruction.value < flow.instructions.size() && frames.Before(id);
    };
    bool observes_retained_slot = false;
    const auto add_install = [&](ExceptionNodeId observer, ExceptionNodeId origin, InstallDemandKind kind,
                                 std::optional<LexicalSlot> retained_slot = {}) {
      if (const auto owner = local_frame(origin)) {
        install_reads.push_back({observer, origin, kind, *owner, retained_slot});
        cells.push_back({*owner, 0, CellKind::kInstallation});
        if (retained_slot) {
          const auto& allocation = std::get<EnvironmentFramePush>(frames.Definition(*owner));
          if (retained_slot->value >= allocation.slots) throw Error::kInput;
          cells.push_back({*owner, retained_slot->value, CellKind::kSlot, true});
          observes_retained_slot = true;
        }
      }
    };
    for (const auto& check : install_checks) {
      step();
      if (!valid_phase(check.installation, ExceptionPhase::kBefore) ||
          !valid_phase(check.observer, ExceptionPhase::kBefore) ||
          !CreatesPrivateNames(flow.instructions[flow.nodes[check.installation.value].instruction.value]))
        return Error::kInput;
      add_install(check.observer, check.installation, InstallDemandKind::kInstallation);
    }
    for (const auto& observation : class_observations) {
      step();
      if (!valid_phase(observation.class_commit, ExceptionPhase::kCommit) ||
          !valid_phase(observation.observer, ExceptionPhase::kBefore) ||
          !std::holds_alternative<ClassCreation>(
              flow.instructions[flow.nodes[observation.class_commit.value].instruction.value].operation))
        return Error::kInput;
      add_install(observation.observer, observation.class_commit, InstallDemandKind::kClass, observation.retained_slot);
    }
    std::sort(install_reads.begin(), install_reads.end(), [&](const auto& a, const auto& b) {
      step();
      return std::tuple(a.observer, a.origin, a.kind) < std::tuple(b.observer, b.origin, b.kind);
    });
    if (cells.empty()) return finish();
    std::size_t private_creations = 0, class_creations = 0;
    if (!checks.empty() || !install_reads.empty()) {
      for (const auto& instruction : flow.instructions) {
        step();
        private_creations += CreatesPrivateNames(instruction);
        class_creations += std::holds_alternative<ClassCreation>(instruction.operation);
      }
      if (private_creations)
        for (const auto& use : result.uses) {
          step();
          if (use.use != EnvironmentSlotUse::kCheck) continue;
          cells.push_back({use.frame, 0, CellKind::kPrivateWrite});
          if (class_creations) cells.push_back({use.frame, 0, CellKind::kClass});
        }
      if (!private_creations || checks.empty()) class_creations = 0;
    }
    std::sort(cells.begin(), cells.end(), [&](Cell a, Cell b) { step(); return a < b; });
    std::size_t distinct = 0;
    for (const auto cell : cells) {
      step();
      if (distinct && cells[distinct - 1] == cell) cells[distinct - 1].retained |= cell.retained;
      else cells[distinct++] = cell;
    }
    cells.resize(distinct);
    const auto reg = [&](Cell key) -> std::optional<abc::RegisterId> {
      const auto it = std::lower_bound(cells.begin(), cells.end(), key,
          [&](Cell a, Cell b) { step(); return a < b; });
      if (it == cells.end() || *it != key) return {};
      return abc::RegisterId{static_cast<std::uint32_t>(it - cells.begin())};
    };
    std::pmr::vector<Reset> resets(&memory);
    resets.reserve(cells.size());
    for (std::uint32_t c = 0; c < cells.size(); ++c) {
      step();
      const auto& owner = std::get<EnvironmentFramePush>(frames.Definition(cells[c].frame));
      resets.push_back({owner.phase, {c}});
    }
    std::sort(resets.begin(), resets.end(), [&](Reset a, Reset b) { step(); return a < b; });
    std::sort(result.uses.begin(), result.uses.end(), [&](const auto& a, const auto& b) {
      step();
      return std::tuple(a.phase, a.frame, a.slot.value, a.use) < std::tuple(b.phase, b.frame, b.slot.value, b.use);
    });
    const auto site_count = std::uint64_t{flow.nodes.size()} + resets.size() +
        result.uses.size() + class_creations + private_creations + install_reads.size() +
        (install_reads.empty() ? 0 : 2 * std::uint64_t{private_creations});
    if (site_count > UINT32_MAX) return Error::kResourceLimit;
    std::pmr::vector<RegisterSite> sites(&memory);
    enum class WriteSource : std::uint8_t {
      kNone = 0, kFresh = 1, kSelected = 2, kOther = 4, kEntry = 8, kCommit = 16, kReplaced = 32
    };
    const bool identify_writers = !checks.empty() || observes_retained_slot;
    const bool track_writers = selected_write.has_value() || identify_writers;
    constexpr auto kCommit = static_cast<std::uint8_t>(WriteSource::kCommit);
    constexpr auto kReplaced = static_cast<std::uint8_t>(WriteSource::kReplaced);
    std::pmr::vector<WriteSource> writers(&memory);
    sites.reserve(static_cast<std::size_t>(site_count));
    writers.reserve(static_cast<std::size_t>(site_count));
    std::pmr::vector<std::uint32_t> site_offsets(&memory);
    site_offsets.reserve(flow.nodes.size() + 1);
    const auto site = [&](abc::CodeOffset pc, RegisterEffect effect, WriteSource writer = WriteSource::kNone) {
      sites.push_back({pc, effect});
      writers.push_back(writer);
    };
    std::pmr::vector<CommitWrite> commit_writes(&memory);
    commit_writes.reserve(class_creations + (install_reads.empty() ? 0 : private_creations));
    std::pmr::vector<std::uint16_t> unresolved_retained_writes(&memory);
    std::size_t next_read = 0, next_reset = 0, next_install = 0;
    bool unresolved_private_write = false, unresolved_class = false;
    const auto mark_commit = [&](ExceptionNodeId phase, WriteSource writer) {
      commit_writes.push_back({{static_cast<std::uint32_t>(sites.size())}, phase});
      return static_cast<WriteSource>(static_cast<std::uint8_t>(writer) | kCommit);
    };
    const auto write_commit = [&](abc::CodeOffset pc, ExceptionNodeId phase, abc::RegisterId definition) {
      RegisterEffect write;
      write.write = definition;
      site(pc, write, mark_commit(phase, WriteSource::kNone));
    };
    // Follow the original phases and edges. An ordinary write defines its
    // slot at Commit. An unbound private creation may affect any slot of its
    // frame, including on a throw. The frame register covers this once for
    // all queried slots and is reset by that frame's next allocation.
    for (std::uint32_t n = 0; n < flow.nodes.size(); ++n) {
      step();
      const auto& node = flow.nodes[n];
      if (node.instruction.value >= flow.instructions.size())
        return Error::kInput;
      const auto& instruction = flow.instructions[node.instruction.value];
      site_offsets.push_back(static_cast<std::uint32_t>(sites.size()));
      RegisterEffect effect;
      if (node.phase == ExceptionPhase::kCommit)
        if (const auto* store = std::get_if<LexicalStore>(&instruction.operation))
          if (const auto before = frames.Before({n})) {
            step(1 + std::numeric_limits<decltype(CapturedDepth{}.value)>::digits);
            const auto resolved = frames.ResolveCell({*before, {}}, {store->address.depth.value}, store->address.slot);
            if (const auto* error = std::get_if<Error>(&resolved)) return *error;
            const auto owner = std::get<EnvironmentFrameAncestor>(resolved);
            const auto local = owner.depth.value ? std::nullopt : reg({owner.frame, store->address.slot.value});
            if (local) {
              effect.write = *local;
              // Query the version replaced by this successful store in the
              // same SSA build. Allocation resets have no prior-version use.
              if (cells[local->value].retained) effect.reads[effect.read_count++] = *local;
            } else if (observes_retained_slot &&
                !std::holds_alternative<EnvironmentFrameEntry>(frames.Definition(owner.frame)) &&
                !std::holds_alternative<EnvironmentFramePush>(frames.Definition(owner.frame))) {
              unresolved_retained_writes.push_back(store->address.slot.value);
            }
          }
      auto writer = WriteSource::kNone;
      if (track_writers && effect.write) {
        writer = selected_write && selected_write->value == n ? WriteSource::kSelected : WriteSource::kOther;
        if (identify_writers) writer = mark_commit({n}, writer);
      }
      site(instruction.pc, effect, writer);
      while (next_reset < resets.size() && resets[next_reset].phase.value == n) {
        step();
        RegisterEffect write;
        write.write = resets[next_reset++].cell;
        site(instruction.pc, write, WriteSource::kFresh);
      }
      if (class_creations && node.phase == ExceptionPhase::kCommit &&
          std::holds_alternative<ClassCreation>(instruction.operation)) {
        if (const auto current = frames.Before({n})) {
          if (const auto owner = local_frame({n})) {
            if (const auto tracked = reg({*owner, 0, CellKind::kClass}))
              write_commit(instruction.pc, {n}, *tracked);
          } else if (!std::holds_alternative<EnvironmentFrameEntry>(frames.Definition(*current))) {
            // A dynamic selection may include a tracked local allocation.
            unresolved_class = true;
          }
        }
      }
      while (next_read < result.uses.size() && result.uses[next_read].phase.value == n) {
        step();
        const auto& use = result.uses[next_read++];
        RegisterEffect read;
        read.reads[read.read_count++] = *reg({use.frame, use.slot.value});
        if (private_creations && use.use == EnvironmentSlotUse::kCheck)
          read.reads[read.read_count++] = *reg({use.frame, 0, CellKind::kPrivateWrite});
        if (class_creations && use.use == EnvironmentSlotUse::kCheck &&
            CreatesPrivateNames(instruction))
          read.reads[read.read_count++] = *reg({use.frame, 0, CellKind::kClass});
        site(instruction.pc, read);
      }
      while (next_install < install_reads.size() && install_reads[next_install].observer.value == n) {
        step();
        auto& demand = install_reads[next_install++];
        RegisterEffect read;
        read.reads[read.read_count++] = *reg({demand.frame, 0, CellKind::kInstallation});
        if (demand.retained_slot) read.reads[read.read_count++] = *reg({demand.frame, demand.retained_slot->value});
        demand.site = {static_cast<std::uint32_t>(sites.size())};
        site(instruction.pc, read);
      }
      if (private_creations && CreatesPrivateNames(instruction) && frames.Before({n})) {
        if (node.phase == ExceptionPhase::kBefore) {
          // Reads at Before precede the operation. Both outgoing paths
          // invalidate the old installation before the real Commit.
          const auto owner = local_frame({n});
          if (!owner) {
            unresolved_private_write = true;
          } else {
            for (const auto kind : {CellKind::kPrivateWrite, CellKind::kInstallation}) {
              if (kind == CellKind::kInstallation && install_reads.empty()) continue;
              if (const auto tracked = reg({*owner, 0, kind})) {
                RegisterEffect write;
                write.write = *tracked;
                site(instruction.pc, write, WriteSource::kOther);
              }
            }
          }
        } else if (node.phase == ExceptionPhase::kCommit && !install_reads.empty()) {
          if (const auto owner = local_frame({n}))
            if (const auto tracked = reg({*owner, 0, CellKind::kInstallation}))
              write_commit(instruction.pc, {n}, *tracked);
        }
      }
    }
    if (sites.size() > UINT32_MAX) return Error::kResourceLimit;
    site_offsets.push_back(static_cast<std::uint32_t>(sites.size()));
    if (next_read != result.uses.size() || next_reset != resets.size() ||
        next_install != install_reads.size()) return Error::kInput;
    IdfQuota ssa_work{work};
    const auto built = RegisterSsa::BuildPhases(sites, flow, site_offsets, cells.size(), ssa_work,
                                               {memory.Available()});
    step(ssa_work.Consumed());
    const auto* ssa = std::get_if<RegisterSsa>(&built);
    if (!ssa) return std::visit([](const auto& failure) { return SsaFailure(failure); }, built);
    memory.Observe(ssa->work.peak_bytes);
    memory.Retain(ssa->AllocatedBytes());

    const auto values = ssa->Values();
    const auto inputs = ssa->AllInputs();
    step(values.size());
    std::pmr::vector<std::size_t> users(values.size() + 1, 0, &memory);
    std::pmr::vector<SsaValueId> successors(inputs.size(), {}, &memory);
    struct ReachingWriter { SsaValueId value; WriteSource source; };
    std::pmr::vector<ReachingWriter> pending(&memory);
    std::pmr::vector<std::uint8_t> reaching(values.size(), 0, &memory);
    std::pmr::vector<ReachingCommit> commit_origins(&memory);
    if (!commit_writes.empty()) commit_origins.resize(values.size());
    for (const auto& edge : inputs) {
      step();
      ++users[edge.value.value + 1];
    }
    for (std::size_t v = 1; v < users.size(); ++v) {
      step();
      users[v] += users[v - 1];
    }
    auto insertion = std::pmr::vector<std::size_t>{users, &memory};
    for (const auto& edge : inputs) {
      step();
      successors[insertion[edge.value.value]++] = edge.phi;
    }
    const auto enqueue = [&](SsaValueId value, WriteSource source, ReachingCommit incoming = {}) {
      const auto bit = static_cast<std::uint8_t>(source);
      if (source == WriteSource::kCommit) {
        auto& origin = commit_origins[value.value];
        if (std::holds_alternative<AmbiguousCommit>(origin)) return;
        if (const auto* previous = std::get_if<ExceptionNodeId>(&origin)) {
          const auto* next = std::get_if<ExceptionNodeId>(&incoming);
          if (next && *next == *previous) return;
          origin = AmbiguousCommit{};
        } else {
          origin = incoming;
        }
      } else if (reaching[value.value] & bit) {
        return;
      }
      reaching[value.value] |= bit;
      pending.push_back({value, source});
    };
    for (std::uint32_t v = 0; v < values.size(); ++v) {
      step();
      const auto& origin = values[v].origin;
      const auto* definition = std::get_if<InstructionValue>(&origin);
      if (std::holds_alternative<MethodEntry>(origin))
        enqueue({v}, checks.empty() ? WriteSource::kFresh : WriteSource::kEntry);
      else if (definition) {
        const auto source = static_cast<std::uint8_t>(writers[definition->instruction.value]);
        // Ordinary slots retain the existing writer class as well as the
        // optional unique Commit. Class and installation cells use only Commit.
        if (source & kCommit) {
          const auto found = std::lower_bound(commit_writes.begin(), commit_writes.end(),
              definition->instruction, [&](const auto& event, auto id) {
                step();
                return event.site < id;
              });
          if (found == commit_writes.end() || found->site != definition->instruction)
            return Error::kCorrespondence;
          enqueue({v}, WriteSource::kCommit, found->phase);
        }
        if (const auto kind = static_cast<WriteSource>(source & ~kCommit); kind != WriteSource::kNone)
          enqueue({v}, kind);
      }
    }
    // May-reach from entry or a fresh instance is the complement of definite
    // overwrite. Track writer sources on these same SSA edges when needed.
    // The entry value is never an allocation reset for an exact Before check.
    for (std::size_t i = 0; i < pending.size(); ++i) {
      step();
      const auto [value, source] = pending[i];
      for (auto p = users[value.value]; p < users[value.value + 1]; ++p) {
        step();
        enqueue(successors[p], source,
            source == WriteSource::kCommit ? commit_origins[value.value] : ReachingCommit{});
      }
    }
    const auto reads = ssa->AllReads();
    const auto replaces_slot = [&](const SsaRead& use) { return sites[use.instruction.value].effect.write.has_value(); };
    const auto slot_before = [&](auto a, auto b) { step(); return a < b; };
    if (observes_retained_slot) {
      std::sort(unresolved_retained_writes.begin(), unresolved_retained_writes.end(), slot_before);
      // A replacement may consume a Phi of several writes. Mark every
      // reaching input once on the pinned SSA input edges. A fresh frame
      // definition has no inputs and stops the propagation.
      pending.clear();
      for (const auto& use : reads) {
        step();
        if (replaces_slot(use)) enqueue(use.value, WriteSource::kReplaced);
      }
      const auto phi_lookup = 1 + std::bit_width(inputs.size());
      for (std::size_t i = 0; i < pending.size(); ++i) {
        const auto value = pending[i].value;
        step();
        const auto& origin = values[value.value].origin;
        if (const auto* definition = std::get_if<InstructionValue>(&origin)) {
          auto& writer = writers[definition->instruction.value];
          writer = static_cast<WriteSource>(static_cast<std::uint8_t>(writer) | kReplaced);
        }
        if (!std::holds_alternative<PhiValue>(origin)) continue;
        step(phi_lookup);
        for (const auto& edge : ssa->Inputs(value)) {
          step(); enqueue(edge.value, WriteSource::kReplaced);
        }
      }
    }
    std::size_t read_index = 0;
    constexpr auto kFresh = static_cast<std::uint8_t>(WriteSource::kFresh);
    constexpr auto kEntry = static_cast<std::uint8_t>(WriteSource::kEntry);
    if (class_creations && !commit_writes.empty() && !unresolved_class) {
      const auto max_candidates = std::min(private_creations, checks.size());
      if (max_candidates > memory.Available() / sizeof(PrivateNameClassSite)) return Error::kResourceLimit;
      result.private_classes.reserve(max_candidates);
      memory.Retain(result.private_classes.capacity() * sizeof(PrivateNameClassSite));
    }
    if (!install_reads.empty() && !unresolved_private_write) {
      if (install_checks.size() > memory.Available() / sizeof(PrivateNameInstalled)) return Error::kResourceLimit;
      result.private_installed.reserve(install_checks.size());
      memory.Retain(result.private_installed.capacity() * sizeof(PrivateNameInstalled));
      if (class_observations.size() > memory.Available() / sizeof(PrivateNameClassInstallation))
        return Error::kResourceLimit;
      result.observed_installations.reserve(class_observations.size());
      memory.Retain(result.observed_installations.capacity() * sizeof(PrivateNameClassInstallation));
    }
    // Exact ordinary stores share the same reaching-Commit lattice as the
    // class and installation cells. Before checks also exclude unknown
    // private writes, while a post-installation read awaits the layout proof.
    const auto unique_store = [&](SsaValueId value) -> std::optional<ExceptionNodeId> {
      const auto sources = reaching[value.value];
      if ((sources & kCommit) && !(sources & (kFresh | kEntry)))
        if (const auto* writer = std::get_if<ExceptionNodeId>(&commit_origins[value.value])) return *writer;
      return {};
    };
    const auto stable_store = [&](SsaValueId value, LexicalSlot slot) -> std::optional<ExceptionNodeId> {
      const auto writer = unique_store(value);
      if (!writer || std::binary_search(unresolved_retained_writes.begin(), unresolved_retained_writes.end(),
          slot.value, slot_before)) return {};
      const auto status = static_cast<std::uint8_t>(writers[site_offsets[writer->value]]);
      return status & kReplaced ? std::nullopt : writer;
    };
    next_install = 0;
    const auto installations_before_next_slot = [&] {
      while (read_index < reads.size()) {
        // The preceding walk has already consumed these inputs as lifetime
        // facts. Only the remaining reads can supply reported observations.
        if (observes_retained_slot && replaces_slot(reads[read_index])) {
          step(); ++read_index; continue;
        }
        if (next_install == install_reads.size() || reads[read_index].instruction != install_reads[next_install].site) break;
        step();
        const auto& demand = install_reads[next_install++];
        const auto& read = reads[read_index++];
        if (read.ordinal != 0) throw Error::kCorrespondence;
        std::optional<ExceptionNodeId> retained_write;
        if (demand.retained_slot) {
          if (read_index == reads.size() || reads[read_index].instruction != demand.site ||
              reads[read_index].ordinal != 1) throw Error::kCorrespondence;
          retained_write = stable_store(reads[read_index++].value, *demand.retained_slot);
        }
        if (unresolved_private_write || reaching[read.value.value] != kCommit) continue;
        const auto* commit = std::get_if<ExceptionNodeId>(&commit_origins[read.value.value]);
        if (!commit) continue;
        if (demand.kind == InstallDemandKind::kClass) {
          result.observed_installations.push_back(
              {{demand.origin, demand.observer, demand.retained_slot}, demand.frame, *commit, retained_write});
        } else if (flow.nodes[commit->value].instruction == flow.nodes[demand.origin.value].instruction) {
          result.private_installed.push_back({{demand.origin, demand.observer}, demand.frame, *commit});
        }
      }
    };
    std::optional<ExceptionNodeId> current_installation;
    std::optional<EnvironmentFrameId> installation_frame;
    for (auto& use : result.uses) {
      installations_before_next_slot();
      step();
      if (read_index == reads.size() || reads[read_index].ordinal != 0) return Error::kCorrespondence;
      const auto read = reads[read_index++];
      const auto reaching_sources = reaching[read.value.value] & ~kReplaced;
      const auto sources = reaching_sources & ~kCommit;
      use.overwritten = !(sources & (kFresh | kEntry));
      if (private_creations && use.use == EnvironmentSlotUse::kCheck) {
        step();
        if (read_index == reads.size() || reads[read_index].instruction != read.instruction ||
            reads[read_index].ordinal != 1) return Error::kCorrespondence;
        const auto observed = reaching[reads[read_index++].value.value];
        const auto& instruction = flow.instructions[flow.nodes[use.phase.value].instruction.value];
        if (class_creations && CreatesPrivateNames(instruction)) {
          step();
          if (read_index == reads.size() || reads[read_index].instruction != read.instruction ||
              reads[read_index].ordinal != 2) return Error::kCorrespondence;
          const auto class_value = reads[read_index++].value;
          if (!unresolved_class && reaching[class_value.value] == kCommit &&
              (result.private_classes.empty() || result.private_classes.back().installation != use.phase)) {
            if (current_installation != use.phase) {
              current_installation = use.phase;
              installation_frame = local_frame(use.phase);
            }
            if (installation_frame == use.frame)
              if (const auto* commit = std::get_if<ExceptionNodeId>(&commit_origins[class_value.value]))
                result.private_classes.push_back({use.phase, use.frame, *commit});
          }
        }
        if (unresolved_private_write || observed != kFresh) continue;
        use.fresh_private_state = true;
      }
      if (use.use == EnvironmentSlotUse::kCheck) {
        if (sources == kFresh) use.writer = EnvironmentSlotWriter::kAllocation;
        use.unique_write = unique_store(read.value);
      }
      if (sources == static_cast<std::uint8_t>(WriteSource::kSelected))
        use.writer = EnvironmentSlotWriter::kSelected;
      else if (sources == static_cast<std::uint8_t>(WriteSource::kOther))
        use.writer = EnvironmentSlotWriter::kOther;
    }
    installations_before_next_slot();
    if (read_index != reads.size() || next_install != install_reads.size()) return Error::kCorrespondence;
    return finish();
  } catch (Error error) {
    return error;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace abcd::analysis

// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <bit>
#include <unordered_map>

#include "abcd/graph/strong_components.h"
#include "abcd/ir/exception_routes.h"
#include "abcd/native/recover.h"
#include "discovery.h"
#include "scalar_transfer.h"

namespace abcd::native {
using artifact::Stage;
CallIndex::CallIndex(std::span<const artifact::Function> functions,
                     AddressModel model, Target target, Solver solve)
    : functions_(functions), model_(model), target_(target), solve_(solve) {
  addresses_.reserve(functions.size());
  for (std::size_t i = 0; i < functions.size(); ++i) {
    const auto& address = functions[i].start;
    if (auto* section = std::get_if<artifact::SectionOffset>(&address)) {
      if (section->section)
        addresses_.push_back({{section->section, section->offset}, i});
    } else if (model_ != AddressModel::kSections)
      addresses_.push_back(
          {{0, std::get<artifact::VirtualAddress>(address).value}, i});
  }
  if (addresses_.empty()) return;
  auto less = [](const auto& a, const auto& b) {
    return a.location < b.location;
  };
  if (!std::is_sorted(addresses_.begin(), addresses_.end(), less))
    std::sort(addresses_.begin(), addresses_.end(), less);
  std::uint64_t end = 0;
  for (std::size_t i = 0; i < addresses_.size(); ++i) {
    auto& entry = addresses_[i];
    const auto size = functions[entry.index].code.size();
    const auto [domain, start] = entry.location;
    if (i && addresses_[i - 1].location.first != domain) end = 0;
    if (start < end || (i && addresses_[i - 1].location == entry.location)) {
      entry.ambiguous = true;
      addresses_[i - 1].ambiguous = true;
    }
    if (size > UINT64_MAX - start) {
      entry.ambiguous = true;
      end = UINT64_MAX;
    } else
      end = std::max(end, start + size);
  }
  summaries_ = std::make_unique<std::atomic<Summary>[]>(functions.size());
}

namespace {
// Calls never add local successors. Once all local edges are known, use
// the same SSA definitions and solved facts as the ABI stack projection.
std::optional<Failure> ResolveSealedCalls(Flow& flow,
                                          const RegisterRoles& roles,
                                          CallDomain domain) {
  if (!roles.Valid() || roles.size > 32)
    return Failure{0, "invalid_register_roles", Stage::kControl};
  auto reads = ProveRegisterReads(flow, roles, domain);
  for (auto i : flow.calls) {
    auto& point = flow.graph[i];
    auto& op = *point.operation;
    if (!op.register_target) continue;
    auto value = reads.At(i, RegisterFacts::Purpose::kCallTarget);
    if (!value)
      return Failure{point.Word(i) * 4, "unproven_register_target",
                     Stage::kControl};
    if (*value % 4)
      return Failure{point.Word(i) * 4, "misaligned_target", Stage::kControl};
    op.value = *value;
    point.target_observed = true;
  }
  if (flow.NeedsMemoryFacts()) flow.sealed_reads.emplace(std::move(reads));
  return {};
}

// A known value is always in the caller's address domain. For movable
// images we admit only expressions equivariant under translation.
struct RegisterTargets {
  std::array<std::uint64_t, 32> address{};
  std::uint32_t known = 0;
  static JoinResult Join(RegisterTargets& dst, const RegisterTargets& src) {
    auto common = dst.known & src.known;
    for (auto bits = common; bits; bits &= bits - 1) {
      const auto reg = std::countr_zero(bits);
      if (dst.address[reg] != src.address[reg])
        common &= ~(std::uint32_t{1} << reg);
    }
    const bool changed = common != dst.known;
    dst.known = common;
    return {changed, {}};
  }
};

}  // namespace

template <class Graph>
std::optional<Failure> detail::ProveRegisterTargets(FlowStorage<Graph>& flow,
                                                    std::uint64_t start,
                                                    const CodeBase& base,
                                                    artifact::Bytes code,
                                                    const Target& target) {
  const bool fixed = std::holds_alternative<artifact::VirtualAddress>(base);
  const auto& roles = target.roles;
  std::vector<std::size_t> splits;
  std::optional<Failure> decode_error;
  if (!roles.Valid() || roles.size > 32)
    return Failure{0, "invalid_register_roles", Stage::kControl};
  auto transfer = [&](std::size_t i, const Operation& op,
                      RegisterTargets& state) -> std::string_view {
    auto bit = [](unsigned id) {
      return id < 32 ? std::uint32_t{1} << id : 0u;
    };
    auto known = [&](unsigned id) { return (state.known & bit(id)) != 0; };
    if (op.register_target) {
      if (!known(op.left)) return "unproven_register_target";
      const auto address = state.address[op.left];
      auto& point = flow.graph[i];
      if (point.target_observed && op.value != address)
        return "unproven_register_target";
      if (address % 4) return "misaligned_target";
      auto& resolved = *point.operation;
      if (!point.target_observed && op.op == Op::kBranch) {
        if (address >= start && address - start < code.size()) {
          point.target = static_cast<std::size_t>((address - start) / 4);
          decode_error = detail::ExtendFlow(code, target.decode, flow, base,
                                            point.target, &splits);
          if (decode_error) return decode_error->reason;
        } else {
          resolved.op = Op::kTailCall;
          flow.calls.push_back(i);
          flow.has_exit = true;
        }
      }
      // Provisional until every incoming path, including new backedges,
      // has been checked. No call summary is published during discovery.
      resolved.value = address;
      point.target_observed = true;
    }
    if (op.op == Op::kCall) {
      state.known = 0;
      return {};
    }
    if (Branch(op.op) || op.op == Op::kReturn || op.op == Op::kTailCall ||
        op.op == Op::kNop || op.Barrier() || op.op == Op::kAdjustStack)
      return {};
    if (op.memory.Writeback() && !op.memory.stack) state.known &= ~bit(op.left);
    if (op.ConditionalStore()) state.known &= ~bit(op.memory.status);
    if (op.op == Op::kStore || !op.GeneralData()) return {};
    if (op.memory.pair) state.known &= ~bit(op.memory.second);
    if (op.dst == roles.zero || op.dst >= roles.size) return {};
    auto& dst = state.address[op.dst];
    if (op.op == Op::kRelativeAddress && op.symbolic_pc && !op.distance) {
      dst = start + i * 4 + static_cast<std::uint64_t>(op.displacement);
    } else {
      const auto rule = ScalarTransfer::Describe(op, roles);
      const auto available = [&](unsigned reg) {
        return reg == roles.zero || known(reg);
      };
      if (!rule || (!fixed && !ScalarTransfer::PreservesBase(op, roles)) ||
          (rule->count && !available(rule->first)) ||
          (rule->count == 2 && !available(rule->second))) {
        state.known &= ~bit(op.dst);
        return {};
      }
      const auto read = [&](unsigned reg) -> std::uint64_t {
        return reg == roles.zero ? 0 : state.address[reg];
      };
      dst = ScalarTransfer::Evaluate(op, rule->count ? read(rule->first) : 0,
                                     rule->count == 2 ? read(rule->second) : 0);
    }
    state.known |= bit(op.dst);
    return {};
  };
  auto failure =
      detail::Propagate<true>(flow, RegisterTargets{}, RegisterTargets::Join,
                              transfer, Stage::kControl, &splits);
  if (decode_error) return decode_error;
  if (failure) return failure;
  if (!flow.has_exit) return Failure{0, "no_proven_return", Stage::kControl};
  return {};
}
template std::optional<Failure> detail::ProveRegisterTargets(
    FlowStorage<detail::DiscoveryGraph>&, std::uint64_t, const CodeBase&,
    artifact::Bytes, const Target&);
namespace {
// Only recursive components need a second reachability question. A call
// can reach its continuation once its target has some finite return path.
// This is a structural witness, not a termination claim for all inputs.
struct CallFrame {
  std::size_t id;
  Flow flow{};
  std::size_t cursor = 0;
  std::size_t parent = 0, low = 0;
  bool self_edge = false;
  detail::CallEffects effects{};
};

using ActiveCalls = std::unordered_map<std::size_t, std::size_t>;

bool HasReturnPaths(const CallFrame& root, std::span<const CallFrame> frames,
                    const ActiveCalls& active, std::size_t first) {
  struct Position {
    std::size_t member, instruction;
  };
  struct Reachability {
    std::vector<unsigned char> seen;
    std::vector<Position> waiting;
    bool returns = false;
  };
  const auto count = frames.size() + 1 - first;
  std::vector<Reachability> state(count);
  std::vector<Position> work;
  for (std::size_t i = 0; i < count; ++i) work.push_back({i, 0});
  std::size_t remaining = count;
  while (!work.empty()) {
    auto [member, i] = work.back();
    work.pop_back();
    auto& local = state[member];
    if (local.returns) continue;
    const auto slot = first + member;
    const auto& graph = (slot ? frames[slot - 1] : root).flow.graph;
    if (local.seen.empty()) local.seen.resize(graph.size());
    // graph.size() is the continuation of a returning tail call.
    while (i < graph.size()) {
      if (local.seen[i]) break;
      local.seen[i] = 1;
      const auto& point = graph[i];
      const auto op = point.operation->op;
      if (op == Op::kReturn) {
        i = graph.size();
        break;
      }
      if (op == Op::kCall || op == Op::kTailCall) {
        const auto next = op == Op::kCall ? i + 1 : graph.size();
        const auto target = active.find(point.target);
        if (target != active.end()) {
          // An edge to an earlier active component would have lowered
          // this component's root. External callees are already proven.
          if (target->second < first) return false;
          auto& callee = state[target->second - first];
          if (!callee.returns) {
            callee.waiting.push_back({member, next});
            break;
          }
        }
        i = next;
      } else if (op == Op::kBranch) {
        i = point.target;
      } else {
        if (Branch(op)) work.push_back({member, point.target});
        ++i;
      }
    }
    if (i == graph.size()) {
      local.returns = true;
      if (!--remaining) return true;
      work.insert(work.end(), local.waiting.begin(), local.waiting.end());
    }
  }
  return false;
}
}  // namespace

const CallIndex::AddressEntry* CallIndex::FindAddress(Location key) const {
  auto pos = std::lower_bound(addresses_.begin(), addresses_.end(), key,
                              [](const auto& item, const auto& value) {
                                return item.location < value;
                              });
  if (pos == addresses_.end() || pos->location != key || pos->ambiguous)
    return nullptr;
  return &*pos;
}
std::optional<Failure> CallIndex::Resolve(std::size_t index, Flow& flow) const {
  const auto& fixups = functions_[index].calls;
  for (const auto& fixup : fixups) {
    const auto site = fixup.offset / 4;
    if (fixup.offset % 4 || site >= flow.graph.size() ||
        !flow.graph[site].operation ||
        flow.graph[site].operation->op !=
            (fixup.tail ? Op::kTailCall : Op::kCall))
      return Failure{static_cast<std::size_t>(fixup.offset),
                     "invalid_call_fixup", Stage::kControl};
  }
  if (flow.calls.empty()) return {};
  const auto& address = functions_[index].start;
  const auto* section = std::get_if<artifact::SectionOffset>(&address);
  const auto domain = section ? section->section : 0u;
  const auto start = section
                         ? section->offset
                         : std::get<artifact::VirtualAddress>(address).value;
  auto* caller = FindAddress({domain, start});
  if (!caller || caller->index != index)
    return Failure{flow.graph[flow.calls.front()].Word(flow.calls.front()) * 4,
                   "unverified_call_address", Stage::kControl};
  for (auto i : flow.calls) {
    auto& point = flow.graph[i];
    auto& op = *point.operation;
    const auto at = point.Word(i) * 4;
    const auto pc = start + at;  // Entire function checked by the index.
    const auto fixup = std::lower_bound(
        fixups.begin(), fixups.end(), at,
        [](const auto& item, auto offset) { return item.offset < offset; });
    const AddressEntry* callee = nullptr;
    if (op.register_target) {
      callee = FindAddress({domain, op.value});
    } else if (fixup != fixups.end() && fixup->offset == at) {
      if (!section) return Failure{at, "invalid_call_fixup", Stage::kControl};
      callee = FindAddress({fixup->target.section, fixup->target.offset});
      op.relocated_call = true;
    } else {
      const auto destination = detail::RelativeTarget(pc, op.displacement);
      if (!destination)
        return Failure{at, "call_address_overflow", Stage::kControl};
      callee = FindAddress({domain, *destination});
    }
    if (!callee || !functions_[callee->index].refusal.empty())
      return Failure{
          at,
          op.op == Op::kTailCall ? "external_target" : "unresolved_call_target",
          Stage::kControl};
    point.target = callee->index;
    if (functions_[callee->index].preemptible)
      return Failure{at, "preemptible_call_target", Stage::kControl};
    op.symbolic_pc = section != nullptr || model_ == AddressModel::kRebased;
    op.value = op.symbolic_pc ? index : pc + 4;
  }
  return {};
}

void CallIndex::PlanCleanups(std::size_t index, const Flow& flow,
                             detail::CallEffects& effects) const {
  const auto& fn = functions_[index];
  const auto* start = std::get_if<artifact::VirtualAddress>(&fn.start);
  if (!start || model_ != AddressModel::kFixed || !effects.table->verified ||
      fn.fragmented_instructions || !fn.embedded_data.empty() ||
      !fn.calls.empty())
    return;
  const auto& table = *effects.table;
  auto resume = [&](std::uint64_t pc) {
    const auto* it = FindAddress({0, pc});
    if (!it) return false;
    const auto& callee = functions_[it->index];
    return callee.resume_candidate && !callee.preemptible &&
           callee.refusal.empty() && !callee.code.empty();
  };
  auto decode = [&](std::size_t landing,
                    std::size_t slot) -> std::optional<CleanupPath> {
    const auto* row = ir::ExceptionRouteAt(table.frames, landing);
    if (!row || landing % 4 || row->end > fn.code.size() || row->end % 4)
      return {};
    const auto entry = start->value + landing;
    const auto bytes =
        fn.code.subspan(landing, static_cast<std::size_t>(row->end) - landing);
    detail::SparseFlow sparse;
    sparse.graph.SetLimit(bytes.size() / 4);
    if (detail::ExtendFlow<true>(bytes, target_.decode, sparse,
                                 artifact::VirtualAddress{entry}, 0, nullptr) ||
        sparse.has_register_targets || sparse.has_exit || sparse.calls.empty())
      return {};
    // Discovery is relative to the landing point. Keep dense indices for
    // analysis and physical offsets for ownership and resume-link values.
    Flow dense;
    sparse.graph.Compact(dense, sparse.calls);
    CleanupPath path{entry,
                     0,
                     entry + sparse.graph.extent() * 4,
                     row,
                     std::move(dense.graph),
                     sparse.leaders,
                     sparse.instructions,
                     slot,
                     false,
                     {}};
    bool bound = false;
    for (std::size_t i = 0; i < path.graph.size(); ++i) {
      auto& point = path.graph[i];
      if (!point.operation) continue;
      const auto word = point.Word(i) + landing / 4;
      if (word >= flow.graph.size() || flow.graph[word].operation) return {};
      point.original_word = word;
      auto& op = *point.operation;
      // Only graphs with backward edges need an additional exit proof.
      // Ordinary returns and external jumps were rejected at discovery.
      path.has_backward_edge |= Branch(op.op) && point.target <= i;
      if (op.op != Op::kCall) continue;
      const auto pc = start->value + word * 4;
      const auto target = detail::RelativeTarget(pc, op.displacement);
      if (!target || (bound ? *target != path.resume : !resume(*target)))
        return {};
      bound = true;
      path.resume = *target;
      op.op = Op::kResume;
      op.value = pc + 4;
    }
    if (!bound) return {};
    return path;
  };
  for (const auto site : flow.calls) {
    const auto& point = flow.graph[site];
    if (point.operation->op != Op::kCall ||
        summaries_[point.target].load(std::memory_order_relaxed) !=
            Summary::kPrivate)
      continue;
    const auto* route = ir::ExceptionRouteAt(table.routes, site * 4);
    if (!route || !route->target || route->target >= fn.code.size() ||
        !ir::ExceptionRouteAt(table.frames, site * 4))
      continue;
    const auto landing = static_cast<std::size_t>(route->target);
    if (!effects.cleanup) effects.cleanup = std::make_unique<CleanupPlan>();
    auto& paths = effects.cleanup->paths;
    auto it = paths.lower_bound(landing);
    if (it == paths.end() || it->first != landing) {
      if (it != paths.begin() &&
          std::prev(it)->second.end > start->value + landing)
        return;
      auto path = decode(landing, paths.size());
      if (!path || (it != paths.end() && it->second.landing < path->end))
        return;
      it = paths.emplace_hint(it, landing, std::move(*path));
    }
    effects.cleanup->edges.emplace(site, &it->second);
  }
}

Result CallIndex::Recover(std::size_t index) const {
  if (index >= functions_.size())
    return Failure{0, "invalid_function", Stage::kRange};
  // Iterative Tarjan traversal. Completed children of an open component
  // retain their graph until its root closes. Ordinary leaves stay local.
  CallFrame root{index};
  std::vector<CallFrame> frames;
  ActiveCalls active;
  auto at = [&](std::size_t slot) -> CallFrame& {
    return slot ? frames[slot - 1] : root;
  };
  auto enter = [&](CallFrame& frame) -> std::optional<Failure> {
    const auto id = frame.id;
    auto& fn = functions_[id];
    if (!fn.refusal.empty()) return Failure{0, fn.refusal, Stage::kRange};
    CodeBase base;
    if (auto* section = std::get_if<artifact::SectionOffset>(&fn.start)) {
      if (section->section && fn.code.size() <= UINT64_MAX - section->offset)
        base = FunctionBase{id};
    } else if (model_ == AddressModel::kFixed)
      base = std::get<artifact::VirtualAddress>(fn.start);
    else if (model_ == AddressModel::kRebased)
      base = FunctionBase{id};
    if (fn.fragmented_instructions) {
      const auto* address = std::get_if<artifact::VirtualAddress>(&fn.start);
      if (!address || !fn.calls.empty() || !fn.embedded_data.empty())
        return Failure{0, "invalid_fragmented_range", Stage::kRange};
      detail::SparseFlow sparse;
      if (auto failure = detail::DecodeSparse(fn.code, address->value, base,
                                              target_, sparse))
        return failure;
      if (sparse.instructions != fn.fragmented_instructions ||
          sparse.graph.extent() != sparse.graph.size())
        return Failure{0, "fragmented_range_mismatch", Stage::kControl};
      sparse.graph.Compact(frame.flow, sparse.calls);
      frame.flow.instructions = sparse.instructions;
      frame.flow.leaders = sparse.leaders;
      frame.flow.stack_indices = sparse.stack_indices;
      frame.flow.derives_stack = sparse.derives_stack;
      frame.flow.indirect_memory = sparse.indirect_memory;
      frame.flow.has_exit = true;
    } else {
      if (auto failure = DecodeFlow(fn.code, target_.decode, frame.flow, base,
                                    fn.calls, fn.embedded_data))
        return failure;
      if (frame.flow.has_register_targets) {
        const auto* section = std::get_if<artifact::SectionOffset>(&fn.start);
        const auto start =
            section ? section->offset
                    : std::get<artifact::VirtualAddress>(fn.start).value;
        if (std::holds_alternative<std::monostate>(base) ||
            fn.code.size() > UINT64_MAX - start)
          return Failure{0, "unverified_call_address", Stage::kControl};
        const auto failure =
            frame.flow.has_register_jumps
                ? detail::ProveRegisterTargets(frame.flow, start, base, fn.code,
                                               target_)
                : ResolveSealedCalls(
                      frame.flow, target_.roles,
                      {start,
                       std::holds_alternative<artifact::VirtualAddress>(base)});
        if (failure) return failure;
      }
    }
    if (auto failure = Resolve(id, frame.flow)) return failure;
    frame.low = frames.size();
    if (!frame.flow.calls.empty()) active.emplace(id, frame.low);
    return {};
  };
  auto publish = [&](std::size_t id, Summary result) {
    if (summaries_) summaries_[id].store(result, std::memory_order_relaxed);
  };
  std::optional<Failure> route_failure;
  auto reject = [&]() -> Result {
    // Every frame depends on this failed proof. Report at the root call site
    // regardless of whether the callee was solved here or by another reader.
    for (auto& frame : frames) publish(frame.id, Summary::kUnproven);
    publish(root.id, Summary::kUnproven);
    if (route_failure) return *route_failure;
    // A recursive edge may have been deferred before a later call failed.
    // A warm traversal would reject at the first such edge.
    auto site = root.flow.calls[root.cursor - 1];
    for (std::size_t n = 0; n + 1 < root.cursor; ++n) {
      const auto earlier = root.flow.calls[n];
      if (active.contains(root.flow.graph[earlier].target)) {
        site = earlier;
        break;
      }
    }
    return Failure{root.flow.graph[site].Word(site) * 4, "unproven_callee",
                   Stage::kControl};
  };
  if (auto failure = enter(root)) {
    publish(index, Summary::kUnproven);
    return *failure;
  }
  using Step = graph::ComponentStep<std::size_t>;
  auto advance = [&](std::size_t current) -> Step {
    auto& frame = at(current);
    while (frame.cursor < frame.flow.calls.size()) {
      const auto site = frame.flow.calls[frame.cursor++];
      const auto id = frame.flow.graph[site].target;
      // Never wait for an in-progress dependency in another reader.
      const auto summary = summaries_[id].load(std::memory_order_relaxed);
      if (summary == Summary::kPrivateNoAbrupt) continue;
      if (summary == Summary::kPrivate) {
        frame.effects.no_abrupt = false;
        continue;
      }
      if (summary == Summary::kUnproven) return {Step::kReject};
      if (const auto it = active.find(id); it != active.end()) {
        frame.self_edge |= current == it->second;
        return {Step::kActive, it->second};
      }
      frames.push_back(CallFrame{id});
      frames.back().parent = current;
      if (enter(frames.back())) return {Step::kReject};
      return {Step::kChild, frames.size()};
    }
    return {Step::kEnd};
  };
  std::optional<Result> output;
  auto finish = [&](std::size_t current, bool closes, std::size_t& parent) {
    auto& frame = at(current);
    parent = frame.parent;
    frame.effects.table = functions_[frame.id].exceptions.get();
    if (frame.effects.table) PlanCleanups(frame.id, frame.flow, frame.effects);
    auto result = solve_(frame.flow, target_, frame.effects);
    const bool proven =
        frame.effects.private_writes && std::holds_alternative<Source>(result);
    // An open component's ABI contract is conditional on all its members.
    if (!closes) return proven;
    const bool recursive = frame.self_edge || current < frames.size();
    if (recursive &&
        (!proven || !HasReturnPaths(root, frames, active, current)))
      return false;
    if (current && !proven) return false;
    // An abrupt effect propagates to every member of a strongly connected
    // component. Internal calls add no independent source of abrupt effects.
    // Do not expose conditional proofs to another reader.
    bool no_abrupt = true;
    for (auto slot = current; slot <= frames.size(); ++slot)
      no_abrupt &= at(slot).effects.no_abrupt;
    for (auto slot = current; slot <= frames.size(); ++slot) {
      const auto& member = at(slot);
      const auto& table = functions_[member.id].exceptions;
      if (!table) continue;
      for (const auto site : member.flow.calls) {
        const auto& point = member.flow.graph[site];
        if (point.operation->op != Op::kCall) continue;
        const auto offset = point.Word(site) * 4;
        const auto* route = table->verified
                                ? ir::ExceptionRouteAt(table->routes, offset)
                                : nullptr;
        if (route && (!route->target || no_abrupt)) continue;
        // A may-fault caller can still have a non-throwing callee.
        if (route && !active.contains(point.target) &&
            summaries_[point.target].load(std::memory_order_relaxed) ==
                Summary::kPrivateNoAbrupt)
          continue;
        if (route && member.effects.FrameVerified(site) &&
            member.effects.cleanup &&
            member.effects.cleanup->edges.contains(site))
          continue;
        if (!current && !recursive)
          route_failure =
              Failure{offset,
                      !table->verified ? "unverified_exception_table"
                      : !route         ? "uncovered_exception_call"
                      : !member.effects.FrameVerified(site)
                          ? "unverified_unwind_frame"
                          : "unmodeled_exception_cleanup",
                      Stage::kControl};
        return false;
      }
    }
    if (current) at(parent).effects.no_abrupt &= no_abrupt;
    const auto summary = !proven     ? Summary::kUnproven
                         : no_abrupt ? Summary::kPrivateNoAbrupt
                                     : Summary::kPrivate;
    for (auto slot = current; slot <= frames.size(); ++slot) {
      const auto id = at(slot).id;
      publish(id, summary);
      if (current) active.erase(id);
    }
    if (!current)
      output.emplace(std::move(result));
    else
      frames.resize(current - 1);
    return true;
  };
  // Active slots are discovery numbers. Retired suffixes can be reused.
  if (!graph::VisitComponentTree(
          std::size_t{0}, advance, [](auto slot) { return slot; },
          [&](auto slot) -> auto& { return at(slot).low; }, finish))
    return reject();
  return std::move(*output);
}
}  // namespace abcd::native

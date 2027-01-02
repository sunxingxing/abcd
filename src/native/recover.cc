// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/recover.h"

#include <algorithm>
#include <iterator>
#include <map>

#include "abcd/graph/value_dependents.h"
#include "condition_values.h"
#include "discovery.h"
#include "scalar_transfer.h"

namespace abcd::native {
void detail::ProveMappingReturns(const Flow& flow, const RegisterRoles& roles, unsigned status_register,
                               std::span<artifact::MappingRequest> requests) {
  using Request = artifact::MappingRequest;
  using Outcome = Request::ReturnOutcome;
  if (status_register >= roles.size || status_register >= 32 || status_register == roles.zero ||
      requests.empty())
    return;

  // Track the latest request only. Re-execution creates a fresh status,
  // invalidating every old copy even if its physical request site is equal.
  struct State {
    Request* request = nullptr;
    std::uint32_t copies = 0;
    Outcome outcome = Outcome::kUnknown;
    bool Holds(unsigned reg) const { return reg < 32 && (copies & (1u << reg)); }
    // A normalized value equals the raw response on nonnegative paths
    // and zero on negative paths. These masks are must facts at joins.
    enum class Sign { kUnknown, kNegative, kNonnegative };
    std::uint32_t zeros = 0, normalized = 0;
    bool compared = false;
    Sign sign = Sign::kUnknown;
    bool Mapping() const { return request && request->action == Request::Action::kMap; }
    bool operator==(const State&) const = default;

    Sign WhenTrue(unsigned condition) const {
      if (!compared || condition >= conditions.size()) return Sign::kUnknown;
      // CMP raw,#0 has C=1,V=0. Require agreement for both zero and
      // positive responses, including conditions expressed through N/V.
      const auto mask = conditions[condition];
      const bool negative = mask & Tuple(10);
      if (negative == bool(mask & Tuple(2)) || negative == bool(mask & Tuple(6)))
        return Sign::kUnknown;
      return negative ? Sign::kNegative : Sign::kNonnegative;
    }

    void Restrict(Sign domain) {
      sign = domain;
      if (sign == Sign::kNegative) normalized |= zeros;
      if (sign == Sign::kNonnegative) normalized |= copies;
    }

    void MapStep(const Operation& op, unsigned zero) {
      if (op.op == Op::kSub && op.GeneralData() && op.flags && op.dst == zero &&
          op.bits == 64 && op.immediate && !op.value) {
        compared = Holds(op.left);
        return;
      }
      if (!op.GeneralData() || op.dst >= 32 || op.flags ||
          (op.op != Op::kConstant && !op.RegisterMove(zero) && op.op != Op::kSelect)) {
        *this = {};
        return;
      }
      if (op.dst == zero) return;
      const auto is_zero = [&](unsigned reg) {
        return reg == zero || (reg < 32 && (zeros & (1u << reg)));
      };
      const auto bit = 1u << op.dst;
      const bool copy = op.bits == 64 && op.RegisterMove(zero) && op.right < 32;
      const bool raw = copy && Holds(op.right);
      const bool clear = (copy && is_zero(op.right)) || (op.op == Op::kConstant && !op.value);
      bool adjusted = copy && (normalized & (1u << op.right));
      if (op.op == Op::kSelect && op.bits == 64) {
        const auto test = WhenTrue(op.condition);
        adjusted = (test == Sign::kNonnegative && Holds(op.left) && is_zero(op.right)) ||
                   (test == Sign::kNegative && Holds(op.right) && is_zero(op.left));
      }
      copies = (copies & ~bit) | (raw ? bit : 0);
      zeros = (zeros & ~bit) | (clear ? bit : 0);
      normalized = (normalized & ~bit) | (adjusted ? bit : 0);
      Restrict(sign);
    }
  };
  const auto join = [](State& current, const State& incoming) {
    const auto old = current;
    if (current.request != incoming.request) {
      current = {};
    } else {
      current.copies &= incoming.copies;
      current.zeros &= incoming.zeros;
      current.normalized &= incoming.normalized;
      current.compared &= incoming.compared;
      if (current.sign != incoming.sign) current.sign = State::Sign::kUnknown;
      if (current.outcome != incoming.outcome) current.outcome = Outcome::kUnknown;
    }
    return JoinResult{current != old, {}};
  };
  std::optional<State> returned;
  auto transfer = [&](std::size_t site, const Operation& op, State& state) -> std::string_view {
    if (op.op == Op::kReturn || op.op == Op::kTailCall) {
      // A tail target may return without any validated result contract.
      if (!op.PlainReturn()) state = {};
      if (returned) join(*returned, state);
      else returned = state;
    } else if (op.EnvironmentTransfer() || op.op == Op::kCall) {
      state = {};
      if (op.op != Op::kSupervisorCall) return {};
      const auto offset = flow.graph[site].Word(site) * 4;
      const auto it = std::ranges::lower_bound(requests, offset, {}, &Request::offset);
      if (it != requests.end() && it->offset == offset)
        state = {&*it, 1u << status_register};
    } else if (state.Mapping()) {
      if (!Branch(op.op) && !op.PreservesRegisterFile()) state.MapStep(op, roles.zero);
    } else if (state.copies && !Branch(op.op) && !op.PreservesRegisterFile()) {
      // Only exact full-width copies can carry a pending test. Losing a
      // register after the test does not undo the historical syscall result.
      if (op.GeneralData() && op.dst < 32 &&
          (op.op == Op::kConstant || op.RegisterMove(roles.zero))) {
        const bool copy = op.bits == 64 && op.RegisterMove(roles.zero) &&
                          op.dst != roles.zero && state.Holds(op.right);
        state.copies &= ~(1u << op.dst);
        if (copy) state.copies |= 1u << op.dst;
      } else {
        state.copies = 0;
      }
    }
    return {};
  };
  const auto edge = [](const Operation& op, ir::FlowEdgeKind kind, State& state) {
    if (state.Mapping()) {
      using Sign = State::Sign;
      auto test = Sign::kUnknown;
      if (op.op == Op::kConditional) test = state.WhenTrue(op.condition);
      if ((op.op == Op::kBitSet || op.op == Op::kBitClear) && op.value == 63 && state.Holds(op.left))
        test = op.op == Op::kBitSet ? Sign::kNegative : Sign::kNonnegative;
      if (test != Sign::kUnknown) {
        const bool negative = (test == Sign::kNegative) == (kind == ir::FlowEdgeKind::kTaken);
        state.Restrict(negative ? Sign::kNegative : Sign::kNonnegative);
      }
      return;
    }
    if ((op.op != Op::kZero && op.op != Op::kNonzero) || op.bits != 64 || !state.Holds(op.left))
      return;
    const bool zero = (op.op == Op::kZero) == (kind == ir::FlowEdgeKind::kTaken);
    state.outcome = zero ? Outcome::kSucceeded : Outcome::kFailed;
  };
  if (Propagate(flow, State{}, join, transfer, artifact::Stage::kControl, nullptr, edge)) return;
  if (!returned || !returned->request) return;
  if (!returned->Mapping()) {
    returned->request->on_normal_return = returned->outcome;
    return;
  }
  using Value = Request::ReturnedValue;
  if (returned->Holds(status_register))
    returned->request->result_on_normal_return = Value{status_register, Value::Transform::kIdentity};
  else if (returned->normalized & (1u << status_register))
    returned->request->result_on_normal_return = Value{status_register, Value::Transform::kNegativeToZero};
}

std::vector<ir::MemoryRange>& detail::ParameterWrites::Ranges(unsigned slot) {
  const auto found = std::ranges::find(groups, slot, &ParameterWriteRanges::slot);
  if (found != groups.end()) return found->bytes;
  return groups.emplace_back(ParameterWriteRanges{slot, {}}).bytes;
}

void detail::ParameterWrites::Observe(std::size_t site, const Operation& op,
                                      std::uint32_t available, const RegisterFacts& reads,
                                      const RegisterRoles& roles) {
  if (inputs == UINT32_MAX) return;
  const auto previous = std::exchange(inputs, UINT32_MAX);
  const auto dynamic = op.WritesMemory() ? op.RuntimeAccessEnvelope() : std::nullopt;
  // Observe sees the pre-transfer ABI state. AccessDisplacement excludes
  // the post-index increment. Later sites need fresh base provenance.
  const bool advances = op.op == Op::kStore && PlainWriterUpdate(op);
  const bool structure = op.op == Op::kStore && op.PlainStructureTransfer();
  const bool indexed_store = op.op == Op::kStore && op.memory.mode == AddressMode::kRegisterOffset &&
                             op.ReadingFieldAccess();
  if (!indexed_store && !structure && !op.PlainFieldStore() && !advances && (!dynamic || op.memory.Writeback()))
    return;
  const bool indexed_address = op.memory.Indexed() && !structure;
  auto base = op.left;
  std::uint64_t displacement = 0;
  if (base >= 32 || !(available & (1u << base)) || indexed_address) {
    // Never drop a dynamic term or mistake a physical index for zero.
    const auto& uses = reads.address_uses;
    const auto use = std::ranges::lower_bound(uses, site, {}, &AddressUse::site);
    if (use == uses.end() || use->site != site || use->index.width || use->input >= 32) return;
    base = use->input;
    displacement = use->displacement;
    if (indexed_address && !use->folded_offset) {
      // Keep disjoint alternatives separate. A failed translation revokes
      // the whole footprint, including any earlier successful intervals.
      const auto bits = reads.PartialIndex(site);
      if (indexed_store && bits && AddressProjection::CheckIndexedTransfer(
              op, roles, std::bit_cast<std::int64_t>(displacement), *bits, [&](ir::MemoryRange range) {
                Ranges(base).push_back(range);
                return true;
              }))
        inputs = previous | (1u << base);
      return;
    }
  }
  if (base >= 32) return;
  const auto range = dynamic ? dynamic->Translated(std::bit_cast<std::int64_t>(displacement))
                             : ir::MemoryRange::Project(op.AccessDisplacement(displacement),
                                                        op.TransferSequence());
  if (!range) return;
  Ranges(base).push_back(*range);
  inputs = previous | (1u << base);
}

void detail::ParameterWrites::Forward(const StateCall& call, std::size_t offset,
                                      std::span<const artifact::AddressArgument> all_arguments) {
  // ProjectAddressArguments emits physical call order. Even two jumps to
  // the same function can pass different expressions in the same slot.
  const auto arguments = std::ranges::equal_range(all_arguments, offset, {},
                                                  &artifact::AddressArgument::offset);
  // A missing input revokes the entire proof, even when another slot
  // maps to the same caller argument and would give the same output mask.
  auto projected = std::exchange(inputs, UINT32_MAX);
  if (projected == UINT32_MAX) return;
  auto append = [&](unsigned slot, std::span<const ir::MemoryRange> ranges) {
    const auto arg = std::ranges::find(arguments, slot, &artifact::AddressArgument::argument);
    if (arg == arguments.end() || !arg->write || arg->index.width || arg->base >= 32) return false;
    auto& bytes = Ranges(arg->base);
    for (const auto range : ranges) {
      const auto translated = range.Translated(arg->displacement);
      if (!translated) return false;
      bytes.push_back(*translated);
    }
    projected |= 1u << arg->base;
    return true;
  };
  if (call.parameter_writes.empty()) {
    const auto single = call.FixedStoreRange();
    if (!single || !append(std::countr_zero(call.inputs.writes), {&*single, 1})) return;
  } else {
    for (const auto& group : call.parameter_writes)
      if (!append(group.slot, group.bytes)) return;
  }
  inputs = projected;
}

std::vector<ParameterWriteRanges> detail::ParameterWrites::Finish() && {
  // Local sites and translated groups can interleave in either order.
  // Sort once per input instead of inserting into the middle on each visit.
  for (auto& group : groups) {
    auto& bytes = group.bytes;
    if (bytes.size() < 2) continue;
    if (!std::ranges::is_sorted(bytes, {}, &ir::MemoryRange::begin))
      std::ranges::sort(bytes, {}, &ir::MemoryRange::begin);
    std::vector<ir::MemoryRange> merged;
    for (const auto range : bytes) ir::IncludeRange(merged, range);
    bytes = std::move(merged);
  }
  return std::move(groups);
}

namespace {
// Both consumers walk physical sites in order, each with its own cursor.
// A diagnostic destination must never create a public argument or role.
void AppendAddressArguments(const RegisterFacts& facts, std::vector<RegisterFacts::Read>::const_iterator& read,
                            std::uint32_t inputs, const StateCall& call, std::size_t offset,
                            std::vector<artifact::AddressArgument>& arguments,
                            artifact::ParameterRoles* roles = nullptr) {
  using Purpose = RegisterFacts::Purpose;
  const auto end = facts.reads.end();
  // Within a site, operand reads follow ascending register order. Advance
  // across both lists once, ignoring frame arguments and unrelated uses.
  auto origin = [&](std::size_t site, unsigned slot) -> std::optional<RegisterFacts::ArgumentExpression> {
    for (; read != end && read->instruction <= site; ++read) {
      if (read->instruction != site || read->argument < slot ||
          (read->purpose != Purpose::kForwardedAddress && read->purpose != Purpose::kDerivedArgument))
        continue;
      if (read->argument > slot) break;
      if (read->purpose == Purpose::kDerivedArgument)
        return facts.entry_addresses[read->value];
      return RegisterFacts::ArgumentExpression{static_cast<unsigned>(read->value), 0, {}};
    }
    return {};
  };
  auto bit = [](unsigned reg) { return reg < 32 ? std::uint32_t{1} << reg : 0u; };
  for (auto mask = call.inputs.Registers() & inputs; mask; mask &= mask - 1) {
    const auto slot = static_cast<unsigned>(std::countr_zero(mask));
    const auto from = bit(slot);
    RegisterFacts::ArgumentExpression expression{slot, 0, {}};
    if (!(call.retained & from)) {
      const auto value = origin(call.site, slot);
      if (!value) continue;
      expression = *value;
    }
    const auto& [base, displacement, index] = expression;
    if (!(inputs & bit(base)) || (index.width && !(inputs & bit(index.input)))) continue;
    arguments.push_back({offset, slot, base, displacement, index,
                         bool(call.inputs.reads & from), bool(call.inputs.writes & from),
                         bool(call.inputs.indexed & from)});
    if (roles) {
      roles->addresses |= bit(base);
      if (index.width) roles->indices |= bit(index.input);
    }
  }
}
}  // namespace

void detail::CheckedReturns::Project(const Flow& flow, const RegisterFacts& reads,
                                     const RegisterRoles& roles, std::uint32_t inputs, std::span<const StateCall> calls,
                                     std::span<const artifact::AddressArgument> arguments) {
  writes.reserve(sites.size());
  auto read = reads.reads.begin();
  std::vector<artifact::AddressArgument> destinations;
  for (auto& [site, checked] : sites) {
    auto& evidence = checked.evidence;
    if (evidence.saves.empty()) continue;
    ParameterWrites footprint;
    if (evidence.through_call) {
      const auto call = std::ranges::lower_bound(calls, site, {}, &StateCall::site);
      const bool bound = call != calls.end() && call->site == site && call->observed;
      if (bound && flow.graph[site].operation->PlainDirectCall()) {
        footprint.Forward(*call, evidence.offset, arguments);
      } else if (!checked.raw_writes.empty() || (bound && flow.BoundRegisterCall(flow.graph[site]))) {
        StateCall raw{site, {}};
        raw.retained = checked.available;
        raw.parameter_writes = checked.raw_writes;
        for (const auto& group : raw.parameter_writes)
          if (group.slot < 32) raw.inputs.writes |= 1u << group.slot;
        const auto& writer = checked.raw_writes.empty() ? *call : raw;
        destinations.clear();
        AppendAddressArguments(reads, read, inputs, writer, evidence.offset, destinations);
        footprint.Forward(writer, evidence.offset, destinations);
      }
    } else {
      footprint.Observe(site, *flow.graph[site].operation, checked.available, reads, roles);
    }
    if (footprint.inputs && footprint.inputs != UINT32_MAX && !(footprint.inputs & ~inputs))
      for (const auto& group : std::move(footprint).Finish())
        for (const auto& bytes : group.bytes)
          evidence.writes.push_back({group.slot, bytes.begin, bytes.end});
    writes.push_back(std::move(evidence));
  }
}

// ABI transfer proves untouched slots. The sealed register graph supplies
// copies and translated values. A prepass for indirect calls may have asked
// about more operands, so intersect with the actual callee at this site.
std::vector<artifact::AddressArgument> detail::ProjectAddressArguments(
    const Flow& flow, const RegisterFacts& facts, std::uint32_t inputs,
    const ControlLayout& layout, artifact::ParameterRoles& roles, ParameterWrites* writes) {
  std::vector<artifact::AddressArgument> arguments;
  arguments.reserve(layout.state_calls.size());
  auto read = facts.reads.begin();
  for (const auto& call : layout.state_calls) {
    const auto& point = flow.graph[call.site];
    const bool project = writes && !call.preserves_caller_frame && writes->inputs != UINT32_MAX;
    if (!call.observed || !point.operation || !point.operation->PlainDirectCall()) {
      if (project) writes->inputs = UINT32_MAX;
      continue;
    }
    // A raw adapter's destinations are ABI evidence, not a named layout.
    // Consume them at this site before exposing arguments to field analysis.
    const bool footprint_only = !call.normal.bits && !call.parameter_writes.empty();
    if (footprint_only && !project) continue;
    const auto first = arguments.size();
    if (call.index_width && call.index_input < 32 && layout.stateful.Reads(call.site, call.index_input))
      roles.indices |= std::uint32_t{1} << call.index_input;
    AppendAddressArguments(facts, read, inputs, call, point.Word(call.site) * 4, arguments,
                           footprint_only ? nullptr : &roles);
    if (project)
      writes->Forward(call, point.Word(call.site) * 4, std::span{arguments}.subspan(first));
    if (footprint_only) arguments.resize(first);
  }
  return arguments;
}

Decoded DecodeWord(artifact::Bytes code, std::size_t at, const Decoder& decode) {
  if (at > code.size() || code.size() - at < 4)
    return Failure{at, "instruction_extent", artifact::Stage::kControl};
  std::uint32_t word = 0;
  for (unsigned j = 0; j < 4; ++j)
    word |= std::uint32_t{code[at + j]} << (8 * j);
  return decode(word, at);
}

std::optional<Failure> detail::DecodeSparse(artifact::Bytes code,
                                            std::uint64_t address,
                                            const CodeBase& base,
                                            const Target& target,
                                            SparseFlow& flow) {
  if (code.empty() || code.size() % 4 || code.size() > UINT64_MAX - address ||
      std::holds_alternative<std::monostate>(base))
    return Failure{0, "invalid_fragmented_range", artifact::Stage::kRange};
  flow.graph.SetLimit(code.size() / 4);
  if (auto failure = ExtendFlow(code, target.decode, flow, base, 0, nullptr))
    return failure;
  if (flow.has_register_targets)
    return ProveRegisterTargets(flow, address, base, code, target);
  if (!flow.has_exit)
    return Failure{0, "no_proven_return", artifact::Stage::kControl};
  return {};
}

static bool DisjointWindows(std::span<const artifact::CodeWindow> windows) {
  std::uint64_t previous_end = 0;
  for (const auto& window : windows) {
    if (window.address < previous_end || window.address % 4 ||
        window.bytes.empty() || window.bytes.size() % 4 ||
        window.bytes.size() > UINT64_MAX - window.address)
      return false;
    previous_end = window.address + window.bytes.size();
  }
  return true;
}

static std::optional<std::uint64_t> DiscoveryTarget(const Point& point, std::uint64_t pc) {
  const auto& call = *point.operation;
  if (call.op != Op::kCall && call.op != Op::kTailCall) return {};
  if (!call.register_target) return detail::RelativeTarget(pc, call.displacement);
  if (!point.target_observed) return {};
  return call.value;
}

namespace {
using Windows = std::span<const artifact::CodeWindow>;

artifact::Bytes WindowAt(Windows windows, std::uint64_t address) {
  if (address % 4) return {};
  const auto after = std::ranges::upper_bound(windows, address, {}, &artifact::CodeWindow::address);
  if (after == windows.begin()) return {};
  const auto& window = *std::prev(after);
  const auto offset = address - window.address;
  return offset < window.bytes.size() ? window.bytes.subspan(offset) : artifact::Bytes{};
}

struct CallExpansion {
  Windows available;
  std::vector<artifact::CodeWindow> children{};
  std::vector<artifact::Evidence> evidence{};
};

bool WitnessesEntry(const Point& point) {
  const auto& op = *point.operation;
  return op.op == Op::kCall && (op.PlainDirectCall() ||
      (op.register_target && point.target_observed && !op.AuthenticatesTarget()));
}

std::vector<DeclaredRange> DiscoverRanges(
    std::span<const artifact::CodeWindow> windows, std::span<const artifact::Function> established,
    std::span<const artifact::CodeWindow> executable, const Target& machine, AddressModel model,
    CallExpansion* expansion) {
  if (windows.empty() || model == AddressModel::kSections || !DisjointWindows(windows) ||
      !std::ranges::is_sorted(executable, {}, &artifact::CodeWindow::address)) return {};
  struct Entry {
    bool valid;
    std::optional<std::size_t> window;
    std::size_t bytes;
  };
  std::map<std::uint64_t, Entry> entries;
  auto declare = [&](std::uint64_t address, Entry entry) {
    auto [it, fresh] = entries.emplace(address, entry);
    if (!fresh) {
      it->second.valid = false;
      it->second.bytes = std::max(it->second.bytes, entry.bytes);
    }
  };
  for (const auto& fn : established)
    if (const auto* start = std::get_if<artifact::VirtualAddress>(&fn.start))
      declare(start->value, {fn.refusal.empty() && !fn.code.empty() && !(start->value % 4) &&
                             !(fn.code.size() % 4), {}, fn.code.size()});
  for (std::size_t i = 0; i < windows.size(); ++i)
    declare(windows[i].address, {true, i, windows[i].bytes.size()});
  // Previously discovered entry ranges can coexist with declarations
  // in a stripped executable. Never append an overlapping window.
  std::uint64_t end = 0;
  for (auto it = entries.begin(); it != entries.end(); ++it) {
    auto& [start, entry] = *it;
    const auto next = std::next(it);
    if (start < end || (next != entries.end() && entry.bytes > next->first - start))
      entry.valid = false;
    if (entry.bytes > UINT64_MAX - start) {
      entry.valid = false;
      end = UINT64_MAX;
    } else {
      end = std::max(end, start + entry.bytes);
    }
    entry.bytes = end - start;
  }

  // An ordinary direct call has a local continuation even if its
  // implementation is missing. Require a file-backed executable target
  // outside all declared ranges. Never seed a function from this test.
  auto external_call = [&](const Operation& call, std::uint64_t target) {
    if (call.op != Op::kCall || call.register_target || target % 4) return false;
    const auto next = entries.upper_bound(target);
    if (next != entries.begin()) {
      const auto& [start, owner] = *std::prev(next);
      if (target - start < owner.bytes) return false;
    }
    return WindowAt(executable, target).size() >= 4;
  };

  struct Dependency { std::size_t target, caller; bool direct; };
  std::vector<Dependency> dependencies;
  std::vector<std::size_t> rejected;
  std::vector<DeclaredRange> ranges;
  std::vector<bool> linked(windows.size());
  struct Request { std::uint64_t address; std::size_t caller; bool direct; };
  std::vector<Request> requests;
  auto reject = [&](std::size_t id) {
    if (ranges[id].bytes) {
      ranges[id].bytes = 0;
      rejected.push_back(id);
    }
  };
  // Finish a whole generation before assigning its free suffixes. Descending
  // insertion fixes the next upper bound before a new window is borrowed.
  auto expand = [&] {
    std::ranges::sort(requests, std::greater{}, &Request::address);
    for (auto [address, caller, direct] : requests) {
      auto next = entries.lower_bound(address);
      if (next == entries.end() || next->first != address) {
        auto bytes = WindowAt(expansion->available, address);
        if (next != entries.begin()) {
          const auto& [before, previous] = *std::prev(next);
          if (address - before < previous.bytes) bytes = {};
        }
        if (bytes.empty()) {
          reject(caller);
          continue;
        }
        if (next != entries.end() && next->first - address < bytes.size())
          bytes = bytes.first(next->first - address);
        next = entries.emplace_hint(next, address, Entry{true, linked.size(), bytes.size()});
        expansion->children.push_back({address, bytes});
        linked.push_back(true);
      }
      dependencies.push_back({*next->second.window, caller, direct});
    }
    requests.clear();
  };
  for (std::size_t i = 0; i < linked.size(); ++i) {
    const auto [address, bytes] = i < windows.size() ? windows[i] : expansion->children[i - windows.size()];
    const CodeBase anchor = model == AddressModel::kFixed
                                ? CodeBase{artifact::VirtualAddress{address}}
                                : CodeBase{FunctionBase{0}};
    detail::SparseFlow flow;
    auto& owner = entries.at(address);
    bool valid = owner.valid && !detail::DecodeSparse(bytes, address, anchor, machine, flow);
    const auto words = flow.graph.extent();
    // Never split or rescan a traversed interval, even on failure.
    if (expansion && owner.valid) owner.bytes = words * 4;
    const auto before = requests.size();
    if (valid) {
      for (auto site : flow.calls) {
        const auto& point = flow.graph[site];
        const auto target = DiscoveryTarget(point, address + site * 4);
        const auto dest = target ? entries.find(*target) : entries.end();
        const auto& call = *point.operation;
        if (dest == entries.end() && expansion && target && WitnessesEntry(point)) {
          requests.push_back({*target, i, !call.register_target});
          linked[i] = true;
          continue;
        }
        if (dest == entries.end() && target && external_call(call, *target)) {
          linked[i] = true;
          continue;
        }
        if (dest == entries.end() || !dest->second.valid) {
          valid = false;
          break;
        }
        if (*target == address) continue;
        // A tail cannot supply the missing path to a derived entry.
        if (dest->second.window && *dest->second.window >= windows.size() && !WitnessesEntry(point)) {
          valid = false;
          break;
        }
        linked[i] = true;
        if (dest->second.window) dependencies.push_back({*dest->second.window, i, !call.register_target});
      }
    }
    ranges.push_back({i, valid ? words * 4 : 0, words == flow.instructions ? 0 : flow.instructions});
    if (!valid) {
      requests.resize(before);
      rejected.push_back(i);
    }
    if (i + 1 == linked.size() && !requests.empty()) expand();
  }
  // Every root has independent entry evidence. Only an invalid extent
  // or an unresolved edge withdraws a range, including through a cycle.
  if (!rejected.empty() && !dependencies.empty()) {
    graph::ValueDependents<std::size_t> callers(ranges.size(), std::span<const Dependency>(dependencies),
        [](const auto& edge) { return edge.target; }, [](const auto& edge) { return edge.caller; },
        *std::pmr::get_default_resource());
    for (std::size_t i = 0; i < rejected.size(); ++i)
      for (auto caller : callers.Users(rejected[i])) reject(caller);
  }
  // A valid implementation alone is not entry evidence. After revocation
  // an entire mutually recursive component may have lost its last witness.
  if (ranges.size() > windows.size() && !rejected.empty()) {
    graph::ValueDependents<std::size_t> callees(ranges.size(), std::span<const Dependency>(dependencies),
        [](const auto& edge) { return edge.caller; }, [](const auto& edge) { return edge.target; },
        *std::pmr::get_default_resource());
    std::vector<bool> reached(ranges.size());
    std::vector<std::size_t> work;
    for (std::size_t i = 0; i < windows.size(); ++i)
      if (ranges[i].bytes) work.push_back(i);
    for (std::size_t i = 0; i < work.size(); ++i)
      for (auto target : callees.Users(work[i]))
        if (target >= windows.size() && !reached[target]) {
          reached[target] = true;
          work.push_back(target);
        }
    for (std::size_t i = windows.size(); i < ranges.size(); ++i)
      if (!reached[i]) ranges[i].bytes = 0;
  }
  if (expansion && !expansion->children.empty()) {
    // Classify only after removing unsupported cycles. A rejected direct
    // caller must not upgrade the evidence of a surviving register call.
    expansion->evidence.resize(expansion->children.size(), artifact::Evidence::kRegisterCall);
    for (const auto& edge : dependencies)
      if (edge.direct && edge.target >= windows.size() && ranges[edge.caller].bytes)
        expansion->evidence[edge.target - windows.size()] = artifact::Evidence::kDirectCall;
  }
  // Keep previously independent symbol IDs stable.
  std::vector<DeclaredRange> accepted;
  for (bool dependent : {false, true})
    for (const auto& range : ranges)
      if (range.bytes && linked[range.window] == dependent) accepted.push_back(range);
  return accepted;
}
}  // namespace

std::vector<DeclaredRange> DiscoverDeclaredRanges(
    Windows windows, std::span<const artifact::Function> established, Windows executable,
    const Target& machine, AddressModel model) {
  return DiscoverRanges(windows, established, executable, machine, model, nullptr);
}

std::vector<artifact::Function> DiscoverCalledFunctions(
    std::span<const artifact::CodeWindow> windows, std::span<const artifact::Function> established,
    const Target& machine, AddressModel model) {
  using artifact::Evidence;
  if (windows.empty() || model == AddressModel::kSections || !DisjointWindows(windows)) return {};
  struct Candidate { artifact::Bytes bytes; Evidence evidence; };
  std::map<std::uint64_t, Candidate> targets;
  for (const auto& fn : established) {
    const auto* start = std::get_if<artifact::VirtualAddress>(&fn.start);
    if (!start || (fn.evidence != Evidence::kDefinedFunction && fn.evidence != Evidence::kFrameRange) ||
        !fn.refusal.empty() || fn.code.empty() || start->value % 4 || fn.code.size() % 4 ||
        fn.code.size() > UINT64_MAX - start->value || !fn.calls.empty() ||
        !fn.embedded_data.empty() || fn.fragmented_instructions) continue;
    // Only follow physical local successors. A final BL still has a
    // target even if its continuation is outside this caller's extent.
    const CodeBase base = model == AddressModel::kFixed ? CodeBase{*start} : CodeBase{FunctionBase{0}};
    detail::SparseFlow flow;
    flow.graph.SetLimit(fn.code.size() / 4);
    ReadingLimits limits;
    if (detail::ExtendFlow(fn.code, machine.decode, flow, base, 0, nullptr, &limits)) continue;
    // Growing the graph can reveal new calls, but a failed proof can
    // leave provisional targets in it. Retain only the original direct
    // observations in that case. A missing continuation cannot be walked.
    const auto initial = flow.calls.size();
    const bool proven = flow.has_register_targets && !limits.first &&
        !detail::ProveRegisterTargets(flow, start->value, base, fn.code, machine);
    for (auto site : std::span(flow.calls).first(proven ? flow.calls.size() : initial)) {
      const auto& point = flow.graph[site];
      const bool indirect = point.operation->register_target;
      if ((indirect && !proven) || !WitnessesEntry(point)) continue;
      const auto address = DiscoveryTarget(point, start->value + site * 4);
      if (!address || *address % 4) continue;
      const auto bytes = WindowAt(windows, *address);
      if (bytes.empty()) continue;
      auto [it, inserted] = targets.try_emplace(*address, Candidate{bytes, Evidence::kRegisterCall});
      if (!indirect) it->second.evidence = Evidence::kDirectCall;
    }
  }
  // All observed entries are boundaries, even if a later proof fails.
  // Outgoing transfers must close over the verified declarations or
  // the surviving call graph.
  std::vector<artifact::CodeWindow> candidates;
  candidates.reserve(targets.size());
  for (const auto& [address, candidate] : targets) {
    if (!candidates.empty()) {
      auto& previous = candidates.back();
      if (previous.bytes.size() > address - previous.address)
        previous.bytes = previous.bytes.first(address - previous.address);
    }
    candidates.push_back({address, candidate.bytes});
  }
  CallExpansion expansion{windows};
  const auto ranges = DiscoverRanges(candidates, established, {}, machine, model, &expansion);
  std::vector<artifact::Function> result;
  result.reserve(ranges.size());
  for (const auto& range : ranges) {
    const auto& window = range.window < candidates.size() ? candidates[range.window]
        : expansion.children[range.window - candidates.size()];
    const auto evidence = range.window < candidates.size() ? targets.at(window.address).evidence
        : expansion.evidence[range.window - candidates.size()];
    result.push_back({artifact::VirtualAddress{window.address}, evidence, {},
                      window.bytes.first(range.bytes), {}});
    result.back().fragmented_instructions = range.fragmented_instructions;
  }
  return result;
}

bool ObserveEntryWindow(artifact::Bytes window, const Decoder& observe) {
  if (!observe || window.empty() || window.size() % 4) return false;
  detail::SparseFlow flow;
  flow.graph.SetLimit(window.size() / 4);
  ReadingLimits::Stops cuts;
  ReadingLimits limits{cuts};
  return !detail::ExtendFlow(window, observe, flow, CodeBase{FunctionBase{0}}, 0, nullptr, &limits) &&
         !limits.disabled_offset;
}

void CallIndex::RecoverCalledPrefixes(std::span<const artifact::CodeWindow> windows,
                                      std::span<const artifact::VirtualAddress> targets,
                                      const artifact::VisitCalledPrefix& visit,
                                      const artifact::VisitInertSpan& inert,
                                      const artifact::VisitProfilePrefix& conditional,
                                      const EntryDecoder& replay,
                                      const artifact::IsDirectDestination& direct,
                                      const EntryDecoder& combined) const {
  if (model_ == AddressModel::kSections || (windows.empty() && !direct) || !DisjointWindows(windows)) return;
  for (std::size_t i = 0; i < targets.size(); ++i)
    if (targets[i].value % 4 || (i && targets[i - 1].value >= targets[i].value)) return;

  // Sweep the final index, including discovered ranges and ambiguous
  // overlaps. A rejected destination still bounds its predecessor.
  auto next = addresses_.begin();
  std::uint64_t occupied = 0;
  for (std::size_t i = 0; i < targets.size(); ++i) {
    const auto address = targets[i].value;
    while (next != addresses_.end() && !next->location.first && next->location.second < address) {
      const auto start = next->location.second;
      const auto size = functions_[next->index].code.size();
      if (size > UINT64_MAX - start) return;
      occupied = std::max(occupied, start + size);
      ++next;
    }
    artifact::Bytes bytes;
    std::optional<artifact::CodeLocation> interior;
    if (address < occupied) {
      if (model_ != AddressModel::kRebased || !direct || !direct(targets[i])) continue;
      interior = LocateCode(targets[i]);
      if (!interior || !interior->offset) continue;
      const auto& owner = functions_[interior->function];
      // Never discard relocation, data or unwind evidence when rebasing
      // the isolated decoder to an interior physical destination.
      if ((owner.evidence != artifact::Evidence::kDefinedFunction &&
           owner.evidence != artifact::Evidence::kFrameRange) ||
          !owner.calls.empty() || !owner.embedded_data.empty() || owner.exceptions) continue;
      bytes = owner.code.subspan(interior->offset);
    } else {
      bytes = WindowAt(windows, address);
    }
    if (bytes.empty()) continue;
    auto end = address + bytes.size();
    if (i + 1 < targets.size()) end = std::min(end, targets[i + 1].value);
    if (next != addresses_.end() && !next->location.first) end = std::min(end, next->location.second);
    if (end <= address || (end - address) % 4) continue;
    bytes = bytes.first(end - address);
    // Follow only local successors. A register jump has no speculative
    // destination. Do not allocate a dense graph for a whole section.
    const CodeBase base = model_ == AddressModel::kFixed ? CodeBase{targets[i]} : CodeBase{FunctionBase{0}};
    enum class Pass { kSelected, kFirstGate, kCombined };
    std::optional<std::size_t> gate, next_gate;
    std::string first_profile;
    for (auto pass : {Pass::kSelected, Pass::kFirstGate, Pass::kCombined}) {
      std::optional<Target> alternative;
      std::string profile;
      if (pass != Pass::kSelected) {
        if (!gate || *gate % 4 || *gate > bytes.size() - 4) break;
        if (pass == Pass::kCombined && (!next_gate || !combined)) break;
        auto exact = pass == Pass::kFirstGate ? replay(bytes.subspan(*gate, 4)) : combined(bytes);
        if (!exact || exact->first.empty() || !exact->second) break;
        profile = std::move(exact->first);
        if (pass == Pass::kCombined && profile == first_profile) break;
        alternative = target_;
        alternative->decode = std::move(exact->second);
      }
      // All profiles start at the same physical entry. Never continue
      // from the first graph or borrow its cuts or register facts.
      const auto& selected = alternative ? *alternative : target_;
      detail::SparseFlow flow;
      flow.graph.SetLimit(bytes.size() / 4);
      ReadingLimits::Stops cuts;
      ReadingLimits limits{cuts};
      const auto failure = detail::ExtendFlow(bytes, selected.decode, flow, base, 0, nullptr, &limits);
      if (alternative) {
        if (failure || !flow.graph.DecodedInstruction(*gate / 4)) break;
        if (pass == Pass::kFirstGate && limits.disabled_offset) {
          next_gate = limits.disabled_offset;
          first_profile = profile;
        }
        if (pass == Pass::kCombined &&
            (limits.disabled_offset || !flow.graph.DecodedInstruction(*next_gate / 4))) break;
      } else if (conditional && replay && model_ == AddressModel::kRebased) {
        if (!failure) gate = limits.disabled_offset;
        else if (!failure->offset && failure->feature_disabled) gate = 0;
      }
      // Only another observed direct destination in the same physical
      // range can delimit a sequential handoff. Never run its first word.
      const bool fallthrough = !failure && limits.resume_outside &&
          flow.graph[flow.graph.size() - 1].operation->op != Op::kCall;
      if (fallthrough && interior) {
        if (flow.has_register_jumps || i + 1 == targets.size() || targets[i + 1].value != end ||
            occupied - end < 4 || !direct(targets[i + 1])) continue;
      } else if (failure || fallthrough) {
        // A fully decoded inert window can end only by falling through.
        // Require the immediately following indexed entry, never a guessed
        // window boundary or the next unowned call target.
        if (!interior && !alternative && inert && model_ == AddressModel::kRebased && next != addresses_.end() &&
            !next->ambiguous && !next->location.first && next->location.second == end &&
            flow.instructions == bytes.size() / 4 && flow.graph.InertSpan())
          inert({address, bytes.size(), 4});
        continue;
      }
      if ((!alternative && !visit) || flow.boundaries.environment_transfer || !flow.instructions) continue;
      const auto publish = [&](artifact::CalledPrefix&& result) {
        result.interior = interior;
        if (alternative) conditional(profile, std::move(result));
        else visit(std::move(result));
      };
      const bool leaf = !flow.has_register_jumps && flow.calls.empty() && cuts.empty();
      const auto words = flow.graph.extent();
      // A pre-instruction stop occupies a word but executes no instruction.
      // A taken-only stop still executes the conditional branch.
      const std::size_t skipped = std::ranges::count_if(cuts, [](const auto& cut) { return !cut.taken_displacement; });
      const bool fragmented = words != flow.instructions + skipped;
      if (fragmented && (flow.has_register_jumps || skipped != cuts.size() || limits.resume_outside)) continue;
      // The host may enter at an observed range end as well as a direct
      // destination. The isolated root carries no caller provenance.
      artifact::Function prefix{targets[i], artifact::Evidence::kEntry, {},
                                bytes.first(words * 4), {}};
      if (fragmented) prefix.fragmented_instructions = flow.instructions + skipped;
      // Never insert inferred stops into the address index or publish a
      // callee contract. The open lowering uses the linked PC, not index 0.
      CallIndex isolated({&prefix, 1}, model_, selected, solve_, reading_);
      if (leaf || fragmented || (fallthrough && cuts.empty())) {
        if (model_ != AddressModel::kRebased) continue;
        // Only the physical entry is known. A verified machine return does
        // not prove the calling convention or create a new function range.
        std::ranges::sort(cuts, {}, &artifact::RecoveryEvidence::InstructionBoundary::offset);
        std::ranges::sort(flow.calls);
        auto machine = isolated.RecoverOpenMachine(0, selected, cuts, flow.calls, fallthrough);
        if (!machine || !machine->binding || machine->paths.supervisor_sites ||
            machine->paths.reachable != flow.instructions + skipped) continue;
        const auto& binding = *machine->binding;
        auto limit = binding.ExtentBiasLimit();
        if (fallthrough) {
          bool located = true;
          for (const auto& call : machine->requests) located &= binding.Include(call, limit);
          if (!located) continue;
        }
        for (auto& call : machine->requests) DescribeFirstHop(call);
        publish({std::move(machine->body), binding, {}, std::move(machine->requests), machine->paths,
                 limit, {}, std::move(cuts)});
        continue;
      }
      artifact::RecoveryEvidence evidence;
      isolated.Recover(0, nullptr, reading_.inputs, {}, &evidence);
      const auto relation = evidence.VisitCalls([](const auto&) {});
      const auto& binding = evidence.verification.open_binding;
      if (!binding || binding->entry != address || binding->bytes != prefix.code.size() ||
          relation.instruction_prefix != !cuts.empty() || relation.range_prefix != limits.resume_outside ||
          evidence.summary.incomplete_continuation != limits.resume_outside ||
          relation.maximum_bias.has_value() != (model_ == AddressModel::kRebased)) continue;
      // Recheck the isolated lowering against the original physical window.
      std::ranges::sort(cuts, {}, &artifact::RecoveryEvidence::InstructionBoundary::offset);
      if (!std::ranges::equal(cuts, evidence.reading_stops, [](const auto& a, const auto& b) {
            return a.offset == b.offset && a.reason == b.reason && a.taken_displacement == b.taken_displacement;
          })) continue;
      auto& requests = evidence.summary.calls;
      // A request must be present at each observed call. An isolated self
      // binding must never escape as function zero of the enclosing image.
      if (requests.size() != flow.calls.size() ||
          std::ranges::any_of(requests, [](const auto& call) {
            return call.function || (!call.address && !call.target_register);
          })) continue;
      std::vector<artifact::EntryStop> stops;
      std::vector<artifact::TargetLoad> prior_loads;
      artifact::TargetSources target_sources;
      if (flow.has_register_jumps) {
        if (!relation.jump_prefix || evidence.reading_jumps.empty()) continue;
        if (auto& region = evidence.prepared_entry; region && requests.empty()) {
          if (region->stops.size() != evidence.reading_jumps.size()) continue;
          stops = std::move(region->stops);
          prior_loads = std::move(region->prior_loads);
          target_sources = std::move(region->target_sources);
        } else {
          // VisitCalls checked each physical stop against the lowering.
          // A reply can replace all incoming values, including the target.
          for (const auto& jump : evidence.reading_jumps)
            stops.push_back({jump.offset, artifact::EntryStop::Kind::kJump,
                             artifact::RegisterDestination{jump.target_register, false}});
        }
      } else if (!relation.instruction_prefix && ((!relation.modular && !relation.range_prefix) || requests.empty())) {
        continue;
      }
      if (evidence.verification.open_paths.fallthrough_exit != fallthrough) continue;
      if (relation.range_prefix && !fallthrough && (requests.empty() || requests.back().tail ||
          requests.back().offset != binding->bytes - binding->stride)) continue;
      for (auto& call : requests) DescribeFirstHop(call);
      publish({std::move(evidence.open_body), *binding, std::move(stops), std::move(requests),
               evidence.verification.open_paths, relation.maximum_bias, std::move(prior_loads),
               std::move(evidence.reading_stops), {}, std::move(target_sources)});
    }
  }
}

std::vector<artifact::Function> DiscoverFunctions(
    std::span<const artifact::CodeWindow> windows, std::uint64_t entry,
    const Target& machine, AddressModel model) {
  if (model == AddressModel::kSections || entry % 4 || !DisjointWindows(windows)) return {};
  using Address = std::uint64_t;
  const auto root = entry;
  using artifact::Evidence;
  struct Edge {
    Address target;
    bool tail;
    bool indirect;
  };
  struct Extent {
    artifact::Bytes code{};
    std::size_t fragmented_instructions = 0;
    std::vector<Edge> edges{};
    std::optional<Evidence> evidence{};
  };
  std::map<Address, Extent> extents;
  std::vector<Address> seeds;
  auto seed = [&](Address at) {
    const auto [it, fresh] = extents.try_emplace(at);
    if (!fresh) return;
    seeds.push_back(at);
    if (it == extents.begin()) return;
    auto& [before, previous] = *std::prev(it);
    // The new entry can change only its immediate predecessor's upper
    // boundary. Zero size also marks a queued entry, coalescing splits.
    if (previous.code.size() > at - before) {
      previous.code = {};
      seeds.push_back(before);
    }
  };
  seed(root);
  while (!seeds.empty()) {
    const auto start = seeds.back();
    seeds.pop_back();
    const auto current = extents.find(start);
    const auto next = std::next(current);
    auto window = std::upper_bound(
        windows.begin(), windows.end(), start,
        [](Address value, const auto& w) { return value < w.address; });
    if (window == windows.begin()) return {};
    --window;
    const auto offset = start - window->address;
    if (offset >= window->bytes.size()) return {};
    auto body = window->bytes.subspan(static_cast<std::size_t>(offset));
    if (next != extents.end() && next->first - start < body.size())
      body = body.first(static_cast<std::size_t>(next->first - start));
    detail::SparseFlow flow;
    const auto address = start;
    const CodeBase anchor = model == AddressModel::kFixed
                                ? CodeBase{artifact::VirtualAddress{address}}
                                : CodeBase{FunctionBase{0}};
    if (detail::DecodeSparse(body, address, anchor, machine, flow)) return {};
    auto& extent = current->second;
    extent.code = body.first(flow.graph.extent() * 4);
    extent.fragmented_instructions =
        flow.graph.extent() == flow.instructions ? 0 : flow.instructions;
    extent.edges.clear();
    for (const auto i : flow.calls) {
      const auto& point = flow.graph[i];
      const auto& call = *point.operation;
      const auto target = DiscoveryTarget(point, start + i * 4);
      if (!target || *target % 4) return {};
      if (call.op == Op::kCall) seed(*target);
      extent.edges.push_back(
          {*target, call.op == Op::kTailCall, call.register_target});
    }
  }
  // Rebuild evidence from final edges only. A provisional call removed by
  // a split, a tail transfer or a disconnected cycle cannot justify a seed.
  extents.at(root).evidence = Evidence::kEntry;
  seeds.push_back(root);
  while (!seeds.empty()) {
    const auto start = seeds.back();
    seeds.pop_back();
    const auto& extent = extents.at(start);
    if (extent.code.empty()) return {};
    for (const auto& edge : extent.edges) {
      const auto dest = extents.find(edge.target);
      if (dest == extents.end()) return {};
      if (edge.tail) continue;
      auto& evidence = dest->second.evidence;
      if (!evidence) {
        evidence =
            edge.indirect ? Evidence::kRegisterCall : Evidence::kDirectCall;
        seeds.push_back(edge.target);
      } else if (!edge.indirect && *evidence == Evidence::kRegisterCall) {
        evidence = Evidence::kDirectCall;
      }
    }
  }
  std::vector<artifact::Function> functions;
  functions.reserve(extents.size());
  for (const auto& [at, extent] : extents) {
    if (!extent.evidence) return {};
    functions.push_back(
        {artifact::VirtualAddress{at}, *extent.evidence, {}, extent.code, {}});
    functions.back().fragmented_instructions = extent.fragmented_instructions;
  }
  return functions;
}

std::optional<Failure> detail::PrepareFlow(
    artifact::Bytes code, Flow& flow,
    std::span<const artifact::DirectCallFixup> fixups,
    std::span<const artifact::DataRange> embedded_data) {
  if (code.empty() || code.size() % 4)
    return Failure{0, "instruction_extent", artifact::Stage::kControl};
  auto& graph = flow.graph;
  graph.resize(code.size() / 4);
  // Mark even partial overlaps before any discovery. Late register targets
  // extend this same graph and must obey exactly the same boundaries.
  std::uint64_t previous_end = 0;
  for (const auto& range : embedded_data) {
    if (range.begin < previous_end || range.begin >= range.end ||
        range.end > code.size())
      return Failure{0, "invalid_data_range", artifact::Stage::kControl};
    previous_end = range.end;
    for (std::size_t i = range.begin / 4; i <= (range.end - 1) / 4; ++i)
      graph[i].overlaps_data = true;
  }
  // An unresolved branch immediate can point back to itself. Establish its
  // transfer kind before following any placeholder displacement.
  // Resolve uses lower_bound on this same span. Check uniqueness and order
  // while marking the graph, before a later record can overwrite a site.
  std::uint64_t next_site = 0;
  for (const auto& fixup : fixups) {
    if (fixup.offset % 4 || fixup.offset >= code.size() ||
        graph[fixup.offset / 4].overlaps_data)
      return Failure{0, "invalid_call_fixup", artifact::Stage::kControl};
    if (fixup.offset < next_site)
      return Failure{static_cast<std::size_t>(fixup.offset), "invalid_call_fixup",
                     artifact::Stage::kControl};
    next_site = fixup.offset + 4;
    graph[fixup.offset / 4].fixup =
        fixup.tail ? Point::Fixup::kTail : Point::Fixup::kCall;
  }
  return {};
}

std::optional<Failure> DecodeFlow(
    artifact::Bytes code, const Decoder& decode, Flow& flow, CodeBase base,
    std::span<const artifact::DirectCallFixup> fixups,
    std::span<const artifact::DataRange> embedded_data, ReadingLimits* limits,
    ExitProof exit_proof) {
  if (limits) {
    if (limits->stops) limits->stops->clear();
    limits->first.reset();
    limits->resume_outside = limits->verified = false;
  }
  if (auto failure = detail::PrepareFlow(code, flow, fixups, embedded_data)) return failure;
  const auto failure = detail::ExtendFlow(code, decode, flow, base, 0, nullptr, limits);
  if (limits && limits->first) {
    limits->verified = !failure;
    if (failure && limits->stops) limits->stops->clear();
    return limits->first;
  }
  if (failure) return failure;
  const bool deferred = exit_proof == ExitProof::kAfterCallBinding &&
                        !flow.has_register_jumps && !flow.has_authenticated_calls && !flow.calls.empty();
  if (!flow.has_exit && !flow.has_register_jumps && !deferred) {
    // All normal successors are in the decoded domain. A reading may
    // show cycles without making a claim about termination or unwinding.
    if (limits && limits->stops) limits->verified = true;
    return Failure{0, "no_proven_return", artifact::Stage::kControl};
  }
  return {};
}

template <bool StopAtCall, class Graph>
std::optional<Failure> detail::ExtendFlow(artifact::Bytes code, const Decoder& decode,
                                          FlowStorage<Graph>& flow,
                                          const CodeBase& base,
                                          std::size_t first,
                                          std::vector<std::size_t>* splits, ReadingLimits* limits) {
  auto& graph = flow.graph;
  auto mark = [&](std::size_t i) {
    if (!i || graph[i].leader) return;
    if (splits && graph[i].operation) splits->push_back(i);
    graph[i].leader = flow.leaders++;
  };
  mark(first);
  if (graph[first].operation) return {};
  std::vector<std::size_t> work{first};
  while (!work.empty()) {
    const auto i = work.back();
    work.pop_back();
    auto& point = graph[i];
    if (point.operation) continue;
    const auto at = i * 4;
    if (point.overlaps_data)
      return Failure{at, "control_enters_data", artifact::Stage::kControl};
    const auto decoded = DecodeWord(code, at, decode);
    if (auto* failure = std::get_if<Failure>(&decoded)) {
      if (!limits || !limits->stops || !(failure->feature_disabled || failure->unmodeled_operand) ||
          !at || point.fixup != Point::Fixup::kNone)
        return *failure;
      limits->Observe(*failure);
      limits->stops->push_back({at, failure->reason});
      point.operation.emplace(Op::kRegionExit);
      continue;
    }
    auto& o = point.operation.emplace(std::get<Operation>(decoded));
    if ((point.fixup == Point::Fixup::kTail &&
         (o.op != Op::kBranch || o.register_target)) ||
        (point.fixup == Point::Fixup::kCall &&
         (o.op != Op::kCall || o.register_target)))
      return Failure{at, "invalid_call_fixup", artifact::Stage::kControl};
    if (o.ReadsLinkSite()) {
      if (o.extra >= 32) return Failure{at, "invalid_link_modifier", artifact::Stage::kControl};
      flow.link_modifiers |= std::uint32_t{1} << o.extra;
      if (const auto* address = std::get_if<artifact::VirtualAddress>(&base))
        o.value = address->value;
      else if (std::holds_alternative<FunctionBase>(base))
        o.symbolic_pc = true;
      else
        return Failure{at, "unverified_pc_address", artifact::Stage::kControl};
    }
    if (o.UsesLinkPC() || o.op == Op::kRelativeAddress || o.op == Op::kRelativeLoad ||
        (o.Prefetch() && o.memory.mode == AddressMode::kLiteral)) {
      if (o.distance >= 64)
        return Failure{at, "invalid_pc_address", artifact::Stage::kControl};
      if (auto* address = std::get_if<artifact::VirtualAddress>(&base)) {
        if (at > UINT64_MAX - address->value)
          return Failure{at, "invalid_pc_address", artifact::Stage::kControl};
        const auto mask = UINT64_MAX << o.distance;
        o.value = ((address->value + (o.UsesLinkPC() ? 0 : at)) & mask) +
                  static_cast<std::uint64_t>(o.displacement);
        if (o.op == Op::kRelativeAddress) {
          flow.materializes_address = true;
          o.op = Op::kConstant;
        }
        o.distance = 0;
        if (!o.UsesLinkPC()) o.displacement = 0;
      } else if (auto* function = std::get_if<FunctionBase>(&base)) {
        o.symbolic_pc = true;
        o.value = function->index;
      } else {
        return Failure{at, "unverified_pc_address", artifact::Stage::kControl};
      }
      if (o.op == Op::kRelativeLoad) o.op = Op::kLoad;
    }
    ++flow.instructions;
    if (o.DerivesFrameAddress()) {
      flow.derives_stack = true;
      if (o.dst < 32) flow.address_definitions |= std::uint32_t{1} << o.dst;
    }
    // Discovery order is not execution order. Check both directions
    // before recording this site's operands, so LDR Xn,[Xn] alone is
    // still a simple entry read. A subsequent dereference is not.
    if (!flow.split_address_bases) {
      if (o.ReadsAddressBase() && o.left < 32 && (flow.pointer_loads & (1u << o.left)))
        flow.split_address_bases = true;
      if (o.op == Op::kLoad && o.dst < 32 && o.memory.bits == 64 && o.PlainScalarTransfer()) {
        const auto bit = std::uint32_t{1} << o.dst;
        if (flow.address_bases & bit) flow.split_address_bases = true;
        flow.pointer_loads |= bit;
      }
    }
    if (o.WritesMemory() && o.ReadsAddressBase() && o.left < 32)
      flow.store_bases |= std::uint32_t{1} << o.left;
    if (o.op == Op::kStore && !o.memory.stack && o.memory.mode == AddressMode::kRegisterOffset)
      flow.indexed_store = true;
    ObserveAddress(flow, o);
    const auto path = flow.boundaries.Observe(point);
    // Cheap demand filter only. The sealed SSA transfer validates the
    // zero register, extensions, actual dependencies and all predecessors.
    if (o.bits == 64 && o.dst < 32 && o.GeneralData() &&
        ((o.op == Op::kOr && !o.immediate && !o.distance) ||
         o.op == Op::kAdd || o.op == Op::kSub || detail::Selects(o.op) ||
         o.op == Op::kMultiplyAdd || o.op == Op::kMultiplySub ||
         (o.op == Op::kLoad && o.memory.DirectStack() && o.memory.bits == 64) ||
         o.CopiesAddressWord()))
      flow.address_definitions |= std::uint32_t{1} << o.dst;
    if (o.dst < 32 && o.GeneralData() &&
        ((o.bits == 32 && o.op == Op::kOr && !o.immediate && !o.distance) ||
         (o.op == Op::kLoad && o.memory.DirectStack() && o.memory.bits == 32) ||
         ((o.op == Op::kSignedField || o.op == Op::kUnsignedField) &&
          !o.field.source && !o.field.destination && o.field.width == 32)))
      flow.word_definitions |= std::uint32_t{1} << o.dst;
    if (o.memory.mode == AddressMode::kRegisterOffset && o.ReadsAddressBase() &&
        o.left < 32)
      flow.address_definitions |= std::uint32_t{1} << o.left;
    if (o.memory.Writeback() && !o.memory.stack && !o.memory.Indexed() &&
        !o.memory.Authenticated() && o.left < 32)
      flow.address_writebacks |= std::uint32_t{1} << o.left;
    if (o.op == Op::kBranch && o.register_target) {
      if (std::holds_alternative<std::monostate>(base))
        return Failure{at, "unproven_register_target",
                       artifact::Stage::kControl};
      flow.has_register_targets = flow.has_register_jumps = true;
      continue;  // Never follow the placeholder displacement or fall through.
    }
    if (o.op == Op::kCall) {
      flow.calls.push_back(i);
      flow.has_register_targets |= o.register_target;
      flow.has_authenticated_calls |= o.AuthenticatesTarget();
      // Exceptional regions have no ordinary successor after the call.
      // The owner must still verify its destination before accepting it.
      if constexpr (StopAtCall) continue;
    }
    if (path == ir::NormalPath::kTerminal) {
      flow.has_exit = true;
      continue;
    }
    if (ir::HasTaken(path)) {
      if (o.displacement % 4)
        return Failure{at, "misaligned_target", artifact::Stage::kControl};
      const auto delta = o.displacement / 4;
      const auto magnitude =
          delta < 0 ? 0 - std::uint64_t(delta) : std::uint64_t(delta);
      if (point.fixup == Point::Fixup::kTail ||
          (delta < 0 ? magnitude > i : magnitude >= graph.size() - i)) {
        const Failure outside{at, "external_target", artifact::Stage::kControl};
        if (std::holds_alternative<std::monostate>(base)) return outside;
        if (o.op == Op::kBranch) {
          o.op = Op::kTailCall;
          flow.calls.push_back(i);
          flow.has_exit = true;
          continue;
        }
        if (!limits || !limits->stops || !ir::HasNext(path)) return outside;
        // Keep the predicate and discover its fallthrough. No address can
        // reference a synthetic stop until physical discovery has closed.
        limits->Observe(outside);
        limits->stops->push_back({at, outside.reason, o.displacement});
      } else {
        point.target = delta < 0 ? i - static_cast<std::size_t>(-delta)
                                 : i + static_cast<std::size_t>(delta);
        mark(point.target);
        work.push_back(point.target);
      }
      if (!ir::HasNext(path)) continue;
    }
    if (i + 1 == graph.size()) {
      // Only the implicit edge reaches the end marker. A conditional's
      // taken edge was already queued or recorded as a separate boundary,
      // even when both outcomes have the same physical destination.
      if (limits && (limits->stops || limits->defer_fallthrough || o.op == Op::kCall)) {
        limits->resume_outside = true;
        limits->Observe({at, "fallthrough_outside", artifact::Stage::kControl});
        continue;
      }
      return Failure{at, "fallthrough_outside", artifact::Stage::kControl};
    }
    if (ir::HasTaken(path)) mark(i + 1);
    work.push_back(i + 1);
  }
  return {};
}
template std::optional<Failure> detail::ExtendFlow(
    artifact::Bytes, const Decoder&, FlowStorage<std::vector<Point>>&, const CodeBase&,
    std::size_t, std::vector<std::size_t>*, ReadingLimits*);
template std::optional<Failure> detail::ExtendFlow(
    artifact::Bytes, const Decoder&, FlowStorage<detail::DiscoveryGraph>&,
    const CodeBase&, std::size_t, std::vector<std::size_t>*, ReadingLimits*);
template std::optional<Failure> detail::ExtendFlow<true>(
    artifact::Bytes, const Decoder&, FlowStorage<detail::DiscoveryGraph>&,
    const CodeBase&, std::size_t, std::vector<std::size_t>*, ReadingLimits*);
}  // namespace abcd::native

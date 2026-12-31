// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/native/recover.h"

#include <array>
#include <bit>
#include <iterator>
#include <map>

#include "abcd/native/register_access.h"
#include "condition_values.h"
#include "frame_origins.h"
#include "scalar_transfer.h"

namespace abcd::native {
namespace {
// At a join both observations can hold. A register can then be read from
// state, but it cannot unconditionally be replaced by an entry parameter.
struct Versions {
  std::uint32_t incoming = UINT32_MAX, written = 0;
  std::uint32_t clobbered = 0;
  unsigned result_bits = 0;
  bool local_flags = false;
  bool operator==(const Versions&) const = default;
};

JoinResult JoinVersions(Versions& prior, const Versions& next) {
  const auto old = prior;
  prior.incoming |= next.incoming;
  prior.written |= next.written;
  prior.clobbered |= next.clobbered;
  prior.result_bits = std::max(prior.result_bits, next.result_bits);
  prior.local_flags &= next.local_flags;
  return {prior != old};
}

constexpr std::uint32_t Bit(unsigned reg) {
  return reg < 32 ? std::uint32_t{1} << reg : 0;
}

// Identity is a must fact. A copied selection retains its own instruction
// identity, never the identity of the underlying call result.
struct CallOrigin {
  std::size_t site = SIZE_MAX;
  bool Known() const { return site != SIZE_MAX; }
  bool operator==(const CallOrigin&) const = default;
};

// A physical site identifies either a call or an element selection, never
// both. Only call origins can be unioned into a larger, solve-local ID.
struct OriginSets {
  const Flow& flow;
  std::vector<std::vector<std::size_t>> sets{};

  bool Element(CallOrigin origin) const {
    if (origin.site >= flow.graph.size()) return false;
    const auto op = flow.graph[origin.site].operation->op;
    return op == Op::kAdd || op == Op::kSub;
  }

  std::span<const std::size_t> Sites(const CallOrigin& origin) const {
    if (!origin.Known() || Element(origin)) return {};
    if (origin.site < flow.graph.size()) return {&origin.site, 1};
    return sets[origin.site - flow.graph.size()];
  }

  bool Merge(CallOrigin& prior, const CallOrigin& next) {
    if (!prior.Known() || prior == next) return false;
    const auto left = Sites(prior), right = Sites(next);
    // The identical selection case returned above. Distinct selections
    // need not have evaluated the same index, even on the same base.
    if (left.empty() || right.empty() ||
        flow.graph[left.front()].target != flow.graph[right.front()].target) {
      prior = {};
    } else if (std::ranges::includes(left, right)) {
      return false;
    } else if (std::ranges::includes(right, left)) {
      prior = next;
    } else {
      std::vector<std::size_t> merged;
      merged.reserve(left.size() + right.size());
      std::ranges::set_union(left, right, std::back_inserter(merged));
      prior.site = flow.graph.size() + sets.size();
      sets.push_back(std::move(merged));
    }
    return true;
  }
};

// A common scalar definition and a set of call sites are independent
// facts. Joining calls to the same target does not unify their results.
struct StoredOrigin {
  CallOrigin call;
  std::uint32_t local = 0;
  // A successful read on this path, independent of any store operand.
  std::uint32_t observation = 0;
  bool Known() const { return local || observation || call.Known(); }
  bool operator==(const StoredOrigin&) const = default;
};

struct FrameReload {
  StoredOrigin origin;
  std::uint32_t possible_write = 0;
};

std::uint32_t StoredLocal(std::span<const ScalarBinding> bindings, std::size_t site) {
  if (site >= bindings.size()) return 0;
  const auto name = bindings[site].left;
  if (!name || name > site) return 0;
  const auto& value = bindings[name - 1];
  return value.OwnsDefinition(name) && !value.inline_next ? name : 0;
}

bool ObserveFrameRead(const ControlLayout& layout, const FrameAccess& slot, const Operation& op) {
  if (!slot.repeated_load || slot.site >= layout.scalars.bindings.size() || slot.site >= UINT32_MAX ||
      !op.PlainScalarTransfer() || op.memory.bits != op.bits ||
      (op.bits != 32 && op.bits != 64)) return false;
  const auto& binding = layout.scalars.bindings[slot.site];
  return binding.OwnsDefinition(slot.site + 1) && !binding.inline_next;
}

// A void leaf can have useful frame identities without a callable scalar
// interface. Carry only the frame on those paths, not a call register file.
struct FrameVersions : Versions {
  detail::FrameValues<StoredOrigin> frame;
  // Must agree on the preceding store, not on whether it hit this slot.
  std::uint32_t possible_write = 0;

  static JoinResult Join(FrameVersions& prior, const FrameVersions& next, OriginSets& origins) {
    auto result = JoinVersions(prior, next);
    if (prior.possible_write && prior.possible_write != next.possible_write) {
      prior.possible_write = 0;
      result.changed = true;
    }
    result.changed |= prior.frame.Merge(next.frame, [&](StoredOrigin& a, const StoredOrigin& b) {
      origins.Merge(a.call, b.call);
      if (a.local != b.local) a.local = 0;
      if (a.observation != b.observation) a.observation = 0;
    });
    return result;
  }

  CallOrigin Memory(std::size_t site, const Operation& op, const ControlLayout& layout,
                    std::vector<FrameReload>& reloads, CallOrigin input = {}) {
    if (op.op != Op::kStore && op.op != Op::kLoad) {
      if (op.AdjustsStack() || op.WritesMemory() || op.UnknownStorageEffect()) {
        frame.Forget();
        possible_write = 0;
      }
      return {};
    }
    if (op.memory.Writeback()) {
      possible_write = 0;
      frame.Forget();
      return {};
    }
    const auto& plan = layout.frame;
    const auto* slot = plan.At(site);
    if (op.op == Op::kStore) {
      possible_write = 0;
      if (slot) {
        StoredOrigin stored;
        if (op.memory.bits == 64) stored.call = input;
        if (op.bits == op.memory.bits) stored.local = StoredLocal(layout.scalars.bindings, site);
        frame.Store(*slot, stored);
      } else if (!std::ranges::binary_search(plan.isolated_stores, site)) {
        frame.Forget();
        if (site < UINT32_MAX && site < layout.scalars.bindings.size() && op.PlainScalarTransfer())
          possible_write = static_cast<std::uint32_t>(site + 1);
      }
    } else if (slot && op.memory.bits == op.bits && (op.bits == 32 || op.bits == 64)) {
      const auto stored = frame.Load(*slot);
      const bool observe = !stored.Known() && ObserveFrameRead(layout, *slot, op);
      const auto barrier = observe && slot->stack_view && layout.reading_calls.empty() &&
                           possible_write <= site ? possible_write : 0u;
      // Replace the provisional observation on every block replay.
      if ((stored.Known() || barrier) && reloads.empty()) reloads.resize(plan.accesses.size());
      if (!reloads.empty()) reloads[slot - plan.accesses.data()] = {stored, barrier};
      // Start a read group only when there is no stronger store proof.
      // A read never grants caller ownership or a callable origin.
      if (observe)
        frame.Store(*slot, StoredOrigin{{}, 0, static_cast<std::uint32_t>(site + 1)});
      if (op.bits == 64) return stored.call;
    }
    return {};
  }
};

struct CallVersions : FrameVersions {
  std::array<CallOrigin, 32> registers{};
  std::uint32_t known = 0;
  static JoinResult Join(CallVersions& prior, const CallVersions& next, OriginSets& origins) {
    auto result = FrameVersions::Join(prior, next, origins);
    for (auto mask = prior.known; mask; mask &= mask - 1) {
      const auto reg = std::countr_zero(mask);
      if (origins.Merge(prior.registers[reg], next.registers[reg])) {
        if (!prior.registers[reg].Known()) prior.known &= ~Bit(reg);
        result.changed = true;
      }
    }
    return result;
  }

  void Transfer(std::size_t site, const Operation& op, const RegisterRoles& roles,
                const ControlLayout& layout, StatefulPlan& output, unsigned width, std::uint32_t killed,
                std::vector<FrameReload>& reloads, CallOrigin origin, bool preserves_frame) {
    // Read the old sources before killing destinations, including an
    // in-place move. Never identify a truncated value with its input.
    auto destination = op.dst;
    if (op.op == Op::kCall || op.op == Op::kTailCall) {
      possible_write = 0;
      frame.AfterCall(preserves_frame, layout.frame, site);
      destination = output.signature.result_register;
      if (width == 64 && op.op == Op::kCall) origin.site = site;
    } else if (op.op == Op::kStore || op.op == Op::kLoad) {
      origin = Memory(site, op, layout, reloads, op.dst < roles.size ? registers[op.dst] : CallOrigin{});
    } else if (op.AdjustsStack() || op.WritesMemory() || op.UnknownStorageEffect()) {
      frame.Forget();
      possible_write = 0;
    } else if (op.bits == 64 && op.RegisterMove(roles.zero) && !op.left_extension.width &&
               op.GeneralData() && op.right < roles.size) {
      origin = registers[op.right];
    }
    for (auto mask = killed & known; mask; mask &= mask - 1)
      registers[std::countr_zero(mask)] = {};
    known &= ~killed;
    if (origin.Known() && (killed & Bit(destination)) && destination != roles.zero) {
      registers[destination] = origin;
      known |= Bit(destination);
    }
  }
};

bool ScalarResult(const Operation& op, unsigned result) {
  return op.dst == result && op.HasFixedDataResult() && !op.memory.pair &&
         op.op != Op::kRelativeAddress && op.op != Op::kTaggedOffset &&
         !Branch(op.op) && !op.AdjustsStack() && !op.DerivesFrameAddress() &&
         (!op.flags || op.op == Op::kAdd || op.op == Op::kSub);
}

// A physical last write is a reaching definition only if every path to
// the sole return executes it. Never move publication past a later observer.
void PlanNamedResult(const Flow& flow, const ControlLayout& layout, StatefulPlan& plan,
                     std::size_t after_last_write, const RegisterRoles& roles) {
  const auto result = plan.signature.result_register;
  bool publish = false;
  const auto end = flow.graph.size();
  if (!after_last_write || after_last_write >= end || !flow.graph.back().operation ||
      !flow.graph.back().operation->PlainReturn()) return;
  // Leaders in the prefix do not affect the lifetime of a definition
  // after a join. For physical-order layouts prove that the suffix stays
  // in the defining scope. A close at the definition precedes the write.
  const bool ordered = layout.ranges.empty() && layout.points.size() == end;
  bool same_scope = flow.leaders == 1 && !flow.graph.front().leader;
  if (ordered) {
    const auto& definition = layout.points[after_last_write - 1];
    same_scope = definition.loop == LoopKind::kNone && definition.transfer == Transfer::kOriginal;
  }
  for (auto site = end - 1; site >= after_last_write; --site) {
    if (flow.graph[site].leader) return;
    if (ordered && same_scope) {
      const auto& point = layout.points[site];
      same_scope = !point.closes && !point.label && point.loop == LoopKind::kNone &&
                   point.transfer == Transfer::kOriginal;
    }
    if (site == end - 1) continue;
    const auto& suffix = flow.graph[site].operation;
    if (!suffix || Branch(suffix->op) || suffix->op == Op::kReturn) return;
    if (suffix->op != Op::kNop && suffix->op != Op::kAdjustStack) publish = true;
  }
  const auto site = after_last_write - 1;
  const auto& op = *flow.graph[site].operation;
  if (op.op == Op::kCall) {
    // The transfer checked the callee's result register and width. The
    // instruction itself only defines the link. Keep the call's original
    // publication contract even when nothing follows it except the return.
    publish = true;
  } else if (!ScalarResult(op, result) || op.bits != plan.signature.result_bits) {
    return;
  }
  publish |= op.flags;
  if (publish && plan.Aliases(result)) return;
  if (!layout.scalars.bindings.empty()) {
    const auto& binding = layout.scalars.bindings[site];
    // A later consumer can already require an immutable local for the
    // final result. Give that definition the return name, keeping the
    // original publication before any following observable operation.
    const bool local_result = binding.local && !binding.destination &&
                              detail::ScalarTransfer::Describe(op, roles).has_value();
    const bool call_result = op.op == Op::kCall && binding.initialize &&
                             binding.destination == site + 1 && !binding.entry_value &&
                             binding.call_result_bits == plan.signature.result_bits;
    if (same_scope && publish && (local_result || call_result) && binding.write_state &&
        !binding.dead && !binding.discard_result && !binding.inline_next && !binding.selected) {
      plan.named_result = site;
      plan.publish_at_definition = true;
      plan.declare_at_definition = true;
      return;
    }
    if (binding.local || binding.initialize || binding.destination || binding.dead ||
        binding.discard_result || binding.write_state || binding.inline_next || binding.selected)
      return;
  }
  plan.named_result = site;
  plan.publish_at_definition = publish;
  // The suffix can only change SP. Keep faulting loads at their original
  // evaluation point even when the adapter owns the final register write.
  plan.direct_return = same_scope && !publish && !plan.Aliases(result) &&
                       detail::ScalarTransfer::Describe(op, roles).has_value();
  // A scalable computation has its own scope for the checked VL and
  // borrowed predicates. Its return storage must outlive that scope.
  plan.declare_at_definition = same_scope && !plan.direct_return && !op.ReadsScalableLength();
}
}  // namespace

StatefulPlan PlanStatefulInterface(const Flow& flow, ControlLayout& layout,
                                   const RegisterRoles& roles, ScalarConvention convention) {
  for (auto& access : layout.frame.accesses) {
    if (access.reload == FrameAccess::Reload::kPossibleWrite && access.reload_site &&
        access.reload_site <= layout.scalars.bindings.size())
      layout.scalars.bindings[access.reload_site - 1].frame_write_anchor = false;
    access.reload_site = 0;
    access.reload = FrameAccess::Reload::kNone;
  }
  if (!roles.Valid() || roles.size > 32 || convention.result >= roles.size ||
      convention.result == roles.zero || flow.graph.empty() || flow.has_register_jumps ||
      flow.has_authenticated_calls ||
      flow.calls.size() != layout.scalar_calls.size() + layout.state_calls.size())
    return {};
  // Address observations alone do not describe a callable reader. Check the
  // sealed summaries once, before replaying any loop or join transfers.
  for (const auto& call : layout.state_calls) {
    if (!call.observed || call.site >= flow.graph.size()) return {};
    if (call.normal.bits) {
      if (!call.ValidStateful(roles, convention)) return {};
    } else if (!call.load_result || call.store_displacement ||
               !call.ValidSignature(roles, convention)) return {};
    const auto& op = flow.graph[call.site].operation;
    if (!op || !op->PlainDirectCall() || layout.scalars.Elided(call.site, *op)) return {};
  }
  StatefulPlan plan;
  auto& signature = plan.signature;
  signature.result_register = convention.result;
  const auto result = Bit(convention.result);
  const auto arguments = convention.inputs & ~Bit(roles.zero);
  const auto saved = roles.PreservedMask();
  bool effect = false, earlier_return = false, forwards_entry = false;
  // Monotone across worklist revisits. A regular return or a callee
  // committing its own result prevents a uniform caller-side commit.
  bool pending_tail = false, committed_exit = false;
  OriginSets origins{flow};
  std::vector<FrameReload> reloads;
  std::map<std::size_t, CallOrigin> joined_bases;
  bool lost_origin = false;
  std::size_t selector = SIZE_MAX;
  auto observe_exit = [&](std::size_t origin) {
    if (lost_origin) return;
    auto& calls = plan.forwarded_calls;
    if (origin == SIZE_MAX || selector != SIZE_MAX || (!calls.empty() &&
        flow.graph[calls.front()].target != flow.graph[origin].target)) {
      lost_origin = true;
      calls.clear();
    } else if (calls.empty() || calls.back() != origin) {
      calls.push_back(origin);
    }
  };
  std::size_t after_last_write = 0;
  // A join must survive every worklist revisit. Check the existing write
  // set, including implicit definitions, without a second graph walk.
  bool joinable = flow.leaders > 1 && flow.calls.empty() && layout.local_selections.empty();
  std::size_t first_write = flow.graph.size();
  unsigned joined_width = 0;
  std::uint32_t entry_initializers = 0;
  auto transfer = [&](std::size_t site, const Operation& op, auto& state) -> std::string_view {
    if (!layout.scalars.bindings.empty() && layout.scalars.bindings[site].entry_value)
      entry_initializers |= Bit(op.dst);
    if (layout.scalars.Elided(site, op)) return {};
    CallOrigin selection;
    if constexpr (requires { state.registers; }) {
      // Track the base before either a transfer or an address calculation.
      // Arithmetic consumes the origin, never forwards it as an identity.
      const bool address = (op.op == Op::kAdd || op.op == Op::kSub) &&
                           !op.immediate && op.bits == 64 && !op.flags;
      if (op.left < roles.size &&
          (address || (op.PlainFieldTransfer() && !op.memory.Writeback()))) {
        const auto base = state.registers[op.left];
        // Track the selection from the first incoming call onward. Later
        // predecessors may widen the base to a set or revoke it entirely.
        const bool element = origins.Element(base);
        if (address && base.Known() && detail::LocalIndex(op, roles))
          selection.site = site;
        if (selection.Known() || (!address && base.Known() && (base.site >= flow.graph.size() || element)))
          joined_bases[site] = base;
        else if (!joined_bases.empty()) joined_bases.erase(site);
      }
    }
    if (op.PlainReturn()) {
      if constexpr (requires { state.registers; }) {
        const auto& result = state.registers[convention.result];
        if (origins.Element(result)) {
          if (!plan.forwarded_calls.empty() || (selector != SIZE_MAX && selector != result.site))
            observe_exit(SIZE_MAX);
          selector = result.site;
        } else {
          const auto sites = origins.Sites(result);
          if (sites.empty()) observe_exit(SIZE_MAX);
          for (auto call : sites) observe_exit(call);
        }
      }
      committed_exit = true;
      earlier_return |= site + 1 != flow.graph.size();
      forwards_entry |= (state.incoming & result) != 0;
      signature.result_bits = std::max(signature.result_bits, state.result_bits);
      return {};
    }
    if (op.TransformsLink() || op.register_target || op.relocated_call) return "indirect_control";
    std::uint32_t uses = 0, wide = 0, writes = 0, clobbers = 0;
    unsigned width = op.bits;
    bool preserves_frame = false;
    auto read = [&](unsigned reg, unsigned bits) {
      if (reg == roles.zero) return;
      uses |= Bit(reg);
      if (bits > 32) wide |= Bit(reg);
    };
    if (op.op == Op::kCall || op.op == Op::kTailCall) {
      if (!op.PlainDirectCall()) return "indirect_call";
      const auto call = std::ranges::lower_bound(layout.scalar_calls, site, {}, &ScalarCall::site);
      if (call != layout.scalar_calls.end() && call->site == site) {
        if (op.op == Op::kTailCall || call->scalar.result_register != convention.result ||
            !call->scalar.result_bits)
          return "opaque_call";
        uses = call->scalar.inputs;
        preserves_frame = call->preserves_caller_frame;
        wide = call->scalar.wide_inputs;
        width = call->scalar.result_bits;
        writes = result | call->extra_outputs | Bit(roles.link);
      } else {
        const auto reader = std::ranges::lower_bound(
            layout.state_calls, site, {}, &StateCall::site);
        if (reader == layout.state_calls.end() || reader->site != site) return "opaque_call";
        preserves_frame = reader->preserves_caller_frame;
        if (!reader->normal.bits) {
          // A prepared base need not be the original entry slot. Consume
          // the physical operands here and let Versions select entry reads.
          uses = reader->OperandMask();
          wide = reader->inputs.reads | reader->wide_inputs;
          if (reader->index_width == 64) wide |= Bit(reader->index_input);
          width = reader->load_bits;
        } else {
          // A closed effect signature distinguishes W snapshots, X snapshots
          // and actual slot references. Propagate only reaching entry reads.
          uses = reader->normal.inputs;
          wide = reader->normal.Wide();
          plan.references |= reader->normal.references & state.incoming;
          width = reader->normal.bits;
        }
        // Both a reader and a stateful callee have a proven normal result.
        // A tail transfer is an exit in its own right, including at a join
        // with a separate return. It never prepares a new link.
        writes = result;
        if (op.op == Op::kTailCall) {
          observe_exit(width == 64 ? site : SIZE_MAX);
          earlier_return = true;
          if (reader->load_result || reader->normal.commit) pending_tail = true;
          else committed_exit = true;
          signature.result_bits = std::max(signature.result_bits, width);
        } else {
          writes |= Bit(roles.link);
        }
        clobbers = ~(saved | writes | Bit(roles.zero));
      }
      state.local_flags = false;
      effect = true;
    } else if (op.ScalablePredicateMemory() || op.ScalableVectorMemory()) {
      // Scalable registers are transferred through the state adapter. Only
      // the base is a scalar input. Do not project a fixed-width field.
      if (op.memory.stack || op.left >= roles.size || op.left == roles.zero ||
          op.memory.mode != AddressMode::kRuntimeScaled) return "opaque_memory";
      read(op.left, 64);
      effect = true;
    } else if (op.op == Op::kLoad || op.op == Op::kStore) {
      const auto& memory = op.memory;
      const bool update = !memory.stack && memory.mode == AddressMode::kPostIndex &&
                          !memory.pair && !memory.Indexed() && op.left != roles.zero &&
                          op.left != op.dst;
      if (!op.GeneralData() || memory.Authenticated() || memory.exclusive ||
          memory.order != MemoryOrder::kPlain || memory.unprivileged_request ||
          memory.register_post_index || memory.discard_result ||
          (memory.mode != AddressMode::kOffset && memory.mode != AddressMode::kRegisterOffset &&
           !(memory.stack && memory.Writeback()) && !update)) return "opaque_memory";
      if (!memory.stack) read(op.left, 64);
      if (memory.Indexed()) read(op.right, op.right_extension.width ? op.right_extension.width : 64);
      if (op.op == Op::kStore) {
        read(op.dst, op.bits);
        if (memory.pair) read(memory.second, op.bits);
      } else {
        writes = Bit(op.dst);
        if (memory.pair) writes |= Bit(memory.second);
      }
      if (update) {
        writes |= Bit(op.left);
        if (op.left == convention.result) width = 64;
      }
      effect = true;
    } else if (op.AdjustsStack() || op.DerivesFrameAddress()) {
      if (op.StackRegisterOffset() || op.flags || op.bits != 64 ||
          (op.op != Op::kAdjustStack && !op.DerivesFrameAddress())) return "opaque_stack";
      if (op.DerivesFrameAddress()) writes = Bit(op.dst);
    } else if (Branch(op.op)) {
      if (op.op == Op::kConditional) {
        if (!state.local_flags) return "incoming_flags";
      } else if (op.op != Op::kBranch) {
        if (op.left_view != RegisterView::kGeneral) return "non_integer_predicate";
        read(op.left, op.bits);
        if (op.op == Op::kCompareBranch && !op.immediate) read(op.right, op.bits);
      }
    } else {
      // Use the register solver's operand contract, including old
      // destinations, extensions and implicit condition-code dependencies.
      if (op.op == Op::kReadFlags || op.op == Op::kWriteFlags || detail::UpdatesFlags(op.op))
        return "implicit_status";
      // A conditional comparison consumes the incoming condition, then
      // replaces NZCV on both paths. Its fallback is not a GPR write.
      if (detail::ConditionalCompare(op.op) &&
          (!op.flags || op.dst != roles.zero || op.fallback_flags > 15))
        return "invalid_conditional_compare";
      // Check all implicit reads before accepting a replacement of NZCV.
      const auto inputs = DescribeScalarReads(op, roles);
      if (!inputs || (inputs->flags && !state.local_flags)) return "opaque_operand";
      uses = inputs->registers;
      wide = inputs->wide;
      if (op.flags) state.local_flags = effect = true;
      if (op.ReadsScalableLength()) effect = true;
      // A GPR view alone is not a definition. A flags-only operation such
      // as PTEST has no destination, even though its unused dst field is 0.
      if (op.GeneralData() && !op.NoDataResult()) writes = Bit(op.dst);
    }

    if (uses & state.clobbered) return "unproven_call_output";
    const auto incoming = uses & state.incoming;
    if (incoming & ~(arguments | saved | Bit(roles.link))) return "unclassified_entry";
    const auto selected = incoming & arguments;
    // A loop-carried value or a bypass of a conditional write cannot
    // be captured by value. Keep an alias of the actual register slot.
    plan.references |= selected & state.written;
    if (selected) {
      if (plan.entry_reads.empty()) plan.entry_reads.resize(flow.graph.size());
      plan.entry_reads[site] = selected;
      signature.inputs |= selected;
      signature.wide_inputs |= selected & wide;
    }
    writes &= ~Bit(roles.zero);
    state.clobbered = (state.clobbered | clobbers) & ~writes;
    state.incoming &= ~(writes | clobbers);
    state.written |= writes;
    if constexpr (requires { state.registers; })
      state.Transfer(site, op, roles, layout, plan, width, writes | clobbers, reloads,
                     selection, preserves_frame);
    else if constexpr (requires { state.frame; })
      state.Memory(site, op, layout, reloads);
    if (writes & result) {
      state.result_bits = width;
      if (joinable) {
        first_write = std::min(first_write, site);
        joinable = (!joined_width || joined_width == width) && op.bits == width &&
                   !op.AccessesMemory() && op.op != Op::kCall && ScalarResult(op, convention.result);
        joined_width = width;
        if (!layout.scalars.bindings.empty()) {
          const auto& binding = layout.scalars.bindings[site];
          joinable &= !binding.inline_next && !binding.selected && !binding.discard_result &&
                      !binding.publish && !binding.entry_value &&
                      (binding.write_state || !(binding.destination || binding.local || binding.initialize));
        }
      }
      // Reuse the transfer's complete write set, including pair lanes,
      // address writeback and calls. Worklist order is not program order.
      after_last_write = std::max(after_last_write, site + 1);
    }
    return {};
  };
  auto solve = [&](auto state, auto join) {
    if (flow.leaders != 1 || flow.graph.front().leader)
      return !detail::Propagate(flow, std::move(state), join, transfer,
                                artifact::Stage::kCallingConvention);
    for (std::size_t i = 0; i < flow.graph.size(); ++i) {
      const auto& op = flow.graph[i].operation;
      if (!op || Branch(op->op) || (op->PlainReturn() && i + 1 != flow.graph.size()) ||
          !transfer(i, *op, state).empty()) return false;
    }
    return true;
  };
  auto join_calls = [&](CallVersions& prior, const CallVersions& next) {
    return CallVersions::Join(prior, next, origins);
  };
  const auto join_frame = [&](FrameVersions& prior, const FrameVersions& next) {
    return FrameVersions::Join(prior, next, origins);
  };
  const bool track_locals = flow.calls.empty() && !layout.scalars.bindings.empty() &&
      std::ranges::any_of(layout.frame.accesses, [&](const auto& access) {
        const auto& op = *flow.graph[access.site].operation;
        return op.op == Op::kStore ? StoredLocal(layout.scalars.bindings, access.site) != 0
                                   : ObserveFrameRead(layout, access, op);
      });
  const bool solved = !flow.calls.empty() ? solve(CallVersions{}, join_calls)
                      : track_locals ? solve(FrameVersions{}, join_frame)
                                     : solve(Versions{}, JoinVersions);
  if (!solved) return {};
  // The source of an exact reload is independent of inferring a return
  // type. A non-frame load can supply a stable scalar snapshot. Never
  // chase a chain of reloads or re-evaluate the original load.
  for (std::size_t i = 0; i < reloads.size(); ++i) {
    auto& access = layout.frame.accesses[i];
    if (const auto barrier = reloads[i].possible_write) {
      access.reload = FrameAccess::Reload::kPossibleWrite;
      access.reload_site = barrier;
      layout.scalars.bindings[barrier - 1].frame_write_anchor = true;
      continue;
    }
    if (const auto prior = reloads[i].origin.observation; prior && prior <= access.site) {
      access.reload = FrameAccess::Reload::kPriorRead;
      access.reload_site = prior;
      continue;
    }
    const auto name = reloads[i].origin.local;
    if (!name || name > access.site) continue;
    const auto& source = flow.graph[name - 1].operation;
    if (source && source->bits == flow.graph[access.site].operation->bits &&
        (source->op != Op::kLoad || (source->PlainScalarTransfer() &&
         source->memory.bits == source->bits && !layout.frame.At(name - 1)))) {
      access.reload = FrameAccess::Reload::kStoredLocal;
      access.reload_site = name;
    }
  }
  // A new predecessor can widen the base without changing the selection
  // identity, so the return block need not have been scheduled again.
  auto resolve = [&](const CallOrigin& start, auto& steps, auto project) {
    auto* current = &start;
    while (origins.Element(*current)) {
      const auto base = joined_bases.find(current->site);
      // A longer chain must repeat a physical definition. A missing
      // link was withdrawn by a later predecessor.
      if (base == joined_bases.end() || steps.size() == joined_bases.size()) break;
      steps.push_back(project(current->site));
      current = &base->second;
    }
    const auto sites = origins.Sites(*current);
    if (sites.empty()) steps.clear();
    else std::ranges::reverse(steps);
    return sites;
  };
  if (!lost_origin && selector != SIZE_MAX) {
    const auto sites = resolve(CallOrigin{selector}, plan.return_selections, [&](std::size_t site) {
      const auto& point = flow.graph[site];
      return artifact::ReturnSelection{*detail::LocalIndex(*point.operation, roles), point.Word(site) * 4};
    });
    if (!sites.empty()) plan.forwarded_calls.assign(sites.begin(), sites.end());
  }
  // Revisiting an exit adds no physical observation. A later unknown
  // origin has already revoked the entire proof in observe_exit.
  if (plan.forwarded_calls.size() > 1) {
    auto& calls = plan.forwarded_calls;
    std::ranges::sort(calls);
    calls.erase(std::unique(calls.begin(), calls.end()), calls.end());
  }
  if (!effect || !signature.inputs || (signature.result_bits != 32 && signature.result_bits != 64) ||
      ((layout.addresses.Registers() | layout.index_inputs) & ~signature.inputs))
    return {};
  signature.wide_inputs |= layout.addresses.Registers() | (signature.inputs & entry_initializers);
  // A path that returns the unmodified register does not on its own
  // establish an argument or a result. Require a full-width read that
  // also sees a produced value, and a real definition on another path.
  if (forwards_entry) {
    if (!(plan.references & result)) return {};
    signature.result_bits = 64;
  }
  if ((plan.references & ~signature.wide_inputs) ||
      (plan.references & (layout.addresses.Registers() | layout.index_inputs | entry_initializers)))
    return {};
  if (!earlier_return) {
    PlanNamedResult(flow, layout, plan, after_last_write, roles);
    // incoming is unioned at every join. Its absence at the return proves
    // initialization even for a zero-trip loop or a single-arm override.
    if (!plan.named_result && joinable && !forwards_entry && !plan.Aliases(convention.result) &&
        first_write + 1 < after_last_write && joined_width == signature.result_bits) {
      plan.joined_result = true;
      plan.publish_at_definition = true;
      // A write in the straight-line entry prefix executes before every
      // remaining path. A branch arm or loop body cannot own this lifetime.
      if (layout.ranges.empty() && layout.points.size() == flow.graph.size()) {
        for (std::size_t i = 0; i <= first_write; ++i) {
          const auto& point = layout.points[i];
          const auto& op = flow.graph[i].operation;
          // An unstructured branch retains kOriginal even when it jumps
          // over the proposed initializer to a label later in the body.
          if (!op || Branch(op->op) || point.label || point.closes ||
              point.loop != LoopKind::kNone || point.transfer != Transfer::kOriginal) break;
          if (i == first_write && !op->ReadsScalableLength()) plan.joined_initializer = i;
        }
      }
    }
  }
  plan.forward_tail_result = pending_tail && !committed_exit;
  // Group by the final set, independent of worklist and predecessor order.
  std::map<std::span<const std::size_t>, std::size_t, decltype([](auto a, auto b) {
    return std::ranges::lexicographical_compare(a, b);
  })> groups;
  // The final indexed transfer supplies its own element selector. For
  // fixed fields the nearest address definition supplies it instead.
  std::map<std::size_t, std::size_t> slices;
  for (const auto& [site, origin] : joined_bases) {
    const auto& op = *flow.graph[site].operation;
    if (!op.PlainFieldTransfer()) continue;
    const auto selection = !op.memory.Indexed() && origins.Element(origin) ? origin.site : SIZE_MAX;
    auto base = &origin;
    if (selection != SIZE_MAX) {
      const auto found = joined_bases.find(selection);
      if (found == joined_bases.end()) continue;
      base = &found->second;
    }
    if (origins.Element(*base)) {
      auto [entry, fresh] = slices.try_emplace(base->site, SIZE_MAX);
      if (fresh) {
        StatefulPlan::JoinedBase group;
        const auto calls = resolve(*base, group.slice_sites, [](std::size_t site) { return site; });
        if (calls.empty()) continue;
        group.calls.assign(calls.begin(), calls.end());
        entry->second = plan.joined_bases.size();
        plan.joined_bases.push_back(std::move(group));
      }
      if (entry->second != SIZE_MAX)
        plan.joined_bases[entry->second].uses.push_back({site, selection});
      continue;
    }
    const auto calls = origins.Sites(*base);
    if (calls.size() < 2) continue;
    const auto [it, inserted] = groups.emplace(calls, plan.joined_bases.size());
    if (inserted) plan.joined_bases.push_back({{calls.begin(), calls.end()}, {}});
    plan.joined_bases[it->second].uses.push_back({site, selection});
  }
  // Address consumers are projected later. Preserve converged physical
  // origins here and never export solver-local set IDs.
  for (std::size_t i = 0; i < reloads.size(); ++i) {
    const auto load = layout.frame.accesses[i].site;
    if (!reloads[i].origin.Known()) continue;
    for (auto call : origins.Sites(reloads[i].origin.call)) plan.reload_origins.push_back({load, call});
  }
  return plan;
}
}  // namespace abcd::native

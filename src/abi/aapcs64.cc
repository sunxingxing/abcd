// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/abi/aapcs64.h"

#include <algorithm>
#include <array>
#include <bit>
#include <map>
#include <utility>

#include "abcd/native/address_projection.h"
#include "abcd/native/recover.h"
#include "abcd/native/register_access.h"

namespace abcd::abi {
using native::Op;
using Offset = std::int64_t;
namespace {
// Protected D8..D15 occupy IDs 32..39. Other low halves can carry copies.
constexpr unsigned VectorLowId(unsigned reg) {
  return 32u + (reg + 32u - 8u) % 32u;
}
static_assert(VectorLowId(8) == 32 && VectorLowId(15) == 39 && VectorLowId(7) == 63);
constexpr unsigned VectorHighId(unsigned reg) { return 64u + reg; }
}  // namespace

Aapcs64::State Aapcs64::Entry(bool track_stack_reads) {
  State state;
  if (track_stack_reads) state.initialized.Enable();
  return state;
}

struct Aapcs64::State::Saves {
  // Key by the first byte of the saved value. A structure can interleave
  // up to four doublewords without sharing any of their bytes.
  static constexpr unsigned max_fields = 4;
  static constexpr Offset max_span = 8 * max_fields;
  struct Origin {
    unsigned id;
    // Element width matters for interleaving and big-endian byte order.
    std::uint8_t element_bits = 64;
    std::uint8_t fields = 1;
    std::uint64_t link = 0;
    unsigned PieceBytes() const { return fields == 1 ? 8 : element_bits / 8; }
    Offset Span() const { return (8 - PieceBytes()) * fields + PieceBytes(); }
    void VisitPieces(Offset start, auto visit) const {
      const auto bytes = PieceBytes();
      for (unsigned i = 0; i < 8; i += bytes) {
        const auto at = start + i * fields;
        visit(ir::MemoryRange{at, at + bytes});
      }
    }
    bool Overlaps(Offset start, ir::MemoryRange range) const {
      bool found = false;
      VisitPieces(start, [&](ir::MemoryRange part) {
        found |= part.begin < range.end && range.begin < part.end;
      });
      return found;
    }
    bool operator==(const Origin&) const = default;
    bool VectorLow() const { return id >= 32; }
    unsigned Register() const { return VectorLow() ? 8 + (id - 32) : id; }
  };
  std::map<Offset, Origin> origins;
  std::array<std::size_t, 40> counts{};
  bool Matches(Offset start, const Origin& expected) const {
    const auto it = origins.find(start);
    return it != origins.end() && it->second == expected;
  }
};

void Aapcs64::DescribeSaves(const State& state, artifact::CheckedWrite& write) {
  if (!state.slots) return;
  for (const auto& [slot, origin] : state.slots->origins)
    origin.VisitPieces(slot, [&](ir::MemoryRange part) {
      write.saves.push_back({origin.Register(), part.begin, part.end, origin.VectorLow()});
    });
}

Aapcs64::State::Saves& Aapcs64::State::Edit() {
  // States are local to one synchronous solve. Never edit a predecessor.
  if (!slots)
    slots = std::make_shared<Saves>();
  else if (slots.use_count() != 1)
    slots = std::make_shared<Saves>(*slots);
  return *slots;
}

bool Aapcs64::State::Matches(Offset start, unsigned id, std::uint64_t link) const {
  return slots && slots->Matches(start, {.id = id, .link = link});
}

std::optional<Offset> Aapcs64::State::FirstOverlappingSave(ir::MemoryRange range) const {
  if (!slots || range.begin >= range.end || range.begin >= 0) return {};
  // Start far enough back to include a write into the last lane.
  const auto first = std::max(range.begin, INT64_MIN + Saves::max_span) - Saves::max_span;
  for (auto it = slots->origins.lower_bound(first); it != slots->origins.end() && it->first < range.end; ++it)
    if (it->second.Overlaps(it->first, range)) return it->first;
  return {};
}

bool Aapcs64::AllowsFrameWrites(const State& state, ir::MemoryRange range) {
  return ir::MemoryRange{state.offset, 0}.Contains(range) && !state.FirstOverlappingSave(range);
}

bool Aapcs64::ApplyFrameStore(State& state, ir::MemoryRange range) {
  if (!AllowsFrameWrites(state, range)) return false;
  ir::MemoryEffect store{};
  store.writes = ir::Storage::kStack;
  state.initialized.Commit(state.offset, state.offset, true, range.begin, range.end, store);
  return true;
}

void Aapcs64::State::Invalidate(Offset start, Offset end) {
  const auto first = FirstOverlappingSave({start, end});
  if (!first) return;
  auto& saves = Edit();
  auto pos = saves.origins.lower_bound(*first);
  while (pos != saves.origins.end() && pos->first < end) {
    if (!pos->second.Overlaps(pos->first, {start, end})) {
      ++pos;
      continue;
    }
    --saves.counts[pos->second.id];
    pos = saves.origins.erase(pos);
  }
  if (saves.origins.empty()) slots.reset();
}

bool Aapcs64::VerifyUnwind(const State& state,
                           const native::RegisterRoles& roles,
                           const artifact::FrameRow& row,
                           std::optional<std::uint64_t> frame_origin) {
  // At the call instruction the incoming link is about to be replaced.
  // Even a currently clean LR must be recoverable from its saved slot.
  if (row.displacement < 0 || state.offset % Aapcs64::entry_stack_alignment || roles.link != 30)
    return false;
  // The canonical frame address is the entry SP. A saved incoming X29
  // proves preservation, not the location of the current frame pointer.
  if (row.base == 31) {
    if (state.offset != -row.displacement) return false;
  } else if (row.base != roles.frame || !frame_origin ||
             *frame_origin != static_cast<std::uint64_t>(-row.displacement) ||
             -row.displacement < state.offset) {
    return false;
  }
  auto required = state.dirty | (std::uint64_t{1} << roles.link);
  std::uint64_t seen = 0;
  for (const auto& save : row.saves) {
    // AADWARF64 columns are not internal save IDs. Without an explicit
    // wider context only the low doubleword is recoverable.
    constexpr unsigned vector_base = 64;
    auto id = save.column;
    if (id >= vector_base + 8 && id <= vector_base + 15)
      id = VectorLowId(id - vector_base);
    else if (id >= 32 || (id != roles.link &&
                          (id < roles.first_preserved || id > roles.last_preserved)))
      return false;
    if (save.offset < state.offset || save.offset > -8 ||
        save.offset % 8 || !state.Matches(save.offset, id))
      return false;
    const auto bit = std::uint64_t{1} << id;
    if (seen & bit) return false;
    seen |= bit;
  }
  return !(required & ~seen);
}

namespace {
// A known low word suffices only when corresponding lanes stay together.
// For equal integer lanes x, both floor((2*x)/2) and floor((2*x+1)/2)
// give x, including negative signed inputs. Halving uses a widened sum.
bool PreservesEqualLanes(const native::Operation& op) {
  if (op.lane_pattern != native::LanePattern::kIndependent || op.input_element_bits ||
      op.upper_half || op.indexed_right || op.immediate)
    return false;
  switch (op.op) {
    case Op::kAnd:
    case Op::kOr:
    case Op::kBitSelect:
      return op.element_bits == 8;
    case Op::kMinSigned:
    case Op::kMaxSigned:
    case Op::kMinUnsigned:
    case Op::kMaxUnsigned:
    case Op::kHalvingAdd:
    case Op::kRoundedHalvingAdd:
      return op.element_bits == 8 || op.element_bits == 16 || op.element_bits == 32;
    default:
      return false;
  }
}

// Transfer a full-word identity, not the instruction's effects. The lookup
// returns either the exception-object predicate or a saved entry origin.
template<class Lookup>
auto CopiedOrigin(const native::Operation& op, const native::RegisterRoles& roles,
                  Lookup lookup) -> decltype(lookup(0u)) {
  if (op.bits != 64 || !op.GeneralData() || op.element_bits ||
      op.left_view != native::RegisterView::kGeneral || op.left_extension.width ||
      op.left_stack || op.right_stack || op.destination_stack || op.left >= roles.size)
    return {};
  if (op.PreservesLeftPrefix() && (op.immediate ? !op.value : op.right == roles.zero))
    return lookup(op.left);
  if (op.immediate || op.distance || op.right_extension.width)
    return {};
  // A field merge reads the old destination, not the encoded right
  // operand. Equal origins preserve every bit only at matching positions.
  if (op.op == Op::kMergeField) {
    const auto [source, destination, width] = op.field;
    if (!width || source != destination || source + width > op.bits || op.dst >= roles.size)
      return {};
    const auto input = lookup(op.left);
    if (width == op.bits || (input && input == lookup(op.dst))) return input;
    return {};
  }
  if (op.right >= roles.size) return {};
  // At offset zero none of the high word reaches the result.
  if (op.op == Op::kExtractPair && !op.value) return lookup(op.right);
  if (op.left == roles.zero && (op.op == Op::kOr || op.op == Op::kAdd || op.op == Op::kXor))
    return lookup(op.right);
  if (op.op == Op::kSelect || op.op == Op::kAnd || op.op == Op::kOr) {
    const auto left = lookup(op.left);
    if (left && left == lookup(op.right)) return left;
  }
  return {};
}
}  // namespace

bool Aapcs64::VerifyCleanup(State state, const native::RegisterRoles& roles,
                            const native::CleanupPath& path,
                            artifact::ByteOrder order,
                            std::optional<std::uint64_t> frame_origin) {
  // Phase two installs the exception object and selector. The incoming
  // volatile registers, flags and link are not normal call results.
  state.dirty |= std::uint64_t{1} << roles.link;
  state.link_origin = 0;
  state.register_saves = {};
  if (path.first_machine >= path.graph.size()) return false;
  auto rows = path.FrameRows();
  const auto reads =
      native::ProveCleanupReads(path, roles, {state.offset, frame_origin});
  struct LandingState {
    State frame;
    std::uint32_t defined;
    // Registers containing the exact phase-two exception object. This is
    // a must fact, independent of ordinary argument and return provenance.
    std::uint32_t objects;
    bool flags;
  };
  // Do not propagate volatile register contents or NZCV from the normal
  // continuation. A use at a join needs a definition on every incoming edge.
  std::uint32_t inputs = 3u | (std::uint32_t{1} << 31);
  for (unsigned id = 19; id <= 29; ++id) inputs |= std::uint32_t{1} << id;
  auto join = [](LandingState& old, const LandingState& next) {
    auto result = Join(old.frame, next.frame);
    const auto common = old.defined & next.defined;
    result.changed |= old.defined != common || (old.flags && !next.flags);
    old.defined = common;
    const auto objects = old.objects & next.objects;
    result.changed |= old.objects != objects;
    old.objects = objects;
    old.flags &= next.flags;
    return result;
  };
  auto transfer = [&](std::size_t index, const native::Operation& op,
                      LandingState& current) -> std::string_view {
    // Recheck the incoming state even when the unwind rules are unchanged.
    if (index >= path.first_machine) {
      const auto* row = rows.Find(path.graph[index].original_word * 4);
      if (!row || !VerifyUnwind(current.frame, roles, *row, frame_origin))
        return "cleanup_frame";
    }
    auto available = [&](unsigned id) {
      return id < 32 && (current.defined & (std::uint32_t{1} << id));
    };
    const auto carries_object = [&](unsigned id) {
      return id < 32 && (current.objects & (std::uint32_t{1} << id));
    };
    const auto define = [&](unsigned id, bool object = false) {
      if (id == roles.zero) return true;
      if (id == roles.frame || id >= 18) return false;
      const auto bit = std::uint32_t{1} << id;
      current.defined |= bit;
      if (object) current.objects |= bit;
      else current.objects &= ~bit;
      return true;
    };
    // Ordered and execution hints preserve the landing frame, register file and NZCV.
    if (op.OrderedHint() || op.ExecutionHint()) return {};
    if (op.Prefetch()) {
      if (op.memory.mode == native::AddressMode::kLiteral) return {};
      if ((!op.memory.stack && !available(op.left)) ||
          ((op.memory.Indexed() || op.op == Op::kRangePrefetch) &&
           op.right != roles.zero && !available(op.right)))
        return "cleanup_address";
      return {};
    }
    if (!op.GeneralData() || op.element_bits ||
        op.left_view != native::RegisterView::kGeneral)
      return "cleanup_register_view";
    const auto base =
        op.AccessesMemory() && !op.memory.stack
            ? reads.At(index, native::RegisterFacts::Purpose::kFrameBase)
            : std::nullopt;
    switch (op.op) {
      case Op::kStackAddress:
        if (op.StackRegisterOffset() && !available(op.right))
          return "cleanup_operand";
        if (!define(op.dst)) return "cleanup_destination";
        current.flags |= op.flags;
        break;
      case Op::kResume:
        return carries_object(0) ? std::string_view{} : "cleanup_exception_object";
      case Op::kNop:
      case Op::kBranch:
      case Op::kLandingIs:
        return {};
      case Op::kWriteFlags:
        if (!available(op.left)) return "cleanup_operand";
        current.flags = true;
        return {};
      case Op::kConditional:
        return current.flags ? std::string_view{} : "cleanup_flags";
      case Op::kCompareBranch:
        if (!op.immediate && !available(op.right)) return "cleanup_condition";
        [[fallthrough]];
      case Op::kZero:
      case Op::kNonzero:
      case Op::kBitClear:
      case Op::kBitSet:
        return available(op.left) ? std::string_view{} : "cleanup_condition";
      case Op::kLoad:
      case Op::kStore:
        if ((!op.memory.stack && (!available(op.left) || !base)) ||
            (op.memory.mode != native::AddressMode::kOffset &&
             op.memory.mode != native::AddressMode::kRegisterOffset) ||
            (op.memory.Indexed() && !available(op.right)) ||
            op.memory.exclusive)
          return "cleanup_address";
        if (op.op == Op::kLoad) {
          if (!define(op.dst) || (op.memory.pair && !define(op.memory.second)))
            return "cleanup_destination";
        } else if (!available(op.dst) ||
                   (op.memory.pair && !available(op.memory.second))) {
          return "cleanup_store";
        }
        break;
      default: {
        const auto operands = native::DescribeScalarReads(op, roles);
        if (!operands) return "cleanup_operation";
        if (operands->registers & ~current.defined) return "cleanup_operand";
        if (operands->flags && !current.flags &&
            !(op.op == Op::kReadFlags && op.dst == roles.zero))
          return "cleanup_flags";
        // Read before killing the destination, including self-copies.
        const bool copy = CopiedOrigin(op, roles, carries_object);
        if (!define(op.dst, copy)) return "cleanup_destination";
        current.flags |= op.flags;
        break;
      }
    }
    bool local = true;
    const auto offset =
        op.memory.Indexed()
            ? reads.At(index, native::RegisterFacts::Purpose::kStackIndex)
            : std::nullopt;
    // Do not rewrite a general-base access to SP. Its tag check and
    // fault behavior belong to the instruction, not the proof.
    ir::MemoryRange access{};
    auto failure = Transfer(op, roles, current.frame, &local, order, offset,
                            base, true, &access);
    if (!local) return "cleanup_escape";
    if (!failure.empty()) return failure;
    // Transfer has already checked the real address and killed overlapping
    // slots. X0 is volatile, so origin 0 is unused by normal frame saves.
    // Only this separate landing state can introduce it. Join and partial
    // writes revoke spills by the same rules as other saved words.
    if (op.PlainIntegerTransfer() && !op.memory.discard_result && op.bits == 64 &&
        op.memory.bits == 64 && access.begin % 8 == 0 && access.end <= 0 &&
        access.end - access.begin == (op.memory.pair ? 16 : 8)) {
      const auto word = [&](unsigned id, Offset at) {
        if (op.op == Op::kLoad) {
          if (id != roles.zero && current.frame.Matches(at, 0, 0))
            current.objects |= std::uint32_t{1} << id;
        } else if (carries_object(id)) {
          auto& saves = current.frame.Edit();
          if (saves.origins.emplace(at, State::Saves::Origin{0}).second)
            ++saves.counts[0];
        }
      };
      word(op.dst, access.begin);
      if (op.memory.pair) word(op.memory.second, access.begin + 8);
    }
    return {};
  };
  return !native::detail::Propagate(
      path, LandingState{std::move(state), inputs, 1u, false}, join, transfer,
      artifact::Stage::kCallingConvention);
}

native::JoinResult Aapcs64::Join(State& previous, const State& incoming) {
  if (previous.offset != incoming.offset)
    return {false, "inconsistent_stack_join"};
  bool changed = (incoming.dirty & ~previous.dirty) != 0;
  previous.dirty |= incoming.dirty;
  if (previous.link_origin != incoming.link_origin) {
    // A common saved slot can still restore LR after divergent paths.
    constexpr auto link = std::uint64_t{1} << 30;
    changed |= !(previous.dirty & link);
    previous.dirty |= link;
    previous.link_origin = 0;
  }
  changed |= (previous.entry_inputs & ~incoming.entry_inputs) != 0;
  previous.entry_inputs &= incoming.entry_inputs;
  for (unsigned i = 0; i < previous.register_saves.size(); ++i) {
    auto& save = previous.register_saves[i];
    if (save && save != incoming.register_saves[i]) {
      save = 0;
      changed = true;
    }
  }
  const auto coverage = previous.initialized.Join(incoming.initialized);
  if (!coverage.failure.empty()) return coverage;
  changed |= coverage.changed;
  if (!previous.slots || previous.slots == incoming.slots) return {changed};
  if (!incoming.slots) {
    previous.slots.reset();
    return {true};
  }
  const auto missing = [&](const auto& item) {
    return !incoming.slots->Matches(item.first, item.second);
  };
  const auto& before = previous.slots->origins;
  if (std::none_of(before.begin(), before.end(), missing)) return {changed};
  auto next = std::make_shared<State::Saves>(*previous.slots);
  auto& saves = *next;
  std::erase_if(saves.origins, [&](const auto& item) {
    if (!missing(item)) return false;
    --saves.counts[item.second.id];
    return true;
  });
  previous.slots = saves.origins.empty() ? nullptr : std::move(next);
  return {true};
}

namespace {
struct StackAccess {
  Offset next;
  Offset start = 0;
  Offset end = 0;
};
std::string_view Locate(const native::Operation& op, Offset stack,
                        const native::AddressProjection& address,
                        const ir::MemoryEffect& transfer,
                        StackAccess& location) {
  const auto& access = op.memory;
  if (stack % Aapcs64::entry_stack_alignment) return "unaligned_stack_access";
  if (!address.adjusted) return "stack_offset_overflow";
  const auto adjusted = *address.adjusted;
  if (access.Writeback() || op.AdjustsStack()) {
    if (adjusted > 0) return "stack_above_entry";
    if (adjusted % Aapcs64::entry_stack_alignment) return "unaligned_stack_adjustment";
    location.next = adjusted;
  }
  if (!access.stack) return {};
  if (!transfer.Accesses() ||
      (access.bits != 8 && access.bits != 16 && access.bits != 32 &&
       access.bits != 64 &&
       !(access.bits == 128 &&
         (op.data_view == native::RegisterView::kVectorFull || op.TagLoad() ||
          op.TagStore()))))
    return "unsupported_stack_access";
  const auto span = transfer.sequence.Bytes();
  if (!span) return "unsupported_stack_access";
  location.start =
      access.mode == native::AddressMode::kPostIndex ? stack : adjusted;
  const auto active =
      access.mode == native::AddressMode::kPreIndex ? adjusted : stack;
  if (location.start < active) return "below_stack_pointer";
  if (!address.bytes) return "stack_range_overflow";
  location.end = address.bytes->end;
  return {};
}
}  // namespace
artifact::ExitFrame Aapcs64::CheckExitFrame(const State& state, bool authenticated) {
  using enum artifact::ExitFrame;
  if (!authenticated && state.link_origin) return kSignedLink;
  if (state.offset) return kStackOffset;
  if (state.dirty) return kDirtyRegister;
  return kRestored;
}

std::string_view Aapcs64::Transfer(const native::Operation& op,
                                   const native::RegisterRoles& roles,
                                   State& state, bool* private_writes,
                                   artifact::ByteOrder data_order,
                                   std::optional<std::uint64_t> stack_index,
                                   std::optional<std::uint64_t> frame_base,
                                   bool require_defined_load,
                                   ir::MemoryRange* frame_access,
                                   std::optional<std::uint64_t> link_site,
                                   std::uint32_t* preserved_writes,
                                   native::ReturnChecks* return_checks, bool external_writer,
                                   ir::CallContract completion, bool check_preservation_at_exit,
                                   std::optional<ir::KnownBits> load_index) {
  if (roles.size > 32) return "invalid_register_roles";
  if (op.TransformsLink()) {
    using enum native::PointerAction;
    const bool zero_modifier = op.link_modifier == native::LinkModifier::kZero;
    if (roles.link != 30 || (!zero_modifier && state.offset) ||
        (state.dirty & (std::uint64_t{1} << 30)))
      return "unproven_link_origin";
    // With PACM enabled these hints can use different secondary operands.
    // Do not assume a runtime mode or a matching value in X16.
    if (op.link_modifier == native::LinkModifier::kDynamic)
      return "unproven_link_modifier";
    if (op.ReadsLinkSite() && !link_site) return "unproven_link_site";
    if (op.UsesLinkPC()) link_site = static_cast<std::uint64_t>(op.displacement);
    if (link_site && (*link_site > INT64_MAX || *link_site % 4))
      return "invalid_link_site";
    const auto action = op.pointer_action;
    const bool key_b = action == kSignCodeB || action == kAuthenticateCodeB;
    // Tokens 1/2 identify SP, 5/6 identify zero. Each aligned PC gets two disjoint
    // tokens, independent of relocation, ELF base and landing-pad status.
    const auto origin = (link_site ? *link_site + 3 : zero_modifier ? 5 : 1) + key_b;
    if (action == kSignCodeA || action == kSignCodeB) {
      if (state.link_origin) return "link_already_signed";
      // A plain snapshot cannot discharge the new authentication obligation.
      std::ranges::replace(state.register_saves, roles.link + 1, 0);
      state.link_origin = origin;
    } else {
      if (state.link_origin != origin) return "mismatched_link_authentication";
      if (op.op != Op::kReturn) state.link_origin = 0;
    }
    if (op.op != Op::kReturn) return {};
  }
  if (op.op == Op::kReturn || op.op == Op::kTailCall) {
    const auto frame = CheckExitFrame(state, op.TransformsLink());
    if (frame == artifact::ExitFrame::kSignedLink) return "signed_link_exit";
    if (op.op == Op::kReturn && (op.bits != 64 || op.left != roles.link))
      return "nonstandard_return";
    if (frame == artifact::ExitFrame::kStackOffset) return "unbalanced_stack";
    if (frame == artifact::ExitFrame::kDirtyRegister) return "unrestored_register";
    return {};
  }
  if (op.UnknownStorageEffect()) {
    if (private_writes) *private_writes = false;
    if (return_checks && op.op == Op::kSupervisorCall) {
      // Only save/reload pairing survives. A reply can replace the entire
      // state, including protected values with no local writes. The checked
      // body performs the real loads and validates all of them at exit.
      const auto environment = EnvironmentReturn(roles);
      return_checks->general |= environment.general;
      return_checks->vector_low64 |= environment.vector_low64;
    } else {
      state.slots.reset();
    }
    state.initialized.Forget();
    if (op.EnvironmentTransfer()) {
      state.entry_inputs = 0;
      state.register_saves = {};
      return {};
    }
    // SYSL also overwrites a GPR. Continue through normal ABI checks.
  }
  if (op.PreservesRegisterFile() || native::Branch(op.op)) return {};
  const auto& access = op.memory;
  const auto transfer =
      op.AccessesMemory() ? op.DirectMemory() : ir::MemoryEffect{};
  // Fixed frame proofs cannot certify a footprint with a runtime step count.
  if (transfer.sequence.count_is_runtime && (access.stack || frame_base))
    return "unproven_dynamic_stack_access";
  // The entry stack address has no proven zero high half.
  if (op.TruncatesStack()) return "stack_pointer_operand";
  if (op.destination_stack && op.op == Op::kScalableLengthAdd)
    return "unproven_scalable_stack";
  // A byte offset alone cannot prove restoration of the caller's SP tag.
  if (op.destination_stack && !op.LogicalStackWrite()) return "unproven_stack_tag";
  StackAccess location{state.offset};
  if (access.stack && access.Authenticated() && access.Writeback())
    return "unproven_authenticated_stack";
  // Block size and alignment depend on runtime control registers.
  bool stack_access = access.DirectStack() && !op.DynamicTagBlock();
  if (stack_access && !stack_index && load_index && op.op == Op::kLoad &&
      !require_defined_load && state.offset % entry_stack_alignment == 0) {
    // A bounded read can observe a live save without restoring it. Keep
    // the normal destination writes below, but publish no exact slot.
    const ir::MemoryRange frame{state.offset, 0};
    if (native::AddressProjection::CheckIndexedTransfer(
            op, roles, state.offset, *load_index,
            [&](ir::MemoryRange range) { return frame.Contains(range); }))
      stack_access = false;
  }
  if (stack_access || op.AdjustsStack()) {
    if (op.ReplacesStackBase() && !frame_base) return "unproven_stack_base";
    const auto base = op.ReplacesStackBase()
                          ? std::bit_cast<Offset>(*frame_base)
                          : state.offset;
    const auto address = native::AddressProjection::Project(op, roles, transfer,
                                                            base, stack_index);
    if (!address)
      return op.LogicalStackWrite() ? "unproven_stack_mask" : "unproven_stack_index";
    if (auto error = Locate(op, state.offset, *address, transfer, location);
        !error.empty())
      return error;
  } else if (frame_base && transfer.Accesses() && !op.DynamicTagBlock()) {
    // Refine only the footprint. General addressing keeps its original
    // tag checks and never updates the stack pointer.
    if (auto range = native::AddressProjection::InFrame(
            op, roles, transfer, *frame_base, stack_index, state.offset)) {
      location.start = range->begin;
      location.end = range->end;
      stack_access = true;
    }
  }
  if (require_defined_load && transfer.Reads() &&
      (!stack_access ||
       !state.initialized.CanRead(state.offset, location.start, location.end)))
    return "unproven_cleanup_load";
  const bool pre =
      access.stack && access.mode == native::AddressMode::kPreIndex;
  if (pre && location.next > state.offset)
    state.Invalidate(state.offset, location.next);
  const unsigned untracked = state.register_saves.size();
  // An upper-lane insert does not modify the preserved value.
  const auto vector_access = native::VectorDataAccess(op);
  const auto data_id = [&](unsigned reg) {
    if (op.GeneralData()) return reg;
    return vector_access.Touches(0) && reg < 32 ? VectorLowId(reg) : untracked;
  };
  const auto protected_id = [&](unsigned id) {
    return (id >= 32 && id < 40) || id == roles.link ||
           (id >= roles.first_preserved && id <= roles.last_preserved);
  };
  const bool structure = access.layout != native::StructureLayout::kNone;
  // For interleaved .2d transfers the low words precede the high words.
  // A Q transfer is one 128-bit value. Unlike LD1/ST1 .2d, the low
  // doubleword is at the higher address on big-endian targets.
  const bool quad = !structure && access.bits == 128 &&
                    op.data_view == native::RegisterView::kVectorFull;
  const auto slot =
      location.start +
      (quad && stack_access && data_order == artifact::ByteOrder::kBig ? 8 : 0);
  // Contiguous LD1/ST1 transfer lanes in increasing order. On little-endian
  // targets the first eight bytes match a scalar D slot even for narrow
  // elements. Big-endian reverses bytes within each element separately.
  const bool contiguous = access.layout == native::StructureLayout::kContiguous;
  const bool interleaved = access.layout == native::StructureLayout::kInterleaved &&
                           op.register_count >= 2 && op.register_count <= State::Saves::max_fields;
  const bool narrow_elements =
      (contiguous || interleaved) && op.data_view == native::RegisterView::kVectorFull &&
      (op.bits == 64 || op.bits == 128) &&
      (access.bits == 8 || access.bits == 16 || access.bits == 32);
  const unsigned element_bits =
      narrow_elements && (interleaved || data_order == artifact::ByteOrder::kBig) ? access.bits : 64;
  const unsigned fields = narrow_elements && interleaved ? op.register_count : 1;
  const bool doubleword = access.bits == 64 &&
      (structure ? op.GeneralData() || vector_access.Touches(0) || vector_access.Touches(1)
                 : op.bits == 64);
  // Locate checks SP alignment separately. On the normal edge an ordinary
  // transfer preserves the addressed bytes even at a non-word displacement.
  // Keep the instruction's alignment faults and special access rules intact.
  const bool ordinary = (op.op == Op::kLoad || op.op == Op::kStore) && op.OrdinaryAccessAttributes();
  const bool full = stack_access && (location.start % 8 == 0 || ordinary) &&
                    (quad || narrow_elements || doubleword);
  // Offset from the low slot to the first piece of the high doubleword.
  // A single high lane and a replicated doubleword use the access itself.
  // A 64-bit vector load clears the high half and must not reload a save.
  std::optional<Offset> high_delta;
  if (full && vector_access.Touches(1)) {
    if (quad) high_delta = data_order == artifact::ByteOrder::kBig ? -8 : 8;
    else if (structure && op.bits == 128) {
      if (contiguous) high_delta = 8;
      else if (interleaved) high_delta = 8 * op.register_count;
      else if (doubleword && native::SingleElement(access.layout)) high_delta = 0;
    }
  }
  const unsigned stride = contiguous ? op.bits / 8 : access.bits / 8;
  const auto data_register = [&](unsigned i) { return i ? (op.dst + i) % 32 : op.dst; };
  const unsigned count = structure || op.AtomicBlock() ? op.register_count : 1;
  // A dirty carrier can still hold a different register's entry value.
  // Never attribute the carrier's own identity to that value.
  using Origin = State::Saves::Origin;
  const auto entry_origin = [&](unsigned id) -> std::optional<Origin> {
    if (protected_id(id) && !(state.dirty & (std::uint64_t{1} << id)))
      return Origin{.id = id, .link = id == roles.link ? state.link_origin : 0};
    if (id < untracked && state.register_saves[id])
      return Origin{state.register_saves[id] - 1u};
    return {};
  };
  // Capture the source before killing the destination. Signed links require
  // their own modifier proof and remain confined to the stack-save path.
  auto copied = CopiedOrigin(op, roles, entry_origin);
  // Each half needs its own proof, even for a destructive select with
  // one input from the old destination. Capture both before any writes.
  std::optional<Origin> upper;
  if (op.Permutation()) {
    // Both halves read the pre-write state, including in-place swaps.
    const auto word_origin = [&](unsigned half) -> std::optional<Origin> {
      const auto word = native::PermutedWord(op, half);
      if (!word) return {};
      return entry_origin(word->half ? VectorHighId(word->reg) : VectorLowId(word->reg));
    };
    copied = word_origin(0);
    upper = word_origin(1);
  }
  if (op.data_view == native::RegisterView::kVectorFull &&
      op.left_view == native::RegisterView::kVectorFull &&
      (op.bits == 64 || op.bits == 128) && op.left < 32 && op.right < 32 &&
      PreservesEqualLanes(op)) {
    const auto left = entry_origin(VectorLowId(op.left));
    if (left && left == entry_origin(VectorLowId(op.right))) copied = left;
    if (op.bits == 128) {
      const auto high = entry_origin(VectorHighId(op.left));
      if (high && high == entry_origin(VectorHighId(op.right))) upper = high;
    }
  }
  if (native::AlignedPartialInsert(op)) {
    const auto source = op.left_view == native::RegisterView::kGeneral ? op.left
                      : op.source_lane * op.element_bits >= 64 ? VectorHighId(op.left)
                                                               : VectorLowId(op.left);
    const bool high = op.data_view == native::RegisterView::kVectorHigh;
    const auto prior = entry_origin(high ? VectorHighId(op.dst) : VectorLowId(op.dst));
    if (prior && prior == entry_origin(source)) (high ? upper : copied) = prior;
  } else if (op.CopiesAddressWord() && op.left < 32) {
    if (op.left_view == native::RegisterView::kGeneral)
      copied = entry_origin(op.left);
    else
      copied = entry_origin(op.left_view == native::RegisterView::kVectorHigh || op.source_lane
                                ? VectorHighId(op.left) : VectorLowId(op.left));
    if (op.data_view == native::RegisterView::kVectorHigh ||
        (op.op == Op::kBroadcast && op.bits == 128))
      upper = copied;
  }
  auto write = [&](unsigned id, Offset from, bool reload) -> std::string_view {
    if (id >= untracked) return {};
    const Origin* saved = nullptr;
    if (reload && full && state.slots) {
      const auto it = state.slots->origins.find(from);
      if (it != state.slots->origins.end() && it->second.element_bits == element_bits &&
          it->second.fields == fields)
        saved = &it->second;
    }
    // Keep the original bank and register even across bitwise transfers.
    // Signed links and cleanup objects cannot establish carrier identities.
    std::uint8_t origin = 0;
    if (copied && !copied->link && id == data_id(op.dst)) origin = copied->id + 1;
    if (saved && protected_id(saved->id) && !saved->link)
      origin = saved->id + 1;
    if (id < 32)
      state.entry_inputs &= ~(std::uint32_t{1} << id);
    state.register_saves[id] = id != roles.zero && origin != id + 1 ? origin : 0;
    if (id == roles.platform && roles.ReservesPlatform()) return "platform_register_modified";
    if (!protected_id(id)) return {};
    const auto bit = std::uint64_t{1} << id;
    // A successful restore proves the ABI invariant, not that the caller
    // may substitute its old local for the value actually reloaded.
    if (preserved_writes && id < 32 && id != roles.link)
      *preserved_writes |= static_cast<std::uint32_t>(bit);
    if (origin == id + 1 || (saved && saved->id == id)) {
      state.dirty &= ~bit;
      if (id == roles.link) state.link_origin = saved ? saved->link : 0;
      return {};
    }
    if (id == roles.link) state.link_origin = 0;
    // A dirty register can reach a fault without crossing an ABI exit.
    // Keep the write visible and propagate the obligation through joins.
    // A later spill of the dirty value cannot establish an entry save.
    if (!check_preservation_at_exit && (!state.slots || !state.slots->counts[id]) &&
        std::ranges::find(state.register_saves, id + 1) == state.register_saves.end())
      return id == roles.link ? "link_register_modified"
                              : "preserved_register_modified";
    state.dirty |= bit;
    return {};
  };
  // A normal call proof remains unconditional. A checked root can keep
  // the save/restore pairing for ABI bookkeeping only. External writes
  // still kill memory facts, and every reload executes at its real site.
  const bool defer = return_checks && state.slots &&
      (external_writer || (!stack_access && native::AddressProjection::CheckableAlias(
          op, roles, frame_base, stack_index, state.offset)));
  if (defer) {
    for (const auto& [slot, origin] : state.slots->origins) {
      if (origin.link) return "unsupported_checked_save";
      auto& bank = origin.VectorLow() ? return_checks->vector_low64 : return_checks->general;
      bank |= std::uint32_t{1} << origin.Register();
    }
  }
  if (native::ProjectEffects(op).normal.Calls()) {
    // Validate the incoming frame even if this invocation cannot resume.
    if (!op.symbolic_pc && !op.value) return "unresolved_call";
    if (state.offset > 0 || state.offset % Aapcs64::entry_stack_alignment ||
        (state.slots && !state.slots->origins.empty() &&
         (state.slots->origins.begin()->first < state.offset ||
          state.slots->origins.rbegin()->first > -8)))
      return "invalid_call_frame";
    state.entry_inputs = 0;  // X0-X7 are caller-saved.
    // The same normal-return convention that preserves clean registers
    // preserves the current contents of dirty callee-saved registers.
    // LR is overwritten by the call. Cleanup starts with no copies.
    for (unsigned i = 0; i < state.register_saves.size(); ++i)
      if (!protected_id(i) || i == roles.link) state.register_saves[i] = 0;
    // No successor consumes a restored link on this path. The machine
    // operation still publishes the new link before entering the callee.
    if (!completion.MayReturnNormally()) return {};
    return write(roles.link, 0, false);
  }
  if (access.Writeback() && !access.stack) {
    if (auto error = write(op.left, 0, false); !error.empty()) return error;
  }
  if (transfer.Writes() && private_writes &&
      (!stack_access || location.end > 0 || op.TagStore() || transfer.guarded_stack))
    *private_writes = false;
  if (transfer.WritesData()) {
    if (!stack_access) {
      if (!defer) state.slots.reset();
    } else if (op.op == Op::kStore && (op.GeneralData() || op.PlainVectorDataTransfer()) &&
               ((full && access.exclusive) || access.bits == 8 ||
                access.bits == 16 || access.bits == 32)) {
      // Neither partial nor exclusive stores establish a new save. They
      // preserve an existing one if every written byte has the same origin.
      // Scalar stores from either bank select the low bits, last in
      // big-endian memory. The saved word need not start at a multiple of 8.
      const unsigned bytes = access.bits / 8;
      const unsigned low = data_order == artifact::ByteOrder::kBig ? 8 - bytes : 0;
      const auto intersect = [&](unsigned id, Offset at) {
        const auto source = entry_origin(id);
        if (!source || at < INT64_MIN + low || !state.Matches(at - low, source->id, source->link))
          state.Invalidate(at, at + bytes);
      };
      intersect(data_id(op.dst), slot);
      if (access.pair) intersect(data_id(access.second), slot + bytes);
    } else {
      state.Invalidate(location.start, location.end);
      const auto save = [&](unsigned id, Offset at) {
        if (!full || at >= 0) return;
        auto source = entry_origin(id);
        if (!source) return;
        source->element_bits = static_cast<std::uint8_t>(element_bits);
        source->fields = static_cast<std::uint8_t>(fields);
        if (at > -source->Span()) return;
        auto& slots = state.Edit();
        slots.origins.emplace(at, *source);
        ++slots.counts[source->id];
      };
      // Neither a computed value nor a conditional write establishes a save.
      if (!transfer.atomic_update && !transfer.conditional && !transfer.guarded_stack) {
        const auto save_register = [&](unsigned reg, Offset at) {
          save(data_id(reg), at);
          if (high_delta && reg < 32) save(VectorHighId(reg), at + *high_delta);
        };
        for (unsigned i = 0; i < count; ++i)
          save_register(data_register(i), slot + i * stride);
        if (access.pair) save_register(access.second, slot + access.bits / 8);
      }
    }
  }
  if (op.Bulk()) {
    // No dynamic write can certify or preserve a private save slot.
    std::string_view failure;
    op.ProgressRegisters([&](unsigned id) {
      if (failure.empty()) failure = write(id, 0, false);
    });
    if (!failure.empty()) return failure;
  } else if (op.ConditionalStore()) {
    if (auto error = write(access.status, 0, false); !error.empty())
      return error;
  } else if (op.HasFixedDataResult() && !op.AdjustsStack()) {
    // Scalar results clear the upper half. Lane inserts only kill the
    // bytes they touch. Pair and structure loads can overwrite several
    // carriers, including a structure that wraps from V31 to V0.
    const auto write_register = [&](unsigned reg, Offset at, bool reload, bool first) {
      if (reg < 32 && vector_access.Touches(1)) {
        const auto high = VectorHighId(reg);
        if (reload && high_delta) {
          if (auto error = write(high, at + *high_delta, true); !error.empty()) return error;
        } else {
          state.register_saves[high] = first && upper && !upper->link ? upper->id + 1 : 0;
        }
      }
      return write(data_id(reg), at, reload);
    };
    for (unsigned i = 0; i < count; ++i) {
      const bool load = op.op == Op::kLoad || op.op == Op::kAtomicBlockLoad;
      if (auto error = write_register(data_register(i), slot + i * stride, load, !i);
          !error.empty()) return error;
    }
    if (op.HasPairedResult()) {
      if (auto error = write_register(op.SecondResult(), slot + access.bits / 8,
                                      op.op == Op::kLoad, false);
          !error.empty())
        return error;
    }
  }
  // A post-index load observes the old frame before its slots expire.
  if (!pre && location.next > state.offset)
    state.Invalidate(state.offset, location.next);
  if (frame_access && stack_access && transfer.Accesses())
    *frame_access = {location.start, location.end};
  state.initialized.Commit(state.offset, location.next, stack_access,
                           location.start, location.end, transfer);
  state.offset = location.next;
  return {};
}
}  // namespace abcd::abi

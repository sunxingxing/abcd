// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "decode_internal.h"
#include "encoding_table.h"
#include "vector_decode.h"

namespace abcd::arm64 {
namespace {
using native::Op;
using native::Operation;
using native::RegisterView;

enum class MemoryForm {
  kInvalid,
  kLiteral,
  kAuthenticatedLoad,
  kAllocationTags,
  kGuardedStore,
  kAtomicBlock,
  kStructure,
  kExclusivePair,
  kExclusive,
  kComparePair,
  kCompare,
  kAtomic,
  kAtomicPair,
  kCheckedCompare,
  kCheckedComparePair,
  kCheckedUpdate,
  kCheckedUpdatePair,
  kFloatingAtomic,
  kUnprivilegedAtomic,
  kAcquireRcpc,
  kOrdered,
  kUnscaledOrdered,
  kVectorOrdered,
  kOrderedWriteback,
  kOrderedPair,
  kLscpPair,
  kBulk,
  kPair,
  kSingle
};
constexpr Encoding<MemoryForm> kMemoryPatterns[]{
    {0x3b000000, 0x18000000, MemoryForm::kLiteral},
    {0xffffec00, 0xd91f0c00, MemoryForm::kGuardedStore},
    {0xff200000, 0xd9200000, MemoryForm::kAllocationTags},
    {0xff200400, 0xf8200400, MemoryForm::kAuthenticatedLoad},
    {0xbe000000, 0x0c000000, MemoryForm::kStructure},
    {0xbfa00000, 0x88200000, MemoryForm::kExclusivePair},
    {0x3fa07c00, 0x08007c00, MemoryForm::kExclusive},
    {0xbfa07c00, 0x08207c00, MemoryForm::kComparePair},
    {0x3fa07c00, 0x08a07c00, MemoryForm::kCompare},
    // LSUI exclusives and compares share the register layout with
    // the corresponding privileged encodings. Bit 24 selects the request.
    {0xbfa07c00, 0x89007c00, MemoryForm::kExclusive},
    {0xffa07c00, 0x49807c00, MemoryForm::kComparePair},
    {0xffa07c00, 0xc9807c00, MemoryForm::kCompare},
    // Read-check-write uses bit 30 for soft checks, not operand size.
    {0xbf20fc00, 0x19200800, MemoryForm::kCheckedCompare},
    {0xbf20fc00, 0x19200c00, MemoryForm::kCheckedComparePair},
    {0xbf20fc00, 0x38209000, MemoryForm::kCheckedUpdate},
    {0xbf20fc00, 0x3820a000, MemoryForm::kCheckedUpdate},
    {0xbf20fc00, 0x3820b000, MemoryForm::kCheckedUpdate},
    {0xbf20fc00, 0x19209000, MemoryForm::kCheckedUpdatePair},
    {0xbf20fc00, 0x1920a000, MemoryForm::kCheckedUpdatePair},
    {0xbf20fc00, 0x1920b000, MemoryForm::kCheckedUpdatePair},
    // Only add, clear, set and exchange have unprivileged forms.
    {0xbf20fc00, 0x19200400, MemoryForm::kUnprivilegedAtomic},
    {0xbf20fc00, 0x19201400, MemoryForm::kUnprivilegedAtomic},
    {0xbf20fc00, 0x19203400, MemoryForm::kUnprivilegedAtomic},
    {0xbf20fc00, 0x19208400, MemoryForm::kUnprivilegedAtomic},
    // RMW operations 0..7 and exchange 8. Leave 9..15 out of the
    // atomic group, in particular LDAPR in slot 12.
    {0x3f208c00, 0x38200000, MemoryForm::kAtomic},
    {0x3f20fc00, 0x38208000, MemoryForm::kAtomic},
    // LD64B and ST64B fix Rs, the status-returning forms use all five bits.
    {0xfffffc00, 0xf83fd000, MemoryForm::kAtomicBlock},
    {0xfffffc00, 0xf83f9000, MemoryForm::kAtomicBlock},
    {0xffe0ec00, 0xf820a000, MemoryForm::kAtomicBlock},
    // LSFE: ADD or MAX/MIN/MAXNM/MINNM. Store forms fix A=0 and Rt=31.
    {0x3f20fc00, 0x3c200000, MemoryForm::kFloatingAtomic},
    {0x3f20cc00, 0x3c204000, MemoryForm::kFloatingAtomic},
    {0x3fa0fc1f, 0x3c20801f, MemoryForm::kFloatingAtomic},
    {0x3fa0cc1f, 0x3c20c01f, MemoryForm::kFloatingAtomic},
    // LSE128 reuses the clear, set and exchange action fields only.
    {0xff20fc00, 0x19201000, MemoryForm::kAtomicPair},
    {0xff20fc00, 0x19203000, MemoryForm::kAtomicPair},
    {0xff20fc00, 0x19208000, MemoryForm::kAtomicPair},
    {0x3ffffc00, 0x38bfc000, MemoryForm::kAcquireRcpc},
    {0x3fbf7c00, 0x089f7c00, MemoryForm::kOrdered},
    {0x3f200c00, 0x19000000, MemoryForm::kUnscaledOrdered},
    {0x3f200c00, 0x1d000800, MemoryForm::kVectorOrdered},
    {0xbfbffc00, 0x99800800, MemoryForm::kOrderedWriteback},
    {0xfb200c00, 0x19000400, MemoryForm::kBulk},
    {0xffa0fc00, 0xd9005800, MemoryForm::kLscpPair},
    {0xffe0fc00, 0xd9407800, MemoryForm::kLscpPair},
    {0xbfa0ec00, 0x99000800, MemoryForm::kOrderedPair},
    {0x3a000000, 0x28000000, MemoryForm::kPair},
    {0x3b000000, 0x39000000, MemoryForm::kSingle},
    {0x3b200000, 0x38000000, MemoryForm::kSingle},
    {0x3b200c00, 0x38200800, MemoryForm::kSingle},
};
constexpr native::MemoryOrder AtomicOrder(bool acquire, bool release) {
  using native::MemoryOrder;
  return acquire ? (release ? MemoryOrder::kAcquireRelease : MemoryOrder::kAcquire)
                 : (release ? MemoryOrder::kRelease : MemoryOrder::kPlain);
}

constexpr unsigned MemoryIndex(unsigned w) {
  return ((w >> 25) & 24) | ((w >> 24) & 4) | ((w >> 23) & 2) | ((w >> 21) & 1);
}
using MemoryTable =
    EncodingTable<kMemoryMask, kMemoryBits, MemoryIndex, kMemoryPatterns>;
native::Decoded DecodeMemory(
    Operation op, unsigned word, std::size_t pc, bool pair,
    native::MemoryOrder order = native::MemoryOrder::kPlain,
    const Features& features = {}) {
  using native::AddressMode;
  // For pairs only, opc=11 requests unprivileged access with the
  // same element width and displacement scale as opc=10.
  const bool unprivileged_pair = pair && (word >> 30) == 3;
  if (unprivileged_pair && !features.lsui)
    return native::Failure::Disabled(pc, "requires_lsui");
  const auto size = unprivileged_pair ? 2u : word >> 30;
  const bool scaled =
      order == native::MemoryOrder::kPlain && !pair && (word & (1u << 24));
  const bool vector = (word & (1u << 26)) != 0;
  if (vector) op.data_view = RegisterView::kVectorLow;
  auto& access = op.memory;
  access.stack =
      op.left == kRegisters.zero;  // Encoding 31 denotes SP only as base.
  access.pair = pair;
  access.order = order;
  if (pair) {
    const auto mode = (word >> 23) & 3;
    const bool load = (word >> 22) & 1;
    access.unprivileged_request = unprivileged_pair;
    if (!vector && size == 1 && !load && mode) {
      if (!features.memory_tagging) return native::Failure::Disabled(pc, "requires_mte");
      op.op = Op::kStoreTaggedPair;
      op.bits = access.bits = 64;
      access.second = (word >> 10) & 31;
      access.mode = mode == 1   ? AddressMode::kPostIndex
                    : mode == 3 ? AddressMode::kPreIndex
                                : AddressMode::kOffset;
      op.displacement = SignedField((word >> 15) & 127, 7) * 16;
      return op;
    }
    if (!vector && size == 1 && !mode)
      return native::Failure{pc, "unsupported_pair"};
    op.op = load ? Op::kLoad : Op::kStore;
    access.second = (word >> 10) & 31;
    if (load && op.dst == access.second)
      return native::Failure{pc, "duplicate_load_destination"};
    access.non_temporal = mode == 0;
    access.sign = !vector && size == 1;
    op.bits = vector ? 32u << size : size == 0 ? 32 : 64;
    access.bits = vector ? op.bits : size == 2 ? 64 : 32;
    if (vector && size == 2) op.data_view = RegisterView::kVectorFull;
    access.mode = mode == 1   ? AddressMode::kPostIndex
                  : mode == 3 ? AddressMode::kPreIndex
                              : AddressMode::kOffset;
    op.displacement = SignedField((word >> 15) & 127, 7) * (access.bits / 8);
  } else {
    const auto kind = (word >> 22) & 3;
    const bool quad = vector && kind >= 2;
    if (quad && size != 0) return native::Failure{pc, "reserved_vector_width"};
    const unsigned scale = quad ? 4 : size;
    if (quad) op.data_view = RegisterView::kVectorFull;
    const bool prefetch = size == 3 && kind == 2 && !vector &&
                          order == native::MemoryOrder::kPlain;
    if (prefetch) {
      // Rt specifies a hint, never a destination. Only PRFUM is defined
      // in the signed-offset space, without writeback or privilege changes.
      const bool indexed = !scaled && (word & (1u << 21));
      if (!scaled && !indexed && ((word >> 10) & 3))
        return native::Failure{pc, "reserved_prefetch_mode"};
      access.prefetch_code = op.dst;
      op.dst = kRegisters.zero;
      op.op = Op::kPrefetch;
      if (access.prefetch_code >= 24 && !indexed &&
          !(scaled && access.prefetch_code == 24 && features.prefetch_intent_read))
        return Operation{Op::kNop, 64};
    } else {
      if ((size == 3 && kind >= 2) || (size == 2 && kind == 3))
        return native::Failure{pc, "unsupported_memory_kind"};
      op.op = (kind == 0 || (quad && kind == 2)) ? Op::kStore : Op::kLoad;
      access.bits = static_cast<std::uint8_t>(8u << scale);
      access.sign = !vector && kind >= 2;
    }
    op.bits = vector ? access.bits : (size == 3 || kind == 2 ? 64 : 32);
    // Ordered unscaled transfers encode a fixed class selector in bits
    // 11:10. Only ordinary transfers use those bits as an addressing mode.
    if (order != native::MemoryOrder::kPlain)
      op.displacement = SignedField((word >> 12) & 511, 9);
    else if (scaled)
      op.displacement = ((word >> 10) & 4095) << scale;
    else if (word & (1u << 21)) {
      const auto option = (word >> 13) & 7;
      if (!(option & 2)) return native::Failure{pc, "reserved_memory_index"};
      if (prefetch && access.prefetch_code >= 24) {
        if (!features.range_prefetch) return Operation{Op::kNop, 64};
        // Rm is packed range metadata, not an index into the base.
        op.op = Op::kRangePrefetch;
        access.prefetch_code = ((option & 4) << 3) | ((option & 1) << 4) |
                               (((word >> 12) & 1) << 3) | (word & 7);
        return op;
      }
      access.mode = AddressMode::kRegisterOffset;
      op.right_extension.width = (option & 1) ? 64 : 32;
      op.right_extension.sign = (option & 4) != 0;
      op.distance = (word & (1u << 12)) ? scale : 0;
    } else {
      const auto mode = (word >> 10) & 3;
      if (mode == 2) {
        if (vector)
          return native::Failure{pc, "reserved_memory_mode"};
        access.unprivileged_request = true;
      }
      access.mode = mode == 1   ? AddressMode::kPostIndex
                    : mode == 3 ? AddressMode::kPreIndex
                                : AddressMode::kOffset;
      op.displacement = SignedField((word >> 12) & 511, 9);
    }
  }
  if (!vector && access.Writeback() && !access.stack &&
      (op.left == op.dst || (pair && op.left == access.second)))
    return native::Failure{pc, "overlapping_writeback"};
  return op;
}

}  // namespace
native::Decoded DecodeMemoryGroup(std::uint32_t w, std::size_t pc,
                                  const Features& features) {
  using native::MemoryOrder;
  const auto form = MemoryTable::Classify(w);
  auto fail = [pc](std::string_view why) { return native::Failure{pc, why}; };
  const unsigned bits = (w >> 31) ? 64 : 32;
  const unsigned d = w & 31, n = (w >> 5) & 31, m = (w >> 16) & 31,
                 a = (w >> 10) & 31;
  Operation op{Op::kNop, bits, d, n, m, a};
  switch (form) {
    case MemoryForm::kGuardedStore:
      if (!features.guarded_control_stack) return native::Failure::Disabled(pc, "requires_gcs");
      op.op = Op::kGuardedStore;
      op.memory.stack = n == kRegisters.zero;
      op.memory.unprivileged_request = w & (1u << 12);
      op.memory.bits = 64;
      return op;
    case MemoryForm::kAtomicBlock: {
      if ((d & 1) || d >= 24) return fail("reserved_block_register");
      const unsigned kind = (w >> 12) & 7;
      if (kind == 2) {
        if (!features.ls64_accdata) return native::Failure::Disabled(pc, "requires_ls64_accdata");
        op.op = Op::kAtomicBlockStoreAccessData;
      } else if (kind == 3) {
        if (!features.ls64_v) return native::Failure::Disabled(pc, "requires_ls64_v");
        op.op = Op::kAtomicBlockStoreStatus;
      } else {
        if (!features.ls64) return native::Failure::Disabled(pc, "requires_ls64");
        op.op = kind == 5 ? Op::kAtomicBlockLoad : Op::kAtomicBlockStore;
      }
      op.memory.stack = n == kRegisters.zero;
      op.memory.status = m;
      op.register_count = 8;
      op.memory.bits = 64;
      return op;
    }
    case MemoryForm::kAllocationTags: {
      using native::AddressMode;
      const unsigned kind = (w >> 22) & 3, mode = (w >> 10) & 3;
      const auto units = (w >> 12) & 511;
      auto& access = op.memory;
      access.stack = n == kRegisters.zero;
      if (!mode && kind != 1) {
        if (units) return fail("reserved_tag_offset");
        if (!features.memory_tagging2) return native::Failure::Disabled(pc, "requires_mte2");
        op.op = kind == 3 ? Op::kLoadTagBlock
                : kind == 2 ? Op::kStoreTagBlock : Op::kStoreZeroTagBlock;
        return op;
      }
      if (!features.memory_tagging) return native::Failure::Disabled(pc, "requires_mte");
      op.op = !mode ? Op::kLoadTag : (kind & 1) ? Op::kStoreZeroTag : Op::kStoreTag;
      access.bits = 128;
      access.two_granules = kind >= 2;
      access.mode = mode == 1   ? AddressMode::kPostIndex
                    : mode == 3 ? AddressMode::kPreIndex
                                : AddressMode::kOffset;
      op.displacement = SignedField(units, 9) * 16;
      return op;
    }
    case MemoryForm::kAuthenticatedLoad: {
      if (!features.pointer_authentication) return native::Failure::Disabled(pc, "requires_pauth");
      const bool update = w & (1u << 11);
      if (update && n == d && n != kRegisters.zero)
        return fail("overlapping_writeback");
      Operation load{Op::kLoad, 64, d, n};
      const auto offset = ((w >> 13) & 512) | ((w >> 12) & 511);
      load.displacement = SignedField(offset, 10) * 8;
      load.memory.bits = 64;
      load.memory.stack = n == kRegisters.zero;
      if (update) load.memory.mode = native::AddressMode::kPreIndex;
      load.memory.authentication = (w & (1u << 23))
                                       ? native::AddressAuthentication::kDataB
                                       : native::AddressAuthentication::kDataA;
      return load;
    }
    case MemoryForm::kBulk: {
      using Transfer = ir::BulkTransfer;
      const unsigned family = (w >> 22) & 3;
      const bool fill = family == 3;
      const bool alternate = w & (1u << 26);
      const auto stage = fill ? (w >> 14) & 3 : family;
      if (stage == 3) return fail("reserved_bulk_stage");
      if (!features.mops) return native::Failure::Disabled(pc, "requires_mops");
      if (fill && alternate && !features.memory_tagging)
        return native::Failure::Disabled(pc, "requires_mte");
      if (d == n || d == m || n == m) return fail("overlapping_bulk_registers");
      if (d == kRegisters.zero || n == kRegisters.zero ||
          (!fill && m == kRegisters.zero))
        return fail("invalid_bulk_register");
      Operation transfer{Op::kBulkTransfer, 64, d, n, m};
      auto& bulk = transfer.bulk;
      bulk.stage = static_cast<Transfer::Stage>(stage);
      transfer.flags = bulk.stage == Transfer::Stage::kPrologue;
      bulk.write_unprivileged = w & (1u << 12);
      if (fill) {
        bulk.action = alternate ? Transfer::Action::kTaggedFill
                                : Transfer::Action::kFill;
        bulk.write_non_temporal = w & (1u << 13);
      } else {
        bulk.action = alternate ? Transfer::Action::kMove
                                : Transfer::Action::kForwardCopy;
        bulk.read_unprivileged = w & (1u << 13);
        bulk.write_non_temporal = w & (1u << 14);
        bulk.read_non_temporal = w & (1u << 15);
      }
      return transfer;
    }
    case MemoryForm::kStructure:
      return DecodeStructure(w, pc, features);
    case MemoryForm::kLiteral: {
      const bool vector = w & (1u << 26);
      const auto kind = w >> 30;
      if (kind == 3) {
        if (vector) return fail("reserved_vector_width");
        if (d >= 24) return Operation{Op::kNop, 64};
        Operation hint{Op::kPrefetch, 64, kRegisters.zero};
        hint.memory.prefetch_code = d;
        hint.memory.mode = native::AddressMode::kLiteral;
        hint.displacement = Relative((w >> 5) & 0x7ffffu, 19);
        return hint;
      }
      Operation load{Op::kRelativeLoad,
                     vector      ? 32u << kind
                     : kind == 0 ? 32u
                                 : 64u,
                     d};
      load.displacement = Relative((w >> 5) & 0x7ffffu, 19);
      load.memory.bits = vector ? load.bits : kind == 1 ? 64 : 32;
      load.memory.sign = !vector && kind == 2;
      if (vector)
        load.data_view =
            kind == 2 ? RegisterView::kVectorFull : RegisterView::kVectorLow;
      load.memory.mode = native::AddressMode::kLiteral;
      return load;
    }
    case MemoryForm::kExclusivePair:
    case MemoryForm::kExclusive: {
      op.memory.unprivileged_request = (w & (1u << 24)) != 0;
      if (op.memory.unprivileged_request && !features.lsui)
        return native::Failure::Disabled(pc, "requires_lsui");
      const bool exclusive_pair = form == MemoryForm::kExclusivePair;
      const bool load = w & (1u << 22);
      if (load && m != kRegisters.zero)
        return fail("reserved_exclusive_status");
      if (load && exclusive_pair && d == a)
        return fail("duplicate_load_destination");
      if (!load && (m == d || (exclusive_pair && m == a) ||
                    (n != kRegisters.zero && m == n)))
        return fail("overlapping_exclusive_status");
      op.op = load ? Op::kLoad : Op::kStore;
      op.bits = (w >> 30) == 3 ? 64 : 32;
      auto& access = op.memory;
      access.bits = static_cast<std::uint8_t>(8u << (w >> 30));
      access.stack = n == kRegisters.zero;
      access.exclusive = true;
      access.pair = exclusive_pair;
      if (exclusive_pair) access.second = static_cast<std::uint8_t>(a);
      if (!load) access.status = static_cast<std::uint8_t>(m);
      if (w & 0x8000)
        access.order = load ? MemoryOrder::kAcquire : MemoryOrder::kRelease;
      return op;
    }
    case MemoryForm::kFloatingAtomic: {
      if (!features.lsfe) return native::Failure::Disabled(pc, "requires_lsfe");
      using enum native::AtomicAction;
      constexpr native::AtomicAction floating[]{
          kFloatAdd, kFloatMax, kFloatMin, kFloatMaxNumber, kFloatMinNumber};
      constexpr native::AtomicAction bfloat[]{
          kBFloatAdd, kBFloatMax, kBFloatMin, kBFloatMaxNumber, kBFloatMinNumber};
      const auto size = w >> 30;
      const auto action = (w >> 12) & 7;
      const auto index = action ? action - 3 : 0;
      op.op = Op::kAtomic;
      op.bits = op.memory.bits = size ? 8u << size : 16u;
      op.data_view = RegisterView::kVectorLow;
      op.memory.stack = n == kRegisters.zero;
      op.memory.discard_result = (w & (1u << 15)) != 0;
      op.memory.action = size ? floating[index] : bfloat[index];
      // V31 is a normal destination and does not suppress acquire.
      op.memory.order = AtomicOrder(w & (1u << 23), w & (1u << 22));
      return op;
    }
    case MemoryForm::kCheckedCompare:
    case MemoryForm::kCheckedComparePair:
    case MemoryForm::kCheckedUpdate:
    case MemoryForm::kCheckedUpdatePair:
    case MemoryForm::kComparePair:
    case MemoryForm::kCompare:
    case MemoryForm::kUnprivilegedAtomic:
    case MemoryForm::kAtomicPair:
    case MemoryForm::kAtomic: {
      const bool checked_pair = form == MemoryForm::kCheckedComparePair ||
                                form == MemoryForm::kCheckedUpdatePair;
      const bool checked = checked_pair || form == MemoryForm::kCheckedCompare ||
                           form == MemoryForm::kCheckedUpdate;
      const bool pair_exchange = form == MemoryForm::kComparePair ||
                                 form == MemoryForm::kCheckedComparePair;
      const bool compare_exchange = pair_exchange || form == MemoryForm::kCompare ||
                                    form == MemoryForm::kCheckedCompare;
      const bool in_place_pair = form == MemoryForm::kAtomicPair ||
                                 form == MemoryForm::kCheckedUpdatePair;
      const auto action = (w >> 12) & 15;
      if (form == MemoryForm::kAtomicPair && !features.lse128)
        return native::Failure::Disabled(pc, "requires_lse128");
      const bool unprivileged = form == MemoryForm::kUnprivilegedAtomic ||
                                (!checked && compare_exchange && (w & (1u << 24)));
      op.memory.unprivileged_request = unprivileged;
      if (checked) {
        if (!features.translation_hardening) return native::Failure::Disabled(pc, "requires_the");
        if (checked_pair && !features.descriptor128) return native::Failure::Disabled(pc, "requires_d128");
        op.memory.write_check = (w & (1u << 30)) ? ir::WriteCheck::kSoftRestricted
                                                 : ir::WriteCheck::kRestricted;
        op.flags = true;
      } else if (unprivileged) {
        if (!features.lsui) return native::Failure::Disabled(pc, "requires_lsui");
      } else if (!features.lse && !features.lse128) {
        return native::Failure::Disabled(pc, "requires_lse");
      }
      using native::AtomicAction;
      constexpr AtomicAction actions[] = {
          AtomicAction::kAdd,         AtomicAction::kClear,
          AtomicAction::kXor,         AtomicAction::kSet,
          AtomicAction::kSignedMax,   AtomicAction::kSignedMin,
          AtomicAction::kUnsignedMax, AtomicAction::kUnsignedMin,
          AtomicAction::kExchange,
          // The checked forms allocate opcodes 9 through 11.
          AtomicAction::kClear, AtomicAction::kExchange, AtomicAction::kSet};
      op.op = Op::kAtomic;
      op.dst = compare_exchange ? m : d;
      op.right = compare_exchange ? d : m;
      if (in_place_pair) {
        // Both registers supply inputs and receive the old memory contents.
        // Unlike CASP they need not be consecutive, or start at an even ID.
        if (d == kRegisters.zero || m == kRegisters.zero)
          return fail("invalid_atomic_pair_register");
        if (d == m) return fail("overlapping_atomic_pair");
        op.memory.pair = true;
        op.right = d;
        op.extra = m;
        op.memory.second = static_cast<std::uint8_t>(m);
        op.bits = op.memory.bits = 64;
      } else if (pair_exchange) {
        if ((m | d) & 1) return fail("unaligned_atomic_register_pair");
        op.memory.pair = true;
        op.memory.second = static_cast<std::uint8_t>(m + 1);
        op.extra = d + 1;
        op.bits = checked || (w & (1u << 30)) ? 64 : 32;
        op.memory.bits = static_cast<std::uint8_t>(op.bits);
      } else {
        const unsigned size = checked ? 3u
                              : form == MemoryForm::kUnprivilegedAtomic ? 2u + (w >> 30)
                                                                        : w >> 30;
        op.bits = size == 3 ? 64 : 32;
        op.memory.bits = static_cast<std::uint8_t>(8u << size);
      }
      op.memory.stack = n == kRegisters.zero;
      op.memory.action =
          compare_exchange ? AtomicAction::kCompareExchange : actions[action];
      // CAS returns through Rs, while other operations return through Rt.
      const bool legacy_cas = compare_exchange && !checked;
      const bool acquire = op.dst != kRegisters.zero &&
                           (w & (1u << (legacy_cas ? 22 : 23)));
      const bool release = w & (1u << (legacy_cas ? 15 : 22));
      op.memory.order = AtomicOrder(acquire, release);
      return op;
    }
    case MemoryForm::kAcquireRcpc:
    case MemoryForm::kOrdered: {
      const bool acquire_rcpc = form == MemoryForm::kAcquireRcpc;
      const bool load = acquire_rcpc || (w & (1u << 22));
      const bool limited = !acquire_rcpc && !(w & 0x8000);
      if (limited && !features.lor) return native::Failure::Disabled(pc, "requires_lor");
      if (acquire_rcpc && !features.rcpc && !features.rcpc2 && !features.rcpc3)
        return native::Failure::Disabled(pc, "requires_rcpc");
      op.op = load ? Op::kLoad : Op::kStore;
      op.bits = (w >> 30) == 3 ? 64 : 32;
      op.memory.bits = static_cast<std::uint8_t>(8u << (w >> 30));
      op.memory.stack = n == kRegisters.zero;
      if (acquire_rcpc)
        op.memory.order = MemoryOrder::kAcquireRcpc;
      else if (limited)
        op.memory.order =
            load ? MemoryOrder::kLimitedAcquire : MemoryOrder::kLimitedRelease;
      else
        op.memory.order = load ? MemoryOrder::kAcquire : MemoryOrder::kRelease;
      return op;
    }
    case MemoryForm::kLscpPair:
    case MemoryForm::kOrderedPair:
    case MemoryForm::kOrderedWriteback: {
      const bool lscp = form == MemoryForm::kLscpPair;
      if (lscp && !features.lscp) return native::Failure::Disabled(pc, "requires_lscp");
      if (!lscp && !features.rcpc3) return native::Failure::Disabled(pc, "requires_rcpc3");
      const bool pair = form != MemoryForm::kOrderedWriteback;
      const bool writeback = !lscp && (!pair || !(w & (1u << 12)));
      const bool load = w & (1u << 22);
      if (writeback && n != kRegisters.zero && (n == d || (pair && n == m)))
        return fail("overlapping_writeback");
      if (pair && load && d == m) return fail("duplicate_load_destination");
      op.memory.pair = pair;
      op.memory.combined_pair = pair;
      if (pair) op.memory.second = m;
      op.op = load ? Op::kLoad : Op::kStore;
      op.bits = (w >> 30) == 3 ? 64 : 32;
      op.memory.bits = static_cast<std::uint8_t>(op.bits);
      op.memory.stack = n == kRegisters.zero;
      op.memory.order = load ? MemoryOrder::kAcquireRcpc : MemoryOrder::kRelease;
      if (lscp && load) {
        // A discarded half cancels acquisition, not the combined access.
        if (d == kRegisters.zero || m == kRegisters.zero)
          op.memory.order = MemoryOrder::kPlain;
        else if (!(w & (1u << 13)))
          op.memory.order = MemoryOrder::kAcquire;
      }
      if (!writeback) return op;
      op.memory.mode = load ? native::AddressMode::kPostIndex
                            : native::AddressMode::kPreIndex;
      const auto bytes = static_cast<int>(op.TransferBytes());
      op.displacement = load ? bytes : -bytes;
      return op;
    }
    case MemoryForm::kVectorOrdered: {
      if (!features.rcpc3) return native::Failure::Disabled(pc, "requires_rcpc3");
      const auto order = (w & (1u << 22)) ? MemoryOrder::kAcquireRcpc
                                          : MemoryOrder::kRelease;
      return DecodeMemory(op, w, pc, false, order);
    }
    case MemoryForm::kUnscaledOrdered: {
      if (!features.rcpc2 && !features.rcpc3) return native::Failure::Disabled(pc, "requires_rcpc2");
      const auto order = ((w >> 22) & 3) == 0 ? MemoryOrder::kRelease
                                              : MemoryOrder::kAcquireRcpc;
      return DecodeMemory(op, w, pc, false, order);
    }
    case MemoryForm::kPair:
      return DecodeMemory(op, w, pc, true, MemoryOrder::kPlain, features);
    case MemoryForm::kSingle:
      return DecodeMemory(op, w, pc, false, MemoryOrder::kPlain, features);
    case MemoryForm::kInvalid:
      break;
  }
  return fail("unknown_encoding");
}
}  // namespace abcd::arm64

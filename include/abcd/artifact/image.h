// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

namespace abcd::artifact {
using Bytes = std::span<const std::uint8_t>;
struct VirtualAddress {
  std::uint64_t value;
};
// Keep the caller's coordinate system (image address or relative offset).
constexpr std::optional<std::uint64_t> RelativeTarget(std::uint64_t pc, std::int64_t delta) {
  const auto magnitude = delta < 0 ? 0 - std::uint64_t(delta) : std::uint64_t(delta);
  if (delta < 0 ? magnitude > pc : magnitude > UINT64_MAX - pc) return {};
  return delta < 0 ? pc - magnitude : pc + magnitude;
}
// Physical containment only. Even offset zero does not establish a
// callable interface, the selected symbol binding, or a tail transfer.
struct CodeLocation {
  std::size_t function;
  std::uint64_t offset;
};

// An initial pointer into executable bytes, not necessarily a function
// entry or even an instruction. Both coordinates use the same image bias.
struct RelativeCodeSlot {
  std::uint64_t index;
  VirtualAddress target;
};
// An immutable file-backed execution interval, ordered by virtual address.
struct CodeWindow {
  std::uint64_t address;
  Bytes bytes;
};
// File contents only. Relocation, application writes and loader actions
// may change any of these bytes before a particular load executes.
struct DataWindow {
  std::uint64_t address;
  Bytes bytes;
};
struct SectionOffset {
  std::uint32_t section;
  std::uint64_t offset;
};
using Address = std::variant<VirtualAddress, SectionOffset>;
enum class Evidence {
  kDefinedFunction,
  kEntry,
  kDirectCall,
  kRegisterCall,
  kFrameRange,
  kSymbolControlFlow,
  kDynamicControlFlow,
  kArrayControlFlow,
  kResolverControlFlow
};
constexpr bool IsDeclaredRange(Evidence evidence) {
  return evidence == Evidence::kSymbolControlFlow || evidence == Evidence::kDynamicControlFlow ||
         evidence == Evidence::kArrayControlFlow || evidence == Evidence::kResolverControlFlow;
}
enum class DynamicEntry { kNone, kInit, kFini, kInitFini };
struct DirectCallFixup {
  std::uint64_t offset;  // Bytes from this function's entry.
  SectionOffset target;
  bool tail = false;  // Branch without a new return address.
  // Image-local relocation identity. A section symbol need not name the
  // destination function; the addend participates in resolving the entry.
  std::uint32_t symbol_table = 0, symbol_index = 0;
};
// Half-open byte interval relative to the function entry. Preserve offsets
// even when inline data separates two reachable pieces of code.
struct DataRange {
  std::uint64_t begin;
  std::uint64_t end;
};
// Immutable call-site evidence, in function-relative bytes. A missing
// table conveys no information about whether a call can unwind.
struct ExceptionRoute {
  std::uint64_t begin, end, target;
  // A mixed catch/cleanup chain must not be lowered as unconditional cleanup.
  std::size_t action = 0;  // One-based head, zero for an implicit cleanup.
};
enum class HandlerKind { kCleanup, kCatchAll, kDirect, kIndirect, kSpecification };
struct ExceptionAction {
  std::uint64_t selector;
  std::size_t next;  // Shared suffix, always smaller than this action's ID.
  HandlerKind kind = HandlerKind::kCleanup;
  std::uint64_t address = 0;  // Type descriptor or address of a pointer slot.
  bool requires_matching = false;
  // Includes the shared suffix. A specification's selector is its one-based
  // list offset, never a type index or an executable catch selector.
  bool has_specification = false;
};
// One host-confirmed load instance. Only the linked reference is rebased.
// A slot reader returns an already relocated pointer in target coordinates.
struct ExceptionTypeBinding {
  bool image_relative;
  std::optional<std::uint64_t> load_bias;

  template <class ReadSlot>
  std::optional<std::uint64_t> Resolve(const ExceptionAction& action, ReadSlot&& read) const {
    if (!load_bias || (!image_relative && *load_bias) || !action.address ||
        action.address > UINT64_MAX - *load_bias) return {};
    const auto address = action.address + *load_bias;
    if (action.kind == HandlerKind::kDirect) return address;
    if (action.kind != HandlerKind::kIndirect) return {};
    const std::optional<std::uint64_t> pointer = read(address);
    if (!pointer || !*pointer) return {};
    return pointer;
  }
};
enum class ExceptionDecision { kPropagate, kCleanup, kCatch, kUnknown };
struct ExceptionSelection {
  ExceptionDecision decision;
  std::uint64_t selector = 0;
  // Function-relative, only set when the table selects a local action.
  // This does not establish an unwind frame or authorize execution.
  std::uint64_t landing_offset = 0;
};
// Offsets are relative to the caller's canonical frame address. Register
// numbers belong to the target ABI, never to the decoder's operand IDs.
struct FrameSave {
  unsigned column;
  std::int64_t offset;
};
struct FrameRow {
  std::uint64_t begin, end;
  unsigned base;
  std::int64_t displacement;
  std::vector<FrameSave> saves;
};
// One operand in a dynamic exception specification. Offsets are one-based
// byte positions, not type indices. A missing type is an explicit list end.
struct SpecificationEntry {
  struct Type {
    std::uint64_t index;
    VirtualAddress address;
    bool indirect;
    std::size_t next_offset;
  };
  std::size_t offset;
  std::optional<Type> type;
};

// Bounded table syntax for readers only. Its handler binding or frame
// contract is unresolved. Never feed these offsets to executable routing.
struct ExceptionLayout {
  std::uint64_t personality_address;
  bool indirect;
  std::vector<ExceptionRoute> routes;
  std::vector<ExceptionAction> actions;
  std::vector<SpecificationEntry> specifications{};  // Ordered by offset, suffixes shared.
};
struct ExceptionTable {
  std::vector<ExceptionRoute> routes;
  bool verified = false;
  std::vector<FrameRow> frames{};
  std::vector<ExceptionAction> actions{};
  std::shared_ptr<const ExceptionLayout> candidate{};
  bool RequiresMatching(const ExceptionRoute& route) const {
    return route.action && actions[route.action - 1].requires_matching;
  }

  // A runtime supplies the type relationship. An unresolved earlier
  // handler must not be bypassed to reach a later catch-all.
  template <class Match>
  ExceptionSelection Select(const ExceptionRoute& route, Match match,
                            bool forced = false) const {
    if (!verified) return {ExceptionDecision::kUnknown};
    return SelectVerified(actions, route.target, route.action, match, forced);
  }

  // Also used by exported, immutable action programs. The caller binds a
  // verified route at an exact ordinary call site. A gap is not propagation.
  template <class Match>
  static ExceptionSelection SelectVerified(std::span<const ExceptionAction> actions,
                                           std::uint64_t landing, std::size_t head,
                                           Match&& match, bool forced) {
    using enum ExceptionDecision;
    if (!landing) return {head ? kUnknown : kPropagate};
    bool cleanup = !head;
    for (auto id = head; id;) {
      if (id > actions.size()) return {kUnknown};
      const auto& item = actions[id - 1];
      if (item.next >= id || item.kind == HandlerKind::kSpecification) return {kUnknown};
      id = item.next;
      if (item.kind == HandlerKind::kCleanup) {
        cleanup = true;
        continue;
      }
      if (forced) continue;
      if (item.kind != HandlerKind::kCatchAll) {
        const auto matches = match(item);
        if (!matches) return {kUnknown, item.selector};
        if (!*matches) continue;
      }
      return {kCatch, item.selector, landing};
    }
    return {cleanup ? kCleanup : kPropagate, 0, cleanup ? landing : 0};
  }
};
// Keep the exact dynamic name even when several aliases share one body.
struct VersionedSymbol {
  std::uint64_t index;
  std::string_view name;
  // A non-default symbol can have no named version.
  std::optional<std::string_view> version;
  bool non_default;
  bool weak;
  bool externally_visible = false;
};
struct Function {
  Address start;
  Evidence evidence;
  std::string_view name;
  Bytes code;
  std::string_view refusal;
  // Strictly increasing function-relative byte offsets, one target per site.
  std::vector<DirectCallFixup> calls{};
  // Binding of exact in-image transfers, not visibility to other modules.
  bool preemptible = false;
  std::vector<DataRange> embedded_data{};
  // Nonzero for inferred disjoint runs. code retains the original byte span.
  std::size_t fragmented_instructions = 0;
  std::shared_ptr<const ExceptionTable> exceptions{};
  // A linkage hint only. The runtime must confirm the actual binding.
  bool resume_candidate = false;
  // Other function symbols at this exact location, excluding the primary name.
  // Linked images publish sorted distinct aliases and versions in dynamic index order.
  std::vector<std::string_view> aliases{};
  std::vector<VersionedSymbol> versioned_symbols{};
  DynamicEntry dynamic_entry = DynamicEntry::kNone;
};
enum class SymbolKind { kUnknown, kFunction, kData, kThreadLocal, kUntyped };
struct RequiredVersion {
  std::string_view name;
  std::string_view dependency;
  bool weak;
};
struct UndefinedSymbol {
  std::uint64_t index;
  std::string_view name;
  SymbolKind kind;
  bool weak;
  std::optional<RequiredVersion> version{};
  bool external_lookup = true;
};
struct UnversionedFunction {
  VirtualAddress entry;
  std::uint64_t index;
  std::string_view name;
  bool weak;
};
// A loader declaration, not the contents of the destination. The numeric
// relocation type belongs to the file format and target architecture.
struct ImportWrite {
  std::uint64_t symbol_index;
  VirtualAddress destination;
  std::uint32_t relocation_type;
  unsigned bytes;
  std::int64_t addend;
};
// Dynamic definition named by a procedure or pointer slot. Its value is not the
// address of the stub or proof of the selected runtime implementation.
struct ProcedureDefinition {
  std::uint64_t symbol_index;
  VirtualAddress destination;
  VirtualAddress definition;
  std::string_view name;
  bool weak = false;
};
// A non-callable object declaration. The loader may select a different
// definition, and a subsequent store may replace the pointer again.
struct ObjectDefinition {
  std::uint64_t symbol_index;
  VirtualAddress destination, definition;
  std::uint64_t bytes;
  std::string_view name;
  bool weak;
};
// The loader stores the resolver's result, never an inferred direct callee.
struct ProcedureResolver {
  VirtualAddress destination, resolver;
};
// Initial image coordinates only. An earlier callback may rewrite a slot.
struct LifecycleSlot {
  enum class Array { kPreinit, kInit, kFini };
  enum class Encoding { kFixed, kRela, kRelr };
  Array array;
  Encoding encoding;
  std::uint64_t index;
  VirtualAddress location, target;
};
// The symbol or result slot denotes the selected implementation. Only
// the resolver itself is located at entry.
struct ResolverReference {
  VirtualAddress entry;
  std::variant<VersionedSymbol, VirtualAddress> origin;
};
// Declarations from the image, never proof of the selected runtime provider.
struct ModuleInfo {
  std::string_view name;
  std::vector<std::string_view> needed;
  std::vector<UndefinedSymbol> undefined_symbols;
  bool incomplete = false;
  // Loader declaration only. No evidence of the runtime slot contents.
  bool signed_procedure_slots = false;
  // Absent when the loader's relocation view could not be verified.
  std::optional<std::vector<ImportWrite>> import_writes;
  // Local entries outside the declared prefix of a loader-confirmed DYNSYM.
  std::size_t late_local_symbols = 0;
  std::size_t misaligned_notes = 0;
  std::size_t detached_objects = 0;
  std::size_t verified_data_writes = 0;
  bool incomplete_versions = false;
  // Indices of unambiguous full function pointer writes, ordered by slot.
  // An address match identifies a declaration, never the loaded value.
  std::vector<std::size_t> function_slots{};
  // Unique loader jump slots in address order. A procedure use does not
  // change the imported symbol's declared type or prove its runtime value.
  std::vector<std::size_t> procedure_slots{};
  // Ordered by target, array and physical index. Repeated slots are significant.
  std::vector<LifecycleSlot> lifecycle_slots{};
  // Sorted by resolver address, then symbol index or result slot.
  std::vector<ResolverReference> resolvers{};
  // Disjoint from function_slots. Data and untyped imports may supply
  // an intermediate address but never establish a function declaration.
  std::vector<std::size_t> other_pointer_slots{};
  // Verified local-first lookup for references originating in this module.
  // Does not identify the contents of any runtime slot.
  bool symbolic_lookup = false;
  // Exact loader table and complete version information of a shared library.
  bool function_provider = false;
  // Visible global declarations without a named version. Resolve the address
  // against the final code index before assigning a function number.
  std::vector<UnversionedFunction> unversioned_functions{};
  // Non-PLT pointer writes naming a definition, sorted by destination.
  std::vector<ProcedureDefinition> pointer_definitions{};
  std::vector<ObjectDefinition> object_slots{};

  const ObjectDefinition* FindObjectSlot(VirtualAddress address) const {
    const auto it = std::ranges::lower_bound(object_slots, address.value, {},
        [](const auto& d) { return d.destination.value; });
    return it != object_slots.end() && it->destination.value == address.value ? &*it : nullptr;
  }

  const ProcedureDefinition* FindPointerDefinition(VirtualAddress address) const {
    const auto it = std::ranges::lower_bound(pointer_definitions, address.value, {},
        [](const auto& d) { return d.destination.value; });
    return it != pointer_definitions.end() && it->destination.value == address.value ? &*it : nullptr;
  }

  const ImportWrite* FindFunctionSlot(VirtualAddress address) const {
    return FindSlot(function_slots, address);
  }

  const ImportWrite* FindProcedureSlot(VirtualAddress address) const {
    return FindSlot(procedure_slots, address);
  }

  const ImportWrite* FindPointerSlot(VirtualAddress address) const {
    if (const auto* write = FindSlot(other_pointer_slots, address)) return write;
    return FindFunctionSlot(address);
  }

  // Sparse declarations are in dynamic symbol table order. A declaration
  // says nothing about the provider selected by the loader.
  const UndefinedSymbol* FindUndefined(std::uint64_t index) const {
    if (!index || incomplete) return nullptr;
    const auto it = std::ranges::lower_bound(undefined_symbols, index, {}, &UndefinedSymbol::index);
    return it != undefined_symbols.end() && it->index == index ? &*it : nullptr;
  }

 private:
  const ImportWrite* FindSlot(std::span<const std::size_t> slots, VirtualAddress address) const {
    if (!import_writes || incomplete || slots.empty()) return nullptr;
    const auto slot = [&](std::size_t id) { return (*import_writes)[id].destination.value; };
    const auto it = std::ranges::lower_bound(slots, address.value, {}, slot);
    return it != slots.end() && slot(*it) == address.value ? &(*import_writes)[*it] : nullptr;
  }
};
enum class Architecture { kArm64 };
enum class ByteOrder { kLittle, kBig };
// All names and code views borrow the caller's immutable, pinned input.
// A validated prefix for an entry whose full extent was rejected. It may
// not supply instructions to function recovery, binding or call summaries.
struct EntryWindow {
  std::size_t function;
  Bytes bytes;
};
struct Image {
  Architecture architecture;
  ByteOrder data_order;
  std::vector<Function> functions;
  std::vector<DataWindow> data_windows{};
  // Non-overlapping sized data definitions, never inferred by scanning
  // adjacent pointers. Views borrow the same backing file as data_windows.
  std::vector<DataWindow> data_objects{};
  // Sparse, ordered by function index. Borrows the same immutable image.
  std::vector<EntryWindow> entry_windows{};
};
}  // namespace abcd::artifact

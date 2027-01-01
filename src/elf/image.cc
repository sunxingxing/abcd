// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/elf/image.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>

#include "packed_rela.h"
#include "unwind_rows.h"

namespace abcd::elf {
namespace {
using artifact::Bytes;
using U64 = std::uint64_t;
using U32 = std::uint32_t;
using Key = std::pair<U32, U64>;

// The version tables use the System V ELF name hash even in images
// whose dynamic symbol lookup uses only GNU hash buckets.
constexpr U32 VersionNameHash(std::string_view text) {
  U32 value = 0;
  for (unsigned char byte : text) {
    value = (value << 4) + byte;
    const auto high = value & 0xf0000000u;
    value = (value ^ (high >> 24)) & ~high;
  }
  return value;
}

// AAELF64 dynamic relocations. Model the loader's storage, never the
// resulting value (including the result of an indirect resolver).
enum class DynamicFixup : U32 {
  kAbsolute = 257,
  kAuthenticatedAbsolute = 0x244,
  kGlobalData = 1025,
  kJumpSlot = 1026,
  kRelative = 1027,
  kTlsImplementation1 = 1028,
  kTlsImplementation2 = 1029,
  kTlsThreadOffset = 1030,
  kTlsDescriptor = 1031,
  kIndirectRelative = 1032,
  kAuthenticatedRelative = 0x411,
};
constexpr unsigned kMaxFixupBytes = 16;
constexpr U64 FirstPossibleFixup(U64 address) {
  return address >= kMaxFixupBytes ? address - (kMaxFixupBytes - 1) : 0;
}
constexpr unsigned FixupBytes(U32 type) {
  switch (type) {
    case 259:  // ABS16
    case 262:  // PREL16
      return 2;
    case 258:  // ABS32
    case 261:  // PREL32
    case 282:  // JUMP26
    case 283:  // CALL26
      return 4;
    case static_cast<U32>(DynamicFixup::kTlsDescriptor):
      return kMaxFixupBytes;  // Resolver and argument, two ELF64 words.
    default:
      return 8;
  }
}
bool SupportedFixup(DynamicFixup type, U64 symbol) {
  using enum DynamicFixup;
  switch (type) {
    case kRelative:
    case kAuthenticatedRelative:
    case kIndirectRelative:
      return symbol == 0;
    case kAbsolute:
    case kAuthenticatedAbsolute:
    case kGlobalData:
    case kJumpSlot:
    case kTlsImplementation1:
    case kTlsImplementation2:
    case kTlsThreadOffset:
    case kTlsDescriptor:
      return true;
  }
  return false;
}

void Require(bool ok, std::string_view message) {
  if (!ok) throw Error{message};
}
bool Contains(U64 length, U64 at, U64 size) {
  return at <= length && size <= length - at;
}
struct Reader {
  Bytes bytes;
  bool big;
  Bytes Range(U64 at, U64 length) const {
    Require(Contains(bytes.size(), at, length), "file_range");
    return bytes.subspan(static_cast<std::size_t>(at),
                         static_cast<std::size_t>(length));
  }
  U64 Get(U64 at, unsigned width) const {
    const auto data = Range(at, width);
    U64 value = 0;
    for (unsigned i = 0; i < width; ++i)
      value = (value << 8) | data[big ? i : width - i - 1];
    return value;
  }
  U32 Word(U64 at) const { return static_cast<U32>(Get(at, 4)); }
  void Table(U64 at, U64 count, U64 size) const {
    Require(at <= bytes.size() && size && count <= (bytes.size() - at) / size,
            "table_range");
  }
};
struct Section {
  U32 type;
  U64 flags, addr, file, size;
  U32 link, info;
  U64 stride;
};
struct Segment {
  U64 file, filesz, memsz;
  U32 flags;
  bool ContainsCode(U64 offset, U64 size) const {
    return (flags & 3) == 1 && Contains(filesz, offset, size);
  }
  bool ReadableData() const { return (flags & 5) == 4; }
};
struct DirectoryError {
  enum class Ranges { kFrames, kVerifiedDynamicSymbols };
  Error original;
  Ranges ranges = Ranges::kFrames;
};
struct Symbol {
  U32 section;
  U64 offset, size;
  std::string_view name;
  bool preemptible;
  artifact::Evidence evidence = artifact::Evidence::kDefinedFunction;
  bool conflict = false;
  std::vector<std::string_view> aliases{};
  std::vector<artifact::VersionedSymbol> versions{};
  bool framed = false;
  bool named_dynamic = false;
  bool ambiguous_dynamic_binding = false;
  bool bounded_resolver = false;
  artifact::DynamicEntry dynamic_entry = artifact::DynamicEntry::kNone;
};
struct Parser {
  Reader r;
  Object out;
  std::vector<Section> sections;
  std::map<U64, Segment> loads;
  std::map<Key, Symbol> definitions;
  std::map<Key, bool> mappings;
  struct Relocation {
    unsigned span = 0;
    bool tail = false;
    bool duplicate = false;
    std::optional<artifact::SectionOffset> call;
    U32 symbol_table = 0, symbol_index = 0;
  };
  std::map<Key, Relocation> relocations;
  static bool OrdinaryCode(const Section& section) {
    // Require allocated executable bytes. Reject writable, mergeable,
    // grouped, compressed and linker-excluded code on either side.
    constexpr U64 allocatedExecutable = 0x6;
    constexpr U64 unsupported = 0x1 | 0x10 | 0x200 | 0x800 | 0x80000000ull;
    return section.type == 1 &&
           (section.flags & allocatedExecutable) == allocatedExecutable &&
           !(section.flags & unsupported);
  }
  std::optional<artifact::SectionOffset> LocalCall(const Section& table,
                                                   U64 symbol,
                                                   U64 addend) const {
    // Only STB_LOCAL definitions in ordinary allocated executable sections.
    if (table.type != 2 || !symbol || symbol >= table.info) return {};
    const auto p = table.file + 24 * symbol;
    const auto info = r.Get(p + 4, 1);
    const auto section = static_cast<U32>(r.Get(p + 6, 2));
    if (!section || section >= sections.size() || section >= 0xff00 ||
        r.Get(p + 5, 1) != 0)
      return {};
    const auto& dest = sections[section];
    if (!OrdinaryCode(dest)) return {};
    const auto value = r.Get(p + 8, 8);
    if (info == 2 && !addend && r.Get(p + 16, 8) != 0)
      return artifact::SectionOffset{section, value};
    if (info == 3 && !value && addend < dest.size && !(addend % 4))
      return artifact::SectionOffset{section, addend};
    return {};
  }
  void AddRelocation(U32 domain, U64 address, U32 type,
                     std::optional<artifact::SectionOffset> call = {},
                     U32 symbol_table = 0, U32 symbol_index = 0) {
    auto& entry = relocations[{domain, address}];
    entry.duplicate |= entry.span != 0;
    entry.call = entry.span ? std::nullopt : call;
    if (entry.call) {
      entry.symbol_table = symbol_table;
      entry.symbol_index = symbol_index;
    }
    entry.tail = type == 282;
    entry.span = std::max(entry.span, FixupBytes(type));
  }
  bool unverified_dynamic = false;
  bool linkage_conflict = false;
  bool first_hash = false;
  bool interpreter = false;
  std::optional<U64> dynamic_header{};
  U64 frame_header = 0;
  U32 frame_section = 0;
  U32 language_section = 0;
  std::map<Key, artifact::ExceptionTable> exception_tables{};
  bool position_independent_executable = false;
  bool has_code_symbol = false;
  bool complete_frame_ranges = false;
  std::optional<U64> initializer{}, finalizer{};
  using Slot = artifact::LifecycleSlot;
  struct LifecycleArray {
    Slot::Array kind;
    const Section* section;
  };
  std::vector<LifecycleArray> lifecycle_arrays{};
  std::vector<Slot> lifecycle_slots{};
  using Resolver = artifact::ResolverReference;
  std::vector<Resolver> resolvers{};
  std::vector<Object::RelativeWrite> relative_writes{};
  std::vector<Object::RelativeWrite> data_writes{};
  std::map<U64, U64> resolver_limits{};

  void RecordSlot(U64 at, Slot::Encoding encoding, U64 addend = 0) {
    if (at % 8) return;
    for (const auto& [kind, section] : lifecycle_arrays) {
      if (at < section->addr || at - section->addr >= section->size) continue;
      const auto offset = at - section->addr;
      const auto target = encoding == Slot::Encoding::kRela ? addend : r.Get(section->file + offset, 8);
      if (target && !(target % 4) && !Code(target, 4).empty())
        lifecycle_slots.push_back({kind, encoding, offset / 8, {at}, {target}});
      return;
    }
  }
  // ET_REL offsets belong to a section. Linked aliases share a VA, even
  // across symbol tables. A size-less alias carries PCS evidence too.
  std::set<Key> variant_pcs{};
  std::set<U32> ambiguous_code_sections{};
  // Section-relative exclusive ends for sized owners outside the function
  // index. A reservation excludes bytes, but never establishes an entry.
  std::map<Key, U64> code_reservations{};
  Key PcsKey(U32 section, U64 address) const {
    return {Relative() ? section : 0, address};
  }
  bool UsesVariantPcs(U32 section, U64 address) const {
    return variant_pcs.contains(PcsKey(section, address));
  }

  bool HasFrameMetadata() const { return frame_header || frame_section; }

  // Dynamic table addresses are linked VAs. Translate only file-backed
  // ranges fully contained in a single validated load segment.
  std::optional<U64> FileOffset(U64 va, U64 size, U32 required = 0) const {
    auto it = loads.upper_bound(va);
    if (it == loads.begin()) return {};
    const auto& [base, seg] = *--it;
    if ((seg.flags & required) != required || !Contains(seg.filesz, va - base, size))
      return {};
    return seg.file + (va - base);
  }
  bool DataTarget(U64 va, U64 width = 8) const {
    auto it = loads.upper_bound(va);
    if (it == loads.begin()) return false;
    const auto& [base, seg] = *--it;
    return (seg.flags & 3) == 2 && Contains(seg.memsz, va - base, width);
  }
  static constexpr U32 kStandardRelrSection = 19;
  static constexpr U32 kAndroidRelrSection = 0x6fffff00;
  static constexpr U32 kAuthRelrSection = 0x70000004;
  static bool IsRelr(U32 type) {
    return type == kStandardRelrSection || type == kAndroidRelrSection ||
           type == kAuthRelrSection;
  }

  // Merge ordinary and authenticated relative writes by storage address.
  // No pointer value or authentication result is inferred from a write.
  struct RelrCursor {
    const Section* section;
    U64 position = 0, base = 0, bits = 0;
    std::optional<U64> address{};
    std::vector<Object::Checkpoint>* checkpoints = nullptr;
    bool Next(const Reader& reader) {
      address.reset();
      if (!section) return true;
      while (!bits) {
        if (position == section->size) return true;
        // A restart point stores the base before decoding this word.
        // A direct address can jump forward, so base is a lower bound.
        if (checkpoints && position % (64 * 8) == 0)
          checkpoints->push_back({base, position});
        const auto word = reader.Get(section->file + position, 8);
        position += 8;
        if (!(word & 1)) {
          if (word < base || word > UINT64_MAX - 8) return false;
          address = word;
          base = word + 8;
          return true;
        }
        if (position == 8 || base > UINT64_MAX - 63 * 8) return false;
        bits = word >> 1;
        base += 63 * 8;
      }
      address = base - 63 * 8 + 8 * std::countr_zero(bits);
      bits &= bits - 1;
      return true;
    }
  };

  template <class Writable>
  bool CheckRelr(const Section* ordinary, const Section* authenticated, Writable writable) {
    RelrCursor plain{ordinary}, auth{authenticated};
    std::vector<Object::Checkpoint> checkpoints;
    if (ordinary && out.kind == Kind::kShared) plain.checkpoints = &checkpoints;
    if (!plain.Next(r) || !auth.Next(r)) return false;
    auto other = relocations.begin();
    U64 end = 0;
    while (plain.address || auth.address) {
      auto& cursor = !auth.address || (plain.address && *plain.address < *auth.address)
                         ? plain : auth;
      const auto at = *cursor.address;
      if (at < end || !writable(at, 8)) return false;
      end = at + 8;
      while (other != relocations.end() && other->first.second < at) {
        if (at - other->first.second < other->second.span) return false;
        ++other;
      }
      if (other != relocations.end() && other->first.second < end) return false;
      if (&cursor == &plain && !lifecycle_arrays.empty()) RecordSlot(at, Slot::Encoding::kRelr);
      if (!cursor.Next(r)) return false;
    }
    if (!checkpoints.empty()) {
      out.relative_words = r.Range(ordinary->file, ordinary->size);
      out.checkpoints = std::move(checkpoints);
    }
    return true;
  }
  enum Tag : U64 {
    kNeeded = 1,
    kPltSize = 2,
    kPltGot = 3,
    kHash = 4,
    kStrings = 5,
    kSymbols = 6,
    kStringSize = 10,
    kSymbolEntry = 11,
    kInit = 12,
    kFini = 13,
    kInitArray = 25,
    kFiniArray = 26,
    kInitArraySize = 27,
    kFiniArraySize = 28,
    kPreinitArray = 32,
    kPreinitArraySize = 33,
    kSoname = 14,
    kSymbolic = 16,
    kFlags = 30,
    kGnuHash = 0x6ffffef5,
    kRela = 7,
    kRelaSize = 8,
    kRelaEntry = 9,
    kAndroidRela = 0x60000011,
    kAndroidRelaSize = 0x60000012,
    kPltKind = 20,
    kJumpRel = 23,
    kRelrSize = 35,
    kRelr = 36,
    kRelrEntry = 37,
    kBtiPlt = 0x70000001,
    kPacPlt = 0x70000003,
    kAuthRelrSize = 0x70000011,
    kAuthRelr = 0x70000012,
    kAuthRelrEntry = 0x70000013,
    kTlsDescriptorPlt = 0x6ffffef6,
    kTlsDescriptorGot = 0x6ffffef7,
    kRelativeCount = 0x6ffffff9,
    kVersionSymbols = 0x6ffffff0,
    kVersionDefinitions = 0x6ffffffc,
    kVersionDefinitionCount = 0x6ffffffd,
    kVersionNeeds = 0x6ffffffe,
    kVersionNeedCount = 0x6fffffff,
    kFlags1 = 0x6ffffffb
  };

  U64 MappedTable(U64 address, U64 bytes) const {
    auto file = FileOffset(address, bytes);
    Require(file.has_value(), "dynamic_table_range");
    return *file;
  }

  // Use the last nonempty bucket's chain terminator to find the end.
  // Check the boundaries of all preceding chains in a single linear walk.
  struct SymbolCount {
    U64 minimum;
    bool exact;
  };
  SymbolCount GnuSymbolCount(U64 va, U64 extent, U64 bound) const {
    const auto file = MappedTable(va, 16);
    const U64 buckets = r.Word(file), first = r.Word(file + 4),
              bloom = r.Word(file + 8);
    Require(buckets && first && std::has_single_bit(bloom) && first <= bound,
            "gnu_hash_header");
    const U64 start = 16 + 8 * bloom, chains = start + 4 * buckets;
    Require(chains <= extent, "gnu_hash_range");
    const U64 available = (extent - chains) / 4;
    U64 count = first;
    for (U64 i = 0; i < buckets; ++i) {
      U64 index = r.Word(file + start + 4 * i);
      if (!index) continue;
      Require(index == count, "gnu_hash_bucket");
      for (;;) {
        Require(count < bound && count - first < available, "gnu_hash_chain");
        auto hash = r.Word(file + chains + 4 * (count - first));
        ++count;
        if (hash & 1) break;
      }
    }
    // With no populated buckets GNU ld can leave symoffset at one even
    // when additional local section symbols precede the string table.
    return {count, count != first};
  }

  void CheckSymbolStrings(U64 file, U64 size) const {
    // Index zero denotes no name. The final NUL bounds every valid suffix.
    Require(size && !r.Get(file, 1) && !r.Get(file + size - 1, 1),
            "symbol_strings");
  }

  SymbolCount DynamicSymbolCount(const std::map<U64, U64>& tags) const {
    if (!tags.contains(kSymbols)) return {0, true};
    Require(tags.contains(kStrings) && tags.contains(kStringSize) &&
                tags.contains(kSymbolEntry) && tags.at(kSymbolEntry) == 24,
            "dynamic_symbol_table");
    const U64 symbols = tags.at(kSymbols), strings = tags.at(kStrings),
              length = tags.at(kStringSize);
    CheckSymbolStrings(MappedTable(strings, length), length);
    Require(symbols < strings || symbols - strings >= length,
            "dynamic_symbol_overlap");
    // A missing terminator must not let a hash chain consume the next table.
    auto extent = [&](Tag key) {
      const auto at = tags.at(key);
      MappedTable(at, 1);
      const auto& [base, segment] = *std::prev(loads.upper_bound(at));
      U64 bytes = segment.filesz - (at - base);
      for (auto tag :
           {kSymbols, kStrings, kHash, kGnuHash, kRelr, kAuthRelr, kRela, kAndroidRela, kJumpRel}) {
        if (tag == key || !tags.contains(tag)) continue;
        const auto next = tags.at(tag);
        if (next >= at) bytes = std::min(bytes, next - at);
      }
      return bytes;
    };
    const U64 bound = extent(kSymbols) / 24;
    U64 count = 0;
    if (tags.contains(kHash)) {
      const auto va = tags.at(kHash), file = MappedTable(va, 8);
      const U64 buckets = r.Word(file);
      count = r.Word(file + 4);
      Require(buckets && count && count <= bound, "sysv_hash_header");
      Require(8 + 4 * (buckets + count) <= extent(kHash), "sysv_hash_range");
      for (U64 i = 0; i < buckets + count; ++i)
        Require(r.Word(file + 8 + 4 * i) < count, "sysv_hash_index");
    }
    if (tags.contains(kGnuHash)) {
      const auto entries =
          GnuSymbolCount(tags.at(kGnuHash), extent(kGnuHash), bound);
      if (!count) return entries;
      Require(
          entries.exact ? count == entries.minimum : count >= entries.minimum,
          "dynamic_symbol_count");
    }
    Require(count, "missing_dynamic_hash");
    return {count, true};
  }

  U64 DynamicSymbols(const std::map<U64, U64>& tags, SymbolCount bound) {
    const U64 count = bound.minimum;
    module.incomplete |= !bound.exact;
    if (count) {
      const auto length = tags.at(kStringSize);
      ReadSymbols(MappedTable(tags.at(kSymbols), 24 * count), 24 * count,
                  MappedTable(tags.at(kStrings), length), length, std::nullopt,
                  true);
    }
    return count;
  }

  // Only publish names after checking that the loader selected these bytes.
  // The symbol records are collected during the existing symbol walk.
  artifact::ModuleInfo module{};
  std::size_t pending_local_symbols = 0;
  // Map nodes remain stable through version validation, before range pruning.
  struct DynamicFunction {
    Symbol* owner;
    U64 index;
    std::string_view name;
    bool weak;
    U64 value;
    bool externally_visible;
    bool unversioned = true;
  };
  std::vector<DynamicFunction> dynamic_functions{};
  struct DynamicObject {
    U64 index, value, size;
    std::string_view name;
    bool weak;
  };
  std::vector<DynamicObject> dynamic_objects{};
  std::set<U64> detached_symbols;
  const Section* detached_relocations = nullptr;
  bool verified_detached_table = false;
  // A linked relocation section may describe several data regions. Only
  // the exact loader table can discharge an out-of-section target.
  const Section* procedure_relocations = nullptr;
  const Section* data_relocations = nullptr;
  void ModuleNames(const std::map<U64, U64>& tags, std::span<const U64> needed,
                   std::optional<U64> soname) {
    if (!soname && needed.empty()) return;
    const auto address = tags.find(kStrings), size = tags.find(kStringSize);
    if (address == tags.end() || size == tags.end() || !size->second) {
      module.incomplete = true;
      return;
    }
    const auto file = FileOffset(address->second, size->second);
    if (!file || r.Get(*file, 1) || r.Get(*file + size->second - 1, 1)) {
      module.incomplete = true;
      return;
    }
    auto name = [&](U64 at) -> std::string_view {
      if (at >= size->second || !r.Get(*file + at, 1)) {
        module.incomplete = true;
        return {};
      }
      return reinterpret_cast<const char*>(r.bytes.data() + *file + at);
    };
    if (soname) module.name = name(*soname);
    for (auto at : needed) {
      const auto library = name(at);
      if (library.empty()) {
        module.needed.clear();
        return;
      }
      module.needed.push_back(library);
    }
  }

  // Keep a loader lower bound distinct from an exact count even if a
  // section supplies an extent. Only the latter supports local binding.
  std::optional<SymbolCount> MatchedSymbols(const std::map<U64, U64>& tags) const {
    if (sections.empty()) return DynamicSymbolCount(tags);
    const Section* symbols = nullptr;
    for (const auto& section : sections) {
      if (section.type != 11) continue;
      if (symbols) return {};
      symbols = &section;
    }
    if (!symbols) {
      if (tags.contains(kSymbols)) return {};
      return SymbolCount{0, true};
    }
    SymbolCount count{};
    try {
      count = DynamicSymbolCount(tags);
      const auto actual = symbols->size / 24;
      if (actual < symbols->info || actual < count.minimum ||
          (count.exact && actual != count.minimum))
        return {};
    } catch (const Error&) {
      // An optional discovery proof must not invalidate independent ranges.
      return {};
    }
    const auto& strings = sections[symbols->link];
    if (!tags.contains(kSymbols) || tags.at(kSymbols) != symbols->addr ||
        !tags.contains(kSymbolEntry) || tags.at(kSymbolEntry) != symbols->stride ||
        !tags.contains(kStrings) || tags.at(kStrings) != strings.addr ||
        !tags.contains(kStringSize) || tags.at(kStringSize) != strings.size ||
        FileOffset(symbols->addr, symbols->size) != symbols->file ||
        FileOffset(strings.addr, strings.size) != strings.file) return {};
    return count;
  }

  // Validate both directions of the shared GNU version index before
  // publishing any names. This has no bearing on relocation or binding.
  bool SymbolVersions(const std::map<U64, U64>& tags, U64 symbol_count) {
    if (!tags.contains(kVersionNeeds) && !tags.contains(kVersionNeedCount) &&
        !tags.contains(kVersionDefinitions) && !tags.contains(kVersionDefinitionCount) &&
        !tags.contains(kVersionSymbols)) return true;
    if (module.incomplete || !tags.contains(kVersionSymbols) ||
        !tags.contains(kStrings) || !tags.contains(kStringSize)) return false;
    const auto versym = tags.at(kVersionSymbols), length = tags.at(kStringSize);
    const auto strings = FileOffset(tags.at(kStrings), length);
    if (!strings || !length || r.Get(*strings + length - 1, 1) || versym % 2) return false;
    const Section *indices = nullptr, *requirements = nullptr, *provided = nullptr;
    for (const auto& section : sections) {
      if (section.type == 0x6fffffff) {  // SHT_GNU_versym
        if (indices) return false;
        indices = &section;
      } else if (section.type == 0x6ffffffe) {  // SHT_GNU_verneed
        if (requirements) return false;
        requirements = &section;
      } else if (section.type == 0x6ffffffd) {  // SHT_GNU_verdef
        if (provided) return false;
        provided = &section;
      }
    }
    if (!sections.empty()) {
      if (!indices || indices->link >= sections.size() ||
          indices->addr != versym || indices->stride != 2) return false;
      const auto& symbols = sections[indices->link];
      if (symbols.type != 11) return false;
      symbol_count = symbols.size / 24;
    }
    if (!symbol_count) return false;
    const auto table = FileOffset(versym, symbol_count * 2);
    if (!table || (indices && (indices->size != symbol_count * 2 ||
                              indices->file != *table))) return false;
    auto valid_name = [&](U32 offset) {
      return offset && offset < length && r.Get(*strings + offset, 1);
    };
    std::map<U32, artifact::RequiredVersion> imports;
    std::map<U32, std::string_view> exports;
    const auto* names = reinterpret_cast<const char*>(r.bytes.data() + *strings);
    // Only a validated offset in this string table identifies a name.
    // Reuse its computation, but check each header's own recorded value.
    struct VersionName { std::string_view text; U32 hash; };
    std::map<U32, VersionName> version_names;
    auto version_name = [&](U32 offset) -> const VersionName& {
      auto [it, inserted] = version_names.try_emplace(offset);
      if (inserted) {
        const std::string_view text = names + offset;
        it->second = {text, VersionNameHash(text)};
      }
      return it->second;
    };
    constexpr U32 mask = 0x7fff;
    // Verdef and Verneed both use forward relative links. The first
    // Verdaux names its definition, later entries name parent versions.
    auto read_list = [&](Tag address, Tag count_tag, const Section* section) {
      if (!tags.contains(address)) return !section && !tags.contains(count_tag);
      if (!tags.contains(count_tag)) return false;
      const bool defining = address == kVersionDefinitions;
      const U64 header = defining ? 20 : 16;
      const U64 member = defining ? 8 : 16;
      const auto at = tags.at(address), count = tags.at(count_tag);
      const auto start = FileOffset(at, header);
      if (!start || !count || at % 4 || (versym < at && at - versym < symbol_count * 2))
        return false;
      if (indices && (!section || section->addr != at || section->info != count ||
                      section->link != sections[indices->link].link ||
                      FileOffset(at, section->size) != section->file)) return false;
      const auto& [base, segment] = *std::prev(loads.upper_bound(at));
      U64 available = section ? section->size : segment.filesz - (at - base);
      for (auto tag : {kVersionSymbols, kVersionDefinitions, kVersionNeeds, kSymbols,
                       kStrings, kHash, kGnuHash, kRela, kJumpRel, kAndroidRela, kRelr, kAuthRelr}) {
        if (tag != address && tags.contains(tag) && tags.at(tag) >= at)
          available = std::min(available, tags.at(tag) - at);
      }
      // Definition headers and their name chains need not be interleaved.
      // A repeated auxiliary start may reuse a previously validated suffix
      // only with the same remaining count. Headers never share storage.
      struct Occupant { U64 end, remaining; };
      std::map<U64, Occupant> occupied;
      auto claim = [&](U64 offset, U64 size, U64 remaining, bool& reused) {
        const auto next = occupied.lower_bound(offset);
        if (next != occupied.end() && next->first == offset) {
          reused = remaining && remaining == next->second.remaining;
          return reused;
        }
        if ((next != occupied.end() && offset + size > next->first) ||
            (next != occupied.begin() && std::prev(next)->second.end > offset)) return false;
        occupied.emplace_hint(next, offset, Occupant{offset + size, remaining});
        return true;
      };
      U64 cursor = 0;
      for (U64 i = 0; i < count; ++i) {
        if (!Contains(available, cursor, header)) return false;
        bool reused = false;
        if (defining && !claim(cursor, header, 0, reused)) return false;
        const auto p = *start + cursor;
        const auto entries = r.Get(p + (defining ? 6 : 2), 2);
        const auto first = r.Word(p + header - 8), next = r.Word(p + header - 4);
        if (r.Get(p, 2) != 1 || !entries || first < header || first % 4 || next % 4 ||
            (next == 0) != (i + 1 == count) || next > available - cursor) return false;
        const U64 limit = !defining && next ? next : available - cursor;
        const auto file = defining ? 0 : r.Word(p + 4);
        if (!defining && !valid_name(file)) return false;
        const std::string_view dependency = names + file;
        U64 aux = first;
        for (U64 j = 0; j < entries; ++j) {
          if (!Contains(limit, aux, member) ||
              (defining && !claim(cursor + aux, member, entries - j, reused))) return false;
          const auto a = p + aux;
          const auto name = r.Word(a + member - 8), step = r.Word(a + member - 4);
          if (!valid_name(name) || (step == 0) != (j + 1 == entries) ||
              (step && (step < member || step % 4))) return false;
          if (!defining) {
            const auto& requested = version_name(name);
            if (requested.hash != r.Word(a)) return false;
            const auto flags = r.Get(a + 4, 2);
            const auto index = static_cast<U32>(r.Get(a + 6, 2)) & mask;
            if (index < 2 || (flags & ~U64{2}) || exports.contains(index) ||
                !imports.emplace(index, artifact::RequiredVersion{
                    requested.text, dependency, bool(flags & 2)}).second)
              return false;
          } else if (!j) {
            const auto& declared = version_name(name);
            if (declared.hash != r.Word(p + 8)) return false;
            const auto flags = r.Get(p + 2, 2);
            const auto index = static_cast<U32>(r.Get(p + 4, 2));
            if (!index || index > mask || (flags & ~U64{3}) ||
                (index == 1) != bool(flags & 1) || !exports.emplace(index, declared.text).second)
              return false;
          }
          if (reused) break;
          aux += step;
        }
        cursor += next;
      }
      return true;
    };
    if (!read_list(kVersionDefinitions, kVersionDefinitionCount, provided) ||
        !read_list(kVersionNeeds, kVersionNeedCount, requirements)) return false;
    auto version = [&](const auto& symbol) {
      return static_cast<U32>(r.Get(*table + 2 * symbol.index, 2));
    };
    for (const auto& symbol : module.undefined_symbols) {
      const auto id = version(symbol) & mask;
      if (id > 1 && !imports.contains(id)) return false;
    }
    for (const auto& symbol : dynamic_functions) {
      const auto id = version(symbol) & mask;
      if (id > 1 && !exports.contains(id)) return false;
    }
    // Relocation references are collected only after reading versions.
    for (const auto& ref : resolvers) {
      const auto id = version(std::get<artifact::VersionedSymbol>(ref.origin)) & mask;
      if (id > 1 && !exports.contains(id)) return false;
    }
    for (auto& symbol : module.undefined_symbols) {
      const auto raw = version(symbol), id = raw & mask;
      if (id < 2 && raw != 1) symbol.external_lookup = false;
      if (id < 2) continue;
      symbol.version = imports.at(id);
    }
    auto describe = [&](artifact::VersionedSymbol& symbol) {
      const auto raw = version(symbol), id = raw & mask;
      if (!id) symbol.externally_visible = false;
      // The base definition at index one names the file, never this symbol.
      if (id > 1) symbol.version = exports.at(id);
      symbol.non_default = id && (raw & 0x8000);
    };
    for (auto& symbol : dynamic_functions) {
      artifact::VersionedSymbol item{symbol.index, symbol.name, {}, false, symbol.weak,
                                     symbol.externally_visible};
      describe(item);
      symbol.unversioned = item.externally_visible && !item.version && !item.non_default;
      if (item.version || item.non_default) symbol.owner->versions.push_back(item);
    }
    for (auto& ref : resolvers) describe(std::get<artifact::VersionedSymbol>(ref.origin));
    return true;
  }

  bool IndexDynamicImage() {
    if (unverified_dynamic) return false;
    const Section* android = nullptr;
    const Section* dynamic_section = nullptr;
    const Section* relr = nullptr;
    const Section* auth_relr = nullptr;
    for (const auto& section : sections) {
      if (section.type == 0x60000002) {  // SHT_ANDROID_RELA
        if (android || !(section.flags & 2) || section.stride != 1 || section.info ||
            section.link >= sections.size() || (section.link && sections[section.link].type != 11))
          return false;
        android = &section;
      }
      if (IsRelr(section.type)) {
        auto& stream = section.type == kAuthRelrSection ? auth_relr : relr;
        if (stream || !(section.flags & 2) || section.link || section.info)
          return false;
        stream = &section;
      }
      if (section.type != 6) continue;
      if (dynamic_section) return false;
      dynamic_section = &section;
    }
    if (!dynamic_header) return !interpreter && !dynamic_section && !relr && !auth_relr && !android;
    const auto p = *dynamic_header;
    const U64 file = r.Get(p + 8, 8), va = r.Get(p + 16, 8),
              size = r.Get(p + 32, 8);
    if (Relative() || size % 16 || size > r.Get(p + 40, 8) ||
        FileOffset(va, size) != file)
      return false;
    if (dynamic_section &&
        (dynamic_section->addr != va || dynamic_section->file != file ||
         dynamic_section->size != size || dynamic_section->stride != 16))
      return false;
    std::map<U64, U64> tags;
    std::vector<U64> needed;
    std::optional<U64> soname;
    bool duplicate_name = false;
    bool supported = true;
    bool standard_tags = false, android_tags = false;
    bool bind_now = false;
    bool ambiguous_lookup = false;
    constexpr U64 symbolic = 2;  // DF_SYMBOLIC
    bool terminated = false;
    for (U64 off = 0; off < size; off += 16) {
      const U64 tag = r.Get(file + off, 8), value = r.Get(file + off + 8, 8);
      if (!tag) {
        terminated = true;
        break;
      }
      // Android's earlier RELR spelling denotes the same bitmap encoding.
      // Require a single coherent family before normalizing the three keys.
      if (tag == 0x6fffe000 || tag == 0x6fffe001 || tag == 0x6fffe003) {
        android_tags = true;
        const Tag key = tag == 0x6fffe000 ? kRelr : tag == 0x6fffe001 ? kRelrSize : kRelrEntry;
        if (!tags.emplace(key, value).second) return false;
        continue;
      }
      switch (tag) {
        case kNeeded:
          needed.push_back(value);
          break;
        case kSoname:
          duplicate_name |= soname.has_value();
          soname = value;
          break;
        case kPltSize:
        case kHash:
        case kStrings:
        case kSymbols:
        case kStringSize:
        case kSymbolEntry:
        case kGnuHash:
        case kPltGot:
        case kRela:
        case kRelaSize:
        case kAndroidRela:
        case kAndroidRelaSize:
        case kRelaEntry:
        case kPltKind:
        case kJumpRel:
        case kAuthRelrSize:
        case kAuthRelr:
        case kAuthRelrEntry:
        case kTlsDescriptorPlt:
        case kTlsDescriptorGot:
        case kFlags1:
        case kRelativeCount:
          if (!tags.emplace(tag, value).second) return false;
          break;
        case kRelrSize:
        case kRelr:
        case kRelrEntry:
          standard_tags = true;
          if (!tags.emplace(tag, value).second) return false;
          break;
        case kBtiPlt:
        case kPacPlt:  // PLT properties do not introduce relocation streams.
          if (value || !tags.emplace(tag, value).second) linkage_conflict = true;
          break;
        case 24:  // DT_BIND_NOW
          bind_now = true;
          break;
        case kSymbolic:
          if (value || !tags.emplace(tag, value).second) ambiguous_lookup = true;
          break;
        case kFlags:
          if (!tags.emplace(tag, value).second) ambiguous_lookup = true;
          bind_now |= (value & 8) != 0;  // DF_BIND_NOW
          if (value & 4) supported = false;
          break;  // DF_TEXTREL
        case kInit:
        case kFini: {
          // Duplicates withdraw this declaration only. Zero cannot be
          // an entry candidate, even if a later tag supplies an address.
          auto& entry = tag == kInit ? initializer : finalizer;
          entry = entry ? 0 : value;
          break;
        }
        case kInitArray:
        case kFiniArray:
        case kInitArraySize:
        case kFiniArraySize:
        case kPreinitArray:
        case kPreinitArraySize:
          if (!tags.emplace(tag, value).second) tags.at(tag) = 0;
          break;
        // Metadata without additional relocation streams.
        case 15:
        case 21:
        case 29:
          break;
        case kVersionSymbols:
        case kVersionDefinitions:
        case kVersionDefinitionCount:
        case kVersionNeeds:
        case kVersionNeedCount:
          if (!tags.emplace(tag, value).second) module.incomplete_versions = true;
          break;
        default:
          supported =
              false;  // Includes TEXTREL and implicit-addend REL streams.
      }
    }
    if (!terminated) return false;
    const auto symbols_match = MatchedSymbols(tags);
    if (symbols_match)
      module.late_local_symbols = std::exchange(pending_local_symbols, 0);
    if (first_hash) {
      const auto& hash = sections.front();
      Require(symbols_match && tags.contains(kGnuHash) && tags.at(kGnuHash) == hash.addr &&
                  hash.link && hash.link < sections.size() && sections[hash.link].type == 11 &&
                  FileOffset(hash.addr, hash.size) == hash.file,
              "section_zero");
      const auto bound = sections[hash.link].size / 24;
      const auto count = GnuSymbolCount(hash.addr, hash.size, bound);
      Require(count.exact && count.minimum == bound, "section_zero");
    }
    constexpr U64 pie = 0x08000000;  // DF_1_PIE
    position_independent_executable =
        out.kind == Kind::kShared && tags.contains(kFlags1) &&
        (tags.at(kFlags1) & pie) && out.entry && !HasFrameMetadata() &&
        !has_code_symbol && symbols_match;
    const U64 symbol_count = sections.empty() ? DynamicSymbols(tags, *symbols_match) : 0;
    if (!symbols_match) {
      module.incomplete = true;
      module.undefined_symbols.clear();
    }
    module.incomplete |= duplicate_name;
    ModuleNames(tags, needed, duplicate_name ? std::nullopt : soname);
    if (!module.incomplete_versions)
      module.incomplete_versions = !SymbolVersions(tags, symbol_count);
    out.module.emplace(std::move(module));
    if (!supported) return false;
    if (android_tags && standard_tags) return false;
    if (relr && (relr->type == kAndroidRelrSection) != android_tags) return false;
    Section plain_storage{}, auth_storage{};
    auto bind_stream = [&](const Section*& section, Section& storage,
                           Tag address, Tag length, Tag stride) {
      if (!section && !tags.contains(address) && !tags.contains(length) &&
          !tags.contains(stride)) return true;
      if (!tags.contains(address) || !tags.contains(length) ||
          !tags.contains(stride) || tags.at(stride) != 8) return false;
      const U64 start = tags.at(address), bytes = tags.at(length);
      if (bytes % 8) return false;
      if (section)
        return section->addr == start && section->size == bytes &&
               FileOffset(start, bytes) == section->file;
      if (!bytes) return true;
      if (!sections.empty()) return false;
      storage.addr = start;
      storage.size = bytes;
      storage.file = MappedTable(start, bytes);
      section = &storage;
      return true;
    };
    if (!bind_stream(relr, plain_storage, kRelr, kRelrSize, kRelrEntry) ||
        !bind_stream(auth_relr, auth_storage, kAuthRelr, kAuthRelrSize, kAuthRelrEntry))
      return false;
    // Resolve protected ranges once, including for dense RELR bitmaps.
    struct Range {
      U64 begin, length;
    };
    auto range = [&](Tag address, Tag bytes) {
      return tags.contains(address) && tags.contains(bytes)
                 ? Range{tags.at(address), tags.at(bytes)}
                 : Range{};
    };
    const Range metadata[] = {{va, size},
                              range(kRela, kRelaSize),
                              range(kAndroidRela, kAndroidRelaSize),
                              range(kJumpRel, kPltSize),
                              range(kRelr, kRelrSize),
                              range(kAuthRelr, kAuthRelrSize)};
    auto writable = [&](U64 at, U64 width) {
      for (auto [begin, length] : metadata) {
        if (length && (at >= begin ? at - begin < length : begin - at < width))
          return false;
      }
      return DataTarget(at, width);
    };
    auto bind_array = [&](Slot::Array kind, Tag address, Tag bytes, U32 type) {
      const auto [start, length] = range(address, bytes);
      if (!start || !length || start % 8 || length % 8 || !writable(start, length)) return;
      const auto file = FileOffset(start, length, 4);
      if (!file) return;
      const Section* owner = nullptr;
      for (const auto& s : sections) {
        if (!(s.flags & 2) || !s.size || s.addr >= start + length || start >= s.addr + s.size) continue;
        // TLS zero fill lives in each thread's allocation. Its template
        // address can coincide with the next file-backed process data.
        constexpr U32 no_bits = 8;
        constexpr U64 tls = 0x400;
        if (s.type == no_bits && (s.flags & tls)) continue;
        if (owner || s.type != type || s.addr != start || s.size != length ||
            s.file != *file || s.stride != 8 || s.flags != 3) return;
        owner = &s;
      }
      if (owner) lifecycle_arrays.push_back({kind, owner});
    };
    constexpr U32 init_array = 14, fini_array = 15, preinit_array = 16;
    if (out.kind == Kind::kExecutable || (tags.contains(kFlags1) && (tags.at(kFlags1) & pie)))
      bind_array(Slot::Array::kPreinit, kPreinitArray, kPreinitArraySize, preinit_array);
    bind_array(Slot::Array::kInit, kInitArray, kInitArraySize, init_array);
    bind_array(Slot::Array::kFini, kFiniArray, kFiniArraySize, fini_array);
    if (tags.contains(kPltGot) && !writable(tags.at(kPltGot), 24)) return false;
    if (tags.contains(kTlsDescriptorPlt) || tags.contains(kTlsDescriptorGot)) {
      // Only eager resolution makes the lazy TLS trampoline unnecessary.
      // Its GOT hint is not a relocation or evidence of a callable address.
      bind_now |= tags.contains(kFlags1) && (tags.at(kFlags1) & 1);  // DF_1_NOW
      if (!bind_now || !tags.contains(kTlsDescriptorPlt) ||
          !tags.contains(kTlsDescriptorGot) || tags.at(kTlsDescriptorPlt) % 4 ||
          Code(tags.at(kTlsDescriptorPlt), 4).empty() ||
          !writable(tags.at(kTlsDescriptorGot), 8)) return false;
    }
    const auto count = tags[kRelativeCount];
    if (count && !tags.contains(kAndroidRela) && (!tags.contains(kRelaSize) || count > tags.at(kRelaSize) / 24))
      return false;
    std::vector<artifact::ImportWrite> writes;
    bool verified_symbols = symbols_match && !out.module->incomplete;
    auto record = [&](U64 at, U64 info, std::int64_t addend, bool procedure,
                      bool checked_data_table = false) {
      const auto type = static_cast<U32>(info);
      const auto fixup = static_cast<DynamicFixup>(type);
      const auto index = info >> 32;
      if (!SupportedFixup(fixup, index) || !writable(at, FixupBytes(type))) return false;
      if (fixup == DynamicFixup::kIndirectRelative && !(at % 8)) {
        const auto entry = std::bit_cast<U64>(addend);
        if (entry && !(entry % 4) && !Code(entry, 4).empty())
          resolvers.push_back({{entry}, artifact::VirtualAddress{at}});
      }
      if (!procedure && fixup == DynamicFixup::kRelative) {
        const auto target = std::bit_cast<U64>(addend);
        if (!lifecycle_arrays.empty()) RecordSlot(at, Slot::Encoding::kRela, target);
        if (out.kind == Kind::kShared && !(at % 8) && target) {
          const auto next = loads.upper_bound(target);
          if (next != loads.begin()) {
            const auto& [base, segment] = *std::prev(next);
            if (segment.ReadableData() && target - base < segment.memsz)
              data_writes.push_back({at, {target}});
            else if (!(target % 4) && segment.ContainsCode(target - base, 4))
              relative_writes.push_back({at, {target}});
          }
        }
      }
      if (detached_symbols.contains(index))
        return checked_data_table && verified_symbols && fixup == DynamicFixup::kGlobalData;
      if (!index || !verified_symbols) return true;
      const auto* symbol = out.module->FindUndefined(index);
      const bool slot = procedure && fixup == DynamicFixup::kJumpSlot && !(at % 8) && !addend;
      if (!symbol) {
        const bool pointer = !procedure && (fixup == DynamicFixup::kGlobalData || fixup == DynamicFixup::kAbsolute) &&
                             !(at % 8) && !addend;
        if (!slot && !pointer) return true;
        if (pointer) {
          const auto object = std::ranges::lower_bound(dynamic_objects, index, {}, &DynamicObject::index);
          if (object != dynamic_objects.end() && object->index == index) {
            out.module->object_slots.push_back(
                {index, {at}, {object->value}, object->size, object->name, object->weak});
            return true;
          }
        }
        // MatchedSymbols admits one loader-selected table. ReadSymbols
        // retained its named global and weak functions in symbol-index order.
        const auto it = std::ranges::lower_bound(dynamic_functions, index, {}, &DynamicFunction::index);
        if (it != dynamic_functions.end() && it->index == index && !(it->value % 4) &&
            !Code(it->value, 4).empty())
          (slot ? out.procedure_definitions : out.module->pointer_definitions)
              .push_back({index, {at}, {it->value}, it->name, it->weak});
        return true;
      }
      if (slot &&
          (symbol->kind == artifact::SymbolKind::kFunction ||
           symbol->kind == artifact::SymbolKind::kUntyped ||
           symbol->kind == artifact::SymbolKind::kUnknown))
        out.module->procedure_slots.push_back(writes.size());
      writes.push_back({index, {at}, type, FixupBytes(type), addend});
      return true;
    };
    // Match each loader-selected table to exactly the bytes checked by
    // Relocations(). A section alone never establishes loader coverage.
    const bool has_packed = android || tags.contains(kAndroidRela) ||
                            tags.contains(kAndroidRelaSize);
    // Without sections, Relocations() has no writes to index. An import
    // slot needs the entire loader write set, including symbol-free writes
    // and writes in DT_RELA preceding DT_JMPREL. Reuse the packed-stream
    // overlap index even when the image contains only explicit addends.
    const bool index_writes = sections.empty() &&
        (relr || auth_relr || has_packed ||
         (verified_symbols && tags.contains(kPltSize) && tags.at(kPltSize)));
    auto table = [&](U64 address, U64 bytes, U64 descriptor, U64 expected) {
      if (!tags.contains(address) && !tags.contains(bytes) &&
          !tags.contains(descriptor))
        return true;
      if (!tags.contains(address) || !tags.contains(bytes) ||
          !tags.contains(descriptor) || tags.at(descriptor) != expected)
        return false;
      const auto start = tags.at(address), length = tags.at(bytes);
      if (!length) return true;
      const auto offset = FileOffset(start, length);
      if (!offset || length % 24) return false;
      const auto match =
          std::find_if(sections.begin(), sections.end(), [&](const Section& s) {
            return s.type == 4 && (s.flags & 2) && s.addr == start &&
                   s.file == *offset && s.size == length;
          });
      if (!sections.empty() && match == sections.end()) return false;
      auto& pending = address == kJumpRel ? procedure_relocations : data_relocations;
      if (match != sections.end() && &*match == pending) pending = nullptr;
      // Relocations() already checked the link index. A static symbol
      // table may have the same indices but cannot identify imports.
      if (match != sections.end() && sections[match->link].type != 11)
        verified_symbols = false;
      const bool checked_data = address == kRela && match != sections.end() &&
                                &*match == detached_relocations;
      for (U64 pos = 0; pos < length; pos += 24) {
        const auto at = r.Get(*offset + pos, 8),
                   info = r.Get(*offset + pos + 8, 8);
        const auto type = static_cast<U32>(info);
        const auto fixup = static_cast<DynamicFixup>(type);
        if (address == kRela && pos / 24 < count &&
            fixup != DynamicFixup::kRelative)
          return false;
        if (sections.empty() && (info >> 32) >= symbol_count) return false;
        if (!type || type == 256) continue;
        const bool valid = record(at, info, std::bit_cast<std::int64_t>(r.Get(*offset + pos + 16, 8)),
                                  address == kJumpRel, checked_data);
        // Preserve the existing cross-stream overlap diagnostics, including
        // invalid destinations. A standalone RELA table only contributes
        // validated writes to the optional function pointer index.
        if (index_writes || (valid && sections.empty() && verified_symbols))
          AddRelocation(0, at, type);
        if (!valid) return false;
      }
      if (checked_data) {
        verified_detached_table = true;
        linkage_conflict = true;
      }
      return true;
    };
    if (!has_packed && !table(kRela, kRelaSize, kRelaEntry, 24)) return false;
    // Include the PLT in the overlap index before streaming packed writes,
    // even when there is no section table to supply ordinary relocations.
    if (!table(kJumpRel, kPltSize, kPltKind, kRela)) return false;
    if (has_packed) {
      if (!tags.contains(kAndroidRela) || !tags.contains(kAndroidRelaSize) ||
          tags.contains(kRela) || tags.contains(kRelaSize) ||
          (tags.contains(kRelaEntry) && tags.at(kRelaEntry) != 24) ||
          (!sections.empty() && !android) || !symbols_match) return false;
      const auto start = tags.at(kAndroidRela), length = tags.at(kAndroidRelaSize);
      const auto offset = FileOffset(start, length);
      if (!offset || (android && (android->addr != start || android->file != *offset ||
                                  android->size != length))) return false;
      // A missing sh_link contributes no symbol identity. MatchedSymbols
      // above independently requires a unique loader-backed DYNSYM. An
      // explicit conflicting link was rejected during section discovery.
      auto symbols = symbol_count;
      if (android) {
        const auto table = std::ranges::find(sections, 11u, &Section::type);
        if (table == sections.end()) return false;
        symbols = table->size / 24;
      }
      U64 relative_prefix = count;
      auto accept = [&](U64 at, U64 info, std::int64_t addend, bool implicit) {
        if (relative_prefix) {
          if (static_cast<DynamicFixup>(static_cast<U32>(info)) != DynamicFixup::kRelative)
            return false;
          --relative_prefix;
        }
        const auto type = static_cast<U32>(info);
        const auto width = FixupBytes(type);
        if ((info >> 32) >= symbols || (implicit && !FileOffset(at, width))) return false;
        auto it = relocations.lower_bound({0, FirstPossibleFixup(at)});
        for (; it != relocations.end() && !it->first.first; ++it) {
          const auto other = it->first.second;
          if (other >= at) {
            if (other - at < width) return false;
            break;
          }
          if (at - other < it->second.span) return false;
        }
        if (!record(at, info, addend, false)) return false;
        AddRelocation(0, at, type);
        return true;
      };
      if (!PackedRela(r.Range(*offset, length)).Decode(accept) || relative_prefix) return false;
    }
    if ((relr || auth_relr) && !CheckRelr(relr, auth_relr, writable)) return false;
    // An inconsistent stub declaration cannot introduce a new relocation
    // stream. Reach this branch only after validating *every* write. Drop
    // all loader-derived identities, including partial RELR observations.
    if (linkage_conflict) {
      out.ClearProcedureSlots();
      out.checkpoints.clear();
      out.relative_words = {};
      out.module->incomplete = true;
      return true;
    }
    out.bti_plt = tags.contains(kBtiPlt);
    out.module->signed_procedure_slots = tags.contains(kPacPlt);
    if (verified_symbols) {
      out.module->function_provider = out.kind == Kind::kShared &&
          !(tags.contains(kFlags1) && (tags.at(kFlags1) & pie)) &&
          symbols_match->exact && !out.module->incomplete_versions && !out.module->name.empty();
      out.module->symbolic_lookup = out.kind == Kind::kShared && symbols_match->exact && !ambiguous_lookup &&
          !out.module->incomplete_versions &&
          (tags.contains(kSymbolic) || (tags.contains(kFlags) && (tags.at(kFlags) & symbolic)));
      out.module->import_writes.emplace(std::move(writes));
      // A fixed executable can contain absolute, unrelocated pointers.
      // Never reinterpret an unindexed packed write as a file literal.
      if (out.kind == Kind::kExecutable && !relr && !auth_relr)
        for (const auto& array : lifecycle_arrays)
          for (U64 i = 0; i < array.section->size; i += 8) {
            const auto at = array.section->addr + i;
            if (SlotCoverage(at) == Coverage::kNone) RecordSlot(at, Slot::Encoding::kFixed);
          }
      std::erase_if(lifecycle_slots, [&](const Slot& slot) {
        return slot.encoding == Slot::Encoding::kRela && SlotCoverage(slot.location.value) != Coverage::kFull;
      });
      std::erase_if(resolvers, [&](const Resolver& ref) {
        const auto* slot = std::get_if<artifact::VirtualAddress>(&ref.origin);
        return slot ? SlotCoverage(slot->value) != Coverage::kFull : out.module->incomplete_versions;
      });
    }
    return true;
  }

  bool Relative() const { return out.kind == Kind::kObject; }
  enum class Coverage { kNone, kFull, kAmbiguous };
  Coverage SlotCoverage(U64 address) const {
    auto it = relocations.lower_bound({0, FirstPossibleFixup(address)});
    bool found = false;
    for (; it != relocations.end() && !it->first.first; ++it) {
      const auto at = it->first.second;
      if (at < address && address - at >= it->second.span) continue;
      if (at > address && at - address >= 8) break;
      if (at != address || it->second.duplicate || it->second.span != 8) return Coverage::kAmbiguous;
      found = true;
    }
    return found ? Coverage::kFull : Coverage::kNone;
  }
  void IndexImportSlots() {
    if (!out.module || !out.module->import_writes) {
      out.ClearProcedureSlots();
      return;
    }
    const auto& writes = *out.module->import_writes;
    const auto slot = [&](std::size_t id) { return writes[id].destination.value; };
    // Section fixups or the loader tables supplied every ordinary write.
    // Reject partial overlaps and duplicates even for symbol-free writes.
    const auto ambiguous = [&](U64 address) { return SlotCoverage(address) != Coverage::kFull; };
    for (auto* index : {&relative_writes, &data_writes}) {
      std::erase_if(*index, [&](const auto& write) { return ambiguous(write.address); });
      std::ranges::sort(*index, {}, &Object::RelativeWrite::address);
    }
    out.relative_writes = std::move(relative_writes);
    out.data_writes = std::move(data_writes);
    auto& objects = out.module->object_slots;
    std::erase_if(objects, [&](const auto& d) { return ambiguous(d.destination.value); });
    std::ranges::sort(objects, {}, [](const auto& d) { return d.destination.value; });
    auto& procedures = out.module->procedure_slots;
    std::erase_if(procedures, [&](auto id) { return ambiguous(slot(id)); });
    std::ranges::sort(procedures, {}, slot);
    for (auto* definitions : {&out.procedure_definitions, &out.module->pointer_definitions}) {
      std::erase_if(*definitions, [&](const auto& d) { return ambiguous(d.destination.value); });
      std::ranges::sort(*definitions, {}, [](const auto& d) { return d.destination.value; });
    }
    // Preserve entry order in the module. Stub lookup needs a separate
    // slot order and only accepts independently validated loader writes.
    for (const auto& ref : out.module->resolvers)
      if (const auto* slot = std::get_if<artifact::VirtualAddress>(&ref.origin);
          slot && !ambiguous(slot->value))
        out.resolver_slots.push_back({*slot, ref.entry});
    std::ranges::sort(out.resolver_slots, {}, [](const auto& d) { return d.destination.value; });
    auto& functions = out.module->function_slots;
    auto& others = out.module->other_pointer_slots;
    for (std::size_t id = 0; id < writes.size(); ++id) {
      const auto& write = writes[id];
      // Both loader writes describe S + A. Only a zero addend names the
      // declaration itself. A procedure jump slot has a separate contract.
      const auto fixup = static_cast<DynamicFixup>(write.relocation_type);
      if ((fixup != DynamicFixup::kGlobalData && fixup != DynamicFixup::kAbsolute) ||
          write.bytes != 8 || write.addend || slot(id) % 8 || ambiguous(slot(id))) continue;
      const auto* symbol = out.module->FindUndefined(write.symbol_index);
      if (!symbol || symbol->name.empty() || symbol->kind == artifact::SymbolKind::kThreadLocal) continue;
      (symbol->kind == artifact::SymbolKind::kFunction ? functions : others).push_back(id);
    }
    std::ranges::sort(functions, {}, slot);
    std::ranges::sort(others, {}, slot);
  }
  void IndexPointerWindows() {
    const bool linkage = out.HasProcedureSlots() || !out.relative_words.empty();
    for (const auto& [address, segment] : loads) {
      if (!out.relative_words.empty() && segment.ReadableData())
        out.data_extents.push_back({address, segment.memsz});
      if (!segment.filesz) continue;
      // Packed loader writes have already been confined to writable
      // segments. Exclude section fixups too, including partial overlaps.
      if ((segment.flags & 6) == 4) {
        U64 cursor = address;
        const auto end = address + segment.filesz;
        const auto publish = [&](U64 limit) {
          if (cursor < limit)
            out.read_only_data.push_back({cursor, r.Range(segment.file + (cursor - address), limit - cursor)});
        };
        auto it = relocations.lower_bound({0, FirstPossibleFixup(address)});
        for (; it != relocations.end() && !it->first.first && it->first.second < end; ++it) {
          const auto at = it->first.second;
          publish(at);
          cursor = std::max(cursor, at + std::min<U64>(it->second.span, end - at));
        }
        publish(end);
      }
      if (linkage && (segment.flags & 3) == 1)
        out.linkage_code.push_back({address, r.Range(segment.file, segment.filesz)});
      else if (!out.relative_words.empty() && (segment.flags & 7) == 6)
        out.relative_data.push_back({address, r.Range(segment.file, segment.filesz)});
    }
  }
  // Optional evidence. Validate the entire note before using any property.
  U32 Arm64Properties(U64 p) const {
    const auto file = r.Get(p + 8, 8), va = r.Get(p + 16, 8);
    const auto size = r.Get(p + 32, 8);
    if (size < 24 || size % 8 || file % 8 || va % 8 || r.Get(p + 48, 8) != 8 ||
        size != r.Get(p + 40, 8) || FileOffset(va, size, 4) != file)
      return 0;
    if (r.Word(file) != 4 || r.Word(file + 4) != size - 16 ||
        r.Word(file + 8) != 5 || std::memcmp(r.Range(file + 12, 4).data(), "GNU", 4))
      return 0;
    U32 features = 0;
    std::optional<U32> previous;
    for (U64 at = file + 16, end = file + size; at < end;) {
      const auto type = r.Word(at);
      const U64 length = r.Word(at + 4);
      at += 8;
      const auto padded = (length + 7) & ~U64{7};
      if (padded > end - at || (previous && type <= *previous)) return 0;
      if (type == 0xc0000000) {  // GNU_PROPERTY_AARCH64_FEATURE_1_AND
        if (length != 4) return 0;
        features = r.Word(at);
      }
      previous = type;
      at += padded;
    }
    return features;
  }

  void Headers(bool loader_only) {
    Require(r.Get(20, 4) == 1 && r.Get(52, 2) == 64, "header_version_or_size");
    Require(r.Get(18, 2) == 183, "unsupported_machine");
    Require(Relative() || out.kind == Kind::kExecutable ||
                out.kind == Kind::kShared,
            "unsupported_type");
    const auto ph = r.Get(32, 8), sh = r.Get(40, 8);
    auto np = r.Get(56, 2), ns = r.Get(60, 2), names = r.Get(62, 2);
    bool invalid_zero = false;
    if (loader_only) {
      Require(out.kind == Kind::kShared && np && np != 0xffff, "program_table");
      ns = names = 0;
    } else if (sh) {
      Require(sh >= 64 && sh % 8 == 0 && r.Get(58, 2) == 64, "section_table");
      r.Range(sh, 64);
      // A read-only loader index can occupy the reserved slot only if
      // no count, name or segment index is extended through that slot.
      // Section index zero in a symbol continues to denote SHN_UNDEF.
      first_hash = r.Word(sh + 4) == 0x6ffffff6 && !Relative() && ns && np &&
                   np != 0xffff && names != 0xffff && r.Get(sh + 8, 8) == 2;
      if (!first_hash && r.Word(sh + 4) != 0) {
        // Never consume extended counts from an invalid reserved entry.
        Require(ns && np && np != 0xffff && names != 0xffff, "section_zero");
        invalid_zero = true;
      }
      if (!ns) ns = r.Get(sh + 32, 8);
      if (np == 0xffff) np = r.Word(sh + 44);
      if (names == 0xffff) names = r.Word(sh + 40);
      Require(ns && ns <= UINT32_MAX && names < ns, "section_count");
      r.Table(sh, ns, 64);
    } else
      Require(!ns && !names && np != 0xffff, "missing_sections");
    Require(!Relative() || ns, "object_sections");
    Require(!np || (ph >= 64 && ph % 8 == 0 && r.Get(54, 2) == 56),
            "program_table");
    r.Table(ph, np, 56);
    U64 properties = 0;
    for (U64 i = 0; i < np; ++i) {
      auto p = ph + 56 * i;
      const auto type = r.Word(p);
      if (type == 3) interpreter = true;
      if (type == 0x6474e553) properties = properties ? UINT64_MAX : p;
      if (type == 0x6474e550) frame_header = frame_header ? UINT64_MAX : p;
      if (type == 2) {
        if (dynamic_header) unverified_dynamic = true;
        dynamic_header = p;
      }
      if (type != 1) continue;
      auto off = r.Get(p + 8, 8), va = r.Get(p + 16, 8), fs = r.Get(p + 32, 8),
           ms = r.Get(p + 40, 8), align = r.Get(p + 48, 8);
      Require(fs <= ms && Contains(UINT64_MAX, va, ms), "load_range");
      Require(
          !align || (std::has_single_bit(align) && va % align == off % align),
          "load_alignment");
      r.Range(off, fs);
      if (ms)
        Require(loads.emplace(va, Segment{off, fs, ms, r.Word(p + 4)}).second,
                "ambiguous_load");
    }
    U64 end = 0;
    for (auto [va, seg] : loads) {
      Require(va >= end, "overlapping_loads");
      end = va + seg.memsz;
    }
    Require(Relative() || !loads.empty(), "missing_load");
    if (!Relative() && properties && properties != UINT64_MAX) {
      const auto flags = Arm64Properties(properties);
      out.bti_compatible = (flags & 1) != 0;
      out.return_address_signing = (flags & 2) != 0;
    }
    if (invalid_zero) throw DirectoryError{{"section_zero"}};
    sections.resize(ns);
    for (U64 i = first_hash ? 0 : 1; i < ns; ++i) {
      auto p = sh + 64 * i;
      auto& s = sections[i];
      s = {r.Word(p + 4),    r.Get(p + 8, 8),  r.Get(p + 16, 8),
           r.Get(p + 24, 8), r.Get(p + 32, 8), r.Word(p + 40),
           r.Word(p + 44),   r.Get(p + 56, 8)};
      auto align = r.Get(p + 48, 8);
      Require(!align || std::has_single_bit(align), "section_alignment");
      // A wrapped extent cannot describe any mapped bytes. Discard the
      // entire directory before asking the loader for independent ranges.
      if (!Contains(UINT64_MAX, s.addr, s.size))
        throw DirectoryError{{align && s.addr % align ? "section_alignment" : "section_range"}};
      if (align && s.addr % align) {
        // Section alignment is not used to locate opaque note bytes.
        // PT_GNU_PROPERTY is validated independently by Arm64Properties.
        constexpr U32 kNote = 7, kAllocated = 2, kReadable = 4;
        Require(!Relative() && dynamic_header && s.type == kNote &&
                    s.flags == kAllocated && !s.link && !s.info && !s.stride &&
                    s.size && FileOffset(s.addr, s.size, kReadable) == s.file,
                "section_alignment");
        ++module.misaligned_notes;
      }
      if (s.type != 8 && s.type != 0) r.Range(s.file, s.size);
      if (s.type == 2 || s.type == 11) {
        // sh_info ends the local symbol prefix, which may span the whole table.
        const bool valid = s.stride == 24 && s.size % 24 == 0 &&
                           s.info <= s.size / 24 && s.link < ns;
        if (!valid && s.type == 2) throw DirectoryError{{"symbol_table"}};
        Require(valid, "symbol_table");
      }
    }
    if (names && sections[names].type != 3) throw DirectoryError{{"section_name_table"}};
    if (!names || Relative()) return;
    const auto& strings = sections[names];
    constexpr char name[] = ".eh_frame";
    for (U32 i = 1; i < ns; ++i) {
      const U64 offset = r.Word(sh + U64(i) * 64);
      if (Contains(strings.size, offset, sizeof(name)) &&
          !std::memcmp(r.bytes.data() + strings.file + offset, name,
                       sizeof(name)))
        frame_section = frame_section ? UINT32_MAX : i;
      constexpr char language[] = ".gcc_except_table";
      if (Contains(strings.size, offset, sizeof(language)) &&
          !std::memcmp(r.bytes.data() + strings.file + offset, language,
                       sizeof(language)))
        language_section = language_section ? UINT32_MAX : i;
    }
  }

  Bytes Code(U64 va, U64 size) const {
    auto it = loads.upper_bound(va);
    if (it == loads.begin()) return {};
    auto [base, seg] = *--it;
    if (!seg.ContainsCode(va - base, size))
      return {};
    return r.Range(seg.file + (va - base), size);
  }

  void Symbols() {
    for (const auto& s : sections) {
      if (s.type != 2 && s.type != 11) continue;
      const auto& str = sections[s.link];
      Require(str.type == 3, "symbol_strings");
      CheckSymbolStrings(str.file, str.size);
      ReadSymbols(s.file, s.size, str.file, str.size, s.info, s.type == 11);
    }
  }
  // Validate a declaration against a single readable non-code mapping.
  // Zero-filled storage has no file bytes. Its extent still has to fit.
  bool MappedObject(U32 index, U64 value, U64 size) const {
    if (!size || size > UINT64_MAX - value) return false;
    auto it = loads.upper_bound(value);
    if (it == loads.begin()) return false;
    const auto& [base, segment] = *--it;
    if (!segment.ReadableData() || !Contains(segment.memsz, value - base, size)) return false;
    if (sections.empty()) return true;
    if (index >= sections.size()) return false;
    const auto& section = sections[index];
    if ((section.flags & (2 | 4 | 0x400 | 0x800)) != 2 || value < section.addr ||
        !Contains(section.size, value - section.addr, size)) return false;
    if (section.type == 8) return value - base >= segment.filesz;
    return section.type == 1 && Contains(segment.filesz, value - base, size) &&
           segment.file + (value - base) == section.file + (value - section.addr);
  }
  void ReadSymbols(U64 file, U64 size, U64 strings, U64 strings_size,
                   std::optional<U32> local_count, bool dynamic) {
    for (U64 off = 0; off < size; off += 24) {
      const auto p = file + off;
      const auto info = r.Get(p + 4, 1);
      const bool local = (info >> 4) == 0;
      const auto visibility = r.Get(p + 5, 1) & 3;
      constexpr U64 default_visibility = 0, protected_visibility = 3;
      // sh_info partitions all entries, including undefined and data symbols.
      // A sectionless dynamic table supplies no such boundary.
      if (local_count && local != (off / 24 < *local_count)) {
        // A linked loader indexes DYNSYM by entry, not by the section's
        // local prefix. Keep st_info authoritative only if the independent
        // loader view confirms the same table before publishing the image.
        Require(local && off && dynamic && dynamic_header && !Relative(), "symbol_binding");
        ++pending_local_symbols;
      }
      auto index = static_cast<U32>(r.Get(p + 6, 2));
      if (!index && off && dynamic && !local && dynamic_header) {
        const auto pos = r.Word(p);
        const auto binding = info >> 4;
        if ((binding != 1 && binding != 2) || pos >= strings_size ||
            !r.Get(strings + pos, 1)) {
          module.incomplete = true;
          continue;
        }
        using enum artifact::SymbolKind;
        const auto type = info & 15;
        const auto kind = type == 0   ? kUntyped
                          : type == 1 ? kData
                          : type == 2 ? kFunction
                          : type == 6 ? kThreadLocal
                                      : kUnknown;
        module.undefined_symbols.push_back(
            {off / 24,
             reinterpret_cast<const char*>(r.bytes.data() + strings + pos),
             kind, binding == 2, {}, visibility == default_visibility});
      }
      if (index == 0 || (index >= 0xff00 && index != 0xffff)) continue;
      Require(index != 0xffff, "symbol_section");
      if (off && dynamic && dynamic_header && !Relative() && (info & 15) == 1 &&
          ((info >> 4) == 1 || (info >> 4) == 2)) {
        const auto value = r.Get(p + 8, 8), bytes = r.Get(p + 16, 8);
        const auto pos = r.Word(p);
        if (pos < strings_size && r.Get(strings + pos, 1) && MappedObject(index, value, bytes))
          dynamic_objects.push_back({off / 24, value, bytes,
              reinterpret_cast<const char*>(r.bytes.data() + strings + pos), (info >> 4) == 2});
      }
      if (sections.empty()) {
        index = 0;  // Linked VA domain without section identity.
      } else {
        // An orphan STT_OBJECT cannot define code, a mapping marker or a
        // callable alias. Never reinterpret it as SHN_UNDEF or publish its
        // value. A consumer requires both section and loader validation.
        if (index >= sections.size() && dynamic && dynamic_header && !Relative() &&
            (info & 15) == 1 && off && r.Word(p) < strings_size) {
          detached_symbols.insert(off / 24);
          ++module.detached_objects;
          continue;
        }
        if (index >= sections.size() && dynamic && !(info & 15) &&
            !r.Get(p + 8, 8) && !r.Get(p + 16, 8))
          throw DirectoryError{{"symbol_section"}};
        Require(index < sections.size(), "symbol_section");
        if (!(sections[index].flags & 4)) {
          const auto& section = sections[index];
          if (out.kind == Kind::kExecutable && (info & 15) == 1 && section.type == 1 &&
              (section.flags & 2) && !(section.flags & (0x400 | 0x800))) {
            const auto address = r.Get(p + 8, 8), bytes = r.Get(p + 16, 8);
            if (bytes && address >= section.addr && bytes <= UINT64_MAX - address &&
                Contains(section.size, address - section.addr, bytes)) {
              const auto offset = FileOffset(address, bytes);
              if (offset && *offset == section.file + (address - section.addr) &&
                  (std::prev(loads.upper_bound(address))->second.flags & 5) == 4)
                out.image.data_objects.push_back({address, r.Range(*offset, bytes)});
            }
          }
          continue;
        }
      }
      auto value = r.Get(p + 8, 8), length = r.Get(p + 16, 8);
      const auto type = info & 15;
      auto pos = r.Word(p);
      Require(pos < strings_size, "symbol_name");
      const auto* name_ptr =
          reinterpret_cast<const char*>(r.bytes.data() + strings + pos);
      std::string_view name(name_ptr);
      const U64 base =
          Relative() || sections.empty() ? 0 : sections[index].addr;
      // Linker boundary symbols such as end-of-data are STT_NOTYPE and
      // may point outside the section. Only code/data markers define ranges.
      const bool marker =
          type == 0 && (name == "$d" || name == "$x" ||
                        name.starts_with("$x.") || name.starts_with("$d."));
      // Function definitions and mapping symbols have explicit ranges
      // below. An object, resolver or other unclassified symbol in code
      // can own bytes even when it supplies no callable declaration.
      const bool unclassified = !marker && type != 2 && type != 3 && (type || !local || length);
      constexpr unsigned object = 1, gnu_ifunc = 10;
      if (unclassified && !sections.empty() && !Relative()) {
        if ((type == object || type == gnu_ifunc) && length && value >= base &&
            Contains(sections[index].size, value - base, length)) {
          const auto offset = value - base;
          auto& end = code_reservations[{index, offset}];
          end = std::max(end, offset + length);
        } else {
          ambiguous_code_sections.insert(index);
        }
      }
      // Even a zero-sized definition (or an indirect resolver) prevents
      // entry discovery from assuming local, unambiguous code ownership.
      if (!has_code_symbol && type != 3 &&
          (!sections.empty() || !Code(value, 1).empty()))
        has_code_symbol = true;
      constexpr unsigned kVariantPcs = 0x80;  // AAELF64 STO_AARCH64_VARIANT_PCS
      if ((r.Get(p + 5, 1) & kVariantPcs) && value >= base)
        variant_pcs.insert(PcsKey(index, value));
      // STT_GNU_IFUNC identifies a resolver, not an ordinary exported
      // body. Never enter it into dynamic_functions or bind a PLT to it.
      const auto binding = info >> 4;
      const bool visible = visibility == default_visibility || visibility == protected_visibility;
      if (type == gnu_ifunc && dynamic && dynamic_header &&
          (binding == 1 || binding == 2) && !name.empty() &&
          value && !(value % 4) && value >= base &&
          (sections.empty() || Contains(sections[index].size, value - base, std::max<U64>(length, 4))) &&
          !Code(value, sections.empty() ? std::max<U64>(length, 4) : 4).empty()) {
        resolvers.push_back({{value}, artifact::VersionedSymbol{off / 24, name, {}, false, binding == 2, visible}});
        if (length) {
          auto [it, added] = resolver_limits.emplace(value, length);
          if (!added) it->second = std::min(it->second, length);
        }
      } else if (unclassified && sections.empty() && !Code(value, 1).empty()) {
        // Without section identities an unclassified code owner cannot
        // be separated from the loader's resolver declarations.
        ambiguous_code_sections.insert(index);
      }
      if (!marker && type != 2) continue;
      Require(value >= base &&
                  (sections.empty() || value - base <= sections[index].size),
              "symbol_value");
      const Key key{index, value - base};
      if (marker) {
        const bool code = name[1] == 'x';
        Require(mappings.emplace(key, code).first->second == code,
                "mapping_conflict");
      }
      if (type != 2) continue;
      const bool preemptible = out.kind == Kind::kShared && !local && visibility == default_visibility;
      auto [it, inserted] = definitions.emplace(
          key, Symbol{index, value - base, length, name, preemptible});
      // An alias can weaken the binding proof even when it cannot supply
      // a name or a supported declaration for the loader index.
      if (dynamic && dynamic_header && !local && (binding != 1 || name.empty()))
        it->second.ambiguous_dynamic_binding = true;
      if (dynamic && dynamic_header && (binding == 1 || binding == 2) && !name.empty()) {
        it->second.named_dynamic = true;
        dynamic_functions.push_back({&it->second, off / 24, name, binding == 2, value, visible});
      }
      if (inserted) continue;
      auto& symbol = it->second;
      // A size-less alias supplies binding evidence, never a range. Keep
      // the first sized definition as primary regardless of alias order.
      symbol.preemptible |= preemptible;
      if (length && !symbol.size) {
        symbol.size = length;
        std::swap(symbol.name, name);
      } else if (length && symbol.size != length) {
        symbol.conflict = true;
      }
      if (!name.empty() && name != symbol.name) symbol.aliases.push_back(name);
    }
  }

  void Relocations() {
    for (const auto& s : sections) {
      if (s.type != 4 && s.type != 9 && !IsRelr(s.type)) continue;
      const U64 width = s.type == 4 ? 24 : s.type == 9 ? 16 : 8;
      Require(
          s.stride == width && s.size % width == 0 && s.info < sections.size(),
          "relocation_table");
      if (IsRelr(s.type)) continue;  // Streamed after indexing ordinary fixups.
      Require(s.link < sections.size(), "relocation_link");
      const auto& symbols = sections[s.link];
      Require(symbols.type == 2 || symbols.type == 11, "relocation_link");
      for (U64 off = 0; off < s.size; off += width) {
        const auto info = r.Get(s.file + off + 8, 8);
        Require((info >> 32) < symbols.size / 24, "relocation_symbol");
        const auto type = static_cast<U32>(info);
        if (type == 0 || type == 256) continue;
        if (symbols.type == 11 && detached_symbols.contains(info >> 32)) {
          // Bounded non-code storage is enough to read unrelated code, but
          // cannot establish symbol identity or the value written by ld.so.
          const auto entry = symbols.file + (info >> 32) * 24;
          const auto size = r.Get(entry + 16, 8);
          Require(s.type == 4 && (s.flags & 2) &&
                      static_cast<DynamicFixup>(type) == DynamicFixup::kGlobalData &&
                      size && DataTarget(r.Get(entry + 8, 8), size) &&
                      (!detached_relocations || detached_relocations == &s),
                  "symbol_section");
          detached_relocations = &s;
        }
        const auto at = r.Get(s.file + off, 8);
        if (Relative()) {
          Require(s.info && at < sections[s.info].size, "relocation_target");
          std::optional<artifact::SectionOffset> call;
          if ((type == 282 || type == 283) && s.type == 4 && !(at % 4) &&
              Contains(sections[s.info].size, at, 4))
            call = LocalCall(symbols, info >> 32, r.Get(s.file + off + 16, 8));
          AddRelocation(s.info, at, type, call, s.link, static_cast<U32>(info >> 32));
        } else {
          if (s.info) {
            const auto& target = sections[s.info];
            if (at < target.addr || at - target.addr >= target.size) {
              // sh_info can identify PLT stubs or just one data region
              // in a multi-region DT_RELA table without SHF_INFO_LINK.
              const bool stubs = OrdinaryCode(target) &&
                  type == static_cast<U32>(DynamicFixup::kJumpSlot);
              const bool data = !(s.flags & 0x40) && (target.flags & 7) == 3 &&
                  type == static_cast<U32>(DynamicFixup::kRelative);
              auto& pending = stubs ? procedure_relocations : data_relocations;
              Require(dynamic_header && s.type == 4 && (s.flags & 2) && symbols.type == 11 &&
                          (stubs || data) && !(at % 8) && DataTarget(at, FixupBytes(type)) &&
                          (!pending || pending == &s), "relocation_target");
              pending = &s;
              ++module.verified_data_writes;
            }
          }
          AddRelocation(0, at, type);
        }
      }
    }
  }

  // A named section bounds the entire stream. Without sections the GNU
  // index provides the last record to visit. When both exist they must agree.
  void FrameRanges() {
    if (!HasFrameMetadata() || frame_header == UINT64_MAX ||
        frame_section == UINT32_MAX || Relative())
      return;
    const auto* section = frame_section ? &sections[frame_section] : nullptr;
    auto immutable = [&](U64 address, U64 length) -> std::optional<U64> {
      const auto offset = FileOffset(address, length);
      if (!offset || (std::prev(loads.upper_bound(address))->second.flags & 2))
        return {};
      auto it = relocations.lower_bound({0, FirstPossibleFixup(address)});
      for (; it != relocations.end() && !it->first.first &&
             it->first.second < address + length;
           ++it)
        if (it->first.second >= address ||
            address - it->first.second < it->second.span)
          return {};
      return offset;
    };
    auto relative = [&](U64 base, U64 at, unsigned width = 4) -> std::optional<U64> {
      const auto delta = width == 8 ? std::bit_cast<std::int64_t>(r.Get(at, 8))
                                    : static_cast<std::int32_t>(r.Word(at));
      if (delta < 0) {
        const auto magnitude = U64{0} - U64(delta);
        if (magnitude > base) return {};
        return base - magnitude;
      }
      if (U64(delta) > UINT64_MAX - base) return {};
      return base + delta;
    };
    U64 start = 0, file = 0, size = 0;
    if (section) {
      if (section->type != 1 || section->flags != 2 || !section->size ||
          section->size % 4 || section->addr % 4 ||
          immutable(section->addr, section->size) != section->file)
        return;
      start = section->addr;
    }
    std::map<U64, U64> entries;
    if (frame_header) {
      const U64 header = r.Get(frame_header + 16, 8);
      file = r.Get(frame_header + 8, 8);
      size = r.Get(frame_header + 32, 8);
      if (size < 12 || size > r.Get(frame_header + 40, 8) ||
          immutable(header, size) != file || r.Get(file, 1) != 1 ||
          r.Get(file + 1, 1) != 0x1b || r.Get(file + 2, 1) != 3 ||
          r.Get(file + 3, 1) != 0x3b)
        return;
      const U64 count = r.Word(file + 8);
      if (!count || size != 12 + count * 8) return;
      const auto pointer = relative(header + 4, file + 4);
      if (!pointer || *pointer % 4 || (section && start != *pointer)) return;
      start = *pointer;
      U64 previous = 0;
      for (U64 i = 0; i < count; ++i) {
        const auto pos = file + 12 + i * 8;
        const auto pc = relative(header, pos),
                   frame = relative(header, pos + 4);
        if (!pc || !frame || (i && *pc <= previous) || *frame <= start ||
            *frame % 4 || !entries.emplace(*frame, *pc).second)
          return;
        previous = *pc;
      }
    }
    // Walk record boundaries in file order. Table order is by code address,
    // which need not be the order in which the linker wrote the records.
    struct FrameFormat {
      bool supported;
      unsigned table_width;
      bool relative_table;
      std::optional<U64> personality;
      Bytes initial;
      bool indirect = false;
      bool key_b = false;
    };
    // Decode only v1 records with one-byte alignment factors.
    // AADWARF64 'B' has no payload. It changes the return-address key,
    // not the code range. Never reuse plain unwind rules for these frames.
    auto frame_format = [&](U64 va, U64 p, U64 length) -> FrameFormat {
      const U64 end = p + 4 + length;
      if (length < 13 || r.Get(p + 8, 1) != 1 || r.Get(p + 9, 1) != 'z') return {};
      U64 cursor = p + 10;
      bool key_b = false;
      auto take = [&](char tag) {
        if (cursor == end || r.Get(cursor, 1) != static_cast<unsigned>(tag)) return false;
        ++cursor;
        return true;
      };
      auto key = [&] {
        if (!key_b) key_b = take('B');
      };
      key();
      const bool language = take('P');
      if (language) {
        key();
        if (!take('L')) return {};
        key();
      }
      if (!take('R')) return {};
      key();
      if (!take(0) || end - cursor < 5) return {};
      const auto code_align = r.Get(cursor, 1), data_align = r.Get(cursor + 1, 1);
      // A plain FDE's PC and length are independent of which general
      // register holds the unwind return address. Only the ABI solver can
      // prove a normal return. Keep language and key-specific rules on LR.
      constexpr unsigned link_register = 30;
      const auto return_column = r.Get(cursor + 2, 1);
      if (!code_align || code_align >= 128 || data_align >= 128 ||
          return_column > link_register || ((language || key_b) && return_column != link_register))
        return {};
      const auto size = r.Get(cursor + 3, 1);
      cursor += 4;
      if (!size || size > end - cursor || r.Get(cursor + size - 1, 1) != 0x1b) return {};
      if (!language) return {size == 1, 0, false, {}, {}};
      // Personality encoding, pointer, LSDA encoding, FDE encoding.
      if (size != 7 && size != 11) return {};
      const auto personality = r.Get(cursor, 1);
      const auto lsda = r.Get(cursor + size - 2, 1);
      // A personality may be indirect, but its encoded pointer must still
      // fit the declared payload. Do not infer its width from the LSDA.
      auto pointer_width = [](U64 encoding) -> unsigned {
        switch (encoding & 0x0f) {
          case 0x03: case 0x0b: return 4;
          case 0x00: case 0x04: case 0x0c: return 8;
          default: return 0;
        }
      };
      const auto width = pointer_width(lsda);
      if (!width || size != 3 + pointer_width(personality)) return {};
      // Other fixed-width bases can establish the extent only. Preserve
      // the unresolved language table without treating it as PC-relative.
      FrameFormat format{true, width, lsda == 0x1b || lsda == 0x1c, {}, {}};
      if (!format.relative_table || ((personality & 0x7f) != 0x1b &&
                                     (personality & 0x7f) != 0x1c)) return format;
      format.indirect = (personality & 0x80) != 0;
      format.key_b = key_b;
      const auto field = cursor + 1;
      const auto bytes = pointer_width(personality);
      if (r.Get(field, bytes)) format.personality = relative(va + (field - p), field, bytes);
      if (!key_b && code_align == 4 && data_align == 0x78)
        format.initial = r.Range(cursor + size, end - cursor - size);
      return format;
    };
    struct FrameRange {
      U64 pc, span;
      const FrameFormat* format;
      std::optional<U64> table;
      Bytes instructions;
    };
    std::map<U64, FrameFormat> common;
    std::vector<FrameRange> ranges;
    std::size_t frame_records = 0;
    std::map<U64, unsigned> boundaries;
    auto entry = entries.begin();
    U64 va = start;
    while (section ? va - start < section->size : entry != entries.end()) {
      if (entry != entries.end() && va > entry->first) return;
      const auto offset = section
                              ? std::optional<U64>(section->file + (va - start))
                              : immutable(va, 4);
      if (!offset) return;
      const auto p = *offset;
      const U64 length = r.Word(p);
      if (!length && section) {
        // A zero terminator cannot hide additional records.
        const auto end = section->file + section->size;
        if (std::any_of(r.bytes.data() + p, r.bytes.data() + end,
                        [](auto byte) { return byte != decltype(byte){}; }))
          return;
        va = start + section->size;
        break;
      }
      if (length < 4 || length % 4) return;
      if (section ? !Contains(section->size, va - start, length + 4)
                  : immutable(va, length + 4) != p)
        return;
      const U64 id = r.Word(p + 4);
      if (!id) {
        if (entry != entries.end() && va == entry->first) return;
        common.emplace(va, frame_format(va, p, length));
      } else {
        if ((frame_header && (entry == entries.end() || va != entry->first)) ||
            id > va + 4)
          return;
        auto cie = common.find(va + 4 - id);
        if (cie == common.end()) return;
        ++frame_records;
        if (cie->second.supported) {
          const auto augmentation = cie->second.table_width;
          if (length < 13 + augmentation || r.Get(p + 16, 1) != augmentation)
            return;
          const auto pc = relative(va + 8, p + 8);
          const U64 span = r.Word(p + 12);
          if (!pc || (frame_header && *pc != entry->second) || span > INT32_MAX)
            return;
          const auto table = cie->second.relative_table && r.Get(p + 17, augmentation)
                                 ? relative(va + 17, p + 17, augmentation)
                                 : std::nullopt;
          if (table) ++boundaries[*table];
          if (span && !(*pc % 4) && !(span % 4))
            ranges.push_back({*pc, span, &cie->second, table,
                              table ? r.Range(p + 17 + augmentation, length - 13 - augmentation) : Bytes{}});
        }
        if (frame_header) ++entry;
      }
      va += length + 4;
    }

    if (entry != entries.end()) return;
    // A read-only executable segment can also contain the unwind tables.
    // Reject aliasing file ranges even if mapped at different addresses.
    const auto frame_file = FileOffset(start, va - start);
    if (!frame_file) return;
    const auto frame_end = *frame_file + (va - start);
    if (*frame_file < file + size && file < frame_end) return;
    std::map<U64, U32> executable;
    for (U32 i = 1; i < sections.size(); ++i) {
      const auto& s = sections[i];
      if (!s.size || (s.flags & 6) != 6) continue;
      if (!executable.emplace(s.addr, i).second) return;
    }
    U64 end = 0;
    for (const auto& [base, index] : executable) {
      if (base < end) return;
      end = base + sections[index].size;
    }
    const Section* language = nullptr;
    if (language_section && language_section != UINT32_MAX) {
      const auto& s = sections[language_section];
      if (s.type == 1 && s.flags == 2 && s.size &&
          s.size <= UINT64_MAX - s.addr &&
          immutable(s.addr, s.size) == s.file &&
          (s.file >= frame_end || s.file + s.size <= *frame_file) &&
          (s.file >= file + size || s.file + s.size <= file))
        language = &s;
    }
    // An implicit landing base makes offsets relative to each function.
    // Decode shared syntax once per binding and check the required extent
    // separately for each owner. Multiple owners never establish a proof.
    struct SharedLayout {
      U64 minimum_span = 0;
      std::shared_ptr<const artifact::ExceptionLayout> layout;
    };
    std::map<std::tuple<U64, U64, bool>, SharedLayout> layouts;
    auto cleanup = [&](const FrameRange& range) -> artifact::ExceptionTable {
      if (!language || !range.format->personality || !range.table) return {};
      const auto personality = *range.format->personality;
      if (range.format->indirect) {
        // The slot is observable metadata, not a resolved implementation.
        if (personality % 8 || !FileOffset(personality, 8, 4)) return {};
      } else {
        auto section_it = executable.upper_bound(personality);
        if (section_it == executable.begin()) return {};
        const auto [address, id] = *std::prev(section_it);
        auto handler = definitions.find({id, personality - address});
        if (handler == definitions.end() || handler->second.preemptible ||
            UsesVariantPcs(id, personality) || handler->second.conflict || !handler->second.size ||
            handler->second.name != "__gxx_personality_v0" ||
            Code(personality, handler->second.size).empty())
          return {};
      }
      const auto start_address = *range.table;
      auto limit = language->addr + language->size;
      if (start_address < language->addr || start_address >= limit) return {};
      auto boundary = boundaries.find(start_address);
      SharedLayout* shared = nullptr;
      if (boundary->second != 1) {
        auto [it, added] = layouts.try_emplace(
            std::tuple{start_address, personality, range.format->indirect});
        shared = &it->second;
        if (!added) {
          artifact::ExceptionTable result;
          if (range.span >= shared->minimum_span) result.candidate = shared->layout;
          return result;
        }
      }
      if (++boundary != boundaries.end())
        limit = std::min(limit, boundary->first);
      const auto file_start = language->file + (start_address - language->addr);
      auto read_type = [&](artifact::ExceptionAction& item, U64 offset,
                           unsigned encoding) {
        const auto at = file_start + offset;
        const auto width = (encoding & 0x7f) == 0x1b ? 4u : 8u;
        const auto raw = r.Get(at, width);
        // A null encoded pointer is catch-all even for PC-relative encodings.
        if (!raw) {
          item.kind = artifact::HandlerKind::kCatchAll;
          return true;
        }
        const auto target = encoding ? relative(start_address + offset, at, width)
                                     : std::optional<U64>{raw};
        if (!target || !*target) return false;
        item.kind = (encoding & 0x80) ? artifact::HandlerKind::kIndirect
                                     : artifact::HandlerKind::kDirect;
        item.address = *target;
        return true;
      };
      auto layout = detail::CallSiteTable(
          r.Range(file_start, limit - start_address), shared ? INT32_MAX : range.span, read_type);
      if (!layout) return {};
      if (shared || range.format->indirect || range.format->key_b || !layout->specifications.empty()) {
        artifact::ExceptionTable unresolved;
        unresolved.candidate = std::make_shared<const artifact::ExceptionLayout>(
            artifact::ExceptionLayout{personality, range.format->indirect,
                                      std::move(layout->routes), std::move(layout->actions),
                                      std::move(layout->specifications)});
        if (shared) {
          shared->layout = unresolved.candidate;
          for (const auto& route : shared->layout->routes)
            shared->minimum_span = std::max({shared->minimum_span, route.end, route.target + 1});
          if (range.span < shared->minimum_span) return {};
        }
        return unresolved;
      }
      return {std::move(layout->routes), true, {}, std::move(layout->actions)};
    };
    for (const auto& range : ranges) {
      const auto pc = range.pc, span = range.span;
      const auto bytes = Code(pc, span);
      if (bytes.empty()) continue;
      const U64 code = bytes.data() - r.bytes.data();
      if ((code < file + size && file < code + span) ||
          (code < frame_end && *frame_file < code + span))
        continue;
      U32 index = 0;
      U64 offset = pc;
      if (!sections.empty()) {
        auto it = executable.upper_bound(pc);
        if (it == executable.begin()) continue;
        index = std::prev(it)->second;
        const auto& sec = sections[index];
        offset -= sec.addr;
        if (!OrdinaryCode(sec) || !Contains(sec.size, offset, span) ||
            code != sec.file + offset)
          continue;
      }
      const Key key{index, offset};
      if (range.format->table_width) {
        auto [position, added] = exception_tables.try_emplace(key);
        auto& table = position->second;
        table = added ? cleanup(range) : artifact::ExceptionTable{};
        // Multiple frame descriptions can share a language table. Frame
        // instructions and bounds always belong to the individual range.
        if (table.verified || table.candidate)
          table.frames = detail::UnwindRows(
              range.format->initial, range.instructions, range.span, r.big);
      }
      auto& symbol = definitions[key];
      symbol.framed = true;
      --frame_records;
      if (symbol.size) {
        if (symbol.size != span) symbol.conflict = true;
      } else {
        symbol.section = index;
        symbol.offset = offset;
        symbol.size = span;
        symbol.evidence = artifact::Evidence::kFrameRange;
      }
    }
    complete_frame_ranges = frame_records == 0;
  }

  void VisitCodeSections(auto visit) const {
    std::vector<const Section*> allocated;
    for (const auto& s : sections)
      if ((s.flags & 2) && s.size) allocated.push_back(&s);
    std::sort(allocated.begin(), allocated.end(),
              [](auto a, auto b) { return a->addr < b->addr; });
    U64 previous_end = 0;
    for (auto it = allocated.begin(); it != allocated.end(); ++it) {
      const auto& s = **it;
      const auto next = std::next(it);
      const auto end = s.addr + s.size;
      if (previous_end <= s.addr &&
          (next == allocated.end() || end <= (*next)->addr) &&
          OrdinaryCode(s) && FileOffset(s.addr, s.size) == s.file)
        visit(s);
      previous_end = std::max(previous_end, end);
    }
  }

  void EntryWindows() {
    const bool fixed =
        out.kind == Kind::kExecutable && !dynamic_header && !interpreter;
    if ((!fixed && !position_independent_executable) || !out.entry ||
        out.entry % 4 || HasFrameMetadata() || has_code_symbol ||
        !out.image.functions.empty() || !mappings.empty())
      return;
    for (const auto& s : sections)
      if (s.type == 2 || (fixed && s.type == 11)) return;
    // IndexDynamicImage has already validated loader-selected writes.
    // Additional section fixups must also be confined to writable data.
    for (const auto& [key, relocation] : relocations)
      if (key.first || !DataTarget(key.second, relocation.span)) return;
    const auto count = r.Get(56, 2);
    if (count == 0xffff) return;
    const U64 headers = std::max<U64>(64, r.Get(32, 8) + 56 * count);
    bool has_entry = false;
    auto append = [&](U64 address, U64 file, U64 size) {
      // Exclude headers and partial instructions without concatenating
      // mappings. Adjacent intervals still have separate ownership.
      if (file < headers) {
        const U64 skip = headers - file;
        if (skip >= size) return;
        address += skip;
        size -= skip;
        file += skip;
      }
      const U64 prefix = (0 - address) & 3;
      if (prefix >= size) return;
      address += prefix;
      size = (size - prefix) & ~U64{3};
      if (!size || FileOffset(address, size) != file + prefix) return;
      const auto bytes = Code(address, size);
      if (bytes.empty()) return;
      out.code_windows.push_back({address, bytes});
      if (out.entry >= address && out.entry - address < size) has_entry = true;
    };
    if (sections.empty()) {
      for (const auto& [address, segment] : loads)
        if ((segment.flags & 3) == 1)
          append(address, segment.file, segment.filesz);
    } else {
      VisitCodeSections([&](const Section& s) { append(s.addr, s.file, s.size); });
    }
    if (!has_entry) out.code_windows.clear();
  }

  // The section and file mapping are validated by the caller. No part
  // of an instruction window may have a data marker or an unresolved write.
  bool InstructionWindow(U32 id, U64 offset, U64 size) const {
    const auto start = sections.empty() ? offset : sections[id].addr + offset;
    const auto map = mappings.upper_bound({id, offset});
    if (map != mappings.begin() && std::prev(map)->first.first == id &&
        !std::prev(map)->second) return false;
    for (auto it = map; it != mappings.end() && it->first.first == id &&
         it->first.second < offset + size; ++it)
      if (!it->second) return false;
    for (auto it = relocations.lower_bound({0, FirstPossibleFixup(start)});
         it != relocations.end() && !it->first.first && it->first.second < start + size; ++it)
      if (it->first.second >= start || start - it->first.second < it->second.span) return false;
    return true;
  }

  // Keep the claimed range rejected. Only its independent entry has
  // evidence, and only up to the next definition in this section.
  void ObserveEntry(const Symbol& sym, const Section& sec, U64 start, U64 size) {
    if (!size || size % 4 ||
        (sym.evidence != artifact::Evidence::kDefinedFunction &&
         sym.evidence != artifact::Evidence::kFrameRange) ||
        !OrdinaryCode(sec) || UsesVariantPcs(sym.section, start))
      return;
    if (!InstructionWindow(sym.section, sym.offset, size)) return;
    const auto bytes = Code(start, size);
    if (!bytes.empty() && r.Range(sec.file + sym.offset, size).data() == bytes.data())
      out.image.entry_windows.push_back({out.image.functions.size(), bytes});
  }

  static artifact::Function Declaration(Symbol& sym, artifact::Address address) {
    artifact::Function f{address, sym.evidence, sym.name, {}, {}};
    f.dynamic_entry = sym.dynamic_entry;
    f.preemptible = sym.preemptible;
    f.versioned_symbols = std::move(sym.versions);
    if (!sym.aliases.empty()) {
      f.aliases = std::move(sym.aliases);
      std::erase(f.aliases, f.name);
      std::ranges::sort(f.aliases);
      const auto duplicates = std::ranges::unique(f.aliases);
      f.aliases.erase(duplicates.begin(), duplicates.end());
    }
    return f;
  }

  // Reserve the full extent of every declaration, including rejected
  // ones. An unsized declaration owns up to the next independent bound.
  void CallWindows(U32 id, const Section& section, Bytes code) {
    if (code.empty() || ambiguous_code_sections.contains(id)) return;
    const auto first = definitions.lower_bound({id, 0});
    const auto last = definitions.upper_bound({id, UINT64_MAX});
    auto append = [&](U64 begin, U64 end) {
      if (begin >= end) return;
      const auto start = section.addr + begin;
      const auto prefix = (0 - start) & 3;
      if (prefix >= end - begin) return;
      begin += prefix;
      const auto size = (end - begin) & ~U64{3};
      if (!size) return;
      const auto address = section.addr + begin;
      auto pc = variant_pcs.lower_bound({0, address});
      if (pc != variant_pcs.end() && pc->first == 0 && pc->second < address + size) return;
      if (!InstructionWindow(id, begin, size)) return;
      out.call_windows.push_back({address, code.subspan(begin, size)});
    };
    const auto checkpoint = out.call_windows.size();
    U64 occupied = 0;
    // Merge the two ordered sets before aligning the remaining gaps.
    // A nested or overlapping owner cannot reopen an earlier reservation.
    auto owner = code_reservations.lower_bound({id, 0});
    auto reserve_through = [&](U64 offset) {
      while (owner != code_reservations.end() && owner->first.first == id &&
             owner->first.second <= offset) {
        append(occupied, owner->first.second);
        occupied = std::max(occupied, owner->second);
        ++owner;
      }
    };
    for (auto it = first; it != last; ++it) {
      const auto& sym = it->second;
      if (sym.conflict || !Contains(section.size, sym.offset, sym.size)) {
        out.call_windows.resize(checkpoint);
        return;
      }
      reserve_through(sym.offset);
      // This synthetic entry is already covered by the IFUNC reservation.
      // An independent unsized declaration still owns up to the next bound.
      if (sym.bounded_resolver) continue;
      append(occupied, sym.offset);
      const auto next = std::next(it);
      const auto limit = next == last ? section.size : next->second.offset;
      occupied = std::max(occupied, sym.size ? sym.offset + sym.size : limit);
    }
    reserve_through(section.size);
    append(occupied, section.size);
  }

  // No section boundaries are available to cap an unsized entry. A
  // validated IFUNC size can bound discovery, but never proves an exit.
  void SizedResolverWindows(const artifact::ModuleInfo& module) {
    if (module.incomplete_versions || ambiguous_code_sections.contains(0)) return;
    auto definition = definitions.begin();
    U64 occupied = 0;
    for (const auto& [address, length] : resolver_limits) {
      while (definition != definitions.end() && definition->second.offset <= address) {
        const auto& sym = definition++->second;
        if (sym.size > UINT64_MAX - sym.offset) return;
        occupied = std::max(occupied, sym.offset + std::max<U64>(1, sym.size));
      }
      // Reserve even a rejected declaration against later candidates.
      // Code() checked the complete physical extent at symbol ingestion.
      const auto end = address + length;
      const bool overlap = address < occupied;
      occupied = std::max(occupied, end);
      if (overlap || length % 4 ||
          (definition != definitions.end() && definition->second.offset < end)) continue;
      const auto next = std::ranges::upper_bound(module.resolvers, address, {},
          [](const auto& ref) { return ref.entry.value; });
      if (next != module.resolvers.end() && next->entry.value < end) continue;
      const auto variant = variant_pcs.lower_bound({0, address});
      if ((variant != variant_pcs.end() && variant->second < end) ||
          !InstructionWindow(0, address, length)) continue;
      const auto code = Code(address, length);
      if (code.empty()) continue;
      out.symbol_windows.push_back({{artifact::VirtualAddress{address},
                                     artifact::Evidence::kResolverControlFlow, {}, {}, {}},
                                    {address, code}});
    }
  }

  void SymbolWindows() {
    if (Relative() || !out.module || !out.module->import_writes) return;
    std::ranges::sort(lifecycle_slots, {}, [](const Slot& slot) {
      return std::tuple{slot.target.value, slot.array, slot.index};
    });
    std::ranges::sort(resolvers, {}, [](const Resolver& ref) {
      const auto* symbol = std::get_if<artifact::VersionedSymbol>(&ref.origin);
      return std::tuple{ref.entry.value, ref.origin.index(),
                        symbol ? symbol->index : std::get<artifact::VirtualAddress>(ref.origin).value};
    });
    // Incomplete frame coverage bars new range discovery. Independent
    // loader facts can still describe an exact, already verified entry.
    auto& module = *out.module;
    module.lifecycle_slots = std::move(lifecycle_slots);
    module.resolvers = std::move(resolvers);
    if (HasFrameMetadata() && !complete_frame_ranges) return;
    if (sections.empty()) return SizedResolverWindows(module);
    auto slot = module.lifecycle_slots.begin();
    auto resolver = module.resolvers.begin();
    // Bound disjoint decoder inputs before removing size-less aliases.
    // No boundary below is itself evidence for a function end.
    VisitCodeSections([&](const Section& section) {
      const auto id = static_cast<U32>(&section - sections.data());
      const auto code = Code(section.addr, section.size);
      if (!code.empty()) out.executable_sections.push_back({section.addr, code});
      using artifact::DynamicEntry;
      using artifact::Evidence;
      auto declare = [&](std::optional<U64> target, DynamicEntry role, Evidence evidence) {
        if (!target || !*target || *target % 4 || *target < section.addr ||
            *target - section.addr >= section.size || UsesVariantPcs(id, *target)) return;
        const auto offset = *target - section.addr;
        auto [position, inserted] = definitions.try_emplace({id, offset});
        auto& sym = position->second;
        if (inserted && evidence == Evidence::kResolverControlFlow && resolver_limits.contains(*target))
          sym.bounded_resolver = true;
        sym.section = id;
        sym.offset = offset;
        if (role != DynamicEntry::kNone)
          sym.dynamic_entry = sym.dynamic_entry == DynamicEntry::kNone ? role : DynamicEntry::kInitFini;
        if (!sym.size && !sym.named_dynamic && !artifact::IsDeclaredRange(sym.evidence))
          sym.evidence = evidence;
      };
      declare(initializer, DynamicEntry::kInit, Evidence::kDynamicControlFlow);
      declare(finalizer, DynamicEntry::kFini, Evidence::kDynamicControlFlow);
      const auto end = section.addr + section.size;
      for (; slot != module.lifecycle_slots.end() && slot->target.value < end; ++slot)
        declare(slot->target.value, DynamicEntry::kNone, Evidence::kArrayControlFlow);
      for (; resolver != module.resolvers.end() && resolver->entry.value < end; ++resolver)
        declare(resolver->entry.value, DynamicEntry::kNone, Evidence::kResolverControlFlow);
      CallWindows(id, section, code);
      U64 occupied = 0;
      for (auto it = definitions.lower_bound({id, 0});
           it != definitions.end() && it->first.first == id; ++it) {
        auto& [key, sym] = *it;
        if (sym.size) {
          occupied = std::max(occupied, sym.offset + std::min(sym.size, section.size - sym.offset));
          continue;
        }
        if ((!sym.named_dynamic && !artifact::IsDeclaredRange(sym.evidence)) ||
            sym.conflict || sym.offset < occupied || sym.offset >= section.size)
          continue;
        const auto address = section.addr + sym.offset;
        if (address % 4 || UsesVariantPcs(id, address)) continue;
        auto limit = section.size;
        const auto next = std::next(it);
        if (next != definitions.end() && next->first.first == id)
          limit = std::min(limit, next->first.second);
        auto marker = mappings.upper_bound(key);
        if (marker != mappings.begin() && std::prev(marker)->first.first == id &&
            !std::prev(marker)->second) continue;
        for (; marker != mappings.end() && marker->first.first == id &&
               marker->first.second < limit; ++marker)
          if (!marker->second) limit = marker->first.second;
        auto length = limit - sym.offset;
        if (sym.evidence == Evidence::kResolverControlFlow) {
          if (auto bound = resolver_limits.find(address); bound != resolver_limits.end())
            length = std::min(length, bound->second);
        }
        for (auto fix = relocations.lower_bound({0, FirstPossibleFixup(address)});
             fix != relocations.end() && !fix->first.first; ++fix) {
          const auto at = fix->first.second;
          if (at < address && address - at >= fix->second.span) continue;
          length = at <= address ? 0 : std::min(length, at - address);
          break;
        }
        length -= length % 4;
        if (!length) continue;
        const auto bytes = Code(address, length);
        if (bytes.empty()) continue;
        if (sym.named_dynamic) sym.evidence = artifact::Evidence::kSymbolControlFlow;
        else if (sym.dynamic_entry != DynamicEntry::kNone) sym.evidence = artifact::Evidence::kDynamicControlFlow;
        out.symbol_windows.push_back({Declaration(sym, artifact::VirtualAddress{address}),
                                      {address, bytes}});
      }
    });
  }

  void Functions(bool stable, bool require_frame) {
    U32 previous_section = 0;
    U64 previous_end = 0, exception_end = 0;
    for (auto it = definitions.begin(); it != definitions.end(); ++it) {
      auto& [key, sym] = *it;
      const Section* sec = sections.empty() ? nullptr : &sections[sym.section];
      const U64 start =
          Relative() || !sec ? sym.offset : sec->addr + sym.offset;
      artifact::Address address = artifact::VirtualAddress{start};
      if (Relative()) address = artifact::SectionOffset{sym.section, start};
      auto f = Declaration(sym, address);
      auto refuse = [&](std::string_view why) {
        f.refusal = why;
        out.image.functions.push_back(std::move(f));
      };
      if (sym.conflict || !sym.size ||
          !Contains(sec ? sec->size : UINT64_MAX, sym.offset, sym.size) ||
          start % 4 || sym.size % 4) {
        refuse("function_range");
        continue;
      }
      const auto next = std::next(it);
      const bool overlap =
          previous_section == sym.section && previous_end > sym.offset;
      previous_end =
          std::max(previous_section == sym.section ? previous_end : U64{0},
                   sym.offset + sym.size);
      if (previous_section != sym.section) exception_end = 0;
      if (exception_tables.contains(key))
        exception_end = std::max(exception_end, sym.offset + sym.size);
      previous_section = sym.section;
      const bool crosses_next = next != definitions.end() && next->second.section == sym.section &&
                                next->second.offset < sym.offset + sym.size;
      if (overlap || crosses_next) {
        if (stable && !Relative() && sec && exception_end <= sym.offset)
          ObserveEntry(sym, *sec, start, crosses_next ? next->second.offset - sym.offset : sym.size);
        refuse("overlapping_functions");
        continue;
      }
      if (require_frame && !sym.framed) {
        refuse("unverified_function_range");
        continue;
      }
      if (UsesVariantPcs(sym.section, start)) {
        refuse("unsupported_variant_pcs");
        continue;
      }
      if (sec && (sec->type != 1 || (sec->flags & 0x801) != 0)) {
        refuse("non_code_storage");
        continue;
      }
      auto map = mappings.upper_bound(key);
      if (map != mappings.begin() &&
          std::prev(map)->first.first == sym.section &&
          !std::prev(map)->second) {
        refuse("mixed_mapping");
        continue;
      }
      // A marker applies until the next marker in this section. Clip at
      // the symbol end and coalesce repeated data markers.
      for (; map != mappings.end() && map->first.first == sym.section &&
             map->first.second < sym.offset + sym.size;
           ++map) {
        if (map->second) continue;
        const auto after = std::next(map);
        const auto begin = map->first.second - sym.offset;
        const auto end =
            after != mappings.end() && after->first.first == sym.section
                ? std::min(sym.size, after->first.second - sym.offset)
                : sym.size;
        if (!f.embedded_data.empty() && f.embedded_data.back().end == begin)
          f.embedded_data.back().end = end;
        else
          f.embedded_data.push_back({begin, end});
      }
      const U32 domain = Relative() ? sym.section : 0;
      // Ordinary fixups may begin before a function and cover its first
      // instruction. Dynamic writes are checked against PT_LOAD separately.
      auto rel = relocations.lower_bound({domain, FirstPossibleFixup(start)});
      while (rel != relocations.end() && rel->first.first == domain &&
             rel->first.second < start &&
             start - rel->first.second >= rel->second.span)
        ++rel;
      bool unresolved = false;
      for (; rel != relocations.end() && rel->first.first == domain &&
             rel->first.second < start + sym.size;
           ++rel) {
        const auto& fixup = rel->second;
        const auto at = rel->first.second;
        if (!fixup.call || at < start || !Contains(sym.size, at - start, 4) ||
            !sec || !OrdinaryCode(*sec)) {
          unresolved = true;
          break;
        }
        f.calls.push_back({at - start, *fixup.call, fixup.tail,
                           fixup.symbol_table, fixup.symbol_index});
      }
      if (unresolved) {
        refuse("unresolved_relocation");
        continue;
      }
      if (!stable) {
        refuse("dynamic_binding_unverified");
        continue;
      }
      const auto bytes = Relative() ? r.Range(sec->file + sym.offset, sym.size)
                                    : Code(start, sym.size);
      if (bytes.empty() ||
          (sec && !Relative() &&
           r.Range(sec->file + sym.offset, sym.size).data() != bytes.data())) {
        refuse("load_mismatch");
        continue;
      }
      if (!exception_tables.empty()) {
        if (auto table = exception_tables.find(key);
            table != exception_tables.end()) {
          if (!f.embedded_data.empty()) table->second = {};
          f.exceptions = std::make_shared<const artifact::ExceptionTable>(
              std::move(table->second));
        }
      }
      f.resume_candidate =
          !Relative() && !sym.preemptible && sym.name == "_Unwind_Resume";
      f.code = bytes;
      out.image.functions.push_back(std::move(f));
    }
  }
};
}  // namespace

template<class Visit>
static void VisitPackedPointers(const Object& object, U64 start, U64 limit, Visit visit) {
  const auto& checkpoints = object.checkpoints;
  const auto& relative_data = object.relative_data;
  const auto relative_words = object.relative_words;
  const auto after = std::ranges::upper_bound(checkpoints, start, {}, &Object::Checkpoint::base);
  if (after == checkpoints.begin()) return;
  const auto& point = *std::prev(after);
  const Section stream{.file = 0, .size = relative_words.size()};
  Parser::RelrCursor cursor{&stream, point.position, point.base};
  const bool big = object.image.data_order == artifact::ByteOrder::kBig;
  const Reader reader{relative_words, big};
  auto data = std::ranges::upper_bound(relative_data, start, {}, &artifact::DataWindow::address);
  if (data != relative_data.begin()) --data;
  while (cursor.Next(reader) && cursor.address) {
    const auto at = *cursor.address;
    if (at > limit) break;
    if (at < start || at % 8) continue;
    while (data != relative_data.end() && at >= data->address &&
           at - data->address >= data->bytes.size()) ++data;
    if (data == relative_data.end()) break;
    if (at < data->address || !Contains(data->bytes.size(), at - data->address, 8)) continue;
    const auto target = Reader{data->bytes, big}.Get(at - data->address, 8);
    visit(at, target);
  }
}

std::optional<artifact::VirtualAddress> Object::InitialDataPointer(artifact::VirtualAddress slot) const {
  if (slot.value % 8) return {};
  const auto it = std::ranges::lower_bound(data_writes, slot.value, {}, &RelativeWrite::address);
  if (it != data_writes.end() && it->address == slot.value) return it->target;
  std::optional<artifact::VirtualAddress> result;
  VisitPackedPointers(*this, slot.value, slot.value, [&](U64, U64 target) {
    if (!target) return;
    const auto next = std::ranges::upper_bound(data_extents, target, {}, &DataExtent::address);
    if (next == data_extents.begin()) return;
    const auto& extent = *std::prev(next);
    if (target - extent.address < extent.size) result = artifact::VirtualAddress{target};
  });
  return result;
}

std::vector<artifact::RelativeCodeSlot> Object::InitialCodeSlots(
    artifact::VirtualAddress start, unsigned stride, U64 upper) const {
  std::vector<artifact::RelativeCodeSlot> slots;
  if (stride != 8 || start.value % 8 ||
      upper > (UINT64_MAX - start.value) / stride) return slots;
  const auto limit = start.value + upper * stride;
  // CheckRelr excluded cross-stream overlaps. Merge the two ordered
  // observations without scanning absent indices or expanding the bitmap.
  auto write = std::ranges::lower_bound(relative_writes, start.value, {}, &RelativeWrite::address);
  const auto append = [&](U64 through) {
    while (write != relative_writes.end() && write->address <= through) {
      slots.push_back({(write->address - start.value) / stride, write->target});
      ++write;
    }
  };
  VisitPackedPointers(*this, start.value, limit, [&](U64 at, U64 target) {
    // Record a linked coordinate only. No assumption about runtime
    // immutability, ABI entry, or ownership of the destination block.
    if (!(target % 4) && CodeAt(target).size() >= 4) {
      append(at);
      slots.push_back({(at - start.value) / stride, {target}});
    }
  });
  append(limit);
  return slots;
}

template<class Window>
static artifact::Bytes WindowSuffix(const std::vector<Window>& windows, U64 address) {
  const auto next = std::ranges::upper_bound(windows, address, {}, &Window::address);
  if (next == windows.begin()) return {};
  const auto& window = *std::prev(next);
  const auto offset = address - window.address;
  return offset < window.bytes.size() ? window.bytes.subspan(offset) : artifact::Bytes{};
}

artifact::Bytes Object::ReadOnlyData(artifact::VirtualAddress address) const {
  return WindowSuffix(read_only_data, address.value);
}

artifact::Bytes Object::CodeAt(std::uint64_t address) const {
  return WindowSuffix(linkage_code, address);
}

const artifact::ImportWrite* Object::ProcedureSlot(std::uint64_t address) const {
  return module ? module->FindProcedureSlot({address}) : nullptr;
}

bool Matches(artifact::Bytes bytes) {
  constexpr std::uint8_t magic[]{127, 'E', 'L', 'F'};
  return !bytes.empty() &&
         std::equal(bytes.begin(),
                    bytes.begin() + std::min<std::size_t>(4, bytes.size()),
                    magic);
}
static std::variant<Object, Error> ParseImage(artifact::Bytes bytes, const DirectoryError* directory) {
  if (!Matches(bytes) || bytes.size() < 64) return Error{"truncated_elf"};
  if (bytes[4] != 2 || bytes[6] != 1 || (bytes[5] != 1 && bytes[5] != 2))
    return Error{"unsupported_ident"};
  Reader r{bytes, bytes[5] == 2};
  if ((bytes[7] != 0 && bytes[7] != 3) || bytes[8] || r.Word(48))
    return Error{"unsupported_abi"};
  Parser parser{
      r,
      {static_cast<Kind>(r.Get(16, 2)),
       r.Get(24, 8),
       {artifact::Architecture::kArm64,
        r.big ? artifact::ByteOrder::kBig : artifact::ByteOrder::kLittle,
        {}}},
      {},
      {},
      {},
      {},
      {},
      false};
  try {
    parser.Headers(directory != nullptr);
    const bool require_frame = directory && directory->ranges == DirectoryError::Ranges::kFrames;
    if (directory && (!parser.dynamic_header || (require_frame && !parser.frame_header)))
      return directory->original;
    parser.Symbols();
    parser.Relocations();
    const bool require_loader_tables = parser.procedure_relocations || parser.data_relocations;
    const bool code_stable = parser.IndexDynamicImage();
    if (parser.detached_relocations)
      Require(code_stable && parser.verified_detached_table, "symbol_section");
    Require(!parser.pending_local_symbols, "symbol_binding");
    if (parser.first_hash)
      Require(code_stable && parser.out.module.has_value(), "section_zero");
    if (require_loader_tables)
      Require(code_stable && !parser.procedure_relocations && !parser.data_relocations,
              "relocation_target");
    // A consumed orphan proves section indices unreliable, even for other
    // entries. The checked loader table establishes DYNSYM byte identity
    // independently. Re-read it in VA space with no section interpretations.
    if (parser.detached_relocations)
      throw DirectoryError{{"symbol_section"}, DirectoryError::Ranges::kVerifiedDynamicSymbols};
    if (directory && (!code_stable || !parser.out.module || parser.linkage_conflict))
      return directory->original;
    if (directory) {
      parser.out.module->incomplete = true;
      parser.out.module->symbolic_lookup = false;
      parser.out.module->function_provider = false;
    }
    const bool stable = code_stable && !parser.linkage_conflict && !directory;
    if (stable && parser.out.module && parser.out.module->function_provider) {
      for (const auto& symbol : parser.dynamic_functions)
        if (symbol.externally_visible && symbol.unversioned)
          parser.out.module->unversioned_functions.push_back(
              {{symbol.value}, symbol.index, symbol.name, symbol.weak});
    }
    if (stable && parser.out.module && parser.out.module->symbolic_lookup) {
      // Only loader-confirmed, named function definitions at their actual
      // coordinates. An ambiguous alias keeps the whole entry conservative.
      // Consume the borrowed owners before pruning the definition map.
      for (const auto& symbol : parser.dynamic_functions)
        if (!symbol.owner->ambiguous_dynamic_binding) symbol.owner->preemptible = false;
    }
    if (code_stable) parser.FrameRanges();
    if (stable) parser.SymbolWindows();
    std::erase_if(parser.definitions,
                  [](const auto& item) { return !item.second.size; });
    Require(stable || !parser.sections.empty() || !parser.definitions.empty(),
            "dynamic_binding_unverified");
    parser.Functions(code_stable, require_frame);
    if (directory && std::ranges::none_of(parser.out.image.functions,
          [](const auto& fn) { return !fn.code.empty() && fn.refusal.empty(); }))
      return directory->original;
    if (code_stable && !stable) {
      auto& image = parser.out.image;
      image.entry_windows.clear();
      parser.out.unbound_functions = std::move(image.functions);
      image.functions.clear();
      image.functions.reserve(parser.out.unbound_functions.size());
      for (auto& body : parser.out.unbound_functions) {
        auto& rejected = image.functions.emplace_back();
        rejected.start = body.start;
        rejected.name = body.name;
        rejected.evidence = body.evidence;
        rejected.aliases = std::move(body.aliases);
        rejected.versioned_symbols = std::move(body.versioned_symbols);
        rejected.preemptible = body.preemptible;
        rejected.refusal = body.refusal.empty()
            ? (directory ? directory->original.reason : "dynamic_binding_unverified") : body.refusal;
      }
    }
    // Equal aliases share one extent. Any other overlap invalidates all
    // members of the connected group, regardless of symbol table order.
    auto& objects = parser.out.image.data_objects;
    if (!stable) objects.clear();
    std::ranges::sort(objects, {}, &artifact::DataWindow::address);
    std::size_t kept = 0;
    for (std::size_t i = 0; i < objects.size();) {
      const auto first = objects[i++];
      auto end = first.address + first.bytes.size();
      bool ambiguous = false;
      while (i < objects.size() && objects[i].address < end) {
        const auto& other = objects[i++];
        ambiguous |= other.address != first.address || other.bytes.size() != first.bytes.size();
        end = std::max(end, other.address + other.bytes.size());
      }
      if (!ambiguous) objects[kept++] = first;
    }
    objects.resize(kept);
    if (stable && parser.out.kind == Kind::kExecutable) {
      for (const auto& [address, segment] : parser.loads)
        if ((segment.flags & 4) && !(segment.flags & 1) && segment.filesz)
          parser.out.image.data_windows.push_back({address, r.Range(segment.file, segment.filesz)});
    }
    if (stable) {
      parser.EntryWindows();
      parser.IndexImportSlots();
      parser.IndexPointerWindows();
    } else parser.out.ClearProcedureSlots();
    return std::move(parser.out);
  } catch (const Error& error) {
    return error;
  }
}
std::variant<Object, Error> Parse(artifact::Bytes bytes) {
  try {
    return ParseImage(bytes, nullptr);
  } catch (const DirectoryError& failure) {
    // Discard every section-derived fact before consulting the loader.
    // This pass has no section directory, so it cannot request another retry.
    auto reading = ParseImage(bytes, &failure);
    if (std::holds_alternative<Error>(reading)) return failure.original;
    return reading;
  }
}
}  // namespace abcd::elf

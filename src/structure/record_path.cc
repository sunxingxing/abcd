// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/structure/record_path.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <new>
#include <stdexcept>
#include <tuple>

#include "abcd/structure/source_identity.h"
#include "package_source.h"
#include "../parallel_ranges.h"

namespace abcd::structure {
namespace {
enum class PathStyle { kArchive, kSource };
constexpr std::size_t kComponentBytes = 200, kPathBytes = 2048;
// A literal tilde is percent-escaped. The record suffix therefore cannot
// collide with any unqualified filename, even on case-insensitive hosts.
std::variant<RecordPath, PathError> Qualify(RecordPath path, abc::EntityOffset entity) {
  constexpr std::size_t kEntityDigits = sizeof(entity.value) * 2;
  std::array<char, kEntityDigits> digits;
  digits.fill('0');
  std::array<char, kEntityDigits> encoded{};
  const auto end =
      std::to_chars(encoded.data(), encoded.data() + encoded.size(),
                    entity.value, 16)
          .ptr;
  const auto size = static_cast<std::size_t>(end - encoded.data());
  std::copy(encoded.begin(), encoded.begin() + size, digits.end() - size);
  constexpr std::string_view marker = "~r";
  path.stem += marker;
  path.stem.append(digits.data(), digits.size());
  if (path.stem.size() > kPathBytes) return PathError::kPathLimit;
  return path;
}
std::variant<RecordPath, PathError> EncodePath(std::string_view descriptor,
                                               abc::EntityOffset entity,
                                               PathStyle style, bool from_descriptor = true) {
  constexpr std::string_view kHex = "0123456789abcdef";
  std::string_view name = descriptor;
  if (name.size() < 3 || name.front() != 'L' || name.back() != ';')
    return PathError::kDescriptor;
  name = name.substr(1, name.size() - 2);
  if (from_descriptor) {
    if (const auto normalized = ParseNormalizedRecord(descriptor)) name = normalized->module;
  }
  RecordPath path;
  std::size_t component = 0;
  std::size_t position = 0;
  std::size_t component_end = name.find('/');
  if (component_end == std::string_view::npos) component_end = name.size();
  for (const unsigned char byte : name) {
    if (byte == '/') {
      if (component == 0) path.stem += "%00";
      path.stem += '/';
      component = 0;
      component_end = name.find('/', position + 1);
      if (component_end == std::string_view::npos) component_end = name.size();
    } else {
      const bool plain =
          (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
          (byte >= '0' && byte <= '9') || byte == '_' || byte == '-' || byte == '@' ||
          (style == PathStyle::kSource && byte == '.' &&
           position + 1 < component_end);
      const auto count = plain ? 1u : 3u;
      if (count > kComponentBytes - component)
        return PathError::kComponentLimit;
      if (plain)
        path.stem += static_cast<char>(byte);
      else {
        path.stem += '%';
        path.stem += kHex[byte >> 4];
        path.stem += kHex[byte & 0xf];
      }
      component += count;
    }
    if (path.stem.size() > kPathBytes) return PathError::kPathLimit;
    ++position;
  }
  if (component == 0) path.stem += "%00";
  if (path.stem.size() > kPathBytes) return PathError::kPathLimit;
  if (style == PathStyle::kSource) return path;
  return Qualify(std::move(path), entity);
}
unsigned char Fold(unsigned char byte) {
  return byte >= 'A' && byte <= 'Z' ? byte + ('a' - 'A') : byte;
}
bool PathLess(const RecordPath* left, const RecordPath* right) {
  return std::lexicographical_compare(
      left->stem.begin(), left->stem.end(), right->stem.begin(),
      right->stem.end(),
      [](unsigned char a, unsigned char b) { return Fold(a) < Fold(b); });
}
struct SourcePathContext {
  const corpus::AbcFile& file;
  const abc::Header& header;
  const abc::MetadataIndex& index;
  std::optional<abc::EntityOffset> bundle_owner;
  unsigned workers = 1;
};
// Unicode scalar conversion follows Unicode UTF-16 and RFC 3629. Filenames
// remain textual evidence: unsupported spelling falls back to the descriptor,
// never replacement-character normalization or an external filesystem lookup.
constexpr std::uint32_t kHighSurrogate = 0xd800, kLowSurrogate = 0xdc00,
                        kSurrogateEnd = 0xe000;
constexpr std::uint32_t kSupplementary = 0x10000;
constexpr unsigned kSurrogateBits = 10, kUtf8Bits = 6;
constexpr std::uint32_t kUtf8Mask = 0x3f, kAsciiEnd = 0x80, kTwoByteEnd = 0x800;
constexpr std::uint8_t kUtf8Continuation = 0x80, kUtf8Two = 0xc0,
                       kUtf8Three = 0xe0, kUtf8Four = 0xf0;
std::optional<std::uint32_t> Scalar(std::u16string_view text,
                                    std::size_t& index) {
  const std::uint32_t first = text[index++];
  if (first < kHighSurrogate || first >= kSurrogateEnd) return first;
  if (first >= kLowSurrogate || index == text.size()) return {};
  const std::uint32_t second = text[index++];
  if (second < kLowSurrogate || second >= kSurrogateEnd) return {};
  return kSupplementary + ((first - kHighSurrogate) << kSurrogateBits) +
         second - kLowSurrogate;
}
bool RelativeSource(std::u16string_view path) {
  if (path.empty()) return false;
  while (!path.empty()) {
    const auto end = path.find(u'/');
    const auto part = path.substr(0, end);
    if (part.empty() || part == u"." || part == u"..") return false;
    for (std::size_t index = 0; index < part.size();) {
      const auto scalar = Scalar(part, index);
      if (!scalar || *scalar < u' ' || *scalar == u'\\' || *scalar == u':' ||
          *scalar == u'|')
        return false;
    }
    if (end == std::u16string_view::npos) return true;
    path.remove_prefix(end + 1);
  }
  return false;
}
std::optional<std::u16string_view> SourceStem(std::u16string_view file) {
  const auto dot = file.rfind(u'.');
  if (dot == std::u16string_view::npos) return {};
  if (!OriginalLanguage(file)) return {};
  const auto stem = file.substr(0, dot);
  if (!RelativeSource(stem) || !RelativeSource(file)) return {};
  return stem;
}
struct SourceName {
  std::u16string file;
  std::optional<PackageSource> package;
  bool entry_scope = false, repeated = false, bundle = false;
  // This record's identity evidence could not be read; it is excluded from
  // namespace qualification and receives no path (S3).
  bool evidence_failed = false;
};
void ReadSourceName(const SourcePathContext& context, const abc::RecordInfo& record,
                    SourceName& name, SourceDetails* details) {
  if (context.bundle_owner && context.bundle_owner != record.offset) return;
  auto read = ReadSourceIdentity(context.file, context.header, context.index, record, details);
  if (std::holds_alternative<StructureFailure>(read)) {
    name.evidence_failed = true;
    return;
  }
  auto& identity = std::get<SourceIdentity>(read);
  if (identity.state != SourceIdentityState::kUnique) return;
  const auto parsed = ParsePackageSource(identity.file);
  if (!parsed) {
    if (context.bundle_owner == record.offset) {
      const auto separator = identity.file.find_last_of(u"/\\");
      const auto start = separator == std::u16string_view::npos ? 0 : separator + 1;
      const auto basename = std::u16string_view(identity.file).substr(start);
      if (SourceStem(basename)) {
        identity.file.erase(0, start);
        name.bundle = true;
        name.file = std::move(identity.file);
      }
    } else if (SourceStem(identity.file)) {
      // Relative debug filenames can document an origin without assigning
      // a module path. Never publish an absolute build-machine path.
      name.file = std::move(identity.file);
    }
    return;
  }
  const auto& source = *parsed;
  if (!RelativeSource(source.entry) || !RelativeSource(source.package) ||
      !RelativeSource(source.version) || !SourceStem(source.path))
    return;
  name.file = std::move(identity.file);
  // Reparse after moving: short-string storage need not retain its address.
  name.package = ParsePackageSource(name.file);
}
// Reserve before parsing views into owned strings. Neither names nor their
// contents move afterwards. Sort once by the complete producer namespace;
// entry/version qualification expresses ambiguity, not recovery admission.
std::vector<SourceName> SourceNames(const SourcePathContext& context) {
  std::vector<SourceName> names;
  std::vector<SourceName*> order;
  const auto count = context.index.records.size();
  names.reserve(count);
  order.reserve(count);
  names.resize(count);
  // The final strings own the views in PackageSource. Populate disjoint
  // ranges in place and join before reading any views or moving the vector.
  const auto ranges = abcd::detail::RangeCount(count, context.bundle_owner ? 1u : context.workers);
  abcd::detail::VisitRanges(count, ranges, [&](std::size_t, std::size_t first, std::size_t last) {
    for (auto i = first; i < last; ++i)
      ReadSourceName(context, context.index.records[i], names[i], nullptr);
  });
  for (auto& name : names) {
    if (!name.package) continue;
    order.push_back(&name);
  }
  const auto key = [](const SourceName* name) {
    const auto& source = *name->package;
    return std::tie(source.package, source.entry, source.version, source.path);
  };
  std::sort(order.begin(), order.end(),
            [&](const auto* a, const auto* b) { return key(a) < key(b); });
  for (std::size_t first = 0; first < order.size();) {
    auto end = first + 1;
    while (end < order.size() &&
           order[end]->package->package == order[first]->package->package)
      ++end;
    const bool shared = order[first]->package->entry != order[end - 1]->package->entry;
    // Separate occurrences of one debug filename need their own descriptor.
    for (auto i = first; i < end; ++i) {
      order[i]->entry_scope = shared;
      if (i > first && order[i - 1]->file == order[i]->file)
        order[i - 1]->repeated = order[i]->repeated = true;
    }
    first = end;
  }
  return names;
}
std::variant<RecordPath, PathError> SourcePath(const abc::RecordInfo& record,
                                               const SourceName* name) {
  if (name && name->evidence_failed) return PathError::kSourceEvidence;
  if (!name || (!name->package && !name->bundle) || name->repeated)
    return EncodePath(record.descriptor, record.offset, PathStyle::kSource);
  // Conversion scratch is bounded by the existing output path limit. Percent
  // encoding stays in the common byte encoder, including traversal/case safety.
  std::array<char, kPathBytes + 2> buffer{};
  std::size_t used = 0;
  const auto byte = [&](std::uint8_t value) {
    if (used == buffer.size()) throw PathError::kPathLimit;
    buffer[used++] = static_cast<char>(value);
  };
  const auto text = [&](std::u16string_view value) {
    for (std::size_t index = 0; index < value.size();) {
      const auto decoded = Scalar(value, index);
      if (!decoded) throw PathError::kSourceEvidence;
      const auto scalar = *decoded;
      if (scalar < kAsciiEnd) {
        byte(scalar);
        continue;
      }
      const unsigned followers = scalar < kTwoByteEnd      ? 1
                                 : scalar < kSupplementary ? 2
                                                           : 3;
      const auto lead = followers == 1   ? kUtf8Two
                        : followers == 2 ? kUtf8Three
                                         : kUtf8Four;
      byte(lead | (scalar >> (followers * kUtf8Bits)));
      for (unsigned left = followers; left > 0; --left)
        byte(kUtf8Continuation |
             ((scalar >> ((left - 1) * kUtf8Bits)) & kUtf8Mask));
    }
  };
  byte('L');
  if (name->package) {
    const auto& source = *name->package;
    if (name->entry_scope) {
      text(source.entry);
      byte('/');
    }
    text(source.package);
    byte('/');
    text(source.path.substr(0, source.path.rfind(u'.')));
  } else {
    text(std::u16string_view(name->file).substr(0, name->file.rfind(u'.')));
  }
  byte(';');
  auto result =
      EncodePath({buffer.data(), used}, record.offset, PathStyle::kSource, false);
  if (auto* path = std::get_if<RecordPath>(&result))
    path->origin = name->package ? SourcePathOrigin::kPackageIdentity : SourcePathOrigin::kBundleFileName;
  return result;
}
}  // namespace

std::optional<std::u16string> InspectSourceName(
    const corpus::AbcFile& file, const abc::Header& header, const abc::MetadataIndex& index,
    const abc::RecordInfo& record, std::optional<abc::EntityOffset> bundle_owner, SourceDetails& details) {
  SourceName name;
  ReadSourceName({file, header, index, bundle_owner}, record, name, &details);
  if (name.evidence_failed) return std::nullopt;
  return std::move(name.file);
}

std::variant<RecordPath, PathError> PlanRecordPath(
    const abc::RecordInfo& record) {
  return EncodePath(record.descriptor, record.offset, PathStyle::kArchive);
}

static std::variant<std::vector<RecordSourcePath>, PathError> PlanSourcePaths(
    std::span<const abc::RecordInfo> records,
    const SourcePathContext* context) {
  try {
    std::vector<RecordSourcePath> paths;
    std::vector<std::size_t> order;
    paths.reserve(records.size());
    order.reserve(records.size());
    std::vector<SourceName> names;
    if (context) {
      names = SourceNames(*context);
    }
    for (std::size_t i = 0; i < records.size(); ++i) {
      std::variant<RecordPath, PathError> planned = PathError::kSourceEvidence;
      try {
        planned = SourcePath(records[i], context ? &names[i] : nullptr);
      } catch (PathError error) {
        planned = error;
      }
      if (auto* path = std::get_if<RecordPath>(&planned)) {
        if (!context || !context->bundle_owner || context->bundle_owner == records[i].offset)
          order.push_back(i);
      }
      paths.push_back(std::move(planned));
    }
    // ASCII folding avoids silent overwrite on case-insensitive export hosts.
    // Percent escapes are injective; literal '%' is always escaped too.
    const auto path = [&](std::size_t i) { return &std::get<RecordPath>(paths[i]); };
    const auto sort_paths = [&] {
      std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return PathLess(path(a), path(b));
      });
    };
    const auto group_end = [&](std::size_t first) {
      auto end = first + 1;
      while (end < order.size() && !PathLess(path(order[first]), path(order[end])))
        ++end;
      return end;
    };
    sort_paths();
    // If stripping a version/bundle would merge files, qualify the affected
    // identities only. Recheck the final namespace before any worker writes.
    bool qualified = false;
    for (std::size_t first = 0; first < order.size();) {
      const auto end = group_end(first);
      if (end - first > 1) {
        // Descriptor fallbacks can share a stem with several embedded versions.
        // Compare only the embedded identities, retaining rejection of case aliases.
        const PackageSource* package = nullptr;
        std::size_t package_count = 0;
        bool same_source = true;
        for (auto i = first; i < end; ++i) {
          const auto id = order[i];
          if (path(id)->origin != SourcePathOrigin::kPackageIdentity) continue;
          const auto& other = *names[id].package;
          if (!package) package = &other;
          if (other.entry != package->entry || other.package != package->package ||
              other.path != package->path) same_source = false;
          ++package_count;
        }
        const bool versions = same_source && package_count > 1;
        for (auto i = first; i < end; ++i) {
          const auto id = order[i];
          if ((versions && path(id)->origin == SourcePathOrigin::kPackageIdentity) ||
              (path(id)->origin == SourcePathOrigin::kRecordDescriptor &&
               ParseNormalizedRecord(std::string_view(records[id].descriptor)))) {
            paths[id] = Qualify(std::move(*path(id)), records[id].offset);
            qualified = true;
          }
        }
      }
      first = end;
    }
    if (qualified) {
      std::erase_if(order, [&](std::size_t i) { return !std::holds_alternative<RecordPath>(paths[i]); });
      sort_paths();
    }
    // Repeated debug names are fallback candidates and cannot displace
    // an unambiguous primary path. Preserve rejection of case aliases.
    const auto fallback = [&](std::size_t id) { return !names.empty() && names[id].repeated; };
    for (std::size_t first = 0; first < order.size();) {
      const auto end = group_end(first);
      if (end - first > 1) {
        const auto primary = std::count_if(order.begin() + first, order.begin() + end,
                                           [&](std::size_t id) { return !fallback(id); });
        for (auto i = first; i < end; ++i)
          if (primary != 1 || fallback(order[i])) paths[order[i]] = PathError::kCollision;
      }
      first = end;
    }
    for (std::size_t i = 0; i < names.size(); ++i) {
      if (auto* planned = std::get_if<RecordPath>(&paths[i]))
        planned->embedded_file = std::move(names[i].file);
    }
    return paths;
  } catch (PathError error) {
    return error;
  } catch (const std::bad_alloc&) {
    return PathError::kResourceLimit;
  } catch (const std::length_error&) {
    return PathError::kResourceLimit;
  }
}
// All-or-nothing view: the first record error in record order.
static std::variant<std::vector<RecordPath>, PathError> RequireAll(
    std::variant<std::vector<RecordSourcePath>, PathError> planned) {
  if (const auto* error = std::get_if<PathError>(&planned)) return *error;
  auto& entries = std::get<std::vector<RecordSourcePath>>(planned);
  std::vector<RecordPath> paths;
  paths.reserve(entries.size());
  for (auto& entry : entries) {
    if (const auto* error = std::get_if<PathError>(&entry)) return *error;
    paths.push_back(std::get<RecordPath>(std::move(entry)));
  }
  return paths;
}
std::variant<std::vector<RecordPath>, PathError> PlanRecordSourcePaths(
    std::span<const abc::RecordInfo> records) {
  return RequireAll(PlanSourcePaths(records, nullptr));
}
std::variant<std::vector<RecordPath>, PathError> PlanRecordSourcePaths(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index) {
  return RequireAll(PlanRecordSourcePathSet(file, header, index));
}
std::variant<std::vector<RecordSourcePath>, PathError> PlanRecordSourcePathSet(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index,
    std::optional<abc::EntityOffset> bundle_owner) {
  return PlanRecordSourcePathSet(file, header, index, bundle_owner, 1);
}
std::variant<std::vector<RecordSourcePath>, PathError> PlanRecordSourcePathSet(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index,
    std::optional<abc::EntityOffset> bundle_owner, unsigned workers) {
  const SourcePathContext context{file, header, index, bundle_owner, workers};
  return PlanSourcePaths(index.records, &context);
}
}  // namespace abcd::structure

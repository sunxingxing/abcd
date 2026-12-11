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

namespace abcd::structure {
namespace {
enum class PathStyle { kArchive, kSource };
constexpr std::size_t kComponentBytes = 200, kPathBytes = 2048;
std::variant<RecordPath, PathError> EncodePath(std::string_view descriptor,
                                               abc::EntityOffset entity,
                                               PathStyle style) {
  constexpr std::string_view kHex = "0123456789abcdef";
  std::string_view name = descriptor;
  if (name.size() < 3 || name.front() != 'L' || name.back() != ';')
    return PathError::kDescriptor;
  name.remove_prefix(1);
  name.remove_suffix(1);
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
  path.stem += "~r";
  path.stem.append(digits.data(), digits.size());
  if (path.stem.size() > kPathBytes) return PathError::kPathLimit;
  return path;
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
  const auto suffix = file.substr(dot);
  if (suffix != u".ts" && suffix != u".ets" && suffix != u".js" &&
      suffix != u".mjs" && suffix != u".cjs") return {};
  const auto stem = file.substr(0, dot);
  if (!RelativeSource(stem) || !RelativeSource(file)) return {};
  return stem;
}
struct SourceName {
  std::u16string file;
  std::optional<PackageSource> package;
  bool entry_scope = false, version_scope = false;
  // This record's identity evidence could not be read; it is excluded from
  // namespace qualification and receives no path (S3).
  bool evidence_failed = false;
};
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
  for (std::size_t i = 0; i < count; ++i) {
    if (context.bundle_owner && context.bundle_owner != context.index.records[i].offset) continue;
    auto read = ReadSourceIdentity(context.file, context.header, context.index,
                                   context.index.records[i]);
    if (std::holds_alternative<StructureFailure>(read)) {
      names[i].evidence_failed = true;
      continue;
    }
    auto& identity = std::get<SourceIdentity>(read);
    if (identity.state != SourceIdentityState::kUnique) continue;
    const auto parsed = ParsePackageSource(identity.file);
    if (!parsed) {
      if (context.bundle_owner == context.index.records[i].offset) {
        const auto separator = identity.file.find_last_of(u"/\\");
        const auto start = separator == std::u16string_view::npos ? 0 : separator + 1;
        const auto basename = std::u16string_view(identity.file).substr(start);
        if (const auto stem = SourceStem(basename)) {
          const auto length = stem->size();
          identity.file.erase(0, start);
          identity.file.resize(length);
          names[i].file = std::move(identity.file);
        }
      }
      continue;
    }
    const auto& source = *parsed;
    if (!RelativeSource(source.entry) || !RelativeSource(source.package) ||
        !RelativeSource(source.version) || !SourceStem(source.path))
      continue;
    auto& name = names[i];
    name.file = std::move(identity.file);
    // Reparse after moving: short-string storage need not retain its address.
    name.package = ParsePackageSource(name.file);
    order.push_back(&name);
  }
  const auto key = [](const SourceName* name) {
    const auto& source = *name->package;
    return std::tie(source.package, source.entry, source.version);
  };
  std::sort(order.begin(), order.end(),
            [&](const auto* a, const auto* b) { return key(a) < key(b); });
  for (std::size_t first = 0; first < order.size();) {
    auto end = first + 1;
    while (end < order.size() &&
           order[end]->package->package == order[first]->package->package)
      ++end;
    const bool shared = order[first]->package->entry != order[end - 1]->package->entry;
    for (auto entry = first; entry < end;) {
      auto next = entry + 1;
      while (next < end && order[next]->package->entry == order[entry]->package->entry)
        ++next;
      const bool versions = order[entry]->package->version != order[next - 1]->package->version;
      for (auto i = entry; i < next; ++i) {
        order[i]->entry_scope = shared;
        order[i]->version_scope = versions;
      }
      entry = next;
    }
    first = end;
  }
  return names;
}
std::variant<RecordPath, PathError> SourcePath(const abc::RecordInfo& record,
                                               const SourceName* name) {
  if (name && name->evidence_failed) return PathError::kSourceEvidence;
  if (!name || name->file.empty())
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
    if (name->version_scope) {
      text(source.version);
      byte('/');
    }
    text(source.path.substr(0, source.path.rfind(u'.')));
  } else {
    text(name->file);
  }
  byte(';');
  auto result =
      EncodePath({buffer.data(), used}, record.offset, PathStyle::kSource);
  if (auto* path = std::get_if<RecordPath>(&result))
    path->origin = name->package ? SourcePathOrigin::kPackageIdentity : SourcePathOrigin::kBundleFileName;
  return result;
}
}  // namespace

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
    bool has_fallback = false;
    for (std::size_t first = 0; first < order.size();) {
      const auto end = group_end(first);
      if (end - first > 1) {
        const auto repeated_identity = !names.empty() && names[order[first]].package &&
            std::all_of(order.begin() + first + 1, order.begin() + end, [&](std::size_t i) {
              return names[i].package && names[i].file == names[order[first]].file;
            });
        // An identical debug identity can be emitted by separate modules.
        // It names none uniquely. Fall back for every member of that group.
        for (auto i = first; i < end; ++i) {
          const auto record = order[i];
          paths[record] = repeated_identity ? SourcePath(records[record], nullptr)
                                           : RecordSourcePath{PathError::kCollision};
          has_fallback |= repeated_identity && std::holds_alternative<RecordPath>(paths[record]);
        }
      }
      first = end;
    }
    if (has_fallback) {
      std::erase_if(order, [&](std::size_t i) { return !std::holds_alternative<RecordPath>(paths[i]); });
      sort_paths();
      for (std::size_t first = 0; first < order.size();) {
        const auto end = group_end(first);
        if (end - first > 1) {
          // Original paths were already unique. A fallback cannot take one
          // over, and equal fallback paths are all refused without a winner.
          for (auto i = first; i < end; ++i) {
            const auto record = order[i];
            if (names[record].package && path(record)->origin == SourcePathOrigin::kRecordDescriptor)
              paths[record] = PathError::kCollision;
          }
        }
        first = end;
      }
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
  const SourcePathContext context{file, header, index, bundle_owner};
  return PlanSourcePaths(index.records, &context);
}
}  // namespace abcd::structure

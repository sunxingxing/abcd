// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "debug_file_changes.h"

#include <bit>
#include <limits>
#include <map>
#include <stdexcept>

#include "abcd/corpus/abc_file.h"
#include "metadata_cursor.h"
#include "../phase_arena.h"

namespace abcd::abc {
namespace {
// runtime_core 3e147bb libpandafile/file_items.h. Do not reuse DWARF/Dex
// decoding: this format splits operands across program and constant pool.
enum class DebugOpcode : std::uint8_t {
  kEnd = 0,
  kAdvancePc = 1,
  kAdvanceLine = 2,
  kStart = 3,
  kStartExtended = 4,
  kEndLocal = 5,
  kRestart = 6,
  kPrologue = 7,
  kEpilogue = 8,
  kFile = 9,
  kSource = 10,
  kColumn = 11,
};
constexpr std::uint8_t kSpecialBase = 12;
constexpr std::int32_t kLineRange = 15;
constexpr std::int32_t kLineBase = -4;

enum class Projection { kFull, kFiles, kLocals };
template<Projection mode>
class ScopeReader {
 public:
  ScopeReader(const corpus::AbcFile& file, const Header& header,
              const DebugInfo& debug, std::uint32_t code_bytes)
      : program_(file, debug.line_program.value, header.file_size),
        pool_(file, debug.constant_pool.value,
              debug.constant_pool.value + debug.constant_pool_bytes),
        file_bytes_(header.file_size),
        code_bytes_(code_bytes) {
    // Dynamic emitter INVALID_LINE=-1 is serialized as UINT32_MAX. Keep
    // the signed line accumulator so a later delta can recover a real line.
    line_ = std::bit_cast<std::int32_t>(debug.line_start);
  }
  DebugScopes Read(std::vector<DebugPosition> retired) {
    if constexpr (mode == Projection::kFiles) {
      retired.clear();
      scopes_.positions.swap(retired);
    }
    Line(0);
    Publish();
    for (;;) {
      const auto opcode = Take(program_.U8());
      if (opcode >= kSpecialBase) {
        const auto adjusted = opcode - kSpecialBase;
        Pc(adjusted / kLineRange);
        Line(adjusted % kLineRange + kLineBase);
        Publish();
        continue;
      }
      switch (static_cast<DebugOpcode>(opcode)) {
        case DebugOpcode::kEnd:
          scopes_.terminal_pc = position_.pc;
          scopes_.terminal_file = position_.file;
          scopes_.terminal_source_code = position_.source_code;
          return std::move(scopes_);
        case DebugOpcode::kAdvancePc:
          Pc(Take(pool_.Uleb()));
          break;
        case DebugOpcode::kAdvanceLine:
          Line(std::bit_cast<std::int32_t>(Take(pool_.SlebBits())));
          break;
        case DebugOpcode::kStart:
          Start(false);
          break;
        case DebugOpcode::kStartExtended:
          Start(true);
          break;
        case DebugOpcode::kEndLocal:
          End();
          break;
        case DebugOpcode::kRestart:
          throw DebugScopeError::kRestartUnsupported;
        case DebugOpcode::kPrologue:
        case DebugOpcode::kEpilogue:
          break;
        case DebugOpcode::kFile:
          position_.file = Reference(true);
          break;
        case DebugOpcode::kSource:
          position_.source_code = Reference(true);
          break;
        case DebugOpcode::kColumn:
          position_.column = Take(pool_.Uleb());
          Publish();
          break;
      }
    }
  }
  EntityOffset Position() const { return {program_.Position()}; }

 private:
  void Publish() {
    if constexpr (mode == Projection::kLocals) return;
    // Observe only emitted rows, never intermediate SET_FILE operations.
    // Validate the entire program before the caller dereferences any name.
    if constexpr (mode == Projection::kFiles) {
      if (!position_.file || (!scopes_.positions.empty() &&
          scopes_.positions.back().file == position_.file)) return;
    }
    scopes_.positions.push_back(position_);
  }
  template <typename T>
  T Take(std::variant<T, MetadataError> value) {
    if (const auto* error = std::get_if<MetadataError>(&value))
      throw DebugScopeFailure{Position(), *error};
    return std::get<T>(value);
  }
  std::optional<EntityOffset> Reference(bool nullable) {
    const auto value = Take(pool_.Uleb());
    if (value == 0 && nullable) return std::nullopt;
    if (value < kDynamicHeaderSize || value >= file_bytes_)
      throw DebugScopeFailure{Position(), MetadataError::kReference};
    return EntityOffset{value};
  }
  std::int32_t Register() {
    return std::bit_cast<std::int32_t>(Take(program_.SlebBits()));
  }
  void Pc(std::uint32_t increment) {
    if (increment > code_bytes_ - position_.pc) throw DebugScopeError::kPcRange;
    position_.pc += increment;
  }
  void Line(std::int32_t increment) {
    constexpr std::int64_t kMissingLine = -1;
    const auto value = line_ + increment;
    if (value < kMissingLine ||
        value > std::numeric_limits<std::int32_t>::max())
      throw DebugScopeError::kLineRange;
    line_ = value;
    if (value == kMissingLine)
      position_.line.reset();
    else
      position_.line = static_cast<std::uint32_t>(value);
  }
  void Start(bool extended) {
    DebugLocal local;
    local.reg = Register();
    local.name = *Reference(false);
    local.type = *Reference(false);
    if (extended) local.signature = Reference(false);
    local.start = position_.pc;
    auto found = active_.find(local.reg);
    if (found == active_.end()) {
      found = active_.emplace(local.reg, std::nullopt).first;
    }
    if (found->second) throw DebugScopeError::kLocalState;
    const auto index = scopes_.locals.size();
    if constexpr (mode != Projection::kFiles) scopes_.locals.push_back(local);
    found->second = index;
  }
  void End() {
    const auto found = active_.find(Register());
    if (found == active_.end() || !found->second)
      throw DebugScopeError::kLocalState;
    if constexpr (mode != Projection::kFiles) scopes_.locals[*found->second].end = position_.pc;
    found->second.reset();
  }
  MetadataCursor program_;
  MetadataCursor pool_;
  std::uint32_t file_bytes_;
  std::uint32_t code_bytes_;
  DebugPosition position_;
  std::int64_t line_ = 0;
  DebugScopes scopes_;
  PhaseArena scratch_;
  std::pmr::map<std::int32_t, std::optional<std::size_t>> active_{&scratch_};
};
bool Supported(ProfileId profile) {
  switch (profile) {
    case ProfileId::kDynamic9:
    case ProfileId::kDynamic1102:
    case ProfileId::kDynamic1202:
    case ProfileId::kDynamic1206:
    case ProfileId::kDynamic1301:
    case ProfileId::kDynamic2400:
      return true;
    case ProfileId::kUnknown:
    case ProfileId::kStatic0107:
      return false;
  }
  return false;
}
template<Projection mode>
DebugScopeResult Decode(const corpus::AbcFile& file,
                                 const Header& header, const DebugInfo& debug,
                                 std::uint32_t code_bytes,
                                 std::vector<DebugPosition> retired = {}) {
  if (header.kind != AbcKind::kDynamic || !Supported(header.profile) ||
      !std::holds_alternative<DynamicLayout>(header.layout))
    return DebugScopeFailure{debug.line_program,
                             MetadataError::kUnsupportedProfile};
  if (header.file_size != file.Size() || file.CheckReadConsistency())
    return DebugScopeFailure{debug.line_program, MetadataError::kFileChanged};
  if (debug.line_program.value < kDynamicHeaderSize ||
      debug.line_program.value >= header.file_size ||
      debug.constant_pool.value < kDynamicHeaderSize ||
      debug.constant_pool.value > header.file_size ||
      debug.constant_pool_bytes > header.file_size - debug.constant_pool.value)
    return DebugScopeFailure{debug.line_program, MetadataError::kReference};
  ScopeReader<mode> reader(file, header, debug, code_bytes);
  try {
    auto scopes = reader.Read(std::move(retired));
    if (file.CheckReadConsistency())
      return DebugScopeFailure{debug.line_program, MetadataError::kFileChanged};
    return scopes;
  } catch (const DebugScopeFailure& failure) {
    return failure;
  } catch (DebugScopeError error) {
    return DebugScopeFailure{reader.Position(), error};
  } catch (const std::bad_alloc&) {
    return DebugScopeFailure{reader.Position(),
                             DebugScopeError::kResourceLimit};
  } catch (const std::length_error&) {
    return DebugScopeFailure{reader.Position(),
                             DebugScopeError::kResourceLimit};
  }
}
}  // namespace

DebugScopeResult ReadDebugScopes(const corpus::AbcFile& file, const Header& header,
                                 const DebugInfo& debug, std::uint32_t code_bytes) {
  return Decode<Projection::kFull>(file, header, debug, code_bytes);
}

DebugScopeResult detail::ReadDebugLocals(const corpus::AbcFile& file, const Header& header,
    const DebugInfo& debug, std::uint32_t code_bytes) {
  return Decode<Projection::kLocals>(file, header, debug, code_bytes);
}

DebugScopeResult ReadDebugFileChanges(const corpus::AbcFile& file, const Header& header,
                                      const DebugInfo& debug, std::uint32_t code_bytes) {
  return detail::ReadFileChanges(file, header, debug, code_bytes, {});
}

DebugScopeResult detail::ReadFileChanges(const corpus::AbcFile& file, const Header& header,
    const DebugInfo& debug, std::uint32_t code_bytes, std::vector<DebugPosition> retired) {
  return Decode<Projection::kFiles>(file, header, debug, code_bytes, std::move(retired));
}
}  // namespace abcd::abc

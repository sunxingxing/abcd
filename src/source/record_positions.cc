// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "record_positions.h"

#include <algorithm>
#include <new>
#include <stdexcept>

namespace abcd::source {
namespace {
struct InvalidPosition {};

template<class Node>
std::optional<GeneratedRange> Range(const PrintedFunction& fragment, Node node) {
  if constexpr (std::is_same_v<Node, AnchorId>) {
    const auto byte = fragment.anchors[node.value];
    if (byte == 0) return {};
    return GeneratedRange{byte, byte};
  } else if constexpr (std::is_same_v<Node, ParameterId>) {
    return fragment.parameters[node.value];
  } else if constexpr (std::is_same_v<Node, ExprId>) {
    if (fragment.expression_extents[node.value] == GeneratedExtent::kSpan)
      return fragment.expressions[node.value];
  } else if constexpr (std::is_same_v<Node, PropertyId>) {
    if (fragment.property_extents[node.value] == GeneratedExtent::kSpan)
      return fragment.properties[node.value];
  } else {
    static_assert(std::is_same_v<Node, StmtId>);
    if (fragment.statement_extents[node.value] == GeneratedExtent::kSpan)
      return fragment.statements[node.value];
  }
  return {};
}

class PositionBuilder {
 public:
  PositionBuilder(std::span<const RecordPositionOwner> owners, std::string_view source)
      : owners_(owners), source_(source) {}

  RecordPositions Build(std::span<const PrintedFunction> fragments,
      FunctionOwnerId entry, std::size_t prelude) {
    RecordPositions result;
    Visit(fragments, prelude, [&](const PrintedFunction& fragment, abc::CodeOffset pc,
        GeneratedRange range, SpanOrigin origin) {
      const GeneratedSpan span{pc, Position(range.begin), Position(range.end), origin};
      if (fragment.owner == entry) result.entry.push_back(span);
      else result.methods.push_back({fragment.method, span});
    });
    return result;
  }

 private:
  template<class Emit>
  void Visit(std::span<const PrintedFunction> fragments, std::size_t base, const Emit& emit) {
    for (const auto& fragment : fragments) {
      if (fragment.enclosing_offset > source_.size() - base) throw InvalidPosition{};
      const auto start = base + fragment.enclosing_offset;
      const auto found = std::lower_bound(owners_.begin(), owners_.end(), fragment.owner,
          [](const auto& owner, auto id) { return owner.tree->owner < id; });
      if (found != owners_.end() && found->tree->owner == fragment.owner &&
          fragment.fragment != FunctionFragment::kImplicitConstructor) {
        const auto& tree = *found->tree;
        const auto emit_range = [&](abc::CodeOffset pc, GeneratedRange range, SpanOrigin origin) {
          if (range.end < range.begin || range.end > source_.size() - start) throw InvalidPosition{};
          emit(fragment, pc, GeneratedRange{start + range.begin, start + range.end}, origin);
        };
        if (found->original) {
          const auto& original = *found->original;
          if (fragment.identity != original.identity || fragment.method != original.method ||
              fragment.value_revision != original.value_revision ||
              fragment.cfg_revision != original.cfg_revision) throw InvalidPosition{};
          const auto placement = [&](analysis::OpId operation, auto node) {
            const auto range = Range(fragment, node);
            if (!range || (range->begin == range->end && !std::is_same_v<decltype(node), AnchorId>)) return;
            if (operation.value >= original.operations.size()) throw InvalidPosition{};
            const auto origin_id = original.operations[operation.value].origin.value;
            if (origin_id >= original.origins.size()) throw InvalidPosition{};
            const auto& origin = original.origins[origin_id];
            emit_range(origin.original.value_or(origin.pc), *range, SpanOrigin::kInstruction);
          };
          for (const auto& item : tree.operations)
            std::visit([&](auto node) { placement(item.operation, node); }, item.node);
          for (const auto& item : tree.signature) placement(item.operation, item.parameter);
        }
        // Partial owners can discard their flow receipt. The actual printed
        // comment maps to the gap PC carried by the tree, even in that case.
        if (!tree.recovery_issues.empty()) {
          if (fragment.identity != tree.identity || fragment.method != tree.method ||
              fragment.value_revision != tree.value_revision || fragment.cfg_revision != tree.cfg_revision ||
              fragment.statement_extents.size() != tree.statements.size() ||
              fragment.statements.size() != tree.statements.size()) throw InvalidPosition{};
          for (std::uint32_t i = 0; i < tree.statements.size(); ++i) {
            const auto* gap = std::get_if<UnrecoveredStmt>(&tree.statements[i].statement);
            if (!gap) continue;
            if (gap->issue.value >= tree.recovery_issues.size()) throw InvalidPosition{};
            const auto pc = tree.recovery_issues[gap->issue.value].begin;
            const auto range = Range(fragment, StmtId{i});
            if (pc && range && range->begin != range->end) emit_range(*pc, *range, SpanOrigin::kRecoveryGap);
          }
        }
      }
      Visit(fragment.class_members, start, emit);
    }
  }

  GeneratedPosition Position(std::size_t byte) {
    // Positions can arrive out of order. Index line starts once, only if
    // there is a mapped span. Each original placement is visited once.
    if (lines_.empty()) {
      lines_.push_back(0);
      for (std::size_t i = 0; i < source_.size(); ++i)
        if (source_[i] == '\n') lines_.push_back(i + 1);
    }
    const auto next = std::upper_bound(lines_.begin(), lines_.end(), byte);
    const auto line = static_cast<std::size_t>(next - lines_.begin());
    const auto column = byte - *std::prev(next);
    if (line > UINT32_MAX || column > UINT32_MAX) throw InvalidPosition{};
    return {byte, static_cast<std::uint32_t>(line), static_cast<std::uint32_t>(column)};
  }

  std::span<const RecordPositionOwner> owners_;
  std::string_view source_;
  std::vector<std::size_t> lines_;
};
}  // namespace

RecordPositions BuildRecordPositions(std::span<const RecordPositionOwner> owners,
    std::span<const PrintedFunction> fragments, FunctionOwnerId entry,
    std::string_view source, std::size_t prelude) {
  if (prelude > source.size()) return {};
  try {
    return PositionBuilder(owners, source).Build(fragments, entry, prelude);
  } catch (const InvalidPosition&) {
    return {};
  } catch (const std::bad_alloc&) {
    return {};
  } catch (const std::length_error&) {
    return {};
  }
}
}  // namespace abcd::source

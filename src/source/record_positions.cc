#include "record_positions.h"

#include <algorithm>
#include <bit>
#include <new>
#include <stdexcept>

namespace abcd::source {
namespace {
struct PositionLimit {};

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
  PositionBuilder(std::span<const RecordPositionOwner> owners, std::string_view source,
      analysis::SemanticBudget budget) : owners_(owners), source_(source), left_(budget) {}

  RecordPositions Build(std::span<const PrintedFunction> fragments,
      FunctionOwnerId entry, std::size_t prelude) {
    std::size_t entry_count = 0, method_count = 0;
    Visit(fragments, prelude, [&](const PrintedFunction& fragment, auto, auto) {
      ++(fragment.owner == entry ? entry_count : method_count);
    });
    RecordPositions result;
    if (!entry_count && !method_count) return result;
    Reserve(result.entry, entry_count);
    Reserve(result.methods, method_count);
    Step(source_.size());
    Reserve(lines_, 1 + std::count(source_.begin(), source_.end(), '\n'));
    lines_.push_back(0);
    Step(source_.size());
    for (std::size_t i = 0; i < source_.size(); ++i)
      if (source_[i] == '\n') lines_.push_back(i + 1);

    Visit(fragments, prelude, [&](const PrintedFunction& fragment, abc::CodeOffset pc,
        GeneratedRange range) {
      const GeneratedSpan span{pc, Position(range.begin), Position(range.end)};
      if (fragment.owner == entry) result.entry.push_back(span);
      else result.methods.push_back({fragment.method, span});
    });
    return result;
  }

 private:
  template<class Emit>
  void Visit(std::span<const PrintedFunction> fragments, std::size_t base, const Emit& emit) {
    for (const auto& fragment : fragments) {
      Step(1 + std::bit_width(owners_.size()));
      if (fragment.enclosing_offset > source_.size() - base) throw PositionLimit{};
      const auto start = base + fragment.enclosing_offset;
      const auto found = std::lower_bound(owners_.begin(), owners_.end(), fragment.owner,
          [](const auto& owner, auto id) { return owner.tree->owner < id; });
      if (found != owners_.end() && found->tree->owner == fragment.owner &&
          found->original && fragment.fragment != FunctionFragment::kImplicitConstructor) {
        const auto& original = *found->original;
        const auto& tree = *found->tree;
        if (fragment.identity != original.identity || fragment.method != original.method ||
            fragment.value_revision != original.value_revision ||
            fragment.cfg_revision != original.cfg_revision) throw PositionLimit{};
        const auto placement = [&](analysis::OpId operation, auto node) {
          Step(1);
          const auto range = Range(fragment, node);
          if (!range || (range->begin == range->end && !std::is_same_v<decltype(node), AnchorId>)) return;
          if (range->end < range->begin || range->end > source_.size() - start)
            throw PositionLimit{};
          if (operation.value >= original.operations.size()) throw PositionLimit{};
          const auto origin_id = original.operations[operation.value].origin.value;
          if (origin_id >= original.origins.size()) throw PositionLimit{};
          const auto& origin = original.origins[origin_id];
          emit(fragment, origin.original.value_or(origin.pc),
              GeneratedRange{start + range->begin, start + range->end});
        };
        for (const auto& item : tree.operations)
          std::visit([&](auto node) { placement(item.operation, node); }, item.node);
        for (const auto& item : tree.signature) placement(item.operation, item.parameter);
      }
      Visit(fragment.class_members, start, emit);
    }
  }

  GeneratedPosition Position(std::size_t byte) {
    Step(std::bit_width(lines_.size()));
    const auto next = std::upper_bound(lines_.begin(), lines_.end(), byte);
    const auto line = static_cast<std::size_t>(next - lines_.begin());
    const auto column = byte - *std::prev(next);
    if (line > UINT32_MAX || column > UINT32_MAX) throw PositionLimit{};
    return {byte, static_cast<std::uint32_t>(line), static_cast<std::uint32_t>(column)};
  }

  void Step(std::uint64_t count) {
    if (count > left_.work) throw PositionLimit{};
    left_.work -= count;
  }
  template<class T>
  void Reserve(std::vector<T>& result, std::size_t count) {
    if (count > left_.bytes / sizeof(T)) throw PositionLimit{};
    result.reserve(count);
    if (result.capacity() > left_.bytes / sizeof(T)) throw PositionLimit{};
    left_.bytes -= result.capacity() * sizeof(T);
  }

  std::span<const RecordPositionOwner> owners_;
  std::string_view source_;
  analysis::SemanticBudget left_;
  std::vector<std::size_t> lines_;
};
}  // namespace

RecordPositions BuildRecordPositions(std::span<const RecordPositionOwner> owners,
    std::span<const PrintedFunction> fragments, FunctionOwnerId entry,
    std::string_view source, std::size_t prelude, analysis::SemanticBudget budget) {
  if (prelude > source.size()) return {};
  try {
    return PositionBuilder(owners, source, budget).Build(fragments, entry, prelude);
  } catch (const PositionLimit&) {
    return {};
  } catch (const std::bad_alloc&) {
    return {};
  } catch (const std::length_error&) {
    return {};
  }
}
}  // namespace abcd::source

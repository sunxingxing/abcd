#ifndef ABCD_SOURCE_LIVE_BINDINGS_H_
#define ABCD_SOURCE_LIVE_BINDINGS_H_

#include "flow_liveness.h"
#include "recovery_scratch.h"

#include <bit>
#include <limits>
#include <map>
#include <optional>

namespace abcd::source {
// Store binding facts in point/word order. A one-word binding universe uses
// indexed rows. Wider universes store only occupied words, so space never
// grows as the product of the number of points and bindings. A graph that
// carries value identities without a binding table also uses sparse words.
class LiveBindings {
 public:
  LiveBindings(TreeCheckBudget& budget, RecoveryScratch& memory,
               std::size_t points, std::optional<std::size_t> bindings)
      : budget_(budget), points_(points), bindings_(bindings), rows_(&memory),
        words_(WordLess{&comparisons_}, &memory) {}
  LiveBindings(const LiveBindings&) = delete;
  LiveBindings& operator=(const LiveBindings&) = delete;
  bool Insert(LiveBinding fact) {
    RequireTree(fact.point.value < points_ && (!bindings_ || fact.binding.value < *bindings_),
                TreeStructureError::kOwnership);
    const auto index = fact.binding.value / kWordBits;
    auto& bits = Bits({fact.point, index});
    const auto mask = std::uint64_t{1} << (fact.binding.value % kWordBits);
    if (bits & mask) return false;
    bits |= mask;
    ++size_;
    return true;
  }
  std::size_t Size() const { return size_; }
  template <class Visit> void ForEach(Visit visit) const {
    const auto emit = [&](Word word, std::uint64_t bits) {
      for (; bits; bits &= bits - 1) {
        const auto bit = static_cast<std::uint32_t>(std::countr_zero(bits));
        visit(LiveBinding{word.point, SymbolId{word.index * kWordBits + bit}});
      }
    };
    if (bindings_ && *bindings_ <= kWordBits) {
      for (std::size_t i = 0; i < rows_.size(); ++i) {
        budget_.Step();
        emit({FlowPoint{static_cast<std::uint32_t>(i)}, 0}, rows_[i]);
      }
    } else {
      for (const auto& [word, bits] : words_) emit(word, bits);
    }
  }
  void Publish(std::vector<LiveBinding>& output) {
    budget_.Array(output, size_);
    std::size_t i = 0;
    ForEach([&](LiveBinding fact) { output[i++] = fact; });
    Clear();
  }
  void Clear() {
    std::pmr::vector<std::uint64_t>(rows_.get_allocator()).swap(rows_);
    words_.clear();
    size_ = 0;
  }
 private:
  static constexpr std::uint32_t kWordBits = std::numeric_limits<std::uint64_t>::digits;
  struct Word { FlowPoint point; std::uint32_t index; };
  struct WordLess {
    std::uint64_t* comparisons;
    bool operator()(Word left, Word right) const {
      ++*comparisons;
      return left.point < right.point || (left.point == right.point && left.index < right.index);
    }
  };
  std::uint64_t& Bits(Word word) {
    if (bindings_ && *bindings_ <= kWordBits) {
      if (rows_.empty()) {
        budget_.Step(points_);
        rows_.resize(points_);
      }
      budget_.Step();
      return rows_[word.point.value];
    }
    comparisons_ = 0;
    auto& bits = words_.try_emplace(word, 0).first->second;
    // Charge all comparisons while polling once per balanced-tree lookup.
    budget_.Step(comparisons_);
    return bits;
  }
  TreeCheckBudget& budget_;
  std::size_t points_;
  std::optional<std::size_t> bindings_;
  std::pmr::vector<std::uint64_t> rows_;
  std::uint64_t comparisons_ = 0;
  std::pmr::map<Word, std::uint64_t, WordLess> words_;
  std::size_t size_ = 0;
};
}  // namespace abcd::source

#endif

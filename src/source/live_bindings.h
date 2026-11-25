#ifndef ABCD_SOURCE_LIVE_BINDINGS_H_
#define ABCD_SOURCE_LIVE_BINDINGS_H_

#include "flow_liveness.h"
#include "recovery_scratch.h"

#include <bit>
#include <limits>
#include <map>
#include <optional>

namespace abcd::source {
// Store binding facts in point/word order. Compact binding universes use
// indexed rows with bounded width. The sparse store covers wide or large
// domains and graphs without a binding table.
class LiveBindings {
 public:
  LiveBindings(TreeCheckBudget& budget, RecoveryScratch& memory,
               std::size_t points, std::optional<std::size_t> bindings)
      : budget_(budget), points_(points), bindings_(bindings), rows_(&memory),
        words_(WordLess{&comparisons_}, &memory), row_words_(IndexedWords(points, bindings)) {}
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
    if (!rows_.empty()) {
      for (std::size_t i = 0; i < points_; ++i) {
        budget_.Step(row_words_);
        for (std::uint32_t word = 0; word < row_words_; ++word)
          emit({FlowPoint{static_cast<std::uint32_t>(i)}, word}, rows_[i * row_words_ + word]);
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
  static constexpr std::size_t kMaxIndexedRowWords = 4;
  static constexpr std::size_t kMaxWideIndexBytes = 128 * 1024;
  static std::size_t IndexedWords(std::size_t points, std::optional<std::size_t> bindings) {
    if (!bindings) return 0;
    if (*bindings <= kWordBits) return 1;
    const auto width = *bindings / kWordBits + (*bindings % kWordBits != 0);
    if (width > kMaxIndexedRowWords || points > kMaxWideIndexBytes / sizeof(std::uint64_t) / width)
      return 0;
    return width;
  }
  struct Word { FlowPoint point; std::uint32_t index; };
  struct WordLess {
    std::uint64_t* comparisons;
    bool operator()(Word left, Word right) const {
      ++*comparisons;
      return left.point < right.point || (left.point == right.point && left.index < right.index);
    }
  };
  std::uint64_t& Bits(Word word) {
    if (row_words_ && rows_.empty()) {
      const auto available = budget_.Remaining().bytes / sizeof(std::uint64_t) / row_words_;
      if (points_ > available && row_words_ > 1) row_words_ = 0;
      else {
        const auto slots = points_ * row_words_;
        budget_.Step(slots);
        rows_.resize(slots);
      }
    }
    if (row_words_) {
      budget_.Step();
      return rows_[word.point.value * row_words_ + word.index];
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
  std::size_t row_words_;
  std::size_t size_ = 0;
};
}  // namespace abcd::source

#endif

#ifndef ABCD_SOURCE_LIVE_BINDINGS_H_
#define ABCD_SOURCE_LIVE_BINDINGS_H_

#include "flow_liveness.h"
#include "recovery_scratch.h"

#include <bit>
#include <limits>
#include <map>

namespace abcd::source {
// Store only occupied words of incoming binding facts. Dense runs within a
// point share one ordered entry, while a sparse binding universe allocates no
// empty rows. Publishing in key/bit order preserves the existing lookup API.
class LiveBindings {
 public:
  LiveBindings(TreeCheckBudget& budget, RecoveryScratch& memory)
      : budget_(budget), words_(WordLess{&comparisons_}, &memory) {}
  LiveBindings(const LiveBindings&) = delete;
  LiveBindings& operator=(const LiveBindings&) = delete;
  bool Insert(LiveBinding fact) {
    const Word word{fact.point, fact.binding.value / kWordBits};
    comparisons_ = 0;
    auto& bits = words_.try_emplace(word, 0).first->second;
    // Charge actual comparisons and poll once per logarithmic lookup.
    budget_.Step(comparisons_);
    const auto mask = std::uint64_t{1} << (fact.binding.value % kWordBits);
    if (bits & mask) return false;
    bits |= mask;
    ++size_;
    return true;
  }
  void Publish(std::vector<LiveBinding>& output) {
    budget_.Array(output, size_);
    std::size_t i = 0;
    for (const auto& [word, bits] : words_) {
      for (auto remaining = bits; remaining; remaining &= remaining - 1) {
        const auto bit = static_cast<std::uint32_t>(std::countr_zero(remaining));
        output[i++] = {word.point, SymbolId{word.index * kWordBits + bit}};
      }
    }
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
  TreeCheckBudget& budget_;
  std::uint64_t comparisons_ = 0;
  std::pmr::map<Word, std::uint64_t, WordLess> words_;
  std::size_t size_ = 0;
};
}  // namespace abcd::source

#endif

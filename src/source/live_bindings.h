// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_LIVE_BINDINGS_H_
#define ABCD_SOURCE_LIVE_BINDINGS_H_

#include "abcd/analysis/detail/idf_scratch.h"
#include "flow_liveness.h"
#include "recovery_scratch.h"

#include <bit>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>

namespace abcd::source {
// Store binding facts in point/word order. Compact binding universes use
// indexed rows with bounded width. The sparse store covers wide or large
// domains and graphs without a binding table.
class LiveBindings {
 public:
  LiveBindings(TreeCheckBudget& budget,
               std::size_t points, std::optional<std::size_t> bindings)
      : budget_(budget), points_(points), bindings_(bindings), row_words_(IndexedWords(points, bindings)),
        wide_words_(row_words_ ? 0 : WideWords(points, bindings)) {}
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
    if (!slabs_.empty()) {
      for (std::size_t slab = 0; slab < slabs_.size(); ++slab)
        VisitSlab(slab, visit);
    } else if (!rows_.empty()) {
      for (std::size_t i = 0; i < points_; ++i) {
        budget_.Step(row_words_);
        for (std::uint32_t word = 0; word < row_words_; ++word)
          Emit({FlowPoint{static_cast<std::uint32_t>(i)}, word}, rows_[i * row_words_ + word], visit);
      }
    } else if (words_) {
      for (const auto& [word, bits] : *words_) Emit(word, bits, visit);
    }
  }
  void Publish(std::vector<LiveBinding>& output) {
    if (slabs_.empty()) {
      budget_.Array(output, size_);
      std::size_t i = 0;
      ForEach([&](LiveBinding fact) { output[i++] = fact; });
    } else {
      // Populate the output in order and release each consumed slab. Reserve
      // only capacity here so an untouched output page stays uncommitted.
      budget_.Admit(size_, sizeof(LiveBinding));
      budget_.Step(size_);
      output.clear();
      output.reserve(size_);
      budget_.Admit(output.capacity() - size_, sizeof(LiveBinding));
      PublishSlabs([&](LiveBinding fact) { output.push_back(fact); });
    }
    Clear();
  }
  void Publish(LiveBindingFacts& output) {
    output.Prepare(size_, points_, bindings_, budget_);
    auto append = [&](LiveBinding fact) { output.push_back(fact); };
    if (slabs_.empty()) ForEach(append);
    else PublishSlabs(append);
    Clear();
  }
  void Clear() {
    std::vector<std::uint64_t>{}.swap(rows_);
    slabs_.clear();
    ClearWords();
    size_ = 0;
  }
 private:
  static constexpr std::uint32_t kWordBits = std::numeric_limits<std::uint64_t>::digits;
  static constexpr std::size_t kPointsPerSlab = 256;
  static constexpr std::size_t kMaxIndexedRowWords = 4;
  static constexpr std::size_t kMaxWideIndexBytes = 128 * 1024;
  static std::size_t IndexedWords(std::size_t points, std::optional<std::size_t> bindings) {
    if (!bindings) return 0;
    if (*bindings <= kWordBits) return 1;
    const auto width = WordWidth(*bindings);
    if (width > kMaxIndexedRowWords || points > kMaxWideIndexBytes / sizeof(std::uint64_t) / width)
      return 0;
    return width;
  }
  struct Word { FlowPoint point; std::uint32_t index; };
  struct WordLess {
    bool operator()(Word left, Word right) const {
      return left.point < right.point || (left.point == right.point && left.index < right.index);
    }
  };
  using SparseWords = std::pmr::map<Word, std::uint64_t, WordLess>;
  struct Slab {
    analysis::detail::IdfScratch pages{std::numeric_limits<std::size_t>::max()};
    std::pmr::monotonic_buffer_resource storage{&pages};
    std::optional<SparseWords> sparse;
    std::vector<std::uint64_t> dense;
  };
  static std::size_t WordWidth(std::size_t bindings) {
    return bindings / kWordBits + (bindings % kWordBits != 0);
  }
  static std::size_t WideWords(std::size_t points, std::optional<std::size_t> bindings) {
    if (!bindings || !*bindings || !points) return 0;
    const auto width = WordWidth(*bindings);
    return points <= std::vector<std::uint64_t>{}.max_size() / width ? width : 0;
  }
  template <class Visit> static void Emit(Word word, std::uint64_t bits, Visit& visit) {
    for (; bits; bits &= bits - 1) {
      const auto bit = static_cast<std::uint32_t>(std::countr_zero(bits));
      visit(LiveBinding{word.point, SymbolId{word.index * kWordBits + bit}});
    }
  }
  template <class Visit> void VisitSlab(std::size_t slab, Visit& visit) const {
    const auto* data = slabs_[slab].get();
    if (!data) return;
    if (data->dense.empty()) {
      if (data->sparse) for (const auto& [word, bits] : *data->sparse) Emit(word, bits, visit);
      return;
    }
    const auto first = slab * kPointsPerSlab;
    const auto count = SlabSize(slab);
    for (std::size_t i = 0; i < count; ++i) {
      budget_.Step(wide_words_);
      for (std::uint32_t word = 0; word < wide_words_; ++word)
        Emit({FlowPoint{static_cast<std::uint32_t>(first + i)}, word},
            data->dense[i * wide_words_ + word], visit);
    }
  }
  template <class Visit> void PublishSlabs(Visit visit) {
    for (std::size_t slab = 0; slab < slabs_.size(); ++slab) {
      VisitSlab(slab, visit);
      slabs_[slab].reset();
    }
  }
  std::size_t SlabSize(std::size_t slab) const {
    return std::min(kPointsPerSlab, points_ - slab * kPointsPerSlab);
  }
  std::uint64_t& WideBits(Word word) {
    if (slabs_.empty()) slabs_.resize((points_ - 1) / kPointsPerSlab + 1);
    const auto slab_id = word.point.value / kPointsPerSlab;
    auto& slab = slabs_[slab_id];
    if (!slab) slab = std::make_unique<Slab>();
    const auto offset = [&](Word key) {
      return (key.point.value % kPointsPerSlab) * wide_words_ + key.index;
    };
    if (!slab->dense.empty()) return slab->dense[offset(word)];
    if (!slab->sparse) slab->sparse.emplace(&slab->storage);
    const auto [entry, inserted] = slab->sparse->try_emplace(word, 0);
    const auto dense_words = SlabSize(slab_id) * wide_words_;
    // Replace sparse storage only for this range. A promotion never holds
    // both sparse and dense storage for the entire method at once.
    if (!inserted || slab->pages.Live() < dense_words * sizeof(std::uint64_t))
      return entry->second;
    slab->dense.resize(dense_words);
    for (const auto& [key, bits] : *slab->sparse) {
      budget_.Step();
      slab->dense[offset(key)] = bits;
    }
    slab->sparse.reset();
    slab->storage.release();
    return slab->dense[offset(word)];
  }
  void ClearWords() {
    // An empty map may still own an allocator-backed sentinel (MSVC).
    // Destroy the map before releasing the arena it borrows.
    words_.reset();
    word_storage_.release();
  }
  std::uint64_t& Bits(Word word) {
    if (row_words_ && rows_.empty()) {
      // IndexedWords bounds wide rows independently of earlier analyses.
      rows_.resize(points_ * row_words_);
    }
    if (row_words_) {
      budget_.Step();
      return rows_[word.point.value * row_words_ + word.index];
    }
    budget_.Step();
    if (wide_words_) return WideBits(word);
    if (!words_) words_.emplace(&word_storage_);
    return words_->try_emplace(word, 0).first->second;
  }
  TreeCheckBudget& budget_;
  std::size_t points_;
  std::optional<std::size_t> bindings_;
  std::vector<std::uint64_t> rows_;
  std::vector<std::unique_ptr<Slab>> slabs_;
  // Open binding domains have no finite bitmap width.
  std::pmr::monotonic_buffer_resource word_storage_;
  std::optional<SparseWords> words_;
  std::size_t row_words_;
  std::size_t wide_words_;
  std::size_t size_ = 0;
};
}  // namespace abcd::source

#endif

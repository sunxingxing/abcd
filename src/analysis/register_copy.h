#ifndef ABCD_ANALYSIS_REGISTER_COPY_H_
#define ABCD_ANALYSIS_REGISTER_COPY_H_

#include <bit>
#include <memory_resource>
#include <span>
#include <vector>

#include "abcd/analysis/semantic_ir.h"
#include "idf_scratch.h"

namespace abcd::analysis::detail {
inline bool RegisterTransport(const SemanticOperation& operation) {
  const auto* copy = std::get_if<ScalarAssignment>(&operation);
  if (!copy || copy->completion != CompletionEffect::kNormal) return false;
  const auto* value = std::get_if<ScalarValue>(&copy->expression);
  return value && (std::holds_alternative<Accumulator>(*value) ||
                   std::holds_alternative<abc::RegisterId>(*value));
}

// Follow only SSA identity edges. All roots of a reachable copy/phi region
// must be the invocation accumulator. No caller value or VM kind is assumed.
// The verified SSA anchors cycles with at least one incoming definition.
// A successful query memoizes its whole region. A failed query rejects the
// input check, and the caller discards this cache with that check.
class EntryAccumulatorOrigin {
 public:
  explicit EntryAccumulatorOrigin(std::size_t bytes) : scratch_(bytes) {}

  template<class Ssa, class CopyInput, class Charge>
  bool Prove(SsaValueId input, const Ssa& ssa, CopyInput copy_input, Charge charge) {
    const auto values = ssa.Values();
    if (std::holds_alternative<MethodEntry>(values[input.value].origin))
      return std::holds_alternative<Accumulator>(values[input.value].slot);
    const auto lookup_work = std::bit_width(ssa.AllReads().size()) + 1;
    std::optional<SsaValueId> first_copy;
    if (marks_.empty()) {
      // The common negative case is a direct load or effect result. It needs
      // no worklist or per-value memoization.
      if (const auto* producer = std::get_if<InstructionValue>(&values[input.value].origin)) {
        charge(lookup_work);
        first_copy = copy_input(producer->instruction);
        if (!first_copy) return false;
      }
      charge(values.size());
      marks_.resize(values.size());
    }
    if (marks_[input.value] == Mark::kProved) return true;
    pending_.clear();
    bool rooted = false;
    const auto visit = [&](SsaValueId id) {
      charge(1);
      auto& mark = marks_[id.value];
      if (mark == Mark::kProved) rooted = true;
      if (mark != Mark::kUnseen) return;
      mark = Mark::kPending;
      pending_.push_back(id);
    };
    visit(input);
    const auto phi_work = std::bit_width(ssa.AllInputs().size()) + 1;
    for (std::size_t i = 0; i < pending_.size(); ++i) {
      const auto id = pending_[i];
      const auto& value = values[id.value];
      if (std::holds_alternative<MethodEntry>(value.origin)) {
        if (!std::holds_alternative<Accumulator>(value.slot)) return false;
        rooted = true;
      } else if (const auto* producer = std::get_if<InstructionValue>(&value.origin)) {
        auto source = first_copy && id == input ? first_copy : std::nullopt;
        if (!source) {
          charge(lookup_work);
          source = copy_input(producer->instruction);
        }
        if (!source) return false;
        visit(*source);
      } else {
        charge(phi_work);
        const auto sources = ssa.Inputs(id);
        if (sources.empty()) return false;
        for (const auto& source : sources) visit(source.value);
      }
    }
    if (!rooted) return false;
    charge(pending_.size());
    for (const auto id : pending_) marks_[id.value] = Mark::kProved;
    return true;
  }
 private:
  enum class Mark : std::uint8_t { kUnseen, kPending, kProved };
  IdfScratch scratch_;
  std::pmr::vector<Mark> marks_{&scratch_};
  std::pmr::vector<SsaValueId> pending_{&scratch_};
};
}  // namespace abcd::analysis::detail
#endif  // ABCD_ANALYSIS_REGISTER_COPY_H_

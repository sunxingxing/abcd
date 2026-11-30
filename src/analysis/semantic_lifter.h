#ifndef ABCD_ANALYSIS_SEMANTIC_LIFTER_H_
#define ABCD_ANALYSIS_SEMANTIC_LIFTER_H_

#include "abcd/analysis/semantic_ir.h"

namespace abcd::analysis::detail {
// One borrowed, monotone cursor for ordinary and exception CFG construction.
// Await/yield certificates come from a normalized owner, not opcode spelling.
// Call Complete after the last instruction; an unused certificate is invalid.
class SemanticLifter {
 public:
  SemanticLifter(abc::ProfileId profile, std::uint64_t frame_size,
                 std::span<const AwaitSite> awaits,
                 const abc::FrameLayout* frame = nullptr,
                 std::span<const YieldSite> yields = {},
                 std::span<const PatternSite> patterns = {},
                 PrivateNameUse private_names = PrivateNameUse::kRejectUnproved,
                 std::span<const PrivateFieldSite> private_fields = {})
      : profile_(profile), frame_size_(frame_size), awaits_(awaits), frame_(frame), yields_(yields),
        patterns_(patterns), private_names_(private_names), private_fields_(private_fields) {}
  InstructionLift Lift(const abc::BodyInstruction& site);
  bool Complete() const {
    return next_await_ == awaits_.size() && next_mode_ == awaits_.size() &&
        next_yield_ == yields_.size() && next_yield_mode_ == yields_.size() &&
        next_pattern_ == patterns_.size() && private_fields_.empty();
  }
  std::optional<abc::CodeOffset> UnusedPrivateField() const {
    return private_fields_.empty() ? std::nullopt : std::optional{private_fields_.front().pc};
  }

 private:
  abc::ProfileId profile_;
  std::uint64_t frame_size_;
  std::span<const AwaitSite> awaits_;
  const abc::FrameLayout* frame_;
  std::size_t next_await_ = 0;
  std::size_t next_mode_ = 0;
  std::span<const YieldSite> yields_;
  std::size_t next_yield_ = 0, next_yield_mode_ = 0;
  std::span<const PatternSite> patterns_;
  std::size_t next_pattern_ = 0;
  PrivateNameUse private_names_;
  std::span<const PrivateFieldSite> private_fields_;
};
}  // namespace abcd::analysis::detail
#endif

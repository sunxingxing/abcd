#ifndef ABCD_SOURCE_REGISTER_COPY_FACTS_H_
#define ABCD_SOURCE_REGISTER_COPY_FACTS_H_

#include "abcd/abc/method_body.h"

namespace abcd::source {
// A selected scalar copy is redundant when its locations hold the same VM
// value on every incoming normal, resume and exception path. An empty result
// supplies no evidence. The unchanged decoded body remains caller-owned.
[[nodiscard]] std::vector<std::uint8_t> ProveRedundantRegisterCopies(
    const abc::MethodBody&, abc::ProfileId, std::uint32_t registers,
    std::span<const std::uint8_t> selected, std::size_t bytes);
}  // namespace abcd::source

#endif  // ABCD_SOURCE_REGISTER_COPY_FACTS_H_

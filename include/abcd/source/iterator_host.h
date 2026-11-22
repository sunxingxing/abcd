#ifndef ABCD_SOURCE_ITERATOR_HOST_H_
#define ABCD_SOURCE_ITERATOR_HOST_H_

#include <cstdint>
#include <string_view>

namespace abcd::source {
enum class IteratorHostOperation : std::uint8_t { kAcquire, kCheckObject };

// Immutable lexical bindings in the original ABC realm. Each binding must
// supply the corresponding pinned OpenHarmony-v7.0-Release instruction,
// including its abrupt completion. Empty names mean capability unavailable.
// Acquire gets the intrinsic @@iterator property once, returns it unchanged
// when non-callable and otherwise calls it with the original receiver.
// CheckObject performs throw.ifnotobject, including the pinned TypeError.
struct HostIteratorBindings {
  std::u16string_view acquire;
  std::u16string_view check_object;
};
}  // namespace abcd::source
#endif

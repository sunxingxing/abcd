#include "record_pipeline.h"

#include <system_error>

namespace abcd::tools {
namespace {
// Darwin's default secondary thread stack is smaller than the main stack.
// Nested class recovery checks real stack headroom. Give all record workers
// the same 8 MiB stack size used by the normal CLI main thread on this target.
constexpr std::size_t kRecordStackBytes = 8 * 1024 * 1024;

void Check(int error) {
  if (error) throw std::system_error(error, std::generic_category());
}
}  // namespace

RecordThreads::RecordThreads(std::function<void()> work) : work_(std::move(work)) {}

void* RecordThreads::Run(void* state) noexcept {
  static_cast<RecordThreads*>(state)->work_();
  return nullptr;
}

void RecordThreads::Start(unsigned count) {
  threads_.reserve(count);
  pthread_attr_t attributes;
  Check(pthread_attr_init(&attributes));
  try {
    Check(pthread_attr_setstacksize(&attributes, kRecordStackBytes));
    for (unsigned i = 0; i < count; ++i) {
      pthread_t thread;
      Check(pthread_create(&thread, &attributes, Run, this));
      threads_.push_back(thread);
    }
  } catch (...) {
    pthread_attr_destroy(&attributes);
    throw;
  }
  pthread_attr_destroy(&attributes);
}

RecordThreads::~RecordThreads() {
  for (const auto thread : threads_) {
    if (pthread_join(thread, nullptr)) std::terminate();
  }
}

}  // namespace abcd::tools

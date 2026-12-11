// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "record_pipeline.h"

#if defined(_WIN32)
#include <process.h>
#include <windows.h>
#include <cerrno>
#endif
#include <system_error>

namespace abcd::tools {
namespace {
// Darwin's default secondary thread stack is smaller than the main stack.
// Nested class recovery checks real stack headroom. Use an 8 MiB reserve
// across hosts. Creating a worker does not commit its full stack.
constexpr std::size_t kRecordStackBytes = 8 * 1024 * 1024;

void Check(int error) {
  if (error) throw std::system_error(error, std::generic_category());
}
}  // namespace

RecordThreads::RecordThreads(std::function<void()> work) : work_(std::move(work)) {}

#if defined(_WIN32)
unsigned __stdcall RecordThreads::Run(void* state) noexcept {
  static_cast<RecordThreads*>(state)->work_();
  return 0;
}

void RecordThreads::Start(unsigned count) {
  threads_.reserve(count);
  for (unsigned i = 0; i < count; ++i) {
    const auto thread = _beginthreadex(nullptr, static_cast<unsigned>(kRecordStackBytes),
        Run, this, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!thread) throw std::system_error(errno, std::generic_category());
    threads_.push_back(reinterpret_cast<HANDLE>(thread));
  }
}

RecordThreads::~RecordThreads() {
  for (const auto thread : threads_) {
    if (WaitForSingleObject(thread, INFINITE) != WAIT_OBJECT_0 || !CloseHandle(thread))
      std::terminate();
  }
}
#else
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
#endif

}  // namespace abcd::tools

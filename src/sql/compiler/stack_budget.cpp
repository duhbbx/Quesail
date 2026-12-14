#include "stack_budget.hpp"
#include <cstddef>
#include <cstdint>
#if defined(__APPLE__) || (defined(__linux__) && defined(_GNU_SOURCE))
#include <pthread.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace quesail::sql::compiler::detail {
namespace {
std::uintptr_t stackFloor() {
#if defined(__APPLE__)
  const auto thread = pthread_self();
  return reinterpret_cast<std::uintptr_t>(pthread_get_stackaddr_np(thread)) -
         pthread_get_stacksize_np(thread);
#elif defined(__linux__) && defined(_GNU_SOURCE)
  pthread_attr_t attributes;
  if (pthread_getattr_np(pthread_self(), &attributes) == 0) {
    void *base = nullptr;
    std::size_t size = 0;
    const int status = pthread_attr_getstack(&attributes, &base, &size);
    pthread_attr_destroy(&attributes);
    if (status == 0) return reinterpret_cast<std::uintptr_t>(base);
  }
#elif defined(_WIN32)
  MEMORY_BASIC_INFORMATION info{};
  if (VirtualQuery(&info, &info, sizeof(info)))
    return reinterpret_cast<std::uintptr_t>(info.AllocationBase);
#endif
  return 0;
}
} // namespace

bool lowCompilerStack() noexcept {
  static thread_local const auto floor = stackFloor();
#if defined(__clang__) || defined(__GNUC__)
  const auto here = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
#else
  char marker;
  const auto here = reinterpret_cast<std::uintptr_t>(&marker);
#endif
  // Keep headroom for a set operand or lowering frame and the diagnostic
  // unwind. On unsupported platforms the configured nesting limit applies.
  constexpr auto reserve = 256 * 1024;
  return floor && here >= floor && here - floor < reserve;
}
} // namespace quesail::sql::compiler::detail

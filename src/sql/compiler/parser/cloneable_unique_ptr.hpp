// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <memory>

namespace quesail::sql::compiler {

template <class T>
struct CloneableUniquePtr {
  std::unique_ptr<T> ptr;
  CloneableUniquePtr() = default;
  CloneableUniquePtr(std::unique_ptr<T> p) : ptr(std::move(p)) {}
  CloneableUniquePtr(const CloneableUniquePtr &o)
      : ptr(o.ptr ? std::make_unique<T>(*o.ptr) : nullptr) {}
  CloneableUniquePtr &operator=(const CloneableUniquePtr &o) {
    if (this != &o) ptr = o.ptr ? std::make_unique<T>(*o.ptr) : nullptr;
    return *this;
  }
  CloneableUniquePtr(CloneableUniquePtr &&) noexcept = default;
  CloneableUniquePtr &operator=(CloneableUniquePtr &&) noexcept = default;
  T *get() const noexcept { return ptr.get(); }
  T &operator*() const noexcept { return *ptr; }
  T *operator->() const noexcept { return ptr.get(); }
  explicit operator bool() const noexcept { return static_cast<bool>(ptr); }
  void reset(T *p = nullptr) noexcept { ptr.reset(p); }
};

} // namespace quesail::sql::compiler

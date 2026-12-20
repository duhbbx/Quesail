// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace quesail::sql::compiler {

// Deep-copying smart box for cold IR side-table payloads (sizeof == 8).
template <class T>
class CopyableBox {
public:
  CopyableBox() noexcept = default;
  explicit CopyableBox(std::unique_ptr<T> ptr) noexcept : ptr_(std::move(ptr)) {}
  explicit CopyableBox(const T &value) : ptr_(std::make_unique<T>(value)) {}
  explicit CopyableBox(T &&value) : ptr_(std::make_unique<T>(std::move(value))) {}
  CopyableBox(const CopyableBox &other)
      : ptr_(other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr) {}
  CopyableBox &operator=(const CopyableBox &other) {
    if (this == &other) return *this;
    if (!other.ptr_) {
      ptr_.reset();
    } else if (ptr_) {
      *ptr_ = *other.ptr_;
    } else {
      ptr_ = std::make_unique<T>(*other.ptr_);
    }
    return *this;
  }
  CopyableBox(CopyableBox &&) noexcept = default;
  CopyableBox &operator=(CopyableBox &&) noexcept = default;
  ~CopyableBox() = default;

  explicit operator bool() const noexcept { return ptr_ != nullptr; }
  T *get() noexcept { return ptr_.get(); }
  const T *get() const noexcept { return ptr_.get(); }
  T &operator*() noexcept { return *ptr_; }
  const T &operator*() const noexcept { return *ptr_; }
  T *operator->() noexcept { return ptr_.get(); }
  const T *operator->() const noexcept { return ptr_.get(); }

  T &ensure() {
    if (!ptr_) ptr_ = std::make_unique<T>();
    return *ptr_;
  }
  void reset() noexcept { ptr_.reset(); }
  void swap(CopyableBox &other) noexcept { ptr_.swap(other.ptr_); }

  bool operator==(const CopyableBox &other) const {
    if (!ptr_ && !other.ptr_) return true;
    if (!ptr_ || !other.ptr_) return false;
    return *ptr_ == *other.ptr_;
  }
  bool operator!=(const CopyableBox &other) const { return !(*this == other); }

private:
  std::unique_ptr<T> ptr_;
};

// Heap-backed optional preserving std::optional value semantics with sizeof == 8.
template <class T>
class IndirectOptional {
public:
  using value_type = T;

  IndirectOptional() noexcept = default;
  IndirectOptional(std::nullopt_t) noexcept {}
  IndirectOptional(const IndirectOptional &other)
      : ptr_(other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr) {}
  IndirectOptional &operator=(const IndirectOptional &other) {
    if (this == &other) return *this;
    if (!other.ptr_) {
      ptr_.reset();
    } else if (ptr_) {
      *ptr_ = *other.ptr_;
    } else {
      ptr_ = std::make_unique<T>(*other.ptr_);
    }
    return *this;
  }
  IndirectOptional(IndirectOptional &&) noexcept = default;
  IndirectOptional &operator=(IndirectOptional &&) noexcept = default;
  ~IndirectOptional() = default;

  IndirectOptional(const T &value) : ptr_(std::make_unique<T>(value)) {}
  IndirectOptional(T &&value) : ptr_(std::make_unique<T>(std::move(value))) {}

  template <class... Args, std::enable_if_t<std::is_constructible_v<T, Args...>, int> = 0>
  explicit IndirectOptional(std::in_place_t, Args &&...args)
      : ptr_(std::make_unique<T>(std::forward<Args>(args)...)) {}

  template <class U,
            std::enable_if_t<!std::is_same_v<std::decay_t<U>, IndirectOptional> &&
                             !std::is_same_v<std::decay_t<U>, std::nullopt_t> &&
                             !std::is_same_v<std::decay_t<U>, std::in_place_t> &&
                             !std::is_same_v<std::decay_t<U>, T> &&
                             !std::is_same_v<std::decay_t<U>, std::optional<T>> &&
                             std::is_constructible_v<T, U &&>, int> = 0>
  IndirectOptional(U &&value) : ptr_(std::make_unique<T>(std::forward<U>(value))) {}

  IndirectOptional(const std::optional<T> &other)
      : ptr_(other ? std::make_unique<T>(*other) : nullptr) {}
  IndirectOptional(std::optional<T> &&other)
      : ptr_(other ? std::make_unique<T>(std::move(*other)) : nullptr) {}

  IndirectOptional &operator=(std::nullopt_t) noexcept {
    ptr_.reset();
    return *this;
  }
  IndirectOptional &operator=(const T &value) {
    if (ptr_) *ptr_ = value;
    else ptr_ = std::make_unique<T>(value);
    return *this;
  }
  IndirectOptional &operator=(T &&value) {
    if (ptr_) *ptr_ = std::move(value);
    else ptr_ = std::make_unique<T>(std::move(value));
    return *this;
  }
  IndirectOptional &operator=(const std::optional<T> &other) {
    if (!other) ptr_.reset();
    else if (ptr_) *ptr_ = *other;
    else ptr_ = std::make_unique<T>(*other);
    return *this;
  }
  IndirectOptional &operator=(std::optional<T> &&other) {
    if (!other) ptr_.reset();
    else if (ptr_) *ptr_ = std::move(*other);
    else ptr_ = std::make_unique<T>(std::move(*other));
    return *this;
  }

  bool has_value() const noexcept { return ptr_ != nullptr; }
  explicit operator bool() const noexcept { return ptr_ != nullptr; }

  const T *operator->() const noexcept { return ptr_.get(); }
  T *operator->() noexcept { return ptr_.get(); }
  const T &operator*() const & noexcept { return *ptr_; }
  T &operator*() & noexcept { return *ptr_; }
  const T &&operator*() const && noexcept { return std::move(*ptr_); }
  T &&operator*() && noexcept { return std::move(*ptr_); }

  const T &value() const & {
    if (!ptr_) throw std::bad_optional_access{};
    return *ptr_;
  }
  T &value() & {
    if (!ptr_) throw std::bad_optional_access{};
    return *ptr_;
  }
  T &&value() && {
    if (!ptr_) throw std::bad_optional_access{};
    return std::move(*ptr_);
  }

  template <class U>
  T value_or(U &&fallback) const & {
    return ptr_ ? *ptr_ : static_cast<T>(std::forward<U>(fallback));
  }
  template <class U>
  T value_or(U &&fallback) && {
    return ptr_ ? std::move(*ptr_) : static_cast<T>(std::forward<U>(fallback));
  }

  void reset() noexcept { ptr_.reset(); }

  template <class... Args>
  T &emplace(Args &&...args) {
    ptr_ = std::make_unique<T>(std::forward<Args>(args)...);
    return *ptr_;
  }

  void swap(IndirectOptional &other) noexcept { ptr_.swap(other.ptr_); }

private:
  std::unique_ptr<T> ptr_;
};

template <class T>
bool operator==(const IndirectOptional<T> &lhs, const IndirectOptional<T> &rhs) {
  if (!lhs.has_value() && !rhs.has_value()) return true;
  if (!lhs.has_value() || !rhs.has_value()) return false;
  return *lhs == *rhs;
}
template <class T>
bool operator!=(const IndirectOptional<T> &lhs, const IndirectOptional<T> &rhs) {
  return !(lhs == rhs);
}
template <class T>
bool operator==(const IndirectOptional<T> &opt, std::nullopt_t) noexcept {
  return !opt.has_value();
}
template <class T>
bool operator==(std::nullopt_t, const IndirectOptional<T> &opt) noexcept {
  return !opt.has_value();
}
template <class T>
bool operator!=(const IndirectOptional<T> &opt, std::nullopt_t) noexcept {
  return opt.has_value();
}
template <class T>
bool operator!=(std::nullopt_t, const IndirectOptional<T> &opt) noexcept {
  return opt.has_value();
}
template <class T>
bool operator==(const IndirectOptional<T> &opt, const T &value) {
  return opt.has_value() && *opt == value;
}
template <class T>
bool operator==(const T &value, const IndirectOptional<T> &opt) {
  return opt.has_value() && value == *opt;
}
template <class T>
bool operator!=(const IndirectOptional<T> &opt, const T &value) {
  return !(opt == value);
}
template <class T>
bool operator!=(const T &value, const IndirectOptional<T> &opt) {
  return !(value == opt);
}

} // namespace quesail::sql::compiler

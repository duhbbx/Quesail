// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "dialect_kind.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {

// FNV-1a 64-bit compile-time hash so type-erased extension tags stay ABI/DSO-safe
// across shared library boundaries without relying on std::type_info address identity.
constexpr std::uint64_t dialectExtHash(std::string_view key) noexcept {
  std::uint64_t hash = 14695981039346656037ULL;
  for (const unsigned char ch : key) {
    hash ^= ch;
    hash *= 1099511628211ULL;
  }
  return hash;
}

template <class T>
struct DialectExtTag;

#define QUESAIL_DECLARE_DIALECT_EXT(Type, KeyLiteral, OwnerDialect) \
  template <>                                                       \
  struct DialectExtTag<Type> {                                      \
    static constexpr std::string_view key = KeyLiteral;             \
    static constexpr std::uint64_t hash = dialectExtHash(key);      \
    static constexpr Dialect ownerDialect = OwnerDialect;           \
  }

struct DialectExtOps {
  std::string_view key;
  std::uint64_t hash = 0;
  Dialect ownerDialect = Dialect::Count;
  std::size_t approxBytes = 0;
  std::shared_ptr<void> (*clone)(const void *) = nullptr;
};

class DialectExtSlot {
public:
  DialectExtSlot() noexcept = default;

  template <class T, class... Args>
  static DialectExtSlot make(Args &&...args) {
    using Value = std::decay_t<T>;
    static const DialectExtOps ops{
        DialectExtTag<Value>::key,
        DialectExtTag<Value>::hash,
        DialectExtTag<Value>::ownerDialect,
        sizeof(Value),
        +[](const void *src) -> std::shared_ptr<void> {
          return std::make_shared<Value>(*static_cast<const Value *>(src));
        },
    };
    return DialectExtSlot(&ops, std::make_shared<Value>(std::forward<Args>(args)...));
  }

  std::string_view key() const noexcept { return ops_ ? ops_->key : std::string_view{}; }
  std::uint64_t hash() const noexcept { return ops_ ? ops_->hash : 0; }
  Dialect ownerDialect() const noexcept { return ops_ ? ops_->ownerDialect : Dialect::Count; }
  std::size_t approxBytes() const noexcept { return ops_ ? ops_->approxBytes : 0; }
  bool empty() const noexcept { return ops_ == nullptr || !data_; }
  const void *rawData() const noexcept { return data_.get(); }

  template <class T>
  bool is() const noexcept {
    using Value = std::decay_t<T>;
    return ops_ != nullptr && data_ != nullptr &&
           ops_->hash == DialectExtTag<Value>::hash &&
           ops_->key == DialectExtTag<Value>::key;
  }

  template <class T>
  const std::decay_t<T> *as() const noexcept {
    using Value = std::decay_t<T>;
    return is<Value>() ? static_cast<const Value *>(data_.get()) : nullptr;
  }

  template <class T>
  std::decay_t<T> *asMut() {
    using Value = std::decay_t<T>;
    if (!is<Value>()) return nullptr;
    if (data_.use_count() > 1) data_ = ops_->clone(data_.get());
    return static_cast<Value *>(data_.get());
  }

private:
  DialectExtSlot(const DialectExtOps *ops, std::shared_ptr<void> data) noexcept
      : ops_(ops), data_(std::move(data)) {}

  const DialectExtOps *ops_ = nullptr;
  std::shared_ptr<void> data_;
};

class DialectExtBag {
public:
  template <class T>
  const std::decay_t<T> *get() const noexcept {
    using Value = std::decay_t<T>;
    const DialectExtSlot *slot = findSlot(DialectExtTag<Value>::hash, DialectExtTag<Value>::key);
    return slot ? slot->as<Value>() : nullptr;
  }

  template <class T>
  std::decay_t<T> &ensure() {
    using Value = std::decay_t<T>;
    if (DialectExtSlot *slot = findSlotMut(DialectExtTag<Value>::hash, DialectExtTag<Value>::key)) {
      return *slot->asMut<Value>();
    }
    slots_.push_back(DialectExtSlot::make<Value>());
    return *slots_.back().asMut<Value>();
  }

  template <class T, class... Args>
  std::decay_t<T> &emplace(Args &&...args) {
    using Value = std::decay_t<T>;
    auto fresh = DialectExtSlot::make<Value>(std::forward<Args>(args)...);
    if (DialectExtSlot *slot = findSlotMut(DialectExtTag<Value>::hash, DialectExtTag<Value>::key)) {
      *slot = std::move(fresh);
      return *slot->asMut<Value>();
    }
    slots_.push_back(std::move(fresh));
    return *slots_.back().asMut<Value>();
  }

  template <class T>
  void set(T value) {
    emplace<std::decay_t<T>>(std::move(value));
  }

  template <class T>
  bool has() const noexcept {
    using Value = std::decay_t<T>;
    return findSlot(DialectExtTag<Value>::hash, DialectExtTag<Value>::key) != nullptr;
  }

  template <class T>
  bool erase() noexcept {
    using Value = std::decay_t<T>;
    return eraseSlot(DialectExtTag<Value>::hash, DialectExtTag<Value>::key);
  }

  bool empty() const noexcept { return slots_.empty(); }
  std::size_t size() const noexcept { return slots_.size(); }
  std::size_t approxBytes() const noexcept;
  bool hasOwnerOutside(Dialect allowed) const noexcept;
  std::vector<std::string_view> keys() const;
  const std::vector<DialectExtSlot> &slotEntries() const noexcept { return slots_; }

private:
  const DialectExtSlot *findSlot(std::uint64_t hash, std::string_view key) const noexcept;
  DialectExtSlot *findSlotMut(std::uint64_t hash, std::string_view key) noexcept;
  bool eraseSlot(std::uint64_t hash, std::string_view key) noexcept;

  std::vector<DialectExtSlot> slots_;
};

} // namespace quesail::sql::compiler

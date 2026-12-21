#include "quesail/sql/compiler/dialect_ext.hpp"

namespace quesail::sql::compiler {

const DialectExtSlot *DialectExtBag::findSlot(std::uint64_t hash, std::string_view key) const noexcept {
  for (const auto &slot : slots_) {
    if (!slot.empty() && slot.hash() == hash && slot.key() == key) return &slot;
  }
  return nullptr;
}

DialectExtSlot *DialectExtBag::findSlotMut(std::uint64_t hash, std::string_view key) noexcept {
  for (auto &slot : slots_) {
    if (!slot.empty() && slot.hash() == hash && slot.key() == key) return &slot;
  }
  return nullptr;
}

bool DialectExtBag::eraseSlot(std::uint64_t hash, std::string_view key) noexcept {
  for (std::size_t i = 0; i < slots_.size(); ++i) {
    if (!slots_[i].empty() && slots_[i].hash() == hash && slots_[i].key() == key) {
      if (i + 1 < slots_.size()) slots_[i] = std::move(slots_.back());
      slots_.pop_back();
      return true;
    }
  }
  return false;
}

std::size_t DialectExtBag::approxBytes() const noexcept {
  std::size_t bytes = 0;
  for (const auto &slot : slots_) {
    bytes += sizeof(DialectExtSlot) + slot.approxBytes();
  }
  return bytes;
}

bool DialectExtBag::hasOwnerOutside(Dialect allowed) const noexcept {
  for (const auto &slot : slots_) {
    if (!slot.empty() && slot.ownerDialect() != allowed) return true;
  }
  return false;
}

std::vector<std::string_view> DialectExtBag::keys() const {
  std::vector<std::string_view> out;
  out.reserve(slots_.size());
  for (const auto &slot : slots_) {
    if (!slot.empty()) out.push_back(slot.key());
  }
  return out;
}

} // namespace quesail::sql::compiler

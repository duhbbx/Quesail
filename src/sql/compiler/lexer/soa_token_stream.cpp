// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/soa_token_stream.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"

#include <cctype>
#include <cstring>

namespace quesail::sql::compiler {
namespace {

constexpr std::uint64_t fnv1a(std::string_view s) noexcept {
  std::uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : s) {
    h ^= static_cast<std::uint64_t>(c);
    h *= 1099511628211ULL;
  }
  return h;
}

std::string toUpperAsciiCopy(std::string_view s) {
  std::string out(s);
  for (char &c : out) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return out;
}

} // namespace

SqlStringInterner::SqlStringInterner() {
  table_.assign(64, kInvalidSymbolId);
}

void SqlStringInterner::clear() noexcept {
  arena_.clear();
  slices_.clear();
  table_.assign(64, kInvalidSymbolId);
}

void SqlStringInterner::reserve(std::size_t symbols, std::size_t bytes) {
  arena_.reserve(bytes);
  slices_.reserve(symbols);
  std::size_t cap = 64;
  while (cap < symbols * 2) cap <<= 1;
  if (cap > table_.size()) {
    table_.assign(cap, kInvalidSymbolId);
    for (std::size_t i = 0; i < slices_.size(); ++i) {
      std::size_t slot = static_cast<std::size_t>(slices_[i].hash) & (cap - 1);
      while (table_[slot] != kInvalidSymbolId) slot = (slot + 1) & (cap - 1);
      table_[slot] = static_cast<SymbolId>(i);
    }
  }
}

void SqlStringInterner::growTable() {
  const std::size_t newCap = table_.size() * 2;
  table_.assign(newCap, kInvalidSymbolId);
  const std::size_t mask = newCap - 1;
  for (std::size_t i = 0; i < slices_.size(); ++i) {
    std::size_t slot = static_cast<std::size_t>(slices_[i].hash) & mask;
    while (table_[slot] != kInvalidSymbolId) slot = (slot + 1) & mask;
    table_[slot] = static_cast<SymbolId>(i);
  }
}

SymbolId SqlStringInterner::find(std::string_view text) const noexcept {
  if (table_.empty()) return kInvalidSymbolId;
  const std::uint64_t h = fnv1a(text);
  const std::size_t mask = table_.size() - 1;
  std::size_t slot = static_cast<std::size_t>(h) & mask;
  while (table_[slot] != kInvalidSymbolId) {
    const SymbolId id = table_[slot];
    const Slice &sl = slices_[id];
    if (sl.hash == h && sl.length == text.size() &&
        std::memcmp(arena_.data() + sl.offset, text.data(), text.size()) == 0) {
      return id;
    }
    slot = (slot + 1) & mask;
  }
  return kInvalidSymbolId;
}

SymbolId SqlStringInterner::intern(std::string_view text) {
  if ((slices_.size() + 1) * 10 >= table_.size() * 7) growTable();
  const std::uint64_t h = fnv1a(text);
  const std::size_t mask = table_.size() - 1;
  std::size_t slot = static_cast<std::size_t>(h) & mask;
  while (table_[slot] != kInvalidSymbolId) {
    const SymbolId id = table_[slot];
    const Slice &sl = slices_[id];
    if (sl.hash == h && sl.length == text.size() &&
        std::memcmp(arena_.data() + sl.offset, text.data(), text.size()) == 0) {
      return id;
    }
    slot = (slot + 1) & mask;
  }
  const auto id = static_cast<SymbolId>(slices_.size());
  const auto offset = static_cast<std::uint32_t>(arena_.size());
  arena_.append(text.data(), text.size());
  slices_.push_back(Slice{offset, static_cast<std::uint32_t>(text.size()), h});
  table_[slot] = id;
  return id;
}

SymbolId SqlStringInterner::internFoldedUpper(std::string_view text) {
  bool hasLower = false;
  for (unsigned char c : text) {
    if (c >= 'a' && c <= 'z') { hasLower = true; break; }
  }
  if (!hasLower) return intern(text);
  const std::string upper = toUpperAsciiCopy(text);
  return intern(upper);
}

std::string_view SqlStringInterner::resolve(SymbolId id) const noexcept {
  if (id >= slices_.size()) return {};
  const Slice &sl = slices_[id];
  return std::string_view(arena_.data() + sl.offset, sl.length);
}

std::size_t SqlStringInterner::totalBytes() const noexcept {
  return arena_.size() + slices_.size() * sizeof(Slice) + table_.size() * sizeof(SymbolId);
}

std::size_t SoaTokenStream::byteFootprint() const noexcept {
  return kinds.size() * sizeof(std::uint8_t) +
         offsets.size() * sizeof(std::uint32_t) +
         lengths.size() * sizeof(std::uint32_t) +
         symbolIds.size() * sizeof(SymbolId) +
         foldedSymbolIds.size() * sizeof(SymbolId) +
         flags.size() * sizeof(std::uint16_t);
}

void SoaTokenStream::clear() noexcept {
  kinds.clear();
  offsets.clear();
  lengths.clear();
  symbolIds.clear();
  foldedSymbolIds.clear();
  flags.clear();
}

void SoaTokenStream::reserve(std::size_t count) {
  kinds.reserve(count);
  offsets.reserve(count);
  lengths.reserve(count);
  symbolIds.reserve(count);
  foldedSymbolIds.reserve(count);
  flags.reserve(count);
}

SoaTokenStream tokenizeToSoa(std::string_view sql,
                             Dialect dialect,
                             SqlStringInterner &interner) {
  SoaTokenStream out;
  const auto lexed = lexer_bridge::lexForClient(sql, DialectProfile{dialect});
  out.reserve(lexed.tokens.size());
  for (const auto &tok : lexed.tokens) {
    TokenKind mapped = TokenKind::Symbol;
    std::uint16_t fl = 0;
    switch (tok.kind) {
    case lexer_bridge::BridgeTokenKind::Word: mapped = TokenKind::Word; break;
    case lexer_bridge::BridgeTokenKind::Identifier: mapped = TokenKind::Identifier; fl |= SoaTokenStream::kFlagQuoted; break;
    case lexer_bridge::BridgeTokenKind::Number: mapped = TokenKind::Number; break;
    case lexer_bridge::BridgeTokenKind::String: mapped = TokenKind::String; fl |= SoaTokenStream::kFlagQuoted; break;
    case lexer_bridge::BridgeTokenKind::Comment: mapped = TokenKind::Comment; break;
    case lexer_bridge::BridgeTokenKind::Symbol: mapped = TokenKind::Symbol; break;
    }
    const std::size_t len = tok.end >= tok.begin ? tok.end - tok.begin : 0;
    const std::string_view lexeme = (tok.begin <= sql.size() && len <= sql.size() - tok.begin)
                                        ? sql.substr(tok.begin, len)
                                        : std::string_view{};
    out.kinds.push_back(static_cast<std::uint8_t>(mapped));
    out.offsets.push_back(static_cast<std::uint32_t>(tok.begin));
    out.lengths.push_back(static_cast<std::uint32_t>(len));
    out.flags.push_back(fl);
    const SymbolId sid = interner.intern(lexeme);
    out.symbolIds.push_back(sid);
    out.foldedSymbolIds.push_back((fl & SoaTokenStream::kFlagQuoted) != 0 ? sid : interner.internFoldedUpper(lexeme));
  }
  return out;
}

} // namespace quesail::sql::compiler

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/incremental_projection.hpp"

#include <algorithm>
#include <cstdint>

namespace quesail::sql::cst {
namespace {

struct ItemSlice {
  std::size_t begin = 0;
  std::size_t end = 0; // exclusive, includes trailing comma if present
};

std::vector<ItemSlice> splitTopLevelCommaItems(std::string_view text) {
  std::vector<ItemSlice> items;
  if (text.empty()) return items;
  std::size_t start = 0;
  int parenDepth = 0;
  bool inSingle = false;
  bool inDouble = false;
  bool inBacktick = false;
  bool inLineComment = false;
  bool inBlockComment = false;

  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (inLineComment) {
      if (c == '\n') inLineComment = false;
      continue;
    }
    if (inBlockComment) {
      if (c == '*' && i + 1 < text.size() && text[i + 1] == '/') { inBlockComment = false; ++i; }
      continue;
    }
    if (inSingle) {
      if (c == '\'' && i + 1 < text.size() && text[i + 1] == '\'') { ++i; continue; }
      if (c == '\'') inSingle = false;
      continue;
    }
    if (inDouble) {
      if (c == '"' && i + 1 < text.size() && text[i + 1] == '"') { ++i; continue; }
      if (c == '"') inDouble = false;
      continue;
    }
    if (inBacktick) {
      if (c == '`') inBacktick = false;
      continue;
    }
    if (c == '-' && i + 1 < text.size() && text[i + 1] == '-') { inLineComment = true; ++i; continue; }
    if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') { inBlockComment = true; ++i; continue; }
    if (c == '\'') { inSingle = true; continue; }
    if (c == '"') { inDouble = true; continue; }
    if (c == '`') { inBacktick = true; continue; }
    if (c == '(') { ++parenDepth; continue; }
    if (c == ')') { if (parenDepth > 0) --parenDepth; continue; }
    if (c == ',' && parenDepth == 0) {
      items.push_back(ItemSlice{start, i + 1});
      start = i + 1;
    }
  }
  if (start < text.size()) items.push_back(ItemSlice{start, text.size()});
  return items;
}

std::shared_ptr<const GreenNode> makeOpaqueItemNode(SyntaxKind itemKind, std::string_view itemText) {
  auto tok = std::make_shared<GreenToken>();
  tok->kind = SyntaxKind::Token;
  tok->tokenKind = compiler::TokenKind::Word;
  tok->text = std::string(itemText);
  tok->value = tok->text;
  auto node = std::make_shared<GreenNode>();
  node->kind = itemKind;
  node->children.push_back(tok);
  node->widthBytes = itemText.size();
  return node;
}

} // namespace

IncrementalListResult reparseCommaSeparatedListIncremental(
    const std::shared_ptr<const GreenNode> &oldListNode,
    std::string_view oldText,
    std::string_view newText,
    std::size_t editBegin,
    std::size_t oldEditEnd,
    std::size_t newEditEnd,
    SyntaxKind listKind,
    const std::function<std::shared_ptr<const GreenNode>(std::string_view itemText)> &reparseItem) {
  IncrementalListResult res;
  const auto newSlices = splitTopLevelCommaItems(newText);
  res.stats.totalItems = newSlices.size();

  // Build lookup of old children by exact (text) when old node matches top-level items.
  const std::size_t oldChildCount = oldListNode ? oldListNode->children.size() : 0;
  const auto oldSlices = splitTopLevelCommaItems(oldText);
  const bool canMapOld = oldListNode && oldChildCount == oldSlices.size() && oldListNode->kind == listKind;

  auto nextRoot = std::make_shared<GreenNode>();
  nextRoot->kind = listKind;
  nextRoot->children.reserve(newSlices.size());
  std::size_t totalWidth = 0;

  const std::ptrdiff_t delta = static_cast<std::ptrdiff_t>(newEditEnd) - static_cast<std::ptrdiff_t>(oldEditEnd);

  for (std::size_t i = 0; i < newSlices.size(); ++i) {
    const auto ns = newSlices[i];
    const std::string_view newItemText = newText.substr(ns.begin, ns.end - ns.begin);
    std::shared_ptr<const GreenNode> chosen;

    if (canMapOld) {
      // Untouched prefix before editBegin
      if (ns.end <= editBegin && i < oldSlices.size() &&
          oldText.substr(oldSlices[i].begin, oldSlices[i].end - oldSlices[i].begin) == newItemText) {
        if (std::holds_alternative<std::shared_ptr<const GreenNode>>(oldListNode->children[i])) {
          chosen = std::get<std::shared_ptr<const GreenNode>>(oldListNode->children[i]);
        }
      }
      // Untouched suffix shifted by delta after newEditEnd
      if (!chosen && ns.begin >= newEditEnd) {
        const std::ptrdiff_t mappedBegin = static_cast<std::ptrdiff_t>(ns.begin) - delta;
        const std::ptrdiff_t mappedEnd = static_cast<std::ptrdiff_t>(ns.end) - delta;
        if (mappedBegin >= 0 && mappedEnd >= mappedBegin && static_cast<std::size_t>(mappedEnd) <= oldText.size()) {
          const std::size_t suffixFromEnd = newSlices.size() - 1 - i;
          if (suffixFromEnd < oldSlices.size()) {
            const std::size_t oi = oldSlices.size() - 1 - suffixFromEnd;
            if (oldSlices[oi].begin == static_cast<std::size_t>(mappedBegin) &&
                oldSlices[oi].end == static_cast<std::size_t>(mappedEnd) &&
                std::holds_alternative<std::shared_ptr<const GreenNode>>(oldListNode->children[oi])) {
              chosen = std::get<std::shared_ptr<const GreenNode>>(oldListNode->children[oi]);
            }
          }
        }
      }
    }

    if (chosen) {
      ++res.stats.reusedItems;
      totalWidth += chosen->widthBytes;
      nextRoot->children.push_back(std::move(chosen));
    } else {
      ++res.stats.reparsedItems;
      auto reparsed = reparseItem ? reparseItem(newItemText) : makeOpaqueItemNode(SyntaxKind::SelectItem, newItemText);
      totalWidth += reparsed ? reparsed->widthBytes : 0;
      nextRoot->children.push_back(std::move(reparsed));
    }
  }

  nextRoot->widthBytes = totalWidth;
  res.stats.byteLossless = (nextRoot->toText() == newText);
  res.root = std::move(nextRoot);
  return res;
}

IncrementalListResult reparseSelectProjectionIncremental(
    const std::shared_ptr<const GreenNode> &oldSelectList,
    std::string_view oldListText,
    std::string_view newListText,
    std::size_t editBegin,
    std::size_t oldEditEnd,
    std::size_t newEditEnd) {
  return reparseCommaSeparatedListIncremental(
      oldSelectList, oldListText, newListText, editBegin, oldEditEnd, newEditEnd,
      SyntaxKind::SelectItemList,
      [](std::string_view item) { return makeOpaqueItemNode(SyntaxKind::SelectItem, item); });
}

IncrementalListResult reparseWithCteListIncremental(
    const std::shared_ptr<const GreenNode> &oldWithList,
    std::string_view oldListText,
    std::string_view newListText,
    std::size_t editBegin,
    std::size_t oldEditEnd,
    std::size_t newEditEnd) {
  return reparseCommaSeparatedListIncremental(
      oldWithList, oldListText, newListText, editBegin, oldEditEnd, newEditEnd,
      SyntaxKind::WithClause,
      [](std::string_view item) { return makeOpaqueItemNode(SyntaxKind::CteDefinition, item); });
}

} // namespace quesail::sql::cst

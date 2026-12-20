#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include <algorithm>

namespace quesail::sql::cst {
namespace {

using compiler::SourceRange;
using compiler::TextEdit;
using compiler::TokenKind;

bool isAsciiWhitespace(char ch) noexcept {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

bool isCommaRed(const RedNode &node) {
  return node.token && node.token->tokenKind == TokenKind::Symbol && node.token->text == ",";
}

bool coversRange(SourceRange outer, SourceRange inner) noexcept {
  return outer.begin <= inner.begin && inner.end <= outer.end;
}

bool isSameRedNode(const RedNode &a, const RedNode &b) noexcept {
  if (&a == &b) return true;
  if (a.offset != b.offset || a.kind() != b.kind()) return false;
  if (a.token && b.token) return a.token.get() == b.token.get();
  if (a.green && b.green) return a.green.get() == b.green.get();
  return false;
}

std::shared_ptr<const RedNode> findCoveringRecursive(
    const std::shared_ptr<const RedNode> &cur,
    SourceRange range,
    std::optional<SyntaxKind> requiredKind,
    std::shared_ptr<const RedNode> bestMatch) {
  if (!cur) return bestMatch;
  const SourceRange tr = cur->textRange();
  const SourceRange fr = cur->fullRange();
  if (!coversRange(fr, range)) return bestMatch;

  const bool matchesText = tr.begin < tr.end ? coversRange(tr, range) : coversRange(fr, range);
  if (matchesText && (!requiredKind.has_value() || cur->kind() == *requiredKind)) {
    bestMatch = cur;
  }

  for (const auto &child : cur->children()) {
    if (!child) continue;
    if (coversRange(child->fullRange(), range)) {
      bestMatch = findCoveringRecursive(child, range, requiredKind, std::move(bestMatch));
    }
  }
  return bestMatch;
}

std::shared_ptr<const RedNode> findExactTokenRecursive(
    const std::shared_ptr<const RedNode> &cur, SourceRange range) {
  if (!cur || !coversRange(cur->fullRange(), range)) return nullptr;
  if (cur->isToken()) {
    if (cur->kind() == SyntaxKind::EndOfFile) return nullptr;
    const SourceRange tr = cur->textRange();
    return (tr.begin == range.begin && tr.end == range.end) ? cur : nullptr;
  }
  for (const auto &child : cur->children()) {
    if (auto found = findExactTokenRecursive(child, range)) return found;
  }
  return nullptr;
}

} // namespace

CstEditor::CstEditor(compiler::Dialect dialect,
                     std::string_view source,
                     std::shared_ptr<const RedNode> root,
                     compiler::LanguageOptions options,
                     GreenNodeCache *cache)
    : dialect_(dialect),
      source_(source),
      root_(std::move(root)),
      options_(options),
      cache_(cache) {}

std::shared_ptr<const RedNode> CstEditor::findNodeCovering(
    SourceRange range, std::optional<SyntaxKind> requiredKind) const {
  if (!root_ || range.end < range.begin || range.end > source_.size()) return nullptr;
  return findCoveringRecursive(root_, range, requiredKind, nullptr);
}

std::shared_ptr<const RedNode> CstEditor::findExactToken(SourceRange range) const {
  if (!root_ || range.end <= range.begin || range.end > source_.size()) return nullptr;
  return findExactTokenRecursive(root_, range);
}

bool CstEditor::replaceRange(SourceRange range, std::string replacementSql) {
  if (range.end < range.begin || range.end > source_.size()) return false;
  edits_.push_back({range, std::move(replacementSql), edits_.size()});
  return true;
}

bool CstEditor::replaceNode(const RedNode &target, std::string replacementSql) {
  return replaceRange(target.textRange(), std::move(replacementSql));
}

bool CstEditor::replaceInnerContentPreservingEdgeTrivia(const RedNode &target,
                                                      std::string newInnerSql) {
  const SourceRange inner = target.textRange();
  if (inner.end <= inner.begin || inner.end > source_.size()) return false;
  return replaceRange(inner, std::move(newInnerSql));
}

bool CstEditor::replaceTokenText(const RedNode &tokenNode, std::string newTokenText) {
  if (!tokenNode.isToken() || tokenNode.kind() == SyntaxKind::EndOfFile) return false;
  return replaceRange(tokenNode.textRange(), std::move(newTokenText));
}

bool CstEditor::insertBefore(const RedNode &anchor,
                             std::string sqlText,
                             bool preserveLeadingTrivia) {
  const std::size_t pos =
      preserveLeadingTrivia ? anchor.textRange().begin : anchor.fullRange().begin;
  return replaceRange({pos, pos}, std::move(sqlText));
}

bool CstEditor::insertAfter(const RedNode &anchor, std::string sqlText) {
  const std::size_t pos = anchor.textRange().end;
  return replaceRange({pos, pos}, std::move(sqlText));
}

bool CstEditor::removeNode(const RedNode &target, bool trimTrailingWhitespace) {
  SourceRange r = target.textRange();
  if (r.end > source_.size() || r.end < r.begin) return false;
  if (trimTrailingWhitespace) {
    while (r.end < source_.size() && isAsciiWhitespace(source_[r.end])) {
      ++r.end;
    }
  }
  return replaceRange(r, "");
}

bool CstEditor::removeListItem(const RedNode &itemNode) {
  const SourceRange itemRange = itemNode.textRange();
  if (itemRange.end > source_.size() || itemRange.end < itemRange.begin) return false;

  const auto parent = itemNode.parentNode();
  if (!parent) return removeNode(itemNode);

  const auto kids = parent->children();
  std::optional<std::size_t> itemIdx;
  for (std::size_t i = 0; i < kids.size(); ++i) {
    if (kids[i] && isSameRedNode(*kids[i], itemNode)) {
      itemIdx = i;
      break;
    }
  }
  if (!itemIdx) return removeNode(itemNode);

  // Case 1: trailing comma follows this item -> remove item + comma + pure whitespace gap after comma.
  if (*itemIdx + 1 < kids.size() && kids[*itemIdx + 1] && isCommaRed(*kids[*itemIdx + 1])) {
    const SourceRange commaRange = kids[*itemIdx + 1]->textRange();
    std::size_t delEnd = commaRange.end;
    while (delEnd < source_.size() && isAsciiWhitespace(source_[delEnd])) {
      ++delEnd;
    }
    return replaceRange({itemRange.begin, delEnd}, "");
  }

  // Case 2: preceding comma exists -> remove comma + item while preserving any comment between them.
  if (*itemIdx > 0 && kids[*itemIdx - 1] && isCommaRed(*kids[*itemIdx - 1])) {
    const SourceRange prevComma = kids[*itemIdx - 1]->textRange();
    bool pureWhitespaceBetween = true;
    for (std::size_t p = prevComma.end; p < itemRange.begin && p < source_.size(); ++p) {
      if (!isAsciiWhitespace(source_[p])) {
        pureWhitespaceBetween = false;
        break;
      }
    }
    if (pureWhitespaceBetween) {
      return replaceRange({prevComma.begin, itemRange.end}, "");
    }
    return replaceRange(prevComma, "") && replaceRange(itemRange, "");
  }

  return removeNode(itemNode);
}

CstEditResult CstEditor::commit(bool rebuildCst) const {
  CstEditResult res;
  if (edits_.empty()) {
    res.newText = source_;
    if (rebuildCst) {
      res.newGreen = parseSqlCst(dialect_, res.newText, options_, cache_).green;
    }
    return res;
  }

  std::vector<PendingEdit> sorted = edits_;
  for (const auto &e : sorted) {
    if (e.range.end < e.range.begin || e.range.end > source_.size()) {
      res.ok = false;
      res.error = "CST edit range out of source bounds";
      return res;
    }
  }

  std::sort(sorted.begin(), sorted.end(), [](const PendingEdit &a, const PendingEdit &b) {
    if (a.range.begin != b.range.begin) return a.range.begin < b.range.begin;
    if (a.range.end != b.range.end) return a.range.end < b.range.end;
    return a.sequence < b.sequence;
  });

  std::vector<TextEdit> merged;
  merged.reserve(sorted.size());
  for (const auto &cur : sorted) {
    if (!merged.empty()) {
      TextEdit &prev = merged.back();
      if (prev.range.begin == prev.range.end && cur.range.begin == cur.range.end &&
          prev.range.begin == cur.range.begin) {
        prev.replacement += cur.replacement;
        continue;
      }
      if (prev.range.end > cur.range.begin) {
        res.ok = false;
        res.error = "Overlapping CST edits";
        return res;
      }
    }
    merged.push_back({cur.range, cur.replacement});
  }

  std::string out;
  out.reserve(source_.size());
  std::size_t cursor = 0;
  for (const auto &e : merged) {
    out.append(source_, cursor, e.range.begin - cursor);
    out.append(e.replacement);
    cursor = e.range.end;
  }
  out.append(source_, cursor, source_.size() - cursor);

  res.edits = std::move(merged);
  res.newText = std::move(out);
  if (rebuildCst) {
    res.newGreen = parseSqlCst(dialect_, res.newText, options_, cache_).green;
  }
  return res;
}

CstEditResult formatStatementRangePreservingTrivia(
    compiler::Dialect dialect,
    std::string_view source,
    compiler::SourceRange targetRange,
    const compiler::FormatStyle &style,
    const compiler::FormatOptions &formatOptions,
    GreenNodeCache *cache) {
  CstEditResult res;
  if (targetRange.begin > source.size() || targetRange.end > source.size() ||
      targetRange.end < targetRange.begin) {
    res.ok = false;
    res.error = "Format target range out of source bounds";
    return res;
  }

  GreenNodeCache localCache;
  GreenNodeCache *useCache = cache ? cache : &localCache;
  const CstParseResult cst = parseSqlCst(dialect, source, formatOptions.language, useCache);
  const auto root = cst.redRoot();
  if (!root) {
    res.ok = false;
    res.error = "Failed to parse CST root";
    return res;
  }

  std::shared_ptr<const RedNode> stmtNode;
  if (targetRange.end > targetRange.begin) {
    stmtNode = root->deepestNodeAt(targetRange.begin);
  } else if (!source.empty()) {
    const std::size_t probe = std::min(targetRange.begin, source.size() - 1);
    stmtNode = root->deepestNodeAt(probe);
  }
  while (stmtNode && stmtNode->kind() != SyntaxKind::Statement) {
    stmtNode = stmtNode->parentNode();
  }
  if (!stmtNode) {
    CstEditor editor(dialect, source, root, formatOptions.language, useCache);
    stmtNode = editor.findNodeCovering(targetRange, SyntaxKind::Statement);
  }
  if (!stmtNode) {
    res.ok = false;
    res.error = "No enclosing statement CST node found for target range";
    return res;
  }
  if (targetRange.end > targetRange.begin) {
    const SourceRange full = stmtNode->fullRange();
    if (full.begin > targetRange.begin || full.end < targetRange.end) {
      res.ok = false;
      res.error = "Target range spans multiple statements";
      return res;
    }
  }
  if (!formatOptions.bestEffortOnSyntaxError && stmtNode->green) {
    std::vector<const GreenNode *> stack{stmtNode->green.get()};
    while (!stack.empty()) {
      const GreenNode *cur = stack.back();
      stack.pop_back();
      if (cur->hasErrors || cur->kind == SyntaxKind::ErrorNode) {
        res.ok = false;
        res.error = "Enclosing statement contains syntax errors";
        return res;
      }
      for (const auto &ch : cur->children) {
        if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
          if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
            stack.push_back(sub.get());
          }
        }
      }
    }
  }

  const SourceRange inner = stmtNode->textRange();
  if (inner.end <= inner.begin || inner.end > source.size()) {
    res.ok = false;
    res.error = "Enclosing statement has empty inner text range";
    return res;
  }

  const std::string innerSql(source.substr(inner.begin, inner.end - inner.begin));
  compiler::FormatStyle adjustedStyle = style;
  adjustedStyle.finalNewline = false;
  std::string formattedSql;
  if (const auto cstFmt = formatSqlCstPreservingTrivia(dialect, innerSql, adjustedStyle,
                                                       formatOptions, useCache);
      cstFmt.ok && (formatOptions.bestEffortOnSyntaxError || cstFmt.verbatimErrorStatements == 0)) {
    formattedSql = cstFmt.sql;
  } else {
    auto formatted = compiler::formatSql(dialect, innerSql, adjustedStyle, formatOptions);
    if (!formatted.ok()) {
      res.ok = false;
      res.error = formatted.diagnostics.front().message;
      return res;
    }
    formattedSql = std::move(formatted.sql);
  }
  while (!formattedSql.empty() &&
         (formattedSql.back() == '\n' || formattedSql.back() == '\r')) {
    formattedSql.pop_back();
  }

  CstEditor editor(dialect, source, root, formatOptions.language, useCache);
  if (!editor.replaceInnerContentPreservingEdgeTrivia(*stmtNode, std::move(formattedSql))) {
    res.ok = false;
    res.error = "Failed to queue lossless statement replacement";
    return res;
  }
  return editor.commit(/*rebuildCst=*/cache != nullptr);
}

CstEditResult formatDirtyRangesPreservingTrivia(
    compiler::Dialect dialect,
    std::string_view source,
    const std::vector<compiler::SourceRange> &dirtyRanges,
    const compiler::FormatStyle &style,
    const compiler::FormatOptions &formatOptions,
    GreenNodeCache *cache) {
  CstEditResult res;
  if (dirtyRanges.empty() || source.empty()) {
    res.ok = true;
    res.newText = std::string(source);
    return res;
  }

  GreenNodeCache localCache;
  GreenNodeCache *useCache = cache ? cache : &localCache;
  const CstParseResult cst = parseSqlCst(dialect, source, formatOptions.language, useCache);
  const auto root = cst.redRoot();
  if (!root) {
    res.ok = false;
    res.error = "Failed to parse CST root";
    return res;
  }

  auto overlapsAny = [&](const SourceRange &stmtFull) {
    for (const auto &dr : dirtyRanges) {
      if (dr.end < dr.begin) continue;
      if (dr.begin == dr.end) {
        if (dr.begin >= stmtFull.begin && dr.begin <= stmtFull.end) return true;
      } else if (!(stmtFull.end <= dr.begin || stmtFull.begin >= dr.end)) {
        return true;
      }
    }
    return false;
  };

  compiler::FormatStyle adjustedStyle = style;
  adjustedStyle.finalNewline = false;
  CstEditor editor(dialect, source, root, formatOptions.language, useCache);
  bool queuedAny = false;

  for (const auto &child : root->children()) {
    if (!child || child->kind() != SyntaxKind::Statement) continue;
    if (!overlapsAny(child->fullRange())) continue;
    const SourceRange inner = child->textRange();
    if (inner.end <= inner.begin || inner.end > source.size()) continue;
    const std::string innerSql(source.substr(inner.begin, inner.end - inner.begin));
    std::string formattedSql;
    if (const auto cstFmt = formatSqlCstPreservingTrivia(
            dialect, innerSql, adjustedStyle, formatOptions, useCache);
        cstFmt.ok) {
      formattedSql = cstFmt.sql;
    } else {
      auto formatted = compiler::formatSql(dialect, innerSql, adjustedStyle, formatOptions);
      if (!formatted.ok()) {
        if (formatOptions.bestEffortOnSyntaxError) continue;
        res.ok = false;
        res.error = formatted.diagnostics.front().message;
        return res;
      }
      formattedSql = std::move(formatted.sql);
    }
    while (!formattedSql.empty() &&
           (formattedSql.back() == '\n' || formattedSql.back() == '\r')) {
      formattedSql.pop_back();
    }
    if (formattedSql != innerSql) {
      if (editor.replaceInnerContentPreservingEdgeTrivia(*child, std::move(formattedSql))) {
        queuedAny = true;
      }
    }
  }

  if (!queuedAny) {
    res.ok = true;
    res.newText = std::string(source);
    return res;
  }
  return editor.commit(/*rebuildCst=*/cache != nullptr);
}

} // namespace quesail::sql::cst

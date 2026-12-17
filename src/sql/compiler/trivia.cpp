#include "quesail/sql/compiler/trivia.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include <algorithm>
#include <string_view>

namespace quesail::sql::compiler {
namespace {

std::size_t countNewlines(std::string_view text, std::size_t from, std::size_t to) {
  if (from >= to || from >= text.size())
    return 0;
  const std::size_t end = std::min(to, text.size());
  std::size_t count = 0;
  for (std::size_t i = from; i < end; ++i) {
    if (text[i] == '\n')
      ++count;
  }
  return count;
}

} // namespace

TriviaIndex TriviaIndex::build(const SourceBuffer &source, const std::vector<Token> &tokens) {
  TriviaIndex idx;
  const std::string_view text = source.text();
  std::vector<TriviaSpan> pendingLeading;
  std::size_t prevEnd = 0;

  for (const auto &t : tokens) {
    if (t.kind == TokenKind::End)
      continue;
    if (t.kind == TokenKind::Comment) {
      TriviaSpan span;
      span.range = t.range;
      span.blockComment = t.range.begin + 1 < text.size() &&
                          text.compare(t.range.begin, 2, "/*") == 0;
      const std::size_t newlines = countNewlines(text, prevEnd, t.range.begin);
      if (!idx.anchors_.empty() && pendingLeading.empty() &&
          countNewlines(text, idx.anchors_.back().range.end, t.range.begin) == 0) {
        span.trailingOnSameLine = true;
        span.blankLinesBefore = 0;
        idx.anchors_.back().trailing.push_back(span);
      } else {
        span.blankLinesBefore = newlines > 1 ? newlines - 1 : 0;
        pendingLeading.push_back(span);
      }
      idx.comments_.push_back(span);
      if (t.range.end > prevEnd)
        prevEnd = t.range.end;
    } else {
      const bool delim = t.kind == TokenKind::Symbol &&
                         t.range.end > t.range.begin &&
                         t.range.end <= text.size() &&
                         text.compare(t.range.begin, t.range.end - t.range.begin, ";") == 0;
      idx.anchors_.push_back(AnchoredToken{t.range, delim, std::move(pendingLeading), {}});
      pendingLeading.clear();
      if (t.range.end > prevEnd)
        prevEnd = t.range.end;
    }
  }

  if (!pendingLeading.empty())
    idx.eofComments_ = std::move(pendingLeading);
  return idx;
}

TriviaAttachment TriviaIndex::triviaFor(SourceRange range) const {
  TriviaAttachment out;
  if (range.end <= range.begin || anchors_.empty())
    return out;

  auto first = std::lower_bound(
      anchors_.begin(), anchors_.end(), range.begin,
      [](const AnchoredToken &a, std::size_t pos) { return a.range.begin < pos; });
  if (first != anchors_.end() && first->range.begin < range.end)
    out.leading = first->leading;

  auto after = std::upper_bound(
      anchors_.begin(), anchors_.end(), range.end,
      [](std::size_t pos, const AnchoredToken &a) { return pos < a.range.end; });
  if (after != anchors_.begin()) {
    const auto last = std::prev(after);
    if (last->range.end > range.begin) {
      out.trailing = last->trailing;
      if (out.trailing.empty() && after != anchors_.end() && after->isDelimiter)
        out.trailing = after->trailing;
    }
  }
  return out;
}

std::vector<TriviaSpan> TriviaIndex::innerComments(SourceRange range) const {
  std::vector<TriviaSpan> out;
  if (range.end <= range.begin || comments_.empty())
    return out;
  auto it = std::lower_bound(
      comments_.begin(), comments_.end(), range.begin,
      [](const TriviaSpan &c, std::size_t pos) { return c.range.begin < pos; });
  for (; it != comments_.end() && it->range.end <= range.end; ++it)
    out.push_back(*it);
  return out;
}

TriviaIndex buildTriviaIndex(const Compilation &compilation) {
  return TriviaIndex::build(compilation.source, compilation.tokens);
}

} // namespace quesail::sql::compiler

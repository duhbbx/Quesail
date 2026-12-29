#include "cst_formatter_doc.hpp"
#include "cst_formatter_tokens.hpp"
#include <algorithm>
#include <cctype>
#include <limits>

namespace quesail::sql::cst::fmt_doc {

bool isNonSqlRoutineLanguage(std::string_view lowerLang) {
  return lowerLang == "python" || lowerLang == "plpython3u" || lowerLang == "plpythonu" ||
         lowerLang == "plpython2u" || lowerLang == "javascript" || lowerLang == "plv8" ||
         lowerLang == "c" || lowerLang == "internal" || lowerLang == "plperl" ||
         lowerLang == "plperlu" || lowerLang == "plruby" || lowerLang == "plr";
}

bool isDollarQuotedToken(std::string_view text, std::string_view &delimOut, std::string_view &bodyOut) {
  if (text.size() < 4 || text.front() != '$') return false;
  const std::size_t second = text.find('$', 1);
  if (second == std::string_view::npos || second + 1 >= text.size()) return false;
  const std::string_view delim = text.substr(0, second + 1);
  if (delim.size() * 2 > text.size()) return false;
  if (text.substr(text.size() - delim.size()) != delim) return false;
  for (std::size_t i = 1; i < second; ++i) {
    const unsigned char c = static_cast<unsigned char>(delim[i]);
    if (!std::isalnum(c) && c != '_') return false;
  }
  delimOut = delim;
  bodyOut = text.substr(delim.size(), text.size() - delim.size() * 2);
  return true;
}

bool containsErrorNodeOrFlag(const GreenNode &node) {
  if (node.hasErrors || node.kind == SyntaxKind::ErrorNode) {
    return true;
  }
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch);
      if (sub && containsErrorNodeOrFlag(*sub)) {
        return true;
      }
    }
  }
  return false;
}

int DocArena::text(std::string s) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::Text; n.text = std::move(s); nodes.push_back(std::move(n)); return id;
}
int DocArena::hardLine() {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::HardLine; nodes.push_back(std::move(n)); return id;
}
int DocArena::hardLineLiteral() {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::HardLineLiteral; nodes.push_back(std::move(n)); return id;
}
int DocArena::softLine() {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::SoftLine; nodes.push_back(std::move(n)); return id;
}
int DocArena::softBreak() {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::SoftBreak; nodes.push_back(std::move(n)); return id;
}
int DocArena::indent(int delta, int child) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::Indent; n.indentDelta = delta; n.children.push_back(child); nodes.push_back(std::move(n)); return id;
}
int DocArena::group(int child) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::Group; n.children.push_back(child); nodes.push_back(std::move(n)); return id;
}
int DocArena::concat(std::vector<int> children) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::Concat; n.children = std::move(children); nodes.push_back(std::move(n)); return id;
}
int DocArena::ifBreak(int brokenDoc, int flatDoc) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::IfBreak; n.children.push_back(brokenDoc); n.children.push_back(flatDoc);
  nodes.push_back(std::move(n)); return id;
}
int DocArena::fill(std::vector<int> parts) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::Fill; n.children = std::move(parts);
  nodes.push_back(std::move(n)); return id;
}
int DocArena::lineSuffix(std::string s) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::LineSuffix; n.text = std::move(s);
  nodes.push_back(std::move(n)); return id;
}
int DocArena::join(int sep, const std::vector<int> &items) {
  if (items.empty()) return text("");
  std::vector<int> parts;
  parts.reserve(items.size() * 2 - 1);
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (i > 0) parts.push_back(sep);
    parts.push_back(items[i]);
  }
  return concat(std::move(parts));
}
int DocArena::trailingComment(int wrapIndent, std::string s) {
  const int id = static_cast<int>(nodes.size());
  Node n; n.kind = Kind::TrailingComment; n.indentDelta = wrapIndent; n.text = std::move(s);
  nodes.push_back(std::move(n)); return id;
}

bool triviaHasNewlineBefore(const std::vector<GreenTrivia> &trivia, std::size_t idx) {
  for (std::size_t k = 0; k < idx && k < trivia.size(); ++k) {
    if (trivia[k].kind == SyntaxKind::NewlineTrivia) return true;
  }
  return false;
}

bool triviaHasNewlineAfter(const std::vector<GreenTrivia> &trivia, std::size_t idx) {
  for (std::size_t j = idx + 1; j < trivia.size(); ++j) {
    if (trivia[j].kind == SyntaxKind::NewlineTrivia) return true;
    if (trivia[j].kind != SyntaxKind::WhitespaceTrivia) break;
  }
  return false;
}

namespace {

enum class FitMode { Flat, Break };

struct Cmd {
  int indent = 0;
  FitMode mode = FitMode::Flat;
  int docId = -1;
};

constexpr int kForcedBreak = -1;
constexpr int kMaxTrackedWidth = 1000000;

int saturatingAddWidth(int a, int b) {
  if (a == kForcedBreak || b == kForcedBreak) return kForcedBreak;
  const int sum = a > kMaxTrackedWidth - b ? kMaxTrackedWidth : a + b;
  return sum;
}

// Computes flat width for every node in arena in a single iterative bottom-up
// pass (-1 means rendering the node flat encounters a forced line break).
std::vector<int> computeFlatWidths(const DocArena &arena) {
  const std::size_t n = arena.nodes.size();
  std::vector<int> widths(n, 0);
  // Arena IDs are normally allocated bottom-up, but traverse defensively with
  // an explicit state stack to support arbitrary DAG orderings without recursion.
  std::vector<std::uint8_t> state(n, 0); // 0=unvisited, 1=visiting, 2=done
  std::vector<int> stack;
  stack.reserve(64);
  for (std::size_t root = 0; root < n; ++root) {
    if (state[root] != 0) continue;
    stack.push_back(static_cast<int>(root));
    while (!stack.empty()) {
      const int id = stack.back();
      if (id < 0 || static_cast<std::size_t>(id) >= n) {
        stack.pop_back();
        continue;
      }
      if (state[id] == 2) {
        stack.pop_back();
        continue;
      }
      const auto &node = arena.nodes[id];
      if (state[id] == 0) {
        state[id] = 1;
        bool pushed = false;
        for (int child : node.children) {
          if (child >= 0 && static_cast<std::size_t>(child) < n && state[child] == 0) {
            stack.push_back(child);
            pushed = true;
          }
        }
        if (pushed) continue;
      }
      stack.pop_back();
      int w = 0;
      switch (node.kind) {
      case DocArena::Kind::Text:
        w = node.text.find('\n') != std::string::npos
                ? kForcedBreak
                : static_cast<int>(std::min<std::size_t>(node.text.size(), kMaxTrackedWidth));
        break;
      case DocArena::Kind::HardLine:
      case DocArena::Kind::HardLineLiteral:
        w = kForcedBreak;
        break;
      case DocArena::Kind::SoftLine:
        w = 1;
        break;
      case DocArena::Kind::SoftBreak:
      case DocArena::Kind::LineSuffix:
      case DocArena::Kind::TrailingComment:
        w = 0;
        break;
      case DocArena::Kind::Indent:
      case DocArena::Kind::Group:
      case DocArena::Kind::Concat:
      case DocArena::Kind::Fill:
        for (int child : node.children) {
          if (child >= 0 && static_cast<std::size_t>(child) < n) {
            w = saturatingAddWidth(w, widths[child]);
            if (w == kForcedBreak) break;
          }
        }
        break;
      case DocArena::Kind::IfBreak:
        if (node.children.size() >= 2) {
          const int flatChild = node.children[1];
          if (flatChild >= 0 && static_cast<std::size_t>(flatChild) < n) {
            w = widths[flatChild];
          }
        }
        break;
      }
      widths[id] = w;
      state[id] = 2;
    }
  }
  return widths;
}

// Fast O(widthRemaining) fit probe using precomputed flatWidths and inspecting
// the existing work stack from top downward without copying it.
bool docFits(const DocArena &arena,
             const std::vector<int> &flatWidths,
             int widthRemaining,
             const std::vector<int> &groupChildren,
             const std::vector<Cmd> &work) {
  int rem = widthRemaining;
  if (rem < 0) return false;
  // First consume the candidate group's children flat.
  for (int child : groupChildren) {
    if (child < 0 || static_cast<std::size_t>(child) >= flatWidths.size()) continue;
    const int w = flatWidths[child];
    if (w == kForcedBreak) return false;
    rem -= w;
    if (rem < 0) return false;
  }
  // Then scan continuation commands already queued on work (from top down)
  // stopping as soon as we hit a line break in Break mode or exceed width.
  std::vector<Cmd> probe;
  std::size_t workIdx = work.size();
  while (rem >= 0) {
    Cmd c;
    if (!probe.empty()) {
      c = probe.back();
      probe.pop_back();
    } else if (workIdx > 0) {
      c = work[--workIdx];
    } else {
      break;
    }
    if (c.docId < 0 || static_cast<std::size_t>(c.docId) >= arena.nodes.size()) continue;
    const auto &node = arena.nodes[c.docId];
    switch (node.kind) {
    case DocArena::Kind::Text: {
      if (node.text.find('\n') != std::string::npos) return false;
      rem -= static_cast<int>(node.text.size());
      break;
    }
    case DocArena::Kind::HardLine:
    case DocArena::Kind::HardLineLiteral:
      return c.mode == FitMode::Break;
    case DocArena::Kind::SoftLine:
      if (c.mode == FitMode::Flat) rem -= 1;
      else return true;
      break;
    case DocArena::Kind::SoftBreak:
      if (c.mode == FitMode::Break) return true;
      break;
    case DocArena::Kind::LineSuffix:
    case DocArena::Kind::TrailingComment:
      return true;
    case DocArena::Kind::Indent:
      for (auto it = node.children.rbegin(); it != node.children.rend(); ++it) {
        probe.push_back(Cmd{c.indent + node.indentDelta, c.mode, *it});
      }
      break;
    case DocArena::Kind::Group: {
      const int gw = flatWidths[c.docId];
      if (c.mode == FitMode::Flat) {
        if (gw == kForcedBreak) return false;
        rem -= gw;
      } else {
        if (gw != kForcedBreak && gw <= rem) {
          rem -= gw;
        } else {
          return true;
        }
      }
      break;
    }
    case DocArena::Kind::Concat:
    case DocArena::Kind::Fill:
      for (auto it = node.children.rbegin(); it != node.children.rend(); ++it) {
        probe.push_back(Cmd{c.indent, c.mode, *it});
      }
      break;
    case DocArena::Kind::IfBreak:
      if (!node.children.empty()) {
        const int chosen = c.mode == FitMode::Break
                               ? node.children[0]
                               : (node.children.size() >= 2 ? node.children[1] : -1);
        if (chosen >= 0) probe.push_back(Cmd{c.indent, c.mode, chosen});
      }
      break;
    }
  }
  return rem >= 0;
}

} // namespace

std::string renderDoc(const DocArena &arena,
                      int rootDoc,
                      const DocLayoutOptions &style,
                      std::string_view eol) {
  std::string out;
  const int maxWidth = style.columnLimit == 0
                           ? kMaxTrackedWidth
                           : static_cast<int>(std::clamp<unsigned>(style.columnLimit, 40, 400));
  const int tabW = static_cast<int>(std::clamp<unsigned>(style.tabWidth, 1, 16));
  const std::vector<int> flatWidths = computeFlatWidths(arena);
  int col = 0;
  std::vector<std::string> pendingLineSuffixes;

  auto appendIndent = [&](int spaces) {
    if (spaces <= 0) return;
    if (style.useTabs) {
      const int tabs = spaces / tabW, rem = spaces % tabW;
      if (tabs > 0) out.append(static_cast<std::size_t>(tabs), '\t');
      if (rem > 0) out.append(static_cast<std::size_t>(rem), ' ');
      col += tabs * tabW + rem;
    } else {
      out.append(static_cast<std::size_t>(spaces), ' ');
      col += spaces;
    }
  };

  auto flushLineSuffixes = [&]() {
    if (pendingLineSuffixes.empty()) return;
    for (const auto &suffix : pendingLineSuffixes) {
      if (!suffix.empty()) {
        out += suffix;
        col += static_cast<int>(suffix.size());
      }
    }
    pendingLineSuffixes.clear();
  };

  auto emitLineBreak = [&](int indentSpaces) {
    flushLineSuffixes();
    out += eol;
    col = 0;
    appendIndent(indentSpaces);
  };

  std::vector<Cmd> work;
  work.push_back(Cmd{0, FitMode::Break, rootDoc});

  while (!work.empty()) {
    const Cmd c = work.back();
    work.pop_back();
    if (c.docId < 0 || static_cast<std::size_t>(c.docId) >= arena.nodes.size()) continue;
    const auto &n = arena.nodes[c.docId];
    switch (n.kind) {
    case DocArena::Kind::Text:
      out += n.text;
      if (const auto nl = n.text.rfind('\n'); nl != std::string::npos) {
        col = static_cast<int>(n.text.size() - nl - 1);
      } else {
        col += static_cast<int>(n.text.size());
      }
      break;
    case DocArena::Kind::HardLine:
      emitLineBreak(c.indent);
      break;
    case DocArena::Kind::HardLineLiteral:
      emitLineBreak(0);
      break;
    case DocArena::Kind::SoftLine:
      if (c.mode == FitMode::Flat) {
        out.push_back(' ');
        col += 1;
      } else {
        emitLineBreak(c.indent);
      }
      break;
    case DocArena::Kind::SoftBreak:
      if (c.mode == FitMode::Break) {
        emitLineBreak(c.indent);
      }
      break;
    case DocArena::Kind::Indent:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent + n.indentDelta, c.mode, *it});
      }
      break;
    case DocArena::Kind::Group: {
      const FitMode nextMode =
          docFits(arena, flatWidths, maxWidth - col, n.children, work)
              ? FitMode::Flat
              : FitMode::Break;
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent, nextMode, *it});
      }
      break;
    }
    case DocArena::Kind::Concat:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent, c.mode, *it});
      }
      break;
    case DocArena::Kind::IfBreak:
      if (!n.children.empty()) {
        const int chosen = c.mode == FitMode::Break
                               ? n.children[0]
                               : (n.children.size() >= 2 ? n.children[1] : -1);
        if (chosen >= 0) {
          work.push_back(Cmd{c.indent, c.mode, chosen});
        }
      }
      break;
    case DocArena::Kind::Fill: {
      // Children alternate: content0, sep0, content1, sep1, ...
      // Push in reverse? Easier: greedily decide each (content, sep) pair against remaining width.
      std::vector<Cmd> expanded;
      int simCol = col;
      for (std::size_t i = 0; i < n.children.size(); i += 2) {
        const int contentId = n.children[i];
        const int sepId = (i + 1 < n.children.size()) ? n.children[i + 1] : -1;
        const int contentW = (contentId >= 0 && static_cast<std::size_t>(contentId) < flatWidths.size())
                                 ? flatWidths[contentId]
                                 : 0;
        expanded.push_back(Cmd{c.indent, FitMode::Flat, contentId});
        if (contentW == kForcedBreak) {
          simCol = maxWidth;
        } else {
          simCol += contentW;
        }
        if (sepId >= 0) {
          const int nextContentId = (i + 2 < n.children.size()) ? n.children[i + 2] : -1;
          const int sepW = static_cast<std::size_t>(sepId) < flatWidths.size() ? flatWidths[sepId] : 0;
          const int nextW = (nextContentId >= 0 && static_cast<std::size_t>(nextContentId) < flatWidths.size())
                                ? flatWidths[nextContentId]
                                : 0;
          const bool fitBoth = sepW != kForcedBreak && nextW != kForcedBreak &&
                               simCol + sepW + nextW <= maxWidth;
          if (fitBoth) {
            expanded.push_back(Cmd{c.indent, FitMode::Flat, sepId});
            simCol += sepW;
          } else {
            expanded.push_back(Cmd{c.indent, FitMode::Break, sepId});
            simCol = c.indent;
          }
        }
      }
      for (auto it = expanded.rbegin(); it != expanded.rend(); ++it) {
        work.push_back(*it);
      }
      break;
    }
    case DocArena::Kind::LineSuffix:
      pendingLineSuffixes.push_back(n.text);
      break;
    case DocArena::Kind::TrailingComment:
      if (col + 1 + static_cast<int>(n.text.size()) <= maxWidth) {
        out.push_back(' ');
        out += n.text;
        col += 1 + static_cast<int>(n.text.size());
      } else {
        emitLineBreak(n.indentDelta);
        out += n.text;
        col += static_cast<int>(n.text.size());
      }
      break;
    }
  }
  flushLineSuffixes();
  return out;
}

std::string trimOuterWhitespacePreservingComments(std::string_view text) {
  std::size_t begin = 0;
  while (begin < text.size() &&
         (text[begin] == ' ' || text[begin] == '\t' ||
          text[begin] == '\r' || text[begin] == '\n')) {
    ++begin;
  }
  std::size_t end = text.size();
  while (end > begin &&
         (text[end - 1] == ' ' || text[end - 1] == '\t' ||
          text[end - 1] == '\r' || text[end - 1] == '\n')) {
    --end;
  }
  return std::string(text.substr(begin, end - begin));
}

bool hasCommentTrivia(const GreenToken &tok) {
  for (const auto &tr : tok.leadingTrivia) {
    if (tr.kind == SyntaxKind::LineCommentTrivia ||
        tr.kind == SyntaxKind::BlockCommentTrivia)
      return true;
  }
  for (const auto &tr : tok.trailingTrivia) {
    if (tr.kind == SyntaxKind::LineCommentTrivia ||
        tr.kind == SyntaxKind::BlockCommentTrivia)
      return true;
  }
  return false;
}

bool nodeContainsKind(const GreenNode &node, SyntaxKind target) {
  if (node.kind == target) return true;
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
      if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        if (nodeContainsKind(*sub, target)) return true;
      }
    }
  }
  return false;
}

NodeMetrics measureNode(const GreenNode &node) {
  NodeMetrics m;
  std::vector<const GreenNode *> stack{&node};
  int parenDepth = 0;
  bool sawCommaAtZero = false;
  while (!stack.empty()) {
    const GreenNode *cur = stack.back();
    stack.pop_back();
    if (cur->kind == SyntaxKind::SubqueryExpression) m.hasSubquery = true;
    if (cur->kind == SyntaxKind::CaseExpression) m.hasCase = true;
    if (cur->kind == SyntaxKind::OverClause) m.hasOverClause = true;
    for (auto it = cur->children.rbegin(); it != cur->children.rend(); ++it) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(*it)) {
        if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(*it)) {
          stack.push_back(sub.get());
        }
      } else if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(*it)) {
        if (!tk || tk->kind == SyntaxKind::EndOfFile) continue;
        if (hasCommentTrivia(*tk)) m.hasComment = true;
        if (m.tokenCount > 0) m.flatWidth += 1;
        m.flatWidth += static_cast<unsigned>(tk->text.size());
        ++m.tokenCount;
        if (tk->tokenKind == compiler::TokenKind::Word) {
          const std::string up = fmt_tokens::upperAscii(tk->text);
          if (up == "CASE") m.hasCase = true;
          if (up == "SELECT" || up == "WITH") {
            if (cur != &node || m.tokenCount > 1) m.hasSubquery = true;
          }
        }
        if (node.kind == SyntaxKind::ValuesClause) {
          if (fmt_tokens::isCloseParen(tk->text)) ++parenDepth;
          else if (fmt_tokens::isOpenParen(tk->text)) {
            if (parenDepth > 0) --parenDepth;
            if (parenDepth == 0 && sawCommaAtZero) m.hasMultiValueRows = true;
          } else if (parenDepth == 0 && tk->text == ",") {
            sawCommaAtZero = true;
          }
        }
      }
    }
  }
  return m;
}

namespace {
bool isQuerySpan(const std::vector<const GreenToken *> &tokens,
                 std::size_t openIdx,
                 std::size_t closeIdx) {
  if (openIdx + 1 >= closeIdx) return false;
  const GreenToken *t1 = tokens[openIdx + 1];
  if (t1->tokenKind == compiler::TokenKind::Word) {
    const std::string up = fmt_tokens::upperAscii(t1->text);
    return up == "SELECT" || up == "WITH" || up == "VALUES";
  }
  if (fmt_tokens::isOpenParen(t1->text)) {
    int depth = 1;
    std::size_t innerClose = closeIdx;
    for (std::size_t i = openIdx + 2; i < closeIdx; ++i) {
      if (fmt_tokens::isOpenParen(tokens[i]->text)) ++depth;
      else if (fmt_tokens::isCloseParen(tokens[i]->text)) {
        --depth;
        if (depth == 0) {
          innerClose = i;
          break;
        }
      }
    }
    if (innerClose >= closeIdx) return false;
    if (innerClose == closeIdx - 1) {
      return isQuerySpan(tokens, openIdx + 1, innerClose);
    }
    if (innerClose + 1 < closeIdx &&
        tokens[innerClose + 1]->tokenKind == compiler::TokenKind::Word) {
      const std::string up = fmt_tokens::upperAscii(tokens[innerClose + 1]->text);
      return fmt_tokens::isSetOpWord(up);
    }
  }
  return false;
}
} // namespace

bool isDirectSubqueryParen(const GreenNode &node) {
  std::vector<const GreenToken *> tokens;
  std::vector<const GreenNode *> stack{&node};
  while (!stack.empty()) {
    const GreenNode *cur = stack.back();
    stack.pop_back();
    for (auto it = cur->children.rbegin(); it != cur->children.rend(); ++it) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(*it)) {
        if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(*it)) {
          stack.push_back(sub.get());
        }
      } else if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(*it)) {
        if (tk && tk->kind != SyntaxKind::EndOfFile) tokens.push_back(tk.get());
      }
    }
  }
  if (tokens.size() < 3 || !fmt_tokens::isOpenParen(tokens.front()->text)) return false;
  int depth = 1;
  std::size_t closeIdx = tokens.size();
  for (std::size_t i = 1; i < tokens.size(); ++i) {
    if (fmt_tokens::isOpenParen(tokens[i]->text)) ++depth;
    else if (fmt_tokens::isCloseParen(tokens[i]->text)) {
      --depth;
      if (depth == 0) {
        closeIdx = i;
        break;
      }
    }
  }
  if (closeIdx >= tokens.size()) return false;
  return isQuerySpan(tokens, 0, closeIdx);
}

bool hasDirectTopLevelComma(const GreenNode &node) {
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
        if (tk->text == ",") return true;
      }
    }
  }
  return false;
}

void scanParenTopOps(const GreenNode &parenNode, bool &hasTopBool, bool &hasTopConcat) {
  hasTopBool = false;
  hasTopConcat = false;
  int d = 0;
  bool localBetween = false;
  std::vector<const GreenNode *> stack{&parenNode};
  while (!stack.empty()) {
    const GreenNode *cur = stack.back();
    stack.pop_back();
    if (cur != &parenNode &&
        (cur->kind == SyntaxKind::CaseExpression ||
         cur->kind == SyntaxKind::SubqueryExpression ||
         cur->kind == SyntaxKind::FunctionCall ||
         cur->kind == SyntaxKind::ArgumentList ||
         cur->kind == SyntaxKind::OverClause)) {
      continue;
    }
    for (auto it = cur->children.rbegin(); it != cur->children.rend(); ++it) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(*it)) {
        if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(*it)) {
          stack.push_back(sub.get());
        }
      } else if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(*it)) {
        if (!tk || tk->kind == SyntaxKind::EndOfFile) continue;
        if (fmt_tokens::isOpenParen(tk->text)) ++d;
        else if (fmt_tokens::isCloseParen(tk->text)) {
          if (d > 0) --d;
        } else if (d == 1) {
          if (tk->tokenKind == compiler::TokenKind::Word) {
            const std::string up = fmt_tokens::upperAscii(tk->text);
            if (up == "BETWEEN") localBetween = true;
            else if (up == "AND" && localBetween) localBetween = false;
            else if (up == "AND" || up == "OR") hasTopBool = true;
          } else if (tk->text == "||") {
            hasTopConcat = true;
          }
        }
      }
    }
  }
}

namespace {
bool subtreeHasCase(const GreenNode &node) {
  if (node.kind == SyntaxKind::CaseExpression) return true;
  std::vector<const GreenNode *> stack{&node};
  while (!stack.empty()) {
    const GreenNode *cur = stack.back();
    stack.pop_back();
    if (cur->kind == SyntaxKind::CaseExpression) return true;
    for (const auto &ch : cur->children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
        if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
          stack.push_back(sub.get());
        }
      } else if (const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch)) {
        if (tk && tk->tokenKind == compiler::TokenKind::Word &&
            fmt_tokens::upperAscii(tk->text) == "CASE") {
          return true;
        }
      }
    }
  }
  return false;
}
} // namespace

WhenClauseShape analyzeWhenClause(const GreenNode &whenNode) {
  WhenClauseShape shape;
  bool sawThen = false;
  bool checkedFirstAfterThen = false;
  for (const auto &ch : whenNode.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const GreenToken>>(ch);
      if (!tk || tk->kind == SyntaxKind::EndOfFile) continue;
      if (!sawThen) {
        if (tk->tokenKind == compiler::TokenKind::Word) {
          const std::string up = fmt_tokens::upperAscii(tk->text);
          if (up == "THEN") sawThen = true;
          else if (up == "CASE") shape.condHasCase = true;
        }
        continue;
      }
      if (!checkedFirstAfterThen) {
        checkedFirstAfterThen = true;
        if (tk->tokenKind == compiler::TokenKind::Word &&
            fmt_tokens::upperAscii(tk->text) == "CASE") {
          shape.thenStartsWithBareCase = true;
          shape.thenHasCase = true;
        }
      } else if (tk->tokenKind == compiler::TokenKind::Word &&
                 fmt_tokens::upperAscii(tk->text) == "CASE") {
        shape.thenHasCase = true;
      }
    } else if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
      if (!sub) continue;
      if (!sawThen) {
        if (subtreeHasCase(*sub)) shape.condHasCase = true;
      } else {
        if (!checkedFirstAfterThen) {
          checkedFirstAfterThen = true;
          if (sub->kind == SyntaxKind::CaseExpression) {
            shape.thenStartsWithBareCase = true;
            shape.thenHasCase = true;
            continue;
          }
        }
        if (subtreeHasCase(*sub)) shape.thenHasCase = true;
      }
    }
  }
  return shape;
}

} // namespace quesail::sql::cst::fmt_doc

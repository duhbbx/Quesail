#include "cst_formatter_doc.hpp"
#include <algorithm>
#include <cctype>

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

bool docFits(const DocArena &arena, int widthRemaining, std::vector<Cmd> work) {
  int rem = widthRemaining;
  while (!work.empty() && rem >= 0) {
    const Cmd c = work.back();
    work.pop_back();
    if (c.docId < 0 || c.docId >= static_cast<int>(arena.nodes.size())) continue;
    const auto &n = arena.nodes[c.docId];
    switch (n.kind) {
    case DocArena::Kind::Text: {
      if (n.text.find('\n') != std::string::npos) return false;
      rem -= static_cast<int>(n.text.size());
      break;
    }
    case DocArena::Kind::HardLine:
      return c.mode == FitMode::Break;
    case DocArena::Kind::SoftLine:
      if (c.mode == FitMode::Flat) {
        rem -= 1;
      } else {
        return true;
      }
      break;
    case DocArena::Kind::SoftBreak:
      if (c.mode == FitMode::Break) return true;
      break;
    case DocArena::Kind::Indent:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent + n.indentDelta, c.mode, *it});
      }
      break;
    case DocArena::Kind::Group:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent, FitMode::Flat, *it});
      }
      break;
    case DocArena::Kind::Concat:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent, c.mode, *it});
      }
      break;
    case DocArena::Kind::TrailingComment:
      return true;
    }
  }
  return rem >= 0;
}

} // namespace

std::string renderDoc(const DocArena &arena,
                      int rootDoc,
                      const FormatStyle &style,
                      std::string_view eol) {
  std::string out;
  const int maxWidth = style.columnLimit == 0
                           ? 1000000
                           : static_cast<int>(std::clamp<unsigned>(style.columnLimit, 40, 400));
  const int tabW = static_cast<int>(std::clamp<unsigned>(style.tabWidth, 1, 16));
  int col = 0;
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

  std::vector<Cmd> work;
  work.push_back(Cmd{0, FitMode::Break, rootDoc});

  while (!work.empty()) {
    const Cmd c = work.back();
    work.pop_back();
    if (c.docId < 0 || c.docId >= static_cast<int>(arena.nodes.size())) continue;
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
      out += eol;
      col = 0;
      appendIndent(c.indent);
      break;
    case DocArena::Kind::SoftLine:
      if (c.mode == FitMode::Flat) {
        out.push_back(' ');
        col += 1;
      } else {
        out += eol;
        col = 0;
        appendIndent(c.indent);
      }
      break;
    case DocArena::Kind::SoftBreak:
      if (c.mode == FitMode::Break) {
        out += eol;
        col = 0;
        appendIndent(c.indent);
      }
      break;
    case DocArena::Kind::Indent:
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        work.push_back(Cmd{c.indent + n.indentDelta, c.mode, *it});
      }
      break;
    case DocArena::Kind::Group: {
      std::vector<Cmd> probe = work;
      for (auto it = n.children.rbegin(); it != n.children.rend(); ++it) {
        probe.push_back(Cmd{c.indent, FitMode::Flat, *it});
      }
      const FitMode nextMode =
          docFits(arena, maxWidth - col, std::move(probe)) ? FitMode::Flat : FitMode::Break;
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
    case DocArena::Kind::TrailingComment:
      if (col + 1 + static_cast<int>(n.text.size()) <= maxWidth) {
        out.push_back(' ');
        out += n.text;
        col += 1 + static_cast<int>(n.text.size());
      } else {
        out += eol;
        col = 0;
        appendIndent(n.indentDelta);
        out += n.text;
        col += static_cast<int>(n.text.size());
      }
      break;
    }
  }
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

} // namespace quesail::sql::cst::fmt_doc

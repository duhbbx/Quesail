#pragma once
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst::fmt_doc {

using compiler::FormatStyle;

struct DocArena {
  enum class Kind { Text, HardLine, SoftLine, SoftBreak, Indent, Group, Concat };
  struct Node {
    Kind kind = Kind::Concat;
    std::string text;
    int indentDelta = 0;
    std::vector<int> children;
  };
  std::vector<Node> nodes;
  int text(std::string s);
  int hardLine();
  int softLine();
  int softBreak();
  int indent(int delta, int child);
  int group(int child);
  int concat(std::vector<int> children);
};

bool isNonSqlRoutineLanguage(std::string_view lowerLang);
bool isDollarQuotedToken(std::string_view text, std::string_view &delimOut, std::string_view &bodyOut);
bool containsErrorNodeOrFlag(const GreenNode &node);
std::string renderDoc(const DocArena &arena, int rootDoc, const FormatStyle &style, std::string_view eol);
std::string trimOuterWhitespacePreservingComments(std::string_view text);

} // namespace quesail::sql::cst::fmt_doc

#pragma once

#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "db2_registers.hpp"
#include "firebird_session.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/client_line.hpp"
#include "quesail/sql/sqlserver_control.hpp"
#include "../../oracle_script.hpp"
#include "../../source_prefix.hpp"
#include "conversion_internal.hpp"
#include "parser.hpp"
#include "postgres_body_prefix.hpp"
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <numeric>
#include <stdexcept>
#include <unordered_set>


namespace quesail::sql::compiler::cst_fmt_detail {

struct Failure {
  DiagnosticCode code;
  std::string message;
  SourceRange range;
};
inline bool mysql(Dialect d) {
  return isMySqlDialect(d);
}
std::string trim(std::string_view s);
std::string upper(std::string_view text);
unsigned width(std::string_view text, unsigned tab = 4);
struct FToken {
  TokenKind kind = TokenKind::Symbol;
  SourceRange range;
  std::string raw, up;
  int opaque = 0; // 1 = client directive, 2 = custom statement separator, 3 = module argument
  bool identifier = false, changedBody = false, contextualKeyword = false, tableHint = false, wildcardModifier = false;
  bool clickHouseFillBound = false, clickHouseInterpolation = false;
  bool adjacentStringIntroducer = false;
  bool projectionAlias = false, duckDbAliasColon = false;
  bool arrayLiteralStart = false;
  bool collectionType = false;
  bool inlineTypeModifier = false;
  bool spaceBeforeParenthesis = false;
  bool wrappedStatementStart = false;
  bool oracleForallDmlStart = false;
  bool gaussProcedureBoundary = false, postgresBodyLiteral = false;
  std::optional<std::size_t> pgDirectiveEnd = {};
  std::size_t ddlOptionListEnd = 0, ddlOptionEnd = 0;
  bool clickHouseJoinHead = false, clickHouseJoinTail = false, clickHouseSettings = false;
  bool windowPositionFrom = false;
  bool is(std::string_view value) const {
    return opaque == 0 && !identifier && kind == TokenKind::Word && up == value;
  }
  bool symbol(std::string_view value) const {
    return opaque == 0 && kind == TokenKind::Symbol && raw == value;
  }
};
void stop(const FormatOptions &options);
class Writer {
  const FormatStyle &style;
  const FormatOptions &options;

public:
  std::string text, eol;
  unsigned column = 0;
  bool atStart = true;
  struct Alignment {
    std::size_t offset;
    unsigned group, valueWidth;
  };
  std::vector<Alignment> alignment, commentMarks;
  Writer(const FormatStyle &style, const FormatOptions &options,
         std::string eol)
      : style(style), options(options), eol(std::move(eol)) {}
  void raw(std::string_view value) {
    if (value.size() > options.maxOutputBytes - text.size())
      throw Failure{DiagnosticCode::ResourceLimit,
                    "SQL format output limit exceeded",
                    {}};
    text.append(value);
    const auto line = value.find_last_of("\r\n");
    if (line != std::string_view::npos) {
      column = width(value.substr(line + 1), style.tabWidth);
      atStart = line + 1 == value.size();
    } else {
      column += width(value, style.tabWidth);
      atStart = false;
    }
  }
  // Trailing spaces in line comments belong to the token. Only trim
  // whitespace introduced by layout, including at the end of the file.
  std::size_t commentEnd = 0;
  void comment(std::string_view value) {
    raw(value);
    commentEnd = text.size();
  }
  void indent(unsigned amount) {
    if (amount > 4096)
      throw Failure{DiagnosticCode::ResourceLimit,
                    "SQL format indentation limit exceeded",
                    {}};
    if (atStart) {
      if (style.useTabs) {
        raw(std::string(amount / style.tabWidth, '\t'));
        raw(std::string(amount % style.tabWidth, ' '));
      } else
        raw(std::string(amount, ' '));
    }
  }
  void space() {
    if (!atStart && !text.empty() && text.back() != ' ' &&
        text.back() != '\t' && text.back() != '\n')
      raw(" ");
  }
  void line(unsigned empty = 0) {
    while (text.size() > commentEnd && (text.back() == ' ' || text.back() == '\t'))
      text.pop_back();
    if (!text.empty() && text.back() != '\n')
      raw(eol);
    atStart = true;
    column = 0;
    for (unsigned i = 0; i < empty; ++i)
      raw(eol);
    atStart = true;
    column = 0;
  }
  void mark(unsigned group, unsigned valueWidth = 0) {
    alignment.push_back({text.size(), group, valueWidth});
  }
  void markComment(unsigned group) {
    commentMarks.push_back({text.size(), group, 0});
  }
  void align() {
    applyAlignment(alignment, &commentMarks);
    applyAlignment(commentMarks, nullptr);
  }
  void applyAlignment(const std::vector<Alignment> &marks, std::vector<Alignment> *following) {
    if (marks.empty())
      return;
    std::vector<std::size_t> starts{0};
    for (std::size_t i = 0; i < text.size(); ++i)
      if (text[i] == '\n' || (text[i] == '\r' && (i + 1 == text.size() || text[i + 1] != '\n')))
        starts.push_back(i + 1);
    struct Item {
      std::size_t offset, line;
      unsigned col, group, valueWidth;
    };
    std::vector<Item> items;
    for (const auto &mark : marks) {
      const auto line = std::size_t(
          std::upper_bound(starts.begin(), starts.end(), mark.offset) -
          starts.begin() - 1);
      items.push_back({mark.offset, line,
                       width(std::string_view(text).substr(
                                 starts[line], mark.offset - starts[line]),
                             style.tabWidth),
                       mark.group, mark.valueWidth});
    }
    std::vector<std::pair<std::size_t, unsigned>> pads;
    for (std::size_t i = 0; i < items.size();) {
      auto end = i + 1;
      unsigned max = items[i].col, maxValue = items[i].valueWidth;
      while (end < items.size() && items[end].group == items[i].group &&
             items[end].line == items[end - 1].line + 1) {
        max = std::max(max, items[end].col);
        maxValue = std::max(maxValue, items[end].valueWidth);
        ++end;
      }
      const auto valuePad = [maxValue](const Item &item) {
        return item.valueWidth ? maxValue - item.valueWidth : 0u;
      };
      bool fits = true;
      for (auto j = i; j < end; ++j) {
        const auto finish = items[j].line + 1 < starts.size()
                                ? starts[items[j].line + 1]
                                : text.size();
        const auto padding = max - items[j].col + valuePad(items[j]);
        const auto line = std::string_view(text).substr(starts[items[j].line], finish - starts[items[j].line]);
        if (padding > 80 || (style.columnLimit &&
            width(line.substr(0, line.find_first_of("\r\n")), style.tabWidth) + padding > style.columnLimit))
          fits = false;
      }
      if (fits && end - i > 1)
        for (auto j = i; j < end; ++j) {
          if (max > items[j].col)
            pads.push_back({items[j].offset, max - items[j].col});
          if (const auto padding = valuePad(items[j]))
            pads.push_back({items[j].offset + 1, padding});
        }
      i = end;
    }
    if (pads.empty()) return;
    // Comments use the final display columns after alias/assignment padding.
    // Both lists are in source order, so translating offsets is linear.
    if (following) {
      auto pad = pads.begin();
      std::size_t added = 0;
      for (auto &mark : *following) {
        while (pad != pads.end() && pad->first <= mark.offset) {
          added += pad->second;
          ++pad;
        }
        mark.offset += added;
      }
    }
    std::string aligned;
    std::size_t previous = 0;
    for (const auto &pad : pads) {
      if (aligned.size() + pad.first - previous + pad.second >
          options.maxOutputBytes)
        throw Failure{DiagnosticCode::ResourceLimit,
                      "SQL format alignment output limit exceeded",
                      {}};
      aligned.append(text, previous, pad.first - previous);
      aligned.append(pad.second, ' ');
      previous = pad.first;
    }
    if (aligned.size() + text.size() - previous > options.maxOutputBytes)
      throw Failure{DiagnosticCode::ResourceLimit,
                    "SQL format alignment output limit exceeded",
                    {}};
    aligned.append(text, previous, std::string::npos);
    text = std::move(aligned);
  }
};
enum class Kind {
  Unknown,
  Select,
  Insert,
  Update,
  Delete,
  Create,
  Alter,
  Merge,
  Other
};
enum class Clause {
  None,
  Select,
  From,
  Where,
  Group,
  Order,
  Having,
  Set,
  Values,
  Returning,
  Other
};
enum class ParenKind {
  Expression,
  Arguments,
  TypeModifier,
  Ddl,
  InsertColumns,
  RoutineParameters,
  Values,
  Query
};
struct State {
  Kind kind = Kind::Unknown;
  Clause clause = Clause::None;
  unsigned base = 0;
  std::size_t depth = 0;
  unsigned group = 0;
  bool join = false, listVertical = false, assignmentSeen = false, cursorDecl = false;
  std::string ddl;
};
struct Paren {
  ParenKind kind;
  bool multiline;
  unsigned base;
  std::optional<State> state;
};
struct Block {
  std::string kind;
  unsigned base;
  bool closesDeclaration = false, handler = false, proceduralCase = false;
  unsigned restoreIndent = 0;
  bool hasRestoreIndent = false;
};
struct Declaration {
  unsigned base;
  bool package = false;
};
FormatResult runFormat(Dialect, std::string, const FormatStyle &, FormatOptions,
                       unsigned, bool postgresProceduralBody = false);

std::string formatLayoutTokens(Dialect dialect, const std::string &source,
                               const FormatStyle &style, FormatOptions options,
                               unsigned nesting, std::vector<FToken> &tokens,
                               bool syntaxSupported);

} // namespace quesail::sql::compiler::cst_fmt_detail

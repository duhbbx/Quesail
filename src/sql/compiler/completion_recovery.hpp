#pragma once
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>

namespace quesail::sql::compiler::detail {
// At SELECT |FROM and UPDATE t SET |WHERE the next word starts a clause,
// not the identifier being completed. A freshly inserted prefix can already
// have merged with it (na|FROM). Split only when edit history proves that
// the entire prefix is new. Keep the original byte coordinates for both.
inline bool protectFollowingClause(std::vector<Token> &tokens, std::size_t caret,
                                   std::size_t recentInputBytes) {
  auto it = std::lower_bound(tokens.begin(), tokens.end(), caret,
      [](const Token &t, std::size_t pos) { return t.range.end <= pos; });
  if (it == tokens.end() || it->kind != TokenKind::Word || it->range.begin > caret ||
      it->range.end - caret > 16 || it->range.end - it->range.begin != it->value.size()) return false;
  const auto offset = caret - it->range.begin;
  if (offset > recentInputBytes) return false;
  auto prev = it;
  while (prev != tokens.begin() && (prev - 1)->kind == TokenKind::Comment) --prev;
  const bool atStatementStart = prev == tokens.begin() || (prev - 1)->value == ";";
  auto next = it + 1;
  while (next != tokens.end() && next->kind == TokenKind::Comment) ++next;
  const auto word = asciiUpper(it->value.substr(offset));
  const auto after = next != tokens.end() && next->kind == TokenKind::Word && next->value.size() <= 16
      ? asciiUpper(next->value) : std::string{};
  const auto split = [&] {
    if (offset) {
      Token tail{TokenKind::Word, {caret, it->range.end}, it->value.substr(offset)};
      it->range.end = caret;
      it->value.resize(offset);
      tokens.insert(it + 1, std::move(tail));
    }
    return true;
  };
  const auto statementStartKeyword = [](const std::string &w) {
    return w == "WITH" || w == "SELECT" || w == "INSERT" || w == "UPDATE" || w == "DELETE" ||
           w == "MERGE" || w == "VALUES" || w == "TABLE" || w == "CREATE" || w == "ALTER" ||
           w == "DROP" || w == "TRUNCATE" || w == "REPLACE" || w == "EXPLAIN" || w == "ANALYZE" ||
           w == "ANALYSE" || w == "DESCRIBE" || w == "DESC" || w == "SHOW" || w == "SET" ||
           w == "RESET" || w == "CALL" || w == "EXEC" || w == "EXECUTE" || w == "PREPARE" ||
           w == "DEALLOCATE" || w == "DECLARE" || w == "BEGIN" || w == "COMMIT" || w == "ROLLBACK" ||
           w == "SAVEPOINT" || w == "GRANT" || w == "REVOKE" || w == "DENY" || w == "LOCK" ||
           w == "UNLOCK" || w == "USE" || w == "COPY" || w == "LOAD" || w == "IMPORT" ||
           w == "EXPORT" || w == "VACUUM" || w == "REINDEX" || w == "CLUSTER" || w == "REFRESH" ||
           w == "COMMENT" || w == "PRAGMA" || w == "ATTACH" || w == "DETACH" || w == "CHECKPOINT" ||
           w == "DO" || w == "PIVOT" || w == "UNPIVOT" || w == "SUMMARIZE" || w == "FROM";
  };
  if (atStatementStart) {
    if (!statementStartKeyword(word)) return false;
    return split();
  }
  const auto &before = *(prev - 1);
  const auto prevWord = before.kind == TokenKind::Word && before.value.size() <= 16
      ? asciiUpper(before.value) : std::string{};
  const std::string_view prevSymbol = before.kind == TokenKind::Symbol ? std::string_view(before.value) : std::string_view{};
  const bool by = (word == "GROUP" || word == "ORDER" || word == "PARTITION" ||
                   word == "CLUSTER" || word == "DISTRIBUTE" || word == "SORT" ||
                   word == "CONNECT") && after == "BY";
  const bool join = (word == "LEFT" || word == "RIGHT" || word == "FULL" || word == "INNER" ||
                     word == "CROSS" || word == "NATURAL") && (after == "JOIN" || after == "OUTER");
  // In WHERE na|IS NULL a fresh prefix can merge with an operator too.
  // Require evidence of a right operand. A suffix alone (e.g. col|or,
  // br|and, log|in at the end of a projection) is not sufficient.
  const bool paren = next != tokens.end() && next->kind == TokenKind::Symbol && next->value == "(";
  const auto twoWordClause = [&] {
    return (word == "START" && after == "WITH") ||
           (word == "NULLS" && (after == "FIRST" || after == "LAST")) ||
           (word == "IF" && (after == "NOT" || after == "EXISTS")) ||
           (word == "FOR" && (after == "UPDATE" || after == "SHARE" || after == "KEY" || after == "NO")) ||
           (word == "WITH" && (after == "RECURSIVE" || after == "TIES" || after == "TIME" || after == "DATA" ||
                               after == "NO" || after == "CHECK" || after == "LOCAL" || after == "CASCADED" ||
                               after == "OPTION" || after == "GRANT" || after == "ADMIN" || after == "ORDINALITY")) ||
           ((word == "OVER" || word == "FILTER") && paren);
  };
  const auto standaloneClause = [&] {
    return word == "FROM" || word == "WHERE" || word == "HAVING" || word == "JOIN" ||
           word == "ON" || word == "USING" || word == "AS" || word == "UNION" ||
           word == "INTERSECT" || word == "EXCEPT" || word == "RETURNING" || word == "LIMIT" ||
           word == "OFFSET" || word == "SET" || word == "VALUES" || word == "INTO" ||
           word == "ASC" || word == "DESC" || word == "MINUS" || word == "QUALIFY" ||
           word == "WINDOW" || word == "PREWHERE" || word == "SETTINGS" || word == "FETCH" ||
           word == "LATERAL" || word == "PIVOT" || word == "UNPIVOT" || word == "OUTPUT" ||
           word == "RECURSIVE" || word == "DISTINCT" || word == "MATERIALIZED" ||
           word == "TEMPORARY" || word == "CONCURRENTLY";
  };
  const auto queryIntroducer = [&] {
    return (word == "SELECT" || word == "WITH" || word == "TABLE") &&
           (prevSymbol == "(" || prevSymbol == ")" || prevWord == "EXPLAIN" || prevWord == "ANALYZE" ||
            prevWord == "ANALYSE" || prevWord == "VERBOSE" || prevWord == "UNION" || prevWord == "INTERSECT" ||
            prevWord == "EXCEPT" || prevWord == "MINUS" || prevWord == "ALL" || prevWord == "DISTINCT" ||
            prevWord == "AS" || prevWord == "INTO" || prevWord == "RETURN" || prevWord == "THEN" ||
            prevWord == "ELSE" || prevWord == "BEGIN" || prevWord == "LOOP" || prevWord == "DO");
  };
  const auto ddlObject = [&] {
    const bool obj = word == "TABLE" || word == "VIEW" || word == "INDEX" || word == "FUNCTION" ||
                     word == "PROCEDURE" || word == "TRIGGER" || word == "SCHEMA" || word == "DATABASE" ||
                     word == "SEQUENCE" || word == "TYPE" || word == "EVENT" || word == "POLICY" ||
                     word == "EXTENSION" || word == "ROLE" || word == "USER" || word == "TABLESPACE" ||
                     word == "PACKAGE" || word == "SYNONYM" || word == "MACRO" || word == "DOMAIN" ||
                     word == "OPERATOR" || word == "RULE";
    if (!obj) return false;
    return prevWord == "CREATE" || prevWord == "ALTER" || prevWord == "DROP" || prevWord == "TRUNCATE" ||
           prevWord == "OR" || prevWord == "REPLACE" || prevWord == "TEMP" || prevWord == "TEMPORARY" ||
           prevWord == "GLOBAL" || prevWord == "LOCAL" || prevWord == "UNLOGGED" || prevWord == "EXTERNAL" ||
           prevWord == "UNIQUE" || prevWord == "FULLTEXT" || prevWord == "SPATIAL" || prevWord == "MATERIALIZED" ||
           prevWord == "CONCURRENTLY" || prevWord == "RECURSIVE" || prevWord == "SECURE" || prevWord == "PERSISTENT" ||
           prevWord == "SHARED" || prevWord == "VIRTUAL" || prevWord == "IF" || prevWord == "EXISTS" ||
           prevWord == "REFRESH" || prevWord == "LOCK" || prevWord == "SHOW" || prevWord == "DESCRIBE" ||
           prevWord == "DESC" || prevWord == "EXPLAIN" || prevWord == "ANALYZE" || prevWord == "VACUUM" ||
           prevWord == "REINDEX" || prevWord == "CLUSTER" || prevWord == "COMMENT" || prevWord == "GRANT" ||
           prevWord == "REVOKE" || prevWord == "RENAME";
  };
  const auto clauseModifier = [&] {
    return (word == "ALL" && (prevWord == "UNION" || prevWord == "INTERSECT" || prevWord == "EXCEPT" ||
                              prevWord == "MINUS" || prevWord == "SELECT" || prevWord == "GRANT" || prevWord == "REVOKE")) ||
           (word == "REPLACE" && (prevWord == "OR" || prevWord == "CREATE")) ||
           (word == "EXISTS" && (prevWord == "IF" || prevWord == "NOT"));
  };
  const auto predicate = [&] {
    if (prevWord == "FROM" || prevWord == "JOIN" || prevWord == "INTO" || prevWord == "UPDATE" || prevWord == "AS")
      return false;
    if (word == "IS")
      return after == "NULL" || after == "NOT" || after == "DISTINCT" ||
             after == "TRUE" || after == "FALSE" || after == "UNKNOWN";
    if (word == "IN") return paren;
    if (word == "NOT")
      return after == "IN" || after == "BETWEEN" || after == "LIKE" || after == "ILIKE";
    if (word != "AND" && word != "OR" && word != "BETWEEN" && word != "LIKE" && word != "ILIKE")
      return false;
    if (next == tokens.end() || next->kind == TokenKind::End) return false;
    if (next->kind == TokenKind::Symbol) return paren;
    if (word == "AND" || word == "OR") {
      if (after == "IS" || after == "IN" || after == "LIKE" || after == "BETWEEN" ||
          after == "AND" || after == "OR") return false;
    }
    return after != "FROM" && after != "WHERE" && after != "JOIN" && after != "ON" &&
           after != "AS" && after != "GROUP" && after != "ORDER" && after != "UNION" &&
           after != "LIMIT" && after != "HAVING" && after != "ASC" && after != "DESC";
  };
  if (!by && !join && !twoWordClause() && !predicate() && !standaloneClause() &&
      !queryIntroducer() && !ddlObject() && !clauseModifier()) return false;
  return split();
}

// A table path may be typed before the user knows which components
// need quoting. Treat sales-reg| or sales-region.order-i| as a single
// catalog prefix only at a relation site. Never alter execution tokens.
inline void recoverDashedRelation(std::vector<Token> &tokens, std::string_view sql, std::size_t caret, bool followingClause) {
  auto last = std::lower_bound(tokens.begin(), tokens.end(), caret,
      [](const Token &t, std::size_t pos) { return t.range.end < pos; });
  if (last == tokens.end() || last->range.begin > caret) return;
  const auto symbol = [](const Token &t, char c) {
    return t.kind == TokenKind::Symbol && t.value.size() == 1 && t.value[0] == c;
  };
  const auto part = [](const Token &t) {
    return t.kind == TokenKind::Word || (t.kind == TokenKind::Number &&
        t.value.find_first_not_of("0123456789") == std::string::npos);
  };
  const auto dashedStart = [&](auto it) {
    while (it - tokens.begin() >= 2 && symbol(*(it - 1), '-') && part(*(it - 2)) &&
           (it - 1)->range.end == it->range.begin && (it - 2)->range.end == (it - 1)->range.begin)
      it -= 2;
    return it;
  };
  const bool trailing = symbol(*last, '-') || symbol(*last, '.');
  if (trailing && !followingClause && last->range.end == caret && last + 1 != tokens.end() &&
      (last + 1)->range.begin == caret && part(*(last + 1))) ++last;
  // The caret can also be in the middle of an existing dashed component.
  if (part(*last))
    while (tokens.end() - last >= 3 && symbol(*(last + 1), '-') && part(*(last + 2)) &&
           last->range.end == (last + 1)->range.begin && (last + 1)->range.end == (last + 2)->range.begin)
      last += 2;
  auto first = last;
  if (!part(*first)) {
    if (!trailing || first->range.end != caret || first == tokens.begin() ||
        (first - 1)->range.end != first->range.begin || !part(*(first - 1))) return;
    --first;
  }
  first = dashedStart(first);
  auto lead = first;
  if (first - tokens.begin() >= 2 && symbol(*(first - 1), '.') &&
      ((first - 2)->kind == TokenKind::Word || (first - 2)->kind == TokenKind::Identifier)) {
    const auto owner = first - 2;
    lead = dashedStart(owner);
    if (lead != owner && owner->range.end == (first - 1)->range.begin && (first - 1)->range.end == first->range.begin)
      first = lead;
  }
  if (first == last || first->kind != TokenKind::Word) return;
  const auto path = sql.substr(first->range.begin, last->range.end - first->range.begin);
  if (path.find('-') == std::string_view::npos) return;
  while (lead != tokens.begin() && (lead - 1)->kind == TokenKind::Comment) --lead;
  if (lead == tokens.begin() || (lead - 1)->kind != TokenKind::Word) return;
  const auto head = asciiUpper((lead - 1)->value);
  if (head == "FROM") {
    // FROM inside a scalar call or IS DISTINCT FROM introduces an expression.
    auto pos = lead - 1;
    while (pos != tokens.begin() && (pos - 1)->kind == TokenKind::Comment) --pos;
    if (pos != tokens.begin() && (pos - 1)->kind == TokenKind::Word && asciiUpper((pos - 1)->value) == "DISTINCT")
      return;
    int depth = 0;
    bool query = false;
    while (pos != tokens.begin()) {
      const auto &t = *--pos;
      if (symbol(t, ')')) ++depth;
      if (symbol(t, '(') && --depth < 0) return;
      if (depth || t.kind != TokenKind::Word) continue;
      const auto word = asciiUpper(t.value);
      if (word == "SELECT" || word == "DELETE") { query = true; break; }
    }
    if (!query) return;
  } else if (head != "JOIN" && head != "UPDATE" && head != "INTO" && head != "TABLE") return;
  first->range.end = last->range.end;
  first->value = path;
  tokens.erase(first + 1, last + 1);
}

// Some dialects admit non-ASCII punctuation in unquoted names. While
// editing "id，na|me＝...", do not replace both sides of a separator as
// one name. Only repair the current word, never strings or quoted names.
// Spaces retain byte offsets and keep adjacent signs from forming comments.
inline bool recoverCaretPunctuation(std::string &sql, const std::vector<Token> &tokens,
                                    std::size_t caret) {
  auto current = std::lower_bound(tokens.begin(), tokens.end(), caret,
      [](const Token &t, std::size_t pos) { return t.range.end < pos; });
  if (current != tokens.end() && current->range.end == caret && current->kind != TokenKind::Word)
    ++current;
  if (current == tokens.end() || current->kind != TokenKind::Word || current->range.begin > caret ||
      current->range.end > sql.size()) return false;
  bool changed = false;
  for (auto i = current->range.begin; i + 3 <= current->range.end; ++i) {
    if (sql[i] != '\xef' && sql[i] != '\xe3') continue;
    const auto ch = std::string_view(sql).substr(i, 3);
    constexpr std::string_view marks = "，、。　；（）．：＝＋－＊／＜＞";
    constexpr std::string_view asciiMarks = ",,  ;().:=+-*/<>";
    static_assert(marks.size() == asciiMarks.size() * 3);
    const auto offset = marks.find(ch);
    if (offset == std::string_view::npos) continue;
    const auto ascii = asciiMarks[offset / 3];
    sql[i] = sql[i + 2] = ' ';
    sql[i + 1] = ascii;
    changed = true;
    i += 2;
  }
  return changed;
}

// Repair only the analysis copy. Let normal lowering decide which outer
// relations are visible (scalar subqueries, LATERAL/APPLY, CTEs, shadowing).
// Never import aliases by scanning the parent text.
inline std::optional<std::string> recoverQueryTail(const Compilation &attempt, const NameCompletionProbe &probe) {
  const auto cursor = probe.offset;
  const auto &tokens = attempt.tokens;
  const auto &input = attempt.source.text();
  if (attempt.syntaxValid || input.size() > 128 * 1024 || tokens.size() > 8192 ||
      std::any_of(attempt.diagnostics.begin(), attempt.diagnostics.end(), [](const Diagnostic &d) {
        return d.code != DiagnosticCode::ExpectedToken && d.code != DiagnosticCode::UnsupportedSyntax;
      }))
    return {};
  if (dialectMatches(attempt.dialect, DialectCompletionTag::Oracle) && probe.oracleMergeTail) {
    const auto &[at, suffix] = *probe.oracleMergeTail;
    if (at <= cursor || at > input.size()) return {};
    auto repaired = input;
    repaired.insert(at, suffix);
    return repaired;
  }
  // The parser recognized a write target but the user has not entered
  // its value yet. Let ordinary binding resolve every joined table on retry.
  if (probe.kind == NameCompletionKind::UpdateAssignmentTarget || probe.oracleAssignmentTarget) {
    const auto target = std::find_if(tokens.begin(), tokens.end(),
        [&](const Token &t) { return t.range.begin == cursor; });
    if (target == tokens.end()) return {};
    const auto tail = std::find_if(target + 1, tokens.end(),
        [](const Token &t) { return t.kind != TokenKind::Comment; });
    const auto keyword = tail != tokens.end() && tail->kind == TokenKind::Word
                             ? asciiUpper(tail->value) : std::string{};
    if (tail == tokens.end() || tail->kind == TokenKind::End ||
        (tail->kind == TokenKind::Symbol && (tail->value == ";" || tail->value == ",")) ||
        keyword == "WHERE" || keyword == "FROM" || keyword == "OUTPUT" || keyword == "RETURNING") {
      auto repaired = input;
      repaired.insert(target->range.end, " = NULL ");
      return repaired;
    }
    return {};
  }
  struct Frame {
    bool query = false;
    bool derived = false;
    bool needsOn = false;
    bool pendingWith = false;
    const Token *call = nullptr;
    bool keyList = false;
    bool predicate = false;
    bool hasFrom = false;
  };
  Frame root;
  std::vector<Frame> stack;
  std::vector<const Token *> significant;
  auto word = [&](std::size_t back, std::string_view value) {
    if (back >= significant.size()) return false;
    const auto &t = *significant[significant.size() - 1 - back];
    return t.kind == TokenKind::Word && asciiUpper(t.value) == value;
  };
  const auto comparison = [&](const Token &op) {
    return op.kind == TokenKind::Symbol && (op.value == "=" || op.value == "<" ||
        op.value == ">" || op.value == "<=" || op.value == ">=" ||
        op.value == "<>" || op.value == "!=" || (isMySqlDialect(attempt.dialect) && op.value == "<=>"));
  };
  // The cursor placeholder is already a complete operand. Only repair
  // tails to its right, so source offsets through the cursor never move.
  const auto missingTail = [&]() -> std::string_view {
    if (significant.empty() || significant.back()->range.begin <= cursor) return {};
    std::size_t back = 0;
    for (auto it = significant.rbegin(); it != significant.rend() &&
         (*it)->kind == TokenKind::Symbol && (*it)->value == "("; ++it) ++back;
    // A missing sort key or page bound invalidates the entire SELECT,
    // including correlated references in an earlier JOIN. Supply only
    // constants in this query frame and let the dialect parser vet them.
    const auto &frame = stack.empty() ? root : stack.back();
    if (!back && frame.query) {
      const auto &last = *significant.back();
      if (word(0, "GROUP") || word(0, "ORDER")) return " BY NULL";
      if (frame.keyList && (word(0, "BY") || (last.kind == TokenKind::Symbol && last.value == ",")))
        return " NULL";
      if (frame.keyList && word(0, "NULLS")) return " LAST";
      if (word(0, "LIMIT")) return " 1";
      if (word(0, "OFFSET"))
        return completionDialectTraits(attempt.dialect).supportsOffsetRowsKeyword ? " 0 ROWS" : " 0";
      const auto fetching = [&](std::size_t n) {
        return word(n + 1, "FETCH") && (word(n, "FIRST") || word(n, "NEXT"));
      };
      if (fetching(0)) return " 1 ROWS ONLY";
      if (last.kind == TokenKind::Number && fetching(1)) return " ROWS ONLY";
      if ((word(0, "ROW") || word(0, "ROWS")) && fetching(2)) return " ONLY";
      if (last.kind == TokenKind::Number && word(1, "OFFSET") &&
          completionDialectTraits(attempt.dialect).supportsOffsetRowsKeyword) return " ROWS";
    }
    if (!back && word(0, "IN")) return " (NULL)";
    if (!back && word(0, "BETWEEN")) return " NULL AND NULL";
    if (!back && word(1, "BETWEEN") &&
        (significant.back()->kind == TokenKind::Number || significant.back()->kind == TokenKind::String))
      return " AND NULL";
    if (word(back, "FROM") && word(back + 1, "DISTINCT") &&
        (word(back + 2, "IS") || (word(back + 2, "NOT") && word(back + 3, "IS"))))
      return " NULL";
    if (word(back, "WHERE") || word(back, "HAVING") || word(back, "ON") ||
        word(back, "AND") || word(back, "OR"))
      return " 1=1";
    // An empty IN list (including an editor-inserted closing parenthesis)
    // needs a value, not another predicate. Only repair the analysis copy.
    const auto &last = *significant.back();
    if ((back && word(back, "IN")) ||
        (last.kind == TokenKind::Symbol && last.value == "," && !stack.empty() &&
         !stack.back().query && stack.back().call && stack.back().call->value.size() == 2 &&
         asciiUpper(stack.back().call->value) == "IN"))
      return " NULL";
    if (word(back, "LIKE") || word(back, "IS") || (word(back, "NOT") && word(back + 1, "IS")) ||
        (dialectMatches(attempt.dialect, DialectCompletionTag::PostgreSql) && word(back, "ILIKE")) ||
        (isMySqlDialect(attempt.dialect) && (word(back, "REGEXP") || word(back, "RLIKE"))))
      return " NULL";
    if (back >= significant.size()) return {};
    const auto &op = *significant[significant.size() - 1 - back];
    if (comparison(op))
      return " NULL";
    return {};
  };
  std::optional<std::size_t> insertion, projectionComma;
  std::optional<SourceRange> predicateTail;
  std::string repair;
  // A half-written join predicate can precede a complete WHERE, another
  // JOIN, or a grouping/sort clause. Keep the later sources and predicates
  // so normal lowering still determines visibility at the cursor.
  const auto predicateBoundary = [&](const Token &token, const std::string &keyword) {
    if (keyword == "WHERE" || keyword == "HAVING" || keyword == "JOIN" ||
        keyword == "UNION" || keyword == "EXCEPT" || keyword == "INTERSECT") return true;
    const bool list = keyword == "GROUP" || keyword == "ORDER";
    if (!list && keyword != "LEFT" && keyword != "RIGHT" && keyword != "FULL" &&
        keyword != "INNER" && keyword != "CROSS" && keyword != "NATURAL") return false;
    auto next = std::size_t(&token - tokens.data()) + 1;
    const auto take = [&](std::string_view expected) {
      while (next < tokens.size() && tokens[next].kind == TokenKind::Comment) ++next;
      if (next == tokens.size() || tokens[next].kind != TokenKind::Word ||
          asciiUpper(tokens[next].value) != expected) return false;
      ++next;
      return true;
    };
    if (list) return take("BY");
    // LEFT(...) and RIGHT(...) may be the missing operand themselves.
    take("OUTER");
    return take("JOIN");
  };
  const auto maskPredicateTail = [&] {
    if (predicateTail || significant.empty()) return;
    const auto &last = *significant.back();
    if (last.range.end <= cursor &&
        (word(0, "WHERE") || word(0, "HAVING") || word(0, "AND") || word(0, "OR") ||
         word(0, "LIKE") || word(0, "IS") || word(0, "IN") || comparison(last)))
      predicateTail = last.range;
  };
  // Repair an unfinished SELECT COUNT(| FROM t or SUM(ABS(| FROM t.
  // Never close across a query boundary or reinterpret FROM inside a
  // special expression such as EXTRACT or TRIM as a table clause.
  const auto openCalls = [&]() -> std::size_t {
    if (significant.empty() || significant.back()->range.begin != cursor) return 0;
    auto i = stack.size();
    while (i && !stack[i - 1].query) {
      const auto &frame = stack[i - 1];
      if (frame.derived || !frame.call || frame.call->value.size() > 64) return 0;
      const auto name = asciiUpper(frame.call->value);
      if (name == "EXTRACT" || name == "TRIM" || name == "SUBSTRING" || name == "SUBSTR" ||
          name == "OVERLAY") return 0;
      const auto op = builtinOperator({attempt.dialect, attempt.options.extension}, {name}, {false}, 1);
      if (!op || (op->kind != RoutineKind::Aggregate && op->kind != RoutineKind::Scalar)) return 0;
      --i;
    }
    return (i || root.query) ? stack.size() - i : 0;
  };
  // A later incomplete SELECT or sibling cannot change the scope inside a
  // closed CTE. Reuse the parser's exact boundary rather than guessing which
  // parenthesis closes the CTE or inventing a table after an unfinished FROM.
  std::size_t end = probe.completedCteEnd ? probe.completedCteEnd : input.size();
  bool select = false;
  for (const auto &token : tokens) {
    if (token.range.begin >= end) break;
    if (token.kind == TokenKind::Comment || token.kind == TokenKind::End) continue;
    if (token.kind == TokenKind::Symbol && token.value == ";") {
      if (token.range.begin > cursor) {
        end = token.range.begin;
        break;
      }
      significant.clear();
      predicateTail.reset();
      stack.clear();
      root = {};
      select = false;
      continue;
    }
    if (token.kind == TokenKind::Symbol && token.value == "(") {
      if (stack.size() >= std::min<std::size_t>(32, attempt.options.limits.nesting)) return {};
      const auto skip = word(0, "LATERAL") ? 1u : 0u;
      const bool join = word(skip, "JOIN");
      const bool derived = join || word(skip, "FROM") || word(skip, "APPLY") || skip;
      stack.push_back({false, derived, join && !word(skip + 1, "CROSS") && !word(skip + 1, "NATURAL")});
      if (!significant.empty() && significant.back()->kind == TokenKind::Word)
        stack.back().call = significant.back();
    } else if (token.kind == TokenKind::Symbol && token.value == ")") {
      if (stack.empty()) return {};
      // A closed derived table or CTE before the cursor may still be
      // missing the last predicate operand. Mask one dangling token in
      // place, so the alias, comments and original edit range never move.
      if (token.range.end <= cursor && stack.back().query && stack.back().predicate)
        maskPredicateTail();
      // Editors often auto-close a subquery before its WHERE is written.
      // Keep the closing parenthesis and all outer clauses intact. Only
      // attempt one interior repair, in the same bounded parser retry.
      if (!insertion && (root.query || std::any_of(stack.begin(), stack.end(),
          [](const Frame &frame) { return frame.query; }))) {
        repair = missingTail();
        if (!repair.empty()) insertion = token.range.begin;
      }
      stack.pop_back();
    } else if (token.kind == TokenKind::Word) {
      const auto keyword = asciiUpper(token.value);
      if (!insertion && !projectionComma && keyword == "FROM") {
        // A comma left before FROM prevents the parser from constructing
        // the join tree. Blank just that byte on the retry, even when it
        // precedes the caret. The original offsets and comments stay intact.
        if ((stack.empty() ? root : stack.back()).query && !significant.empty() &&
            significant.back()->kind == TokenKind::Symbol && significant.back()->value == ",") {
          projectionComma = significant.back()->range.begin;
        } else if (const auto count = openCalls()) {
          insertion = token.range.begin;
          repair.assign(count, ')');
          stack.resize(stack.size() - count);
        }
      }
      auto &frame = stack.empty() ? root : stack.back();
      if (keyword == "SELECT") frame.hasFrom = false;
      if (frame.query && keyword == "FROM" && !word(0, "DISTINCT")) frame.hasFrom = true;
      if (frame.query && frame.predicate && predicateBoundary(token, keyword)) {
        if (token.range.begin <= cursor) {
          maskPredicateTail();
        } else if (!insertion) {
          const auto operand = missingTail();
          if (!operand.empty()) {
            insertion = token.range.begin;
            repair = std::string(operand) + " ";
          }
        }
      }
      if (frame.query && (keyword == "WHERE" || keyword == "HAVING" || keyword == "ON"))
        frame.predicate = true;
      else if (frame.predicate && (keyword == "GROUP" || keyword == "ORDER" || keyword == "LIMIT" ||
               keyword == "JOIN" || keyword == "UNION" || keyword == "EXCEPT" || keyword == "INTERSECT" ||
               keyword == "SELECT" || keyword == "OFFSET" || keyword == "FETCH" || keyword == "WINDOW"))
        frame.predicate = false;
      if (frame.query && keyword == "BY" && (word(0, "ORDER") || word(0, "GROUP")))
        frame.keyList = true;
      else if (frame.keyList && (keyword == "HAVING" || keyword == "WINDOW" || keyword == "QUALIFY" ||
               keyword == "LIMIT" || keyword == "OFFSET" || keyword == "FETCH" || keyword == "FOR" ||
               keyword == "UNION" || keyword == "INTERSECT" || keyword == "EXCEPT" || keyword == "SELECT"))
        frame.keyList = false;
      // Only a query-leading WITH starts a CTE list. A SELECT inside an
      // AS (...) child must not satisfy its parent's missing statement.
      if (keyword == "WITH" && (significant.empty() ||
          (significant.back()->kind == TokenKind::Symbol && significant.back()->value == "("))) {
        frame.pendingWith = true;
      } else if (keyword == "SELECT") {
        select = true;
        frame.query = true;
        frame.pendingWith = false;
      } else if (frame.pendingWith && (keyword == "INSERT" || keyword == "UPDATE" ||
                 keyword == "DELETE" || keyword == "MERGE" || keyword == "VALUES" || keyword == "TABLE")) {
        frame.pendingWith = false;
      }
    }
    significant.push_back(&token);
  }
  if (!select || significant.empty() || cursor >= end) return {};
  std::string suffix(missingTail());
  const auto &last = *significant.back();
  // An unwritten right operand cannot supply columns. Omit its dangling
  // join introducer on the analysis copy, keeping complete CTEs, derived
  // tables and earlier ON scopes. Never drop an actual source or alias.
  const auto &tailFrame = stack.empty() ? root : stack.back();
  const bool apply = dialectMatches(attempt.dialect, DialectCompletionTag::SqlServer) && word(0, "APPLY") &&
                     (word(1, "CROSS") || word(1, "OUTER"));
  bool unfinishedJoin = false;
  if (tailFrame.hasFrom && last.range.begin > cursor && (word(0, "JOIN") || apply)) {
    std::size_t back = 1;
    if (apply) ++back;
    else {
      if (word(back, "OUTER")) ++back;
      if (word(back, "LEFT") || word(back, "RIGHT") || word(back, "FULL") ||
          word(back, "INNER") || word(back, "CROSS")) ++back;
      if (word(back, "NATURAL")) ++back;
    }
    const auto begin = significant[significant.size() - back]->range.begin;
    if (begin > cursor && (!insertion || *insertion <= begin)) {
      end = begin;
      unfinishedJoin = true;
    }
  }
  if (last.range.begin > cursor && last.kind == TokenKind::Symbol && last.value == "," &&
      (stack.empty() ? root : stack.back()).pendingWith && significant.size() >= 2 &&
      significant[significant.size() - 2]->kind == TokenKind::Symbol &&
      significant[significant.size() - 2]->value == ")")
    end = last.range.begin; // Drop the separator of an unwritten next CTE.
  // At the end of a partially typed scalar expression, the cursor token
  // is already a complete operand. Balance only the analysis copy, within
  // the same budgets as subquery recovery. Never invent a derived source.
  const bool openExpression = !stack.empty() && significant.back()->range.begin == cursor &&
      std::none_of(stack.begin(), stack.end(), [](const Frame &f) { return f.derived; });
  if (!unfinishedJoin && !predicateTail && !insertion && !projectionComma && suffix.empty() && !root.pendingWith && !openExpression &&
      std::none_of(stack.begin(), stack.end(), [](const Frame &f) { return f.query || f.pendingWith; }))
    return {};
  // A line break also closes any trailing single-line comment.
  suffix.insert(0, 1, '\n');
  const auto outerSelect = completionDialectTraits(attempt.dialect).supportsDualTable ? " SELECT 1 FROM DUAL" : " SELECT 1";
  for (std::size_t i = stack.size(); i > 0; --i) {
    const auto &frame = stack[i - 1];
    if (frame.pendingWith) suffix += outerSelect;
    suffix += ')';
    if ((frame.query || frame.pendingWith) && frame.derived && frame.needsOn)
      suffix += completionDialectTraits(attempt.dialect).supportsOnTrueJoin ? " ON TRUE" : " ON 1=1";
  }
  if (root.pendingWith) suffix += outerSelect;
  auto repaired = input.substr(0, end);
  if (projectionComma && *projectionComma < repaired.size()) repaired[*projectionComma] = ' ';
  if (predicateTail && predicateTail->end <= repaired.size())
    std::fill(repaired.begin() + predicateTail->begin, repaired.begin() + predicateTail->end, ' ');
  if (insertion) repaired.insert(*insertion, repair);
  repaired += suffix;
  return repaired;
}
} // namespace quesail::sql::compiler::detail

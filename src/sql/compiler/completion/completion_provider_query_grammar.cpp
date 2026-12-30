#include "completion_internal.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"

namespace quesail::sql::compiler::completion_detail {

namespace {

bool isStringLikeType(ValueType category, TypeFamily family) {
  if (category == ValueType::String) return true;
  return family == TypeFamily::String ||
         family == TypeFamily::Character ||
         family == TypeFamily::VarCharacter;
}

} // namespace

auto Completer::predicateOperatorGrammar() -> bool {
    if (before.empty() || parameterPrefix || quotedPrefix || !qualifier.empty() || followingDot)
      return false;
    if (before.back().kind == TokenKind::End || before.back().range.end > result.replacement.begin)
      return false;
    if (isInterSystemsSql(dialect) && !prefix.empty() && prefix.front() == '%')
      return false;

    std::vector<const Token *> terms;
    std::size_t closed = 0;
    for (std::size_t i = before.size(), scanned = 0; i && scanned < 384; --i, ++scanned) {
      if ((scanned & 63u) == 0) stop();
      const auto &t = before.at(i - 1);
      if (t.kind == TokenKind::Comment) continue;
      if (t.kind == TokenKind::Symbol && t.value == ")") {
        if (!closed) terms.push_back(&t);
        ++closed;
        continue;
      }
      if (t.kind == TokenKind::Symbol && t.value == "(") {
        if (!closed) break;
        --closed;
        continue;
      }
      if (closed) continue;
      if (t.kind == TokenKind::Symbol && t.value == ";") break;
      terms.push_back(&t);
      if (t.kind == TokenKind::Word) {
        const auto w = fold(t.value);
        if (w == "SELECT" || w == "UPDATE" || w == "DELETE" || w == "MERGE") break;
      }
    }
    if (terms.size() < 2) return false;
    std::reverse(terms.begin(), terms.end());

    const auto word = [&](std::size_t i) -> std::string {
      return i < terms.size() && terms[i]->kind == TokenKind::Word ? fold(terms[i]->value) : std::string{};
    };
    std::size_t head = 0;
    bool hasHead = false;
    for (std::size_t i = 0; i < terms.size(); ++i) {
      const auto token = word(i);
      if (token.empty()) continue;
      if (i > 0 && isSymbol(*terms[i - 1], ".")) continue;
      if (dialectMatches(dialect, DialectCompletionTag::Db2) && token == "ORDER" && word(i + 1) == "OF") continue;
      if (isUniversalClauseBoundary(token)) {
        head = i;
        hasHead = true;
      }
    }
    if (!hasHead) return false;

    const DialectProfile profile{dialect, options.language.extension};
    const auto traits = dialectSyntaxTraits(profile);
    const auto clause = word(head);
    const bool hierarchyClause = traits.supportsHierarchyClauses && (clause == "CONNECT" || clause == "START");
    bool allowedClause = isPredicateClauseHead(profile, clause);
    if (clause == "ON") {
      for (std::size_t i = 0; i < head; ++i) {
        const auto w = word(i);
        if (w == "JOIN" || w == "APPLY" || w == "USING" || w == "MERGE") {
          allowedClause = true;
          break;
        }
      }
    } else if (clause == "WHEN") {
      allowedClause = !caseFrames.empty() && caseFrames.back().phase == CasePhase::Condition;
    }
    if (!allowedClause) return false;

    std::size_t predStart = head + 1;
    if (clause == "CONNECT" && word(predStart) == "BY") {
      ++predStart;
      if (dialectMatches(dialect, DialectCompletionTag::Oracle) && word(predStart) == "NOCYCLE") ++predStart;
    } else if (clause == "START" && word(predStart) == "WITH") {
      ++predStart;
    }
    if (predStart >= terms.size()) return false;

    enum class Stage {
      Start,
      Operand,
      Dot,
      ExprInfix,
      AfterNot,
      AfterIs,
      AfterIsNot,
      AfterIsDistinct,
      AfterNotSimilar,
      AfterPredicateOp,
      AfterBetween,
      AfterBetweenLow,
      AfterBetweenAnd,
      Complete
    };

    const auto isComparisonSym = [](std::string_view v) {
      return v == "=" || v == "!=" || v == "<>" || v == "<" || v == "<=" ||
             v == ">" || v == ">=" || v == "<=>";
    };
    const auto isExprInfixSym = [](std::string_view v) {
      return v == "+" || v == "-" || v == "*" || v == "/" || v == "%" ||
             v == "||" || v == "->" || v == "->>" || v == "#>" || v == "#>>" ||
             v == "::";
    };
    const auto isOperandToken = [](const Token &t) {
      return ident(t) || t.kind == TokenKind::String || t.kind == TokenKind::Number ||
             t.kind == TokenKind::BinaryLiteral || t.kind == TokenKind::Variable;
    };

    Stage stage = Stage::Start;
    for (std::size_t i = predStart; i < terms.size(); ++i) {
      const auto &tok = *terms[i];
      const auto w = tok.kind == TokenKind::Word ? fold(tok.value) : std::string{};
      if (w == "AND") {
        if (stage == Stage::AfterBetweenLow) stage = Stage::AfterBetweenAnd;
        else stage = Stage::Start;
        continue;
      }
      if (w == "OR") {
        stage = Stage::Start;
        continue;
      }
      if (stage == Stage::Start) {
        if (w == "NOT" || (hierarchyClause && w == "PRIOR")) continue;
        if (w == "EXISTS") {
          stage = Stage::AfterPredicateOp;
          continue;
        }
        if (isOperandToken(tok)) stage = Stage::Operand;
        else if (isSymbol(tok, ")")) stage = Stage::Complete;
        else stage = Stage::ExprInfix;
        continue;
      }
      if (stage == Stage::Dot) {
        if (ident(tok)) stage = Stage::Operand;
        else stage = Stage::ExprInfix;
        continue;
      }
      if (stage == Stage::ExprInfix) {
        if (isOperandToken(tok) || isSymbol(tok, ")")) stage = Stage::Operand;
        continue;
      }
      if (stage == Stage::Operand) {
        if (isSymbol(tok, ".")) {
          stage = Stage::Dot;
        } else if (isSymbol(tok, ")")) {
          stage = Stage::Operand;
        } else if (tok.kind == TokenKind::Symbol && isExprInfixSym(tok.value)) {
          stage = Stage::ExprInfix;
        } else if (tok.kind == TokenKind::Symbol && isComparisonSym(tok.value)) {
          stage = Stage::AfterPredicateOp;
        } else if (w == "NOT") {
          stage = Stage::AfterNot;
        } else if (w == "IS") {
          stage = Stage::AfterIs;
        } else if (w == "BETWEEN") {
          stage = Stage::AfterBetween;
        } else if (w == "LIKE" || w == "ILIKE" || w == "IN" || w == "REGEXP" || w == "RLIKE" || w == "GLOB") {
          stage = Stage::AfterPredicateOp;
        } else if (w == "SIMILAR") {
          stage = Stage::AfterNotSimilar;
        } else if (tok.kind == TokenKind::Word) {
          stage = Stage::Operand;
        } else {
          stage = Stage::Complete;
        }
        continue;
      }
      if (stage == Stage::AfterNot) {
        if (w == "LIKE" || w == "ILIKE" || w == "IN" || w == "REGEXP" || w == "RLIKE" || w == "GLOB") {
          stage = Stage::AfterPredicateOp;
        } else if (w == "BETWEEN") {
          stage = Stage::AfterBetween;
        } else if (w == "SIMILAR") {
          stage = Stage::AfterNotSimilar;
        } else {
          stage = Stage::AfterPredicateOp;
        }
        continue;
      }
      if (stage == Stage::AfterNotSimilar) {
        if (w == "TO") stage = Stage::AfterPredicateOp;
        else stage = Stage::Complete;
        continue;
      }
      if (stage == Stage::AfterIs) {
        if (w == "NOT") stage = Stage::AfterIsNot;
        else if (w == "DISTINCT") stage = Stage::AfterIsDistinct;
        else stage = Stage::Complete;
        continue;
      }
      if (stage == Stage::AfterIsNot) {
        if (w == "DISTINCT") stage = Stage::AfterIsDistinct;
        else stage = Stage::Complete;
        continue;
      }
      if (stage == Stage::AfterIsDistinct) {
        if (w == "FROM") stage = Stage::AfterPredicateOp;
        else stage = Stage::Complete;
        continue;
      }
      if (stage == Stage::AfterBetween) {
        if (isOperandToken(tok) || isSymbol(tok, ")")) stage = Stage::AfterBetweenLow;
        continue;
      }
      if (stage == Stage::AfterBetweenLow) {
        continue;
      }
      if (stage == Stage::AfterBetweenAnd || stage == Stage::AfterPredicateOp) {
        stage = Stage::Complete;
        continue;
      }
      // Stage::Complete stays Complete until AND / OR resets it.
    }

    if (stage != Stage::Operand && stage != Stage::AfterNot &&
        stage != Stage::AfterIs && stage != Stage::AfterIsNot)
      return false;

    const auto next = nextCompletionToken();
    const bool operatorAlreadyFollows = next != tokens.end() && (
        (next->kind == TokenKind::Symbol && isComparisonSym(next->value)) ||
        (next->kind == TokenKind::Word && [&]() {
          const auto nw = fold(next->value);
          return nw == "LIKE" || nw == "ILIKE" || nw == "IN" || nw == "BETWEEN" ||
                 nw == "IS" || nw == "NOT" || nw == "REGEXP" || nw == "RLIKE" ||
                 nw == "SIMILAR" || nw == "GLOB";
        }()));
    if (operatorAlreadyFollows) return false;

    const bool literalFollows = next != tokens.end() &&
        (next->kind == TokenKind::String || next->kind == TokenKind::BinaryLiteral);
    const bool parenFollows = next != tokens.end() && isSymbol(*next, "(");
    const bool valueFollows = literalFollows || parenFollows || (next != tokens.end() && (
        next->kind == TokenKind::Number || next->kind == TokenKind::Identifier ||
        next->kind == TokenKind::Variable ||
        (next->kind == TokenKind::Word && [&]() {
          const auto nw = fold(next->value);
          static constexpr std::array<std::string_view, 20> clauseStop{{
              "AND", "ELSE", "END", "EXCEPT", "FETCH", "FOR", "FROM", "GROUP",
              "HAVING", "INTERSECT", "LIMIT", "OFFSET", "OR", "ORDER", "QUALIFY",
              "RETURNING", "THEN", "UNION", "WHERE", "WINDOW"}};
          static_assert(isSortedWords(clauseStop));
          return !containsSortedWord(clauseStop, nw);
        }())));
    const bool needsTrailingSpace = next != tokens.end() && next->kind != TokenKind::End &&
        next->range.begin == result.replacement.end;
    const std::string pad = needsTrailingSpace ? " " : "";

    std::size_t operandEnd = before.size();
    if (stage == Stage::AfterNot || stage == Stage::AfterIs || stage == Stage::AfterIsNot) {
      std::size_t skipWords = (stage == Stage::AfterIsNot) ? 2 : 1;
      for (std::size_t idx = before.size(); idx > 0 && skipWords > 0; --idx) {
        if (before[idx - 1].kind == TokenKind::Comment) continue;
        --skipWords;
        operandEnd = idx - 1;
      }
    }
    const auto lhsType = resolvePrecedingColumnType(operandEnd);
    const bool isStringLhs = lhsType && isStringLikeType(lhsType->category, lhsType->family);
    const bool isTemporalLhs = lhsType &&
        (lhsType->family == TypeFamily::Date ||
         lhsType->family == TypeFamily::Time ||
         lhsType->family == TypeFamily::Timestamp);
    const bool isBooleanLhs = lhsType &&
        (lhsType->category == ValueType::Boolean || lhsType->family == TypeFamily::Boolean);
    const bool isJsonLhs = dialectMatches(dialect, DialectCompletionTag::PostgreSql) && lhsType && lhsType->isJson;

    std::vector<PredicateOperatorChoice> choices;
    const char quoteCh = traits.preferredStringLiteralQuote;
    auto makeLikeChoice = [&](const std::string &kw, const char *detail, int priority) -> PredicateOperatorChoice {
      if (isStringLhs && !literalFollows && !valueFollows && options.snippets) {
        const std::string tpl = kw + " " + quoteCh + "%%" + quoteCh;
        return {kw, tpl, detail, CompletionKind::Snippet, priority, kw.size() + 3, true};
      }
      return {kw, kw + pad, detail, CompletionKind::Keyword, priority, std::string::npos, true};
    };

    if (stage == Stage::AfterIs) {
      choices.push_back({"NULL", "NULL" + pad, "null predicate", CompletionKind::Keyword, 165, std::string::npos, true});
      choices.push_back({"NOT NULL", "NOT NULL" + pad, "non-null predicate", CompletionKind::Keyword, 164, std::string::npos, true});
      if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Trino)) {
        choices.push_back({"DISTINCT FROM", "DISTINCT FROM" + pad, "null-safe inequality", CompletionKind::Keyword, 152, std::string::npos, true});
        choices.push_back({"NOT DISTINCT FROM", "NOT DISTINCT FROM" + pad, "null-safe equality", CompletionKind::Keyword, 151, std::string::npos, true});
      }
      if (isBooleanLhs) {
        choices.push_back({"TRUE", "TRUE" + pad, "boolean check", CompletionKind::Keyword, 158, std::string::npos, true});
        choices.push_back({"FALSE", "FALSE" + pad, "boolean check", CompletionKind::Keyword, 157, std::string::npos, true});
      }
    } else if (stage == Stage::AfterIsNot) {
      choices.push_back({"NULL", "NULL" + pad, "non-null predicate", CompletionKind::Keyword, 165, std::string::npos, true});
      if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Trino)) {
        choices.push_back({"DISTINCT FROM", "DISTINCT FROM" + pad, "null-safe equality", CompletionKind::Keyword, 152, std::string::npos, true});
      }
      if (isBooleanLhs) {
        choices.push_back({"TRUE", "TRUE" + pad, "boolean check", CompletionKind::Keyword, 158, std::string::npos, true});
        choices.push_back({"FALSE", "FALSE" + pad, "boolean check", CompletionKind::Keyword, 157, std::string::npos, true});
      }
    } else if (stage == Stage::AfterNot) {
      choices.push_back(makeLikeChoice("LIKE", "pattern negation", isStringLhs ? 165 : 155));
      if (traits.supportsIlike)
        choices.push_back(makeLikeChoice("ILIKE", "case-insensitive pattern negation", isStringLhs ? 164 : 154));
      if (options.snippets && !valueFollows && !parenFollows)
        choices.push_back({"IN", "IN ()", "list exclusion", CompletionKind::Snippet, 158, 4, true});
      else
        choices.push_back({"IN", "IN" + pad, "list exclusion", CompletionKind::Keyword, 158, std::string::npos, true});
      choices.push_back({"BETWEEN", "BETWEEN" + pad, "range exclusion", CompletionKind::Keyword, 156, std::string::npos, true});
      if (traits.supportsRegexp)
        choices.push_back({"REGEXP", "REGEXP" + pad, "regular expression negation", CompletionKind::Keyword, 149, std::string::npos, true});
      if (traits.supportsRlike)
        choices.push_back({"RLIKE", "RLIKE" + pad, "regular expression negation", CompletionKind::Keyword, 148, std::string::npos, true});
      if (traits.supportsSimilarTo)
        choices.push_back({"SIMILAR TO", "SIMILAR TO" + pad, "SQL pattern negation", CompletionKind::Keyword, 147, std::string::npos, true});
    } else if (isJsonLhs) {
      // Stage::Operand on PostgreSQL JSON / JSONB column
      choices.push_back({"->>", "->>", "extract JSON field as text", CompletionKind::Keyword, 166, std::string::npos, false});
      choices.push_back({"->", "->", "extract JSON object field", CompletionKind::Keyword, 165, std::string::npos, false});
      choices.push_back({"@>", "@>" + pad, "JSON contains", CompletionKind::Keyword, 164, std::string::npos, false});
      choices.push_back({"?", "?" + pad, "JSON key exists", CompletionKind::Keyword, 163, std::string::npos, false});
      choices.push_back({"IS NULL", "IS NULL" + pad, "null predicate", CompletionKind::Keyword, 156, std::string::npos, true});
      choices.push_back({"IS NOT NULL", "IS NOT NULL" + pad, "non-null predicate", CompletionKind::Keyword, 155, std::string::npos, true});
      choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, 154, std::string::npos, false});
      choices.push_back({"<>", "<>" + pad, "inequality comparison", CompletionKind::Keyword, 153, std::string::npos, false});
    } else if (isBooleanLhs) {
      // Stage::Operand on Boolean column
      choices.push_back({"IS TRUE", "IS TRUE" + pad, "true check", CompletionKind::Keyword, 166, std::string::npos, true});
      choices.push_back({"IS FALSE", "IS FALSE" + pad, "false check", CompletionKind::Keyword, 165, std::string::npos, true});
      choices.push_back({"IS NULL", "IS NULL" + pad, "null predicate", CompletionKind::Keyword, 164, std::string::npos, true});
      choices.push_back({"IS NOT NULL", "IS NOT NULL" + pad, "non-null predicate", CompletionKind::Keyword, 163, std::string::npos, true});
      choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, 162, std::string::npos, false});
      choices.push_back({"<>", "<>" + pad, "inequality comparison", CompletionKind::Keyword, 158, std::string::npos, false});
      choices.push_back({"!=", "!=" + pad, "inequality comparison", CompletionKind::Keyword, 157, std::string::npos, false});
      choices.push_back({"IS", "IS" + pad, "boolean or null predicate", CompletionKind::Keyword, 150, std::string::npos, true});
      choices.push_back(makeLikeChoice("LIKE", "pattern matching", 140));
    } else if (isTemporalLhs) {
      // Stage::Operand on Date / Time / Timestamp column
      if (!literalFollows) {
        choices.push_back({">=", ">=" + pad, "greater-or-equal comparison", CompletionKind::Keyword, 166, std::string::npos, false});
        choices.push_back({"<=", "<=" + pad, "less-or-equal comparison", CompletionKind::Keyword, 165, std::string::npos, false});
        if (options.snippets && !valueFollows && !parenFollows) {
          choices.push_back({"BETWEEN", "BETWEEN  AND ", "inclusive range", CompletionKind::Snippet, 164, 8, true});
        } else {
          choices.push_back({"BETWEEN", "BETWEEN" + pad, "inclusive range", CompletionKind::Keyword, 164, std::string::npos, true});
        }
        choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, 163, std::string::npos, false});
        choices.push_back({">", ">" + pad, "greater-than comparison", CompletionKind::Keyword, 162, std::string::npos, false});
        choices.push_back({"<", "<" + pad, "less-than comparison", CompletionKind::Keyword, 161, std::string::npos, false});
        choices.push_back({"<>", "<>" + pad, "inequality comparison", CompletionKind::Keyword, 160, std::string::npos, false});
        choices.push_back({"!=", "!=" + pad, "inequality comparison", CompletionKind::Keyword, 159, std::string::npos, false});
        if (options.snippets && !valueFollows && !parenFollows) {
          const bool lower = options.keywordCase == KeywordCase::Lower;
          if (lhsType->family == TypeFamily::Date) {
            choices.push_back({">= CURRENT_DATE", lower ? ">= current_date" : ">= CURRENT_DATE",
                               "on or after today", CompletionKind::Snippet, 158, std::string::npos, false});
          } else {
            choices.push_back({">= CURRENT_TIMESTAMP", lower ? ">= current_timestamp" : ">= CURRENT_TIMESTAMP",
                               "on or after now", CompletionKind::Snippet, 158, std::string::npos, false});
          }
        }
        if (options.snippets && !valueFollows && !parenFollows) {
          choices.push_back({"IN", "IN ()", "set membership", CompletionKind::Snippet, 156, 4, true});
          choices.push_back({"NOT IN", "NOT IN ()", "set exclusion", CompletionKind::Snippet, 152, 8, true});
        } else {
          choices.push_back({"IN", "IN" + pad, "set membership", CompletionKind::Keyword, 156, std::string::npos, true});
          choices.push_back({"NOT IN", "NOT IN" + pad, "set exclusion", CompletionKind::Keyword, 152, std::string::npos, true});
        }
        choices.push_back({"IS NULL", "IS NULL" + pad, "null predicate", CompletionKind::Keyword, 155, std::string::npos, true});
        choices.push_back({"IS NOT NULL", "IS NOT NULL" + pad, "non-null predicate", CompletionKind::Keyword, 154, std::string::npos, true});
      } else {
        choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, 163, std::string::npos, false});
        choices.push_back({">=", ">=" + pad, "greater-or-equal comparison", CompletionKind::Keyword, 166, std::string::npos, false});
        choices.push_back({"<=", "<=" + pad, "less-or-equal comparison", CompletionKind::Keyword, 165, std::string::npos, false});
      }
      choices.push_back(makeLikeChoice("LIKE", "pattern matching", 142));
    } else {
      // Stage::Operand
      const int likePrio = isStringLhs ? 166 : 150;
      const int eqPrio = isStringLhs ? 160 : 165;
      choices.push_back(makeLikeChoice("LIKE", "pattern matching", likePrio));
      if (traits.supportsIlike)
        choices.push_back(makeLikeChoice("ILIKE", "case-insensitive pattern matching", likePrio - 1));
      choices.push_back(makeLikeChoice("NOT LIKE", "pattern negation", likePrio - 4));
      if (traits.supportsIlike)
        choices.push_back(makeLikeChoice("NOT ILIKE", "case-insensitive pattern negation", likePrio - 5));
      if (!literalFollows) {
        choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, eqPrio, std::string::npos, false});
        choices.push_back({"<>", "<>" + pad, "inequality comparison", CompletionKind::Keyword, eqPrio - 2, std::string::npos, false});
        choices.push_back({"!=", "!=" + pad, "inequality comparison", CompletionKind::Keyword, eqPrio - 3, std::string::npos, false});
        if (!isStringLhs) {
          choices.push_back({">", ">" + pad, "greater-than comparison", CompletionKind::Keyword, 159, std::string::npos, false});
          choices.push_back({"<", "<" + pad, "less-than comparison", CompletionKind::Keyword, 158, std::string::npos, false});
          choices.push_back({">=", ">=" + pad, "greater-or-equal comparison", CompletionKind::Keyword, 157, std::string::npos, false});
          choices.push_back({"<=", "<=" + pad, "less-or-equal comparison", CompletionKind::Keyword, 156, std::string::npos, false});
        }
      } else {
        choices.push_back({"=", "=" + pad, "equality comparison", CompletionKind::Keyword, 160, std::string::npos, false});
        choices.push_back({"<>", "<>" + pad, "inequality comparison", CompletionKind::Keyword, 155, std::string::npos, false});
        choices.push_back({"!=", "!=" + pad, "inequality comparison", CompletionKind::Keyword, 154, std::string::npos, false});
      }
      if (!literalFollows) {
        if (options.snippets && !valueFollows && !parenFollows) {
          choices.push_back({"IN", "IN ()", "set membership", CompletionKind::Snippet, 159, 4, true});
          choices.push_back({"NOT IN", "NOT IN ()", "set exclusion", CompletionKind::Snippet, 153, 8, true});
          choices.push_back({"BETWEEN", "BETWEEN  AND ", "inclusive range", CompletionKind::Snippet, 157, 8, true});
        } else {
          choices.push_back({"IN", "IN" + pad, "set membership", CompletionKind::Keyword, 159, std::string::npos, true});
          choices.push_back({"NOT IN", "NOT IN" + pad, "set exclusion", CompletionKind::Keyword, 153, std::string::npos, true});
          choices.push_back({"BETWEEN", "BETWEEN" + pad, "inclusive range", CompletionKind::Keyword, 157, std::string::npos, true});
        }
        choices.push_back({"IS NULL", "IS NULL" + pad, "null predicate", CompletionKind::Keyword, 155, std::string::npos, true});
        choices.push_back({"IS NOT NULL", "IS NOT NULL" + pad, "non-null predicate", CompletionKind::Keyword, 154, std::string::npos, true});
        choices.push_back({"IS", "IS" + pad, "null or boolean predicate", CompletionKind::Keyword, 149, std::string::npos, true});
      }
      if (traits.supportsRegexp)
        choices.push_back({"REGEXP", "REGEXP" + pad, "regular expression match", CompletionKind::Keyword, isStringLhs ? 156 : 146, std::string::npos, true});
      if (traits.supportsRlike)
        choices.push_back({"RLIKE", "RLIKE" + pad, "regular expression match", CompletionKind::Keyword, isStringLhs ? 155 : 145, std::string::npos, true});
      if (traits.supportsSimilarTo)
        choices.push_back({"SIMILAR TO", "SIMILAR TO" + pad, "SQL pattern match", CompletionKind::Keyword, isStringLhs ? 154 : 144, std::string::npos, true});
    }

    const auto typed = fold(prefix);
    if (!typed.empty()) {
      const bool hasMatch = std::any_of(choices.begin(), choices.end(), [&](const auto &choice) {
        return nameMatch(choice.label, prefix, true, false).has_value() ||
               choice.label.rfind(typed, 0) == 0;
      });
      if (!hasMatch) return false;
    }

    predicateOperatorChoices = std::move(choices);
    expect = Expect::PredicateOperator;
    return true;
  }

auto Completer::selectContinuationGrammar(bool historicalAlias) -> bool {
    if (before.size() < 2 || parameterPrefix ||
        (!qualifier.empty() && !dialectMatches(dialect, DialectCompletionTag::Oracle))) return false;
    // Read the nearest query block to the left of the cursor. Completed
    // nested expressions are opaque, and an unmatched '(' ends this block.
    std::vector<const Token *> terms;
    std::size_t closed = 0;
    bool foundSelect = false;
    for (std::size_t i = before.size(), scanned = 0; i && scanned < 384; --i, ++scanned) {
      if ((scanned & 63u) == 0) stop();
      const auto &t = before.at(i - 1);
      if (t.kind == TokenKind::Symbol && t.value == ")") {
        if (!closed) terms.push_back(&t);
        ++closed;
        continue;
      }
      if (t.kind == TokenKind::Symbol && t.value == "(") {
        if (!closed) break;
        --closed;
        continue;
      }
      if (closed) continue;
      if (t.kind == TokenKind::Symbol && t.value == ";") break;
      terms.push_back(&t);
      if (t.kind == TokenKind::Word && fold(t.value) == "SELECT") {
        foundSelect = true;
        break;
      }
    }
    if (!foundSelect || terms.size() < 2) return false;
    std::reverse(terms.begin(), terms.end());
    const auto word = [&](std::size_t i) {
      return i < terms.size() && terms[i]->kind == TokenKind::Word ? fold(terms[i]->value) : std::string{};
    };
    const auto lastIndex = terms.size() - 1;
    const auto last = word(lastIndex);
    std::size_t head = 0;
    static constexpr std::array<std::string_view, 22> clauses{{
        "APPLY", "CONNECT", "EXCEPT", "FETCH", "FOR", "FROM", "GROUP", "HAVING",
        "INTERSECT", "INTO", "JOIN", "LIMIT", "OFFSET", "ON", "ORDER", "QUALIFY",
        "RETURNING", "START", "UNION", "USING", "WHERE", "WINDOW"}};
    static_assert(isSortedWords(clauses));
    using Wait = RowLockWaitGrammar;
    const auto locks = rowLockGrammar(dialect, options.language);
    const bool postgresRowLocks = locks.keyStrengths;
    const bool oracleHierarchy = dialectMatches(dialect, DialectCompletionTag::Oracle);
    const bool hierarchyGrammar = oracleHierarchy || dialectMatches(dialect, DialectCompletionTag::Exasol);
    const bool locksColumns = locks.targets == RowLockTargets::Columns;
    const bool oracleExtendedWait =
        featureStatus(dialect, options.language, SqlFeature::OracleExtendedRowLockWait) == FeatureStatus::Available;
    const bool legacyLocks = locks.legacyShare != Wait::Unavailable;
    const bool rowLocks = locks.update != Wait::Unavailable;
    const bool forShare = locks.share != Wait::Unavailable;
    const bool lockTargets = locks.targets != RowLockTargets::None;
    for (std::size_t i = 1; i <= lastIndex; ++i) {
      const auto token = word(i);
      if (dialectMatches(dialect, DialectCompletionTag::Db2) && token == "ORDER" && word(i + 1) == "OF") continue;
      if (((containsSortedWord(clauses, token) && (token != "APPLY" || dialectMatches(dialect, DialectCompletionTag::SqlServer) ||
           (dialectMatches(dialect, DialectCompletionTag::Oracle) && (word(i - 1) == "CROSS" || word(i - 1) == "OUTER")))) ||
           (legacyLocks && token == "LOCK")) &&
          terms[i-1]->value != ".") head = i;
    }
    const auto clause = word(head);
    if (historicalAlias) {
      // AS normally starts a new alias. Only a named FROM relation in
      // this query block can also introduce AS OF SYSTEM TIME here.
      if (clause != "FROM" || lastIndex < head + 2 || !ident(*terms[head + 1])) return false;
      for (auto i = head + 2; i < lastIndex; i += 2)
        if (!isSymbol(*terms[i], ".") || i + 1 == lastIndex || !ident(*terms[i + 1])) return false;
      keywordChoices = {"OF SYSTEM TIME"};
      expect = Expect::SelectContinuation;
      return true;
    }
    const auto &end = *terms.back();
    static constexpr std::array<std::string_view, 19> incomplete{{
        "ALL", "AND", "AS", "BETWEEN", "BY", "CASE", "DISTINCT", "ELSE",
        "FILTER", "ILIKE", "IN", "IS", "LIKE", "NOT", "OR", "OVER",
        "THEN", "TOP", "WHEN"}};
    static_assert(isSortedWords(incomplete));
    const bool clickHouse = options.language.extension == SqlExtension::ClickHouse;
    const bool nativeModifier = clickHouse && clause == "FROM" && lastIndex > head + 1 &&
        (last == "ANY" || last == "ALL" || last == "GLOBAL") &&
        word(lastIndex - 1) != "AS" && !isSymbol(*terms[lastIndex - 1], ".") &&
        !isSymbol(*terms[lastIndex - 1], ",");
    const bool applyDialect = dialectMatches(dialect, DialectCompletionTag::SqlServer) || dialectMatches(dialect, DialectCompletionTag::Oracle);
    const bool applySource = applyDialect && clause == "APPLY";
    const bool joinModifier = (clause == "FROM" || clause == "JOIN" || applySource) &&
        (nativeModifier || last == "LEFT" || last == "RIGHT" || last == "FULL" ||
         last == "INNER" || last == "CROSS" || last == "OUTER");
    const auto previous = word(lastIndex - 1);
    const auto &beforeEnd = *terms[lastIndex - 1];
    const bool wildcard = clause == "SELECT" && end.value == "*" &&
        (previous == "SELECT" || previous == "ALL" || previous == "DISTINCT" ||
         (beforeEnd.kind == TokenKind::Symbol && (beforeEnd.value == "." || beforeEnd.value == ",")));
    std::vector<std::string> choices;
    const auto extension = options.language.extension;
    const bool from = clause == "FROM" || clause == "JOIN";
    const bool namedTable = from && head + 1 <= lastIndex && !isSymbol(*terms[head + 1], ")");
    const auto findWord = [&](std::string_view spelling) {
      return std::find_if(terms.begin() + head + 1, terms.end(), [&](const auto *token) {
        return token->kind == TokenKind::Word && fold(token->value) == spelling;
      });
    };
    const auto hierarchyClauseWritten = [&](std::string_view first, std::string_view second) {
      for (std::size_t i = 1; i < lastIndex; ++i)
        if (word(i) == first && word(i + 1) == second) return true;
      return false;
    };
    const bool hasConnectBy = hierarchyGrammar && hierarchyClauseWritten("CONNECT", "BY");
    const bool hasStartWith = hierarchyGrammar && hierarchyClauseWritten("START", "WITH");
    const bool lockTarget = lockTargets && clause == "FOR" &&
        findWord("OF") != terms.end() &&
        (last == "OF" || isSymbol(end, ",") || (locksColumns && isSymbol(end, ".")));
    if ((quotedPrefix || !qualifier.empty()) && !lockTarget) return false;
    const bool postgresSample = dialectMatches(dialect, DialectCompletionTag::PostgreSql) && usesCoreSqlGrammar(extension);
    const bool pgPage = hasFeatureGrammar({dialect, extension}, SqlFeature::PostgresPaginationScope);
    const auto lockWaitChoices = [&](Wait mode) {
      std::vector<std::string> wait;
      if (mode >= Wait::Immediate) {
        wait = {"NOWAIT", "SKIP LOCKED"};
        if (locks.noWaitAlias) wait.push_back("NO_WAIT");
      }
      if (mode >= Wait::Integer) wait.push_back("WAIT");
      return wait;
    };
    const auto forWait = word(head + 1) == "SHARE" ? locks.share : locks.update;
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && clause == "FOR") {
      const auto format = word(head + 1);
      const auto mode = word(head + 2);
      if (head == lastIndex) choices = {"JSON", "XML", "BROWSE"};
      else if (format == "JSON" && head + 1 == lastIndex) choices = {"AUTO", "PATH"};
      else if (format == "XML" && head + 1 == lastIndex) choices = {"RAW", "AUTO", "EXPLICIT", "PATH"};
      else if (format == "XML" && last == "BINARY") choices = {"BASE64"};
      else if (format == "XML" && last == "ELEMENTS") choices = {"ABSENT", "XSINIL"};
      else if (!mode.empty() && isSymbol(end, ",") && (format == "JSON" || format == "XML")) {
        sqlServerSerializationList = true;
        const auto offer = [&](std::string candidate, std::string_view headWord) {
          if (findWord(headWord) == terms.end()) choices.push_back(std::move(candidate));
        };
        if (format == "JSON") {
          if (findWord("WITHOUT_ARRAY_WRAPPER") == terms.end()) offer("ROOT", "ROOT");
          if (findWord("ROOT") == terms.end()) offer("WITHOUT_ARRAY_WRAPPER", "WITHOUT_ARRAY_WRAPPER");
          offer("INCLUDE_NULL_VALUES", "INCLUDE_NULL_VALUES");
        } else {
          offer("ROOT", "ROOT");
          offer("TYPE", "TYPE");
          offer("BINARY BASE64", "BINARY");
          if (mode != "EXPLICIT") offer("ELEMENTS", "ELEMENTS");
          if (mode != "PATH" && findWord("XMLSCHEMA") == terms.end()) offer("XMLDATA", "XMLDATA");
          if ((mode == "AUTO" || mode == "RAW") && findWord("XMLDATA") == terms.end())
            offer("XMLSCHEMA", "XMLSCHEMA");
        }
      }
    } else if (rowLocks && clause == "FOR") {
      if (head == lastIndex) {
        choices = {"UPDATE"};
        if (forShare) choices.push_back("SHARE");
        if (postgresRowLocks) choices.insert(choices.end(), {"NO KEY UPDATE", "KEY SHARE"});
      } else if (postgresRowLocks && head + 1 == lastIndex && last == "NO") {
        choices = {"KEY UPDATE"};
      } else if (postgresRowLocks && head + 1 == lastIndex && last == "KEY") {
        choices = {"SHARE"};
      } else if (postgresRowLocks && head + 2 == lastIndex && previous == "NO" && last == "KEY") {
        choices = {"UPDATE"};
      } else if (last == "SKIP" && forWait >= Wait::Immediate) {
        choices = {"LOCKED"};
      } else if (oracleExtendedWait && last == "WAIT") {
        choices = {"FOREVER"};
      } else if (oracleExtendedWait && previous == "WAIT" && end.kind == TokenKind::Number &&
                 end.value.find_first_not_of("0123456789") == std::string::npos) {
        choices = {"SECONDS", "MILLISECONDS", "MICROSECONDS"};
      } else if (lockTarget) {
        expect = Expect::FixedKeywords;
        if (locksColumns) {
          columns();
          return true;
        }
        const auto offer = [&](const std::string &alias, const ModelTable &table) {
          if (alias.empty() || (postgresRowLocks &&
              (table.postgresFunction != PostgresRowFunction::None || table.postgresTableFunction ||
               (table.query && !table.name.empty()))))
            return;
          add(alias, spelling(alias, quotedPrefix), "relation in this SELECT", CompletionKind::Alias, 145);
          if (dialectMatches(dialect, DialectCompletionTag::TiDb) && !table.name.empty() && table.name.back() != alias)
            add(table.name.back(), spelling(table.name.back(), quotedPrefix),
                "base table in this SELECT", CompletionKind::Table, 140);
        };
        if (cursorQuery)
          for (const auto &symbol : cursorQuery->scope.tables)
            offer(symbol.name, cursorQuery->tables.at(symbol.table));
        else
          for (const auto &relation : visible)
            offer(relation.alias, relation.table);
        return true;
      } else if (ident(end) && findWord("OF") != terms.end() &&
                 findWord("NOWAIT") == terms.end() && findWord("NO_WAIT") == terms.end() &&
                 findWord("LOCKED") == terms.end() && findWord("WAIT") == terms.end()) {
        choices = lockWaitChoices(forWait);
      } else if (findWord("OF") == terms.end() && (last == "UPDATE" || (last == "SHARE" && forShare))) {
        choices = lockWaitChoices(forWait);
        if (lockTargets) choices.insert(choices.begin(), "OF");
      }
    } else if (legacyLocks && clause == "LOCK") {
      if (head == lastIndex) choices = {"IN SHARE MODE"};
      else if (last == "IN") choices = {"SHARE MODE"};
      else if (last == "SHARE") choices = {"MODE"};
      else if (last == "MODE") choices = lockWaitChoices(locks.legacyShare);
      else if (locks.legacyShare >= Wait::Immediate && last == "SKIP") choices = {"LOCKED"};
    } else if (namedTable && postgresSample && last == "TABLESAMPLE") {
      choices = {"SYSTEM", "BERNOULLI"};
    } else if (namedTable && extension == SqlExtension::CockroachDb && last == "OF" &&
               previous == "AS") {
      choices = {"SYSTEM TIME"};
    } else if (namedTable && extension == SqlExtension::CockroachDb && last == "SYSTEM" &&
               previous == "OF" && lastIndex > 2 && word(lastIndex - 2) == "AS") {
      choices = {"TIME"};
    } else if (extension == SqlExtension::ClickHouse && clause == "LIMIT" &&
               head + 1 == lastIndex && end.kind == TokenKind::Number) {
      choices = {"BY", "OFFSET"};
    } else if (hierarchyGrammar && (clause == "CONNECT" || clause == "START") && head == lastIndex) {
      choices = {clause == "CONNECT" ? "BY" : "WITH"};
    } else if (oracleHierarchy && hasConnectBy && clause == "ORDER" && head + 1 == lastIndex && last == "SIBLINGS") {
      choices = {"BY"};
    } else if ((clause == "GROUP" || clause == "ORDER") && head == lastIndex) {
      choices = {"BY"};
      if (oracleHierarchy && hasConnectBy && clause == "ORDER" && !hierarchyClauseWritten("GROUP", "BY"))
        choices.push_back("SIBLINGS BY");
    } else if (joinModifier) {
      choices = {"JOIN"};
      if (applyDialect && last == "CROSS") choices.push_back("APPLY");
      if (applyDialect && last == "OUTER" && previous != "LEFT" && previous != "RIGHT" && previous != "FULL")
        choices = {"APPLY"};
      if (last == "LEFT" || last == "RIGHT" || last == "FULL") choices.push_back("OUTER JOIN");
      if (clickHouse && clause == "FROM") {
        const bool direction = previous == "LEFT" || previous == "RIGHT" || previous == "INNER" ||
                               previous == "OUTER" || previous == "FULL";
        if (nativeModifier && !direction) {
          choices.insert(choices.end(), {"LEFT JOIN", "RIGHT JOIN", "INNER JOIN"});
          if (last != "ANY") choices.push_back("FULL JOIN");
          if (last == "GLOBAL") choices.insert(choices.end(), {"ANY LEFT JOIN", "ALL INNER JOIN"});
        } else if (!nativeModifier && previous != "ANY" && previous != "ALL" &&
                   (last == "LEFT" || last == "RIGHT" || last == "INNER" || last == "FULL")) {
          if (last != "FULL") choices.push_back("ANY JOIN");
          choices.push_back("ALL JOIN");
        }
      }
    } else if (head == lastIndex || (containsSortedWord(incomplete, last) &&
               !(pgPage && clause == "LIMIT" && last == "ALL" && head + 1 == lastIndex)) ||
               (isInterSystemsSql(dialect) && last == "%STARTSWITH") ||
               (end.kind == TokenKind::Symbol && end.value != ")" && !wildcard)) {
      return false;
    } else if (clause == "SELECT") {
      choices = {"FROM"};
      if (wildcard && (extension == SqlExtension::DuckDb || extension == SqlExtension::StarRocks))
        choices.push_back("EXCLUDE");
      if (wildcard && (extension == SqlExtension::ClickHouse || isOlapExtension(extension)))
        choices.push_back("EXCEPT");
      if (wildcard && isDorisGrammar(extension)) choices.push_back("REPLACE");
      if (!wildcard && previous != "AS")
        choices.push_back("AS");
    } else if (clause == "JOIN") {
      bool requiresCondition = true;
      for (auto i = head; i && head - i < 4; --i) {
        const auto modifier = word(i - 1);
        if (modifier == "CROSS" || modifier == "NATURAL") requiresCondition = false;
        if (modifier != "LEFT" && modifier != "RIGHT" && modifier != "INNER" &&
            modifier != "FULL" && modifier != "OUTER") break;
      }
      if (requiresCondition) {
        choices = {"ON"};
        if (!dialectMatches(dialect, DialectCompletionTag::SqlServer)) choices.push_back("USING");
      }
    }
    if (choices.empty() && (clause == "FROM" || clause == "JOIN" || clause == "USING" || applySource)) {
      choices = {"WHERE", "JOIN", "LEFT JOIN", "INNER JOIN", "GROUP BY", "ORDER BY"};
    } else if (clause == "GROUP" && word(head + 1) == "BY") {
      choices = {"HAVING", "ORDER BY"};
    } else if (clause == "ORDER" && (word(head + 1) == "BY" ||
               (oracleHierarchy && hasConnectBy && word(head + 1) == "SIBLINGS" && word(head + 2) == "BY"))) {
      const bool inherited = nameSite.db2OrderSite == Db2OrderSite::AfterDesignator;
      if (!inherited && last != "ASC" && last != "DESC" && last != "FIRST" && last != "LAST")
        choices = {"ASC", "DESC"};
      if (!inherited && (dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Oracle) || dialectMatches(dialect, DialectCompletionTag::Db2)) &&
          last != "FIRST" && last != "LAST") {
        choices.push_back("NULLS FIRST");
        choices.push_back("NULLS LAST");
      }
    }
    bool finishedPredicate = false;
    const bool hierarchyPredicate = hierarchyGrammar && (clause == "CONNECT" || clause == "START");
    if (clause == "WHERE" || clause == "HAVING" || clause == "ON" || hierarchyPredicate) {
      static constexpr std::array<std::string_view, 8> signs{{"!=", "<", "<=", "<=>", "<>", "=", ">", ">="}};
      static_assert(isSortedWords(signs));
      bool pendingBetween = false;
      for (std::size_t i = head + 1; i < lastIndex; ++i) {
        const auto current = word(i);
        if (current == "BETWEEN") {
          pendingBetween = true;
          finishedPredicate = false;
        } else if (pendingBetween && current == "AND") {
          pendingBetween = false;
          finishedPredicate = true;
        } else if (current == "AND" || current == "OR") {
          finishedPredicate = false;
        } else if (current == "IS" || current == "LIKE" || current == "ILIKE" ||
                   (isInterSystemsSql(dialect) && (current == "%STARTSWITH" || isSymbol(*terms[i], "["))) ||
                   current == "IN" || (terms[i]->kind == TokenKind::Symbol && containsSortedWord(signs, terms[i]->value))) {
          finishedPredicate = true;
        }
      }
      if (isInterSystemsSql(dialect) && !prefix.empty() && prefix.front() == '%' &&
          !pendingBetween && !finishedPredicate && !quotedPrefix && qualifier.empty())
        choices.push_back("%STARTSWITH");
      if (pendingBetween) choices = {"AND"};
      else if (finishedPredicate || last == "TRUE" || last == "FALSE") {
        choices = {"AND", "OR"};
        if (clause == "ON") choices.insert(choices.end(), {"JOIN", "LEFT JOIN", "WHERE"});
        if (clause != "HAVING") choices.push_back("GROUP BY");
        choices.push_back("ORDER BY");
      }
    }
    if (applyDialect && !joinModifier && std::find(choices.begin(), choices.end(), "JOIN") != choices.end())
      choices.insert(choices.end(), {"CROSS APPLY", "OUTER APPLY"});
    // Closed argument lists in terms are represented by a single ')' token.
    // A qualified user function named OPENJSON must not acquire a WITH schema.
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && (from || applySource) && lastIndex == head + 2 &&
        word(head + 1) == "OPENJSON" && isSymbol(end, ")") &&
        sqlServerRowFunctionStatus(SqlServerRowFunction::OpenJson, options.language) == FeatureStatus::Available)
      choices.insert(choices.begin(), "WITH");
    if (clickHouse && !joinModifier && !choices.empty() &&
        (clause == "SELECT" || clause == "FROM" || clause == "ORDER" || clause == "GROUP" ||
         clause == "LIMIT" || clause == "OFFSET" || clause == "USING" || finishedPredicate) &&
        findWord("SETTINGS") == terms.end()) {
      choices.push_back("SETTINGS");
      if (findWord("FORMAT") == terms.end() && terms.front() == &before.front()) choices.push_back("FORMAT");
    }
    if (clickHouse && !joinModifier && std::find(choices.begin(), choices.end(), "JOIN") != choices.end())
      choices.insert(choices.end(), {"ANY LEFT JOIN", "LEFT ANY JOIN", "ALL INNER JOIN", "GLOBAL LEFT JOIN"});
    if (dialectMatches(dialect, DialectCompletionTag::Teradata) && !joinModifier &&
        (from || clause == "USING" || clause == "GROUP" || clause == "QUALIFY" || finishedPredicate)) {
      const auto blocked = [](const Token *token) {
        if (token->kind != TokenKind::Word) return false;
        const auto word = fold(token->value);
        return word == "TOP" || word == "SAMPLE" || word == "CUBE" || word == "ROLLUP" || word == "GROUPING";
      };
      if (std::none_of(terms.begin(), terms.end(), blocked)) choices.push_back("SAMPLE");
    }
    if (hierarchyGrammar && !joinModifier && (from || clause == "USING" ||
        ((clause == "WHERE" || clause == "ON" || hierarchyPredicate) && finishedPredicate))) {
      if (!hasStartWith) choices.push_back("START WITH");
      if (!hasConnectBy) choices.push_back("CONNECT BY");
      if (oracleHierarchy && hasConnectBy) choices.push_back("ORDER SIBLINGS BY");
    }
    if (rowFunctionEndsAt(before.size()))
      choices.insert(choices.begin(),"WITH ORDINALITY");
    if (!joinModifier && namedTable) {
      const bool relationName = ident(end) && last != "AS";
      if (extension == SqlExtension::ClickHouse) {
        const bool sampled = findWord("SAMPLE") != terms.end();
        if (relationName && !sampled) {
          choices.insert(choices.begin(), "SAMPLE");
          if (findWord("FINAL") == terms.end()) choices.insert(choices.begin(), "FINAL");
        }
        if (sampled && end.kind == TokenKind::Number)
          choices.insert(choices.begin(), "OFFSET");
      } else if (postgresSample) {
        const auto sample = findWord("TABLESAMPLE");
        if (relationName && sample == terms.end()) choices.push_back("TABLESAMPLE");
        if (sample != terms.end() && isSymbol(end, ")") && findWord("REPEATABLE") == terms.end())
          choices.insert(choices.begin(), "REPEATABLE");
      } else if (extension == SqlExtension::CockroachDb && relationName &&
                 findWord("SYSTEM") == terms.end() && !isSymbol(end, ")")) {
        choices.insert(choices.begin(), "AS OF SYSTEM TIME");
      }
    }
    const bool page = !joinModifier && (clause == "FROM" || clause == "USING" ||
        ((clause == "GROUP" || clause == "ORDER") && word(head + 1) == "BY"));
    if (page) {
      if (mysql(dialect) || dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Sqlite) || dialectMatches(dialect, DialectCompletionTag::H2))
        choices.push_back("LIMIT");
      if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::H2))
        choices.push_back("FETCH FIRST");
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && clause == "ORDER") choices.push_back("OFFSET");
    }
    if (pgPage && !joinModifier) {
      const auto precedes = [&](std::string_view key) {
        for (std::size_t i = 1; i < head; ++i)
          if (word(i) == key && !isSymbol(*terms[i - 1], ".")) return true;
        return false;
      };
      if (page) choices.emplace_back("OFFSET");
      else if ((clause == "WHERE" || clause == "HAVING") && finishedPredicate)
        choices.insert(choices.end(), {"LIMIT", "OFFSET", "FETCH FIRST"});
      else if (clause == "LIMIT" && !precedes("OFFSET"))
        choices.insert(choices.begin(), "OFFSET");
      else if (clause == "OFFSET" && !precedes("LIMIT") && !precedes("FETCH"))
        choices.insert(choices.begin(), {"LIMIT", "FETCH FIRST"});
      else if (clause == "FETCH" && (last == "ONLY" || last == "TIES") && !precedes("OFFSET"))
        choices.insert(choices.begin(), "OFFSET");
    }
    if (dialectMatches(dialect, DialectCompletionTag::Db2) && !joinModifier &&
        (page || clause == "FETCH" || ((clause == "WHERE" || clause == "HAVING") && finishedPredicate))) {
      if (clause != "FETCH") choices.insert(choices.end(), {"OFFSET", "FETCH FIRST", "LIMIT"});
      choices.insert(choices.end(), {"FOR READ ONLY", "OPTIMIZE FOR", "WITH UR", "WITH CS", "WITH RS", "WITH RR"});
    }
    if (dialectMatches(dialect, DialectCompletionTag::Oracle) && options.language.oracleAtLeast(12) &&
        (page || (!joinModifier && (clause == "WHERE" || clause == "HAVING") && finishedPredicate)))
      choices.insert(choices.end(), {"OFFSET", "FETCH FIRST"});
    if (rowLocks && !joinModifier &&
        (clause == "FROM" || clause == "USING" || clause == "LIMIT" ||
         ((postgresRowLocks || dialectMatches(dialect, DialectCompletionTag::H2)) && (clause == "OFFSET" || clause == "FETCH")) ||
         (clause == "WHERE" && finishedPredicate) ||
         (clause == "ORDER" && word(head + 1) == "BY"))) {
      choices.push_back("FOR UPDATE");
      if (forShare) choices.push_back("FOR SHARE");
      if (legacyLocks) choices.push_back("LOCK IN SHARE MODE");
      if (postgresRowLocks) choices.insert(choices.end(), {"FOR NO KEY UPDATE", "FOR KEY SHARE"});
    }
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && !joinModifier &&
        (clause == "FROM" || applySource || clause == "FETCH" || clause == "OFFSET" ||
         (clause == "WHERE" && finishedPredicate) || (clause == "ORDER" && word(head + 1) == "BY")))
      choices.insert(choices.end(), {"FOR JSON PATH", "FOR XML PATH", "FOR BROWSE"});
    if (sqlServerNamedWindowCompletion() && !joinModifier &&
        (from || applySource || ((clause == "WHERE" || clause == "HAVING") && finishedPredicate) ||
         (clause == "GROUP" && word(head + 1) == "BY")))
      choices.push_back("WINDOW");
    if (hasFeatureGrammar({dialect, extension}, SqlFeature::Qualify) && !joinModifier &&
        (from || clause == "USING" || clause == "WHERE" || clause == "HAVING" ||
         clause == "WINDOW" || (clause == "ON" && finishedPredicate) ||
         (clause == "GROUP" && word(head + 1) == "BY")))
      choices.push_back("QUALIFY");
    const auto nextToken = std::lower_bound(tokens.begin(), tokens.end(), result.replacement.end,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto next = std::find_if(nextToken, tokens.end(), [](const Token &token) {
      return token.kind != TokenKind::Comment;
    });
    if (next != tokens.end() && next->kind == TokenKind::Word) {
      const auto nextWord = fold(next->value);
      choices.erase(std::remove_if(choices.begin(), choices.end(), [&](const auto &choice) {
        return choice.substr(0,choice.find(' ')) == nextWord;
      }), choices.end());
    }
    const auto typed = fold(prefix);
    if (choices.empty() || (!typed.empty() && std::none_of(choices.begin(), choices.end(),
        [&](const auto &choice) { return choice.rfind(typed, 0) == 0; }))) return false;
    keywordChoices = std::move(choices);
    expect = Expect::SelectContinuation;
    return true;
  }

auto Completer::caseGrammar() -> bool {
    if (caseFrames.empty()) return false;
    expect=Expect::Expression;
    if (quotedPrefix || parameterPrefix || !qualifier.empty()) return true;
    const auto &frame=caseFrames.back();
    const auto &tail=before.back();
    static constexpr std::array<std::string_view, 12> operators{{
        "AND","AT","BETWEEN","COLLATE","DISTINCT","FROM","ILIKE","IN","IS","LIKE","NOT","OR"}};
    static_assert(isSortedWords(operators));
    const bool complete=frame.anchor+1<before.size() &&
        !(isInterSystemsSql(dialect) && wordAt(before,before.size()-1,"%STARTSWITH")) &&
        ((ident(tail) && (tail.kind==TokenKind::Identifier || !containsSortedWord(operators, fold(tail.value)))) ||
         tail.kind==TokenKind::Number || tail.kind==TokenKind::String || tail.kind==TokenKind::Parameter ||
         isSymbol(tail,")") || isSymbol(tail,"]"));
    const auto next=nextCompletionToken();
    const auto offer=[&](const char *keyword) {
      if (next==tokens.end() || next->kind!=TokenKind::Word || fold(next->value)!=keyword)
        add(keyword,keyword,"CASE expression",CompletionKind::Keyword,175);
    };
    if (frame.phase==CasePhase::Subject && (complete || frame.anchor+1==before.size()))
      offer("WHEN");
    else if (complete && frame.phase==CasePhase::Condition && !frame.pendingBetween) {
      if (isInterSystemsSql(dialect) && !prefix.empty() && prefix.front() == '%') offer("%STARTSWITH");
      offer("THEN");
      predicateOperatorGrammar();
    }
    else if (complete && frame.phase==CasePhase::Result) {
      offer("WHEN");
      offer("ELSE");
      offer("END");
    } else if (complete && frame.phase==CasePhase::Fallback)
      offer("END");
    return true;
  }

auto Completer::namedCallArgumentGrammar() -> bool {
    const bool tsql = dialectMatches(dialect, DialectCompletionTag::SqlServer);
    const auto &context = routineQueryContext ? *routineQueryContext : names;
    bool tableInput = false;
    const auto tableValues = [&](const std::shared_ptr<const TableDefinition> &type) {
      tableInput = true;
      const auto &tables = context.sqlServerTables ? context.sqlServerTables : routine.sqlServerLocalTables;
      if (!tables) return;
      for (const auto &entry : *tables) {
        stop();
        if (!entry.declaredType && !entry.readOnly) continue;
        if (type && entry.declaredType && !sqlServerSameTableType(catalog, *type, *entry.declaredType)) continue;
        const auto &name = entry.name();
        add(name, name, "table-valued argument", CompletionKind::Variable, 154,
            std::string::npos, 0, {std::size_t(-1), std::size_t(-1)}, std::string_view(name).substr(1));
      }
    };
    const auto execValue = [&] {
      expect = tableInput ? Expect::FixedKeywords : Expect::ScalarVariable;
      punctuationCompletion = true;
      if (!parameterPrefix && !quotedPrefix) {
        if (!tableInput) add("NULL", "NULL", "null argument", CompletionKind::Keyword, 130);
        add("DEFAULT", "DEFAULT", "use the routine's default argument", CompletionKind::Keyword, 130);
      }
    };
    if (!nameSite.callArgument || (!tsql && parameterPrefix) || !qualifier.empty()) {
      if (!nameSite.sqlServerExecValue) return false;
      execValue();
      return true;
    }
    const auto &site = *nameSite.callArgument;
    if (site.routine.empty()) return false;
    const auto positional = site.index - site.precedingNames.size();
    const bool valueSlot = site.sqlServerValueParameter.has_value() || (!site.associationPresent && site.precedingNames.empty());
    const auto compareParameter = [&](std::string_view left, std::string_view right) {
      return context.sqlServerScalarCaseSensitive == true ? left == right : asciiUpper(left) == asciiUpper(right);
    };
    if (const auto &formals = site.sqlServerDynamicFormals) {
      const auto key = [&](std::string_view name) {
        return context.sqlServerScalarCaseSensitive == true ? std::string(name) : asciiUpper(name);
      };
      if (valueSlot) {
        for (std::size_t i = 0; i < formals->size(); ++i) {
          const auto &formal = (*formals)[i];
          const auto spelling = std::string_view(formal.name).substr(1);
          if (!(site.sqlServerValueParameter ? compareParameter(spelling, *site.sqlServerValueParameter)
                                           : i + 2 == site.index)) continue;
          if (formal.readOnly) {
            auto scope = context;
            if (site.routine.size() == 3 && scope.database != site.routine.front()) {
              scope.database = site.routine.front();
              scope.schema.clear();
            }
            const auto type = catalog ? catalog->findSqlServerType(scope, formal.typeParts) : std::nullopt;
            tableValues(type ? type->sqlServerTableType : nullptr);
          }
          break;
        }
        if (site.sqlServerValueParameter) {
          execValue();
          return true;
        }
      }
      std::unordered_set<std::string> supplied;
      for (const auto &name : site.precedingNames) supplied.insert(key(name));
      for (std::size_t i = positional - 2; i < formals->size(); ++i) {
        stop();
        const auto &formal = (*formals)[i];
        if (supplied.count(key(std::string_view(formal.name).substr(1)))) continue;
        auto detail = formal.typeName;
        if (formal.output) detail += " OUTPUT";
        if (formal.readOnly) detail += " READONLY";
        add(formal.name, formal.name + (site.associationPresent ? "" : " = "), detail,
            CompletionKind::RoutineParameter, 150, std::string::npos, 0, result.replacement,
            formal.name.substr(1));
      }
      punctuationCompletion = true;
      if (site.associationPresent || !site.precedingNames.empty()) expect = Expect::FixedKeywords;
      else execValue();
      return true;
    }
    const bool damengModule = options.language.extension == SqlExtension::Dameng && site.procedure;
    const auto callable = [&](const RoutineDefinition &routine) {
      return routine.procedure == site.procedure || (damengModule && damengModuleFunction(routine)) ||
          (tsql && !routine.procedure && (routine.kind == RoutineKind::Scalar || routine.kind == RoutineKind::Unknown));
    };
    bool offered = false;
    bool knownRoutine = false;
    const auto offer = [&](const RoutineDefinition &routine) {
      if (!site.procedure && options.language.extension == SqlExtension::Dameng &&
          context.environment == SemanticEnvironment::Sql && damengOutputSignature(routine)) return;
      if (!callable(routine)) return;
      knownRoutine = true;
      if (!routine.parameters) return;
      const auto &parameters = *routine.parameters;
      if (routine.oracleRecordType && !options.language.oracleAtLeast(18)) return;
      if (routine.oracleRecordType && !quotedPrefix && options.language.oracleAtLeast(21) &&
          positional + site.precedingNames.size() < parameters.size() && !site.precedingNames.count("OTHERS")) {
        add("OTHERS", site.associationPresent ? "OTHERS" : "OTHERS => ",
            "initialize remaining record fields", CompletionKind::Keyword, 140);
        offered = true;
      }
      if (tsql && valueSlot) {
        for (std::size_t i = 0; i < parameters.size(); ++i) {
          const auto &parameter = parameters[i];
          if (!(site.sqlServerValueParameter ? compareParameter(parameter.name, *site.sqlServerValueParameter)
                                            : i == site.index)) continue;
          if (parameter.sqlServerReadOnly) tableValues(parameter.sqlServerTableType);
          break;
        }
        if (site.sqlServerValueParameter || !site.procedure) return;
      }
      for (std::size_t i = positional; i < parameters.size(); ++i) {
        const auto &parameter = parameters[i];
        if (parameter.name.empty() || site.precedingNames.count(parameter.name) ||
            (parameter.variadic && dialectMatches(dialect, DialectCompletionTag::PostgreSql))) continue;
        const auto insert = tsql ? "@" + parameter.name : spelling(parameter.name, quotedPrefix);
        const auto association = site.associationPresent ? "" : tsql ? " = " : " => ";
        add(tsql ? insert : parameter.name, insert + association,
            routine.oracleRecordType ? "record initializer field" :
                parameter.damengMode ? std::string(*parameter.damengMode == ParameterMode::In ? "IN" :
                    *parameter.damengMode == ParameterMode::Out ? "OUT" : "IN OUT") +
                    (parameter.typeName.empty() ? "" : " " + parameter.typeName) +
                    (parameter.hasDefault ? " · optional" : "") :
                parameter.sqlServerReadOnly ? parameter.typeName + " READONLY" :
                parameter.hasDefault ? "optional routine parameter" : "routine parameter",
            routine.oracleRecordType ? CompletionKind::Column : CompletionKind::RoutineParameter, 145, std::string::npos, 0, result.replacement, parameter.name);
        offered = true;
      }
    };
    if (site.routine.size() <= 3) {
      const auto &name = site.routine;
      const auto &schema = name.size() >= 2 ? name[name.size() - 2] : context.schema;
      const auto &database = name.size() == 3 ? name.front() : context.database;
      bool localFound = false;
      if (dialectMatches(dialect, DialectCompletionTag::Oracle) && context.environment != SemanticEnvironment::Sql)
        for (const auto &routine : context.routines)
          if (oracleLocalRoutineMatches(routine, name)) {
            localFound = true;
            offer(routine);
          }
      if (!localFound)
        for (const auto &routine : context.routines)
          if (!routine.proceduralScope && (routine.packageName.empty()
              ? routine.database == database && key(routine.schema) == key(schema) &&
                key(routine.name) == key(name.back())
              : oraclePackagedRoutineMatches(context, routine, name)))
            offer(routine);
      if (!localFound && catalog) {
        for (const auto &routine : catalog->findRoutines(context, name, site.procedure))
          offer(routine);
        if (tsql || damengModule)
          for (const auto &routine : catalog->findRoutines(context, name, false))
            offer(routine);
      }
    }
    if (!knownRoutine && dialectMatches(dialect, DialectCompletionTag::PostgreSql) && !site.procedure &&
        (site.routine.size() == 2 || postgresCatalogOperatorsFirst(context))) {
      const auto builtin = builtinOperator({dialect, options.language.extension}, site.routine,
          std::vector<bool>(site.routine.size(), true), site.index);
      if (builtin && builtin->nativeFormals) {
        RoutineDefinition signature;
        signature.parameters = builtin->nativeFormals;
        offer(signature);
      }
    }
    if (!offered && dialectMatches(dialect, DialectCompletionTag::PostgreSql) && usesCoreSqlGrammar(options.language.extension) &&
        !site.procedure && (site.routine.size() == 1 ||
            (site.routine.size() == 2 && site.routine.front() == "pg_catalog"))) {
      const auto &routine = site.routine.back();
      const bool normal = routine == "random_normal" && options.language.postgresAtLeast(16);
      if (normal || (routine == "random" && options.language.postgresAtLeast(17))) {
        const std::string_view parameters[] = {normal ? "mean" : "min", normal ? "stddev" : "max"};
        for (std::size_t i = positional; i < 2; ++i) {
          const std::string parameter(parameters[i]);
          if (site.precedingNames.count(parameter)) continue;
          add(parameter, spelling(parameter, quotedPrefix) + (site.associationPresent ? "" : " => "),
              normal ? "optional distribution parameter" : "inclusive range bound",
              CompletionKind::RoutineParameter, 145);
          offered = true;
        }
      }
    }
    punctuationCompletion |= offered;
    if (tsql && site.sqlServerValueParameter) {
      execValue();
      return true;
    }
    if (site.associationPresent || !site.precedingNames.empty()) {
      expect = Expect::FixedKeywords;
      return true;
    }
    if (tsql && (site.procedure || tableInput)) {
      execValue();
      return true;
    }
    return false;
  }

auto Completer::executeModuleGrammar() -> bool {
    if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || parameterPrefix) return false;
    auto lead = qualifierStart();
    if (!lead) return false;
    const auto variable = [&](std::size_t at) {
      return at < before.size() && !before[at].value.empty() && before[at].value.front() == '@';
    };
    if (lead >= 3 && isSymbol(before[lead - 1], "=") && variable(lead - 2))
      lead -= 2;
    if (!wordAt(before, lead - 1, "EXEC") && !wordAt(before, lead - 1, "EXECUTE")) return false;
    if (lead > 1) {
      const auto i = lead - 2;
      if (!isSymbol(before[i], ";") && !wordAt(before, i, "BEGIN") &&
          !wordAt(before, i, "AS") && !wordAt(before, i, "ELSE")) return false;
    }
    expect = Expect::ExecuteModule;
    return true;
  }

} // namespace quesail::sql::compiler::completion_detail

#include "completion_internal.hpp"
#include "mysql_variables.hpp"
#include "postgres_body_prefix.hpp"

namespace quesail::sql::compiler::completion_detail {

void Completer::recoverProjectionStar() {
    if (result.replacement.begin != cursor || result.replacement.end != cursor || before.empty()) return;
    const bool left = before.back().range.end == cursor && isSymbol(before.back(), "*");
    if (!left && (cursor >= source.size() || source[cursor] != '*')) return;
    const auto count = before.size() - (left ? 1 : 0);
    if (!projectionStart(count)) return;
    auto next = nextCompletionToken();
    if (!left) {
      if (next == tokens.end() || !isSymbol(*next, "*") || next->range.begin != cursor) return;
      do { ++next; } while (next != tokens.end() && next->kind == TokenKind::Comment);
    }
    if (next == tokens.end() || !projectionEnd(*next)) return;
    const SourceRange star = left ? before.back().range : SourceRange{cursor, cursor + 1};
    starSpaceAfter = next->range.begin == star.end && !isSymbol(*next, ",");
    starSpaceBefore = before[count - 1].range.end == star.begin &&
                      !isSymbol(before[count - 1], ".") && !isSymbol(before[count - 1], ",");
    projectionStar = true;
    if (left) before.pop_back();
    result.replacement = star;
  }

void Completer::recoverIdentifierLookahead() {
    if (cursor >= base + code.size()) return;
    const auto length = base + code.size() - cursor;
    if (length + 2 > options.language.limits.sourceBytes) return;
    stop();
    const auto cut = std::lower_bound(tokens.begin(), tokens.end(), result.replacement.begin,
        [](const Token &token, std::size_t at) { return token.range.begin < at; });
    const auto kept = std::size_t(cut - tokens.begin());
    auto language = options.language;
    if (kept + 1 >= language.limits.tokens) return;
    language.limits.tokens -= kept;
    // A dummy left operand lets the regular clause guard inspect the suffix
    // without attributing any of its text to the prefix being completed.
    Compilation tail(dialect, "x " + code.substr(cursor - base), language, "<completion lookahead>");
    lex(tail, true, true);
    if (!tail.diagnostics.empty() || tail.tokens.empty()) return;
    if (detail::protectFollowingClause(tail.tokens, 2, 0)) {
      followingClause = true;
      result.replacement.end = cursor;
    }
    tokens.erase(cut, tokens.end());
    for (auto &token : tail.tokens) {
      if (token.range.begin < 2) continue;
      token.range.begin = cursor + (token.range.begin - 2);
      token.range.end = cursor + (token.range.end - 2);
      if (token.range.begin >= result.replacement.end) tokens.push_back(std::move(token));
    }
  }

auto Completer::scan() -> bool {
    if (source.size() > options.language.limits.sourceBytes) {
      result.diagnostics.push_back({DiagnosticCode::ResourceLimit,
                                    {},
                                    "completion source limit exceeded"});
      return false;
    }
    if (cursor > source.size() ||
        (cursor < source.size() &&
         (static_cast<unsigned char>(source[cursor]) & 0xc0) == 0x80)) {
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidEncoding,
           {cursor, cursor},
           "completion cursor must be on a UTF-8 boundary"});
      return false;
    }
    scriptPrelude();
    Compilation outer(dialect, source, options.language, "<completion>");
    auto unfinishedIdentifier = lex(outer, true, true);
    std::vector<Token> significant;
    PostgresBodyPrefix bodyPrefix;
    for (const auto &t : outer.tokens) {
      if (t.kind == TokenKind::Comment || t.kind == TokenKind::End) continue;
      if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && t.range.end <= cursor) bodyPrefix.consume(t);
      significant.push_back(t);
    }
    const bool routineBodies = hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::RoutineSqlBody);
    routineHeader = routineBodies &&
        (sqlServerControlBatch ||
         isRoutineStart(dialect, significant, 0, options.language));
    const bool damengTrigger = routineHeader && dialectMatches(dialect, DialectCompletionTag::Oracle) &&
        (wordAt(significant, 1, "TRIGGER") ||
         ((wordAt(significant, 1, "EDITIONABLE") || wordAt(significant, 1, "NONEDITIONABLE")) &&
          wordAt(significant, 2, "TRIGGER")) ||
         (wordAt(significant, 1, "OR") && wordAt(significant, 2, "REPLACE") &&
          (wordAt(significant, 3, "TRIGGER") ||
           ((wordAt(significant, 3, "EDITIONABLE") || wordAt(significant, 3, "NONEDITIONABLE")) &&
            wordAt(significant, 4, "TRIGGER")))));
    const auto retryWithClosed = [&](std::string closed) {
      result = Completer(dialect, std::move(closed), cursor, catalog, names,
                         options, true, false).run();
      return false;
    };
    if (mysqlPreparedLiterals() && recoverLiteral &&
        preparedSourcePrefix(significant, significant.size())) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (d.message == "unterminated quoted token" && at < cursor &&
            d.range.end == source.size() &&
            (source[at] == '\'' || (source[at] == '"' && !options.language.mysqlAnsiIdentifiers())))
          return retryWithClosed(source + source[at]);
      }
    }
    if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && recoverLiteral) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (at >= cursor || d.range.end != source.size() || d.message != "unterminated quoted token")
          continue;
        const auto context = sqlServerDynamicPrefix(significant, at);
        if (context == TsqlLiteralContext::None) continue;
        const auto opening = source[at];
        if (opening != '\'' && opening != 'N' && opening != 'n') continue;
        return retryWithClosed(source + (context == TsqlLiteralContext::Execute ? "')" : "'"));
      }
    }
    if (supportsJsonArrowCompletion() && recoverLiteral) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (at >= cursor || d.range.end != source.size() ||
            d.message != "unterminated quoted token" ||
            source[at] != '\'' || !jsonArrowAt(significant, at))
          continue;
        auto litEnd = cursor;
        while (litEnd < source.size() && replacementWordByte(litEnd)) ++litEnd;
        auto closed = source;
        closed.insert(litEnd, 1, '\'');
        retryWithClosed(std::move(closed));
        if (result.replacement.end > litEnd) --result.replacement.end;
        return false;
      }
    }
    if ((dialectMatches(dialect, DialectCompletionTag::Oracle) || dialectMatches(dialect, DialectCompletionTag::Firebird)) && recoverLiteral) {
      for (const auto &d : outer.diagnostics) {
        const auto at = d.range.begin;
        if (at >= cursor || d.range.end != source.size() || !routineDynamicPrefix(significant, at))
          continue;
        const bool alternative = d.message == "unterminated alternative string";
        const auto tail = std::string_view(source).substr(at);
        const auto delimiter = quesail::sql::detail::alternativeQuoteOffset(tail, dialectMatches(dialect, DialectCompletionTag::Oracle));
        const bool national = dialectMatches(dialect, DialectCompletionTag::Oracle) && tail.size() >= 2 &&
                              (tail[0] == 'n' || tail[0] == 'N') && tail[1] == '\'';
        if (alternative ? !delimiter : (d.message != "unterminated quoted token" || (tail[0] != '\'' && !national)))
          continue;
        return retryWithClosed(source + (alternative ? quesail::sql::detail::alternativeQuote(tail, delimiter).terminator : std::string("'")));
      }
    }
    if (options.language.extension == SqlExtension::DuckDb)
      for (const auto &diagnostic : outer.diagnostics) {
        const auto at = diagnostic.range.begin;
        if (diagnostic.message == "unterminated quoted token" && at < cursor &&
            source[at] == '\'' && duckDbNameListAt(significant, at)) {
          duckDbColumnLiteral = diagnostic.range;
          break;
        }
      }
    code = source;
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && routineBodies && bodyPrefix.expectsBody()) {
      // An unfinished dollar body is lexically opaque to the outer SQL
      // parser. Recover it only at a routine or DO body boundary, and
      // keep ordinary strings and comments inside the body opaque.
      for (const auto &diagnostic : outer.diagnostics) {
        const auto start = diagnostic.range.begin;
        if (diagnostic.message != "unterminated dollar string" || start >= cursor)
          continue;
        const auto beforeBody = std::lower_bound(significant.begin(), significant.end(), start,
            [](const Token &token, std::size_t at) { return token.range.begin < at; });
        const auto headerEnd = std::size_t(beforeBody - significant.begin());
        auto headerStart = headerEnd;
        while (headerStart && !isSymbol(significant[headerStart - 1], ";")) --headerStart;
        if (!isRoutineStart(dialect, significant, headerStart, options.language)) continue;
        const auto tagEnd = source.find('$', start + 1);
        if (tagEnd == std::string::npos || tagEnd >= cursor)
          continue;
        auto delimiter = source.substr(start, tagEnd - start + 1);
        if (headerStart) {
          if (!recoverLiteral) continue;
          return retryWithClosed(source + delimiter);
        }
        missingBodyDelimiter = std::move(delimiter);
        bodyDelimiter = missingBodyDelimiter;
        base = tagEnd + 1;
        code = source.substr(base);
        break;
      }
    }
    for (const auto &t : outer.tokens)
      if (opaqueAtCursor(t)) {
        if (options.language.extension == SqlExtension::DuckDb && t.kind == TokenKind::String &&
            source[t.range.begin] == '\'' && duckDbNameListAt(significant, t.range.begin)) {
          duckDbColumnLiteral = t.range;
          break;
        }
        if (t.kind == TokenKind::String && source[t.range.begin] == '\'' &&
            jsonArrowAt(significant, t.range.begin)) {
          const bool unterminated = std::any_of(outer.diagnostics.begin(), outer.diagnostics.end(),
              [&](const Diagnostic &err) { return err.range.begin == t.range.begin; });
          std::size_t litEnd = t.range.end;
          if (unterminated) {
            litEnd = cursor;
            while (litEnd < source.size() && replacementWordByte(litEnd)) ++litEnd;
            if (recoverLiteral) {
              auto closed = source;
              closed.insert(litEnd, 1, '\'');
              retryWithClosed(std::move(closed));
              if (result.replacement.end > litEnd) --result.replacement.end;
              return false;
            }
          }
          jsonKeyLiteral = SourceRange{t.range.begin, litEnd};
          break;
        }
        if (preparedSource(significant, t) || trinoImmediateSource(significant, t) ||
            (t.kind == TokenKind::String && tiDbAdvisorSource(significant, t.range.begin))) {
          result.suppressed = true;
          completeSqlLiteral(t);
          return false;
        }
        if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && routineHeader && bodyPrefix.expectsBody() &&
            t.kind == TokenKind::String && source[t.range.begin] == '$') {
          auto tagEnd = source.find('$', t.range.begin + 1);
          if (tagEnd == std::string::npos)
            break;
          bodyDelimiter = source.substr(t.range.begin, tagEnd - t.range.begin + 1);
          base = tagEnd + 1;
          const auto end = t.range.end - bodyDelimiter.size();
          if (cursor < base || cursor > end) {
            result.suppressed = true;
            return false;
          }
          code = source.substr(base, end - base);
          break;
        }
        result.suppressed = true;
        if (dialectMatches(dialect, DialectCompletionTag::Oracle) || dialectMatches(dialect, DialectCompletionTag::Firebird) ||
            options.language.supportsGaussProcedures(dialect))
          completeRoutineDynamicSource(significant, t);
        else if (dialectMatches(dialect, DialectCompletionTag::SqlServer)) completeSqlServerDynamicSource(significant, t);
        return false;
      }
    std::unique_ptr<Compilation> embedded;
    if (base) {
      embedded = std::make_unique<Compilation>(dialect, code, options.language, "<completion code>");
      unfinishedIdentifier = lex(*embedded, true, true);
    }
    if (detail::recoverCaretPunctuation(code, (embedded ? *embedded : outer).tokens, cursor - base)) {
      source.replace(base, code.size(), code);
      embedded = std::make_unique<Compilation>(dialect, code, options.language, "<completion punctuation>");
      unfinishedIdentifier = lex(*embedded, true, true);
    }
    auto &lexed = embedded ? *embedded : outer;
    if (dialectMatches(dialect, DialectCompletionTag::Ydb)) options.language.ydbAnsiLexer = lexed.options.ydbAnsiLexer;
    tokens = std::move(lexed.tokens);
    if (base)
      for (auto &token : tokens) {
        token.range.begin += base;
        token.range.end += base;
      }
    followingClause = detail::protectFollowingClause(tokens, cursor, options.recentInputBytes);
    if (catalog && dialectMatches(dialect, DialectCompletionTag::PostgreSql))
      detail::recoverDashedRelation(tokens, source, cursor, followingClause);
    const auto identifierEnd = [&] {
      auto end = cursor;
      while (end < base + code.size() && replacementWordByte(end))
        ++end;
      return end;
    };
    bool afterClosingQuote = false, quotedVariable = false, recoverLookahead = false;
    result.replacement = duckDbColumnLiteral.value_or(jsonKeyLiteral.value_or(SourceRange{cursor, cursor}));
    for (const auto &t : tokens) {
      if (t.range.begin > cursor || t.range.end < cursor ||
          (t.range.begin == cursor && t.kind != TokenKind::Identifier))
        continue;
      if (duckDbColumnLiteral && t.range.begin == duckDbColumnLiteral->begin) break;
      if (jsonKeyLiteral && t.range.begin == jsonKeyLiteral->begin) break;
      if (opaqueAtCursor(t) ||
          (t.kind == TokenKind::Number && t.range.begin < cursor)) {
        result.suppressed = true;
        if (base) completeRoutineDynamicSource(tokens, t);
        return false;
      }
      if (isInterSystemsSql(dialect) && isSymbol(t, "%") && t.range.end == cursor) {
        result.replacement = t.range;
        break;
      }
      if (damengTrigger && isSymbol(t, ":") && t.range.end == cursor) {
        result.replacement = t.range;
        parameterPrefix = true;
        break;
      }
      if (ident(t) || t.kind == TokenKind::Parameter ||
          t.kind == TokenKind::Variable || (mysql(dialect) && options.language.extension != SqlExtension::ClickHouse &&
                                             isSymbol(t, "@"))) {
        result.replacement = t.range;
        quotedPrefix = t.kind == TokenKind::Identifier;
        quotedVariable = t.kind == TokenKind::Variable && quotedUserVariableAt(t.range.begin);
        if (quotedPrefix || quotedVariable) {
          afterClosingQuote = cursor == t.range.end;
          // A missing close may pair with the opening quote of a later
          // identifier. Do not consume the intervening SQL on acceptance.
          if (cursor < t.range.end && t.range.end < base + code.size() &&
              replacementWordByte(t.range.end) &&
              ((unfinishedIdentifier && base + *unfinishedIdentifier >= t.range.end) ||
               (quotedVariable && std::any_of(lexed.diagnostics.begin(), lexed.diagnostics.end(),
                    [&](const auto &error) {
                      return error.message == "unterminated quoted token" &&
                             base + error.range.begin >= t.range.end;
                    })))) {
            result.replacement.end = identifierEnd();
            recoverLookahead = quotedPrefix && cursor > result.replacement.begin;
          }
        }
        parameterPrefix = t.kind == TokenKind::Parameter;
        break;
      }
    }
    // An unfinished identifier quote is intentionally recoverable; strings and
    // comments remain opaque, including their unfinished forms.
    for (const auto &d : lexed.diagnostics) {
      const auto at = base + d.range.begin;
      if (duckDbColumnLiteral && at == duckDbColumnLiteral->begin) continue;
      if (jsonKeyLiteral && at == jsonKeyLiteral->begin) continue;
      if (at >= cursor)
        continue;
      const auto ch = source[at];
      if (recoverLiteral && d.message == "unterminated quoted token" && d.range.end == code.size() &&
          (ch == '\'' || (ch == '"' && !options.language.mysqlAnsiIdentifiers())) && tiDbAdvisorSource(significant, at)) {
        auto closed = source;
        closed.insert(base + code.size(), 1, ch);
        return retryWithClosed(std::move(closed));
      }
      // Recover only an EXECUTE operand. The second pass still asks the
      // routine parser to prove this is a single dynamic command literal.
      if (recoverLiteral && dialectMatches(dialect, DialectCompletionTag::PostgreSql) && d.message == "unterminated dollar string" &&
          d.range.end == code.size() && routineDynamicPrefix(tokens, at)) {
        const auto tagEnd = source.find('$', at + 1);
        if (tagEnd != std::string::npos && tagEnd < cursor) {
          auto closed = source;
          closed.insert(base + code.size(), source.substr(at, tagEnd - at + 1));
          return retryWithClosed(std::move(closed));
        }
      }
      if (recoverLiteral && d.message == "unterminated quoted token" &&
          d.range.end == code.size() && routineDynamicPrefix(tokens, at) &&
          (ch == '\'' ||
           ((ch == 'E' || ch == 'e') && at + 1 < source.size() && source[at + 1] == '\''))) {
        auto closed = source;
        closed.insert(base + code.size(), 1, '\'');
        return retryWithClosed(std::move(closed));
      }
      if (const auto variable = unfinishedUserVariable(d, base)) {
        quotedVariable = true;
        result.replacement = *variable;
        if (d.message == "unterminated quoted token") result.replacement.end = identifierEnd();
        break;
      }
      if (unfinishedIdentifier && d.range.begin == *unfinishedIdentifier) {
        // A single missing close is not permission to replace a previous
        // statement or line. A warehouse token may also end at a newline.
        if (!recoverableIdentifier(at, base + d.range.end)) {
          result.suppressed = true;
          return false;
        }
        quotedPrefix = true;
        // An unfinished quote can extend the lexer diagnostic to EOF. Only
        // replace the identifier at the caret, keeping the SQL tail available
        // for scope recovery (including FROM after a projection).
        result.replacement = {at, identifierEnd()};
        recoverLookahead = true;
        break;
      }
      if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && routineHeader && ch == '$' &&
          at + 1 == cursor && d.message != "unterminated dollar string")
        continue;
      // A bare # or ## is an incomplete T-SQL table name. Recover only the
      // prefix at the caret. A hash in a MySQL comment remains opaque.
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && ch == '#' && cursor <= base + d.range.end &&
          d.message == "expected temporary table name") {
        result.replacement = {at, base + d.range.end};
        continue;
      }
      if (d.message == "unterminated quoted SQL token" ||
          d.message == "unterminated Couchbase SQL++ quoted token" ||
          ch == '\'' || ch == '"' || ch == '$' || ch == '`' ||
          (at + 1 < source.size() && source[at + 1] == '\'' &&
           (ch == 'q' || ch == 'Q' || ch == 'n' || ch == 'N' || ch == 'e' ||
            ch == 'E')) ||
          source.compare(at, 2, "/*") == 0 ||
          source.compare(at, 2, "--") == 0 || ch == '#') {
        result.suppressed = true;
        return false;
      }
      if (d.code == DiagnosticCode::InvalidEncoding) {
        result.diagnostics.push_back(d);
        return false;
      }
    }
    if (result.replacement.begin == cursor && result.replacement.end == cursor) {
      auto begin = cursor;
      while (begin > base &&
             replacementWordByte(begin - 1))
        --begin;
      const auto end = followingClause ? cursor : identifierEnd();
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && begin > base && source[begin - 1] == '@') {
        --begin;
        parameterPrefix = true;
      }
      result.replacement = {begin, end};
    }
    if (recoverLookahead) recoverIdentifierLookahead();
    prefix = source.substr(result.replacement.begin,
                           cursor - result.replacement.begin);
    if (quotedVariable && prefix.size() >= 2) {
      // Let the dialect lexer decode doubled delimiters and SQL-mode
      // dependent escapes. The candidate replaces the entire @ token.
      if (!afterClosingQuote) prefix += prefix[1];
      if (prefix.size() == 3 && prefix[1] == prefix[2]) {
        prefix = "@";
      } else {
        if (prefix.size() > maxVariablePrefix) return false;
        Compilation part(dialect, prefix, options.language, "<variable prefix>");
        lex(part, true, true);
        if (!part.diagnostics.empty() || part.tokens.size() != 2 ||
            part.tokens.front().kind != TokenKind::Variable) return false;
        prefix = "@" + mySqlUserVariableName(part.tokens.front().value);
      }
    } else if (quotedPrefix && options.language.extension == SqlExtension::ClickHouse &&
               prefix.compare(0, 3, "\xe2\x80\x9c") == 0) {
      prefix.erase(0, 3);
      if (afterClosingQuote && prefix.size() >= 3) prefix.resize(prefix.size() - 3);
    } else if (quotedPrefix && escapedIdentifier(dialect, options.language) &&
               prefix.find('\\') != std::string::npos) {
      // Match decoded catalog names even when a prefix contains escaped
      // punctuation or Unicode. Never treat an incomplete escape as SQL.
      if (prefix.size() > 64 * 1024) return false;
      if (!afterClosingQuote) prefix += prefix.front();
      Compilation part(dialect, prefix, options.language, "<identifier prefix>");
      lex(part, true, true);
      if (!part.diagnostics.empty() || part.tokens.size() != 2 ||
          part.tokens.front().kind != TokenKind::Identifier) {
        result.suppressed = true;
        return false;
      }
      prefix = part.tokens.front().value;
    } else if ((quotedPrefix || duckDbColumnLiteral || jsonKeyLiteral) && !prefix.empty()) {
      const char close = prefix[0] == '[' ? ']' : prefix[0];
      prefix.erase(0, 1);
      std::string unescaped;
      for (std::size_t i = 0; i < prefix.size(); ++i) {
        unescaped += prefix[i];
        if ((prefix[i] == close || (quotedPrefix && options.language.extension == SqlExtension::SapIq &&
                                   prefix[i] == '\'')) &&
            i + 1 < prefix.size() && prefix[i + 1] == prefix[i])
          ++i;
      }
      prefix = std::move(unescaped);
      if (afterClosingQuote && !prefix.empty() && prefix.back() == close)
        prefix.pop_back();
    }
    for (const auto &t : tokens)
      if (t.kind != TokenKind::Comment && t.kind != TokenKind::End &&
          t.range.end <= result.replacement.begin)
        before.push_back(t);
    recoverProjectionStar();
    if (!before.empty() && before.back().value == ".") {
      auto i = before.size() - 1;
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && i >= 2 && isSymbol(before[i - 1], ".") && ident(before[i - 2])) {
        qualifier = {canonical(before[i - 2]), ""};
        return true;
      }
      while (i > 0 && (ident(before[i - 1]) ||
          (dialectMatches(dialect, DialectCompletionTag::Oracle) &&
           before[i - 1].kind == TokenKind::Parameter && !before[i - 1].value.empty() &&
           before[i - 1].value.front() == ':'))) {
        qualifier.push_back(canonical(before[i - 1]));
        if (i < 2 || before[i - 2].value != ".")
          break;
        i -= 2;
      }
      std::reverse(qualifier.begin(), qualifier.end());
    }
    return true;
  }

auto Completer::pivotCompletionSite() -> PivotSite {
    const bool literalBuckets=unpivotNullOptions();
    if ((!literalBuckets && !dialectMatches(dialect, DialectCompletionTag::SqlServer)) || parameterPrefix || !qualifier.empty()) return PivotSite::None;
    const auto nearest=openColumnList();
    if (!nearest || !*nearest) return PivotSite::None;
    const auto pivotOpen=[&](auto opening) { return opening && wordAt(before,opening-1,"PIVOT"); };
    const auto end=before.size();
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && wordAt(before,*nearest-1,"FOR")) {
      const auto outer=openingParenthesis(*nearest);
      if (outer && pivotOpen(*outer)) {
        auto slot=*nearest+1;
        for (;slot+1<end && ident(before[slot]) && isSymbol(before[slot+1],",");slot+=2) {
          stop();
          ++pivotAxisWidth;
        }
        if (slot==end) return PivotSite::Axis;
      }
    }
    if (*nearest+1==end && *nearest>=3 && pivotOpen(*nearest-2) &&
        before[*nearest-1].kind==TokenKind::Word) return PivotSite::Argument;
    if (!pivotOpen(*nearest)) return PivotSite::None;
    auto at=*nearest+1;
    if (at==end) return PivotSite::Aggregate;
    if (at+1>=end || before[at].kind!=TokenKind::Word || !isSymbol(before[at+1],"(")) return PivotSite::None;
    at+=2;
    for (;at<end && !isSymbol(before[at],")");++at) {
      if ((at&63u)==0) stop();
      if (!ident(before[at]) && !isSymbol(before[at],".") && !isSymbol(before[at],"*")) return PivotSite::None;
    }
    if (at==end) return PivotSite::None;
    ++at;
    if (literalBuckets && at<end && !wordAt(before,at,"FOR")) {
      if (wordAt(before,at,"AS")) ++at;
      if (at==end || !ident(before[at])) return PivotSite::None;
      ++at;
    }
    if (at==end) return PivotSite::For;
    if (!wordAt(before,at++,"FOR")) return PivotSite::None;
    if (at==end) return PivotSite::Axis;
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql) && unpivotNameList(end)==at)
      return PivotSite::In;
    return at+1==end && ident(before[at])?PivotSite::In:PivotSite::None;
  }

auto Completer::pivotCompletionSuffix() -> std::string {
    if (pivotSite!=PivotSite::Argument && pivotSite!=PivotSite::Axis) return {};
    const auto next=nextCompletionToken();
    if (next!=tokens.end() && next->kind!=TokenKind::End && !isSymbol(*next,";")) return {};
    std::string result=pivotSite==PivotSite::Argument?") FOR nvd_pivot_axis":"";
    if (dialectMatches(dialect, DialectCompletionTag::PostgreSql)) {
      const auto opening=openColumnList();
      if (pivotSite==PivotSite::Axis && opening && *opening && wordAt(before,*opening-1,"FOR"))
        result+=")";
      result+=" IN (";
      if (pivotAxisWidth>1) result+="(";
      for (std::size_t i=0;i<pivotAxisWidth;++i) result+=i?", NULL":"NULL";
      if (pivotAxisWidth>1) result+=")";
      result+=" AS nvd_bucket)) nvd_pivot_result";
    } else {
      result+=unpivotNullOptions()?" IN ('nvd' AS nvd_bucket)) nvd_pivot_result":
                                      " IN ([nvd_bucket])) AS nvd_pivot_result";
    }
    return result;
  }

auto Completer::namedWindowDefinition(std::size_t opening) -> bool {
    if (!namedWindowCompletion() || opening<3 ||
        !wordAt(before,opening-1,"AS") || !ident(before[opening-2])) return false;
    auto name=opening-2;
    while (name && !wordAt(before,name-1,"WINDOW")) {
      stop();
      if (name<3 || !isSymbol(before[name-1],",") || !isSymbol(before[name-2],")")) return false;
      const auto preceding=openingParenthesis(name-2);
      if (!preceding || *preceding<3 || !wordAt(before,*preceding-1,"AS") || !ident(before[*preceding-2]))
        return false;
      name=*preceding-2;
    }
    return name && wordAt(before,name-1,"WINDOW");
  }

auto Completer::expressionSuffix() -> std::string {
    const bool pg=dialectMatches(dialect, DialectCompletionTag::PostgreSql);
    auto object=1u;
    if (wordAt(before,0,"CREATE"))
      while (wordAt(before,object,"TEMP") || wordAt(before,object,"TEMPORARY") ||
             wordAt(before,object,"UNLOGGED") || wordAt(before,object,"GLOBAL") ||
             wordAt(before,object,"LOCAL")) ++object;
    const bool tableDdl=(wordAt(before,0,"CREATE") || wordAt(before,0,"ALTER")) &&
                        wordAt(before,object,"TABLE");
    const auto dorisCast = [&](std::size_t open) {
      return open && isSymbol(before[open], "(") && (open < 2 || !isSymbol(before[open - 2], ".")) &&
          (wordAt(before, open - 1, "CAST") ||
           (wordAt(before, open - 1, "TRY_CAST") && !detail::dorisBefore4(options.language)));
    };
    const bool dorisAccess = isDorisGrammar(options.language.extension) && !before.empty() &&
        (isSymbol(before.back(), "[") || isSymbol(before.back(), ".") || isSymbol(before.back(), ",") ||
         dorisCast(before.size() - 1));
    if ((!pg && !tableDdl && !windowOpening && !dialectMatches(dialect, DialectCompletionTag::Db2) && !dorisAccess) ||
        source.find_first_of("[(",base)>=result.replacement.begin) return {};
    std::vector<std::size_t> openings;
    std::size_t lastAs = 0;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (dorisAccess && wordAt(before, i, "AS")) lastAs = i + 1;
      if (token.kind!=TokenKind::Symbol) continue;
      if (token.value=="(" || (token.value=="[" && !isInterSystemsSql(dialect))) {
        if (openings.size()>=options.language.limits.nesting) return {};
        openings.push_back(i);
      }
      else if (token.value==")" || token.value=="]") {
        if (openings.empty() || before[openings.back()].value!=(token.value==")"?"(":"[")) return {};
        openings.pop_back();
      }
    }
    std::string suffix;
    if (windowOpening) {
      for (auto i=openings.rbegin();i!=openings.rend();++i) {
        suffix+=before[*i].value=="["?']':')';
        if (*i==*windowOpening) return suffix;
      }
      return {};
    }
    if (dorisAccess && !tableDdl) {
      // Balance only unfinished access expressions in the probe. In
      // particular, a comma in a projection is not a function argument.
      for (auto it = openings.rbegin(); it != openings.rend(); ++it) {
        const auto open = *it;
        if (isSymbol(before[open], "[")) suffix += ']';
        // Supply a target only in the disposable probe so a partially
        // typed receiver inside CAST can still see the following FROM.
        else if (open >= lastAs && dorisCast(open)) suffix += " AS STRING)";
        else if (open && (wordAt(before, open - 1, "ELEMENT_AT") ||
                          wordAt(before, open - 1, "STRUCT_ELEMENT")) &&
                 (open < 2 || !isSymbol(before[open - 2], "."))) suffix += ')';
        else break;
      }
      return suffix;
    }
    if (dialectMatches(dialect, DialectCompletionTag::Db2) && !tableDdl) {
      // Close only the pending navigation/ranking arguments in the analysis
      // copy. An unmatched outer query is not part of the OLAP invocation.
      for (auto it = openings.rbegin(); it != openings.rend(); ++it) {
        const auto open = *it;
        if (!isSymbol(before[open], "(") || !open) break;
        suffix += ')';
        if (before[open - 1].kind != TokenKind::Word ||
            (open >= 2 && isSymbol(before[open - 2], "."))) continue;
        const auto op = builtinOperator(dialect, {fold(before[open - 1].value)}, {false}, 0);
        if (op && op->kind == RoutineKind::Window) return suffix;
      }
      return {};
    }
    if (std::any_of(openings.begin(),openings.end(),[&](auto i) {
          return isSymbol(before[i],"(") &&
              ((tableDdl && i && wordAt(before,i-1,"CHECK")) ||
               (pg && i>=2 && wordAt(before,i-2,"WITHIN") && wordAt(before,i-1,"GROUP")));
        })) {
      for (auto i=openings.rbegin();i!=openings.rend();++i) suffix+=before[*i].value=="["?']':')';
      return suffix;
    }
    if (!pg) return {};
    for (auto it=openings.rbegin();it!=openings.rend();++it) {
      if (before[*it].value=="[") {
        suffix+=']';
        continue;
      }
      if (*it<2 || before[*it-1].kind!=TokenKind::Word || before[*it-2].kind!=TokenKind::Symbol) break;
      const auto quantifier=fold(before[*it-1].value);
      const auto &op=before[*it-2].value;
      if ((quantifier!="ANY" && quantifier!="SOME" && quantifier!="ALL") ||
          (op!="=" && op!="<>" && op!="!=" && op!="<" && op!=">" && op!="<=" && op!=">=")) break;
      suffix+=')';
    }
    return suffix;
  }

void Completer::findCaseFrames() {
    std::size_t depth=0;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(") || (isSymbol(token,"[") && !isInterSystemsSql(dialect))) {
        ++depth;
        continue;
      }
      if (isSymbol(token,")") || isSymbol(token,"]")) {
        if (depth) --depth;
        while (!caseFrames.empty() && caseFrames.back().depth>depth) caseFrames.pop_back();
        continue;
      }
      if (isSymbol(token,";")) {
        caseFrames.clear();
        continue;
      }
      auto *active=!caseFrames.empty() && caseFrames.back().depth==depth?&caseFrames.back():nullptr;
      if (wordAt(before,i,"CASE") && i) {
        const auto &previous=before[i-1];
        static const std::set<std::string> operators{
            "(", "[", ",", "=", ":=", "+", "-", "*", "/", "||", ">", "<", ">=", "<=", "<>", "!="};
        static const std::set<std::string> expressionAfter{
            "SELECT","DISTINCT","ALL","WHEN","WHERE","AND","OR","NOT","ON","HAVING","RETURN","RETURNING","DEFAULT"};
        const bool beginsExpression=(previous.kind==TokenKind::Symbol && operators.count(previous.value)) ||
            (previous.kind==TokenKind::Word && expressionAfter.count(fold(previous.value))) ||
            (active && active->anchor==i-1 &&
             (active->phase==CasePhase::Result || active->phase==CasePhase::Fallback));
        if (beginsExpression && caseFrames.size()<options.language.limits.nesting)
          caseFrames.push_back({depth,i});
        continue;
      }
      if (!active) continue;
      if (wordAt(before,i,"END")) {
        caseFrames.pop_back();
      } else if (wordAt(before,i,"WHEN") &&
                 (active->phase==CasePhase::Subject || active->phase==CasePhase::Result)) {
        *active={depth,i,CasePhase::Condition};
      } else if (wordAt(before,i,"THEN") && active->phase==CasePhase::Condition) {
        *active={depth,i,CasePhase::Result};
      } else if (wordAt(before,i,"ELSE") && active->phase==CasePhase::Result) {
        *active={depth,i,CasePhase::Fallback};
      } else if (active->phase==CasePhase::Condition && wordAt(before,i,"BETWEEN")) {
        active->pendingBetween=true;
      } else if (wordAt(before,i,"AND")) {
        active->pendingBetween=false;
      }
    }
    if (caseFrames.empty() || caseFrames.back().depth!=depth) caseFrames.clear();
    else {
      const auto outer=std::find_if(caseFrames.begin(),caseFrames.end(),[&](const auto &item) {
        return item.depth==depth;
      });
      caseFrames.erase(caseFrames.begin(),outer);
    }
  }

auto Completer::caseRecoverySuffix() const -> std::string {
    if (caseFrames.empty()) return {};
    const auto next=nextCompletionToken();
    if (next!=tokens.end() && next->kind!=TokenKind::End && !isSymbol(*next,";") &&
        !isSymbol(*next,")") && !isSymbol(*next,",") &&
        !(next->kind==TokenKind::Word && (fold(next->value)=="FROM" || fold(next->value)=="AS")))
      return {};
    std::string suffix;
    for (auto frame=caseFrames.rbegin();frame!=caseFrames.rend();++frame) {
      if (frame->phase==CasePhase::Subject) suffix+=" WHEN NULL THEN NULL";
      else if (frame->phase==CasePhase::Condition) {
        if (frame->pendingBetween) suffix+=" AND NULL";
        suffix+=" THEN NULL";
      }
      suffix+=" END";
    }
    return suffix;
  }

auto Completer::postgresOpenSubscriptTarget() -> bool {
    std::size_t depth=0;
    bool update=false, target=false;
    for (std::size_t i=0;i<before.size();++i) {
      if ((i&63u)==0) stop();
      const auto &token=before[i];
      if (isSymbol(token,"(") || isSymbol(token,"[")) ++depth;
      else if ((isSymbol(token,")") || isSymbol(token,"]")) && depth) --depth;
      else if (!depth) {
        if (wordAt(before,i,"UPDATE")) update=true;
        else if (update && (wordAt(before,i,"SET") || isSymbol(token,","))) target=true;
        else if (isSymbol(token,"=")) target=false;
        else if (isSymbol(token,";") || wordAt(before,i,"FROM") || wordAt(before,i,"RETURNING") ||
                 wordAt(before,i,"WHERE")) update=target=false;
      }
    }
    return update && target;
  }

auto Completer::sqlServerOutputSuffix() -> std::string_view {
    if (!dialectMatches(dialect, DialectCompletionTag::SqlServer) || before.empty() ||
        (!wordAt(before,0,"WITH") && !wordAt(before,0,"INSERT") && !wordAt(before,0,"MERGE"))) return {};
    bool insert=wordAt(before,0,"INSERT"), merge=wordAt(before,0,"MERGE"), output=false;
    std::size_t depth=0;
    for (std::size_t i=1;i<before.size();++i) {
      if ((i&63u)==0) stop();
      if (isSymbol(before[i],"(")) ++depth;
      else if (isSymbol(before[i],")") && depth) --depth;
      else if (!depth) {
        if (!insert && !merge) {
          if (wordAt(before,i,"UPDATE") || wordAt(before,i,"DELETE") || wordAt(before,i,"SELECT")) return {};
          insert=wordAt(before,i,"INSERT");
          merge=wordAt(before,i,"MERGE");
        }
        if ((insert || merge) && wordAt(before,i,"OUTPUT")) output=true;
        if (output && (wordAt(before,i,"VALUES") || wordAt(before,i,"SELECT") ||
                       wordAt(before,i,"DEFAULT") || wordAt(before,i,"EXEC") ||
                       wordAt(before,i,"EXECUTE") || isSymbol(before[i],";"))) return {};
      }
    }
    if (!output || depth) return {};
    const auto next=nextCompletionToken();
    if (next==tokens.end() || next->kind==TokenKind::End) return merge?";":" DEFAULT VALUES";
    if (insert && isSymbol(*next,";")) return " DEFAULT VALUES";
    return {};
  }

auto Completer::distinguishSources(VisibleRelation &previous, VisibleRelation &next) const -> bool {
    if (previous.depth != next.depth) return false;
    const auto left = detail::baseTableOwner(dialect, options.language.extension, previous.table);
    const auto right = detail::baseTableOwner(dialect, options.language.extension, next.table);
    if (names.olapCatalogs) {
      const auto first = detail::olapTablePath(previous.table, &names);
      const auto second = detail::olapTablePath(next.table, &names);
      if (!first.catalog.empty() && !second.catalog.empty() && !first.database.empty() &&
          !second.database.empty() && relationKey(std::string(first.catalog)) != relationKey(std::string(second.catalog))) {
        previous.catalogOwner = first.catalog;
        next.catalogOwner = second.catalog;
        previous.owner = first.database;
        next.owner = second.database;
        return true;
      }
      if (!first.database.empty() && !second.database.empty() &&
          relationKey(std::string(first.database)) != relationKey(std::string(second.database))) {
        previous.owner = first.database;
        next.owner = second.database;
        return true;
      }
    }
    if (left.empty() || right.empty() || relationKey(std::string(left)) == relationKey(std::string(right))) return false;
    previous.owner = left;
    next.owner = right;
    return true;
  }

auto Completer::locateDorisStruct(std::size_t probe) -> bool {
    if (!isDorisGrammar(options.language.extension) || parameterPrefix || before.empty()) return false;
    const bool dot = isSymbol(before.back(), ".");
    if (!dot && (quotedPrefix || (!isSymbol(before.back(), "[") && !isSymbol(before.back(), ","))))
      return false;
    for (const auto *program : programs) {
      for (const auto &query : program->queries) {
        for (const auto &access : query.expressions) {
          stop();
          if (access.operands.size() != 2 ||
              (access.kind != ExprKind::Subscript && access.kind != ExprKind::Call)) continue;
          const auto &key = query.expressions.at(access.operands.back());
          if (key.origin.begin != probe) continue;
          if (dot) {
            if (access.kind != ExprKind::Subscript || access.value != "." ||
                key.kind != ExprKind::String || key.value != marker) continue;
          } else {
            if (key.kind != ExprKind::Name || key.name.size() != 1 || key.name.front() != marker) continue;
            if (access.kind == ExprKind::Call) {
              if (access.routineResolved) continue;
              const auto op = builtinOperator(program->sourceProfile(query), access.name, access.nameQuoted, 2);
              if (!op || !isDorisGrammar(op->nativeProfile) ||
                  (op->name != "ELEMENT_AT" && op->name != "STRUCT_ELEMENT") ||
                  (op->name == "STRUCT_ELEMENT" && detail::dorisStructElementRemoved(options.language))) continue;
            }
          }
          const auto &base = query.expressions.at(access.operands.front());
          if (!base.sqlType) continue;
          const auto &type = program->types.get(base.sqlType);
          if (type.arrayDimensions || !type.structured || type.structured->kind != StructuredTypeKind::Row)
            continue;
          dorisStructCompletion = type.structured;
          dorisKeyArgument = !dot;
          result.parsedScope = true;
          return true;
        }
      }
    }
    return false;
  }


void Completer::recoveredAstScope(const Compilation &compiled, std::size_t at) {
    const auto canonical = [&](const NamePart &part) {
      return canonicalIdentifier(dialect, compiled.ast.identifier(part.identifier), part.quoted);
    };
    const auto spanSize = [](const SelectStatement &q) {
      return q.range.end >= q.range.begin ? q.range.end - q.range.begin : std::size_t(-1);
    };
    const SelectStatement *rootMatch = nullptr;
    for (const auto &stmt : compiled.recoveredStatements) {
      if (stmt.range.begin <= at && (stmt.range.end == 0 || at <= stmt.range.end)) {
        if (!rootMatch || spanSize(stmt) <= spanSize(*rootMatch)) rootMatch = &stmt;
      }
    }
    if (!rootMatch) {
      for (auto it = compiled.recoveredStatements.rbegin(); it != compiled.recoveredStatements.rend(); ++it) {
        if (it->range.begin <= at && (!it->tables.empty() || !it->ctes.empty())) {
          rootMatch = &*it;
          break;
        }
      }
    }
    const SelectStatement *target = rootMatch;
    for (QueryId id = 1; id <= compiled.ast.queryCount(); ++id) {
      stop();
      const auto &q = compiled.ast.query(id);
      if (q.range.begin <= at && at <= q.range.end && (!q.tables.empty() || !q.ctes.empty())) {
        if (!target || spanSize(q) < spanSize(*target)) target = &q;
      }
    }
    if (!target) return;
    const auto identifierMarker = canonicalIdentifier(dialect, marker, false);
    std::unordered_map<std::string, std::shared_ptr<TableDefinition>> cteDefs;
    const auto pushCol = [](TableDefinition &def, std::string colName) {
      if (colName.empty()) return;
      ColumnDefinition col;
      col.name = std::move(colName);
      def.columns.push_back(std::move(col));
    };
    const auto recordCtes = [&](const std::vector<CommonTableExpression> &list) {
      for (const auto &cte : list) {
        if (cte.range.end >= at) continue;
        const auto name = canonical(cte.name);
        if (name.empty() || name == identifierMarker) continue;
        ctes.push_back(name);
        auto def = std::make_shared<TableDefinition>();
        if (!cte.columns.empty()) {
          for (const auto &col : cte.columns) pushCol(*def, canonical(col));
        } else if (cte.query && cte.query <= compiled.ast.queryCount()) {
          const auto &cteQuery = compiled.ast.query(cte.query);
          for (const auto &proj : cteQuery.projections) {
            if (proj.alias) {
              pushCol(*def, canonical(*proj.alias));
              continue;
            }
            if (!proj.expression || proj.expression > compiled.ast.size()) continue;
            const auto &expr = compiled.ast.expression(proj.expression);
            if (expr.kind == ExprKind::Name && !expr.name.empty()) {
              pushCol(*def, canonical(expr.name.back()));
            } else if (expr.kind == ExprKind::Star && catalog) {
              for (const auto &src : cteQuery.tables) {
                std::vector<std::string> parts;
                for (const auto &part : src.name) parts.push_back(canonical(part));
                if (!parts.empty()) {
                  if (auto found = catalog->findTable(names, parts)) {
                    for (const auto &col : found->columns) def->columns.push_back(col);
                  }
                }
              }
            }
          }
        }
        def->arityKnown = !def->columns.empty();
        def->complete = !def->columns.empty();
        cteDefs.emplace(relationKey(name), std::move(def));
      }
    };
    if (rootMatch && rootMatch != target) recordCtes(rootMatch->ctes);
    recordCtes(target->ctes);

    std::vector<bool> allowedTables(target->tables.size(), true);
    const Relation *matchedCondition = nullptr;
    std::size_t bestSpan = std::size_t(-1);
    for (const auto &rel : target->relations) {
      if (!rel.condition || rel.condition > compiled.ast.size()) continue;
      const auto r = compiled.ast.expression(rel.condition).range;
      if (r.begin <= at && at <= r.end && (r.end - r.begin) < bestSpan) {
        bestSpan = r.end - r.begin;
        matchedCondition = &rel;
      }
    }
    if (matchedCondition) {
      std::fill(allowedTables.begin(), allowedTables.end(), false);
      auto markSubtree = [&](auto &self, RelationId id, std::size_t depth) -> void {
        if (!id || id > target->relations.size() || depth > 128) return;
        const auto &rel = target->relations[id - 1];
        if (!rel.left && !rel.right) {
          if (rel.table < allowedTables.size()) allowedTables[rel.table] = true;
          return;
        }
        self(self, rel.left, depth + 1);
        self(self, rel.right, depth + 1);
      };
      markSubtree(markSubtree, matchedCondition->left, 0);
      markSubtree(markSubtree, matchedCondition->right, 0);
    } else if (!target->tables.empty() && at >= target->tables.front().range.begin) {
      for (std::size_t idx = 0; idx < target->tables.size(); ++idx) {
        if (target->tables[idx].range.end > at) allowedTables[idx] = false;
      }
    }

    std::unordered_map<std::string, std::size_t> shadowed;
    for (std::size_t idx = 0; idx < target->tables.size(); ++idx) {
      if (!allowedTables[idx]) continue;
      const auto &src = target->tables[idx];
      stop();
      ModelTable table;
      for (const auto &part : src.name) table.name.push_back(canonical(part));
      if (src.alias) {
        table.alias = canonical(*src.alias);
        table.aliasOrigin = src.alias->range;
      }
      const auto alias = table.alias.empty() ? (table.name.empty() ? std::string{} : table.name.back())
                                             : table.alias;
      if (alias.empty() || alias == identifierMarker) continue;
      if (table.name.size() == 1) {
        if (const auto it = cteDefs.find(relationKey(table.name.front())); it != cteDefs.end())
          table.definition = it->second;
      }
      if (!table.definition && catalog && !table.name.empty()) {
        if (auto found = catalog->findTable(names, table.name))
          table.definition = std::make_shared<const TableDefinition>(std::move(*found));
      }
      const auto shortName = relationKey(alias);
      const auto [prior, fresh] = shadowed.emplace(shortName, visible.size());
      VisibleRelation next{alias, std::move(table), false, 0};
      if (fresh) {
        visible.push_back(std::move(next));
      } else {
        visible[prior->second] = std::move(next);
      }
    }
    if (!visible.empty() || !ctes.empty()) result.parsedScope = true;
  }

auto Completer::rowFunctionArgumentClosings() -> std::size_t {
    if (!completionDialectTraits(dialect).supportsJsonTableWalk ||
        before.size() < 3) return 0;
    const auto next = nextCompletionToken();
    if (next != tokens.end() && next->kind != TokenKind::End && !isSymbol(*next, ";")) return 0;
    std::size_t closed = 0, arguments = 1;
    for (auto index = before.size(); index > 2; --index) {
      stop();
      const auto &token = before[index - 1];
      if (isSymbol(token, ")")) ++closed;
      else if (isSymbol(token, "(")) {
        if (closed) {
          --closed;
          continue;
        }
        auto name = index - 2;
        // A derived table also needs an alias and possibly a join predicate.
        // Leave the complete frame to the query recovery pass.
        if ((wordAt(before, name, "LATERAL") || wordAt(before, name, "APPLY")) &&
            (wordAt(before, index, "SELECT") || wordAt(before, index, "WITH"))) return 0;
        if (!ident(before[name]) || (dialectMatches(dialect, DialectCompletionTag::Sqlite) && !sqliteJsonWalkKind(before[name].value)))
          return 0;
        if (dialectMatches(dialect, DialectCompletionTag::Oracle) && wordAt(before, name, "COLUMNS")) {
          ++arguments;
          continue;
        }
        while (name >= 2 && isSymbol(before[name - 1], ".") && ident(before[name - 2]))
          name -= 2;
        if (!name) return 0;
        if ((dialectMatches(dialect, DialectCompletionTag::Sqlite) || dialectMatches(dialect, DialectCompletionTag::Oracle)) && isSymbol(before[name - 1], ","))
          return arguments;
        if (before[name - 1].kind != TokenKind::Word) return 0;
        const auto lead = fold(before[name - 1].value);
        if (lead == "FROM" || lead == "JOIN" ||
            (completionDialectTraits(dialect).supportsApplyOperator && lead=="APPLY") ||
            (!dialectMatches(dialect, DialectCompletionTag::SqlServer) && (lead == "LATERAL" || lead == "USING")))
          return arguments;
        return 0;
      } else if (isSymbol(token, ";")) break;
    }
    return 0;
  }

void Completer::findOracleMacroOperand(const ModelStatement &query, std::size_t at) {
    for (const auto &call : query.expressions) {
      stop();
      if (!call.oracleOrEmpty().macroExpansion || call.origin.begin>at || at>=call.origin.end) continue;
      for (const auto id : call.operands) {
        const auto &operand=oracleMacroActual(query,id);
        if (!operand.oracleOrEmpty().macroOperand || operand.origin.begin>at || at>=operand.origin.end) continue;
        oracleMacroOperand=operand.oracleOrEmpty().macroOperand->kind;
        if (oracleMacroOperand==OracleMacroOperandKind::ColumnNames && operand.kind==ExprKind::Call) {
          oracleMacroColumnList=std::any_of(operand.operands.begin(),operand.operands.end(), [&](auto column) {
            const auto range=query.expressions.at(column).origin;
            return range.begin<=at && at<range.end;
          });
          for (const auto arg : call.operands) {
            const auto &descriptor=oracleMacroActual(query,arg).oracleOrEmpty().macroOperand;
            if (descriptor && descriptor->relation) oracleMacroInputTables.push_back(descriptor->relation.get());
          }
        }
        return;
      }
    }
  }

auto Completer::oracleMacroOperandGrammar() -> bool {
    if (dialectMatches(dialect, DialectCompletionTag::Oracle) && oracleMacroOperand==OracleMacroOperandKind::Scalar && catalog &&
        nameSite.callArgument && !nameSite.callArgument->procedure &&
        !nameSite.callArgument->associationPresent && nameSite.callArgument->precedingNames.empty()) {
      const auto &site=*nameSite.callArgument;
      const auto &context=routineQueryContext ? *routineQueryContext : names;
      if (context.environment==SemanticEnvironment::Sql) {
        const auto candidates=catalog->findRoutines(context,site.routine,false);
        if (candidates.size()==1 && candidates.front().oracleSqlMacro && candidates.front().parameters &&
            site.index<candidates.front().parameters->size() &&
            featureStatus(dialect,options.language,oracleMacroFeature(*candidates.front().oracleSqlMacro))==FeatureStatus::Available)
          oracleMacroOperand=candidates.front().parameters->at(site.index).oracleMacroOperand;
      }
    }
    if (oracleMacroOperand==OracleMacroOperandKind::Scalar) return false;
    if (oracleMacroOperand==OracleMacroOperandKind::Relation) {
      namedCallArgumentGrammar();
      expect=Expect::Relation;
      return true;
    }
    expect=Expect::FixedKeywords;
    if (oracleMacroColumnList) {
      if (!qualifier.empty()) return true;
      std::size_t count=0;
      for (const auto *table : oracleMacroInputTables)
        for (const auto &column : table->columns) {
          stop();
          if (++count>options.maxCatalogEntries) {
            result.truncated=true;
            return true;
          }
          add(column.name, spelling(column.name, quotedPrefix), "macro table column", CompletionKind::Column, 150);
        }
    } else if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const auto next=nextCompletionToken();
      const bool opened=next!=tokens.end() && isSymbol(*next,"(");
      add("COLUMNS", opened ? "COLUMNS" : "COLUMNS()", "SQL macro column names", CompletionKind::Snippet, 155, opened ? 7 : 8);
    }
    return true;
  }

auto Completer::run() -> CompletionResult {
    try {
      const auto initialDatabase = names.database;
      if (!scan())
        return result;
      stop();
      caseSensitiveRelations = mysql(dialect) && (!catalog || !catalog->relationNameEquals("A", "a"));
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && options.language.extension == SqlExtension::None) {
        const bool exact = names.sqlServerQueryCaseSensitive.value_or(false);
        caseSensitiveRelations = catalog ? !catalog->relationNameEquals("A", "a") : exact;
        sqlServerExactColumns = catalog ? !catalog->columnNameEquals("A", "a") : exact;
        if (sqlServerExactColumns) bindingPrefix = prefix;
      }
      // Rank by the spelling the binder would see. A quoted "Name" and
      // unquoted Name may refer to different columns in the same relation.
      if ((dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Oracle) || dialectMatches(dialect, DialectCompletionTag::SapHana)) &&
          !detail::foldQueryNames(dialect, options.language.extension))
        bindingPrefix = canonicalName(prefix, quotedPrefix);
      followingDot = completionSymbolFollows('.');
      scopes();
      if (projectionStar && !projectionMarker()) {
        result.replacement = {cursor, cursor};
        return result;
      }
      // A blank T-SQL declaration starts a new binding. Do not fill it
      // with a variable already in scope, or overwrite an existing name.
      if (dialectMatches(dialect, DialectCompletionTag::SqlServer) && !before.empty() && wordAt(before, before.size() - 1, "DECLARE") &&
          prefix.empty() && !quotedPrefix && result.replacement.begin == result.replacement.end) {
        const auto next = nextCompletionToken();
        result.metadataFresh = catalog && catalog->current();
        if (options.snippets && !options.columnListOnly && (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";"))) {
          const bool lower = options.keywordCase == KeywordCase::Lower;
          add("@name INT", lower ? "@name int" : "@name INT",
              "declare a scalar variable", CompletionKind::Snippet, 150, 1, 4);
          if (options.maxItems > 1)
            add("@rows TABLE", lower ? "@rows table (id int)" : "@rows TABLE (id INT)",
                "declare a table variable", CompletionKind::Snippet, 145, 1, 4);
        }
        result.suppressed = result.items.empty();
        return result;
      }
      bool historicalAlias = false;
      if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachHistoricalRead) &&
          !quotedPrefix && !followingDot && cursor == result.replacement.end && !before.empty() &&
          wordAt(before, before.size() - 1, "AS") && (fold(prefix) == "O" || fold(prefix) == "OF")) {
        const auto next = nextCompletionToken();
        if (next == tokens.end() || next->kind == TokenKind::End || isSymbol(*next, ";") || isSymbol(*next, ")"))
          historicalAlias = selectContinuationGrammar(true);
      }
      if ((!historicalAlias && nameSite.kind == NameCompletionKind::AliasDeclaration) || routineSite.sqlServerDeclarationName) {
        result.suppressed = true;
        return result;
      }
      // A declaration can also be a partial clause (e.g. FROM t wh).
      // Allow keyword continuations after two letters, but never replace a
      // one-letter alias or the remaining text of a name being edited.
      const bool typingAlias = !historicalAlias && options.automatic && nameSite.implicitAlias && !prefix.empty();
      if (typingAlias && (prefix.size() == 1 || quotedPrefix || result.replacement.end > cursor)) {
        result.items.clear();
        result.suppressed = true;
        return result;
      }
      const bool memberSite = bool(dorisStructCompletion) || bool(clickHouseTupleCompletion) ||
                              jsonOperatorSite.active || genericStructCompletion;
      if (memberSite) {
        punctuationCompletion = true;
        expect = Expect::FixedKeywords;
      } else if (!historicalAlias) grammar();
      const bool windowList=windowOpening && openColumnList()==windowOpening &&
          (*windowOpening+1==before.size() || isSymbol(before.back(),","));
      if (options.columnListOnly && !rowSourceArgument && !distinctOnOpening() && !sqlServerSerializationList &&
          expect != Expect::JoinColumn && expect != Expect::JoinedUpdateColumn &&
          expect != Expect::WriteColumn && expect != Expect::ReferenceColumn && expect != Expect::ColumnList &&
          !windowList && !punctuationCompletion && pivotSite!=PivotSite::Aggregate &&
          !(expect == Expect::Expression && (expressionSlot || nameSite.expression)) &&
          !(expect == Expect::Relation && nameSite.kind != NameCompletionKind::None))
        return result;
      result.metadataFresh = catalog && catalog->current();
      if (runProviderStage(CompletionStage::PreDispatch)) {
        std::stable_sort(result.items.begin(), result.items.end(), betterCandidate);
        if (result.items.size() > options.maxItems) {
          result.truncated = true;
          result.items.resize(options.maxItems);
        }
        return result;
      }
      const bool exasolLocal = dialectMatches(dialect, DialectCompletionTag::Exasol) && qualifier.size() == 1 && before.size() >= 2 &&
          wordAt(before, before.size() - 2, "LOCAL") && isSymbol(before.back(), ".");
      // A user-variable token is already in its own namespace. Do not
      // spend the completion budget enumerating columns or functions,
      // even if a quoted catalog identifier happens to begin with @.
      const bool sessionVariable = mysql(dialect) && !memberSite && !typingAlias &&
          qualifier.empty() && !prefix.empty() && mySqlSessionVariableSite() &&
          (expect == Expect::Expression || expect == Expect::ScalarVariable || expect == Expect::VariableTarget);
      const auto callOwner = sessionVariable ? std::nullopt : callQualifier();
      const bool ownerSite = !sessionVariable && !callOwner && relationQualifierSite();
      const bool aliasSite = !sessionVariable && !memberSite && !callOwner && !ownerSite && completeExpressionQualifier();
      // No expression lookup here: the probe itself is a declared name,
      // so catalog/fuzzy matches can include the text just typed.
      const bool aliasKeywordsOnly = typingAlias && expect == Expect::Expression;
      aliasExpectedTokens.reset();
      if (aliasKeywordsOnly && result.replacement.begin >= base &&
          result.replacement.end >= result.replacement.begin) {
        const std::size_t localBegin = result.replacement.begin - base;
        const std::size_t localEnd = result.replacement.end - base;
        if (localEnd <= code.size()) {
          std::string stripped = code;
          stripped.erase(localBegin, localEnd - localBegin);
          aliasExpectedTokens = expectedTokensAtCursor(
              dialect, std::move(stripped), localBegin, options.language);
        }
      }
      if (sessionVariable) {
        mySqlSessionVariables();
      } else if (jsonOperatorSite.active) {
        jsonOperatorChoices();
      } else if (genericStructCompletion) {
        columns();
      } else if (dorisStructCompletion) {
        dorisStructChoices();
      } else if (clickHouseTupleCompletion) {
        clickHouseTupleChoices();
      } else if (aliasKeywordsOnly) {
        keywords();
        result.suppressed = result.items.empty();
      } else if (callOwner) callQualifiers(*callOwner);
      else if (aliasSite) variables();
      else if (ownerSite) relationQualifiers();
      else if (exasolLocal) exasolLocalAliases();
      else if (expect == Expect::CursorUpdateColumn || expect == Expect::JoinedUpdateColumn) columns();
      else if (expect == Expect::JoinColumn) joinColumns();
      else if (expect == Expect::WriteColumn || expect == Expect::ReferenceColumn) targetColumns();
      else if (expect == Expect::ColumnList) {
        ColumnBudget budget(*this);
        for (const auto &column:listColumns) {
          if (!assignedColumns.empty() && assignedColumns.count(key(column))) {
            stop();
            continue;
          }
          if (!budget.visit()) break;
          if (!budget.accept(column)) continue;
          const auto comment = listColumnComments.find(column);
          add(column, spelling(column, quotedPrefix), columnListDetail, CompletionKind::Column, 145,
              std::string::npos, 0, result.replacement,
              column, comment == listColumnComments.end() ? std::string_view{} : std::string_view(comment->second));
        }
        using Slot = NameCompletionProbe::ArrayKeySlot;
        if (options.snippets && nameSite.mysqlArraySlot != Slot::None && qualifier.empty() &&
            !quotedPrefix && !parameterPrefix) {
          const auto next = nextCompletionToken();
          if (next == tokens.end() || next->kind == TokenKind::End ||
              (next->kind == TokenKind::Symbol && (next->value == ")" || next->value == "," || next->value == ";"))) {
            const bool lower = options.keywordCase == KeywordCase::Lower ||
                (options.keywordCase == KeywordCase::Preserve && !prefix.empty() && prefix != fold(prefix));
            const bool wrap = nameSite.mysqlArraySlot == Slot::Key;
            std::string body = lower ? "cast(doc as unsigned array)" : "CAST(doc AS UNSIGNED ARRAY)";
            if (wrap) body = "(" + body + ")";
            add("CAST AS UNSIGNED ARRAY", body, "多值索引 · 替换选中的 JSON 表达式",
                CompletionKind::Snippet, 138, wrap ? 6 : 5, 3);
          }
        }
        if (indexExpressionList && !nameSite.tiDbPartialIndexColumn) functions();
      }
      else if (expect == Expect::OutputColumn) outputAliases();
      else if (expect == Expect::CatalogObject) {
        if (nameSite.duckDbDropTableMacro) objects(objectKind, true);
        else objects(objectKind);
      }
      else if (expect == Expect::RoutineObject) {
        objects(CatalogObjectKind::Function);
        objects(CatalogObjectKind::Procedure);
      }
      else if(expect==Expect::Type && !(castTypeSlot && dialectMatches(dialect, DialectCompletionTag::MySql)))objects(CatalogObjectKind::Type);
      else if (expect == Expect::Relation)
        relations();
      else if (expect == Expect::Procedure) {
        functions(Invocation::Procedure);
        if (options.language.extension == SqlExtension::Dameng) functions(Invocation::ExecuteScalar);
      }
      else if (expect == Expect::TriggerFunction)
        functions(Invocation::TriggerFunction);
      else if (expect == Expect::ExecuteModule) {
        if (!followingDot) catalogPrefixes();
        functions(Invocation::Procedure);
        functions(Invocation::ExecuteScalar);
      }
      else if (expect == Expect::CursorName)
        cursorNames(dialectMatches(dialect, DialectCompletionTag::Oracle));
      else if (expect == Expect::VariableTarget || expect == Expect::ScalarVariable) {
        variables();
        if (expect == Expect::ScalarVariable) oracleSequenceValues();
      }
      else if (expect == Expect::Statement) {
        if (routineSite.oracleProcedureName ||
            (options.language.extension == SqlExtension::Dameng && !prefix.empty() && !parameterPrefix && !routineHeader)) {
          functions(Invocation::Procedure);
          if (options.language.extension == SqlExtension::Dameng) functions(Invocation::ExecuteScalar);
        }
        if (routineHeader && (dialectMatches(dialect, DialectCompletionTag::PostgreSql) || dialectMatches(dialect, DialectCompletionTag::Oracle) ||
                              (mysql(dialect) && !prefix.empty() && qualifier.empty())))
          variables();
      } else if (expect != Expect::Type && expect != Expect::CreateObject && expect != Expect::QueryStart && expect != Expect::ObjectDeclaration && expect != Expect::InspectionKeyword && expect != Expect::FixedKeywords &&
                 expect != Expect::SelectContinuation && expect != Expect::PredicateOperator) {
        if (!oracleCollectionIndexSite) {
          if (expect == Expect::Expression && qualifier.empty() && !parameterPrefix && !quotedPrefix)
            runProviderStage(CompletionStage::JoinHints);
          outputAliases();
          columns();
        }
        variables();
        if (!nameSite.oracleReturningColumn) {
          functions();
          sqlServerFunctionPrefixes();
          if (expect == Expect::Expression) oracleSequenceValues();
        }
      }
      const bool showRelation = expect == Expect::Relation && mysql(dialect) &&
                                wordAt(before, 0, "SHOW") && wordAt(before, 1, "CREATE");
      if (!sessionVariable && !memberSite && !aliasKeywordsOnly && !exasolLocal &&
          !callOwner && !ownerSite && !aliasSite && !showRelation) {
        keywords();
        runProviderStage(CompletionStage::DialectPack); runProviderStage(CompletionStage::DialectKeyword);
        snippets();
        runProviderStage(CompletionStage::Snippets);
        runProviderStage(CompletionStage::Fallback);
        if (names.database != initialDatabase) result.statementAbbreviation = false;
      }
      if (expect == Expect::Expression && !sessionVariable && !memberSite &&
          !aliasKeywordsOnly && !ownerSite && !callOwner && !result.items.empty()) {
        std::vector<CompletionVisibleRelation> relSnap;
        relSnap.reserve(visible.size());
        for (const auto &rel : visible)
          relSnap.push_back({rel.alias, rel.table.name, rel.owner, relationPrefix(rel), rel.depth, definition(rel)});
        CompletionContext rankCtx{dialect, {dialect, options.language.extension}, &dialectSpecFor({dialect, options.language.extension}),
            source, cursor, result.replacement, prefix, quotedPrefix, parameterPrefix, routineHeader,
            !caseFrames.empty(), castTypeSlot, aliasKeywordsOnly, options.automatic, options.snippets,
            options.keywordCase, currentSiteKind(), cstContext_ ? cstContext_->clause : CstClauseKind::Unknown,
            &qualifier, &tokens, &before, cstContext_ ? &*cstContext_ : nullptr, &ctes,
            relSnap.empty() ? nullptr : &relSnap, catalog, &names, &options};
        auto &registry = CompletionProviderRegistry::instance();
        const auto expectedHint = registry.inferExpectedType(rankCtx);
        if (expectedHint.hasHint()) registry.rankCandidates(expectedHint, result.items, prefix);
      }
      suggestStatementTerminator();
      std::stable_sort(result.items.begin(), result.items.end(), betterCandidate);
      if (result.items.size() > options.maxItems) {
        result.truncated = true;
        result.items.resize(options.maxItems);
      }
    } catch (const CompilationAborted &) {
      result.items.clear();
      result.diagnostics.push_back(
          {DiagnosticCode::Stopped,
           {},
           "completion cancelled or resource budget exhausted"});
    } catch (const std::exception &e) {
      result.items.clear();
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidQueryShape, {}, e.what()});
    }
    return result;
  }

} // namespace quesail::sql::compiler::completion_detail

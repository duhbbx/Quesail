#pragma once

#include "editor_offsets.hpp"
#include "query_messages.hpp"
#include "quesail/query_trace.hpp"
#include "quesail/sql.hpp"
#include <QRegularExpression>
#include <QTextCursor>

namespace quesail::ui {
// The dispatch trace is clipped for display. Use the unchanged document for
// positioning, never its clipped preview or SQL with interpolated parameters.
inline void linkOracleError(QueryMessages &messages, const QueryMessageSource &source,
                            const QueryStatementTrace &trace, const QString &error) {
    if (!source.document || source.revision != source.document->revision() || source.start < 0 ||
        trace.begin < 0 || trace.end <= trace.begin || trace.end > source.length ||
        trace.end >= source.document->characterCount() - source.start ||
        trace.end - trace.begin > 1024 * 1024) return;

    static const QRegularExpression codePattern(QStringLiteral(R"(\bORA-009\d\d\b)"));
    static const QRegularExpression offsetPattern(
        QStringLiteral(R"((?:\[OCI offset=|error occur at position:\s*)([0-9]+)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto code = codePattern.match(error);
    if (!code.hasMatch()) return;
    const int offset = offsetPattern.match(error).captured(1).toInt();
    if (offset <= 0) return;

    // begin points past leading whitespace, but OCI receives it as well.
    int leading = 0;
    while (leading < trace.sql.size() && trace.sql.at(leading).isSpace()) ++leading;
    if (leading > trace.begin) return;
    const int base = trace.begin - leading;
    QTextCursor cursor(source.document);
    cursor.setPosition(source.start + base);
    cursor.setPosition(source.start + trace.end, QTextCursor::KeepAnchor);
    const auto text = cursor.selectedText().replace(QChar::ParagraphSeparator, '\n');
    if (queryTraceText(text) != trace.sql) return;
    const auto bytes = text.toUtf8();
    if (offset >= bytes.size()) return;
    const std::string_view sqlText(bytes.constData(), size_t(bytes.size()));
    const auto tokens = sql::lex(sqlText, sql::Dialect::Oracle).tokens;
    const auto name = [](sql::Token token) {
        return token.kind == sql::TokenKind::Word || token.kind == sql::TokenKind::Identifier;
    };
    const auto dot = [&](sql::Token token) {
        return token.kind == sql::TokenKind::Symbol && sqlText[token.begin] == '.';
    };
    for (size_t i = 0; i < tokens.size(); ++i) {
        const auto token = tokens[i];
        if (token.begin > size_t(offset)) break;
        // Parameter rewrites can invalidate a position past the display limit.
        if (token.kind == sql::TokenKind::Symbol &&
            (sqlText[token.begin] == ':' || sqlText[token.begin] == '?')) return;
        if (token.end <= size_t(offset)) continue;
        if (!name(token)) return;
        size_t left = i, right = i;
        while (left >= 2 && dot(tokens[left-1]) && name(tokens[left-2])) left -= 2;
        while (right + 2 < tokens.size() && dot(tokens[right+1]) && name(tokens[right+2])) right += 2;
        const auto begin = tokens[left].begin;
        const auto length = tokens[right].end - begin;
        if (length > 1024) return;
        const int from = base + editorLength(sqlText.substr(0, begin));
        const int to = from + editorLength(sqlText.substr(begin, length));
        messages.appendSql(code.captured(), text.mid(from-base, to-from), source, from, to);
        return;
    }
}
} // namespace quesail::ui

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "nosql_syntax_highlighter.hpp"

#include "quesail/search_index.hpp"
#include "quesail/vector_service.hpp"

#include <QRegularExpression>

namespace quesail {
namespace {

using FormatFn = std::function<void(int start, int length, const QColor &color)>;

bool isJsonCommandDatabase(DatabaseKind k) {
    using K = DatabaseKind;
    return isMongoFamily(k) ||
           isEtcd(k) ||
           supportsVectorService(k) ||
           k == K::DynamoDb ||
           k == K::ZooKeeper ||
           k == K::Kafka ||
           k == K::Pulsar ||
           k == K::RocketMq ||
           k == K::RabbitMq ||
           k == K::Nacos ||
           k == K::Apollo ||
           k == K::Consul ||
           (isHttpMetadataService(k) &&
            !usesRemoteSqliteDialect(k) &&
            k != K::InfluxDb &&
            k != K::InfluxDb3 &&
            k != K::VictoriaMetrics &&
            k != K::Salesforce);
}

bool startsWithSqlOrInfluxQl(const QString &lineText) {
    static const QRegularExpression re(
        QStringLiteral(R"re(^\s*(?:SELECT|SHOW|CREATE|DROP|DELETE|EXPLAIN|INSERT|ALTER|GRANT|REVOKE)\b)re"),
        QRegularExpression::CaseInsensitiveOption);
    return re.match(lineText).hasMatch();
}

void highlightJsonLikeLine(const QString &text,
                           int prefix,
                           const ThemeEditorTokens &ed,
                           bool highlightMongoOperators,
                           const FormatFn &apply) {
    static const QRegularExpression punctuation(QStringLiteral(R"re([\{\}\[\]:,])re"));
    for (auto it = punctuation.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.operatorSymbol));
    }
    static const QRegularExpression numbers(QStringLiteral(R"re(-?\b\d+(?:\.\d+)?(?:[eE][+-]?\d+)?\b)re"));
    for (auto it = numbers.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.number));
    }
    static const QRegularExpression literals(QStringLiteral(R"re(\b(?:true|false|null)\b)re"));
    for (auto it = literals.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.identifierSchema));
    }
    static const QRegularExpression strings(QStringLiteral(R"re("(?:[^"\\]|\\.)*")re"));
    for (auto it = strings.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const int start = int(m.capturedStart());
        const int len = int(m.capturedLength());
        const bool isKey = text.mid(m.capturedEnd()).trimmed().startsWith(QLatin1Char(':'));
        if (isKey) {
            const bool mongoOp = highlightMongoOperators && len >= 3 && text.at(start + 1) == QLatin1Char('$');
            apply(prefix + start, len, QColor(mongoOp ? ed.functionName : ed.keyword));
        } else {
            apply(prefix + start, len, QColor(ed.stringLiteral));
        }
    }
}

void highlightCypherLine(const QString &text, int prefix, const ThemeEditorTokens &ed, const FormatFn &apply) {
    static const QRegularExpression numbers(QStringLiteral(R"re(\b\d+(?:\.\d+)?\b)re"));
    for (auto it = numbers.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.number));
    }
    static const QRegularExpression labels(QStringLiteral(R"re(:[A-Za-z_][A-Za-z0-9_]*)re"));
    for (auto it = labels.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.identifierSchema));
    }
    static const QRegularExpression funcs(
        QStringLiteral(R"re(\b(?:count|sum|avg|min|max|collect|coalesce|size|length|nodes|relationships|type|id|labels|keys|properties|toLower|toUpper|trim|substring|replace|split|startsWith|endsWith|abs|round|ceil|floor|rand|timestamp|datetime|date|duration|unwind|head|tail|last|range)\s*(?=\())re"),
        QRegularExpression::CaseInsensitiveOption);
    for (auto it = funcs.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.functionName));
    }
    static const QRegularExpression parts(
        QStringLiteral(R"re((//.*)|('(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*"|`(?:[^`]|``)*`)|(\$[\p{L}\p{N}_]+)|(\b(?:MATCH|OPTIONAL|WHERE|RETURN|UNWIND|WITH|CALL|YIELD|CREATE|MERGE|SET|REMOVE|DETACH|DELETE|ORDER\s+BY|LIMIT|SKIP|FOREACH|CASE|WHEN|THEN|ELSE|END|ASC|DESC|UNION|AS|DISTINCT|SHOW|INDEX|CONSTRAINT|ON|NOT|AND|OR|XOR|IN|IS|NULL|TRUE|FALSE|STARTS|ENDS|CONTAINS|EXISTS|ANY|ALL|NONE|SINGLE)\b))re"),
        QRegularExpression::CaseInsensitiveOption);
    for (auto it = parts.globalMatch(text); it.hasNext();) {
        const auto part = it.next();
        const QString color = part.capturedStart(1) >= 0 ? ed.comment
                            : part.capturedStart(2) >= 0 ? ed.stringLiteral
                            : part.capturedStart(3) >= 0 ? ed.variableName
                                                         : ed.keyword;
        apply(prefix + int(part.capturedStart()), int(part.capturedLength()), QColor(color));
    }
}

void highlightNGqlLine(const QString &text, int prefix, const ThemeEditorTokens &ed, const FormatFn &apply) {
    static const QRegularExpression numbers(QStringLiteral(R"re(\b\d+(?:\.\d+)?\b)re"));
    for (auto it = numbers.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.number));
    }
    static const QRegularExpression pipeOp(QStringLiteral(R"re(\|)re"));
    for (auto it = pipeOp.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.operatorSymbol));
    }
    static const QRegularExpression parts(
        QStringLiteral(R"re((//.*|#.*)|('(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*"|`(?:[^`]|``)*`)|(\$\^|\$\$|\$-|\$[\p{L}\p{N}_]+)|(\b(?:GO|STEPS|FROM|OVER|REVERSELY|BIDIRECT|WHERE|YIELD|FETCH|PROP|LOOKUP|MATCH|OPTIONAL|RETURN|WITH|UNWIND|FIND|SHORTEST|ALL|PATH|PATHS|GET|SUBGRAPH|INSERT|UPSERT|UPDATE|DELETE|VERTEX|VERTICES|EDGE|EDGES|TAG|TAGS|SPACE|SPACES|USE|SHOW|DESCRIBE|DESC|CREATE|DROP|ALTER|ORDER\s+BY|GROUP\s+BY|LIMIT|SKIP|ASC|UNION|INTERSECT|MINUS|AS|DISTINCT|ON|NOT|AND|OR|XOR|IN|IS|NULL|TRUE|FALSE|WHEN|THEN|ELSE|END|SET)\b))re"),
        QRegularExpression::CaseInsensitiveOption);
    for (auto it = parts.globalMatch(text); it.hasNext();) {
        const auto part = it.next();
        const QString color = part.capturedStart(1) >= 0 ? ed.comment
                            : part.capturedStart(2) >= 0 ? ed.stringLiteral
                            : part.capturedStart(3) >= 0 ? ed.variableName
                                                         : ed.keyword;
        apply(prefix + int(part.capturedStart()), int(part.capturedLength()), QColor(color));
    }
}

void highlightPromQlLine(const QString &text, int prefix, const ThemeEditorTokens &ed, const FormatFn &apply) {
    static const QRegularExpression numbers(QStringLiteral(R"re(-?\b\d+(?:\.\d+)?(?:[eE][+-]?\d+)?\b)re"));
    for (auto it = numbers.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.number));
    }
    static const QRegularExpression matchOps(QStringLiteral(R"re(=~|!~|!=|>=|<=|=|>|<)re"));
    for (auto it = matchOps.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.operatorSymbol));
    }
    static const QRegularExpression durations(QStringLiteral(R"re(\[\s*\d+(?:ms|[smhdwy])(?:\d+(?:ms|[smhdwy]))*(?::\d+(?:ms|[smhdwy])?)?\s*\])re"));
    for (auto it = durations.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.variableName));
    }
    static const QRegularExpression funcs(
        QStringLiteral(R"re(\b(?:rate|irate|increase|histogram_quantile|avg_over_time|sum_over_time|max_over_time|min_over_time|count_over_time|stddev_over_time|delta|deriv|changes|resets|absent|absent_over_time|label_replace|label_join|round|ceil|floor|abs|clamp|clamp_min|clamp_max|sort|sort_desc|time|vector|scalar|predict_linear)\b)re"));
    for (auto it = funcs.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.functionName));
    }
    static const QRegularExpression parts(
        QStringLiteral(R"re((#.*)|("(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*')|(\b(?:sum|avg|min|max|count|count_values|stddev|stdvar|topk|bottomk|quantile|by|without|on|ignoring|group_left|group_right|offset|bool|and|or|unless)\b))re"));
    for (auto it = parts.globalMatch(text); it.hasNext();) {
        const auto part = it.next();
        const QString color = part.capturedStart(1) >= 0 ? ed.comment
                            : part.capturedStart(2) >= 0 ? ed.stringLiteral
                                                         : ed.keyword;
        apply(prefix + int(part.capturedStart()), int(part.capturedLength()), QColor(color));
    }
}

void highlightFluxLine(const QString &text, int prefix, const ThemeEditorTokens &ed, const FormatFn &apply) {
    static const QRegularExpression numbers(QStringLiteral(R"re(-?\b\d+(?:\.\d+)?\b)re"));
    for (auto it = numbers.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.number));
    }
    static const QRegularExpression pipeAndArrow(QStringLiteral(R"re(\|>|=>|==|!=|<=|>=)re"));
    for (auto it = pipeAndArrow.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.operatorSymbol));
    }
    static const QRegularExpression durations(QStringLiteral(R"re(-?\b\d+(?:ns|us|ms|[smhdwy])(?:\d+(?:ns|us|ms|[smhdwy]))*\b)re"));
    for (auto it = durations.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        apply(prefix + int(m.capturedStart()), int(m.capturedLength()), QColor(ed.variableName));
    }
    static const QRegularExpression parts(
        QStringLiteral(R"re((//.*)|("(?:[^"\\]|\\.)*")|(\/(?:[^\/\\]|\\.)+\/)|(\b(?:import|option|builtin|from|range|filter|aggregateWindow|window|group|map|reduce|pivot|join|union|sort|limit|yield|keep|drop|rename|duplicate|mean|sum|count|min|max|last|first|fn|return|if|then|else|and|or|not|exists|true|false)\b))re"));
    for (auto it = parts.globalMatch(text); it.hasNext();) {
        const auto part = it.next();
        const QString color = part.capturedStart(1) >= 0 ? ed.comment
                            : part.capturedStart(2) >= 0 ? ed.stringLiteral
                            : part.capturedStart(3) >= 0 ? ed.identifierSchema
                                                         : ed.keyword;
        apply(prefix + int(part.capturedStart()), int(part.capturedLength()), QColor(color));
    }
}

void highlightSearchRestOrJsonLine(const QString &text, int prefix, const ThemeEditorTokens &ed, const FormatFn &apply) {
    static const QRegularExpression requestLine(
        QStringLiteral(R"re(^\s*(GET|POST|PUT|DELETE|HEAD|PATCH)\s+(/[^\s?]*)(?:\?(\S+))?)re"));
    const auto m = requestLine.match(text);
    if (m.hasMatch()) {
        apply(prefix + int(m.capturedStart(1)), int(m.capturedLength(1)), QColor(ed.keyword));
        apply(prefix + int(m.capturedStart(2)), int(m.capturedLength(2)), QColor(ed.identifierSchema));
        if (m.capturedStart(3) >= 0)
            apply(prefix + int(m.capturedStart(3)), int(m.capturedLength(3)), QColor(ed.variableName));
        return;
    }
    highlightJsonLikeLine(text, prefix, ed, false, apply);
}

void highlightRedisLine(const QString &text, int prefix, const ThemeEditorTokens &ed, const FormatFn &apply) {
    int first = 0;
    const int size = int(text.size());
    while (first < size && text.at(first).isSpace())
        ++first;
    if (first >= size)
        return;
    if (text.at(first) == QLatin1Char('#')) {
        apply(prefix + first, size - first, QColor(ed.comment));
        return;
    }
    int end = first;
    while (end < size && !text.at(end).isSpace())
        ++end;
    apply(prefix + first, end - first, QColor(ed.keyword));
    const QString args = text.mid(end);
    static const QRegularExpression argParts(
        QStringLiteral(R"re(("(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*')|(-?\b\d+(?:\.\d+)?\b))re"));
    for (auto it = argParts.globalMatch(args); it.hasNext();) {
        const auto m = it.next();
        const QString color = m.capturedStart(1) >= 0 ? ed.stringLiteral : ed.number;
        apply(prefix + end + int(m.capturedStart()), int(m.capturedLength()), QColor(color));
    }
}

} // namespace

NonSqlHighlightLanguage nonSqlHighlightLanguage(DatabaseKind kind, const QString &lineText) {
    if (kind == DatabaseKind::Neo4j)
        return NonSqlHighlightLanguage::Cypher;
    if (kind == DatabaseKind::NebulaGraph)
        return NonSqlHighlightLanguage::NGql;
    if (kind == DatabaseKind::VictoriaMetrics)
        return NonSqlHighlightLanguage::PromQl;
    if (kind == DatabaseKind::InfluxDb)
        return startsWithSqlOrInfluxQl(lineText) ? NonSqlHighlightLanguage::None : NonSqlHighlightLanguage::Flux;
    if (supportsSearchIndexManagement(kind))
        return NonSqlHighlightLanguage::SearchRestJson;
    if (isJsonCommandDatabase(kind))
        return NonSqlHighlightLanguage::JsonCommand;
    if (isRedisFamily(kind))
        return NonSqlHighlightLanguage::Redis;
    return NonSqlHighlightLanguage::None;
}

bool highlightNonSqlBlock(DatabaseKind kind,
                          const QString &text,
                          int prefix,
                          const ThemeEditorTokens &ed,
                          const FormatFn &applyFormat) {
    const auto lang = nonSqlHighlightLanguage(kind, text);
    switch (lang) {
    case NonSqlHighlightLanguage::None:
        return false;
    case NonSqlHighlightLanguage::Cypher:
        highlightCypherLine(text, prefix, ed, applyFormat);
        return true;
    case NonSqlHighlightLanguage::NGql:
        highlightNGqlLine(text, prefix, ed, applyFormat);
        return true;
    case NonSqlHighlightLanguage::PromQl:
        highlightPromQlLine(text, prefix, ed, applyFormat);
        return true;
    case NonSqlHighlightLanguage::Flux:
        highlightFluxLine(text, prefix, ed, applyFormat);
        return true;
    case NonSqlHighlightLanguage::SearchRestJson:
        highlightSearchRestOrJsonLine(text, prefix, ed, applyFormat);
        return true;
    case NonSqlHighlightLanguage::JsonCommand:
        highlightJsonLikeLine(text, prefix, ed, isMongoFamily(kind), applyFormat);
        return true;
    case NonSqlHighlightLanguage::Redis:
        highlightRedisLine(text, prefix, ed, applyFormat);
        return true;
    }
    return false;
}

} // namespace quesail

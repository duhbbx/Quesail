// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/debug_why_not.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"
#include <QHash>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace quesail {
namespace {
constexpr int kMaxPredicates = 12;
constexpr int kMaxCountCap = 100001;
constexpr int kMaxSliceLines = 2000;

struct LexTok {
    sql::TokenKind kind;
    int begin = 0;
    int end = 0;
    int line = 1;
    QString raw;
    QString upper;
};

sql::Dialect lexDialectFor(DatabaseKind kind) {
    if (isMySqlFamily(kind))
        return sql::Dialect::MySQL;
    if (usesPostgresCompatibleSql(kind))
        return sql::Dialect::PostgreSQL;
    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::OceanBaseOracle)
        return sql::Dialect::Oracle;
    if (kind == DatabaseKind::SQLServer)
        return sql::Dialect::SQLServer;
    return sql::Dialect::MySQL;
}

QVector<LexTok> lexWithLines(const QString &sql, DatabaseKind driver) {
    const QByteArray bytes = sql.toUtf8();
    const std::string src(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    const auto lexed = sql::lex(src, lexDialectFor(driver));
    QVector<LexTok> out;
    out.reserve(int(lexed.tokens.size()));
    int line = 1;
    std::size_t prevEnd = 0;
    for (const auto &t : lexed.tokens) {
        if (t.begin > prevEnd) {
            line += int(std::count(
                src.begin() + static_cast<std::ptrdiff_t>(prevEnd),
                src.begin() + static_cast<std::ptrdiff_t>(t.begin), '\n'));
        }
        prevEnd = t.end;
        const QString raw = QString::fromUtf8(
            bytes.constData() + static_cast<int>(t.begin),
            static_cast<int>(t.end - t.begin));
        out.push_back({t.kind, int(t.begin), int(t.end), line, raw, raw.toUpper()});
    }
    return out;
}

QString unquoteIdent(const QString &raw) {
    if (raw.size() >= 2) {
        const QChar f = raw.front(), l = raw.back();
        if ((f == QLatin1Char('`') && l == QLatin1Char('`')) ||
            (f == QLatin1Char('"') && l == QLatin1Char('"'))) {
            QString inner = raw.mid(1, int(raw.size()) - 2);
            inner.replace(QString(2, f), QString(f));
            return inner;
        }
    }
    return raw;
}

bool isIdentToken(const LexTok &t) {
    return t.kind == sql::TokenKind::Word || t.kind == sql::TokenKind::Identifier;
}

QString variableLiteral(const DebugVariable &v) {
    if (v.isNull)
        return QStringLiteral("NULL");
    const QString upperType = v.type.toUpper();
    const bool numericType =
        upperType.contains(QLatin1String("INT")) ||
        upperType.contains(QLatin1String("DECIMAL")) ||
        upperType.contains(QLatin1String("NUMERIC")) ||
        upperType.contains(QLatin1String("FLOAT")) ||
        upperType.contains(QLatin1String("DOUBLE")) ||
        upperType.contains(QLatin1String("REAL")) ||
        upperType.contains(QLatin1String("NUMBER"));
    const QString trimmed = v.value.trimmed();
    if (numericType) {
        bool ok = false;
        const double num = trimmed.toDouble(&ok);
        if (ok && std::isfinite(num))
            return trimmed;
    }
    QString escaped = v.value.left(4096);
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString wrappedCountSql(DatabaseKind kind, const QString &fromClause,
                        const QString &whereClause) {
    const QString cap = QString::number(kMaxCountCap);
    const QString body = whereClause.isEmpty()
                             ? QStringLiteral("FROM ") + fromClause
                             : QStringLiteral("FROM ") + fromClause +
                                   QStringLiteral(" WHERE ") + whereClause;
    if (kind == DatabaseKind::SQLServer) {
        return QStringLiteral("SELECT COUNT(*) FROM (SELECT TOP ") + cap +
               QStringLiteral(" 1 AS _c ") + body + QStringLiteral(") _q_wn");
    }
    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::OceanBaseOracle) {
        return QStringLiteral("SELECT COUNT(*) FROM (SELECT 1 AS _c ") + body +
               QStringLiteral(" FETCH FIRST ") + cap +
               QStringLiteral(" ROWS ONLY) _q_wn");
    }
    return QStringLiteral("SELECT COUNT(*) FROM (SELECT 1 AS _c ") + body +
           QStringLiteral(" LIMIT ") + cap + QStringLiteral(") _q_wn");
}

bool isClauseEndAfterWhere(const QString &upper) {
    static const QSet<QString> stops = {
        QStringLiteral("GROUP"), QStringLiteral("HAVING"),
        QStringLiteral("ORDER"), QStringLiteral("LIMIT"),
        QStringLiteral("OFFSET"), QStringLiteral("FETCH"),
        QStringLiteral("FOR"), QStringLiteral("UNION"),
        QStringLiteral("INTERSECT"), QStringLiteral("EXCEPT"),
        QStringLiteral("INTO"), QStringLiteral("RETURNING")};
    return stops.contains(upper);
}

QString stripSelectIntoClause(const QString &stmt, DatabaseKind driver) {
    const auto toks = lexWithLines(stmt, driver);
    const QByteArray bytes = stmt.toUtf8();
    int depth = 0;
    int intoBegin = -1;
    int fromBegin = -1;
    for (const auto &t : toks) {
        if (t.kind == sql::TokenKind::Comment)
            continue;
        if (t.raw == QLatin1String("(")) {
            ++depth;
            continue;
        }
        if (t.raw == QLatin1String(")")) {
            depth = qMax(0, depth - 1);
            continue;
        }
        if (depth != 0)
            continue;
        if (t.kind == sql::TokenKind::Word && t.upper == QLatin1String("INTO") &&
            intoBegin < 0 && fromBegin < 0) {
            intoBegin = t.begin;
        } else if (t.kind == sql::TokenKind::Word &&
                   t.upper == QLatin1String("FROM") && intoBegin >= 0) {
            fromBegin = t.begin;
            break;
        }
    }
    if (intoBegin >= 0 && fromBegin > intoBegin) {
        return QString::fromUtf8(bytes.left(intoBegin) + " " + bytes.mid(fromBegin)).trimmed();
    }
    return stmt.trimmed();
}

bool isDmlStarter(const QString &upper) {
    return upper == QLatin1String("SELECT") || upper == QLatin1String("WITH") ||
           upper == QLatin1String("UPDATE") || upper == QLatin1String("DELETE");
}
} // namespace

QString extractDebugStatementAtLine(const QString &routineSql, int targetLine,
                                    DatabaseKind driver) {
    if (routineSql.isEmpty() || targetLine <= 0)
        return {};
    const QByteArray bytes = routineSql.toUtf8();
    const auto toks = lexWithLines(routineSql, driver);
    QVector<LexTok> code;
    for (const auto &t : toks) {
        if (t.kind != sql::TokenKind::Comment)
            code.push_back(t);
    }
    if (code.isEmpty())
        return {};

    // Split into rough statement ranges by top-level ';' and routine block markers.
    QVector<QPair<int, int>> ranges;
    int startIdx = 0;
    int depth = 0;
    for (int i = 0; i < int(code.size()); ++i) {
        const auto &t = code.at(i);
        if (t.raw == QLatin1String("(")) {
            ++depth;
            continue;
        }
        if (t.raw == QLatin1String(")")) {
            depth = qMax(0, depth - 1);
            continue;
        }
        if (depth != 0)
            continue;
        const bool boundary =
            t.raw == QLatin1String(";") ||
            (t.kind == sql::TokenKind::Word &&
             (t.upper == QLatin1String("BEGIN") || t.upper == QLatin1String("THEN") ||
              t.upper == QLatin1String("ELSE") || t.upper == QLatin1String("LOOP")));
        if (boundary) {
            if (i > startIdx)
                ranges.push_back({startIdx, i - 1});
            startIdx = i + 1;
        }
    }
    if (startIdx < int(code.size()))
        ranges.push_back({startIdx, int(code.size()) - 1});

    for (const auto &r : ranges) {
        const int firstLine = code.at(r.first).line;
        const int lastLine = code.at(r.second).line;
        if (targetLine < firstLine || targetLine > lastLine)
            continue;
        // Advance past labels or control keywords if any.
        int b = r.first;
        while (b <= r.second && !isDmlStarter(code.at(b).upper))
            ++b;
        if (b > r.second)
            continue;
        const int byteBegin = code.at(b).begin;
        const int byteEnd = code.at(r.second).end;
        const QString stmt =
            QString::fromUtf8(bytes.constData() + byteBegin, byteEnd - byteBegin)
                .trimmed();
        return stripSelectIntoClause(stmt, driver);
    }
    return {};
}

QString substituteDebugVariablesInSql(const QString &sql,
                                      const QVector<DebugVariable> &variables,
                                      DatabaseKind driver) {
    if (sql.isEmpty() || variables.isEmpty())
        return sql;
    QHash<QString, DebugVariable> map;
    for (const auto &v : variables) {
        if (!v.name.isEmpty())
            map.insert(v.name.toCaseFolded(), v);
    }
    if (map.isEmpty())
        return sql;

    const QByteArray bytes = sql.toUtf8();
    const auto toks = lexWithLines(sql, driver);
    QByteArray out = bytes;
    for (int i = int(toks.size()) - 1; i >= 0; --i) {
        const auto &t = toks.at(i);
        if (t.kind != sql::TokenKind::Word)
            continue;
        // Skip qualified column names after '.'.
        if (i > 0 && toks.at(i - 1).raw == QLatin1String("."))
            continue;
        const auto it = map.constFind(t.raw.toCaseFolded());
        if (it == map.cend())
            continue;
        const QByteArray replacement = variableLiteral(*it).toUtf8();
        out.replace(t.begin, t.end - t.begin, replacement);
    }
    return QString::fromUtf8(out);
}

QVector<QString> splitTopLevelAndPredicates(const QString &whereClause,
                                            DatabaseKind driver) {
    QVector<QString> parts;
    const QString trimmed = whereClause.trimmed();
    if (trimmed.isEmpty())
        return parts;
    const QByteArray bytes = trimmed.toUtf8();
    const auto toks = lexWithLines(trimmed, driver);
    int depth = 0;
    bool inBetween = false;
    int segBegin = 0;
    for (const auto &t : toks) {
        if (t.kind == sql::TokenKind::Comment)
            continue;
        if (t.raw == QLatin1String("(")) {
            ++depth;
            continue;
        }
        if (t.raw == QLatin1String(")")) {
            depth = qMax(0, depth - 1);
            continue;
        }
        if (depth != 0 || t.kind != sql::TokenKind::Word)
            continue;
        if (t.upper == QLatin1String("BETWEEN")) {
            inBetween = true;
            continue;
        }
        if (t.upper == QLatin1String("AND")) {
            if (inBetween) {
                inBetween = false;
                continue;
            }
            const QString seg =
                QString::fromUtf8(bytes.constData() + segBegin, t.begin - segBegin)
                    .trimmed();
            if (!seg.isEmpty())
                parts.push_back(seg);
            segBegin = t.end;
        }
    }
    const QString tail = QString::fromUtf8(bytes.mid(segBegin)).trimmed();
    if (!tail.isEmpty())
        parts.push_back(tail);
    return parts;
}

WhyNotReport diagnoseWhyNot(Database &db, const ConnectionProfile &profile,
                            const QString &defaultSchema,
                            const QString &statementSql,
                            const QVector<DebugVariable> &variables,
                            const Cancellation &cancel) {
    Q_UNUSED(defaultSchema);
    WhyNotReport report;
    report.sourceStatement = stripSelectIntoClause(statementSql, profile.driver);
    if (report.sourceStatement.isEmpty()) {
        report.error = quesail::trText(QStringLiteral("未识别到可分析的 SELECT / UPDATE / DELETE 语句。"));
        return report;
    }

    const QByteArray bytes = report.sourceStatement.toUtf8();
    const auto toks = lexWithLines(report.sourceStatement, profile.driver);
    QVector<LexTok> code;
    for (const auto &t : toks) {
        if (t.kind != sql::TokenKind::Comment)
            code.push_back(t);
    }
    if (code.isEmpty()) {
        report.error = quesail::trText(QStringLiteral("语句为空。"));
        return report;
    }

    const QString head = code.front().upper;
    if (!isDmlStarter(head)) {
        report.error = quesail::trText(QStringLiteral("仅支持分析 SELECT / WITH / UPDATE / DELETE 语句的 WHERE 漏斗。"));
        return report;
    }

    int depth = 0;
    int fromStart = -1, fromEnd = -1;
    int whereStart = -1, whereEnd = -1;
    for (int i = 0; i < int(code.size()); ++i) {
        const auto &t = code.at(i);
        if (t.raw == QLatin1String("(")) {
            ++depth;
            continue;
        }
        if (t.raw == QLatin1String(")")) {
            depth = qMax(0, depth - 1);
            continue;
        }
        if (depth != 0)
            continue;
        if (head == QLatin1String("UPDATE")) {
            if (i == 0) {
                fromStart = (i + 1 < int(code.size())) ? code.at(i + 1).begin : -1;
            } else if (t.upper == QLatin1String("SET") && fromEnd < 0) {
                fromEnd = t.begin;
            } else if (t.upper == QLatin1String("WHERE") && whereStart < 0) {
                whereStart = (i + 1 < int(code.size())) ? code.at(i + 1).begin : -1;
            } else if (whereStart >= 0 && isClauseEndAfterWhere(t.upper) && whereEnd < 0) {
                whereEnd = t.begin;
            }
        } else {
            if (t.upper == QLatin1String("FROM") && fromStart < 0) {
                fromStart = (i + 1 < int(code.size())) ? code.at(i + 1).begin : -1;
            } else if (fromStart >= 0 && fromEnd < 0 && t.upper == QLatin1String("WHERE")) {
                fromEnd = t.begin;
                whereStart = (i + 1 < int(code.size())) ? code.at(i + 1).begin : -1;
            } else if (fromStart >= 0 && fromEnd < 0 && isClauseEndAfterWhere(t.upper)) {
                fromEnd = t.begin;
            } else if (whereStart >= 0 && whereEnd < 0 &&
                       (isClauseEndAfterWhere(t.upper) || t.raw == QLatin1String(";"))) {
                whereEnd = t.begin;
            }
        }
    }

    if (fromStart < 0) {
        report.error = quesail::trText(QStringLiteral("未能提取语句中的 FROM / 目标表子句。"));
        return report;
    }
    const int endBytes = int(bytes.size());
    report.fromClause =
        QString::fromUtf8(bytes.constData() + fromStart,
                          (fromEnd > fromStart ? fromEnd : endBytes) - fromStart)
            .trimmed();
    const QString whereClause =
        whereStart >= 0
            ? QString::fromUtf8(
                  bytes.constData() + whereStart,
                  (whereEnd > whereStart ? whereEnd : endBytes) - whereStart)
                  .trimmed()
            : QString{};

    const QString subFrom =
        substituteDebugVariablesInSql(report.fromClause, variables, profile.driver);
    const auto rawPreds = splitTopLevelAndPredicates(whereClause, profile.driver);

    auto runCount = [&](const QString &sql) -> QPair<qint64, QString> {
        try {
            const auto res =
                db.execute(sql, QueryLimits{1, 4096, 1024}, cancel);
            if (res.cancelled)
                return {-1, quesail::trText(QStringLiteral("已取消"))};
            if (!res.error.isEmpty())
                return {-1, res.error};
            if (res.rows.isEmpty() || res.rows.front().isEmpty())
                return {0, {}};
            return {res.rows.front().front().toLongLong(), {}};
        } catch (const std::exception &e) {
            return {-1, QString::fromUtf8(e.what())};
        }
    };

    // Step 0: base FROM / JOIN row count.
    WhyNotStep base;
    base.predicate = quesail::trText(QStringLiteral("基础表 / JOIN（%1）"))
                         .arg(subFrom.left(80));
    base.substitutedSql = wrappedCountSql(profile.driver, subFrom, {});
    const auto baseRes = runCount(base.substitutedSql);
    base.remainingRows = baseRes.first;
    base.error = baseRes.second;
    if (base.remainingRows == 0 && base.error.isEmpty())
        base.isCulprit = true;
    report.steps.push_back(base);

    qint64 prevRows = base.remainingRows;
    QStringList cumulative;
    int culpritIdx = base.isCulprit ? 0 : -1;
    int maxDropIdx = -1;
    qint64 maxDrop = 0;

    const int predCount = qMin(int(rawPreds.size()), kMaxPredicates);
    for (int i = 0; i < predCount; ++i) {
        if (cancel->load())
            break;
        const QString subPred =
            substituteDebugVariablesInSql(rawPreds.at(i), variables, profile.driver);
        cumulative.push_back(QLatin1Char('(') + subPred + QLatin1Char(')'));
        WhyNotStep step;
        step.predicate = subPred;
        step.substitutedSql = wrappedCountSql(
            profile.driver, subFrom, cumulative.join(QStringLiteral(" AND ")));
        const auto res = runCount(step.substitutedSql);
        step.remainingRows = res.first;
        step.error = res.second;
        if (prevRows >= 0 && step.remainingRows >= 0) {
            step.droppedRows = qMax<qint64>(0, prevRows - step.remainingRows);
            if (step.droppedRows > maxDrop) {
                maxDrop = step.droppedRows;
                maxDropIdx = i + 1;
            }
            if (culpritIdx < 0 && prevRows > 0 && step.remainingRows == 0) {
                culpritIdx = i + 1;
                step.isCulprit = true;
            }
        }
        prevRows = step.remainingRows;
        report.steps.push_back(std::move(step));
    }

    if (culpritIdx < 0 && maxDropIdx >= 0 && prevRows > 0)
        report.steps[maxDropIdx].isCulprit = true;

    if (base.remainingRows == 0) {
        report.summary = quesail::trText(QStringLiteral("基础表或 JOIN 后即为空（0 行），请检查表数据或连接键。"));
    } else if (culpritIdx > 0) {
        report.summary = quesail::trText(QStringLiteral("定位到过滤归零条件：%1"))
                             .arg(report.steps.at(culpritIdx).predicate);
    } else if (prevRows >= 0) {
        report.summary = quesail::trText(QStringLiteral("漏斗分析完成，最终剩余 %1 行%2"))
                             .arg(prevRows)
                             .arg(prevRows >= kMaxCountCap
                                      ? quesail::trText(QStringLiteral("（已达统计上限）"))
                                      : QString{});
    } else {
        report.summary = quesail::trText(QStringLiteral("漏斗分析部分步骤失败，请查看表格中的错误详情。"));
    }
    return report;
}

DynamicSliceResult computeDynamicVariableSlice(
    const QString &routineSql, DatabaseKind driver, const QString &variableName,
    const QVector<DebugSnapshot> &timelineSteps) {
    DynamicSliceResult out;
    out.variableName = variableName;
    if (routineSql.isEmpty() || variableName.trimmed().isEmpty())
        return out;
    const QString key = variableName.trimmed().toCaseFolded();

    QSet<int> executedLines;
    for (int idx = 0; idx < int(timelineSteps.size()); ++idx) {
        const auto &step = timelineSteps.at(idx);
        if (step.line > 0)
            executedLines.insert(step.line);
        for (const auto &v : step.variables) {
            if (v.name.toCaseFolded() == key && v.changed) {
                out.changedSteps.push_back(idx);
                if (step.line > 0)
                    out.writeLines.insert(step.line);
            }
        }
    }

    const QStringList lines = routineSql.split(QLatin1Char('\n'));
    const int limit = qMin(int(lines.size()), kMaxSliceLines);
    for (int ln = 1; ln <= limit; ++ln) {
        const auto toks = lexWithLines(lines.at(ln - 1), driver);
        QVector<LexTok> code;
        for (const auto &t : toks) {
            if (t.kind != sql::TokenKind::Comment)
                code.push_back(t);
        }
        bool refsVar = false;
        bool writesVar = false;
        for (int i = 0; i < int(code.size()); ++i) {
            const auto &t = code.at(i);
            if (!isIdentToken(t))
                continue;
            if (unquoteIdent(t.raw).toCaseFolded() != key)
                continue;
            refsVar = true;
            // Detect assignment patterns: SET v =, v :=, DECLARE v ..., INTO ... v
            if (i > 0 && (code.at(i - 1).upper == QLatin1String("SET") ||
                          code.at(i - 1).upper == QLatin1String("DECLARE"))) {
                writesVar = true;
            } else if (i + 1 < int(code.size()) &&
                       (code.at(i + 1).raw == QLatin1String(":=") ||
                        (code.at(i + 1).raw == QLatin1String("=") &&
                         !code.isEmpty() && code.front().upper == QLatin1String("SET")))) {
                writesVar = true;
            } else {
                for (int k = 0; k < i; ++k) {
                    if (code.at(k).upper == QLatin1String("INTO")) {
                        writesVar = true;
                        break;
                    }
                    if (code.at(k).upper == QLatin1String("FROM") ||
                        code.at(k).upper == QLatin1String("WHERE")) {
                        break;
                    }
                }
            }
        }
        if (!refsVar)
            continue;
        if (!executedLines.isEmpty() && !executedLines.contains(ln) &&
            !out.writeLines.contains(ln)) {
            continue;
        }
        if (writesVar || out.writeLines.contains(ln)) {
            out.writeLines.insert(ln);
        } else {
            out.readLines.insert(ln);
        }
    }
    return out;
}

QString formatDebugLogpoint(const QString &templateText,
                            const QVector<DebugVariable> &variables) {
    QHash<QString, QString> lookup;
    for (const auto &v : variables) {
        lookup.insert(v.name.toCaseFolded(),
                      v.isNull ? QStringLiteral("NULL") : v.value.left(256));
    }
    static const QRegularExpression placeholder(
        QStringLiteral("\\{([A-Za-z0-9_@$#.]+)\\}"));
    QString out;
    out.reserve(templateText.size());
    int pos = 0;
    auto it = placeholder.globalMatch(templateText);
    while (it.hasNext()) {
        const auto m = it.next();
        out += templateText.mid(pos, m.capturedStart() - pos);
        const auto found = lookup.constFind(m.captured(1).toCaseFolded());
        out += (found != lookup.cend()) ? found.value() : m.captured(0);
        pos = m.capturedEnd();
    }
    out += templateText.mid(pos);
    return out;
}

QString formatDebugLogpointLine(int line, const QString &templateText,
                                const QVector<DebugVariable> &variables) {
    return quesail::trText(QStringLiteral("[日志断点 行 %1] %2"))
        .arg(line)
        .arg(formatDebugLogpoint(templateText, variables));
}

} // namespace quesail

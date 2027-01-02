// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/debug_input_suggester.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"
#include <QHash>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace quesail {
namespace {
constexpr int kMaxPresets = 24;
constexpr int kMaxTableRefs = 16;
constexpr int kMaxSampleQueries = 8;

struct LexTok {
    sql::TokenKind kind;
    QString raw;
    QString upper;
    int line = 1;
};

sql::Dialect lexDialectFor(DatabaseKind kind) {
    if (isMySqlFamily(kind))
        return sql::Dialect::MySQL;
    if (usesPostgresCompatibleSql(kind) || usesGaussCatalog(kind))
        return sql::Dialect::PostgreSQL;
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng ||
        kind == DatabaseKind::YashanDb || kind == DatabaseKind::Oscar)
        return sql::Dialect::Oracle;
    if (kind == DatabaseKind::SQLServer)
        return sql::Dialect::SQLServer;
    return sql::Dialect::MySQL;
}

QString unquoteIdent(const QString &raw) {
    if (raw.size() >= 2) {
        const QChar first = raw.front();
        const QChar last = raw.back();
        if ((first == QLatin1Char('`') && last == QLatin1Char('`')) ||
            (first == QLatin1Char('"') && last == QLatin1Char('"'))) {
            QString inner = raw.mid(1, int(raw.size()) - 2);
            inner.replace(QString(2, first), QString(first));
            return inner;
        }
        if (first == QLatin1Char('[') && last == QLatin1Char(']')) {
            QString inner = raw.mid(1, int(raw.size()) - 2);
            inner.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return inner;
        }
    }
    return raw;
}

QString unquoteString(const QString &raw) {
    if (raw.size() >= 2 && raw.front() == QLatin1Char('\'') &&
        raw.back() == QLatin1Char('\'')) {
        QString inner = raw.mid(1, int(raw.size()) - 2);
        inner.replace(QStringLiteral("''"), QStringLiteral("'"));
        return inner;
    }
    return raw;
}

bool isIdentToken(const LexTok &t) {
    return t.kind == sql::TokenKind::Word ||
           t.kind == sql::TokenKind::Identifier;
}

bool parseNumber(const QString &raw, double *out, bool *isInt) {
    bool okInt = false;
    const qlonglong iv = raw.toLongLong(&okInt);
    if (okInt) {
        if (out)
            *out = double(iv);
        if (isInt)
            *isInt = true;
        return true;
    }
    bool okDouble = false;
    const double dv = raw.toDouble(&okDouble);
    if (okDouble && std::isfinite(dv)) {
        if (out)
            *out = dv;
        if (isInt)
            *isInt = false;
        return true;
    }
    return false;
}

QString formatNumber(double val, bool isInt) {
    if (isInt)
        return QString::number(static_cast<qlonglong>(std::llround(val)));
    return QString::number(val, 'g', 12);
}

bool isComparisonOp(const QString &op) {
    return op == QLatin1String(">=") || op == QLatin1String(">") ||
           op == QLatin1String("<=") || op == QLatin1String("<") ||
           op == QLatin1String("=") || op == QLatin1String("<>") ||
           op == QLatin1String("!=");
}

QString flipComparison(const QString &op) {
    if (op == QLatin1String(">="))
        return QStringLiteral("<=");
    if (op == QLatin1String(">"))
        return QStringLiteral("<");
    if (op == QLatin1String("<="))
        return QStringLiteral(">=");
    if (op == QLatin1String("<"))
        return QStringLiteral(">");
    return op;
}

bool isClauseStopKeyword(const QString &upper) {
    static const QSet<QString> stops = {
        QStringLiteral("WHERE"),  QStringLiteral("JOIN"),   QStringLiteral("INNER"),
        QStringLiteral("LEFT"),   QStringLiteral("RIGHT"),  QStringLiteral("FULL"),
        QStringLiteral("CROSS"),  QStringLiteral("ON"),     QStringLiteral("SET"),
        QStringLiteral("GROUP"),  QStringLiteral("ORDER"),  QStringLiteral("HAVING"),
        QStringLiteral("LIMIT"),  QStringLiteral("UNION"),  QStringLiteral("INTO"),
        QStringLiteral("VALUES"), QStringLiteral("END"),    QStringLiteral("THEN"),
        QStringLiteral("WHEN"),   QStringLiteral("ELSE"),   QStringLiteral("AS"),
        QStringLiteral("USING"),  QStringLiteral("NATURAL")};
    return stops.contains(upper);
}

QString presetSignature(const QMap<QString, QVariant> &values) {
    QStringList parts;
    for (auto it = values.constBegin(); it != values.constEnd(); ++it) {
        parts << it.key().toCaseFolded() + QLatin1Char('=') +
                     (it.value().isNull() || !it.value().isValid()
                          ? QStringLiteral("\0NULL")
                          : it.value().toString());
    }
    return parts.join(QLatin1Char('\x1f'));
}

QString sampleQuerySql(const ConnectionProfile &profile, const QString &schema,
                       const QString &table, const QString &column, int limit) {
    const DatabaseKind kind = profile.driver;
    const QString col = quoteIdentifier(column, kind);
    const QString tbl = schema.isEmpty()
                            ? quoteIdentifier(table, kind)
                            : quoteIdentifier(schema, kind) + QLatin1Char('.') +
                                  quoteIdentifier(table, kind);
    const QString n = QString::number(qBound(1, limit, 20));
    if (kind == DatabaseKind::SQLServer) {
        return QStringLiteral("SELECT DISTINCT TOP ") + n + QLatin1Char(' ') +
               col + QStringLiteral(" FROM ") + tbl +
               QStringLiteral(" WHERE ") + col + QStringLiteral(" IS NOT NULL");
    }
    if (usesOracleSql(kind) || kind == DatabaseKind::YashanDb) {
        return QStringLiteral("SELECT DISTINCT ") + col +
               QStringLiteral(" FROM ") + tbl + QStringLiteral(" WHERE ") +
               col + QStringLiteral(" IS NOT NULL FETCH FIRST ") + n +
               QStringLiteral(" ROWS ONLY");
    }
    return QStringLiteral("SELECT DISTINCT ") + col + QStringLiteral(" FROM ") +
           tbl + QStringLiteral(" WHERE ") + col +
           QStringLiteral(" IS NOT NULL LIMIT ") + n;
}
} // namespace

DebugInputSuggestions analyzeRoutineDebugInputs(
    const SourceDefinition &definition, DatabaseKind driver) {
    DebugInputSuggestions out;
    QStringList paramOrder;
    QHash<QString, QString> paramCanonical;
    for (const auto &p : definition.parameters) {
        const QString mode =
            p.detail.section(QLatin1Char(' '), 0, 0).toUpper();
        if (p.name == QLatin1String("RETURN") ||
            p.detail.startsWith(QLatin1String("RETURN ")) ||
            mode == QLatin1String("OUT")) {
            continue;
        }
        const QString key = p.name.toCaseFolded();
        if (!paramCanonical.contains(key)) {
            paramCanonical.insert(key, p.name);
            paramOrder << p.name;
        }
    }
    if (paramOrder.isEmpty() || definition.sql.isEmpty())
        return out;

    const auto bytes = definition.sql.toUtf8();
    const std::string src(bytes.constData(), static_cast<std::size_t>(bytes.size()));
    const auto lexed = sql::lex(src, lexDialectFor(driver));
    QVector<LexTok> toks;
    toks.reserve(int(lexed.tokens.size()));
    int curLine = 1;
    std::size_t lastEnd = 0;
    for (const auto &t : lexed.tokens) {
        if (t.begin > lastEnd) {
            curLine += int(std::count(src.begin() + static_cast<std::ptrdiff_t>(lastEnd),
                                      src.begin() + static_cast<std::ptrdiff_t>(t.begin),
                                      '\n'));
        }
        lastEnd = t.end;
        if (t.kind == sql::TokenKind::Comment)
            continue;
        const QString raw =
            QString::fromUtf8(bytes.constData() + static_cast<int>(t.begin),
                              static_cast<int>(t.end - t.begin));
        toks.push_back({t.kind, raw, raw.toUpper(), curLine});
    }

    // Extract FROM / JOIN table and alias bindings.
    struct TableBinding {
        QString schema;
        QString table;
    };
    QHash<QString, TableBinding> aliasMap;
    QVector<TableBinding> allTables;
    for (int i = 0; i < int(toks.size()); ++i) {
        if (toks.at(i).kind != sql::TokenKind::Word)
            continue;
        if (toks.at(i).upper != QLatin1String("FROM") &&
            toks.at(i).upper != QLatin1String("JOIN")) {
            continue;
        }
        int j = i + 1;
        if (j >= int(toks.size()) || !isIdentToken(toks.at(j)))
            continue;
        QString first = unquoteIdent(toks.at(j).raw);
        QString schema, table;
        if (j + 2 < int(toks.size()) &&
            toks.at(j + 1).raw == QLatin1String(".") &&
            isIdentToken(toks.at(j + 2))) {
            schema = first;
            table = unquoteIdent(toks.at(j + 2).raw);
            j += 3;
        } else {
            table = first;
            j += 1;
        }
        TableBinding binding{schema, table};
        allTables.push_back(binding);
        aliasMap.insert(table.toCaseFolded(), binding);
        if (j < int(toks.size()) && toks.at(j).upper == QLatin1String("AS"))
            ++j;
        if (j < int(toks.size()) && isIdentToken(toks.at(j)) &&
            !isClauseStopKeyword(toks.at(j).upper)) {
            aliasMap.insert(unquoteIdent(toks.at(j).raw).toCaseFolded(),
                            binding);
        }
    }

    QSet<QString> seenPresets;
    QSet<QString> seenRefs;
    QHash<QString, QPair<double, bool>> minGreaterThreshold;

    auto addPreset = [&](const QString &label, const QString &reason,
                         const QString &paramName, const QVariant &val,
                         int lineNo) {
        if (int(out.presets.size()) >= kMaxPresets)
            return;
        QMap<QString, QVariant> values;
        for (const auto &p : paramOrder)
            values.insert(p, QVariant{});
        values.insert(paramName, val);
        const QString sig = presetSignature(values);
        if (seenPresets.contains(sig))
            return;
        seenPresets.insert(sig);
        out.presets.push_back({label, reason, std::move(values), lineNo});
    };

    auto recordLiteral = [&](const QString &paramName, const QString &op,
                             const LexTok &litTok, int lineNo) {
        if (litTok.kind == sql::TokenKind::String) {
            const QString s = unquoteString(litTok.raw);
            addPreset(quesail::trText(QStringLiteral("分支: %1 %2 '%3'"))
                          .arg(paramName, op, s.left(24)),
                      quesail::trText(QStringLiteral("第 %1 行分支条件")).arg(lineNo),
                      paramName, s, lineNo);
            return;
        }
        if (litTok.kind == sql::TokenKind::Number) {
            double v = 0;
            bool isInt = false;
            if (!parseNumber(litTok.raw, &v, &isInt))
                return;
            double pick = v;
            if (op == QLatin1String(">"))
                pick = isInt ? v + 1 : v + 0.01;
            else if (op == QLatin1String("<"))
                pick = isInt ? v - 1 : v - 0.01;
            else if (op == QLatin1String("<>") || op == QLatin1String("!="))
                pick = isInt ? v + 1 : v + 0.01;
            const QString pickStr = formatNumber(pick, isInt);
            addPreset(quesail::trText(QStringLiteral("分支: %1 %2 %3"))
                          .arg(paramName, op, litTok.raw),
                      quesail::trText(QStringLiteral("第 %1 行分支边界")).arg(lineNo),
                      paramName, pickStr, lineNo);
            if (op == QLatin1String(">=") || op == QLatin1String(">")) {
                const QString pKey = paramName.toCaseFolded();
                if (!minGreaterThreshold.contains(pKey) ||
                    v < minGreaterThreshold.value(pKey).first) {
                    minGreaterThreshold.insert(pKey, {v, isInt});
                }
            }
        }
    };

    auto addTableRef = [&](const QString &paramName, const QString &aliasOrEmpty,
                           const QString &colName) {
        if (int(out.tableRefs.size()) >= kMaxTableRefs)
            return;
        TableBinding binding;
        if (!aliasOrEmpty.isEmpty()) {
            const auto it = aliasMap.constFind(aliasOrEmpty.toCaseFolded());
            if (it == aliasMap.cend())
                return;
            binding = it.value();
        } else if (allTables.size() == 1) {
            binding = allTables.front();
        } else if (!allTables.isEmpty()) {
            binding = allTables.back();
        } else {
            return;
        }
        const QString key = paramName.toCaseFolded() + QLatin1Char('|') +
                            binding.schema.toCaseFolded() + QLatin1Char('|') +
                            binding.table.toCaseFolded() + QLatin1Char('|') +
                            colName.toCaseFolded();
        if (seenRefs.contains(key))
            return;
        seenRefs.insert(key);
        out.tableRefs.push_back(
            {paramName, binding.schema, binding.table, colName});
    };

    const int n = int(toks.size());
    for (int i = 0; i < n; ++i) {
        const auto &cur = toks.at(i);
        // Check unary minus before numbers (handled inline via helper lambda).
        if (isIdentToken(cur)) {
            const QString canon =
                paramCanonical.value(unquoteIdent(cur.raw).toCaseFolded());
            if (!canon.isEmpty()) {
                // <param> IS [NOT] NULL
                if (i + 2 < n && toks.at(i + 1).upper == QLatin1String("IS")) {
                    if (toks.at(i + 2).upper == QLatin1String("NULL")) {
                        addPreset(
                            quesail::trText(QStringLiteral("分支: %1 IS NULL")).arg(canon),
                            quesail::trText(QStringLiteral("第 %1 行空值分支")).arg(cur.line),
                            canon, QVariant{}, cur.line);
                    }
                    continue;
                }
                // <param> IN (v1, v2, ...)
                if (i + 2 < n && toks.at(i + 1).upper == QLatin1String("IN") &&
                    toks.at(i + 2).raw == QLatin1String("(")) {
                    int picked = 0;
                    for (int k = i + 3; k < n && toks.at(k).raw != QLatin1String(")") && picked < 3; ++k) {
                        if (toks.at(k).kind == sql::TokenKind::String ||
                            toks.at(k).kind == sql::TokenKind::Number) {
                            recordLiteral(canon, QStringLiteral("="), toks.at(k), cur.line);
                            ++picked;
                        }
                    }
                    continue;
                }
                // <param> <op> <literal>
                if (i + 2 < n && isComparisonOp(toks.at(i + 1).raw)) {
                    if (toks.at(i + 2).raw == QLatin1String("-") && i + 3 < n &&
                        toks.at(i + 3).kind == sql::TokenKind::Number) {
                        LexTok neg = toks.at(i + 3);
                        neg.raw.prepend(QLatin1Char('-'));
                        recordLiteral(canon, toks.at(i + 1).raw, neg, cur.line);
                    } else {
                        recordLiteral(canon, toks.at(i + 1).raw, toks.at(i + 2), cur.line);
                    }
                }
                // <literal> <op> <param>
                if (i >= 2 && isComparisonOp(toks.at(i - 1).raw)) {
                    recordLiteral(canon, flipComparison(toks.at(i - 1).raw),
                                  toks.at(i - 2), cur.line);
                }
                // <alias>.<col> = <param> or <col> = <param>
                if (i >= 2 && toks.at(i - 1).raw == QLatin1String("=") &&
                    isIdentToken(toks.at(i - 2))) {
                    const QString col = unquoteIdent(toks.at(i - 2).raw);
                    if (i >= 4 && toks.at(i - 3).raw == QLatin1String(".") &&
                        isIdentToken(toks.at(i - 4))) {
                        addTableRef(canon, unquoteIdent(toks.at(i - 4).raw), col);
                    } else if (!paramCanonical.contains(col.toCaseFolded())) {
                        addTableRef(canon, QString{}, col);
                    }
                }
                // <param> = <alias>.<col> or <param> = <col>
                if (i + 2 < n && toks.at(i + 1).raw == QLatin1String("=") &&
                    isIdentToken(toks.at(i + 2))) {
                    const QString first = unquoteIdent(toks.at(i + 2).raw);
                    if (i + 4 < n && toks.at(i + 3).raw == QLatin1String(".") &&
                        isIdentToken(toks.at(i + 4))) {
                        addTableRef(canon, first, unquoteIdent(toks.at(i + 4).raw));
                    } else if (!paramCanonical.contains(first.toCaseFolded())) {
                        addTableRef(canon, QString{}, first);
                    }
                }
            }
        }
    }

    // Add below-threshold ELSE boundaries for numeric >= / > ladders.
    for (auto it = minGreaterThreshold.constBegin();
         it != minGreaterThreshold.constEnd(); ++it) {
        const QString canon = paramCanonical.value(it.key());
        const double threshold = it.value().first;
        const bool isInt = it.value().second;
        const double below = threshold > 0 ? 0.0 : (isInt ? threshold - 1.0 : threshold - 1.0);
        addPreset(
            quesail::trText(QStringLiteral("边界: %1 < %2"))
                .arg(canon, formatNumber(threshold, isInt)),
            quesail::trText(QStringLiteral("覆盖 ELSE / 低于阈值分支")),
            canon, formatNumber(below, isInt), 0);
    }

    // Always include a NULL boundary preset if room remains.
    QMap<QString, QVariant> nullMap;
    for (const auto &p : paramOrder)
        nullMap.insert(p, QVariant{});
    const QString nullSig = presetSignature(nullMap);
    if (!seenPresets.contains(nullSig) && int(out.presets.size()) < kMaxPresets) {
        seenPresets.insert(nullSig);
        out.presets.push_back({quesail::trText(QStringLiteral("边界: 全部 NULL")),
                               quesail::trText(QStringLiteral("空值防御性检查")),
                               std::move(nullMap), 0});
    }
    return out;
}

QMap<QString, QVector<QVariant>> sampleDebugInputValues(
    Database &db, const ConnectionProfile &profile, const QString &defaultSchema,
    const QVector<DebugColumnReference> &refs, const Cancellation &cancel,
    int maxPerParam) {
    QMap<QString, QVector<QVariant>> samples;
    const int limit = qBound(1, maxPerParam, 20);
    int queries = 0;
    for (const auto &ref : refs) {
        if (cancel->load() || queries >= kMaxSampleQueries)
            break;
        if (ref.paramName.isEmpty() || ref.table.isEmpty() || ref.column.isEmpty())
            continue;
        if (samples.contains(ref.paramName))
            continue;
        ++queries;
        const QString schema = ref.schema.isEmpty() ? defaultSchema : ref.schema;
        const QString sql =
            sampleQuerySql(profile, schema, ref.table, ref.column, limit);
        try {
            const auto res =
                db.execute(sql, QueryLimits{limit, 32768, 4096}, cancel);
            if (!res.error.isEmpty() || res.cancelled)
                continue;
            QVector<QVariant> vals;
            for (const auto &row : res.rows) {
                if (!row.isEmpty() && row.front().isValid() && !row.front().isNull())
                    vals.push_back(row.front());
            }
            if (!vals.isEmpty())
                samples.insert(ref.paramName, std::move(vals));
        } catch (...) {
            // Best-effort sampling; missing privileges or temp tables simply skip.
        }
    }
    return samples;
}

} // namespace quesail

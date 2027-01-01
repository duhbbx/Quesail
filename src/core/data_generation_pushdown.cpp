// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_generation_pushdown.hpp"

#include "data_generation_scale.hpp"
#include "generation_rules.hpp"
#include "quesail/i18n.hpp"

#include <QDate>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace quesail {

namespace {

using generation::Family;
using generation::FieldType;

enum class PushdownDialect : quint8 {
    Unsupported = 0,
    PostgresSeries,
    DuckDbSeries,
    ClickHouseNumbers,
    OracleConnectBy,
    MySqlDigitJoin,
    SqlServerDigitJoin,
    SqliteDigitJoin,
    Db2DigitJoin
};

PushdownDialect detectPushdownDialect(DatabaseKind kind) {
    if (kind == DatabaseKind::DuckDb)
        return PushdownDialect::DuckDbSeries;
    if (kind == DatabaseKind::ClickHouse)
        return PushdownDialect::ClickHouseNumbers;
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng ||
        kind == DatabaseKind::OceanBaseOracle || kind == DatabaseKind::YashanDb)
        return PushdownDialect::OracleConnectBy;
    if (kind == DatabaseKind::SQLite)
        return PushdownDialect::SqliteDigitJoin;
    if (kind == DatabaseKind::SQLServer)
        return PushdownDialect::SqlServerDigitJoin;
    if (kind == DatabaseKind::Db2)
        return PushdownDialect::Db2DigitJoin;
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind))
        return PushdownDialect::MySqlDigitJoin;
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL ||
        kind == DatabaseKind::CockroachDb || kind == DatabaseKind::YugabyteDb)
        return PushdownDialect::PostgresSeries;
    return PushdownDialect::Unsupported;
}

QString dialectStrategyLabel(PushdownDialect d) {
    if (d == PushdownDialect::PostgresSeries) return QStringLiteral("服务端 SQL 直生 (generate_series)");
    if (d == PushdownDialect::DuckDbSeries) return QStringLiteral("服务端 SQL 直生 (DuckDB generate_series)");
    if (d == PushdownDialect::ClickHouseNumbers) return QStringLiteral("服务端 SQL 直生 (numbers)");
    if (d == PushdownDialect::OracleConnectBy) return QStringLiteral("服务端 SQL 直生 (CONNECT BY)");
    if (d == PushdownDialect::MySqlDigitJoin) return QStringLiteral("服务端 SQL 直生 (Digit Cross-Join)");
    if (d == PushdownDialect::SqlServerDigitJoin) return QStringLiteral("服务端 SQL 直生 (T-SQL Digit Join)");
    if (d == PushdownDialect::SqliteDigitJoin) return QStringLiteral("服务端 SQL 直生 (SQLite Digit Join)");
    if (d == PushdownDialect::Db2DigitJoin) return QStringLiteral("服务端 SQL 直生 (DB2 Digit Join)");
    return {};
}

QString sqlLit(const QString &s) {
    QString out = s;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + out + QLatin1Char('\'');
}

QString sqlModExpr(const QString &expr, qint64 span, PushdownDialect d) {
    if (span <= 1) return QStringLiteral("0");
    const QString s = QString::number(span);
    if (d == PushdownDialect::SqlServerDigitJoin || d == PushdownDialect::SqliteDigitJoin)
        return QStringLiteral("((%1) % %2)").arg(expr, s);
    return QStringLiteral("MOD(%1, %2)").arg(expr, s);
}

QString sqlCastText(const QString &expr, PushdownDialect d) {
    if (d == PushdownDialect::ClickHouseNumbers)
        return QStringLiteral("toString(%1)").arg(expr);
    if (d == PushdownDialect::OracleConnectBy)
        return QStringLiteral("TO_CHAR(%1)").arg(expr);
    if (d == PushdownDialect::MySqlDigitJoin)
        return QStringLiteral("CAST(%1 AS CHAR)").arg(expr);
    if (d == PushdownDialect::SqlServerDigitJoin)
        return QStringLiteral("CAST(%1 AS NVARCHAR(64))").arg(expr);
    if (d == PushdownDialect::Db2DigitJoin)
        return QStringLiteral("TRIM(CHAR(%1))").arg(expr);
    return QStringLiteral("CAST(%1 AS TEXT)").arg(expr);
}

QString sqlConcatText(const QString &prefix, const QString &numExpr, PushdownDialect d) {
    const QString lit = sqlLit(prefix);
    const QString txt = sqlCastText(numExpr, d);
    if (d == PushdownDialect::MySqlDigitJoin || d == PushdownDialect::ClickHouseNumbers)
        return QStringLiteral("CONCAT(%1, %2)").arg(lit, txt);
    if (d == PushdownDialect::SqlServerDigitJoin)
        return QStringLiteral("(%1 + %2)").arg(lit, txt);
    return QStringLiteral("(%1 || %2)").arg(lit, txt);
}

QString sqlHashExpr(const QString &seqVar, quint64 seed, int colIdx, PushdownDialect d) {
    // Keep multiplier modest so BIGINT/NUMBER does not overflow signed 64-bit in SQLite/PG.
    const qint64 salt = qint64((seed ^ (quint64(colIdx + 1) * Q_UINT64_C(0x9E3779B9))) & 0xFFFFF);
    const qint64 mult = 1103515245LL;
    const QString base = QStringLiteral("((%1) * %2 + %3)").arg(seqVar).arg(mult).arg(salt);
    if (d == PushdownDialect::SqlServerDigitJoin || d == PushdownDialect::SqliteDigitJoin)
        return QStringLiteral("ABS(%1)").arg(base);
    return QStringLiteral("ABS(%1)").arg(base);
}

bool parseNumericRange(const QString &spec, qint64 &lo, qint64 &hi) {
    const QString trimmed = spec.trimmed();
    const int sep = trimmed.indexOf(QStringLiteral(".."));
    if (sep <= 0)
        return false;
    bool ok1 = false, ok2 = false;
    const qint64 a = trimmed.left(sep).trimmed().toLongLong(&ok1);
    const qint64 b = trimmed.mid(sep + 2).trimmed().toLongLong(&ok2);
    if (!ok1 || !ok2 || b < a)
        return false;
    lo = a;
    hi = b;
    return true;
}

bool parseDateRange(const QString &spec, QDate &start, QDate &end) {
    const QString trimmed = spec.trimmed();
    const int sep = trimmed.indexOf(QStringLiteral(".."));
    if (sep <= 0)
        return false;
    const QDate a = QDate::fromString(trimmed.left(sep).trimmed().left(10), Qt::ISODate);
    const QDate b = QDate::fromString(trimmed.mid(sep + 2).trimmed().left(10), Qt::ISODate);
    if (!a.isValid() || !b.isValid() || b < a)
        return false;
    start = a;
    end = b;
    return true;
}

QString sqlDateAddDays(const QDate &start, const QString &dayOffsetExpr, PushdownDialect d) {
    const QString dStr = start.toString(Qt::ISODate);
    if (d == PushdownDialect::PostgresSeries || d == PushdownDialect::DuckDbSeries)
        return QStringLiteral("(DATE %1 + CAST(%2 AS INTEGER))").arg(sqlLit(dStr), dayOffsetExpr);
    if (d == PushdownDialect::OracleConnectBy)
        return QStringLiteral("(DATE %1 + (%2))").arg(sqlLit(dStr), dayOffsetExpr);
    if (d == PushdownDialect::MySqlDigitJoin)
        return QStringLiteral("DATE_ADD(%1, INTERVAL (%2) DAY)").arg(sqlLit(dStr), dayOffsetExpr);
    if (d == PushdownDialect::SqlServerDigitJoin)
        return QStringLiteral("DATEADD(day, %2, CAST(%1 AS DATE))").arg(sqlLit(dStr), dayOffsetExpr);
    if (d == PushdownDialect::SqliteDigitJoin)
        return QStringLiteral("date(%1, '+' || (%2) || ' days')").arg(sqlLit(dStr), dayOffsetExpr);
    if (d == PushdownDialect::ClickHouseNumbers)
        return QStringLiteral("(toDate(%1) + (%2))").arg(sqlLit(dStr), dayOffsetExpr);
    if (d == PushdownDialect::Db2DigitJoin)
        return QStringLiteral("(DATE(%1) + (%2) DAYS)").arg(sqlLit(dStr), dayOffsetExpr);
    return sqlLit(dStr);
}

QString sqlTypedLiteral(const QString &value, const FieldType &type, PushdownDialect d) {
    if (type.family == Family::Integer || type.family == Family::Decimal || type.family == Family::Year) {
        bool ok = false;
        value.trimmed().toDouble(&ok);
        if (ok) return value.trimmed();
    }
    if (type.family == Family::Boolean) {
        const bool truthy = value.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 ||
                            value.trimmed() == QStringLiteral("1");
        if (d == PushdownDialect::PostgresSeries || d == PushdownDialect::DuckDbSeries)
            return truthy ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
        return truthy ? QStringLiteral("1") : QStringLiteral("0");
    }
    if (type.family == Family::Date && QDate::fromString(value.trimmed().left(10), Qt::ISODate).isValid())
        return sqlDateAddDays(QDate::fromString(value.trimmed().left(10), Qt::ISODate), QStringLiteral("0"), d);
    return sqlLit(value);
}

QString buildWeightedChoiceExpr(const QString &spec,
                                const QString &hashExpr,
                                const FieldType &type,
                                PushdownDialect d,
                                bool &ok) {
    ok = false;
    QVector<QPair<QString, int>> items;
    const QStringList parts = spec.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    int totalWeight = 0;
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString p = parts.at(i).trimmed();
        if (p.isEmpty()) continue;
        const int at = p.lastIndexOf(QLatin1Char('@'));
        QString val = p;
        int weight = 1;
        if (at > 0) {
            bool wok = false;
            const int w = p.mid(at + 1).trimmed().toInt(&wok);
            if (!wok || w <= 0) return {};
            val = p.left(at).trimmed();
            weight = w;
        }
        items.append({val, weight});
        totalWeight += weight;
    }
    if (items.isEmpty() || totalWeight <= 0 || int(items.size()) > 64)
        return {};
    ok = true;
    if (int(items.size()) == 1)
        return sqlTypedLiteral(items.first().first, type, d);
    const QString mod = sqlModExpr(hashExpr, totalWeight, d);
    QString expr = QStringLiteral("CASE");
    int acc = 0;
    for (int i = 0; i < int(items.size()) - 1; ++i) {
        acc += items.at(i).second;
        expr += QStringLiteral(" WHEN %1 < %2 THEN %3")
                    .arg(mod)
                    .arg(acc)
                    .arg(sqlTypedLiteral(items.at(i).first, type, d));
    }
    expr += QStringLiteral(" ELSE %1 END").arg(sqlTypedLiteral(items.last().first, type, d));
    return expr;
}

QString compileColumnExpression(const TableColumn &col,
                                const FieldType &type,
                                const QJsonObject &ruleObj,
                                const QString &seqVar,
                                quint64 seed,
                                int colIdx,
                                PushdownDialect d,
                                QString &outRejectReason) {
    QString kind = ruleObj.value(QStringLiteral("kind")).toString().trimmed();
    const QString value = ruleObj.value(QStringLiteral("value")).toString();
    if (kind.isEmpty()) kind = QStringLiteral("auto");

    if (kind == QStringLiteral("default"))
        return QStringLiteral("__SKIP__");
    if (kind == QStringLiteral("null"))
        return QStringLiteral("NULL");
    if (kind == QStringLiteral("constant"))
        return sqlTypedLiteral(value, type, d);
    if (kind == QStringLiteral("sequence")) {
        const QString v = value.trimmed();
        if (v.isEmpty() || v.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0)
            return seqVar;
        bool ok = false;
        const qint64 start = v.toLongLong(&ok);
        if (!ok) {
            outRejectReason = quesail::trText(QStringLiteral("列 %1 的序列规则格式无法下推。")).arg(col.name);
            return {};
        }
        return QStringLiteral("(%1 + %2)").arg(seqVar).arg(start - 1);
    }
    if (kind == QStringLiteral("series")) {
        const QString prefix = value.isEmpty() ? (col.name + QLatin1Char('_')) : value;
        if (prefix.contains(QStringLiteral("{n}"))) {
            const int pos = prefix.indexOf(QStringLiteral("{n}"));
            const QString left = prefix.left(pos);
            const QString right = prefix.mid(pos + 3);
            const QString base = sqlConcatText(left, seqVar, d);
            if (right.isEmpty()) return base;
            if (d == PushdownDialect::MySqlDigitJoin || d == PushdownDialect::ClickHouseNumbers)
                return QStringLiteral("CONCAT(%1, %2)").arg(base, sqlLit(right));
            if (d == PushdownDialect::SqlServerDigitJoin)
                return QStringLiteral("(%1 + %2)").arg(base, sqlLit(right));
            return QStringLiteral("(%1 || %2)").arg(base, sqlLit(right));
        }
        return sqlConcatText(prefix, seqVar, d);
    }
    if (kind == QStringLiteral("number")) {
        qint64 lo = 0, hi = 1000;
        if (!parseNumericRange(value, lo, hi)) {
            outRejectReason = quesail::trText(QStringLiteral("列 %1 的数值范围规则暂不支持 SQL 下推。")).arg(col.name);
            return {};
        }
        const qint64 span = qMax<qint64>(1, hi - lo + 1);
        const QString h = sqlHashExpr(seqVar, seed, colIdx, d);
        return QStringLiteral("(%1 + %2)").arg(sqlModExpr(h, span, d)).arg(lo);
    }
    if (kind == QStringLiteral("choice")) {
        bool ok = false;
        const QString expr = buildWeightedChoiceExpr(value, sqlHashExpr(seqVar, seed, colIdx, d), type, d, ok);
        if (!ok) {
            outRejectReason = quesail::trText(QStringLiteral("列 %1 的候选值规则无法下推。")).arg(col.name);
            return {};
        }
        return expr;
    }
    if (kind == QStringLiteral("enum")) {
        QJsonDocument doc = QJsonDocument::fromJson(value.toUtf8());
        if (!doc.isArray()) {
            outRejectReason = quesail::trText(QStringLiteral("列 %1 的枚举规则无法下推。")).arg(col.name);
            return {};
        }
        QStringList items;
        const auto arr = doc.array();
        for (int i = 0; i < int(arr.size()); ++i)
            items.append(arr.at(i).toString());
        if (items.isEmpty()) {
            outRejectReason = quesail::trText(QStringLiteral("列 %1 的枚举规则为空。")).arg(col.name);
            return {};
        }
        bool ok = false;
        const QString expr = buildWeightedChoiceExpr(items.join(QLatin1Char(';')),
                                                     sqlHashExpr(seqVar, seed, colIdx, d), type, d, ok);
        if (!ok) {
            outRejectReason = quesail::trText(QStringLiteral("列 %1 的枚举规则无法下推。")).arg(col.name);
            return {};
        }
        return expr;
    }
    if (kind == QStringLiteral("temporal")) {
        if (type.family == Family::Time) {
            outRejectReason = quesail::trText(QStringLiteral("列 %1 的纯时间分布规则将使用客户端生成。")).arg(col.name);
            return {};
        }
        QDate start, end;
        if (!parseDateRange(value, start, end)) {
            outRejectReason = quesail::trText(QStringLiteral("列 %1 的日期范围规则无法下推。")).arg(col.name);
            return {};
        }
        const qint64 days = qMax<qint64>(1, start.daysTo(end) + 1);
        const QString offset = sqlModExpr(sqlHashExpr(seqVar, seed, colIdx, d), days, d);
        return sqlDateAddDays(start, offset, d);
    }
    if (kind == QStringLiteral("auto")) {
        if (type.family == Family::Integer) {
            if (col.primaryKey > 0) return seqVar;
            const QString h = sqlHashExpr(seqVar, seed, colIdx, d);
            return sqlModExpr(h, 100000, d);
        }
        if (type.family == Family::Decimal) {
            const QString h = sqlHashExpr(seqVar, seed, colIdx, d);
            return QStringLiteral("(%1 / 100.0)").arg(sqlModExpr(h, 1000000, d));
        }
        if (type.family == Family::Boolean) {
            const QString bit = sqlModExpr(sqlHashExpr(seqVar, seed, colIdx, d), 2, d);
            if (d == PushdownDialect::PostgresSeries || d == PushdownDialect::DuckDbSeries)
                return QStringLiteral("(%1 = 1)").arg(bit);
            return bit;
        }
        if (type.family == Family::Text) {
            const QString prefix = col.name.left(std::max(1, std::min(8, type.width > 0 ? std::max(1, type.width - 10) : 8))) + QLatin1Char('_');
            return sqlConcatText(prefix, seqVar, d);
        }
        if (type.family == Family::Date || type.family == Family::DateTime) {
            const QDate base = QDate::currentDate().addDays(-365);
            const QString offset = sqlModExpr(sqlHashExpr(seqVar, seed, colIdx, d), 365, d);
            return sqlDateAddDays(base, offset, d);
        }
        outRejectReason = quesail::trText(QStringLiteral("列 %1 的类型暂不支持纯 SQL 下推。")).arg(col.name);
        return {};
    }

    outRejectReason = quesail::trText(QStringLiteral("列 %1 使用规则 %2，暂不支持纯 SQL 下推。")).arg(col.name, kind);
    return {};
}

QString buildDigitCrossJoinSource(qint64 offset, qint64 chunkCount, PushdownDialect d, QString &outSeqVar) {
    // 6 decimal digits (0..9) produce 1,000,000 rows without recursive CTE depth limits.
    QString unionTen;
    if (d == PushdownDialect::Db2DigitJoin) {
        unionTen = QStringLiteral(
            "SELECT 0 AS d FROM SYSIBM.SYSDUMMY1 UNION ALL SELECT 1 FROM SYSIBM.SYSDUMMY1 "
            "UNION ALL SELECT 2 FROM SYSIBM.SYSDUMMY1 UNION ALL SELECT 3 FROM SYSIBM.SYSDUMMY1 "
            "UNION ALL SELECT 4 FROM SYSIBM.SYSDUMMY1 UNION ALL SELECT 5 FROM SYSIBM.SYSDUMMY1 "
            "UNION ALL SELECT 6 FROM SYSIBM.SYSDUMMY1 UNION ALL SELECT 7 FROM SYSIBM.SYSDUMMY1 "
            "UNION ALL SELECT 8 FROM SYSIBM.SYSDUMMY1 UNION ALL SELECT 9 FROM SYSIBM.SYSDUMMY1");
    } else {
        unionTen = QStringLiteral(
            "SELECT 0 AS d UNION ALL SELECT 1 UNION ALL SELECT 2 UNION ALL SELECT 3 UNION ALL SELECT 4 "
            "UNION ALL SELECT 5 UNION ALL SELECT 6 UNION ALL SELECT 7 UNION ALL SELECT 8 UNION ALL SELECT 9");
    }
    const QString rn = QStringLiteral("(d0.d + d1.d*10 + d2.d*100 + d3.d*1000 + d4.d*10000 + d5.d*100000 + 1)");
    outSeqVar = QStringLiteral("(src.rn + %1)").arg(offset);
    return QStringLiteral(
        "(SELECT %1 AS rn FROM (%2) d0 CROSS JOIN (%2) d1 CROSS JOIN (%2) d2 "
        "CROSS JOIN (%2) d3 CROSS JOIN (%2) d4 CROSS JOIN (%2) d5) src WHERE src.rn <= %3")
        .arg(rn, unionTen)
        .arg(chunkCount);
}

QString buildOracleConnectBySource(qint64 offset, qint64 chunkCount, QString &outSeqVar) {
    outSeqVar = QStringLiteral("(src.rn + %1)").arg(offset);
    if (chunkCount <= 1000) {
        return QStringLiteral("(SELECT LEVEL AS rn FROM dual CONNECT BY LEVEL <= %1) src").arg(chunkCount);
    }
    // Two-level 1000x1000 cross join avoids single CONNECT BY PGA exhaustion up to 1,000,000 rows.
    const qint64 outer = (chunkCount + 999) / 1000;
    return QStringLiteral(
        "(SELECT ((a.n - 1) * 1000 + b.n) AS rn FROM "
        "(SELECT LEVEL AS n FROM dual CONNECT BY LEVEL <= %1) a CROSS JOIN "
        "(SELECT LEVEL AS n FROM dual CONNECT BY LEVEL <= 1000) b) src WHERE src.rn <= %2")
        .arg(outer)
        .arg(chunkCount);
}

} // namespace

namespace generation {

QString buildServerPushdownChunkSql(const TableDefinition &table,
                                    DatabaseKind kind,
                                    const QJsonObject &rules,
                                    qint64 offset,
                                    qint64 chunkCount,
                                    quint64 seed,
                                    bool fastLoadHint,
                                    QString &outError) {
    const PushdownDialect d = detectPushdownDialect(kind);
    if (d == PushdownDialect::Unsupported) {
        outError = QStringLiteral("当前数据库类型暂不支持服务端 SQL 直生。");
        return {};
    }
    if (chunkCount <= 0 || chunkCount > 500000) {
        outError = QStringLiteral("服务端直生分块行数超出安全范围。");
        return {};
    }

    QString seqVar;
    QString fromClause;
    if (d == PushdownDialect::PostgresSeries || d == PushdownDialect::DuckDbSeries) {
        seqVar = QStringLiteral("g");
        fromClause = QStringLiteral("generate_series(%1, %2) AS g")
                         .arg(offset + 1)
                         .arg(offset + chunkCount);
    } else if (d == PushdownDialect::ClickHouseNumbers) {
        seqVar = QStringLiteral("(number + %1)").arg(offset + 1);
        fromClause = QStringLiteral("numbers(%1)").arg(chunkCount);
    } else if (d == PushdownDialect::OracleConnectBy) {
        fromClause = buildOracleConnectBySource(offset, chunkCount, seqVar);
    } else {
        fromClause = buildDigitCrossJoinSource(offset, chunkCount, d, seqVar);
    }

    QStringList targetCols;
    QStringList selectExprs;
    for (int i = 0; i < int(table.columns.size()); ++i) {
        const TableColumn &col = table.columns.at(i);
        if (readOnlyColumn(col))
            continue;
        const FieldType type = fieldType(col, kind);
        const QJsonObject ruleObj = rules.value(col.name).toObject();
        QString rejectReason;
        const QString expr = compileColumnExpression(col, type, ruleObj, seqVar, seed, i, d, rejectReason);
        if (expr.isEmpty()) {
            outError = rejectReason;
            return {};
        }
        if (expr == QStringLiteral("__SKIP__"))
            continue;
        targetCols.append(quoteBulkIdentifier(col.name, kind));
        selectExprs.append(expr);
    }
    if (targetCols.isEmpty()) {
        outError = QStringLiteral("没有可下推生成的目标列。");
        return {};
    }

    const QString qualified = quoteBulkQualifiedTable(table, kind);
    const QString hint = (fastLoadHint && d == PushdownDialect::OracleConnectBy)
                             ? QStringLiteral("/*+ APPEND */ ")
                             : QString();
    if (d == PushdownDialect::ClickHouseNumbers) {
        return QStringLiteral("INSERT INTO %1 (%2) SELECT %3 FROM %4")
            .arg(qualified, targetCols.join(QStringLiteral(", ")), selectExprs.join(QStringLiteral(", ")), fromClause);
    }
    return QStringLiteral("INSERT %1INTO %2 (%3) SELECT %4 FROM %5")
        .arg(hint, qualified, targetCols.join(QStringLiteral(", ")), selectExprs.join(QStringLiteral(", ")), fromClause);
}

} // namespace generation

ServerPushdownPlan planServerSidePushdown(const TableDefinition &table,
                                          DatabaseKind kind,
                                          const QJsonObject &rules,
                                          qint64 rowCount,
                                          quint64 seed,
                                          bool fastLoadHint) {
    ServerPushdownPlan plan;
    const PushdownDialect d = detectPushdownDialect(kind);
    if (d == PushdownDialect::Unsupported) {
        plan.reason = QStringLiteral("当前数据库引擎暂不支持服务端 SQL 直生。");
        return plan;
    }
    if (rowCount <= 0) {
        plan.reason = QStringLiteral("生成行数必须大于 0。");
        return plan;
    }
    plan.dialectStrategy = dialectStrategyLabel(d);
    plan.chunkRows = (d == PushdownDialect::ClickHouseNumbers) ? 500000 : 200000;
    QString err;
    const qint64 sampleSize = std::min<qint64>(rowCount, plan.chunkRows);
    const QString sampleSql = generation::buildServerPushdownChunkSql(table, kind, rules, 0, sampleSize, seed, fastLoadHint, err);
    if (sampleSql.isEmpty()) {
        plan.reason = err;
        return plan;
    }
    plan.eligible = true;
    plan.sampleChunkSql.append(sampleSql);
    return plan;
}

bool executeServerSidePushdown(Database &db,
                               const TableDefinition &table,
                               DatabaseKind kind,
                               const QJsonObject &rules,
                               qint64 rowCount,
                               quint64 seed,
                               bool fastLoadHint,
                               const Cancellation &cancel,
                               const GenerationProgress &progress,
                               qint64 &outInserted,
                               QString &outError,
                               QString &outStrategyLabel,
                               bool inTransaction) {
    outInserted = 0;
    outError.clear();
    const ServerPushdownPlan plan = planServerSidePushdown(table, kind, rules, rowCount, seed, fastLoadHint);
    if (!plan.eligible) {
        outError = plan.reason;
        return false;
    }
    outStrategyLabel = plan.dialectStrategy;

    generation::FastLoadSessionGuard guard(db, kind, fastLoadHint, cancel, inTransaction);
    // Avoid Oracle ORA-12838 when multiple direct-path INSERT /*+ APPEND */ chunks share one transaction.
    const bool chunkFastLoadHint = fastLoadHint && (!inTransaction || rowCount <= plan.chunkRows);
    qint64 offset = 0;
    while (offset < rowCount) {
        if (cancel && cancel->load())
            return true;
        const qint64 take = std::min<qint64>(plan.chunkRows, rowCount - offset);
        QString buildErr;
        const QString sql = generation::buildServerPushdownChunkSql(table, kind, rules, offset, take, seed, chunkFastLoadHint, buildErr);
        if (sql.isEmpty()) {
            outError = buildErr;
            return false;
        }
        QueryResult res;
        try {
            res = db.execute(sql, {1, 4096, 256}, cancel ? cancel : cancellation());
        } catch (const std::exception &e) {
            if (cancel && cancel->load())
                return true;
            outError = QString::fromUtf8(e.what());
            return false;
        }
        if (res.cancelled)
            return true;
        if (!res.error.isEmpty()) {
            outError = res.error;
            return false;
        }
        offset += take;
        outInserted = offset;
        if (progress)
            progress(outInserted, rowCount);
    }
    return true;
}

} // namespace quesail

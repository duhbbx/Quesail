// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/table_partition_ddl.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <QDate>
#include <QDateTime>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <stdexcept>

namespace quesail {
namespace {

bool isMySqlDdlEngine(DatabaseKind d) {
    return isMySqlFamily(d) || d == DatabaseKind::GreatSql || d == DatabaseKind::GoldenDb ||
           d == DatabaseKind::TdSql || d == DatabaseKind::PolarDbMySql || d == DatabaseKind::PolarDbX;
}

bool isPgDdlEngine(DatabaseKind d) {
    return usesNativePostgres(d) || usesPostgresJdbcBindings(d) || usesGaussCatalog(d) ||
           d == DatabaseKind::CockroachDb || d == DatabaseKind::YugabyteDb || d == DatabaseKind::TimescaleDb;
}

bool isOracleOrDmDdlEngine(DatabaseKind d) {
    return usesOracleSql(d) || d == DatabaseKind::Dameng;
}

QString stripTrailingSemi(QString sql) {
    sql = sql.trimmed();
    while (sql.endsWith(QLatin1Char(';'))) {
        sql.chop(1);
        sql = sql.trimmed();
    }
    return sql;
}

QString canonCol(DatabaseKind d, const QString& col) {
    const QString t = col.trimmed();
    return tableColumnsCaseInsensitive(d) ? t.toCaseFolded() : t;
}

sql::Dialect lexicalDialect(DatabaseKind d) {
    if (isOracleOrDmDdlEngine(d))
        return sql::Dialect::Oracle;
    if (d == DatabaseKind::SQLServer)
        return sql::Dialect::SQLServer;
    if (isMySqlDdlEngine(d))
        return sql::Dialect::MySQL;
    return sql::Dialect::PostgreSQL;
}

QString unquoteIdent(QString s) {
    s = s.trimmed();
    if (s.size() >= 2) {
        if (s.startsWith(QLatin1Char('"')) && s.endsWith(QLatin1Char('"'))) {
            QString inner = s.mid(1, int(s.size()) - 2);
            inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
            return inner;
        }
        if (s.startsWith(QLatin1Char('`')) && s.endsWith(QLatin1Char('`'))) {
            QString inner = s.mid(1, int(s.size()) - 2);
            inner.replace(QStringLiteral("``"), QStringLiteral("`"));
            return inner;
        }
        if (s.startsWith(QLatin1Char('[')) && s.endsWith(QLatin1Char(']'))) {
            QString inner = s.mid(1, int(s.size()) - 2);
            inner.replace(QStringLiteral("]]"), QStringLiteral("]"));
            return inner;
        }
    }
    return s;
}

bool parsePlainColumnList(DatabaseKind d, const QString& expr, QStringList* colsOut) {
    const QString trimmed = expr.trimmed();
    if (trimmed.isEmpty())
        return false;
    static const QSet<QString> kRejectedKeywords = {
        QStringLiteral("NULL"), QStringLiteral("TRUE"), QStringLiteral("FALSE"),
        QStringLiteral("DEFAULT"), QStringLiteral("CASE"), QStringLiteral("CAST"),
        QStringLiteral("EXTRACT")
    };
    const QByteArray utf8 = trimmed.toUtf8();
    const std::string_view sv(utf8.constData(), std::size_t(utf8.size()));
    const auto lexed = sql::lex(sv, lexicalDialect(d));
    if (lexed.tokens.empty() || (lexed.tokens.size() % 2) != 1)
        return false;
    QStringList cols;
    for (std::size_t i = 0; i < lexed.tokens.size(); ++i) {
        const auto& tok = lexed.tokens[i];
        const QString slice = QString::fromUtf8(utf8.constData() + tok.begin, int(tok.end - tok.begin));
        if ((i % 2) == 0) {
            if (tok.kind != sql::TokenKind::Word && tok.kind != sql::TokenKind::Identifier)
                return false;
            if (tok.kind == sql::TokenKind::Word && kRejectedKeywords.contains(slice.toUpper()))
                return false;
            const QString ident = unquoteIdent(slice);
            if (ident.isEmpty())
                return false;
            cols.append(ident);
        } else {
            if (tok.kind != sql::TokenKind::Symbol || slice != QLatin1String(","))
                return false;
        }
    }
    if (colsOut)
        *colsOut = cols;
    return !cols.isEmpty();
}

QString resolveColumnCasing(const QString& col, const QVector<TableColumn>& tableColumns) {
    const QString trimmed = col.trimmed();
    if (trimmed.isEmpty() || tableColumns.isEmpty())
        return trimmed;
    for (const auto& c : tableColumns) {
        const QString name = c.name.trimmed();
        if (name == trimmed)
            return name;
    }
    for (const auto& c : tableColumns) {
        const QString name = c.name.trimmed();
        if (name.compare(trimmed, Qt::CaseInsensitive) == 0)
            return name;
    }
    return trimmed;
}

QString formatResolvedColumnList(DatabaseKind d,
                                 const QStringList& cols,
                                 const QVector<TableColumn>& tableColumns) {
    QStringList resolved;
    for (const QString& col : cols) {
        const QString t = col.trimmed();
        if (!t.isEmpty())
            resolved.append(resolveColumnCasing(t, tableColumns));
    }
    return resolved.isEmpty() ? QString{} : formatIdentifierList(resolved, d);
}

QString effectiveKeyExpression(DatabaseKind d,
                               const TablePartitionSpec& spec,
                               const QVector<TableColumn>& tableColumns = {}) {
    const QString expr = spec.keyExpression.trimmed();
    if (!expr.isEmpty()) {
        QStringList plainCols;
        if (parsePlainColumnList(d, expr, &plainCols))
            return formatResolvedColumnList(d, plainCols, tableColumns);
        return expr;
    }
    if (!spec.keyColumns.isEmpty())
        return formatResolvedColumnList(d, spec.keyColumns, tableColumns);
    return {};
}

QString effectiveSubKeyExpression(DatabaseKind d,
                                  const TablePartitionSpec& spec,
                                  const QVector<TableColumn>& tableColumns = {}) {
    const QString expr = spec.subpartitionExpression.trimmed();
    if (!expr.isEmpty()) {
        QStringList plainCols;
        if (parsePlainColumnList(d, expr, &plainCols))
            return formatResolvedColumnList(d, plainCols, tableColumns);
        return expr;
    }
    if (!spec.subpartitionColumns.isEmpty())
        return formatResolvedColumnList(d, spec.subpartitionColumns, tableColumns);
    return {};
}

QString qualifyTbl(DatabaseKind d, const CatalogNode& node) {
    const QString schema = isMySqlDdlEngine(d)
        ? (node.database.isEmpty() ? node.schema : node.database)
        : node.schema;
    if (schema.trimmed().isEmpty())
        return quoteIdentifier(node.object, d);
    return quoteIdentifier(schema, d) + QLatin1Char('.') + quoteIdentifier(node.object, d);
}

bool isCatchAllItem(const TablePartitionItem& item) {
    return item.boundKind == PartitionBoundKind::Default ||
           item.upperBound.trimmed().compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0;
}

bool sameStrategyAndKey(DatabaseKind d,
                        const TablePartitionSpec& a,
                        const TablePartitionSpec& b,
                        const QVector<TableColumn>& beforeCols = {},
                        const QVector<TableColumn>& afterCols = {}) {
    if (a.strategy != b.strategy)
        return false;
    if (effectiveKeyExpression(d, a, beforeCols).compare(effectiveKeyExpression(d, b, afterCols), Qt::CaseInsensitive) != 0)
        return false;
    if (a.subpartitionStrategy != b.subpartitionStrategy)
        return false;
    if (a.subpartitionStrategy != PartitionStrategy::None &&
        effectiveSubKeyExpression(d, a, beforeCols).compare(effectiveSubKeyExpression(d, b, afterCols), Qt::CaseInsensitive) != 0)
        return false;
    if (a.intervalExpression.trimmed().compare(b.intervalExpression.trimmed(), Qt::CaseInsensitive) != 0)
        return false;
    return true;
}

bool sameBound(const TablePartitionItem& a, const TablePartitionItem& b) {
    if (a.boundKind != b.boundKind)
        return false;
    return a.lowerBound.trimmed() == b.lowerBound.trimmed() &&
           a.upperBound.trimmed() == b.upperBound.trimmed() &&
           a.listValues.trimmed() == b.listValues.trimmed() &&
           a.modulus == b.modulus &&
           a.remainder == b.remainder &&
           a.rawBoundExpr.trimmed() == b.rawBoundExpr.trimmed();
}

bool isCommonFuncWord(const QString& upper) {
    static const QSet<QString> kFuncs = {
        QStringLiteral("YEAR"), QStringLiteral("MONTH"), QStringLiteral("DAY"),
        QStringLiteral("TO_DAYS"), QStringLiteral("TO_SECONDS"), QStringLiteral("UNIX_TIMESTAMP"),
        QStringLiteral("EXTRACT"), QStringLiteral("FROM"), QStringLiteral("DATE_TRUNC"),
        QStringLiteral("DATE"), QStringLiteral("CAST"), QStringLiteral("AS"),
        QStringLiteral("COALESCE"), QStringLiteral("ABS"), QStringLiteral("MOD"),
        QStringLiteral("FLOOR"), QStringLiteral("CEIL"), QStringLiteral("ROUND"),
        QStringLiteral("LOWER"), QStringLiteral("UPPER"), QStringLiteral("SUBSTR"),
        QStringLiteral("SUBSTRING"), QStringLiteral("INTEGER"), QStringLiteral("INT"),
        QStringLiteral("BIGINT"), QStringLiteral("TEXT"), QStringLiteral("DATE_PART")
    };
    return kFuncs.contains(upper);
}

QString buildMySqlPartitionDefLine(DatabaseKind d, PartitionStrategy strategy, const TablePartitionItem& item) {
    QString line = QStringLiteral("  PARTITION ") + quoteIdentifier(item.name.trimmed(), d);
    if (!item.rawBoundExpr.trimmed().isEmpty() && item.boundKind == PartitionBoundKind::Raw) {
        line += QLatin1Char(' ') + item.rawBoundExpr.trimmed();
    } else if (strategy == PartitionStrategy::List || strategy == PartitionStrategy::ListColumns ||
               item.boundKind == PartitionBoundKind::ListValues) {
        line += QStringLiteral(" VALUES IN (%1)").arg(item.listValues.trimmed());
    } else if (item.upperBound.trimmed().compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0) {
        line += QStringLiteral(" VALUES LESS THAN MAXVALUE");
    } else {
        line += QStringLiteral(" VALUES LESS THAN (%1)").arg(item.upperBound.trimmed());
    }
    if (!item.tablespace.trimmed().isEmpty())
        line += QStringLiteral(" TABLESPACE = ") + quoteIdentifier(item.tablespace.trimmed(), d);
    if (!item.comment.trimmed().isEmpty()) {
        QString c = item.comment;
        c.replace(QLatin1Char('\''), QStringLiteral("''"));
        line += QStringLiteral(" COMMENT = '%1'").arg(c);
    }
    return line;
}

QString buildOraclePartitionDefLine(DatabaseKind d, PartitionStrategy strategy, const TablePartitionItem& item) {
    QString line = QStringLiteral("  PARTITION ") + quoteIdentifier(item.name.trimmed(), d);
    if (!item.rawBoundExpr.trimmed().isEmpty() && item.boundKind == PartitionBoundKind::Raw) {
        line += QLatin1Char(' ') + item.rawBoundExpr.trimmed();
    } else if (strategy == PartitionStrategy::List || item.boundKind == PartitionBoundKind::ListValues) {
        line += item.boundKind == PartitionBoundKind::Default
            ? QStringLiteral(" VALUES (DEFAULT)")
            : QStringLiteral(" VALUES (%1)").arg(item.listValues.trimmed());
    } else if (strategy == PartitionStrategy::Hash) {
        // Oracle/DM hash partition names take no VALUES clause.
    } else if (item.upperBound.trimmed().compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) == 0) {
        line += QStringLiteral(" VALUES LESS THAN (MAXVALUE)");
    } else {
        line += QStringLiteral(" VALUES LESS THAN (%1)").arg(item.upperBound.trimmed());
    }
    if (!item.tablespace.trimmed().isEmpty())
        line += QStringLiteral(" TABLESPACE ") + quoteIdentifier(item.tablespace.trimmed(), d);
    return line;
}

enum class BoundValueKind {
    Empty,
    MinValue,
    MaxValue,
    Number,
    DateTime,
    QuotedString,
    Expression
};

struct ComparableBound {
    BoundValueKind kind = BoundValueKind::Empty;
    double numberVal = 0.0;
    qlonglong dateMs = 0;
    QString textVal;
    QString rawNorm;
};

enum class ColTypeFamily {
    Unknown,
    Integer,
    Decimal,
    Temporal,
    String
};

ColTypeFamily classifyColTypeFamily(const QString& colType) {
    const QString u = colType.trimmed().toUpper();
    if (u.isEmpty())
        return ColTypeFamily::Unknown;
    if (u.contains(QLatin1String("BOOL")))
        return ColTypeFamily::Integer;
    if (u.contains(QLatin1String("INT")) || u.contains(QLatin1String("SERIAL")) || u == QLatin1String("YEAR"))
        return ColTypeFamily::Integer;
    if (u.contains(QLatin1String("DEC")) || u.contains(QLatin1String("NUM")) ||
        u.contains(QLatin1String("FLOAT")) || u.contains(QLatin1String("DOUBLE")) ||
        u.contains(QLatin1String("REAL")))
        return ColTypeFamily::Decimal;
    if (u.contains(QLatin1String("DATE")) || u.contains(QLatin1String("TIME")))
        return ColTypeFamily::Temporal;
    if (u.contains(QLatin1String("CHAR")) || u.contains(QLatin1String("TEXT")) ||
        u.contains(QLatin1String("CLOB")) || u.contains(QLatin1String("ENUM")))
        return ColTypeFamily::String;
    return ColTypeFamily::Unknown;
}

bool isPlainSingleColumnKey(DatabaseKind driver, const TablePartitionSpec& spec, QString* colNameOut) {
    const QStringList cols = extractPartitionKeyColumns(driver, spec);
    if (int(cols.size()) != 1)
        return false;
    const QString rawExpr = spec.keyExpression.trimmed();
    if (!rawExpr.isEmpty()) {
        if (rawExpr.contains(QLatin1Char('(')) || rawExpr.contains(QLatin1Char(',')) ||
            rawExpr.contains(QLatin1Char('+')) || rawExpr.contains(QLatin1Char('-')) ||
            rawExpr.contains(QLatin1Char('*')) || rawExpr.contains(QLatin1Char('/'))) {
            return false;
        }
    }
    if (colNameOut)
        *colNameOut = cols.at(0);
    return true;
}

ComparableBound parseComparableBound(const QString& raw) {
    ComparableBound b;
    const QString t = raw.trimmed();
    b.rawNorm = t.simplified().toCaseFolded();
    if (t.isEmpty())
        return b;
    const QString u = t.toUpper();
    if (u == QLatin1String("MINVALUE")) {
        b.kind = BoundValueKind::MinValue;
        return b;
    }
    if (u == QLatin1String("MAXVALUE")) {
        b.kind = BoundValueKind::MaxValue;
        return b;
    }
    static const QRegularExpression kNumberRe(QStringLiteral(R"(^[+-]?\d+(?:\.\d+)?$)"));
    if (kNumberRe.match(t).hasMatch()) {
        bool ok = false;
        const double v = t.toDouble(&ok);
        if (ok) {
            b.kind = BoundValueKind::Number;
            b.numberVal = v;
            return b;
        }
    }
    static const QRegularExpression kDateLitRe(
        QStringLiteral(R"(^(?:DATE|TIMESTAMP)?\s*'(\d{4}-\d{2}-\d{2})(?:[T\s](\d{2}:\d{2}(?::\d{2})?))?'$)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto md = kDateLitRe.match(t);
    if (md.hasMatch()) {
        const QDate d = QDate::fromString(md.captured(1), Qt::ISODate);
        if (d.isValid()) {
            const QString timeStr = md.captured(2);
            QTime tm(0, 0, 0);
            if (!timeStr.isEmpty()) {
                tm = QTime::fromString(timeStr, timeStr.size() == 5 ? QStringLiteral("HH:mm") : QStringLiteral("HH:mm:ss"));
                if (!tm.isValid())
                    tm = QTime(0, 0, 0);
            }
            const QDateTime dt(d, tm, Qt::UTC);
            b.kind = BoundValueKind::DateTime;
            b.dateMs = dt.toMSecsSinceEpoch();
            b.textVal = md.captured(1) + (timeStr.isEmpty() ? QString{} : (QLatin1Char(' ') + timeStr));
            return b;
        }
    }
    if (t.size() >= 2 && t.startsWith(QLatin1Char('\'')) && t.endsWith(QLatin1Char('\''))) {
        b.kind = BoundValueKind::QuotedString;
        b.textVal = t.mid(1, int(t.size()) - 2);
        return b;
    }
    b.kind = BoundValueKind::Expression;
    return b;
}

// Returns -1 (a < b), 0 (a == b), 1 (a > b), or nullopt if incomparable.
std::optional<int> compareBounds(const ComparableBound& a, const ComparableBound& b) {
    if (a.kind == BoundValueKind::Empty || b.kind == BoundValueKind::Empty)
        return std::nullopt;
    if (a.kind == BoundValueKind::MinValue && b.kind == BoundValueKind::MinValue) return 0;
    if (a.kind == BoundValueKind::MinValue) return -1;
    if (b.kind == BoundValueKind::MinValue) return 1;
    if (a.kind == BoundValueKind::MaxValue && b.kind == BoundValueKind::MaxValue) return 0;
    if (a.kind == BoundValueKind::MaxValue) return 1;
    if (b.kind == BoundValueKind::MaxValue) return -1;
    if (a.kind == BoundValueKind::Number && b.kind == BoundValueKind::Number) {
        if (a.numberVal < b.numberVal) return -1;
        if (a.numberVal > b.numberVal) return 1;
        return 0;
    }
    if (a.kind == BoundValueKind::DateTime && b.kind == BoundValueKind::DateTime) {
        if (a.dateMs < b.dateMs) return -1;
        if (a.dateMs > b.dateMs) return 1;
        return 0;
    }
    if (a.kind == BoundValueKind::QuotedString && b.kind == BoundValueKind::QuotedString) {
        const int c = QString::compare(a.textVal, b.textVal, Qt::CaseSensitive);
        return c < 0 ? -1 : (c > 0 ? 1 : 0);
    }
    if (a.rawNorm == b.rawNorm)
        return 0;
    return std::nullopt;
}

bool isBareIntegerLiteral(const QString& raw) {
    static const QRegularExpression kIntRe(QStringLiteral(R"(^[+-]?\d+$)"));
    return kIntRe.match(raw.trimmed()).hasMatch();
}

QStringList splitListValuesCsv(const QString& raw) {
    QStringList out;
    bool inSingle = false;
    int start = 0;
    for (int i = 0; i < int(raw.size()); ++i) {
        const QChar c = raw.at(i);
        if (c == QLatin1Char('\'')) {
            inSingle = !inSingle;
        } else if (c == QLatin1Char(',') && !inSingle) {
            const QString part = raw.mid(start, i - start).trimmed();
            if (!part.isEmpty())
                out.append(part);
            start = i + 1;
        }
    }
    const QString tail = raw.mid(start).trimmed();
    if (!tail.isEmpty())
        out.append(tail);
    return out;
}

} // namespace

QStringList extractPartitionKeyColumns(DatabaseKind driver, const TablePartitionSpec& spec) {
    QStringList out;
    if (!spec.keyColumns.isEmpty()) {
        for (const QString& col : spec.keyColumns) {
            const QString t = col.trimmed();
            if (!t.isEmpty() && !out.contains(t, tableColumnsCaseInsensitive(driver) ? Qt::CaseInsensitive : Qt::CaseSensitive))
                out.append(t);
        }
        return out;
    }
    const QString expr = spec.keyExpression.trimmed();
    if (expr.isEmpty())
        return out;
    const QByteArray utf8 = expr.toUtf8();
    const std::string_view sv(utf8.constData(), std::size_t(utf8.size()));
    const auto lexed = sql::lex(sv, lexicalDialect(driver));
    for (std::size_t i = 0; i < lexed.tokens.size(); ++i) {
        const auto& tok = lexed.tokens[i];
        if (tok.kind != sql::TokenKind::Word && tok.kind != sql::TokenKind::Identifier)
            continue;
        // Skip function calls followed immediately by '('
        if (i + 1 < lexed.tokens.size()) {
            const auto& next = lexed.tokens[i + 1];
            const QString nextTxt = QString::fromUtf8(utf8.constData() + next.begin, int(next.end - next.begin));
            if (next.kind == sql::TokenKind::Symbol && nextTxt == QLatin1String("("))
                continue;
        }
        const QString raw = QString::fromUtf8(utf8.constData() + tok.begin, int(tok.end - tok.begin));
        const QString ident = unquoteIdent(raw);
        if (ident.isEmpty() || (tok.kind == sql::TokenKind::Word && isCommonFuncWord(ident.toUpper())))
            continue;
        if (!out.contains(ident, tableColumnsCaseInsensitive(driver) ? Qt::CaseInsensitive : Qt::CaseSensitive))
            out.append(ident);
    }
    return out;
}

QVector<PartitionValidationIssue> validateTablePartitionDesign(DatabaseKind driver,
                                                               const TableDefinition& draft) {
    QVector<PartitionValidationIssue> issues;
    const auto& spec = draft.partitionSpec;
    if (!spec.enabled)
        return issues;

    const auto caps = partitionCapabilitiesFor(driver);
    if (!caps.supportsPartitions) {
        issues.append({PartitionValidationSeverity::Error,
                       quesail::trText(QStringLiteral("当前数据库引擎不支持表分区。")), {}});
        return issues;
    }
    if (spec.strategy == PartitionStrategy::None) {
        issues.append({PartitionValidationSeverity::Error,
                       quesail::trText(QStringLiteral("请选择分区策略。")), {}});
        return issues;
    }
    if (spec.strategy != PartitionStrategy::CustomRaw && !caps.supportedStrategies.contains(spec.strategy)) {
        issues.append({PartitionValidationSeverity::Error,
                       quesail::trText(QStringLiteral("当前数据库不支持分区策略：%1"))
                           .arg(partitionStrategyLabel(spec.strategy)), {}});
    }

    const QString keyExpr = effectiveKeyExpression(driver, spec, draft.columns);
    if (spec.strategy != PartitionStrategy::CustomRaw && keyExpr.isEmpty()) {
        issues.append({PartitionValidationSeverity::Error,
                       quesail::trText(QStringLiteral("请指定分区键列或表达式。")), {}});
    }

    if (driver == DatabaseKind::SQLServer) {
        if (spec.sqlServerFunctionName.trimmed().isEmpty() || spec.sqlServerSchemeName.trimmed().isEmpty()) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("SQL Server 分区表需要填写分区函数名和分区方案名。")), {}});
        }
    }

    QMap<QString, QString> colTypesByKey;
    QSet<QString> colKeys;
    for (const auto& c : draft.columns) {
        if (!c.name.trimmed().isEmpty()) {
            const QString k = canonCol(driver, c.name);
            colKeys.insert(k);
            colTypesByKey.insert(k, c.type);
        }
    }
    const QStringList partCols = extractPartitionKeyColumns(driver, spec);
    if (!draft.columns.isEmpty() && spec.strategy != PartitionStrategy::CustomRaw && !partCols.isEmpty()) {
        for (const QString& kc : partCols) {
            if (!colKeys.contains(canonCol(driver, kc))) {
                issues.append({PartitionValidationSeverity::Error,
                               quesail::trText(QStringLiteral("分区键字段不存在于表字段中：%1")).arg(kc), {}});
            }
        }
    }

    QString singleKeyCol;
    const bool isSinglePlainKey = isPlainSingleColumnKey(driver, spec, &singleKeyCol);
    const QString singleKeyType = isSinglePlainKey ? colTypesByKey.value(canonCol(driver, singleKeyCol)) : QString{};
    const ColTypeFamily singleKeyFamily = classifyColTypeFamily(singleKeyType);

    const bool isRange = (spec.strategy == PartitionStrategy::Range || spec.strategy == PartitionStrategy::RangeColumns ||
                          spec.strategy == PartitionStrategy::Interval);
    const bool isList = (spec.strategy == PartitionStrategy::List || spec.strategy == PartitionStrategy::ListColumns);

    if (!caps.usesChildTablePartitions && (isRange || isList) &&
        spec.strategy != PartitionStrategy::CustomRaw && spec.partitions.isEmpty()) {
        issues.append({PartitionValidationSeverity::Error,
                       quesail::trText(QStringLiteral("当前分区策略（%1）至少需要定义一个分区。"))
                           .arg(partitionStrategyLabel(spec.strategy)), {}});
    }

    if (isMySqlDdlEngine(driver) && isSinglePlainKey && singleKeyFamily != ColTypeFamily::Unknown &&
        singleKeyFamily != ColTypeFamily::Integer) {
        if (spec.strategy == PartitionStrategy::Range) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("MySQL 的 RANGE 分区仅支持整型表达式；字段 %1（%2）请改用 RANGE COLUMNS 或整型函数（如 YEAR()/TO_DAYS()）。"))
                               .arg(singleKeyCol, singleKeyType), {}});
        } else if (spec.strategy == PartitionStrategy::List) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("MySQL 的 LIST 分区仅支持整型表达式；字段 %1（%2）请改用 LIST COLUMNS。"))
                               .arg(singleKeyCol, singleKeyType), {}});
        }
    }

    QSet<QString> seenNames;
    bool seenCatchAll = false;
    QString firstCatchAllName;
    bool reportedMysqlRangeNonInt = false;
    bool reportedMysqlListNonInt = false;
    bool reportedTypeMismatch = false;

    bool hasPrevRangeUpper = false;
    QString prevRangeName;
    QString prevRangeRaw;
    ComparableBound prevRangeUpper;

    struct ParsedInterval {
        QString name;
        ComparableBound lower;
        ComparableBound upper;
    };
    QVector<ParsedInterval> pgIntervals;
    QHash<QString, QString> seenListValues;
    QHash<QPair<int, int>, QString> seenHashPairs;

    for (int i = 0; i < int(spec.partitions.size()); ++i) {
        const auto& p = spec.partitions.at(i);
        const QString nm = p.name.trimmed();
        if (nm.isEmpty()) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("第 %1 个分区名称不能为空。")).arg(i + 1), {}});
            continue;
        }
        const QString key = nm.toCaseFolded();
        if (seenNames.contains(key)) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("分区名称重复：%1")).arg(nm), {}});
        }
        seenNames.insert(key);

        const bool catchAll = isCatchAllItem(p);
        if (isRange && seenCatchAll && !catchAll) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("MAXVALUE / DEFAULT 兜底分区必须位于分区列表末尾（问题分区：%1）。")).arg(nm), {}});
        }
        if (catchAll) {
            if (seenCatchAll) {
                issues.append({PartitionValidationSeverity::Error,
                               quesail::trText(QStringLiteral("存在多个 MAXVALUE / DEFAULT 兜底分区：%1、%2。"))
                                   .arg(firstCatchAllName, nm), {}});
            } else {
                firstCatchAllName = nm;
            }
            seenCatchAll = true;
        }

        if (caps.usesChildTablePartitions && p.boundKind == PartitionBoundKind::RangeFromTo &&
            (p.lowerBound.trimmed().isEmpty() || p.upperBound.trimmed().isEmpty())) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("PostgreSQL 范围分区 %1 需要同时填写下界 FROM 和上界 TO。")).arg(nm), {}});
        }
        if (isList && !catchAll && p.listValues.trimmed().isEmpty() && p.rawBoundExpr.trimmed().isEmpty()) {
            issues.append({PartitionValidationSeverity::Error,
                           quesail::trText(QStringLiteral("列表分区 %1 需要填写枚举值列表。")).arg(nm), {}});
        }
        if (caps.usesChildTablePartitions && p.boundKind == PartitionBoundKind::HashModulus) {
            if (p.modulus < 1 || p.remainder < 0 || p.remainder >= p.modulus) {
                issues.append({PartitionValidationSeverity::Error,
                               quesail::trText(QStringLiteral("哈希分区 %1 的 MODULUS / REMAINDER 取值无效。")).arg(nm), {}});
            } else {
                const QPair<int, int> pairKey{p.modulus, p.remainder};
                const auto hit = seenHashPairs.constFind(pairKey);
                if (hit != seenHashPairs.cend()) {
                    issues.append({PartitionValidationSeverity::Error,
                                   quesail::trText(QStringLiteral("哈希分区 %1 与 %2 的 MODULUS/REMAINDER（%3/%4）重复。"))
                                       .arg(hit.value(), nm).arg(p.modulus).arg(p.remainder), {}});
                } else {
                    seenHashPairs.insert(pairKey, nm);
                }
            }
        }

        if (isRange && !catchAll) {
            if (caps.usesChildTablePartitions && p.boundKind == PartitionBoundKind::RangeFromTo) {
                const ComparableBound lb = parseComparableBound(p.lowerBound);
                const ComparableBound ub = parseComparableBound(p.upperBound);
                const auto cmp = compareBounds(lb, ub);
                if (cmp && *cmp >= 0) {
                    issues.append({PartitionValidationSeverity::Error,
                                   quesail::trText(QStringLiteral("范围分区 %1 的下界（%2）必须严格小于上界（%3）。"))
                                       .arg(nm, p.lowerBound.trimmed(), p.upperBound.trimmed()), {}});
                } else if (lb.kind != BoundValueKind::Empty && ub.kind != BoundValueKind::Empty) {
                    for (const auto& prevIv : pgIntervals) {
                        const auto c1 = compareBounds(lb, prevIv.upper);
                        const auto c2 = compareBounds(prevIv.lower, ub);
                        if (c1 && c2 && *c1 < 0 && *c2 < 0) {
                            issues.append({PartitionValidationSeverity::Error,
                                           quesail::trText(QStringLiteral("范围分区 %1 与 %2 的取值区间存在重叠。"))
                                               .arg(prevIv.name, nm), {}});
                            break;
                        }
                    }
                    pgIntervals.append({nm, lb, ub});
                }
                if (!reportedTypeMismatch && isSinglePlainKey) {
                    for (const QString& rawB : QStringList{p.lowerBound, p.upperBound}) {
                        const ComparableBound cb = parseComparableBound(rawB);
                        if ((singleKeyFamily == ColTypeFamily::Integer || singleKeyFamily == ColTypeFamily::Decimal) &&
                            (cb.kind == BoundValueKind::DateTime || cb.kind == BoundValueKind::QuotedString)) {
                            issues.append({PartitionValidationSeverity::Error,
                                           quesail::trText(QStringLiteral("分区 %1 的边界值（%2）为字符串/日期，与分区键字段 %3（%4）的数值类型不匹配。"))
                                               .arg(nm, rawB.trimmed(), singleKeyCol, singleKeyType), {}});
                            reportedTypeMismatch = true;
                            break;
                        }
                        if (singleKeyFamily == ColTypeFamily::Temporal && cb.kind == BoundValueKind::Number) {
                            issues.append({PartitionValidationSeverity::Error,
                                           quesail::trText(QStringLiteral("分区 %1 的边界值（%2）为纯数字，与分区键字段 %3（%4）的日期/时间类型不匹配。"))
                                               .arg(nm, rawB.trimmed(), singleKeyCol, singleKeyType), {}});
                            reportedTypeMismatch = true;
                            break;
                        }
                    }
                }
            } else if (p.boundKind == PartitionBoundKind::LessThan || !p.upperBound.trimmed().isEmpty()) {
                const QString rawUpper = p.upperBound.trimmed();
                if (rawUpper.isEmpty() && p.rawBoundExpr.trimmed().isEmpty()) {
                    issues.append({PartitionValidationSeverity::Error,
                                   quesail::trText(QStringLiteral("范围分区 %1 缺少上界定义。")).arg(nm), {}});
                } else if (!rawUpper.isEmpty()) {
                    const ComparableBound currUpper = parseComparableBound(rawUpper);
                    if (isMySqlDdlEngine(driver) && spec.strategy == PartitionStrategy::Range &&
                        !reportedMysqlRangeNonInt &&
                        (currUpper.kind == BoundValueKind::DateTime || currUpper.kind == BoundValueKind::QuotedString)) {
                        issues.append({PartitionValidationSeverity::Error,
                                       quesail::trText(QStringLiteral("MySQL 的 RANGE 分区上界必须为整数；分区 %1 的上界（%2）为字符串/日期，请改用 RANGE COLUMNS 或整数边界。"))
                                           .arg(nm, rawUpper), {}});
                        reportedMysqlRangeNonInt = true;
                    } else if (!reportedTypeMismatch && isSinglePlainKey) {
                        if ((singleKeyFamily == ColTypeFamily::Integer || singleKeyFamily == ColTypeFamily::Decimal) &&
                            (currUpper.kind == BoundValueKind::DateTime || currUpper.kind == BoundValueKind::QuotedString)) {
                            issues.append({PartitionValidationSeverity::Error,
                                           quesail::trText(QStringLiteral("分区 %1 的边界值（%2）为字符串/日期，与分区键字段 %3（%4）的数值类型不匹配。"))
                                               .arg(nm, rawUpper, singleKeyCol, singleKeyType), {}});
                            reportedTypeMismatch = true;
                        } else if (singleKeyFamily == ColTypeFamily::Temporal && currUpper.kind == BoundValueKind::Number) {
                            issues.append({PartitionValidationSeverity::Error,
                                           quesail::trText(QStringLiteral("分区 %1 的边界值（%2）为纯数字，与分区键字段 %3（%4）的日期/时间类型不匹配。"))
                                               .arg(nm, rawUpper, singleKeyCol, singleKeyType), {}});
                            reportedTypeMismatch = true;
                        }
                    }

                    if (hasPrevRangeUpper) {
                        const auto cmp = compareBounds(currUpper, prevRangeUpper);
                        if (cmp && *cmp == 0) {
                            issues.append({PartitionValidationSeverity::Error,
                                           quesail::trText(QStringLiteral("范围分区 %1 与前一个分区 %2 的上界重复（%3），RANGE 分区上界必须严格递增。"))
                                               .arg(nm, prevRangeName, rawUpper), {}});
                        } else if (cmp && *cmp < 0) {
                            issues.append({PartitionValidationSeverity::Error,
                                           quesail::trText(QStringLiteral("范围分区 %1 的上界（%2）不大于前一个分区 %3 的上界（%4），RANGE 分区上界必须严格递增。"))
                                               .arg(nm, rawUpper, prevRangeName, prevRangeRaw), {}});
                        }
                    }
                    hasPrevRangeUpper = true;
                    prevRangeName = nm;
                    prevRangeRaw = rawUpper;
                    prevRangeUpper = currUpper;
                }
            }
        }

        if (isList && !catchAll && !p.listValues.trimmed().isEmpty()) {
            const QStringList vals = splitListValuesCsv(p.listValues);
            for (const QString& rawV : vals) {
                const QString normV = rawV.simplified().toCaseFolded();
                const auto hit = seenListValues.constFind(normV);
                if (hit != seenListValues.cend()) {
                    issues.append({PartitionValidationSeverity::Error,
                                   quesail::trText(QStringLiteral("列表分区 %1 与 %2 包含重复取值：%3。"))
                                       .arg(hit.value(), nm, rawV), {}});
                } else {
                    seenListValues.insert(normV, nm);
                }
                if (isMySqlDdlEngine(driver) && spec.strategy == PartitionStrategy::List &&
                    !reportedMysqlListNonInt && !isBareIntegerLiteral(rawV)) {
                    issues.append({PartitionValidationSeverity::Error,
                                   quesail::trText(QStringLiteral("MySQL 的 LIST 分区取值必须为整数；分区 %1 包含非整数值（%2），请改用 LIST COLUMNS。"))
                                       .arg(nm, rawV), {}});
                    reportedMysqlListNonInt = true;
                }
            }
        }
    }

    if (caps.requiresPartitionKeyInUniqueIndexes && !partCols.isEmpty()) {
        QSet<QString> pkSet;
        for (const auto& c : draft.columns) {
            if (c.primaryKey > 0)
                pkSet.insert(canonCol(driver, c.name));
        }
        if (!pkSet.isEmpty()) {
            QStringList missing;
            for (const QString& kc : partCols) {
                if (!pkSet.contains(canonCol(driver, kc)))
                    missing.append(kc);
            }
            if (!missing.isEmpty()) {
                issues.append({PartitionValidationSeverity::Error,
                               quesail::trText(QStringLiteral("主键必须包含全部分区键列，当前缺失：%1"))
                                   .arg(missing.join(QStringLiteral(", "))),
                               missing});
            }
        }
        for (const auto& obj : draft.objects) {
            if (obj.kind != TableObjectKind::Index || !obj.unique)
                continue;
            QSet<QString> ukSet;
            const QStringList ukCols = !obj.columns.isEmpty()
                ? obj.columns
                : extractIndexKeyColumnNames(obj.expression, driver);
            for (const QString& uc : ukCols)
                ukSet.insert(canonCol(driver, uc));
            if (ukSet.isEmpty())
                continue;
            QStringList missing;
            for (const QString& kc : partCols) {
                if (!ukSet.contains(canonCol(driver, kc)))
                    missing.append(kc);
            }
            if (!missing.isEmpty()) {
                issues.append({PartitionValidationSeverity::Error,
                               quesail::trText(QStringLiteral("唯一索引 %1 必须包含分区键列：%2"))
                                   .arg(obj.name, missing.join(QStringLiteral(", "))),
                               {}});
            }
        }
    }
    return issues;
}

QString buildCreateTablePartitionClause(const ConnectionProfile& p, const TableDefinition& after) {
    const auto& spec = after.partitionSpec;
    if (!spec.enabled)
        return {};
    const DatabaseKind d = p.driver;
    if (spec.strategy == PartitionStrategy::CustomRaw && !spec.rawPartitionClause.trimmed().isEmpty())
        return QLatin1Char(' ') + spec.rawPartitionClause.trimmed();

    const QString keyExpr = effectiveKeyExpression(d, spec, after.columns);
    if (d == DatabaseKind::SQLServer) {
        if (spec.sqlServerSchemeName.trimmed().isEmpty() || keyExpr.isEmpty())
            return {};
        QString rawKeyCol;
        if (!spec.keyColumns.isEmpty()) {
            rawKeyCol = spec.keyColumns.first().trimmed();
        } else {
            QStringList plainCols;
            if (parsePlainColumnList(d, spec.keyExpression, &plainCols) && !plainCols.isEmpty())
                rawKeyCol = plainCols.first();
            else
                rawKeyCol = unquoteIdent(spec.keyExpression);
        }
        const QString resolvedCol = resolveColumnCasing(rawKeyCol, after.columns);
        return QStringLiteral(" ON %1(%2)")
            .arg(quoteIdentifier(spec.sqlServerSchemeName.trimmed(), d), quoteIdentifier(resolvedCol, d));
    }

    if (keyExpr.isEmpty())
        return {};

    if (isPgDdlEngine(d)) {
        return QStringLiteral(" PARTITION BY %1 (%2)").arg(partitionStrategyKey(spec.strategy), keyExpr);
    }

    if (isMySqlDdlEngine(d)) {
        QString out = QStringLiteral("\nPARTITION BY %1 (%2)").arg(partitionStrategyKey(spec.strategy), keyExpr);
        if (spec.subpartitionStrategy != PartitionStrategy::None) {
            const QString subKey = effectiveSubKeyExpression(d, spec, after.columns);
            if (!subKey.isEmpty()) {
                out += QStringLiteral("\nSUBPARTITION BY %1 (%2)")
                           .arg(partitionStrategyKey(spec.subpartitionStrategy), subKey);
                if (spec.subpartitionCount > 0)
                    out += QStringLiteral("\nSUBPARTITIONS %1").arg(spec.subpartitionCount);
            }
        }
        const bool isHashOrKey = (spec.strategy == PartitionStrategy::Hash ||
                                  spec.strategy == PartitionStrategy::LinearHash ||
                                  spec.strategy == PartitionStrategy::Key ||
                                  spec.strategy == PartitionStrategy::LinearKey);
        if (spec.partitions.isEmpty()) {
            if (isHashOrKey && spec.hashPartitionCount > 0)
                out += QStringLiteral("\nPARTITIONS %1").arg(spec.hashPartitionCount);
            return out;
        }
        if (isHashOrKey && spec.hashPartitionCount > 0) {
            bool anyCustom = false;
            for (const auto& item : spec.partitions) {
                if (!item.tablespace.trimmed().isEmpty() || !item.comment.trimmed().isEmpty()) {
                    anyCustom = true;
                    break;
                }
            }
            if (!anyCustom) {
                out += QStringLiteral("\nPARTITIONS %1").arg(spec.hashPartitionCount);
                return out;
            }
        }
        QStringList defs;
        for (const auto& item : spec.partitions) {
            if (!item.name.trimmed().isEmpty())
                defs.append(buildMySqlPartitionDefLine(d, spec.strategy, item));
        }
        if (!defs.isEmpty())
            out += QStringLiteral("\n(\n%1\n)").arg(defs.join(QStringLiteral(",\n")));
        return out;
    }

    if (isOracleOrDmDdlEngine(d)) {
        const PartitionStrategy baseStrategy = (spec.strategy == PartitionStrategy::Interval)
            ? PartitionStrategy::Range
            : spec.strategy;
        QString out = QStringLiteral("\nPARTITION BY %1 (%2)").arg(partitionStrategyKey(baseStrategy), keyExpr);
        if (!spec.intervalExpression.trimmed().isEmpty())
            out += QStringLiteral("\nINTERVAL (%1)").arg(spec.intervalExpression.trimmed());
        if (spec.subpartitionStrategy != PartitionStrategy::None) {
            const QString subKey = effectiveSubKeyExpression(d, spec, after.columns);
            if (!subKey.isEmpty()) {
                out += QStringLiteral("\nSUBPARTITION BY %1 (%2)")
                           .arg(partitionStrategyKey(spec.subpartitionStrategy), subKey);
            }
        }
        if (spec.partitions.isEmpty()) {
            if (baseStrategy == PartitionStrategy::Hash && spec.hashPartitionCount > 0)
                out += QStringLiteral("\nPARTITIONS %1").arg(spec.hashPartitionCount);
            return out;
        }
        QStringList defs;
        for (const auto& item : spec.partitions) {
            if (!item.name.trimmed().isEmpty())
                defs.append(buildOraclePartitionDefLine(d, baseStrategy, item));
        }
        if (!defs.isEmpty())
            out += QStringLiteral("\n(\n%1\n)").arg(defs.join(QStringLiteral(",\n")));
        return out;
    }

    return {};
}

QStringList buildPreCreateTablePartitionSql(const ConnectionProfile& p, const TableDefinition& after) {
    QStringList out;
    if (p.driver != DatabaseKind::SQLServer || !after.partitionSpec.enabled)
        return out;
    const auto& spec = after.partitionSpec;
    if (spec.sqlServerFunctionName.trimmed().isEmpty() || spec.sqlServerSchemeName.trimmed().isEmpty() ||
        spec.sqlServerBoundaryType.trimmed().isEmpty()) {
        return out;
    }
    QStringList bounds;
    for (const auto& item : spec.partitions) {
        const QString ub = item.upperBound.trimmed();
        if (!ub.isEmpty() && ub.compare(QStringLiteral("MAXVALUE"), Qt::CaseInsensitive) != 0)
            bounds.append(ub);
    }
    if (bounds.isEmpty())
        return out;
    const QString side = spec.sqlServerRangeSide == SqlServerRangeSide::Left
        ? QStringLiteral("LEFT")
        : QStringLiteral("RIGHT");
    const QString pf = quoteIdentifier(spec.sqlServerFunctionName.trimmed(), p.driver);
    const QString ps = quoteIdentifier(spec.sqlServerSchemeName.trimmed(), p.driver);
    out.append(QStringLiteral("CREATE PARTITION FUNCTION %1 (%2) AS RANGE %3 FOR VALUES (%4)")
                   .arg(pf, spec.sqlServerBoundaryType.trimmed(), side, bounds.join(QStringLiteral(", "))));
    if (int(spec.sqlServerFilegroups.size()) >= int(bounds.size()) + 1) {
        QStringList fgs;
        for (const QString& fg : spec.sqlServerFilegroups)
            fgs.append(quoteIdentifier(fg.trimmed(), p.driver));
        out.append(QStringLiteral("CREATE PARTITION SCHEME %1 AS PARTITION %2 TO (%3)")
                       .arg(ps, pf, fgs.join(QStringLiteral(", "))));
    } else {
        const QString fg = !spec.sqlServerFilegroups.isEmpty() && !spec.sqlServerFilegroups.first().trimmed().isEmpty()
            ? spec.sqlServerFilegroups.first().trimmed()
            : QStringLiteral("PRIMARY");
        out.append(QStringLiteral("CREATE PARTITION SCHEME %1 AS PARTITION %2 ALL TO (%3)")
                       .arg(ps, pf, quoteIdentifier(fg, p.driver)));
    }
    return out;
}

QStringList buildPostCreateTablePartitionSql(const ConnectionProfile& p, const TableDefinition& after) {
    QStringList out;
    if (!isPgDdlEngine(p.driver) || !after.partitionSpec.enabled)
        return out;
    for (const auto& item : after.partitionSpec.partitions) {
        if (item.name.trimmed().isEmpty())
            continue;
        PartitionOpRequest req;
        req.op = PartitionOpKind::Add;
        req.schema = after.node.schema;
        req.tableName = after.node.object;
        req.partitionName = item.name;
        req.targetSchema = item.schema.isEmpty() ? after.node.schema : item.schema;
        req.boundKind = item.boundKind;
        req.lowerBound = item.lowerBound;
        req.upperBound = item.upperBound;
        req.listValues = item.listValues;
        req.modulus = item.modulus;
        req.remainder = item.remainder;
        req.rawClause = item.rawBoundExpr;
        req.tablespace = item.tablespace;
        req.comment = item.comment;
        QString err;
        const auto stmts = buildPartitionOpSql(p.driver, req, &err);
        if (!err.isEmpty())
            throw std::runtime_error(err.toStdString());
        for (const QString& s : stmts)
            out.append(stripTrailingSemi(s));
    }
    return out;
}

QStringList buildAlterTablePartitionSql(const ConnectionProfile& p,
                                        const TableDefinition& before,
                                        const TableDefinition& after) {
    if (before.partitionSpec == after.partitionSpec)
        return {};
    const DatabaseKind d = p.driver;
    const QString tbl = qualifyTbl(d, after.node);
    const auto& b = before.partitionSpec;
    const auto& a = after.partitionSpec;

    if (!b.enabled && a.enabled) {
        if (isMySqlDdlEngine(d))
            return QStringList{QStringLiteral("ALTER TABLE %1%2").arg(tbl, buildCreateTablePartitionClause(p, after))};
        if (d == DatabaseKind::Oracle || d == DatabaseKind::OceanBaseOracle)
            return QStringList{QStringLiteral("ALTER TABLE %1 MODIFY%2 ONLINE").arg(tbl, buildCreateTablePartitionClause(p, after))};
        if (d == DatabaseKind::Dameng)
            return QStringList{QStringLiteral("ALTER TABLE %1 MODIFY%2").arg(tbl, buildCreateTablePartitionClause(p, after))};
        throw std::runtime_error(
            quesail::trText(QStringLiteral("当前数据库不支持将普通表在线转换为分区表，请通过数据迁移或重建表完成。")).toStdString());
    }

    if (b.enabled && !a.enabled) {
        if (isMySqlDdlEngine(d))
            return QStringList{QStringLiteral("ALTER TABLE %1 REMOVE PARTITIONING").arg(tbl)};
        throw std::runtime_error(
            quesail::trText(QStringLiteral("当前数据库不支持在线移除表分区定义，请通过数据迁移或重建表完成。")).toStdString());
    }

    if (!sameStrategyAndKey(d, b, a, before.columns, after.columns)) {
        if (isMySqlDdlEngine(d))
            return QStringList{QStringLiteral("ALTER TABLE %1%2").arg(tbl, buildCreateTablePartitionClause(p, after))};
        throw std::runtime_error(
            quesail::trText(QStringLiteral("修改已有表的分区策略或分区键需要重建表，请使用迁移或克隆工具。")).toStdString());
    }

    QStringList stmts;
    const QString schema = isMySqlDdlEngine(d)
        ? (after.node.database.isEmpty() ? after.node.schema : after.node.database)
        : after.node.schema;

    // MySQL HASH/KEY count adjustment when no explicit item diff is present
    const bool isHashOrKey = (a.strategy == PartitionStrategy::Hash || a.strategy == PartitionStrategy::LinearHash ||
                              a.strategy == PartitionStrategy::Key || a.strategy == PartitionStrategy::LinearKey);
    if (isMySqlDdlEngine(d) && isHashOrKey && b.hashPartitionCount != a.hashPartitionCount &&
        b.partitions == a.partitions) {
        const int delta = a.hashPartitionCount - b.hashPartitionCount;
        if (delta > 0)
            return QStringList{QStringLiteral("ALTER TABLE %1 ADD PARTITION PARTITIONS %2").arg(tbl).arg(delta)};
        if (delta < 0)
            return QStringList{QStringLiteral("ALTER TABLE %1 COALESCE PARTITION %2").arg(tbl).arg(-delta)};
    }

    QMap<QString, TablePartitionItem> beforeByName;
    for (const auto& item : b.partitions) {
        const QString key = item.originalName.isEmpty() ? item.name : item.originalName;
        if (!key.isEmpty())
            beforeByName.insert(key, item);
    }

    QSet<QString> keptOriginals;
    for (const auto& item : a.partitions) {
        if (!item.originalName.isEmpty() && beforeByName.contains(item.originalName))
            keptOriginals.insert(item.originalName);
    }

    // 1. Drops
    for (auto it = beforeByName.constBegin(); it != beforeByName.constEnd(); ++it) {
        if (keptOriginals.contains(it.key()))
            continue;
        PartitionOpRequest req;
        req.op = PartitionOpKind::Drop;
        req.schema = schema;
        req.tableName = after.node.object;
        req.partitionName = it.value().name;
        req.targetSchema = it.value().schema.isEmpty() ? schema : it.value().schema;
        req.updateGlobalIndexes = true;
        QString err;
        const auto s = buildPartitionOpSql(d, req, &err);
        if (!err.isEmpty())
            throw std::runtime_error(err.toStdString());
        for (const QString& line : s)
            stmts.append(stripTrailingSemi(line));
    }

    // 2. Adds & Modifications
    for (const auto& item : a.partitions) {
        if (item.originalName.isEmpty() || !beforeByName.contains(item.originalName)) {
            PartitionOpRequest req;
            req.op = PartitionOpKind::Add;
            req.schema = schema;
            req.tableName = after.node.object;
            req.partitionName = item.name;
            req.targetSchema = item.schema.isEmpty() ? schema : item.schema;
            req.boundKind = item.boundKind;
            req.lowerBound = item.lowerBound;
            req.upperBound = item.upperBound;
            req.listValues = item.listValues;
            req.modulus = item.modulus;
            req.remainder = item.remainder;
            req.rawClause = item.rawBoundExpr;
            req.tablespace = item.tablespace;
            req.comment = item.comment;
            QString err;
            const auto s = buildPartitionOpSql(d, req, &err);
            if (!err.isEmpty())
                throw std::runtime_error(err.toStdString());
            for (const QString& line : s)
                stmts.append(stripTrailingSemi(line));
            continue;
        }

        const auto& old = beforeByName.value(item.originalName);
        const bool commentChanged = (old.comment.trimmed() != item.comment.trimmed());
        if (!sameBound(old, item) || (isMySqlDdlEngine(d) && commentChanged)) {
            if (isMySqlDdlEngine(d)) {
                PartitionOpRequest req;
                req.op = PartitionOpKind::Reorganize;
                req.schema = schema;
                req.tableName = after.node.object;
                req.partitionName = old.name;
                req.rawClause = buildMySqlPartitionDefLine(d, a.strategy, item).trimmed();
                QString err;
                const auto s = buildPartitionOpSql(d, req, &err);
                if (!err.isEmpty())
                    throw std::runtime_error(err.toStdString());
                for (const QString& line : s)
                    stmts.append(stripTrailingSemi(line));
            } else if (isPgDdlEngine(d)) {
                PartitionOpRequest detach;
                detach.op = PartitionOpKind::Detach;
                detach.schema = schema;
                detach.tableName = after.node.object;
                detach.partitionName = old.name;
                detach.targetSchema = old.schema.isEmpty() ? schema : old.schema;
                PartitionOpRequest attach;
                attach.op = PartitionOpKind::Attach;
                attach.schema = schema;
                attach.tableName = after.node.object;
                attach.partitionName = item.name;
                attach.targetTableName = old.name;
                attach.targetSchema = item.schema.isEmpty() ? schema : item.schema;
                attach.boundKind = item.boundKind;
                attach.lowerBound = item.lowerBound;
                attach.upperBound = item.upperBound;
                attach.listValues = item.listValues;
                attach.modulus = item.modulus;
                attach.remainder = item.remainder;
                attach.rawClause = item.rawBoundExpr;
                QString err;
                const auto ds = buildPartitionOpSql(d, detach, &err);
                if (!err.isEmpty())
                    throw std::runtime_error(err.toStdString());
                const auto as = buildPartitionOpSql(d, attach, &err);
                if (!err.isEmpty())
                    throw std::runtime_error(err.toStdString());
                for (const QString& line : ds)
                    stmts.append(stripTrailingSemi(line));
                for (const QString& line : as)
                    stmts.append(stripTrailingSemi(line));
            } else {
                throw std::runtime_error(
                    quesail::trText(QStringLiteral("修改分区 %1 的边界请使用「分区管理」中的拆分或合并操作。"))
                        .arg(old.name)
                        .toStdString());
            }
        } else if (old.tablespace.trimmed() != item.tablespace.trimmed() && !item.tablespace.trimmed().isEmpty()) {
            PartitionOpRequest req;
            req.op = PartitionOpKind::MoveTablespace;
            req.schema = schema;
            req.tableName = after.node.object;
            req.partitionName = item.name;
            req.targetSchema = item.schema.isEmpty() ? schema : item.schema;
            req.tablespace = item.tablespace;
            req.updateGlobalIndexes = true;
            QString err;
            const auto s = buildPartitionOpSql(d, req, &err);
            if (!err.isEmpty())
                throw std::runtime_error(err.toStdString());
            for (const QString& line : s)
                stmts.append(stripTrailingSemi(line));
        }
        if (isPgDdlEngine(d) && commentChanged) {
            const QString childSchema = item.schema.isEmpty() ? schema : item.schema;
            const QString childQual = childSchema.trimmed().isEmpty()
                ? quoteIdentifier(item.name.trimmed(), d)
                : quoteIdentifier(childSchema.trimmed(), d) + QLatin1Char('.') + quoteIdentifier(item.name.trimmed(), d);
            QString cmt = item.comment.trimmed();
            if (cmt.isEmpty()) {
                stmts.append(QStringLiteral("COMMENT ON TABLE %1 IS NULL").arg(childQual));
            } else {
                cmt.replace(QLatin1Char('\''), QStringLiteral("''"));
                stmts.append(QStringLiteral("COMMENT ON TABLE %1 IS '%2'").arg(childQual, cmt));
            }
        }
    }
    return stmts;
}

} // namespace quesail

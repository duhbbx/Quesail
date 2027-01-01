// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_generation_unique.hpp"

#include "data_generation_conflict.hpp"
#include "quesail/data_edit.hpp"

#include <QRegularExpression>
#include <algorithm>

namespace quesail::generation {
namespace {

constexpr int kBaselineRowLimit = 50000;
constexpr qsizetype kBaselineBytesLimit = 8 * 1024 * 1024;

bool isCaseInsensitiveIdentifierDriver(DatabaseKind driver) {
    return driver == DatabaseKind::SQLite || isMySqlFamily(driver) || driver == DatabaseKind::SQLServer;
}

int resolveColumnIndex(const TableDefinition& table, const QString& name, DatabaseKind driver) {
    const Qt::CaseSensitivity cs = isCaseInsensitiveIdentifierDriver(driver)
        ? Qt::CaseInsensitive : Qt::CaseSensitive;
    for (int i = 0; i < int(table.columns.size()); ++i) {
        if (table.columns.at(i).name.compare(name, cs) == 0)
            return i;
    }
    return -1;
}

QVector<int> resolveObjectColumns(const TableDefinition& table, const TableObject& obj, DatabaseKind driver) {
    QStringList cols = obj.columns;
    if (cols.isEmpty() && !obj.expression.isEmpty()) {
        try {
            cols = parseIdentifierList(obj.expression, driver);
        } catch (const std::exception&) {
            return {};
        }
    }
    QVector<int> out;
    out.reserve(cols.size());
    for (const QString& col : cols) {
        const int idx = resolveColumnIndex(table, col, driver);
        if (idx < 0)
            return {};
        out.append(idx);
    }
    return out;
}

bool containsSameColumns(const QVector<UniqueKeySpec>& keys, const QVector<int>& cols) {
    for (const auto& k : keys) {
        if (k.columns == cols)
            return true;
    }
    return false;
}

QString boundedSelectSql(DatabaseKind driver,
                         const QString& selectCols,
                         const QString& tableName,
                         const QString& whereClause,
                         int limit) {
    const QString lim = QString::number(limit);
    const QString where = whereClause.isEmpty() ? QString{} : (QStringLiteral(" WHERE ") + whereClause);
    if (driver == DatabaseKind::SQLServer)
        return QStringLiteral("SELECT TOP (") + lim + QStringLiteral(") ") + selectCols +
               QStringLiteral(" FROM ") + tableName + where;
    QString sql = QStringLiteral("SELECT ") + selectCols + QStringLiteral(" FROM ") + tableName + where;
    if (usesOracleSql(driver) || usesSchemaOnlyJdbc(driver))
        return QStringLiteral("SELECT * FROM (") + sql + QStringLiteral(") WHERE ROWNUM <= ") + lim;
    return sql + QStringLiteral(" LIMIT ") + lim;
}

bool isSafeUniqueTextCandidate(const FieldType& type) {
    return type.family == Family::Text;
}

int utf8CodePointLength(const QString& s) {
    return int(s.toUtf8().size());
}

} // namespace

QVector<UniqueKeySpec> collectUniqueKeys(const TableDefinition& table, DatabaseKind driver) {
    QVector<UniqueKeySpec> out;
    const auto pk = primaryKeyColumns(table);
    if (!pk.isEmpty()) {
        UniqueKeySpec spec;
        spec.name = table.primaryKeyName.isEmpty() ? QStringLiteral("PRIMARY") : table.primaryKeyName;
        spec.columns = pk;
        spec.primaryKey = true;
        spec.nullsNotDistinct = true;
        out.append(std::move(spec));
    }
    for (const auto& obj : table.objects) {
        if (obj.kind != TableObjectKind::Index || !obj.unique || !obj.enabled || !obj.predicate.isEmpty())
            continue;
        const auto cols = resolveObjectColumns(table, obj, driver);
        if (cols.isEmpty() || containsSameColumns(out, cols))
            continue;
        UniqueKeySpec spec;
        spec.name = obj.name.isEmpty() ? QStringLiteral("UNIQUE") : obj.name;
        spec.columns = cols;
        spec.primaryKey = false;
        spec.nullsNotDistinct = obj.nullsNotDistinct || driver == DatabaseKind::SQLServer;
        out.append(std::move(spec));
    }
    return out;
}

QSet<int> singleColumnUniqueFields(const QVector<UniqueKeySpec>& keys) {
    QSet<int> out;
    for (const auto& k : keys) {
        if (int(k.columns.size()) == 1)
            out.insert(k.columns.at(0));
    }
    return out;
}

QSet<int> anyUniqueFields(const QVector<UniqueKeySpec>& keys) {
    QSet<int> out;
    for (const auto& k : keys) {
        for (int idx : k.columns)
            out.insert(idx);
    }
    return out;
}

QString suggestUniqueSeriesTemplate(const TableColumn& column, const FieldType& type) {
    const QString name = column.name.toLower();
    const int width = type.width;
    const bool isEmail = name.contains(QStringLiteral("email")) || name.contains(QStringLiteral("mail")) ||
                         name.contains(QStringLiteral("邮箱"));
    if (isEmail && (width == 0 || width >= 20))
        return QStringLiteral("user_{n}@example.com");

    const bool isPhone = name.contains(QStringLiteral("phone")) || name.contains(QStringLiteral("mobile")) ||
                         name.contains(QStringLiteral("tel")) || name.contains(QStringLiteral("手机"));
    if (isPhone && (width == 0 || width >= 11))
        return QStringLiteral("138000{n}");

    QString prefix = QStringLiteral("u_");
    if (name.contains(QStringLiteral("code")) || name.contains(QStringLiteral("no")) ||
        name.contains(QStringLiteral("num")) || name.contains(QStringLiteral("sn"))) {
        prefix = QStringLiteral("code_");
    } else if (name.contains(QStringLiteral("name")) || name.contains(QStringLiteral("user"))) {
        prefix = QStringLiteral("name_");
    }
    if (width > 0) {
        const int reservedDigits = width <= 6 ? 4 : 6;
        const int maxPrefix = std::max(0, width - reservedDigits);
        if (maxPrefix == 0)
            return QString{};
        if (int(prefix.size()) > maxPrefix)
            prefix = prefix.left(maxPrefix);
    }
    return prefix;
}

void applyUniqueRuleDefaults(const TableDefinition& table,
                             DatabaseKind driver,
                             const QSet<int>& skipColumns,
                             QJsonObject& rules) {
    const auto keys = collectUniqueKeys(table, driver);
    const auto singleUnique = singleColumnUniqueFields(keys);
    for (int colIdx : singleUnique) {
        if (skipColumns.contains(colIdx) || colIdx < 0 || colIdx >= int(table.columns.size()))
            continue;
        const auto& col = table.columns.at(colIdx);
        if (readOnlyColumn(col) || !col.defaultExpression.isEmpty())
            continue;
        const auto type = fieldType(col, driver);
        const auto existing = rules.value(col.name).toObject();
        const QString existingKind = existing.value(QLatin1String("kind")).toString();
        if (existingKind == QLatin1String("default") || existingKind == QLatin1String("foreign") ||
            existingKind == QLatin1String("sequence")) {
            continue;
        }
        if (type.family == Family::Integer || (type.family == Family::Decimal && decimalScale(type) == 0)) {
            rules.insert(col.name, QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("sequence")},
                {QStringLiteral("value"), QStringLiteral("auto")}
            });
        } else if (type.family == Family::Uuid) {
            rules.insert(col.name, QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("auto")},
                {QStringLiteral("value"), QStringLiteral("uuid")}
            });
        } else if (isSafeUniqueTextCandidate(type)) {
            const QString tmpl = suggestUniqueSeriesTemplate(col, type);
            rules.insert(col.name, QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("series")},
                {QStringLiteral("value"), tmpl}
            });
        }
    }
}

QString formatSeriesValue(const QString& pattern, qint64 seqNumber, const FieldType& type) {
    const QString seq = QString::number(seqNumber);
    const bool hasPlaceholder = pattern.contains(QLatin1String("{n}"));
    QString out = hasPlaceholder ? QString(pattern).replace(QLatin1String("{n}"), seq)
                                 : (pattern + seq);
    if (type.width > 0) {
        const auto measure = [&](const QString& s) {
            return type.widthInBytes ? utf8CodePointLength(s) : int(s.size());
        };
        if (measure(out) > type.width) {
            if (hasPlaceholder) {
                const int at = pattern.indexOf(QLatin1String("{n}"));
                QString prefix = pattern.left(at);
                QString suffix = pattern.mid(at + 3);
                while (!prefix.isEmpty() && measure(prefix + seq + suffix) > type.width)
                    prefix.chop(1);
                while (!suffix.isEmpty() && measure(prefix + seq + suffix) > type.width)
                    suffix.chop(1);
                out = prefix + seq + suffix;
            } else {
                QString prefix = pattern;
                while (!prefix.isEmpty() && measure(prefix + seq) > type.width)
                    prefix.chop(1);
                out = prefix + seq;
            }
            if (measure(out) > type.width)
                out = seq.right(type.width);
        }
    }
    return out;
}

qint64 querySeriesStartOffset(Database& db,
                              const ConnectionProfile& profile,
                              const TableDefinition& table,
                              const TableColumn& column,
                              const QString& pattern,
                              const Cancellation& cancel,
                              bool inTransaction) {
    if (cancel && cancel->load())
        return 1;
    const QString tableName = tableQualifiedName(profile, table.node);
    const QString colIdent = quoteIdentifier(column.name, profile.driver);
    const bool hasPlaceholder = pattern.contains(QLatin1String("{n}"));
    const QString prefix = hasPlaceholder ? pattern.left(pattern.indexOf(QLatin1String("{n}"))) : pattern;
    const QString suffix = hasPlaceholder ? pattern.mid(pattern.indexOf(QLatin1String("{n}")) + 3) : QString{};

    const QString sql = boundedSelectSql(profile.driver, colIdent, tableName,
                                         colIdent + QStringLiteral(" IS NOT NULL"), kBaselineRowLimit);
    QueryLimits limits;
    limits.maxRows = kBaselineRowLimit;
    limits.maxBytes = 4 * 1024 * 1024;
    ScopedGenerationSavepoint sp(db, profile.driver, QStringLiteral("qg_pre"),
                                 inTransaction && requiresSavepointOnStatementError(profile.driver), cancel);
    const bool spArmed = sp.isArmed();
    QueryResult res;
    try {
        res = db.execute(sql, limits, cancel);
    } catch (const std::exception& e) {
        if (cancel && cancel->load())
            res.cancelled = true;
        else
            res.error = QString::fromUtf8(e.what());
    }
    if (res.cancelled) {
        sp.rollback();
        return 1;
    }
    if (!res.error.isEmpty()) {
        sp.rollback();
        if (!spArmed && inTransaction && requiresSavepointOnStatementError(profile.driver))
            fail(res.error);
        return 1;
    }
    sp.release();

    qint64 maxFound = 0;
    for (const auto& row : res.rows) {
        if (row.isEmpty()) continue;
        const QString val = row.at(0).toString();
        QString numPart;
        if (hasPlaceholder) {
            if (val.startsWith(prefix) && val.endsWith(suffix) &&
                int(val.size()) >= int(prefix.size()) + int(suffix.size())) {
                numPart = val.mid(int(prefix.size()),
                                  int(val.size()) - int(prefix.size()) - int(suffix.size()));
            }
        } else if (val.startsWith(prefix)) {
            numPart = val.mid(int(prefix.size()));
        } else {
            continue;
        }
        bool ok = false;
        const qint64 n = numPart.toLongLong(&ok);
        if (ok && n > maxFound)
            maxFound = n;
    }
    if (maxFound == 0 && res.truncated)
        return qint64(res.rows.size()) + 1;
    return maxFound > 0 && maxFound < std::numeric_limits<qint64>::max() ? (maxFound + 1) : 1;
}

CompositeUniqueTracker::CompositeUniqueTracker(QVector<UniqueKeySpec> keys,
                                               DatabaseKind driver,
                                               qsizetype maxBytes)
    : keys_(std::move(keys)), seen_(keys_.size()), driver_(driver), maxBytes_(maxBytes) {}

bool CompositeUniqueTracker::hasCompositeKeys() const {
    for (const auto& k : keys_) {
        if (int(k.columns.size()) > 1)
            return true;
    }
    return false;
}

QString CompositeUniqueTracker::tupleKey(const UniqueKeySpec& spec,
                                         const QVector<QVariant>& row,
                                         bool& skipNull) const {
    skipNull = false;
    QString key;
    const bool foldCase = isCaseInsensitiveIdentifierDriver(driver_) &&
                          driver_ != DatabaseKind::SQLite;
    for (int colIdx : spec.columns) {
        if (colIdx < 0 || colIdx >= int(row.size())) {
            skipNull = true;
            return {};
        }
        const auto& val = row.at(colIdx);
        if (!val.isValid() || val.isNull()) {
            if (!spec.nullsNotDistinct) {
                skipNull = true;
                return {};
            }
            key += QStringLiteral("N;");
            continue;
        }
        const QString text = foldCase ? val.toString().toCaseFolded() : val.toString();
        key += QStringLiteral("V") + QString::number(int(text.size())) + QLatin1Char(':') + text + QLatin1Char(';');
    }
    return key;
}

bool CompositeUniqueTracker::contains(const QVector<QVariant>& row, int* conflictKeyIndex) const {
    for (int i = 0; i < int(keys_.size()); ++i) {
        bool skipNull = false;
        const QString key = tupleKey(keys_.at(i), row, skipNull);
        if (skipNull)
            continue;
        if (seen_.at(i).contains(key)) {
            if (conflictKeyIndex)
                *conflictKeyIndex = i;
            return true;
        }
    }
    return false;
}

bool CompositeUniqueTracker::record(const QVector<QVariant>& row) {
    bool ok = true;
    for (int i = 0; i < int(keys_.size()); ++i) {
        bool skipNull = false;
        const QString key = tupleKey(keys_.at(i), row, skipNull);
        if (skipNull || seen_.at(i).contains(key))
            continue;
        const qsizetype cost = qsizetype(key.size()) * 2 + 80;
        if (usedBytes_ + cost > maxBytes_) {
            baselineIncomplete_ = true;
            ok = false;
            continue;
        }
        usedBytes_ += cost;
        seen_[i].insert(key);
    }
    return ok;
}

void CompositeUniqueTracker::preloadExistingBaselines(Database& db,
                                                      const ConnectionProfile& profile,
                                                      const TableDefinition& table,
                                                      const QVector<int>& activeFieldIndices,
                                                      const QSet<int>& sequenceAutoColumns,
                                                      const Cancellation& cancel,
                                                      bool inTransaction) {
    if (keys_.isEmpty())
        return;
    QSet<int> activeSet;
    for (int idx : activeFieldIndices)
        activeSet.insert(idx);

    const QString tableName = tableQualifiedName(profile, table.node);
    qsizetype bytesBudget = std::min<qsizetype>(kBaselineBytesLimit, maxBytes_ / 2);
    for (int kIdx = 0; kIdx < int(keys_.size()); ++kIdx) {
        if (cancel && cancel->load())
            return;
        const auto& spec = keys_.at(kIdx);
        // Skip keys whose columns are entirely server-omitted (e.g. auto-increment PK)
        // or single-column sequence:auto already queried via SELECT MAX().
        bool anyActive = false;
        for (int colIdx : spec.columns) {
            if (activeSet.contains(colIdx))
                anyActive = true;
        }
        if (!anyActive)
            continue;
        if (int(spec.columns.size()) == 1 && sequenceAutoColumns.contains(spec.columns.at(0)))
            continue;
        if (bytesBudget < 4096) {
            baselineIncomplete_ = true;
            return;
        }

        QStringList selectCols;
        QStringList notNullPreds;
        for (int colIdx : spec.columns) {
            const QString ident = quoteIdentifier(table.columns.at(colIdx).name, profile.driver);
            selectCols.append(ident);
            if (!spec.nullsNotDistinct)
                notNullPreds.append(ident + QStringLiteral(" IS NOT NULL"));
        }
        const QString sql = boundedSelectSql(profile.driver,
                                             selectCols.join(QStringLiteral(", ")),
                                             tableName,
                                             notNullPreds.join(QStringLiteral(" AND ")),
                                             kBaselineRowLimit);
        QueryLimits limits;
        limits.maxRows = kBaselineRowLimit;
        limits.maxBytes = bytesBudget;
        ScopedGenerationSavepoint sp(db, profile.driver, QStringLiteral("qg_pre"),
                                     inTransaction && requiresSavepointOnStatementError(profile.driver), cancel);
        const bool spArmed = sp.isArmed();
        QueryResult res;
        try {
            res = db.execute(sql, limits, cancel);
        } catch (const std::exception& e) {
            if (cancel && cancel->load())
                res.cancelled = true;
            else
                res.error = QString::fromUtf8(e.what());
        }
        if (res.cancelled) {
            sp.rollback();
            baselineIncomplete_ = true;
            return;
        }
        if (!res.error.isEmpty()) {
            sp.rollback();
            if (!spArmed && inTransaction && requiresSavepointOnStatementError(profile.driver))
                fail(res.error);
            baselineIncomplete_ = true;
            continue;
        }
        sp.release();
        if (res.truncated)
            baselineIncomplete_ = true;
        bytesBudget -= res.cachedBytes;

        for (const auto& dbRow : res.rows) {
            QVector<QVariant> synthetic(int(table.columns.size()));
            for (int j = 0; j < int(spec.columns.size()) && j < int(dbRow.size()); ++j)
                synthetic[spec.columns.at(j)] = dbRow.at(j);
            bool skipNull = false;
            const QString key = tupleKey(spec, synthetic, skipNull);
            if (skipNull || seen_.at(kIdx).contains(key))
                continue;
            const qsizetype cost = qsizetype(key.size()) * 2 + 80;
            if (usedBytes_ + cost > maxBytes_) {
                baselineIncomplete_ = true;
                return;
            }
            usedBytes_ += cost;
            seen_[kIdx].insert(key);
        }
    }
}

} // namespace quesail::generation

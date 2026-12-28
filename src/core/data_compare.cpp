#include "quesail/data_compare.hpp"
#include "quesail/i18n.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/table_design.hpp"

#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QTime>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxSqlBinaryBytes = 1024 * 1024;
constexpr int kMaxOracleSqlBinaryBytes = 2000;
constexpr int kMaxOracleSqlTextBytes = 4000;
constexpr int kMaxSqlTextBytes = 4 * 1024 * 1024;

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

CatalogNode normalizeTableNode(CatalogNode node) {
    if (node.kind.isEmpty())
        node.kind = QStringLiteral("table");
    if (node.object.isEmpty() && !node.name.isEmpty())
        node.object = node.name;
    if (node.name.isEmpty() && !node.object.isEmpty())
        node.name = node.object;
    return node;
}

int findColumnIndex(const QVector<TableColumn> &columns, const QString &name) {
    for (int i = 0; i < columns.size(); ++i) {
        if (columns[i].name == name)
            return i;
    }
    for (int i = 0; i < columns.size(); ++i) {
        if (columns[i].name.compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

int findNameIndex(const QStringList &names, const QString &target) {
    for (int i = 0; i < names.size(); ++i) {
        if (names[i] == target)
            return i;
    }
    for (int i = 0; i < names.size(); ++i) {
        if (names[i].compare(target, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

QStringList primaryKeyNames(const TableDefinition &def) {
    QVector<QPair<int, QString>> pks;
    for (const auto &col : def.columns) {
        if (col.primaryKey > 0)
            pks.append({col.primaryKey, col.name});
    }
    std::sort(pks.begin(), pks.end(), [](const auto &a, const auto &b) {
        return a.first < b.first;
    });
    QStringList names;
    names.reserve(pks.size());
    for (const auto &pk : pks)
        names.append(pk.second);
    return names;
}

bool isNullVariant(const QVariant &v) {
    return !v.isValid() || v.isNull();
}

bool isSignedIntType(int type) {
    return type == QMetaType::Int || type == QMetaType::LongLong;
}

bool isUnsignedIntType(int type) {
    return type == QMetaType::UInt || type == QMetaType::ULongLong;
}

bool isIntegerType(int type) {
    return isSignedIntType(type) || isUnsignedIntType(type);
}

bool isFloatType(int type) {
    return type == QMetaType::Double || type == QMetaType::Float;
}

bool isNumericType(int type) {
    return isIntegerType(type) || isFloatType(type);
}

bool integersEqual(const QVariant &a, const QVariant &b) {
    const int ta = a.userType();
    const int tb = b.userType();
    if (isSignedIntType(ta) && isSignedIntType(tb))
        return a.toLongLong() == b.toLongLong();
    if (isUnsignedIntType(ta) && isUnsignedIntType(tb))
        return a.toULongLong() == b.toULongLong();
    if (isSignedIntType(ta)) {
        const qint64 sa = a.toLongLong();
        return sa >= 0 && static_cast<quint64>(sa) == b.toULongLong();
    }
    const qint64 sb = b.toLongLong();
    return sb >= 0 && a.toULongLong() == static_cast<quint64>(sb);
}

QString normalizedKeyPart(const QVariant &value, const DataCompareOptions &options) {
    if (isNullVariant(value))
        return QStringLiteral("N;");
    const int type = value.userType();
    if (type == QMetaType::QByteArray) {
        const auto hex = QString::fromLatin1(value.toByteArray().toHex());
        return QStringLiteral("B%1:%2;").arg(hex.size()).arg(hex);
    }
    if (type == QMetaType::Bool)
        return QStringLiteral("I%1;").arg(value.toBool() ? 1 : 0);
    if (isIntegerType(type)) {
        if (isUnsignedIntType(type))
            return QStringLiteral("I%1;").arg(value.toULongLong());
        return QStringLiteral("I%1;").arg(value.toLongLong());
    }
    if (isFloatType(type)) {
        const double d = value.toDouble();
        if (std::isfinite(d) && std::floor(d) == d &&
            d >= static_cast<double>(std::numeric_limits<qint64>::min() / 2) &&
            d <= static_cast<double>(std::numeric_limits<qint64>::max() / 2)) {
            return QStringLiteral("I%1;").arg(static_cast<qint64>(d));
        }
        return QStringLiteral("D%1;").arg(QString::number(d, 'g', 17));
    }
    QString text = value.toString();
    if (options.trimStrings)
        text = text.trimmed();
    if (options.nullEqualsEmpty && text.isEmpty())
        return QStringLiteral("N;");
    if (options.caseInsensitiveStrings)
        text = text.toCaseFolded();
    return QStringLiteral("S%1:%2;").arg(text.size()).arg(text);
}

QString buildCompositeKey(const QVector<QVariant> &row, const QVector<int> &keyIndexes,
                          const DataCompareOptions &options) {
    QString out;
    out.reserve(keyIndexes.size() * 16);
    for (int idx : keyIndexes)
        out += normalizedKeyPart(row.value(idx), options);
    return out;
}

QVector<QVariant> extractKeyValues(const QVector<QVariant> &row, const QVector<int> &keyIndexes) {
    QVector<QVariant> keys;
    keys.reserve(keyIndexes.size());
    for (int idx : keyIndexes)
        keys.append(row.value(idx));
    return keys;
}

bool cellsEqual(const QVariant &a, const QVariant &b, const DataCompareOptions &options) {
    const bool aNull = isNullVariant(a);
    const bool bNull = isNullVariant(b);
    if (aNull && bNull)
        return true;
    if (aNull != bNull) {
        if (!options.nullEqualsEmpty)
            return false;
        const QVariant &nonNull = aNull ? b : a;
        if (nonNull.userType() == QMetaType::QByteArray)
            return false;
        QString text = nonNull.toString();
        if (options.trimStrings)
            text = text.trimmed();
        return text.isEmpty();
    }

    const int ta = a.userType();
    const int tb = b.userType();

    if (ta == QMetaType::QByteArray || tb == QMetaType::QByteArray) {
        if (ta == QMetaType::QByteArray && tb == QMetaType::QByteArray)
            return a.toByteArray() == b.toByteArray();
        return false;
    }

    if (ta == QMetaType::Bool || tb == QMetaType::Bool) {
        if (ta == QMetaType::Bool && tb == QMetaType::Bool)
            return a.toBool() == b.toBool();
        if (isIntegerType(ta) || isIntegerType(tb)) {
            const bool boolVal = (ta == QMetaType::Bool) ? a.toBool() : b.toBool();
            const QVariant &num = (ta == QMetaType::Bool) ? b : a;
            if (isUnsignedIntType(num.userType()))
                return num.toULongLong() == (boolVal ? 1ULL : 0ULL);
            return num.toLongLong() == (boolVal ? 1LL : 0LL);
        }
    }

    if (isIntegerType(ta) && isIntegerType(tb))
        return integersEqual(a, b);

    if (isNumericType(ta) && isNumericType(tb)) {
        const double da = a.toDouble();
        const double db = b.toDouble();
        if (std::isnan(da) && std::isnan(db))
            return true;
        if (std::isinf(da) || std::isinf(db))
            return da == db;
        return std::fabs(da - db) <= options.floatEpsilon;
    }

    if (ta == QMetaType::QDateTime && tb == QMetaType::QDateTime)
        return a.toDateTime().toUTC() == b.toDateTime().toUTC();
    if (ta == QMetaType::QDate && tb == QMetaType::QDate)
        return a.toDate() == b.toDate();
    if (ta == QMetaType::QTime && tb == QMetaType::QTime)
        return a.toTime() == b.toTime();

    QString sa = a.toString();
    QString sb = b.toString();
    if (options.trimStrings) {
        sa = sa.trimmed();
        sb = sb.trimmed();
    }
    return sa.compare(sb, options.caseInsensitiveStrings ? Qt::CaseInsensitive : Qt::CaseSensitive) == 0;
}

QString formatTemporalValue(const QVariant &value) {
    if (value.userType() == QMetaType::QDateTime) {
        const auto dt = value.toDateTime();
        return dt.time().msec() != 0
            ? dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"))
            : dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    }
    if (value.userType() == QMetaType::QDate)
        return value.toDate().toString(QStringLiteral("yyyy-MM-dd"));
    if (value.userType() == QMetaType::QTime) {
        const auto tm = value.toTime();
        return tm.msec() != 0
            ? tm.toString(QStringLiteral("HH:mm:ss.zzz"))
            : tm.toString(QStringLiteral("HH:mm:ss"));
    }
    return value.toString();
}

QString sqlLiteral(const QVariant &value, DatabaseKind kind) {
    if (isNullVariant(value))
        return QStringLiteral("NULL");

    const int type = value.userType();
    if (type == QMetaType::QByteArray) {
        const QByteArray bytes = value.toByteArray();
        if (bytes.size() > kMaxSqlBinaryBytes)
            fail(QStringLiteral("二进制单元格超过 1 MB 安全限制，无法生成同步 SQL。"));
        const QString hex = QString::fromLatin1(bytes.toHex());
        if (usesPostgresResultValues(kind))
            return QStringLiteral("decode('%1','hex')").arg(hex);
        if (kind == DatabaseKind::SQLServer || kind == DatabaseKind::Dameng)
            return QStringLiteral("0x") + (hex.isEmpty() ? QStringLiteral("00") : hex);
        if (usesOracleSql(kind) || kind == DatabaseKind::YashanDb) {
            if (bytes.size() > kMaxOracleSqlBinaryBytes)
                fail(QStringLiteral("Oracle 同步 SQL 二进制单元格超过 2000 字节限制。"));
            return QStringLiteral("HEXTORAW('%1')").arg(hex);
        }
        return QStringLiteral("X'%1'").arg(hex);
    }

    if (type == QMetaType::Bool) {
        if (usesPostgresResultValues(kind) || kind == DatabaseKind::DuckDb || kind == DatabaseKind::Firebird)
            return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
        return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    }

    if (isIntegerType(type))
        return value.toString();

    if (isFloatType(type)) {
        const double d = value.toDouble();
        if (!std::isfinite(d)) {
            if (kind == DatabaseKind::SQLite || usesRemoteSqliteDialect(kind)) {
                if (std::isnan(d))
                    return QStringLiteral("NULL");
                return d < 0 ? QStringLiteral("-9.0e999") : QStringLiteral("9.0e999");
            }
            fail(QStringLiteral("SQL 同步不支持非有限浮点数 (NaN / Inf)。"));
        }
        return QString::number(d, 'g', 17);
    }

    QString text = formatTemporalValue(value);
    const QByteArray utf8 = text.toUtf8();
    if (utf8.size() > kMaxSqlTextBytes)
        fail(QStringLiteral("文本单元格超过 4 MB 安全限制，无法生成同步 SQL。"));

    if (text.contains(QChar(0))) {
        if (kind == DatabaseKind::SQLite || usesRemoteSqliteDialect(kind))
            return QStringLiteral("CAST(X'%1' AS TEXT)").arg(QString::fromLatin1(utf8.toHex()));
        fail(QStringLiteral("SQL 文本中包含空字符 (NUL)，无法安全生成字面量。"));
    }

    if ((usesOracleSql(kind) || kind == DatabaseKind::YashanDb) && utf8.size() > kMaxOracleSqlTextBytes)
        fail(QStringLiteral("Oracle 同步 SQL 文本单元格超过 4000 字节限制。"));

    if (isMySqlFamily(kind)) {
        const bool hasControlOrBackslash = std::any_of(text.cbegin(), text.cend(), [](QChar ch) {
            return ch == QLatin1Char('\\') || ch.unicode() < 0x20;
        });
        if (hasControlOrBackslash)
            return QStringLiteral("CONVERT(X'%1' USING utf8mb4)").arg(QString::fromLatin1(utf8.toHex()));
        text.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QLatin1Char('\'') + text + QLatin1Char('\'');
    }

    if (usesPostgresResultValues(kind)) {
        const bool hasEscape = text.contains(QLatin1Char('\\')) || text.contains(QLatin1Char('\n')) ||
                               text.contains(QLatin1Char('\r'));
        if (hasEscape) {
            text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
            text.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
            text.replace(QLatin1Char('\r'), QStringLiteral("\\r"));
            text.replace(QLatin1Char('\''), QStringLiteral("''"));
            return QStringLiteral("E'%1'").arg(text);
        }
        text.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QLatin1Char('\'') + text + QLatin1Char('\'');
    }

    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("N'%1'").arg(text);
    return QLatin1Char('\'') + text + QLatin1Char('\'');
}

QString buildWhereClause(const ConnectionProfile &target, const DataCompareResult &result,
                         const DataRowDiff &diff, const QVector<int> &keyIndexes,
                         bool reverseDirection) {
    QStringList predicates;
    predicates.reserve(keyIndexes.size());
    const auto &fallbackRow = reverseDirection ? diff.targetValues : diff.sourceValues;
    for (int k = 0; k < keyIndexes.size(); ++k) {
        const int colIdx = keyIndexes[k];
        const QString col = quoteIdentifier(result.columns[colIdx], target.driver);
        const QVariant kv = (k < diff.keyValues.size()) ? diff.keyValues[k] : fallbackRow.value(colIdx);
        if (isNullVariant(kv))
            predicates.append(col + QStringLiteral(" IS NULL"));
        else
            predicates.append(col + QStringLiteral(" = ") + sqlLiteral(kv, target.driver));
    }
    return predicates.join(QStringLiteral(" AND "));
}

QString stripTrailingSemicolon(QString sql) {
    sql = sql.trimmed();
    if (sql.endsWith(QLatin1Char(';')))
        sql.chop(1);
    return sql.trimmed();
}

} // namespace

bool tableHasPrimaryKey(const TableDefinition &def) {
    return !primaryKeyNames(def).isEmpty();
}

DataCompareResult compareTableDataWithConnections(
    Database &srcDb, const ConnectionProfile &scopedSource, const CatalogNode &sourceTable,
    Database &dstDb, const ConnectionProfile &scopedTarget, const CatalogNode &targetTable,
    const DataCompareOptions &options,
    const Cancellation &cancel,
    TableDefinition *targetDefOut,
    bool allowMissingPrimaryKeyResult,
    const TableDefinition *prefetchedSource,
    const TableDefinition *prefetchedTarget) {
    DataCompareResult result;
    if (cancel && cancel->load()) {
        result.cancelled = true;
        return result;
    }

    const CatalogNode srcNode = normalizeTableNode(sourceTable);
    const CatalogNode dstNode = normalizeTableNode(targetTable);
    if (srcNode.object.isEmpty())
        fail(QStringLiteral("请先选择源表。"));
    if (dstNode.object.isEmpty())
        fail(QStringLiteral("请先选择目标表。"));

    const TableDefinition srcDef = prefetchedSource ? *prefetchedSource
        : readTableDefinition(srcDb, scopedSource, srcNode, cancel, false);
    if (cancel && cancel->load()) {
        result.cancelled = true;
        return result;
    }
    const TableDefinition dstDef = prefetchedTarget ? *prefetchedTarget
        : readTableDefinition(dstDb, scopedTarget, dstNode, cancel, targetDefOut != nullptr);
    if (cancel && cancel->load()) {
        result.cancelled = true;
        return result;
    }
    if (targetDefOut)
        *targetDefOut = dstDef;

    if (srcDef.columns.isEmpty())
        fail(quesail::trText(QStringLiteral("未能读取源表列定义：%1")).arg(srcNode.object));
    if (dstDef.columns.isEmpty())
        fail(quesail::trText(QStringLiteral("未能读取目标表列定义：%1")).arg(dstNode.object));

    QStringList srcSelectCols;
    QStringList dstSelectCols;
    QSet<int> matchedTargetCols;
    QStringList skippedSourceCols;

    for (const auto &sc : srcDef.columns) {
        const int dstIdx = findColumnIndex(dstDef.columns, sc.name);
        if (dstIdx >= 0) {
            srcSelectCols.append(sc.name);
            dstSelectCols.append(dstDef.columns[dstIdx].name);
            result.columns.append(dstDef.columns[dstIdx].name);
            matchedTargetCols.insert(dstIdx);
        } else {
            skippedSourceCols.append(sc.name);
        }
    }

    if (result.columns.isEmpty())
        fail(QStringLiteral("源表与目标表没有可比对的同名列。"));

    if (!skippedSourceCols.isEmpty()) {
        result.warnings.append(quesail::trText(QStringLiteral("源表独有列已跳过：%1")).arg(skippedSourceCols.join(QStringLiteral(", "))));
    }

    QStringList skippedTargetCols;
    for (int i = 0; i < dstDef.columns.size(); ++i) {
        if (!matchedTargetCols.contains(i))
            skippedTargetCols.append(dstDef.columns[i].name);
    }
    if (!skippedTargetCols.isEmpty()) {
        result.warnings.append(quesail::trText(QStringLiteral("目标表独有列已跳过：%1")).arg(skippedTargetCols.join(QStringLiteral(", "))));
    }

    QStringList rawKeys;
    if (!options.keyColumns.isEmpty()) {
        for (const QString &k : options.keyColumns) {
            const QString trimmed = k.trimmed();
            if (!trimmed.isEmpty())
                rawKeys.append(trimmed);
        }
    } else {
        rawKeys = primaryKeyNames(srcDef);
        if (rawKeys.isEmpty())
            rawKeys = primaryKeyNames(dstDef);
        if (rawKeys.isEmpty()) {
            if (allowMissingPrimaryKeyResult) {
                result.missingPrimaryKey = true;
                return result;
            }
            fail(QStringLiteral("源表与目标表均未定义主键，请手动指定比对键列。"));
        }
    }

    QVector<int> keyIndexes;
    QSet<int> seenKeyIndexes;
    for (const QString &k : rawKeys) {
        const int idx = findNameIndex(result.columns, k);
        if (idx < 0)
            fail(quesail::trText(QStringLiteral("比对键列“%1”不存在于两张表的公共列中。")).arg(k));
        if (!seenKeyIndexes.contains(idx)) {
            seenKeyIndexes.insert(idx);
            keyIndexes.append(idx);
            result.keyColumns.append(result.columns[idx]);
        }
    }
    if (keyIndexes.isEmpty())
        fail(QStringLiteral("请至少指定一个有效的比对键列。"));

    auto buildSelectSql = [&](const ConnectionProfile &prof, const CatalogNode &node,
                              const QStringList &cols) -> QString {
        QStringList quotedCols;
        quotedCols.reserve(cols.size());
        for (const QString &c : cols)
            quotedCols.append(quoteIdentifier(c, prof.driver));

        QStringList quotedKeys;
        quotedKeys.reserve(keyIndexes.size());
        for (int idx : keyIndexes)
            quotedKeys.append(quoteIdentifier(cols[idx], prof.driver));

        return QStringLiteral("SELECT ") + quotedCols.join(QStringLiteral(", ")) +
               QStringLiteral(" FROM ") + tableQualifiedName(prof, node) +
               QStringLiteral(" ORDER BY ") + quotedKeys.join(QStringLiteral(", "));
    };

    const QueryLimits limits{qMax(1, options.maxRows), 16 * 1024 * 1024, 64 * 1024};

    const QueryResult srcData = srcDb.execute(buildSelectSql(scopedSource, srcNode, srcSelectCols), limits, cancel);
    if (srcData.cancelled || (cancel && cancel->load())) {
        result.cancelled = true;
        return result;
    }
    if (!srcData.error.isEmpty())
        fail(quesail::trText(QStringLiteral("读取源表数据失败：%1")).arg(srcData.error));

    const QueryResult dstData = dstDb.execute(buildSelectSql(scopedTarget, dstNode, dstSelectCols), limits, cancel);
    if (dstData.cancelled || (cancel && cancel->load())) {
        result.cancelled = true;
        return result;
    }
    if (!dstData.error.isEmpty())
        fail(quesail::trText(QStringLiteral("读取目标表数据失败：%1")).arg(dstData.error));

    if (srcData.truncated || dstData.truncated || srcData.cellTruncated || dstData.cellTruncated) {
        result.truncated = true;
        result.warnings.append(quesail::trText(QStringLiteral("数据行数或单元格大小达到上限（最多 %1 行 / 16 MB），结果可能已截断。"))
                                   .arg(limits.maxRows));
    }

    QHash<QString, QVector<int>> targetBuckets;
    targetBuckets.reserve(dstData.rows.size());
    for (int j = 0; j < dstData.rows.size(); ++j) {
        if ((j & 255) == 0 && cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        const QString key = buildCompositeKey(dstData.rows[j], keyIndexes, options);
        targetBuckets[key].append(j);
    }

    QHash<QString, int> bucketCursor;
    QVector<bool> targetMatched(dstData.rows.size(), false);
    const int colCount = result.columns.size();

    result.diffs.reserve(qMax(srcData.rows.size(), dstData.rows.size()));

    for (int i = 0; i < srcData.rows.size(); ++i) {
        if ((i & 255) == 0 && cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        const auto &srcRow = srcData.rows[i];
        const QString key = buildCompositeKey(srcRow, keyIndexes, options);
        const auto bucketIt = targetBuckets.constFind(key);

        int matchIdx = -1;
        if (bucketIt != targetBuckets.cend()) {
            int &cursor = bucketCursor[key];
            if (cursor < bucketIt.value().size()) {
                matchIdx = bucketIt.value()[cursor];
                ++cursor;
            }
        }

        DataRowDiff diff;
        diff.keyValues = extractKeyValues(srcRow, keyIndexes);
        diff.sourceValues = srcRow;

        if (matchIdx < 0) {
            diff.kind = DataRowDiffKind::OnlyInSource;
            ++result.onlyInSourceCount;
        } else {
            targetMatched[matchIdx] = true;
            const auto &dstRow = dstData.rows[matchIdx];
            diff.targetValues = dstRow;
            for (int c = 0; c < colCount; ++c) {
                if (!cellsEqual(srcRow.value(c), dstRow.value(c), options))
                    diff.changedColumns.append(c);
            }
            if (diff.changedColumns.isEmpty()) {
                diff.kind = DataRowDiffKind::Identical;
                ++result.identicalCount;
            } else {
                diff.kind = DataRowDiffKind::Different;
                ++result.differentCount;
            }
        }
        result.diffs.append(std::move(diff));
    }

    for (int j = 0; j < dstData.rows.size(); ++j) {
        if ((j & 255) == 0 && cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        if (targetMatched[j])
            continue;
        const auto &dstRow = dstData.rows[j];
        DataRowDiff diff;
        diff.kind = DataRowDiffKind::OnlyInTarget;
        diff.keyValues = extractKeyValues(dstRow, keyIndexes);
        diff.targetValues = dstRow;
        ++result.onlyInTargetCount;
        result.diffs.append(std::move(diff));
    }

    return result;
}

DataCompareResult compareTableData(const ConnectionProfile &source, const CatalogNode &sourceTable,
                                   const ConnectionProfile &target, const CatalogNode &targetTable,
                                   const DataCompareOptions &options,
                                   const Cancellation &cancel) {
    DataCompareResult result;
    if (cancel && cancel->load()) {
        result.cancelled = true;
        return result;
    }
    const CatalogNode srcNode = normalizeTableNode(sourceTable);
    const CatalogNode dstNode = normalizeTableNode(targetTable);
    if (srcNode.object.isEmpty())
        fail(QStringLiteral("请先选择源表。"));
    if (dstNode.object.isEmpty())
        fail(QStringLiteral("请先选择目标表。"));

    ConnectionProfile scopedSource = scopeDatabase(source, srcNode);
    ConnectionProfile scopedTarget = scopeDatabase(target, dstNode);
    auto srcDb = connectDatabase(scopedSource);
    if (cancel && cancel->load()) {
        result.cancelled = true;
        return result;
    }
    auto dstDb = connectDatabase(scopedTarget);
    if (cancel && cancel->load()) {
        result.cancelled = true;
        return result;
    }
    return compareTableDataWithConnections(*srcDb, scopedSource, srcNode,
                                           *dstDb, scopedTarget, dstNode,
                                           options, cancel, nullptr, false);
}

QStringList generateDataSyncSql(const ConnectionProfile &target, const CatalogNode &targetTable,
                                const DataCompareResult &result,
                                const QVector<int> &selectedDiffIndexes,
                                bool reverseDirection) {
    QStringList statements;
    if (selectedDiffIndexes.isEmpty() || result.columns.isEmpty())
        return statements;

    const CatalogNode node = normalizeTableNode(targetTable);
    if (node.object.isEmpty())
        fail(QStringLiteral("缺少目标表信息，无法生成同步 SQL。"));

    QVector<int> keyIndexes;
    keyIndexes.reserve(result.keyColumns.size());
    for (const QString &keyCol : result.keyColumns) {
        const int idx = findNameIndex(result.columns, keyCol);
        if (idx < 0)
            fail(quesail::trText(QStringLiteral("比对结果缺少键列“%1”，无法生成同步 SQL。")).arg(keyCol));
        keyIndexes.append(idx);
    }
    if (keyIndexes.isEmpty())
        fail(QStringLiteral("比对结果没有比对键列，无法生成同步 SQL。"));

    const QString table = tableQualifiedName(target, node);
    QStringList quotedColumns;
    quotedColumns.reserve(result.columns.size());
    for (const QString &col : result.columns)
        quotedColumns.append(quoteIdentifier(col, target.driver));
    const QString columnList = quotedColumns.join(QStringLiteral(", "));

    for (int diffIndex : selectedDiffIndexes) {
        if (diffIndex < 0 || diffIndex >= result.diffs.size())
            continue;
        const DataRowDiff &diff = result.diffs[diffIndex];
        if (diff.kind == DataRowDiffKind::Identical)
            continue;

        const bool isInsert = (!reverseDirection && diff.kind == DataRowDiffKind::OnlyInSource) ||
                              (reverseDirection && diff.kind == DataRowDiffKind::OnlyInTarget);
        const bool isDelete = (!reverseDirection && diff.kind == DataRowDiffKind::OnlyInTarget) ||
                              (reverseDirection && diff.kind == DataRowDiffKind::OnlyInSource);

        if (isInsert) {
            const auto &row = reverseDirection ? diff.targetValues : diff.sourceValues;
            QStringList values;
            values.reserve(result.columns.size());
            for (int c = 0; c < result.columns.size(); ++c)
                values.append(sqlLiteral(row.value(c), target.driver));
            statements.append(QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                                  .arg(table, columnList, values.join(QStringLiteral(", "))));
        } else if (isDelete) {
            const QString whereClause = buildWhereClause(target, result, diff, keyIndexes, reverseDirection);
            statements.append(QStringLiteral("DELETE FROM %1 WHERE %2").arg(table, whereClause));
        } else if (diff.kind == DataRowDiffKind::Different) {
            if (diff.changedColumns.isEmpty())
                continue;
            const auto &row = reverseDirection ? diff.targetValues : diff.sourceValues;
            QStringList assignments;
            assignments.reserve(diff.changedColumns.size());
            for (int colIdx : diff.changedColumns) {
                if (colIdx < 0 || colIdx >= result.columns.size())
                    continue;
                assignments.append(quotedColumns[colIdx] + QStringLiteral(" = ") +
                                   sqlLiteral(row.value(colIdx), target.driver));
            }
            if (assignments.isEmpty())
                continue;
            const QString whereClause = buildWhereClause(target, result, diff, keyIndexes, reverseDirection);
            statements.append(QStringLiteral("UPDATE %1 SET %2 WHERE %3")
                                  .arg(table, assignments.join(QStringLiteral(", ")), whereClause));
        }
    }

    return statements;
}

DataSyncApplyResult applyDataSyncSql(const ConnectionProfile &target, const QStringList &statements,
                                     int batchSize, const Cancellation &cancel) {
    DataSyncApplyResult out;
    if (statements.isEmpty())
        return out;
    if (cancel && cancel->load()) {
        out.cancelled = true;
        return out;
    }
    if (target.readOnly) {
        out.error = QStringLiteral("目标连接为只读模式，无法执行同步。");
        return out;
    }

    batchSize = qMax(1, batchSize);
    bool inTransaction = false;
    std::unique_ptr<Database> db;

    auto rollbackQuietly = [&]() {
        if (db && inTransaction) {
            try {
                db->transaction(TransactionAction::Rollback, cancellation());
                out.rolledBack = true;
            } catch (const std::exception &) {
                out.rolledBack = false;
            }
            inTransaction = false;
        }
    };

    try {
        db = connectDatabase(target);
        for (int offset = 0; offset < statements.size(); offset += batchSize) {
            if (cancel && cancel->load()) {
                out.cancelled = true;
                return out;
            }

            const auto beginRes = db->transaction(TransactionAction::Begin, cancel);
            if (beginRes.cancelled || (cancel && cancel->load())) {
                out.cancelled = true;
                return out;
            }
            if (!beginRes.error.isEmpty()) {
                out.error = beginRes.error;
                return out;
            }
            inTransaction = true;

            int batchExecuted = 0;
            const int end = qMin(offset + batchSize, statements.size());
            for (int i = offset; i < end; ++i) {
                if (cancel && cancel->load()) {
                    rollbackQuietly();
                    out.cancelled = true;
                    return out;
                }
                const QString sql = stripTrailingSemicolon(statements[i]);
                if (sql.isEmpty())
                    continue;

                const auto execRes = db->execute(sql, {}, cancel);
                if (execRes.cancelled || (cancel && cancel->load())) {
                    rollbackQuietly();
                    out.cancelled = true;
                    return out;
                }
                if (!execRes.error.isEmpty()) {
                    rollbackQuietly();
                    out.error = quesail::trText(QStringLiteral("第 %1 条语句执行失败：%2")).arg(i + 1).arg(execRes.error);
                    return out;
                }
                ++batchExecuted;
            }

            const auto commitRes = db->transaction(TransactionAction::Commit, cancel);
            if (commitRes.cancelled || (cancel && cancel->load())) {
                rollbackQuietly();
                out.cancelled = true;
                return out;
            }
            if (!commitRes.error.isEmpty()) {
                rollbackQuietly();
                out.error = quesail::trText(QStringLiteral("提交事务失败：%1")).arg(commitRes.error);
                return out;
            }
            inTransaction = false;
            out.appliedStatements += batchExecuted;
        }
    } catch (const std::exception &e) {
        rollbackQuietly();
        out.error = QString::fromUtf8(e.what());
    }

    return out;
}

namespace {
QString dataCompareMarkdownCell(QString text) {
    text.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    text.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return text.trimmed();
}

QString formatCompareValueText(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QStringLiteral("NULL");
    if (v.userType() == QMetaType::QByteArray)
        return QStringLiteral("0x") + QString::fromLatin1(v.toByteArray().toHex());
    return v.toString();
}
} // namespace

QString formatDataCompareReportMarkdown(const DataCompareResult &result,
                                        const QString &sourceLabel,
                                        const QString &targetLabel,
                                        int maxDiffRows) {
    const QString srcName = sourceLabel.trimmed().isEmpty() ? QStringLiteral("源表") : sourceLabel.trimmed();
    const QString dstName = targetLabel.trimmed().isEmpty() ? QStringLiteral("目标表") : targetLabel.trimmed();

    QStringList lines;
    lines << QStringLiteral("# 数据对比报告");
    lines << QString();
    lines << quesail::trText(QStringLiteral("- **源表**：%1")).arg(dataCompareMarkdownCell(srcName));
    lines << quesail::trText(QStringLiteral("- **目标表**：%1")).arg(dataCompareMarkdownCell(dstName));
    lines << quesail::trText(QStringLiteral("- **统计摘要**：相同 %1 行 · 仅源表 %2 行 · 仅目标表 %3 行 · 字段差异 %4 行"))
                 .arg(result.identicalCount)
                 .arg(result.onlyInSourceCount)
                 .arg(result.onlyInTargetCount)
                 .arg(result.differentCount);
    if (result.truncated)
        lines << QStringLiteral("- **提示**：源或目标结果集已达到行数上限，本报告为截断后对比结果。");
    lines << QString();

    QVector<const DataRowDiff *> nonIdentical;
    nonIdentical.reserve(result.diffs.size());
    for (const DataRowDiff &d : result.diffs) {
        if (d.kind != DataRowDiffKind::Identical)
            nonIdentical.push_back(&d);
    }
    if (nonIdentical.isEmpty()) {
        lines << QStringLiteral("未发现数据差异。");
        return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
    }

    const int limit = std::clamp(maxDiffRows, 1, 2000);
    const int shown = qMin(nonIdentical.size(), limit);
    lines << QStringLiteral("| # | 主键值 | 差异类型 | 字段差异明细 |");
    lines << QStringLiteral("| --- | --- | --- | --- |");

    for (int i = 0; i < shown; ++i) {
        const DataRowDiff &d = *nonIdentical.at(i);
        QStringList keyParts;
        for (int k = 0; k < d.keyValues.size(); ++k) {
            const QString kName = result.keyColumns.value(k);
            const QString kVal = formatCompareValueText(d.keyValues.at(k));
            keyParts << (kName.isEmpty() ? kVal : QStringLiteral("%1=%2").arg(kName, kVal));
        }
        const QString keyText = keyParts.isEmpty() ? QStringLiteral("-") : keyParts.join(QStringLiteral(", "));

        QString kindLabel;
        QString detailText;
        switch (d.kind) {
        case DataRowDiffKind::OnlyInSource:
            kindLabel = QStringLiteral("仅源表");
            detailText = QStringLiteral("目标表缺失此行");
            break;
        case DataRowDiffKind::OnlyInTarget:
            kindLabel = QStringLiteral("仅目标表");
            detailText = QStringLiteral("源表缺失此行");
            break;
        case DataRowDiffKind::Different: {
            kindLabel = QStringLiteral("字段差异");
            QStringList colChanges;
            for (int colIdx : d.changedColumns) {
                const QString colName = result.columns.value(colIdx, QStringLiteral("col_%1").arg(colIdx + 1));
                const QString sv = formatCompareValueText(d.sourceValues.value(colIdx));
                const QString tv = formatCompareValueText(d.targetValues.value(colIdx));
                colChanges << QStringLiteral("%1: %2 -> %3").arg(colName, sv, tv);
            }
            detailText = colChanges.join(QStringLiteral("; "));
            break;
        }
        case DataRowDiffKind::Identical:
            kindLabel = QStringLiteral("相同");
            break;
        }

        lines << QStringLiteral("| %1 | %2 | %3 | %4 |")
                     .arg(i + 1)
                     .arg(dataCompareMarkdownCell(keyText),
                          kindLabel,
                          dataCompareMarkdownCell(detailText));
    }
    if (nonIdentical.size() > shown)
        lines << quesail::trText(QStringLiteral("\n*其余 %1 条差异已省略（显示上限 %2 行）。*")).arg(nonIdentical.size() - shown).arg(shown);

    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString formatDataCompareBatchSql(DatabaseKind kind,
                                    const QStringList &statements,
                                    bool wrapInTransaction) {
    QStringList cleaned;
    cleaned.reserve(statements.size());
    for (const QString &raw : statements) {
        QString s = raw.trimmed();
        while (s.endsWith(QLatin1Char(';')))
            s.chop(1);
        s = s.trimmed();
        if (!s.isEmpty())
            cleaned.push_back(s);
    }
    if (cleaned.isEmpty())
        return {};

    if (!wrapInTransaction)
        return cleaned.join(QStringLiteral(";\n")) + QLatin1Char(';');

    if (usesOracleSql(kind)) {
        const bool hasBlock = std::any_of(cleaned.cbegin(), cleaned.cend(), [](const QString &s) {
            return s.startsWith(QLatin1String("BEGIN"), Qt::CaseInsensitive) ||
                   s.startsWith(QLatin1String("DECLARE"), Qt::CaseInsensitive);
        });
        if (hasBlock)
            return cleaned.join(QStringLiteral(";\n")) + QStringLiteral(";\nCOMMIT;");
        QStringList body;
        body.reserve(cleaned.size() + 3);
        body << QStringLiteral("BEGIN");
        for (const QString &s : cleaned)
            body << QStringLiteral("  %1;").arg(s);
        body << QStringLiteral("  COMMIT;") << QStringLiteral("END;");
        return body.join(QLatin1Char('\n'));
    }

    const QString joined = cleaned.join(QStringLiteral(";\n")) + QLatin1Char(';');
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("BEGIN TRANSACTION;\n%1\nCOMMIT TRANSACTION;").arg(joined);
    if (isMySqlFamily(kind))
        return QStringLiteral("START TRANSACTION;\n%1\nCOMMIT;").arg(joined);
    return QStringLiteral("BEGIN;\n%1\nCOMMIT;").arg(joined);
}

bool dataCompareValuesEqual(const QVariant &left,
                            const QVariant &right,
                            const DataCompareOptions &options) {
    const bool lNull = !left.isValid() || left.isNull();
    const bool rNull = !right.isValid() || right.isNull();
    if (lNull && rNull)
        return true;

    auto isFloatType = [](const QVariant &v) {
        const int t = v.userType();
        return t == QMetaType::Double || t == QMetaType::Float;
    };

    if (!lNull && !rNull && (isFloatType(left) || isFloatType(right))) {
        bool okL = false;
        bool okR = false;
        const double dl = left.toDouble(&okL);
        const double dr = right.toDouble(&okR);
        if (okL && okR && std::isfinite(dl) && std::isfinite(dr))
            return std::abs(dl - dr) <= options.floatEpsilon;
    }

    QString ls = lNull ? QString() : left.toString();
    QString rs = rNull ? QString() : right.toString();
    if (lNull || rNull) {
        if (!options.nullEqualsEmpty)
            return false;
        return options.trimStrings ? (ls.trimmed().isEmpty() && rs.trimmed().isEmpty())
                                   : (ls.isEmpty() && rs.isEmpty());
    }

    if (options.trimStrings) {
        ls = ls.trimmed();
        rs = rs.trimmed();
    }
    return QString::compare(ls, rs, options.caseInsensitiveStrings ? Qt::CaseInsensitive : Qt::CaseSensitive) == 0;
}

QVector<QPair<int, int>> mapColumnsByNameForTableCopy(const QStringList &sourceColumns,
                                                      const QStringList &targetColumns) {
    QHash<QString, int> targetIndex;
    targetIndex.reserve(targetColumns.size());
    for (int j = 0; j < targetColumns.size(); ++j) {
        const QString key = targetColumns.at(j).trimmed().toLower();
        if (!key.isEmpty() && !targetIndex.contains(key))
            targetIndex.insert(key, j);
    }
    QVector<QPair<int, int>> mapping;
    for (int i = 0; i < sourceColumns.size(); ++i) {
        const QString key = sourceColumns.at(i).trimmed().toLower();
        const auto it = targetIndex.constFind(key);
        if (it != targetIndex.constEnd())
            mapping.append(qMakePair(i, it.value()));
    }
    return mapping;
}

QString buildCrossDialectDataCompareSelectSql(DatabaseKind kind,
                                              const QString &schema,
                                              const QString &tableName,
                                              const QStringList &keyColumns,
                                              const QStringList &compareColumns) {
    const QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || tbl.contains(QChar::Null))
        return {};
    auto qId = [kind](QString id) {
        id = id.trimmed();
        if (kind == DatabaseKind::SQLServer) {
            id.replace(QLatin1Char(']'), QStringLiteral("]]"));
            return QStringLiteral("[%1]").arg(id);
        }
        if (quesail::isMySqlFamily(kind)) {
            id.replace(QLatin1Char('`'), QStringLiteral("``"));
            return QStringLiteral("`%1`").arg(id);
        }
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QStringLiteral("\"%1\"").arg(id);
    };
    QStringList cols;
    QSet<QString> seen;
    for (const QString &raw : keyColumns + compareColumns) {
        const QString c = raw.trimmed();
        const QString lower = c.toLower();
        if (!c.isEmpty() && !c.contains(QChar::Null) && !seen.contains(lower)) {
            seen.insert(lower);
            cols << qId(c);
        }
    }
    if (cols.isEmpty())
        cols << QStringLiteral("*");
    const QString sc = schema.trimmed();
    const QString fromTarget = sc.isEmpty()
        ? qId(tbl)
        : QStringLiteral("%1.%2").arg(qId(sc), qId(tbl));
    QStringList orderCols;
    for (const QString &k : keyColumns) {
        if (!k.trimmed().isEmpty())
            orderCols << qId(k);
    }
    const QString orderClause = orderCols.isEmpty()
        ? QString()
        : QStringLiteral(" ORDER BY %1").arg(orderCols.join(QStringLiteral(", ")));
    return QStringLiteral("SELECT %1 FROM %2%3;").arg(cols.join(QStringLiteral(", ")), fromTarget, orderClause);
}

} // namespace quesail

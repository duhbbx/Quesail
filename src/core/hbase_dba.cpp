// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/hbase_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMap>
#include <QRegularExpression>
#include <QTimeZone>

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace quesail {
namespace {

bool containsControlChars(const QString &text, bool allowWhitespace = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowWhitespace && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

int clampInt(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

qint64 clampInt64(qint64 value, qint64 minVal, qint64 maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

QString compactJsonObject(const QJsonObject &obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QString bytesToHexUpper(const QByteArray &bytes) {
    if (bytes.isEmpty())
        return {};
    static const char kHexDigits[] = "0123456789ABCDEF";
    QString out;
    out.reserve(int(bytes.size()) * 3);
    for (int i = 0; i < int(bytes.size()); ++i) {
        if (i > 0)
            out.append(QLatin1Char(' '));
        const unsigned char b = static_cast<unsigned char>(bytes.at(i));
        out.append(QLatin1Char(kHexDigits[(b >> 4) & 0x0f]));
        out.append(QLatin1Char(kHexDigits[b & 0x0f]));
    }
    return out;
}

bool isPrintableUtf8(const QByteArray &bytes, QString *decodedOut) {
    const QString decoded = QString::fromUtf8(bytes);
    if (decoded.toUtf8() != bytes)
        return false;
    for (int i = 0; i < int(decoded.size()); ++i) {
        const ushort ch = decoded.at(i).unicode();
        if (ch == 0x00 || (ch < 0x20 && ch != '\t' && ch != '\n' && ch != '\r') || ch == 0x7f)
            return false;
    }
    if (decodedOut)
        *decodedOut = decoded;
    return true;
}

QString csvEscapeField(const QString &value) {
    bool needsQuote = false;
    for (int i = 0; i < int(value.size()); ++i) {
        const QChar ch = value.at(i);
        if (ch == QLatin1Char(',') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote)
        return value;
    QString escaped = value;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\"").arg(escaped);
}

QString normalizeCompression(const QString &value) {
    const QString upper = value.trimmed().toUpper();
    if (upper.isEmpty())
        return QStringLiteral("NONE");
    static const QStringList kAllowed = QStringList{
        QStringLiteral("NONE"), QStringLiteral("SNAPPY"), QStringLiteral("GZ"),
        QStringLiteral("LZ4"), QStringLiteral("ZSTD"), QStringLiteral("BZIP2"),
        QStringLiteral("LZO")
    };
    if (!kAllowed.contains(upper))
        throw std::runtime_error(trText(QStringLiteral("不支持的压缩算法：%1")).arg(upper).toUtf8().constData());
    return upper;
}

QString normalizeBloomFilter(const QString &value) {
    const QString upper = value.trimmed().toUpper();
    if (upper.isEmpty())
        return QStringLiteral("ROW");
    static const QStringList kAllowed = QStringList{
        QStringLiteral("NONE"), QStringLiteral("ROW"), QStringLiteral("ROWCOL"),
        QStringLiteral("ROWPREFIX_FIXED_LENGTH")
    };
    if (!kAllowed.contains(upper))
        throw std::runtime_error(trText(QStringLiteral("不支持的 BloomFilter 类型：%1")).arg(upper).toUtf8().constData());
    return upper;
}

QString normalizeDataBlockEncoding(const QString &value) {
    const QString upper = value.trimmed().toUpper();
    if (upper.isEmpty())
        return QStringLiteral("NONE");
    static const QStringList kAllowed = QStringList{
        QStringLiteral("NONE"), QStringLiteral("PREFIX"), QStringLiteral("DIFF"),
        QStringLiteral("FAST_DIFF"), QStringLiteral("ROW_INDEX_V1")
    };
    if (!kAllowed.contains(upper))
        throw std::runtime_error(trText(QStringLiteral("不支持的数据块编码：%1")).arg(upper).toUtf8().constData());
    return upper;
}

QString formatColumnFamilyShellOptions(const HBaseColumnFamilySpec &family) {
    const QString cf = validateHBaseColumnFamily(family.name);
    QStringList attrs;
    attrs.append(QStringLiteral("NAME => '%1'").arg(escapeHBaseShellString(cf)));
    attrs.append(QStringLiteral("VERSIONS => %1").arg(clampInt(family.versions, 1, 65535)));
    if (family.minVersions > 0)
        attrs.append(QStringLiteral("MIN_VERSIONS => %1").arg(clampInt(family.minVersions, 0, family.versions)));
    if (family.ttlSeconds >= 0 && family.ttlSeconds < std::numeric_limits<int>::max())
        attrs.append(QStringLiteral("TTL => %1").arg(family.ttlSeconds));
    else
        attrs.append(QStringLiteral("TTL => 'FOREVER'"));
    attrs.append(QStringLiteral("COMPRESSION => '%1'").arg(normalizeCompression(family.compression)));
    attrs.append(QStringLiteral("BLOOMFILTER => '%1'").arg(normalizeBloomFilter(family.bloomFilter)));
    if (family.blockSizeBytes > 0)
        attrs.append(QStringLiteral("BLOCKSIZE => '%1'").arg(clampInt(family.blockSizeBytes, 1024, 16 * 1024 * 1024)));
    attrs.append(QStringLiteral("IN_MEMORY => '%1'").arg(family.inMemory ? QStringLiteral("true") : QStringLiteral("false")));
    const QString encoding = normalizeDataBlockEncoding(family.dataBlockEncoding);
    if (encoding != QLatin1String("NONE"))
        attrs.append(QStringLiteral("DATA_BLOCK_ENCODING => '%1'").arg(encoding));
    return QStringLiteral("{%1}").arg(attrs.join(QStringLiteral(", ")));
}

int parseIntField(const QJsonObject &obj, const QString &key, int fallback) {
    if (!obj.contains(key))
        return fallback;
    const QJsonValue val = obj.value(key);
    if (val.isDouble())
        return int(jsonInteger(val, fallback));
    if (val.isString()) {
        const QString s = val.toString().trimmed();
        if (s.compare(QStringLiteral("FOREVER"), Qt::CaseInsensitive) == 0)
            return -1;
        bool ok = false;
        const int parsed = s.toInt(&ok);
        return ok ? parsed : fallback;
    }
    return fallback;
}

bool parseBoolField(const QJsonObject &obj, const QString &key, bool fallback) {
    if (!obj.contains(key))
        return fallback;
    const QJsonValue val = obj.value(key);
    if (val.isBool())
        return val.toBool();
    if (val.isString()) {
        const QString s = val.toString().trimmed().toLower();
        if (s == QLatin1String("true") || s == QLatin1String("1"))
            return true;
        if (s == QLatin1String("false") || s == QLatin1String("0"))
            return false;
    }
    return fallback;
}

QString formatColumnQualifier(const QString &cf, const QString &qualifier) {
    if (cf.isEmpty())
        return qualifier;
    return QStringLiteral("%1:%2").arg(cf, qualifier);
}

QString validateNonEmptyTarget(const QString &target, const QString &label) {
    const QString trimmed = target.trimmed();
    if (trimmed.isEmpty() || containsControlChars(trimmed))
        throw std::runtime_error(trText(QStringLiteral("%1 不能为空且不能包含控制字符")).arg(label).toUtf8().constData());
    return trimmed;
}

} // namespace

// ---------------------------------------------------------------------------
// Validation, Escaping & Encoding Helpers
// ---------------------------------------------------------------------------

QString validateHBaseTableName(const QString &tableName) {
    const QString trimmed = tableName.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 256 || containsControlChars(trimmed))
        throw std::runtime_error(trText(QStringLiteral("HBase 表名无效或长度超出限制")).toUtf8().constData());
    static const QRegularExpression kPattern(QStringLiteral("^(?:[A-Za-z0-9_.-]+:)?[A-Za-z0-9_.-]+$"));
    if (!kPattern.match(trimmed).hasMatch())
        throw std::runtime_error(trText(QStringLiteral("HBase 表名只能包含字母、数字、下划线、点、连字符及可选命名空间前缀")).toUtf8().constData());
    return trimmed;
}

QString validateHBaseColumnFamily(const QString &family) {
    const QString trimmed = family.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 128 || containsControlChars(trimmed))
        throw std::runtime_error(trText(QStringLiteral("列族名称不能为空或超过 128 个字符")).toUtf8().constData());
    static const QRegularExpression kPattern(QStringLiteral("^[A-Za-z0-9_.-]+$"));
    if (!kPattern.match(trimmed).hasMatch())
        throw std::runtime_error(trText(QStringLiteral("列族名称只能包含字母、数字、下划线、点和连字符")).toUtf8().constData());
    return trimmed;
}

QString validateHBaseSnapshotName(const QString &snapshotName) {
    const QString trimmed = snapshotName.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 128 || containsControlChars(trimmed))
        throw std::runtime_error(trText(QStringLiteral("快照名称不能为空或超过 128 个字符")).toUtf8().constData());
    static const QRegularExpression kPattern(QStringLiteral("^[A-Za-z0-9_.-]+$"));
    if (!kPattern.match(trimmed).hasMatch())
        throw std::runtime_error(trText(QStringLiteral("快照名称只能包含字母、数字、下划线、点和连字符")).toUtf8().constData());
    return trimmed;
}

QString escapeHBaseShellString(const QString &value) {
    if (containsControlChars(value, true))
        throw std::runtime_error(trText(QStringLiteral("参数包含非法控制字符")).toUtf8().constData());
    QString out;
    out.reserve(int(value.size()) + 8);
    for (int i = 0; i < int(value.size()); ++i) {
        const QChar ch = value.at(i);
        if (ch == QLatin1Char('\\'))
            out.append(QStringLiteral("\\\\"));
        else if (ch == QLatin1Char('\''))
            out.append(QStringLiteral("\\'"));
        else if (ch == QLatin1Char('\n'))
            out.append(QStringLiteral("\\n"));
        else if (ch == QLatin1Char('\r'))
            out.append(QStringLiteral("\\r"));
        else if (ch == QLatin1Char('\t'))
            out.append(QStringLiteral("\\t"));
        else
            out.append(ch);
    }
    return out;
}

QString escapeHBaseJsonString(const QString &value) {
    QJsonObject wrapper;
    wrapper.insert(QStringLiteral("v"), value);
    const QString json = compactJsonObject(wrapper);
    // Extract inner string contents between {"v":" and "}
    const int start = json.indexOf(QStringLiteral(":\"")) + 2;
    const int end = json.lastIndexOf(QStringLiteral("\"}"));
    if (start >= 2 && end >= start)
        return json.mid(start, end - start);
    return value;
}

QString decodeHBaseBase64(const QString &base64Value, HBaseValueEncoding encoding) {
    if (base64Value.isEmpty())
        return {};
    const QByteArray bytes = QByteArray::fromBase64(base64Value.toUtf8());
    if (encoding == HBaseValueEncoding::Hex)
        return bytesToHexUpper(bytes);
    if (bytes.isEmpty())
        return {};
    QString utf8;
    if (isPrintableUtf8(bytes, &utf8))
        return utf8;
    return QStringLiteral("0x%1").arg(bytesToHexUpper(bytes));
}

QString encodeHBaseBase64(const QString &utf8Text) {
    return QString::fromLatin1(utf8Text.toUtf8().toBase64());
}

QString formatHBaseTimestamp(qint64 epochMs) {
    if (epochMs <= 0)
        return {};
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(epochMs, QTimeZone::UTC);
#else
    const QDateTime dt = QDateTime::fromMSecsSinceEpoch(epochMs, Qt::UTC);
#endif
    return dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz 'UTC'"));
}

// ---------------------------------------------------------------------------
// 1. Table & ColumnFamily Schema Inspector & Designer
// ---------------------------------------------------------------------------

QString buildHBaseTablesCommand() {
    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("tables"));
    return compactJsonObject(cmd);
}

QString buildHBaseSchemaCommand(const QString &tableName) {
    const QString table = validateHBaseTableName(tableName);
    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("schema"));
    cmd.insert(QStringLiteral("table"), table);
    return compactJsonObject(cmd);
}

QStringList parseHBaseTablesResult(const QueryResult &result) {
    QStringList tables;
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        if (row.isEmpty())
            continue;
        const QString name = row.at(0).toString().trimmed();
        if (!name.isEmpty())
            tables.append(name);
    }
    return tables;
}

HBaseTableSchema parseHBaseTableSchemaJson(const QString &jsonText) {
    HBaseTableSchema schema;
    schema.rawJson = jsonText;
    if (jsonText.trimmed().isEmpty())
        return schema;

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return schema;

    const QJsonObject obj = doc.object();
    schema.name = obj.value(QStringLiteral("name")).toString();
    schema.isMeta = parseBoolField(obj, QStringLiteral("IS_META"), false);

    const QJsonArray cols = obj.value(QStringLiteral("ColumnSchema")).toArray();
    for (int i = 0; i < int(cols.size()); ++i) {
        const QJsonObject cfObj = cols.at(i).toObject();
        HBaseColumnFamilySpec cf;
        cf.name = cfObj.value(QStringLiteral("name")).toString();
        cf.versions = clampInt(parseIntField(cfObj, QStringLiteral("VERSIONS"), 1), 1, 65535);
        cf.minVersions = clampInt(parseIntField(cfObj, QStringLiteral("MIN_VERSIONS"), 0), 0, cf.versions);
        cf.ttlSeconds = parseIntField(cfObj, QStringLiteral("TTL"), -1);
        if (cf.ttlSeconds >= std::numeric_limits<int>::max())
            cf.ttlSeconds = -1;
        cf.compression = cfObj.value(QStringLiteral("COMPRESSION")).toString(QStringLiteral("NONE"));
        if (cf.compression.trimmed().isEmpty())
            cf.compression = QStringLiteral("NONE");
        cf.bloomFilter = cfObj.value(QStringLiteral("BLOOMFILTER")).toString(QStringLiteral("ROW"));
        if (cf.bloomFilter.trimmed().isEmpty())
            cf.bloomFilter = QStringLiteral("ROW");
        cf.blockSizeBytes = parseIntField(cfObj, QStringLiteral("BLOCKSIZE"), 65536);
        cf.inMemory = parseBoolField(cfObj, QStringLiteral("IN_MEMORY"), false);
        cf.dataBlockEncoding = cfObj.value(QStringLiteral("DATA_BLOCK_ENCODING")).toString(QStringLiteral("NONE"));
        if (cf.dataBlockEncoding.trimmed().isEmpty())
            cf.dataBlockEncoding = QStringLiteral("NONE");
        schema.columnFamilies.append(cf);
    }
    return schema;
}

HBaseTableSchema parseHBaseTableSchema(const QueryResult &result) {
    if (result.rows.isEmpty())
        return {};
    const auto &row = result.rows.at(0);
    if (row.size() >= 2)
        return parseHBaseTableSchemaJson(row.at(1).toString());
    if (row.size() == 1)
        return parseHBaseTableSchemaJson(row.at(0).toString());
    return {};
}

QString buildHBaseCreateTableShell(const QString &tableName,
                                   const QVector<HBaseColumnFamilySpec> &families,
                                   const QStringList &splitKeys) {
    const QString table = validateHBaseTableName(tableName);
    if (families.isEmpty())
        throw std::runtime_error(trText(QStringLiteral("至少需要定义一个列族")).toUtf8().constData());

    QStringList parts;
    parts.append(QStringLiteral("'%1'").arg(escapeHBaseShellString(table)));
    for (int i = 0; i < int(families.size()); ++i)
        parts.append(formatColumnFamilyShellOptions(families.at(i)));

    QString cmd = QStringLiteral("create %1").arg(parts.join(QStringLiteral(", ")));
    QStringList cleanedSplits;
    for (int i = 0; i < int(splitKeys.size()); ++i) {
        const QString key = splitKeys.at(i).trimmed();
        if (!key.isEmpty())
            cleanedSplits.append(QStringLiteral("'%1'").arg(escapeHBaseShellString(key)));
    }
    if (!cleanedSplits.isEmpty())
        cmd.append(QStringLiteral(", {SPLITS => [%1]}").arg(cleanedSplits.join(QStringLiteral(", "))));
    return cmd;
}

QString buildHBaseAlterColumnFamilyShell(const QString &tableName,
                                         const HBaseColumnFamilySpec &family,
                                         bool isDelete) {
    const QString table = validateHBaseTableName(tableName);
    const QString cf = validateHBaseColumnFamily(family.name);
    if (isDelete) {
        return QStringLiteral("alter '%1', {NAME => '%2', METHOD => 'delete'}")
            .arg(escapeHBaseShellString(table), escapeHBaseShellString(cf));
    }
    return QStringLiteral("alter '%1', %2")
        .arg(escapeHBaseShellString(table), formatColumnFamilyShellOptions(family));
}

QString buildHBaseRestSchemaJson(const QString &tableName,
                                 const QVector<HBaseColumnFamilySpec> &families) {
    const QString table = validateHBaseTableName(tableName);
    if (families.isEmpty())
        throw std::runtime_error(trText(QStringLiteral("至少需要定义一个列族")).toUtf8().constData());

    QJsonArray colArr;
    for (int i = 0; i < int(families.size()); ++i) {
        const auto &cf = families.at(i);
        const QString cfName = validateHBaseColumnFamily(cf.name);
        QJsonObject cfObj;
        cfObj.insert(QStringLiteral("name"), cfName);
        cfObj.insert(QStringLiteral("VERSIONS"), clampInt(cf.versions, 1, 65535));
        if (cf.minVersions > 0)
            cfObj.insert(QStringLiteral("MIN_VERSIONS"), clampInt(cf.minVersions, 0, cf.versions));
        if (cf.ttlSeconds >= 0 && cf.ttlSeconds < std::numeric_limits<int>::max())
            cfObj.insert(QStringLiteral("TTL"), cf.ttlSeconds);
        cfObj.insert(QStringLiteral("COMPRESSION"), normalizeCompression(cf.compression));
        cfObj.insert(QStringLiteral("BLOOMFILTER"), normalizeBloomFilter(cf.bloomFilter));
        if (cf.blockSizeBytes > 0)
            cfObj.insert(QStringLiteral("BLOCKSIZE"), clampInt(cf.blockSizeBytes, 1024, 16 * 1024 * 1024));
        cfObj.insert(QStringLiteral("IN_MEMORY"), cf.inMemory);
        const QString enc = normalizeDataBlockEncoding(cf.dataBlockEncoding);
        if (enc != QLatin1String("NONE"))
            cfObj.insert(QStringLiteral("DATA_BLOCK_ENCODING"), enc);
        colArr.append(cfObj);
    }

    QJsonObject root;
    root.insert(QStringLiteral("name"), table);
    root.insert(QStringLiteral("ColumnSchema"), colArr);
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

// ---------------------------------------------------------------------------
// 2. RowKey Prefix/Range Scanner & Multi-Version Cell Timeline
// ---------------------------------------------------------------------------

QString buildHBaseRowsCommand(const QString &tableName, const QString &startRow) {
    const QString table = validateHBaseTableName(tableName);
    if (containsControlChars(startRow))
        throw std::runtime_error(trText(QStringLiteral("起始 RowKey 不能包含控制字符")).toUtf8().constData());
    QJsonObject cmd;
    cmd.insert(QStringLiteral("operation"), QStringLiteral("rows"));
    cmd.insert(QStringLiteral("table"), table);
    if (!startRow.isEmpty())
        cmd.insert(QStringLiteral("startRow"), startRow);
    return compactJsonObject(cmd);
}

QVector<HBaseRowEntry> parseHBaseRowsResult(const QueryResult &result) {
    QVector<HBaseRowEntry> rows;
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &rowVals = result.rows.at(r);
        if (rowVals.isEmpty())
            continue;
        QString keyB64 = rowVals.at(0).toString();
        const QString docText = (rowVals.size() >= 2) ? rowVals.at(1).toString() : QString{};

        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(docText.toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject())
            continue;

        const QJsonObject entryObj = doc.object();
        if (keyB64.isEmpty())
            keyB64 = entryObj.value(QStringLiteral("key")).toString();

        HBaseRowEntry entry;
        entry.rawKeyBase64 = keyB64;
        entry.keyUtf8 = decodeHBaseBase64(keyB64, HBaseValueEncoding::Utf8);
        entry.keyHex = decodeHBaseBase64(keyB64, HBaseValueEncoding::Hex);

        QMap<QString, HBaseCellTimeline> timelineMap;
        const QJsonArray cells = entryObj.value(QStringLiteral("Cell")).toArray();
        for (int c = 0; c < int(cells.size()); ++c) {
            const QJsonObject cellObj = cells.at(c).toObject();
            const QString colB64 = cellObj.value(QStringLiteral("column")).toString();
            const QString decodedCol = decodeHBaseBase64(colB64, HBaseValueEncoding::Utf8);
            const int sep = decodedCol.indexOf(QLatin1Char(':'));
            const QString cf = (sep >= 0) ? decodedCol.left(sep) : decodedCol;
            const QString qualifier = (sep >= 0) ? decodedCol.mid(sep + 1) : QString{};
            const QString valB64 = cellObj.value(QStringLiteral("$")).toString();
            const qint64 ts = jsonInteger(cellObj.value(QStringLiteral("timestamp")), 0);

            HBaseCellVersion ver;
            ver.columnFamily = cf;
            ver.qualifier = qualifier;
            ver.column = formatColumnQualifier(cf, qualifier);
            ver.timestampMs = ts;
            ver.timestampFormatted = formatHBaseTimestamp(ts);
            ver.rawValueBase64 = valB64;
            ver.valueUtf8 = decodeHBaseBase64(valB64, HBaseValueEncoding::Utf8);
            ver.valueHex = decodeHBaseBase64(valB64, HBaseValueEncoding::Hex);

            auto &tl = timelineMap[ver.column];
            tl.column = ver.column;
            tl.columnFamily = cf;
            tl.qualifier = qualifier;
            tl.versions.append(ver);
        }

        for (auto it = timelineMap.begin(); it != timelineMap.end(); ++it) {
            std::sort(it.value().versions.begin(), it.value().versions.end(),
                      [](const HBaseCellVersion &a, const HBaseCellVersion &b) {
                          return a.timestampMs > b.timestampMs;
                      });
            for (int v = 0; v < int(it.value().versions.size()); ++v)
                entry.allCells.append(it.value().versions.at(v));
            entry.timelines.append(it.value());
        }
        rows.append(entry);
    }
    return rows;
}

// ---------------------------------------------------------------------------
// 3. Everyday CRUD Shell Builders & CSV/JSON Export Helpers
// ---------------------------------------------------------------------------

QString buildHBaseGetShell(const QString &tableName,
                           const QString &rowKey,
                           const QString &columnFamily,
                           const QString &qualifier,
                           int versions) {
    const QString table = validateHBaseTableName(tableName);
    const QString rk = validateNonEmptyTarget(rowKey, trText(QStringLiteral("RowKey")));
    const int verCount = clampInt(versions, 1, 65535);
    QStringList opts;
    if (!columnFamily.trimmed().isEmpty()) {
        const QString cf = validateHBaseColumnFamily(columnFamily);
        const QString col = qualifier.isEmpty() ? cf : formatColumnQualifier(cf, qualifier);
        opts.append(QStringLiteral("COLUMN => '%1'").arg(escapeHBaseShellString(col)));
    }
    if (verCount > 1)
        opts.append(QStringLiteral("VERSIONS => %1").arg(verCount));
    if (opts.isEmpty()) {
        return QStringLiteral("get '%1', '%2'")
            .arg(escapeHBaseShellString(table), escapeHBaseShellString(rk));
    }
    return QStringLiteral("get '%1', '%2', {%3}")
        .arg(escapeHBaseShellString(table), escapeHBaseShellString(rk), opts.join(QStringLiteral(", ")));
}

QString buildHBasePutShell(const HBaseCrudInput &input) {
    const QString table = validateHBaseTableName(input.table);
    const QString rk = validateNonEmptyTarget(input.rowKey, trText(QStringLiteral("RowKey")));
    const QString cf = validateHBaseColumnFamily(input.columnFamily);
    const QString col = input.qualifier.isEmpty() ? cf : formatColumnQualifier(cf, input.qualifier);
    if (input.timestampMs > 0) {
        return QStringLiteral("put '%1', '%2', '%3', '%4', %5")
            .arg(escapeHBaseShellString(table), escapeHBaseShellString(rk),
                 escapeHBaseShellString(col), escapeHBaseShellString(input.value))
            .arg(input.timestampMs);
    }
    return QStringLiteral("put '%1', '%2', '%3', '%4'")
        .arg(escapeHBaseShellString(table), escapeHBaseShellString(rk),
             escapeHBaseShellString(col), escapeHBaseShellString(input.value));
}

QString buildHBaseDeleteShell(const HBaseCrudInput &input, bool deleteAllVersions) {
    const QString table = validateHBaseTableName(input.table);
    const QString rk = validateNonEmptyTarget(input.rowKey, trText(QStringLiteral("RowKey")));
    if (input.columnFamily.trimmed().isEmpty()) {
        return QStringLiteral("deleteall '%1', '%2'")
            .arg(escapeHBaseShellString(table), escapeHBaseShellString(rk));
    }
    const QString cf = validateHBaseColumnFamily(input.columnFamily);
    const QString col = input.qualifier.isEmpty() ? cf : formatColumnQualifier(cf, input.qualifier);
    if (deleteAllVersions) {
        return QStringLiteral("deleteall '%1', '%2', '%3'")
            .arg(escapeHBaseShellString(table), escapeHBaseShellString(rk), escapeHBaseShellString(col));
    }
    if (input.timestampMs > 0) {
        return QStringLiteral("delete '%1', '%2', '%3', %4")
            .arg(escapeHBaseShellString(table), escapeHBaseShellString(rk), escapeHBaseShellString(col))
            .arg(input.timestampMs);
    }
    return QStringLiteral("delete '%1', '%2', '%3'")
        .arg(escapeHBaseShellString(table), escapeHBaseShellString(rk), escapeHBaseShellString(col));
}

QString buildHBaseIncrementShell(const HBaseCrudInput &input) {
    const QString table = validateHBaseTableName(input.table);
    const QString rk = validateNonEmptyTarget(input.rowKey, trText(QStringLiteral("RowKey")));
    const QString cf = validateHBaseColumnFamily(input.columnFamily);
    const QString col = input.qualifier.isEmpty() ? cf : formatColumnQualifier(cf, input.qualifier);
    return QStringLiteral("incr '%1', '%2', '%3', %4")
        .arg(escapeHBaseShellString(table), escapeHBaseShellString(rk), escapeHBaseShellString(col))
        .arg(input.incrementAmount);
}

QString buildHBaseAppendShell(const HBaseCrudInput &input) {
    const QString table = validateHBaseTableName(input.table);
    const QString rk = validateNonEmptyTarget(input.rowKey, trText(QStringLiteral("RowKey")));
    const QString cf = validateHBaseColumnFamily(input.columnFamily);
    const QString col = input.qualifier.isEmpty() ? cf : formatColumnQualifier(cf, input.qualifier);
    return QStringLiteral("append '%1', '%2', '%3', '%4'")
        .arg(escapeHBaseShellString(table), escapeHBaseShellString(rk),
             escapeHBaseShellString(col), escapeHBaseShellString(input.value));
}

QString exportHBaseCellsJson(const QVector<HBaseRowEntry> &rows, HBaseValueEncoding encoding) {
    QJsonArray out;
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &row = rows.at(r);
        QJsonObject rowObj;
        rowObj.insert(QStringLiteral("rowKey"),
                      encoding == HBaseValueEncoding::Hex ? row.keyHex : row.keyUtf8);
        rowObj.insert(QStringLiteral("rowKeyBase64"), row.rawKeyBase64);
        QJsonArray cellsArr;
        for (int c = 0; c < int(row.allCells.size()); ++c) {
            const auto &cell = row.allCells.at(c);
            QJsonObject cObj;
            cObj.insert(QStringLiteral("column"), cell.column);
            cObj.insert(QStringLiteral("timestamp"), cell.timestampMs);
            cObj.insert(QStringLiteral("timestampFormatted"), cell.timestampFormatted);
            cObj.insert(QStringLiteral("value"),
                        encoding == HBaseValueEncoding::Hex ? cell.valueHex : cell.valueUtf8);
            cObj.insert(QStringLiteral("valueBase64"), cell.rawValueBase64);
            cellsArr.append(cObj);
        }
        rowObj.insert(QStringLiteral("cells"), cellsArr);
        out.append(rowObj);
    }
    return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Indented));
}

QString exportHBaseCellsCsv(const QVector<HBaseRowEntry> &rows, HBaseValueEncoding encoding) {
    QStringList lines;
    lines.append(QStringLiteral("row_key,column,timestamp_ms,timestamp_utc,value"));
    for (int r = 0; r < int(rows.size()); ++r) {
        const auto &row = rows.at(r);
        const QString key = encoding == HBaseValueEncoding::Hex ? row.keyHex : row.keyUtf8;
        for (int c = 0; c < int(row.allCells.size()); ++c) {
            const auto &cell = row.allCells.at(c);
            const QString val = encoding == HBaseValueEncoding::Hex ? cell.valueHex : cell.valueUtf8;
            const QStringList fields = QStringList{
                csvEscapeField(key),
                csvEscapeField(cell.column),
                QString::number(cell.timestampMs),
                csvEscapeField(cell.timestampFormatted),
                csvEscapeField(val)
            };
            lines.append(fields.join(QLatin1Char(',')));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// 4. DBA: Region Distribution, Compaction, Split/Merge, Snapshots & Balancer
// ---------------------------------------------------------------------------

HBaseRegionSkewReport analyzeHBaseRegionSkew(const QVector<HBaseRegionMetric> &regions) {
    HBaseRegionSkewReport report;
    if (regions.isEmpty()) {
        report.summary = trText(QStringLiteral("无 Region 样本数据"));
        return report;
    }

    QMap<QString, int> serverCounts;
    for (int i = 0; i < int(regions.size()); ++i) {
        const auto &m = regions.at(i);
        const QString srv = m.serverName.trimmed().isEmpty()
            ? trText(QStringLiteral("未知节点")) : m.serverName.trimmed();
        serverCounts[srv] += 1;
        if (m.requestCount >= report.maxRequestCount) {
            report.maxRequestCount = m.requestCount;
            report.hottestRegion = m.regionName;
        }
    }

    report.totalRegions = int(regions.size());
    report.serverCount = int(serverCounts.size());
    report.minRegionCount = std::numeric_limits<qint64>::max();

    for (auto it = serverCounts.constBegin(); it != serverCounts.constEnd(); ++it) {
        report.regionsPerServer.append(qMakePair(it.key(), it.value()));
        if (it.value() > report.maxRegionCount) {
            report.maxRegionCount = it.value();
            report.hottestServer = it.key();
        }
        if (it.value() < report.minRegionCount)
            report.minRegionCount = it.value();
    }

    std::sort(report.regionsPerServer.begin(), report.regionsPerServer.end(),
              [](const QPair<QString, int> &a, const QPair<QString, int> &b) {
                  if (a.second != b.second)
                      return a.second > b.second;
                  return a.first < b.first;
              });

    const double avg = double(report.totalRegions) / double(std::max(1, report.serverCount));
    report.skewRatio = avg > 0.0 ? (double(report.maxRegionCount) / avg) : 0.0;
    report.isHotSpot = (report.serverCount >= 2 && report.maxRegionCount >= 2 && report.skewRatio >= 1.5);

    if (report.isHotSpot) {
        report.summary = trText(QStringLiteral("检测到 Region 分布倾斜：共 %1 个 Region 分布在 %2 台节点，最热节点 %3（%4 个，倾斜比 %5）"))
            .arg(report.totalRegions)
            .arg(report.serverCount)
            .arg(report.hottestServer)
            .arg(report.maxRegionCount)
            .arg(QString::number(report.skewRatio, 'f', 2));
    } else {
        report.summary = trText(QStringLiteral("Region 分布均衡：共 %1 个 Region 分布在 %2 台节点，倾斜比 %3"))
            .arg(report.totalRegions)
            .arg(report.serverCount)
            .arg(QString::number(report.skewRatio, 'f', 2));
    }
    return report;
}

QString buildHBaseClusterStatusShell(bool detailed) {
    return detailed ? QStringLiteral("status 'detailed'") : QStringLiteral("status 'simple'");
}

QString buildHBaseMetaRegionScanShell(const QString &tableFilter) {
    const QString filter = tableFilter.trimmed();
    if (filter.isEmpty()) {
        return QStringLiteral("scan 'hbase:meta', {COLUMNS => ['info:server', 'info:state', 'info:regioninfo']}");
    }
    const QString table = validateHBaseTableName(filter);
    return QStringLiteral("scan 'hbase:meta', {ROWPREFIXFILTER => '%1,', COLUMNS => ['info:server', 'info:state', 'info:regioninfo']}")
        .arg(escapeHBaseShellString(table));
}

QString buildHBaseTableToggleShell(const QString &tableName, bool enable) {
    const QString table = validateHBaseTableName(tableName);
    return QStringLiteral("%1 '%2'")
        .arg(enable ? QStringLiteral("enable") : QStringLiteral("disable"),
             escapeHBaseShellString(table));
}

QString buildHBaseFlushShell(const QString &target) {
    const QString t = validateNonEmptyTarget(target, trText(QStringLiteral("表或 Region 名称")));
    return QStringLiteral("flush '%1'").arg(escapeHBaseShellString(t));
}

QString buildHBaseCompactionShell(const QString &target, bool major) {
    const QString t = validateNonEmptyTarget(target, trText(QStringLiteral("表或 Region 名称")));
    return QStringLiteral("%1 '%2'")
        .arg(major ? QStringLiteral("major_compact") : QStringLiteral("compact"),
             escapeHBaseShellString(t));
}

QString buildHBaseSplitShell(const QString &tableOrRegion, const QString &splitPoint) {
    const QString t = validateNonEmptyTarget(tableOrRegion, trText(QStringLiteral("表或 Region 名称")));
    if (splitPoint.trimmed().isEmpty())
        return QStringLiteral("split '%1'").arg(escapeHBaseShellString(t));
    return QStringLiteral("split '%1', '%2'")
        .arg(escapeHBaseShellString(t), escapeHBaseShellString(splitPoint));
}

QString buildHBaseMergeRegionShell(const QString &regionA, const QString &regionB, bool force) {
    const QString a = validateNonEmptyTarget(regionA, trText(QStringLiteral("源 Region A")));
    const QString b = validateNonEmptyTarget(regionB, trText(QStringLiteral("源 Region B")));
    if (force) {
        return QStringLiteral("merge_region '%1', '%2', true")
            .arg(escapeHBaseShellString(a), escapeHBaseShellString(b));
    }
    return QStringLiteral("merge_region '%1', '%2'")
        .arg(escapeHBaseShellString(a), escapeHBaseShellString(b));
}

QString buildHBaseSnapshotShell(const QString &tableName, const QString &snapshotName) {
    const QString table = validateHBaseTableName(tableName);
    const QString snap = validateHBaseSnapshotName(snapshotName);
    return QStringLiteral("snapshot '%1', '%2'")
        .arg(escapeHBaseShellString(table), escapeHBaseShellString(snap));
}

QString buildHBaseCloneSnapshotShell(const QString &snapshotName, const QString &targetTable) {
    const QString snap = validateHBaseSnapshotName(snapshotName);
    const QString table = validateHBaseTableName(targetTable);
    return QStringLiteral("clone_snapshot '%1', '%2'")
        .arg(escapeHBaseShellString(snap), escapeHBaseShellString(table));
}

QString buildHBaseRestoreSnapshotShell(const QString &snapshotName) {
    const QString snap = validateHBaseSnapshotName(snapshotName);
    return QStringLiteral("restore_snapshot '%1'").arg(escapeHBaseShellString(snap));
}

QString buildHBaseDeleteSnapshotShell(const QString &snapshotName) {
    const QString snap = validateHBaseSnapshotName(snapshotName);
    return QStringLiteral("delete_snapshot '%1'").arg(escapeHBaseShellString(snap));
}

QString buildHBaseListSnapshotsShell() {
    return QStringLiteral("list_snapshots");
}

QString buildHBaseBalancerShell(bool runNow, bool switchEnabled, bool includeSwitch) {
    QStringList lines;
    if (includeSwitch)
        lines.append(QStringLiteral("balance_switch %1").arg(switchEnabled ? QStringLiteral("true") : QStringLiteral("false")));
    if (runNow)
        lines.append(QStringLiteral("balancer"));
    if (lines.isEmpty())
        lines.append(QStringLiteral("balancer_enabled"));
    return lines.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Execution via hbaseOperation
// ---------------------------------------------------------------------------

QueryResult executeHBaseCommand(const ConnectionProfile &profile,
                                const QString &commandJson,
                                const Cancellation &cancel,
                                QueryLimits limits) {
    if (cancel && cancel->load()) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    try {
        QueryLimits bounded = limits;
        bounded.maxRows = int(clampInt64(limits.maxRows, 1, 100));
        bounded.maxBytes = clampInt64(limits.maxBytes, 1024, 16 * 1024 * 1024);
        bounded.maxCellBytes = int(clampInt64(limits.maxCellBytes, 256, 256 * 1024));

        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建 HBase REST 会话"));
            return err;
        }
        return db->execute(commandJson, bounded, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 HBase REST 命令时发生未知错误"));
        return err;
    }
}

} // namespace quesail

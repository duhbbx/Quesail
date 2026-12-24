// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Validation, Escaping & Encoding Helpers
// ---------------------------------------------------------------------------

enum class HBaseValueEncoding {
    Utf8,
    Hex
};

QString validateHBaseTableName(const QString &tableName);
QString validateHBaseColumnFamily(const QString &family);
QString validateHBaseSnapshotName(const QString &snapshotName);
QString escapeHBaseShellString(const QString &value);
QString escapeHBaseJsonString(const QString &value);

QString decodeHBaseBase64(const QString &base64Value,
                          HBaseValueEncoding encoding = HBaseValueEncoding::Utf8);
QString encodeHBaseBase64(const QString &utf8Text);
QString formatHBaseTimestamp(qint64 epochMs);

// ---------------------------------------------------------------------------
// 1. Table & ColumnFamily Schema Inspector & Designer
// ---------------------------------------------------------------------------

struct HBaseColumnFamilySpec {
    QString name;
    int versions = 1;
    int minVersions = 0;
    int ttlSeconds = -1; // -1 or INT_MAX means FOREVER
    QString compression = QStringLiteral("NONE");
    QString bloomFilter = QStringLiteral("ROW");
    int blockSizeBytes = 65536;
    bool inMemory = false;
    QString dataBlockEncoding = QStringLiteral("NONE");
};

struct HBaseTableSchema {
    QString name;
    bool isMeta = false;
    QVector<HBaseColumnFamilySpec> columnFamilies;
    QString rawJson;
};

QString buildHBaseTablesCommand();
QString buildHBaseSchemaCommand(const QString &tableName);
QStringList parseHBaseTablesResult(const QueryResult &result);
HBaseTableSchema parseHBaseTableSchema(const QueryResult &result);
HBaseTableSchema parseHBaseTableSchemaJson(const QString &jsonText);

QString buildHBaseCreateTableShell(const QString &tableName,
                                   const QVector<HBaseColumnFamilySpec> &families,
                                   const QStringList &splitKeys = {});
QString buildHBaseAlterColumnFamilyShell(const QString &tableName,
                                         const HBaseColumnFamilySpec &family,
                                         bool isDelete = false);
QString buildHBaseRestSchemaJson(const QString &tableName,
                                 const QVector<HBaseColumnFamilySpec> &families);

// ---------------------------------------------------------------------------
// 2. RowKey Prefix/Range Scanner & Multi-Version Cell Timeline
// ---------------------------------------------------------------------------

struct HBaseCellVersion {
    QString columnFamily;
    QString qualifier;
    QString column; // cf:qualifier
    qint64 timestampMs = 0;
    QString timestampFormatted;
    QString rawValueBase64;
    QString valueUtf8;
    QString valueHex;
};

struct HBaseCellTimeline {
    QString column; // cf:qualifier
    QString columnFamily;
    QString qualifier;
    QVector<HBaseCellVersion> versions; // sorted by timestampMs descending
};

struct HBaseRowEntry {
    QString rawKeyBase64;
    QString keyUtf8;
    QString keyHex;
    QVector<HBaseCellTimeline> timelines; // sorted by column ascending
    QVector<HBaseCellVersion> allCells;   // sorted by column asc, timestampMs desc
};

QString buildHBaseRowsCommand(const QString &tableName, const QString &startRow = {});
QVector<HBaseRowEntry> parseHBaseRowsResult(const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Everyday CRUD Shell Builders & CSV/JSON Export Helpers
// ---------------------------------------------------------------------------

struct HBaseCrudInput {
    QString table;
    QString rowKey;
    QString columnFamily;
    QString qualifier;
    QString value;
    qint64 timestampMs = 0;
    qint64 incrementAmount = 1;
};

QString buildHBaseGetShell(const QString &tableName,
                           const QString &rowKey,
                           const QString &columnFamily = {},
                           const QString &qualifier = {},
                           int versions = 1);
QString buildHBasePutShell(const HBaseCrudInput &input);
QString buildHBaseDeleteShell(const HBaseCrudInput &input, bool deleteAllVersions = false);
QString buildHBaseIncrementShell(const HBaseCrudInput &input);
QString buildHBaseAppendShell(const HBaseCrudInput &input);

QString exportHBaseCellsJson(const QVector<HBaseRowEntry> &rows,
                             HBaseValueEncoding encoding = HBaseValueEncoding::Utf8);
QString exportHBaseCellsCsv(const QVector<HBaseRowEntry> &rows,
                            HBaseValueEncoding encoding = HBaseValueEncoding::Utf8);

// ---------------------------------------------------------------------------
// 4. DBA: Region Distribution, Compaction, Split/Merge, Snapshots & Balancer
// ---------------------------------------------------------------------------

struct HBaseRegionMetric {
    QString serverName;
    QString regionName;
    qint64 requestCount = 0;
    qint64 storefileSizeMb = 0;
};

struct HBaseRegionSkewReport {
    int totalRegions = 0;
    int serverCount = 0;
    QString hottestServer;
    qint64 maxRegionCount = 0;
    qint64 minRegionCount = 0;
    double skewRatio = 0.0;
    bool isHotSpot = false;
    QString hottestRegion;
    qint64 maxRequestCount = 0;
    QVector<QPair<QString, int>> regionsPerServer;
    QString summary;
};

HBaseRegionSkewReport analyzeHBaseRegionSkew(const QVector<HBaseRegionMetric> &regions);

QString buildHBaseClusterStatusShell(bool detailed = true);
QString buildHBaseMetaRegionScanShell(const QString &tableFilter = {});
QString buildHBaseTableToggleShell(const QString &tableName, bool enable);
QString buildHBaseFlushShell(const QString &target);
QString buildHBaseCompactionShell(const QString &target, bool major);
QString buildHBaseSplitShell(const QString &tableOrRegion, const QString &splitPoint = {});
QString buildHBaseMergeRegionShell(const QString &regionA, const QString &regionB, bool force = false);

QString buildHBaseSnapshotShell(const QString &tableName, const QString &snapshotName);
QString buildHBaseCloneSnapshotShell(const QString &snapshotName, const QString &targetTable);
QString buildHBaseRestoreSnapshotShell(const QString &snapshotName);
QString buildHBaseDeleteSnapshotShell(const QString &snapshotName);
QString buildHBaseListSnapshotsShell();
QString buildHBaseBalancerShell(bool runNow = true, bool switchEnabled = true, bool includeSwitch = false);

// ---------------------------------------------------------------------------
// 5. Bounded Live Execution via hbaseOperation
// ---------------------------------------------------------------------------

QueryResult executeHBaseCommand(const ConnectionProfile &profile,
                                const QString &commandJson,
                                const Cancellation &cancel,
                                QueryLimits limits = {100, 4 * 1024 * 1024, 65536});

} // namespace quesail

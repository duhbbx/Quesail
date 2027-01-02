// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_chunk_verify.hpp"

#include "migration_engine_internal.hpp"
#include "quesail/i18n.hpp"

#include <QDate>
#include <QDateTime>
#include <QHash>
#include <QTime>
#include <algorithm>
#include <cstdint>

namespace quesail {
namespace {

constexpr std::uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

void hashBytes(std::uint64_t &h, const char *data, int len) {
    for (int i = 0; i < len; ++i) {
        h ^= static_cast<unsigned char>(data[i]);
        h *= kFnvPrime;
    }
}

QByteArray canonicalCellBytes(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QByteArrayLiteral("\x01NULL\x01");
    const int t = v.userType();
    if (t == QMetaType::Bool)
        return v.toBool() ? QByteArrayLiteral("1") : QByteArrayLiteral("0");
    if (t == QMetaType::QByteArray)
        return v.toByteArray().toHex();
    if (t == QMetaType::QDateTime)
        return v.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")).toUtf8();
    if (t == QMetaType::QDate)
        return v.toDate().toString(Qt::ISODate).toUtf8();
    if (t == QMetaType::QTime)
        return v.toTime().toString(QStringLiteral("HH:mm:ss")).toUtf8();
    return v.toString().toUtf8();
}

struct EdgeDigest {
    qint64 rows = 0;
    std::uint64_t xorHash = 0;
    QString error;
};

EdgeDigest computeEdgeDigest(Database &db,
                             const ConnectionProfile &profile,
                             const CatalogNode &node,
                             const QStringList &quotedCols,
                             const QString &wherePred,
                             const Cancellation &cancel) {
    EdgeDigest out;
    const QString qualified = tableQualifiedName(profile, node);
    QString sql = QStringLiteral("SELECT %1 FROM %2")
                      .arg(quotedCols.join(QStringLiteral(", ")), qualified);
    if (!wherePred.trimmed().isEmpty())
        sql += QStringLiteral(" WHERE ") + wherePred;

    auto consume = [&](const QVector<QVector<QVariant>> &rows) -> bool {
        for (int r = 0; r < int(rows.size()); ++r) {
            out.xorHash ^= computeCanonicalRowHash64(rows.at(r));
            ++out.rows;
        }
        return !(cancel && cancel->load());
    };

    if (db.hasTrait(DriverTraitId::StreamReader)) {
        const StreamReadResult sr = db.asTrait<IStreamReader>()->streamQuery(sql, 2000, consume, cancel);
        if (sr.supported) {
            out.error = sr.error;
            return out;
        }
    }

    qint64 offset = 0;
    constexpr int kPage = 2000;
    while (!(cancel && cancel->load())) {
        QStringList preds;
        if (!wherePred.trimmed().isEmpty())
            preds.append(wherePred);
        const QString pSql = migration_detail::buildFilteredPagedSelectSql(
            profile, node, quotedCols, {}, preds, offset, kPage);
        const QueryResult qr = db.execute(pSql, {kPage + 1, 32 * 1024 * 1024, 1048576}, cancel);
        if (!qr.error.isEmpty()) {
            out.error = qr.error;
            return out;
        }
        if (qr.rows.isEmpty())
            break;
        consume(qr.rows);
        offset += int(qr.rows.size());
        if (int(qr.rows.size()) < kPage)
            break;
    }
    return out;
}

QString pkKeyString(const QVector<QVariant> &row, const QVector<int> &pkColIndices) {
    QStringList parts;
    parts.reserve(int(pkColIndices.size()));
    for (int i = 0; i < int(pkColIndices.size()); ++i) {
        const int idx = pkColIndices.at(i);
        parts.append(idx < int(row.size()) ? QString::fromUtf8(canonicalCellBytes(row.at(idx))) : QString());
    }
    return parts.join(QLatin1Char('\x1f'));
}

} // namespace

std::uint64_t computeCanonicalRowHash64(const QVector<QVariant> &row) {
    std::uint64_t h = kFnvOffset;
    const char sep = '\x1f';
    for (int c = 0; c < int(row.size()); ++c) {
        if (c > 0) hashBytes(h, &sep, 1);
        const QByteArray bytes = canonicalCellBytes(row.at(c));
        hashBytes(h, bytes.constData(), int(bytes.size()));
    }
    return h;
}

ChunkVerifyResult verifyChunkFingerprint(Database &srcDb,
                                         const ConnectionProfile &source,
                                         const CatalogNode &srcTableNode,
                                         Database &dstDb,
                                         const ConnectionProfile &target,
                                         const CatalogNode &dstTableNode,
                                         const MigrationShard &shard,
                                         const QStringList &srcQuotedCols,
                                         const QStringList &dstQuotedCols,
                                         const Cancellation &cancel) {
    ChunkVerifyResult out;
    out.chunkId = shard.chunkId;
    out.tableKey = shard.tableKey;

    if (srcDb.hasTrait(DriverTraitId::ChunkDigest) && dstDb.hasTrait(DriverTraitId::ChunkDigest)) {
        ChunkDigestRequest sReq;
        sReq.qualifiedTable = tableQualifiedName(source, srcTableNode);
        sReq.quotedColumns = srcQuotedCols;
        sReq.wherePredicate = shard.predicateSql;

        ChunkDigestRequest dReq;
        dReq.qualifiedTable = tableQualifiedName(target, dstTableNode);
        dReq.quotedColumns = dstQuotedCols;
        dReq.wherePredicate = shard.predicateSql;

        const ChunkDigestResult sRes = srcDb.asTrait<IChunkDigest>()->computeChunkDigest(sReq, cancel);
        const ChunkDigestResult dRes = dstDb.asTrait<IChunkDigest>()->computeChunkDigest(dReq, cancel);
        if (sRes.supported && dRes.supported && sRes.error.isEmpty() && dRes.error.isEmpty() &&
            sRes.engineLabel == dRes.engineLabel) {
            out.pushdownUsed = true;
            out.engineLabel = sRes.engineLabel;
            out.sourceRows = sRes.rowCount;
            out.targetRows = dRes.rowCount;
            out.sourceDigest = sRes.digest;
            out.targetDigest = dRes.digest;
            out.matched = (sRes.rowCount == dRes.rowCount) && (sRes.digest == dRes.digest);
            return out;
        }
    }

    // Universal edge-hash fallback ensuring cross-dialect consistency across ALL DB pairs.
    const EdgeDigest sEdge = computeEdgeDigest(srcDb, source, srcTableNode, srcQuotedCols, shard.predicateSql, cancel);
    if (!sEdge.error.isEmpty()) {
        out.error = sEdge.error;
        return out;
    }
    const EdgeDigest dEdge = computeEdgeDigest(dstDb, target, dstTableNode, dstQuotedCols, shard.predicateSql, cancel);
    if (!dEdge.error.isEmpty()) {
        out.error = dEdge.error;
        return out;
    }
    out.pushdownUsed = false;
    out.engineLabel = QStringLiteral("Edge FNV-1a 64-bit XOR");
    out.sourceRows = sEdge.rows;
    out.targetRows = dEdge.rows;
    out.sourceDigest = sEdge.xorHash;
    out.targetDigest = dEdge.xorHash;
    out.matched = (sEdge.rows == dEdge.rows) && (sEdge.xorHash == dEdge.xorHash);
    return out;
}

static void bisectRecursive(Database &srcDb,
                            const ConnectionProfile &source,
                            const CatalogNode &srcTableNode,
                            Database &dstDb,
                            const ConnectionProfile &target,
                            const CatalogNode &dstTableNode,
                            const MigrationShard &shard,
                            const QStringList &srcQuotedCols,
                            const QStringList &dstQuotedCols,
                            const QVector<int> &pkColIndices,
                            int leafThreshold,
                            int depth,
                            int maxDepth,
                            int maxDiffs,
                            QVector<ChunkDiffEntry> &diffs,
                            const Cancellation &cancel) {
    if ((cancel && cancel->load()) || int(diffs.size()) >= maxDiffs)
        return;

    const ChunkVerifyResult check = verifyChunkFingerprint(
        srcDb, source, srcTableNode, dstDb, target, dstTableNode, shard,
        srcQuotedCols, dstQuotedCols, cancel);
    if (check.error.isEmpty() && check.matched)
        return;

    const qint64 maxRows = qMax(check.sourceRows, check.targetRows);
    if (depth < maxDepth && maxRows > leafThreshold) {
        const auto split = splitMigrationShardInHalf(shard, source.driver);
        if (split.has_value()) {
            bisectRecursive(srcDb, source, srcTableNode, dstDb, target, dstTableNode,
                            split->first, srcQuotedCols, dstQuotedCols, pkColIndices,
                            leafThreshold, depth + 1, maxDepth, maxDiffs, diffs, cancel);
            bisectRecursive(srcDb, source, srcTableNode, dstDb, target, dstTableNode,
                            split->second, srcQuotedCols, dstQuotedCols, pkColIndices,
                            leafThreshold, depth + 1, maxDepth, maxDiffs, diffs, cancel);
            return;
        }
    }

    // Leaf diff comparison.
    auto fetchAll = [&](Database &db, const ConnectionProfile &prof, const CatalogNode &node,
                        const QStringList &cols) -> QHash<QString, QVector<QVariant>> {
        QHash<QString, QVector<QVariant>> map;
        QString sql = QStringLiteral("SELECT %1 FROM %2")
                          .arg(cols.join(QStringLiteral(", ")),
                               tableQualifiedName(prof, node));
        if (!shard.predicateSql.trimmed().isEmpty())
            sql += QStringLiteral(" WHERE ") + shard.predicateSql;
        const QueryResult qr = db.execute(sql, {qMax(500, leafThreshold * 4), 16 * 1024 * 1024, 1048576}, cancel);
        if (qr.error.isEmpty()) {
            for (int r = 0; r < int(qr.rows.size()); ++r)
                map.insert(pkKeyString(qr.rows.at(r), pkColIndices), qr.rows.at(r));
        }
        return map;
    };

    const auto srcMap = fetchAll(srcDb, source, srcTableNode, srcQuotedCols);
    const auto dstMap = fetchAll(dstDb, target, dstTableNode, dstQuotedCols);

    for (auto it = srcMap.cbegin(); it != srcMap.cend() && int(diffs.size()) < maxDiffs; ++it) {
        const auto dIt = dstMap.constFind(it.key());
        QVariantList pkVals;
        for (int i = 0; i < int(pkColIndices.size()); ++i)
            pkVals.append(it.value().value(pkColIndices.at(i)));
        if (dIt == dstMap.constEnd()) {
            ChunkDiffEntry e;
            e.kind = ChunkDiffKind::MissingInTarget;
            e.pkValues = pkVals;
            e.pkSummary = it.key();
            e.sourceRow = it.value();
            diffs.push_back(std::move(e));
        } else if (computeCanonicalRowHash64(it.value()) != computeCanonicalRowHash64(dIt.value())) {
            ChunkDiffEntry e;
            e.kind = ChunkDiffKind::ValueMismatch;
            e.pkValues = pkVals;
            e.pkSummary = it.key();
            e.sourceRow = it.value();
            e.targetRow = dIt.value();
            diffs.push_back(std::move(e));
        }
    }
    for (auto it = dstMap.cbegin(); it != dstMap.cend() && int(diffs.size()) < maxDiffs; ++it) {
        if (!srcMap.contains(it.key())) {
            ChunkDiffEntry e;
            e.kind = ChunkDiffKind::ExtraInTarget;
            for (int i = 0; i < int(pkColIndices.size()); ++i)
                e.pkValues.append(it.value().value(pkColIndices.at(i)));
            e.pkSummary = it.key();
            e.targetRow = it.value();
            diffs.push_back(std::move(e));
        }
    }
}

QVector<ChunkDiffEntry> bisectMismatchedChunk(Database &srcDb,
                                              const ConnectionProfile &source,
                                              const CatalogNode &srcTableNode,
                                              Database &dstDb,
                                              const ConnectionProfile &target,
                                              const CatalogNode &dstTableNode,
                                              const MigrationShard &shard,
                                              const QStringList &srcQuotedCols,
                                              const QStringList &dstQuotedCols,
                                              const QVector<int> &pkColIndices,
                                              int leafThreshold,
                                              int maxDepth,
                                              int maxDiffs,
                                              const Cancellation &cancel) {
    QVector<ChunkDiffEntry> diffs;
    if (pkColIndices.isEmpty())
        return diffs;
    bisectRecursive(srcDb, source, srcTableNode, dstDb, target, dstTableNode,
                    shard, srcQuotedCols, dstQuotedCols, pkColIndices,
                    qMax(16, leafThreshold), 0, qMax(1, maxDepth), qMax(1, maxDiffs),
                    diffs, cancel);
    const QStringList repair = generateChunkRepairSql(target, dstTableNode, dstQuotedCols, pkColIndices, diffs);
    for (int i = 0; i < int(diffs.size()) && i < int(repair.size()); ++i)
        diffs[i].repairSql = repair.at(i);
    return diffs;
}

QStringList generateChunkRepairSql(const ConnectionProfile &target,
                                   const CatalogNode &dstTableNode,
                                   const QStringList &dstQuotedCols,
                                   const QVector<int> &pkColIndices,
                                   const QVector<ChunkDiffEntry> &diffs) {
    QStringList out;
    out.reserve(int(diffs.size()));
    const DatabaseKind k = target.driver;
    const QString qualified = tableQualifiedName(target, dstTableNode);

    auto wherePk = [&](const QVariantList &pkVals) -> QString {
        QStringList conds;
        for (int i = 0; i < int(pkColIndices.size()) && i < int(pkVals.size()); ++i) {
            conds.append(QStringLiteral("%1 = %2")
                             .arg(dstQuotedCols.at(pkColIndices.at(i)),
                                  migration_detail::formatSqlLiteralValue(pkVals.at(i), k)));
        }
        return conds.join(QStringLiteral(" AND "));
    };

    for (int i = 0; i < int(diffs.size()); ++i) {
        const auto &d = diffs.at(i);
        if (d.kind == ChunkDiffKind::MissingInTarget) {
            QStringList vals;
            for (int c = 0; c < int(dstQuotedCols.size()); ++c)
                vals.append(migration_detail::formatSqlLiteralValue(d.sourceRow.value(c), k));
            out.append(QStringLiteral("INSERT INTO %1 (%2) VALUES (%3);")
                           .arg(qualified, dstQuotedCols.join(QStringLiteral(", ")), vals.join(QStringLiteral(", "))));
        } else if (d.kind == ChunkDiffKind::ValueMismatch) {
            QStringList sets;
            for (int c = 0; c < int(dstQuotedCols.size()); ++c) {
                if (pkColIndices.contains(c))
                    continue;
                sets.append(QStringLiteral("%1 = %2")
                                .arg(dstQuotedCols.at(c),
                                     migration_detail::formatSqlLiteralValue(d.sourceRow.value(c), k)));
            }
            if (sets.isEmpty()) {
                out.append(QStringLiteral("-- No non-PK columns to update"));
            } else {
                out.append(QStringLiteral("UPDATE %1 SET %2 WHERE %3;")
                               .arg(qualified, sets.join(QStringLiteral(", ")), wherePk(d.pkValues)));
            }
        } else {
            out.append(QStringLiteral("DELETE FROM %1 WHERE %2;").arg(qualified, wherePk(d.pkValues)));
        }
    }
    return out;
}

} // namespace quesail

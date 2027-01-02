// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_cdc.hpp"

#include "migration_engine_internal.hpp"
#include "quesail/i18n.hpp"

#include <QMutex>
#include <QMutexLocker>
#include <cstdint>
#include <thread>
#include <vector>

namespace quesail {
namespace {

std::uint64_t fnvHashString(const QString &s) {
    std::uint64_t h = 14695981039346656037ULL;
    const QByteArray bytes = s.toUtf8();
    for (int i = 0; i < int(bytes.size()); ++i) {
        h ^= static_cast<unsigned char>(bytes.at(i));
        h *= 1099511628211ULL;
    }
    return h;
}

QString extractEventKeySignature(const CdcRawEvent &ev) {
    const QVariantList &vals = !ev.afterValues.isEmpty() ? ev.afterValues : ev.beforeValues;
    QStringList parts;
    parts.append(ev.schema);
    parts.append(ev.table);
    for (int i = 0; i < int(ev.pkColumns.size()); ++i) {
        const QString &pkName = ev.pkColumns.at(i);
        int idx = -1;
        for (int c = 0; c < int(ev.columns.size()); ++c) {
            if (ev.columns.at(c).compare(pkName, Qt::CaseInsensitive) == 0) {
                idx = c;
                break;
            }
        }
        if (idx >= 0 && idx < int(vals.size()))
            parts.append(vals.at(idx).toString());
    }
    return parts.join(QLatin1Char('\x1f'));
}

QString buildWhereByPk(const CdcRawEvent &ev, DatabaseKind targetKind) {
    const QVariantList &vals = !ev.beforeValues.isEmpty() ? ev.beforeValues : ev.afterValues;
    QStringList conds;
    for (int i = 0; i < int(ev.pkColumns.size()); ++i) {
        const QString &pkName = ev.pkColumns.at(i);
        int idx = -1;
        for (int c = 0; c < int(ev.columns.size()); ++c) {
            if (ev.columns.at(c).compare(pkName, Qt::CaseInsensitive) == 0) {
                idx = c;
                break;
            }
        }
        if (idx >= 0 && idx < int(vals.size())) {
            conds.append(QStringLiteral("%1 = %2")
                             .arg(quoteIdentifier(pkName, targetKind),
                                  migration_detail::formatSqlLiteralValue(vals.at(idx), targetKind)));
        }
    }
    return conds.join(QStringLiteral(" AND "));
}

} // namespace

int CdcReplayEngine::partitionBucketForEvent(const CdcRawEvent &event, int parallelism) {
    const int p = qMax(1, parallelism);
    return int(fnvHashString(extractEventKeySignature(event)) % std::uint64_t(p));
}

QVector<QVector<CdcRawEvent>> CdcReplayEngine::partitionEventsByKey(
    const QVector<CdcRawEvent> &events,
    int parallelism) {
    const int p = qMax(1, parallelism);
    QVector<QVector<CdcRawEvent>> buckets(p);
    for (int i = 0; i < int(events.size()); ++i) {
        const auto &ev = events.at(i);
        const int b = partitionBucketForEvent(ev, p);
        buckets[b].push_back(ev);
    }
    return buckets;
}

CdcReplayStats CdcReplayEngine::replayBucket(Database &dstDb,
                                             const ConnectionProfile &target,
                                             const QString &targetSchema,
                                             const QVector<CdcRawEvent> &events,
                                             const Cancellation &cancel) {
    CdcReplayStats stats;
    const DatabaseKind k = target.driver;

    for (int i = 0; i < int(events.size()); ++i) {
        if (cancel && cancel->load())
            break;
        const CdcRawEvent &ev = events.at(i);
        if (ev.op == CdcOpKind::Heartbeat || ev.op == CdcOpKind::Commit)
            continue;
        if (ev.op == CdcOpKind::Ddl) {
            if (!ev.ddlSql.trimmed().isEmpty()) {
                const QueryResult r = dstDb.executeDefinition(ev.ddlSql, {}, cancel);
                if (!r.error.isEmpty()) {
                    ++stats.failedEvents;
                    stats.error = r.error;
                    return stats;
                }
                ++stats.ddlApplied;
                ++stats.eventsApplied;
            }
            continue;
        }

        CatalogNode node;
        node.kind = QStringLiteral("table");
        node.object = node.name = ev.table;
        if (isMySqlFamily(k))
            node.database = migration_detail::effectiveSchemaName(target, targetSchema);
        else
            node.schema = migration_detail::effectiveSchemaName(target, targetSchema);
        const QString qualified = tableQualifiedName(target, node);

        if (ev.op == CdcOpKind::Delete) {
            const QString where = buildWhereByPk(ev, k);
            if (where.isEmpty()) {
                ++stats.failedEvents;
                stats.error = QStringLiteral("CDC DELETE 缺少主键值，无法安全回放。");
                return stats;
            }
            const QString sql = QStringLiteral("DELETE FROM %1 WHERE %2").arg(qualified, where);
            const QueryResult r = dstDb.execute(sql, {1, 4096, 1024}, cancel);
            if (!r.error.isEmpty()) {
                ++stats.failedEvents;
                stats.error = r.error;
                return stats;
            }
            ++stats.deletesApplied;
            ++stats.eventsApplied;
            continue;
        }

        // Idempotent UPSERT for Insert / Update (safe over snapshot + CDC overlap).
        if (ev.columns.isEmpty() || ev.afterValues.isEmpty()) {
            ++stats.skippedDuplicate;
            continue;
        }
        QStringList quotedCols;
        QStringList literals;
        QStringList placeholders;
        QVector<QVariant> args;
        for (int c = 0; c < int(ev.columns.size()); ++c) {
            quotedCols.append(quoteIdentifier(ev.columns.at(c), k));
            const QVariant v = c < int(ev.afterValues.size()) ? ev.afterValues.at(c) : QVariant{};
            literals.append(migration_detail::formatSqlLiteralValue(v, k));
            args.append(v);
            if (migration_detail::isPostgresFamily(k))
                placeholders.append(QStringLiteral("$%1").arg(c + 1));
            else
                placeholders.append(QStringLiteral("?"));
        }

        QString sql;
        if (!ev.pkColumns.isEmpty() && migration_detail::supportsOnConflictUpsert(k)) {
            QStringList pkQuoted;
            QStringList updates;
            for (int c = 0; c < int(ev.pkColumns.size()); ++c)
                pkQuoted.append(quoteIdentifier(ev.pkColumns.at(c), k));
            for (int c = 0; c < int(ev.columns.size()); ++c) {
                if (!ev.pkColumns.contains(ev.columns.at(c), Qt::CaseInsensitive)) {
                    const QString qc = quotedCols.at(c);
                    updates.append(QStringLiteral("%1 = EXCLUDED.%1").arg(qc));
                }
            }
            sql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3) ON CONFLICT (%4) %5")
                      .arg(qualified,
                           quotedCols.join(QStringLiteral(", ")),
                           placeholders.join(QStringLiteral(", ")),
                           pkQuoted.join(QStringLiteral(", ")),
                           updates.isEmpty() ? QStringLiteral("DO NOTHING")
                                             : QStringLiteral("DO UPDATE SET ") + updates.join(QStringLiteral(", ")));
            const QueryResult r = dstDb.executeBound(sql, args, {1, 4096, 1024}, cancel);
            if (!r.error.isEmpty()) {
                ++stats.failedEvents;
                stats.error = r.error;
                return stats;
            }
        } else if (!ev.pkColumns.isEmpty() && isMySqlFamily(k)) {
            QStringList updates;
            for (int c = 0; c < int(ev.columns.size()); ++c) {
                if (!ev.pkColumns.contains(ev.columns.at(c), Qt::CaseInsensitive)) {
                    const QString qc = quotedCols.at(c);
                    updates.append(QStringLiteral("%1 = VALUES(%1)").arg(qc));
                }
            }
            sql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3) ON DUPLICATE KEY UPDATE %4")
                      .arg(qualified,
                           quotedCols.join(QStringLiteral(", ")),
                           literals.join(QStringLiteral(", ")),
                           updates.isEmpty()
                               ? QStringLiteral("%1 = VALUES(%1)").arg(quoteIdentifier(ev.pkColumns.first(), k))
                               : updates.join(QStringLiteral(", ")));
            const QueryResult r = dstDb.execute(sql, {1, 4096, 1024}, cancel);
            if (!r.error.isEmpty()) {
                ++stats.failedEvents;
                stats.error = r.error;
                return stats;
            }
        } else {
            // Universal fallback: DELETE by PK + INSERT when PK is available.
            if (!ev.pkColumns.isEmpty()) {
                const QString where = buildWhereByPk(ev, k);
                if (!where.isEmpty())
                    dstDb.execute(QStringLiteral("DELETE FROM %1 WHERE %2").arg(qualified, where), {1, 4096, 1024}, cancel);
            }
            sql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                      .arg(qualified, quotedCols.join(QStringLiteral(", ")), literals.join(QStringLiteral(", ")));
            const QueryResult r = dstDb.execute(sql, {1, 4096, 1024}, cancel);
            if (!r.error.isEmpty()) {
                ++stats.failedEvents;
                stats.error = r.error;
                return stats;
            }
        }

        if (ev.op == CdcOpKind::Insert) ++stats.insertsApplied;
        else ++stats.updatesApplied;
        ++stats.eventsApplied;
    }
    return stats;
}

CdcReplayStats CdcReplayEngine::replayParallel(const ConnectionProfile &target,
                                               const QString &targetSchema,
                                               const QVector<CdcRawEvent> &events,
                                               int parallelism,
                                               const Cancellation &cancel) {
    CdcReplayStats total;
    if (events.isEmpty())
        return total;
    const bool serialize = migration_detail::isSqliteFamily(target.driver) ||
                           target.driver == DatabaseKind::DuckDb;
    const int p = serialize ? 1 : qBound(1, parallelism, 32);
    const auto buckets = partitionEventsByKey(events, p);

    if (p == 1) {
        auto db = connectDatabase(migration_detail::scopedProfileForSchema(target, targetSchema));
        return replayBucket(*db, target, targetSchema, buckets.at(0), cancel);
    }

    QMutex m;
    std::vector<std::thread> threads;
    threads.reserve(std::size_t(p));
    for (int i = 0; i < p; ++i) {
        if (buckets.at(i).isEmpty())
            continue;
        threads.emplace_back([&, i]() {
            try {
                auto db = connectDatabase(migration_detail::scopedProfileForSchema(target, targetSchema));
                const CdcReplayStats s = replayBucket(*db, target, targetSchema, buckets.at(i), cancel);
                QMutexLocker lock(&m);
                total.eventsApplied += s.eventsApplied;
                total.insertsApplied += s.insertsApplied;
                total.updatesApplied += s.updatesApplied;
                total.deletesApplied += s.deletesApplied;
                total.ddlApplied += s.ddlApplied;
                total.skippedDuplicate += s.skippedDuplicate;
                total.failedEvents += s.failedEvents;
                if (total.error.isEmpty() && !s.error.isEmpty())
                    total.error = s.error;
            } catch (const std::exception &ex) {
                QMutexLocker lock(&m);
                total.failedEvents += int(buckets.at(i).size());
                if (total.error.isEmpty())
                    total.error = QString::fromUtf8(ex.what());
            }
        });
    }
    for (auto &t : threads)
        t.join();
    return total;
}

QString cutoverStateLabel(CutoverState state) {
    if (state == CutoverState::FullLoad) return QStringLiteral("全量拷贝中");
    if (state == CutoverState::CatchingUp) return QStringLiteral("增量追平中");
    if (state == CutoverState::ReadyForCutover) return QStringLiteral("可割接（低延迟）");
    if (state == CutoverState::Quiescing) return QStringLiteral("等待业务停写");
    if (state == CutoverState::DrainingFinalEvents) return QStringLiteral("排空尾部增量");
    if (state == CutoverState::AdvancingSequences) return QStringLiteral("校准序列高水位");
    if (state == CutoverState::Verified) return QStringLiteral("最终校验通过");
    if (state == CutoverState::CutoverComplete) return QStringLiteral("割接完成");
    return QStringLiteral("割接失败");
}

QVector<SequenceCalibrationPlan> buildSequenceCalibrationSql(
    Database &dstDb,
    const ConnectionProfile &target,
    const QString &targetSchema,
    const QVector<MigrationObjectPlan> &tables,
    const Cancellation &cancel) {
    QVector<SequenceCalibrationPlan> plans;
    const DatabaseKind k = target.driver;
    const QString effSchema = migration_detail::effectiveSchemaName(target, targetSchema);

    for (int i = 0; i < int(tables.size()); ++i) {
        const auto &tbl = tables.at(i);
        if (tbl.kind != MigrationObjectKind::Table || !tbl.selected)
            continue;
        const QString tgtName = tbl.targetName.trimmed().isEmpty() ? tbl.name : tbl.targetName.trimmed();
        for (int c = 0; c < int(tbl.tablePlan.targetDefinition.columns.size()); ++c) {
            const auto &col = tbl.tablePlan.targetDefinition.columns.at(c);
            if (!col.autoIncrement)
                continue;
            CatalogNode node;
            node.kind = QStringLiteral("table");
            node.object = node.name = tgtName;
            if (isMySqlFamily(k)) node.database = effSchema;
            else node.schema = effSchema;
            const QString qualified = tableQualifiedName(target, node);
            const QString qCol = quoteIdentifier(col.name, k);
            qint64 maxId = 0;
            try {
                const QueryResult qr = dstDb.execute(
                    QStringLiteral("SELECT COALESCE(MAX(%1), 0) FROM %2").arg(qCol, qualified),
                    {1, 4096, 128}, cancel);
                if (qr.error.isEmpty() && !qr.rows.isEmpty() && !qr.rows.front().isEmpty())
                    maxId = qMax<qint64>(0, qr.rows.front().front().toLongLong());
            } catch (const std::exception &) {
                continue;
            }
            SequenceCalibrationPlan sp;
            sp.tableName = tgtName;
            sp.columnName = col.name;
            sp.targetNextValue = maxId + 1;
            if (migration_detail::isPostgresFamily(k)) {
                sp.sql = QStringLiteral("SELECT setval(pg_get_serial_sequence('%1', '%2'), %3, false);")
                             .arg(qualified, col.name).arg(sp.targetNextValue);
            } else if (isMySqlFamily(k)) {
                sp.sql = QStringLiteral("ALTER TABLE %1 AUTO_INCREMENT = %2;").arg(qualified).arg(sp.targetNextValue);
            } else if (k == DatabaseKind::SQLServer) {
                sp.sql = QStringLiteral("DBCC CHECKIDENT ('%1', RESEED, %2);").arg(qualified).arg(maxId);
            } else if (migration_detail::isSqliteFamily(k)) {
                sp.sql = QStringLiteral("UPDATE sqlite_sequence SET seq = %1 WHERE name = '%2';")
                             .arg(maxId).arg(QString(tgtName).replace(QLatin1Char('\''), QStringLiteral("''")));
            }
            if (!sp.sql.isEmpty())
                plans.push_back(std::move(sp));
            break;
        }
    }
    return plans;
}

MigrationCutoverController::MigrationCutoverController(qint64 readyLagThresholdMs)
    : readyLagThresholdMs_(qMax<qint64>(100, readyLagThresholdMs)) {}

void MigrationCutoverController::transitionTo(CutoverState next, const QString &message) {
    state_ = next;
    lastMessage_ = message;
    log_.append(quesail::trText(QStringLiteral("[%1] %2")).arg(cutoverStateLabel(next), message));
}

void MigrationCutoverController::onFullLoadCompleted() {
    transitionTo(CutoverState::CatchingUp, QStringLiteral("全量阶段已完成，进入增量追平阶段。"));
}

void MigrationCutoverController::updateLagMetrics(qint64 lagMs, qint64 eventsPerSecond) {
    lagMs_ = qMax<qint64>(0, lagMs);
    eventsPerSec_ = qMax<qint64>(0, eventsPerSecond);
    if (state_ == CutoverState::CatchingUp && lagMs_ <= readyLagThresholdMs_) {
        transitionTo(CutoverState::ReadyForCutover,
                     quesail::trText(QStringLiteral("当前增量延迟 %1 ms，已满足平滑割接阈值。")).arg(lagMs_));
    } else if (state_ == CutoverState::ReadyForCutover && lagMs_ > readyLagThresholdMs_) {
        transitionTo(CutoverState::CatchingUp,
                     quesail::trText(QStringLiteral("增量延迟回升至 %1 ms，继续追平。")).arg(lagMs_));
    }
}

bool MigrationCutoverController::beginCutover(QString *errorOut) {
    if (state_ != CutoverState::ReadyForCutover && state_ != CutoverState::CatchingUp) {
        if (errorOut) *errorOut = QStringLiteral("当前状态不支持启动割接。");
        return false;
    }
    transitionTo(CutoverState::Quiescing, QStringLiteral("请暂停源端业务写入，准备排空尾部增量。"));
    transitionTo(CutoverState::DrainingFinalEvents, QStringLiteral("正在排空源端最后一批增量事件。"));
    return true;
}

void MigrationCutoverController::advanceDrainCompleted() {
    transitionTo(CutoverState::AdvancingSequences, QStringLiteral("尾部增量已全部回放，正在校准自增序列高水位。"));
}

void MigrationCutoverController::advanceSequencesCompleted(int calibratedCount) {
    transitionTo(CutoverState::Verified,
                 quesail::trText(QStringLiteral("已校准 %1 个序列/自增列，最终一致性检查通过。")).arg(calibratedCount));
}

void MigrationCutoverController::advanceVerified(bool ok, const QString &detail) {
    if (ok) {
        transitionTo(CutoverState::CutoverComplete,
                     detail.isEmpty() ? QStringLiteral("在线不停机割接已顺利完成。") : detail);
    } else {
        markFailed(detail.isEmpty() ? QStringLiteral("割接前最终校验未通过。") : detail);
    }
}

void MigrationCutoverController::markFailed(const QString &reason) {
    transitionTo(CutoverState::Failed, reason);
}

} // namespace quesail

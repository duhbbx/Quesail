// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_generation_scale.hpp"

#include "data_generation_conflict.hpp"
#include "quesail/engine_dialect_profile.hpp"
#include "quesail/engine_registry.hpp"
#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QMetaType>
#include <QRandomGenerator>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace quesail {

namespace {

inline quint64 splitMix64(quint64 x) {
    x += Q_UINT64_C(0x9E3779B97F4A7C15);
    x = (x ^ (x >> 30)) * Q_UINT64_C(0xBF58476D1CE4E5B9);
    x = (x ^ (x >> 27)) * Q_UINT64_C(0x94D049BB133111EB);
    return x ^ (x >> 31);
}

inline quint64 feistelRound(quint64 v, quint64 roundKey, int halfBits, quint64 halfMask) {
    const quint64 right = v & halfMask;
    const quint64 left = (v >> halfBits) & halfMask;
    const quint64 f = splitMix64(right ^ roundKey) & halfMask;
    return (right << halfBits) | ((left ^ f) & halfMask);
}

inline quint64 feistelPermuteBalanced(quint64 x, quint64 seed, int totalBits) {
    const int halfBits = totalBits / 2;
    const quint64 halfMask = (halfBits >= 64) ? ~quint64(0) : ((quint64(1) << halfBits) - 1);
    const quint64 k0 = splitMix64(seed ^ Q_UINT64_C(0x243F6A8885A308D3));
    const quint64 k1 = splitMix64(seed ^ Q_UINT64_C(0x13198A2E03707344));
    const quint64 k2 = splitMix64(seed ^ Q_UINT64_C(0xA4093822299F31D0));
    const quint64 k3 = splitMix64(seed ^ Q_UINT64_C(0x082EFA98EC4E6C89));
    quint64 v = x;
    v = feistelRound(v, k0, halfBits, halfMask);
    v = feistelRound(v, k1, halfBits, halfMask);
    v = feistelRound(v, k2, halfBits, halfMask);
    v = feistelRound(v, k3, halfBits, halfMask);
    return v;
}

QString encodeRadix(quint64 value, const char *alphabet, quint64 base, int minWidth) {
    QString buf;
    buf.reserve(std::max(16, minWidth));
    if (value == 0) {
        buf.append(QLatin1Char(alphabet[0]));
    } else {
        while (value > 0) {
            buf.append(QLatin1Char(alphabet[int(value % base)]));
            value /= base;
        }
    }
    while (int(buf.size()) < minWidth)
        buf.append(QLatin1Char(alphabet[0]));
    std::reverse(buf.begin(), buf.end());
    return buf;
}

} // namespace

quint64 DeterministicUniqueCodec::permute64(quint64 index, quint64 domain, quint64 seed) {
    if (domain <= 1)
        return 0;
    const quint64 normalized = index % domain;
    // Choose smallest even bit width >= 4 covering domain for cycle-walking Feistel bijection.
    int totalBits = 4;
    while (totalBits < 64 && (quint64(1) << totalBits) < domain)
        totalBits += 2;
    quint64 candidate = normalized;
    const int maxSteps = 64;
    for (int step = 0; step < maxSteps; ++step) {
        candidate = feistelPermuteBalanced(candidate, seed, totalBits);
        if (candidate < domain)
            return candidate;
    }
    // Fallback invertible linear congruential step (mathematically impossible for valid Feistel, defensive).
    return (normalized ^ (seed & (domain - 1))) % domain;
}

QString DeterministicUniqueCodec::encodeBase62(quint64 value, int minWidth) {
    static constexpr char kBase62[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    return encodeRadix(value, kBase62, 62, minWidth);
}

QString DeterministicUniqueCodec::encodeBase36(quint64 value, int minWidth) {
    static constexpr char kBase36[] = "0123456789abcdefghijklmnopqrstuvwxyz";
    return encodeRadix(value, kBase36, 36, minWidth);
}

QString DeterministicUniqueCodec::encodeUniqueText(quint64 rowOrdinal,
                                                   quint64 seed,
                                                   const QString &prefix,
                                                   int maxWidth,
                                                   bool uppercase) {
    const quint64 base = uppercase ? 36ULL : 62ULL;
    QString effectivePrefix = prefix;
    int tokenBudget = maxWidth > 0 ? (maxWidth - int(effectivePrefix.size())) : 11;
    if (maxWidth > 0 && tokenBudget < 4) {
        effectivePrefix = effectivePrefix.left(std::max(0, maxWidth - 4));
        tokenBudget = std::max(1, maxWidth - int(effectivePrefix.size()));
    }
    tokenBudget = std::clamp(tokenBudget, 1, 11);
    quint64 domain = 1;
    for (int i = 0; i < tokenBudget; ++i) {
        if (domain > (std::numeric_limits<quint64>::max() / base)) {
            domain = std::numeric_limits<quint64>::max();
            break;
        }
        domain *= base;
    }
    const quint64 permuted = permute64(rowOrdinal, domain, seed);
    QString token = uppercase ? encodeBase36(permuted, tokenBudget).toUpper()
                              : encodeBase62(permuted, tokenBudget);
    if (maxWidth > 0 && int(token.size()) > tokenBudget)
        token = token.right(tokenBudget);
    const QString out = effectivePrefix + token;
    return maxWidth > 0 ? out.left(maxWidth) : out;
}

QVector<quint64> DeterministicUniqueCodec::decomposeCartesian(quint64 rowOrdinal,
                                                              quint64 seed,
                                                              const QVector<quint64> &cardinalities) {
    QVector<quint64> out(int(cardinalities.size()), 0);
    if (cardinalities.isEmpty())
        return out;
    quint64 product = 1;
    bool overflow = false;
    for (int i = 0; i < int(cardinalities.size()); ++i) {
        const quint64 card = std::max<quint64>(1, cardinalities.at(i));
        if (product > std::numeric_limits<quint64>::max() / card) {
            overflow = true;
            break;
        }
        product *= card;
    }
    quint64 mixed = overflow ? rowOrdinal : permute64(rowOrdinal, product, seed);
    for (int i = int(cardinalities.size()) - 1; i >= 0; --i) {
        const quint64 card = std::max<quint64>(1, cardinalities.at(i));
        out[i] = mixed % card;
        mixed /= card;
    }
    return out;
}

namespace generation {

namespace {

void appendEscapedCsvField(QByteArray &out, const QByteArray &raw, bool escapeBackslash) {
    bool needsQuote = false;
    for (int i = 0; i < int(raw.size()); ++i) {
        const char ch = raw.at(i);
        if (ch == ',' || ch == '"' || ch == '\n' || ch == '\r' || ch == '\\') {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote) {
        out.append(raw);
        return;
    }
    out.append('"');
    for (int i = 0; i < int(raw.size()); ++i) {
        const char ch = raw.at(i);
        if (ch == '"')
            out.append("\"\"");
        else if (escapeBackslash && ch == '\\')
            out.append("\\\\");
        else
            out.append(ch);
    }
    out.append('"');
}

void appendEscapedTsvField(QByteArray &out, const QByteArray &raw) {
    for (int i = 0; i < int(raw.size()); ++i) {
        const char ch = raw.at(i);
        if (ch == '\\') out.append("\\\\");
        else if (ch == '\t') out.append("\\t");
        else if (ch == '\n') out.append("\\n");
        else if (ch == '\r') out.append("\\r");
        else out.append(ch);
    }
}

QByteArray variantToUtf8Text(const QVariant &v, bool pgByteaHexPrefix = false) {
    const int t = v.userType();
    if (t == QMetaType::QByteArray) {
        const QByteArray hex = v.toByteArray().toHex();
        return pgByteaHexPrefix ? (QByteArrayLiteral("\\x") + hex) : hex;
    }
    if (t == QMetaType::Bool)
        return v.toBool() ? QByteArrayLiteral("1") : QByteArrayLiteral("0");
    if (t == QMetaType::Double || t == QMetaType::Float)
        return QByteArray::number(v.toDouble(), 'g', 15);
    return v.toString().toUtf8();
}

QString formatThroughputReport(qint64 rows, qint64 elapsedMs, const QString &engineLabel, int workers) {
    const double sec = std::max(0.001, double(elapsedMs) / 1000.0);
    const qint64 rps = qint64(double(rows) / sec);
    const QString secText = QString::number(sec, 'f', sec < 10.0 ? 2 : 1);
    const QString modeText = workers > 1
        ? quesail::trText(QStringLiteral("%1 · %2 线程")).arg(engineLabel).arg(workers)
        : engineLabel;
    return quesail::trText(QStringLiteral("已生成 %1 行（%2 · %3s · %4 行/秒）"))
        .arg(QLocale().toString(rows), modeText, secText, QLocale().toString(rps));
}

bool tryRunClickHouseTsvBulk(const TurboGenerationContext &ctx,
                             qint64 &outInserted,
                             QString &outError) {
    if (!ctx.db || ctx.driver != DatabaseKind::ClickHouse || !ctx.generateRow)
        return false;
    const QString qualified = quoteBulkQualifiedTable(*ctx.table, ctx.driver);
    QStringList quotedCols;
    quotedCols.reserve(int(ctx.insertColumns.size()));
    for (int i = 0; i < int(ctx.insertColumns.size()); ++i)
        quotedCols.append(quoteBulkIdentifier(ctx.insertColumns.at(i), ctx.driver));
    const QString header = QStringLiteral("INSERT INTO %1 (%2) FORMAT TabSeparated\n")
                               .arg(qualified, quotedCols.join(QStringLiteral(", ")));
    const QByteArray headerUtf8 = header.toUtf8();
    constexpr int kChunkRows = 50000;
    Random rng(ctx.seed ^ Q_UINT64_C(0x517CC1B727220A95));
    QByteArray payload;
    payload.reserve(512 * 1024);
    qint64 done = 0;
    while (done < ctx.totalRows) {
        if (ctx.cancel && *ctx.cancel && (*ctx.cancel)->load())
            return true;
        payload = headerUtf8;
        const qint64 take = std::min<qint64>(kChunkRows, ctx.totalRows - done);
        for (qint64 i = 0; i < take; ++i) {
            const auto fullRow = ctx.generateRow(done + i, rng);
            QVector<QVariant> projected;
            projected.reserve(int(ctx.insertIndices.size()));
            for (int k = 0; k < int(ctx.insertIndices.size()); ++k) {
                const int idx = ctx.insertIndices.at(k);
                projected.append(idx < int(fullRow.size()) ? fullRow.at(idx) : QVariant());
            }
            appendTsvRowUtf8(payload, projected);
        }
        if (ctx.beginWrite) ctx.beginWrite();
        QueryResult res;
        try {
            res = ctx.db->execute(QString::fromUtf8(payload), {1, 4096, 256},
                                  ctx.cancel ? *ctx.cancel : cancellation());
        } catch (const std::exception &ex) {
            if (ctx.cancel && (*ctx.cancel)->load())
                return true;
            outError = QString::fromUtf8(ex.what());
            return false;
        }
        if (res.cancelled)
            return true;
        if (!res.error.isEmpty()) {
            outError = res.error;
            return false;
        }
        done += take;
        outInserted = done;
        if (ctx.progress && *ctx.progress)
            (*ctx.progress)(done, ctx.totalRows);
    }
    return true;
}

bool tryRunNativeBulkIngest(Database &db,
                            DatabaseKind driver,
                            const TableDefinition &table,
                            const QStringList &insertColumns,
                            const QVector<int> &insertIndices,
                            qint64 startOrdinal,
                            qint64 rowCount,
                            quint64 seed,
                            bool fastLoad,
                            const Cancellation &cancel,
                            const TurboRowGenerator &generateRow,
                            const std::function<void(qint64)> &onDeltaProgress,
                            qint64 &outInserted,
                            QString &outEngineLabel,
                            QString &outError) {
    auto *bulk = static_cast<IBulkIngest *>(db.queryTrait(DriverTraitId::BulkIngest));
    if (!bulk || !generateRow || rowCount <= 0 || insertColumns.isEmpty())
        return false;

    BulkIngestRequest req;
    req.qualifiedTable = quoteBulkQualifiedTable(table, driver);
    req.schema = table.node.schema;
    req.table = table.node.object;
    req.columns = insertColumns;
    req.quotedColumns.reserve(int(insertColumns.size()));
    for (int i = 0; i < int(insertColumns.size()); ++i)
        req.quotedColumns.append(quoteBulkIdentifier(insertColumns.at(i), driver));
    req.format = bulk->preferredBulkIngestFormat();
    req.nullMarker = QStringLiteral("\\N");
    req.expectedRows = rowCount;
    req.tableColumnCount = int(table.columns.size());
    req.fastLoadSession = fastLoad;

    const quint64 shardSeed = seed ^ splitMix64(quint64(startOrdinal) + 1);
    Random rng(shardSeed);
    qint64 produced = 0;
    qint64 lastReported = 0;
    BulkIngestResult res;

    if (req.format == BulkIngestFormat::TypedRows) {
        auto producer = [&](QVector<QVector<QVariant>> &outRows, int maxBatch) -> bool {
            if (produced >= rowCount || (cancel && cancel->load()))
                return false;
            const int take = int(std::min<qint64>(qMax(1, maxBatch), rowCount - produced));
            outRows.reserve(take);
            for (int i = 0; i < take; ++i) {
                const QVector<QVariant> fullRow = generateRow(startOrdinal + produced, rng);
                QVector<QVariant> projected;
                projected.reserve(int(insertIndices.size()));
                for (int k = 0; k < int(insertIndices.size()); ++k) {
                    const int idx = insertIndices.at(k);
                    projected.append(idx < int(fullRow.size()) ? fullRow.at(idx) : QVariant());
                }
                outRows.append(std::move(projected));
                ++produced;
            }
            if (onDeltaProgress && (produced - lastReported >= 2000 || produced == rowCount)) {
                onDeltaProgress(produced - lastReported);
                lastReported = produced;
            }
            return true;
        };
        try {
            res = bulk->ingestRowBatches(req, producer, cancel);
        } catch (const std::exception &ex) {
            res.supported = true;
            if (cancel && cancel->load())
                res.cancelled = true;
            else
                res.error = QString::fromUtf8(ex.what());
        }
    } else {
        constexpr int kTargetChunkBytes = 512 * 1024;
        auto producer = [&]() -> QByteArray {
            if (produced >= rowCount || (cancel && cancel->load()))
                return {};
            QByteArray chunk;
            chunk.reserve(kTargetChunkBytes + 4096);
            QVector<QVariant> projected;
            projected.reserve(int(insertIndices.size()));
            while (produced < rowCount && int(chunk.size()) < kTargetChunkBytes) {
                if (cancel && cancel->load())
                    break;
                const QVector<QVariant> fullRow = generateRow(startOrdinal + produced, rng);
                projected.clear();
                for (int k = 0; k < int(insertIndices.size()); ++k) {
                    const int idx = insertIndices.at(k);
                    projected.append(idx < int(fullRow.size()) ? fullRow.at(idx) : QVariant());
                }
                if (req.format == BulkIngestFormat::TabSeparated)
                    appendTsvRowUtf8(chunk, projected);
                else
                    appendCsvRowUtf8(chunk, projected, "\\N",
                                     isMySqlFamily(driver) || isAnalyticalMySql(driver),
                                     engineFamilyKind(driver) == SqlDialectFamily::Postgres);
                ++produced;
            }
            if (onDeltaProgress && produced > lastReported) {
                onDeltaProgress(produced - lastReported);
                lastReported = produced;
            }
            return chunk;
        };
        try {
            res = bulk->ingestCsvStream(req, producer, cancel);
        } catch (const std::exception &ex) {
            res.supported = true;
            if (cancel && cancel->load())
                res.cancelled = true;
            else
                res.error = QString::fromUtf8(ex.what());
        }
    }

    if (!res.supported)
        return false;
    if (res.cancelled) {
        outInserted = res.rowsInserted;
        outEngineLabel = res.engineLabel;
        return true;
    }
    if (!res.error.isEmpty()) {
        outInserted = res.rowsInserted;
        outError = res.error;
        outEngineLabel = res.engineLabel;
        return false;
    }
    outInserted = res.rowsInserted > 0 ? res.rowsInserted : produced;
    outEngineLabel = res.engineLabel;
    if (onDeltaProgress && produced > lastReported)
        onDeltaProgress(produced - lastReported);
    return true;
}

} // namespace

void appendCsvRowUtf8(QByteArray &out, const QVector<QVariant> &row, const char *nullMarker,
                      bool escapeBackslash, bool pgByteaHexPrefix) {
    const int n = int(row.size());
    for (int i = 0; i < n; ++i) {
        if (i > 0) out.append(',');
        const QVariant &v = row.at(i);
        if (!v.isValid() || v.isNull()) {
            out.append(nullMarker ? nullMarker : "\\N");
        } else {
            appendEscapedCsvField(out, variantToUtf8Text(v, pgByteaHexPrefix), escapeBackslash);
        }
    }
    out.append('\n');
}

void appendTsvRowUtf8(QByteArray &out, const QVector<QVariant> &row) {
    const int n = int(row.size());
    for (int i = 0; i < n; ++i) {
        if (i > 0) out.append('\t');
        const QVariant &v = row.at(i);
        if (!v.isValid() || v.isNull()) {
            out.append("\\N");
        } else {
            appendEscapedTsvField(out, variantToUtf8Text(v));
        }
    }
    out.append('\n');
}

QString quoteBulkIdentifier(const QString &name, DatabaseKind driver) {
    if (isMySqlFamily(driver) || isAnalyticalMySql(driver) || driver == DatabaseKind::ClickHouse ||
        driver == DatabaseKind::BigQuery || driver == DatabaseKind::Hive) {
        QString escaped = name;
        escaped.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QLatin1Char('`') + escaped + QLatin1Char('`');
    }
    if (driver == DatabaseKind::SQLServer) {
        QString escaped = name;
        escaped.replace(QLatin1Char(']'), QStringLiteral("]]"));
        return QLatin1Char('[') + escaped + QLatin1Char(']');
    }
    QString escaped = name;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString quoteBulkQualifiedTable(const TableDefinition &table, DatabaseKind driver) {
    const QString tbl = quoteBulkIdentifier(table.node.object, driver);
    const QString schema = table.node.schema.trimmed();
    if (schema.isEmpty() || driver == DatabaseKind::SQLite) {
        return tbl;
    }
    return quoteBulkIdentifier(schema, driver) + QLatin1Char('.') + tbl;
}

bool isEmbeddedSingleWriterEngine(DatabaseKind driver) {
    return driver == DatabaseKind::SQLite ||
           driver == DatabaseKind::DuckDb ||
           driver == DatabaseKind::Access ||
           driver == DatabaseKind::H2 ||
           driver == DatabaseKind::H2Legacy ||
           driver == DatabaseKind::HsqlDb ||
           driver == DatabaseKind::Derby;
}

bool FastLoadSessionGuard::tryExecSafe(const QString &sql, const Cancellation &cancel) const {
    if (!db_ || sql.isEmpty())
        return false;
    const Cancellation tok = cancel ? cancel : cancellation();
    try {
        ScopedGenerationSavepoint sp(*db_, driver_, QStringLiteral("qg_fl"),
                                     inTransaction_ && requiresSavepointOnStatementError(driver_), tok);
        const auto res = db_->execute(sql, {1, 4096, 256}, tok);
        if (res.error.isEmpty() && !res.cancelled) {
            sp.release();
            return true;
        }
        sp.rollback();
        return false;
    } catch (...) {
        return false;
    }
}

FastLoadSessionGuard::FastLoadSessionGuard(Database &db,
                                           DatabaseKind driver,
                                           bool enabled,
                                           const Cancellation &cancel,
                                           bool inTransaction)
    : db_(&db), driver_(driver), inTransaction_(inTransaction), cancel_(cancel) {
    if (!enabled || !db_)
        return;
    if (usesPostgresCompatibleSql(driver_) || driver_ == DatabaseKind::PostgreSQL) {
        if (inTransaction_) {
            // SET LOCAL automatically reverts at transaction end; never leave applied_=true inside tx.
            tryExecSafe(QStringLiteral("SET LOCAL synchronous_commit = off"), cancel_);
        } else {
            applied_ = tryExecSafe(QStringLiteral("SET synchronous_commit = off"), cancel_);
        }
    } else if (isMySqlFamily(driver_)) {
        const bool fkOk = tryExecSafe(QStringLiteral("SET SESSION foreign_key_checks = 0"), cancel_);
        const bool uqOk = tryExecSafe(QStringLiteral("SET SESSION unique_checks = 0"), cancel_);
        applied_ = fkOk || uqOk;
    } else if (driver_ == DatabaseKind::SQLite) {
        if (!inTransaction_) {
            const bool syncOk = tryExecSafe(QStringLiteral("PRAGMA synchronous = OFF"), cancel_);
            tryExecSafe(QStringLiteral("PRAGMA temp_store = MEMORY"), cancel_);
            applied_ = syncOk;
        }
    }
}

FastLoadSessionGuard::~FastLoadSessionGuard() {
    if (!applied_ || !db_)
        return;
    if (usesPostgresCompatibleSql(driver_) || driver_ == DatabaseKind::PostgreSQL) {
        if (!inTransaction_)
            tryExecSafe(QStringLiteral("SET synchronous_commit = on"), cancellation());
    } else if (isMySqlFamily(driver_)) {
        tryExecSafe(QStringLiteral("SET SESSION foreign_key_checks = 1"), cancellation());
        tryExecSafe(QStringLiteral("SET SESSION unique_checks = 1"), cancellation());
    } else if (driver_ == DatabaseKind::SQLite) {
        tryExecSafe(QStringLiteral("PRAGMA synchronous = NORMAL"), cancellation());
    }
}

bool shouldAbortTurboFallbackOnError(GenerationEngineMode mode,
                                     GenerationEngineMode explicitTargetMode,
                                     bool savepointArmed,
                                     qint64 partialRows,
                                     bool abortsTxOnError,
                                     bool txAlreadyFailed,
                                     const QString &error) {
    if (error.isEmpty())
        return false;
    if (mode == explicitTargetMode)
        return true;
    return !savepointArmed && (partialRows > 0 || abortsTxOnError || txAlreadyFailed);
}

TurboGenerationResult tryRunTurboGeneration(
    const TurboGenerationContext &ctx,
    const std::function<void(const ConnectionProfile &,
                             const TableDefinition &,
                             qint64 startOrdinal,
                             qint64 shardCount,
                             quint64 seed,
                             bool fastLoad,
                             const Cancellation &,
                             std::atomic<qint64> &sharedDone,
                             qint64 &outInserted)> &runShardFallback) {
    TurboGenerationResult out;
    if (!ctx.db || !ctx.table || !ctx.rules || ctx.totalRows <= 0)
        return out;
    if (ctx.engineMode == GenerationEngineMode::Standard)
        return out;

    const Cancellation cancel = ctx.cancel ? *ctx.cancel : cancellation();
    QElapsedTimer timer;
    timer.start();

    const bool canSavepoint = ctx.inTransaction && supportsSavepointForGeneration(ctx.driver);
    const bool abortsTxOnError = ctx.inTransaction && requiresSavepointOnStatementError(ctx.driver);
    const bool allowUnregisteredSavepoint = ctx.inTransaction && !EngineRegistry::instance().contains(ctx.driver);

    const bool canPushdown = !ctx.hasForeignRule && !ctx.hasSelfReference &&
                             (ctx.engineMode == GenerationEngineMode::ServerPushdown || !ctx.hasDynamicSequenceRule);
    const bool wantsPushdown = ctx.engineMode == GenerationEngineMode::ServerPushdown ||
                               (ctx.engineMode == GenerationEngineMode::Auto && ctx.totalRows >= 5000);
    if (wantsPushdown && canPushdown) {
        const auto plan = planServerSidePushdown(*ctx.table, ctx.driver, *ctx.rules,
                                                 ctx.totalRows, ctx.seed, ctx.fastLoadSessionOptions);
        if (!plan.eligible) {
            if (ctx.engineMode == GenerationEngineMode::ServerPushdown) {
                throw std::runtime_error(plan.reason.isEmpty()
                    ? QStringLiteral("当前表规则暂不支持服务端 SQL 直生。").toStdString()
                    : plan.reason.toStdString());
            }
        } else {
            qint64 pushed = 0;
            QString err;
            QString strategy;
            ScopedGenerationSavepoint sp(*ctx.db, ctx.driver, QStringLiteral("qg_push"), canSavepoint, cancel);
            const bool spArmed = sp.isArmed();
            if (executeServerSidePushdown(*ctx.db, *ctx.table, ctx.driver, *ctx.rules,
                                          ctx.totalRows, ctx.seed, ctx.fastLoadSessionOptions,
                                          cancel, ctx.progress ? *ctx.progress : GenerationProgress{},
                                          pushed, err, strategy, ctx.inTransaction)) {
                if (spArmed) sp.release();
                out.handled = true;
                out.rowsInserted = pushed;
                out.engineLabel = strategy;
                out.report = formatThroughputReport(pushed, timer.elapsed(), strategy, 1);
                return out;
            }
            if (spArmed) sp.rollback();
            if (shouldAbortTurboFallbackOnError(ctx.engineMode, GenerationEngineMode::ServerPushdown,
                                                spArmed, pushed, abortsTxOnError,
                                                ctx.db->transactionState() == TransactionState::Failed, err)) {
                throw std::runtime_error(err.toStdString());
            }
            if (ctx.engineMode == GenerationEngineMode::ServerPushdown) {
                throw std::runtime_error(plan.reason.isEmpty()
                    ? QStringLiteral("当前表规则暂不支持服务端 SQL 直生。").toStdString()
                    : plan.reason.toStdString());
            }
        }
    }

    // Parallel multi-connection sharded path (supports concurrent IBulkIngest per shard when available).
    const bool allowParallel = !ctx.singleTransaction && !ctx.inTransaction &&
                               !ctx.hasSelfReference && !ctx.hasDynamicSequenceRule &&
                               !isEmbeddedSingleWriterEngine(ctx.driver) &&
                               ctx.profile != nullptr &&
                               !(ctx.profile->host.trimmed().isEmpty() && ctx.driver == DatabaseKind::DuckDb);
    int workers = std::clamp(ctx.parallelWorkers, 1, 8);
    if (ctx.engineMode == GenerationEngineMode::Auto && workers == 1 && allowParallel && ctx.totalRows >= 50000)
        workers = 2;
    const bool wantsParallel = allowParallel && workers > 1 && ctx.totalRows >= workers * 200 &&
                               (ctx.engineMode == GenerationEngineMode::ParallelBatch ||
                                ctx.engineMode == GenerationEngineMode::Auto ||
                                ctx.engineMode == GenerationEngineMode::StreamingBulk);

    if (wantsParallel) {
        std::atomic<qint64> sharedDone{0};
        std::atomic<qint64> totalInserted{0};
        std::mutex errMu;
        std::mutex progressMu;
        QString firstError;
        QString engineLabel;
        auto emitProgress = [&](qint64 cur) {
            if (!ctx.progress || !*ctx.progress) return;
            std::lock_guard<std::mutex> lk(progressMu);
            (*ctx.progress)(std::min(cur, ctx.totalRows), ctx.totalRows);
        };
        std::vector<std::thread> threads;
        threads.reserve(std::size_t(workers));
        const qint64 base = ctx.totalRows / workers;
        const qint64 rem = ctx.totalRows % workers;
        qint64 cursor = 0;

        for (int w = 0; w < workers; ++w) {
            const qint64 count = base + (w < rem ? 1 : 0);
            const qint64 start = cursor;
            cursor += count;
            threads.emplace_back([&, w, start, count]() {
                try {
                    std::unique_ptr<Database> conn = connectDatabase(*ctx.profile);
                    FastLoadSessionGuard guard(*conn, ctx.driver, ctx.fastLoadSessionOptions, cancel);
                    qint64 shardInserted = 0;
                    QString shardLabel;
                    QString shardErr;
                    const bool usedBulk =
                        (ctx.engineMode != GenerationEngineMode::ParallelBatch) &&
                        tryRunNativeBulkIngest(*conn, ctx.driver, *ctx.table, ctx.insertColumns, ctx.insertIndices,
                                               start, count, ctx.seed ^ quint64(w + 1) * Q_UINT64_C(0x9E3779B9),
                                               ctx.fastLoadSessionOptions, cancel, ctx.generateRow,
                                               [&](qint64 delta) {
                                                   const qint64 cur = sharedDone.fetch_add(delta) + delta;
                                                   emitProgress(cur);
                                               },
                                               shardInserted, shardLabel, shardErr);
                    const bool canRetryUniqueViaFallback =
                        ctx.engineMode != GenerationEngineMode::StreamingBulk &&
                        shardInserted == 0 &&
                        runShardFallback &&
                        isUniqueConstraintViolationError(shardErr, ctx.driver);
                    if (usedBulk) {
                        if (!shardErr.isEmpty() && !canRetryUniqueViaFallback)
                            throw std::runtime_error(shardErr.toStdString());
                        if (!canRetryUniqueViaFallback) {
                            totalInserted.fetch_add(shardInserted);
                            std::lock_guard<std::mutex> lk(errMu);
                            if (engineLabel.isEmpty()) engineLabel = shardLabel;
                        }
                    } else if (shouldAbortTurboFallbackOnError(ctx.engineMode, GenerationEngineMode::StreamingBulk,
                                                               false, shardInserted, false, false, shardErr) &&
                               !canRetryUniqueViaFallback) {
                        throw std::runtime_error(shardErr.toStdString());
                    }
                    if ((!usedBulk || canRetryUniqueViaFallback) && runShardFallback) {
                        qint64 fallbackInserted = 0;
                        runShardFallback(*ctx.profile, *ctx.table, start, count,
                                         ctx.seed ^ quint64(w + 1) * Q_UINT64_C(0x9E3779B9),
                                         ctx.fastLoadSessionOptions, cancel, sharedDone, fallbackInserted);
                        totalInserted.fetch_add(fallbackInserted);
                        std::lock_guard<std::mutex> lk(errMu);
                        if (engineLabel.isEmpty()) engineLabel = QStringLiteral("并行批量写入");
                    }
                } catch (const std::exception &ex) {
                    std::lock_guard<std::mutex> lk(errMu);
                    if (firstError.isEmpty())
                        firstError = QString::fromUtf8(ex.what());
                    if (cancel) cancel->store(true);
                }
            });
        }
        for (auto &t : threads)
            t.join();
        if (!firstError.isEmpty())
            throw std::runtime_error(firstError.toStdString());
        if (totalInserted.load() > 0 || (cancel && cancel->load())) {
            out.handled = true;
            out.rowsInserted = totalInserted.load();
            out.engineLabel = engineLabel.isEmpty() ? QStringLiteral("并行分片") : engineLabel;
            out.report = formatThroughputReport(out.rowsInserted, timer.elapsed(), out.engineLabel, workers);
            return out;
        }
    }

    // Single-connection native streaming bulk ingest (Tier 1).
    if (ctx.engineMode == GenerationEngineMode::StreamingBulk || ctx.engineMode == GenerationEngineMode::Auto) {
        if (ctx.driver == DatabaseKind::ClickHouse && ctx.totalRows >= 200) {
            qint64 chInserted = 0;
            QString chErr;
            if (tryRunClickHouseTsvBulk(ctx, chInserted, chErr)) {
                out.handled = true;
                out.rowsInserted = chInserted;
                out.engineLabel = QStringLiteral("ClickHouse TabSeparated");
                out.report = formatThroughputReport(chInserted, timer.elapsed(), out.engineLabel, 1);
                return out;
            }
            if (shouldAbortTurboFallbackOnError(ctx.engineMode, GenerationEngineMode::StreamingBulk,
                                                false, chInserted, false, false, chErr)) {
                throw std::runtime_error(chErr.toStdString());
            }
        }
        if (ctx.beginWrite && !ctx.inTransaction)
            ctx.beginWrite();
        FastLoadSessionGuard guard(*ctx.db, ctx.driver, ctx.fastLoadSessionOptions, cancel, ctx.inTransaction);
        qint64 bulkInserted = 0;
        QString bulkLabel;
        QString bulkErr;
        qint64 bulkDone = 0;
        ScopedGenerationSavepoint sp(*ctx.db, ctx.driver, QStringLiteral("qg_bulk"),
                                     canSavepoint || allowUnregisteredSavepoint, cancel, allowUnregisteredSavepoint);
        const bool spArmed = sp.isArmed();
        const bool ok = tryRunNativeBulkIngest(*ctx.db, ctx.driver, *ctx.table, ctx.insertColumns, ctx.insertIndices,
                                               0, ctx.totalRows, ctx.seed, ctx.fastLoadSessionOptions,
                                               cancel, ctx.generateRow,
                                               [&](qint64 delta) {
                                                   bulkDone += delta;
                                                   if (ctx.progress && *ctx.progress)
                                                       (*ctx.progress)(std::min(bulkDone, ctx.totalRows), ctx.totalRows);
                                               },
                                               bulkInserted, bulkLabel, bulkErr);
        if (ok) {
            if (spArmed) sp.release();
            out.handled = true;
            out.rowsInserted = bulkInserted;
            out.engineLabel = bulkLabel;
            out.report = formatThroughputReport(bulkInserted, timer.elapsed(), bulkLabel, 1);
            return out;
        }
        if (spArmed) sp.rollback();
        if (shouldAbortTurboFallbackOnError(ctx.engineMode, GenerationEngineMode::StreamingBulk,
                                            spArmed, bulkInserted, abortsTxOnError,
                                            ctx.db->transactionState() == TransactionState::Failed, bulkErr)) {
            throw std::runtime_error(bulkErr.toStdString());
        }
    }

    return out;
}

} // namespace generation

QString generateAutoRecordId(AutoIdKind kind, int length) {
    switch (kind) {
    case AutoIdKind::UuidV4:
        return generateQuickUuid(QuickUuidVersion::V4);
    case AutoIdKind::UuidV7:
        return generateQuickUuid(QuickUuidVersion::V7);
    case AutoIdKind::Ulid: {
        static constexpr char kCrockford[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
        const quint64 nowMs = quint64(qMax<qint64>(0, QDateTime::currentMSecsSinceEpoch()));
        QString ulid(26, QLatin1Char('0'));
        quint64 ts = nowMs;
        for (int i = 9; i >= 0; --i) {
            ulid[i] = QLatin1Char(kCrockford[ts & 0x1F]);
            ts >>= 5;
        }
        for (int i = 10; i < 26; ++i) {
            const quint32 r = QRandomGenerator::global()->bounded(32);
            ulid[i] = QLatin1Char(kCrockford[r & 0x1F]);
        }
        return ulid;
    }
    case AutoIdKind::Cuid2: {
        static constexpr char kLowerAlpha[] = "abcdefghijklmnopqrstuvwxyz";
        static constexpr char kBase36[] = "0123456789abcdefghijklmnopqrstuvwxyz";
        const int capLen = qBound(10, length, 32);
        QString cuid;
        cuid.reserve(capLen);
        cuid.append(QLatin1Char(kLowerAlpha[QRandomGenerator::global()->bounded(26)]));
        for (int i = 1; i < capLen; ++i)
            cuid.append(QLatin1Char(kBase36[QRandomGenerator::global()->bounded(36)]));
        return cuid;
    }
    case AutoIdKind::NanoId: {
        static constexpr char kAlphabet[] =
            "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-";
        const int capLen = qBound(8, length, 64);
        QString id;
        id.reserve(capLen);
        for (int i = 0; i < capLen; ++i)
            id.append(QLatin1Char(kAlphabet[QRandomGenerator::global()->bounded(64)]));
        return id;
    }
    }
    return generateQuickUuid(QuickUuidVersion::V4);
}

} // namespace quesail

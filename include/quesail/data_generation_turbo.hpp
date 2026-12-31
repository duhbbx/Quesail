// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "data_generation.hpp"
#include "database.hpp"
#include "table_design.hpp"

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

class DeterministicUniqueCodec {
public:
    static quint64 permute64(quint64 index, quint64 domain, quint64 seed);
    static QString encodeBase62(quint64 value, int minWidth = 0);
    static QString encodeBase36(quint64 value, int minWidth = 0);
    static QString encodeUniqueText(quint64 rowOrdinal,
                                    quint64 seed,
                                    const QString &prefix,
                                    int maxWidth,
                                    bool uppercase = false);
    static QVector<quint64> decomposeCartesian(quint64 rowOrdinal,
                                               quint64 seed,
                                               const QVector<quint64> &cardinalities);
};

struct ServerPushdownPlan {
    bool eligible = false;
    QString reason;
    QString dialectStrategy;
    qint64 chunkRows = 200000;
    QStringList sampleChunkSql;
};

ServerPushdownPlan planServerSidePushdown(const TableDefinition &table,
                                          DatabaseKind kind,
                                          const QJsonObject &rules,
                                          qint64 rowCount,
                                          quint64 seed,
                                          bool fastLoadHint = false);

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
                               bool inTransaction = false);

struct ExternalLoaderSpec {
    bool supported = false;
    QString toolName;
    QString toolLabel;
    QString dataFileName;
    QString controlFileName;
    QString controlFileContent;
    QString commandTemplate;
    QStringList notes;
};

ExternalLoaderSpec buildExternalBulkLoaderSpec(const ConnectionProfile &profile,
                                               const TableDefinition &table,
                                               const QStringList &columns,
                                               const QString &outputDir,
                                               const QString &baseName);

struct ExternalLoaderExportResult {
    bool ok = false;
    qint64 rowsWritten = 0;
    QString dataFilePath;
    QString controlFilePath;
    QString scriptFilePath;
    QString commandPreview;
    QString error;
};

ExternalLoaderExportResult exportExternalLoaderBundle(const ConnectionProfile &profile,
                                                      const TableDefinition &table,
                                                      const QJsonObject &rules,
                                                      const GenerationRequest &request,
                                                      const QString &outputDir,
                                                      const Cancellation &cancel,
                                                      const GenerationProgress &progress);

} // namespace quesail

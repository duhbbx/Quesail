// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "table_design.hpp"
#include <QDateTime>
#include <QJsonObject>
#include <QVector>
#include <functional>

namespace quesail {

enum class GenerationSizeMode { Rows, Capacity };

enum class GenerationConflictPolicy {
    RegenerateRetry = 0,
    Skip,
    AbortRollback
};

enum class GenerationCommitMode {
    BatchCommit = 0,
    SingleTransaction
};

enum class GenerationEngineMode : quint8 {
    Auto = 0,
    ServerPushdown = 1,
    StreamingBulk = 2,
    ParallelBatch = 3,
    Standard = 4
};

struct GenerationRequest {
    GenerationSizeMode sizeMode = GenerationSizeMode::Rows;
    QString size;
    quint64 seed = 1;
    bool preview = false;
    GenerationConflictPolicy conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
    GenerationCommitMode commitMode = GenerationCommitMode::BatchCommit;
    int batchCommitRows = 1000;
    int maxRowRetries = 5;
    GenerationEngineMode engineMode = GenerationEngineMode::Auto;
    int parallelWorkers = 1;
    bool fastLoadSessionOptions = false;
};

inline constexpr qint64 maximumGenerationRows = 100000000;
using GenerationProgress = std::function<void(qint64 done, qint64 total)>;

bool isUniqueConstraintViolationError(const QString& error, DatabaseKind kind = DatabaseKind::Unknown);
QString extractViolatedConstraintName(const QString& error);

QJsonObject suggestedGenerationRules(const TableDefinition&, DatabaseKind);
QString validateGenerationFieldRule(const TableDefinition&, const TableColumn&, DatabaseKind, const QJsonObject& ruleConfig);
QString describeColumnTypeForGeneration(const TableDefinition&, const TableColumn&, DatabaseKind);
QStringList generationRuleLabels();
QStringList generationRuleKeys();
QString generationRuleExample(const QString& kind, const TableColumn& column);

QString clampGeneratedTextForColumn(const QString& text, const TableColumn& column, DatabaseKind kind);
QStringList orderTablesForDataGeneration(const QVector<TableDefinition>& tables, bool caseSensitive = false);

enum class QuickUuidVersion { V4, V7 };
QString generateQuickUuid(QuickUuidVersion version = QuickUuidVersion::V4,
                          qint64 epochMsOverride = -1);
QString formatQuickTimestampLiteral(const QDateTime& utcDateTime,
                                    DatabaseKind kind,
                                    bool dateOnly = false);

enum class AutoIdKind { UuidV4 = 0, UuidV7, Ulid, Cuid2, NanoId };
QString generateAutoRecordId(AutoIdKind kind = AutoIdKind::UuidV4, int length = 21);

}

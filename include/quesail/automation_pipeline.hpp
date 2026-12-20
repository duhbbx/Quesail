// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "result_export.hpp"
#include "types.hpp"

#include <QJsonObject>
#include <QMetaType>
#include <QString>
#include <QVector>
#include <functional>

namespace quesail {

enum class AutomationStepKind {
    RunSqlScript,
    SchemaCompareCheck,
    DataCompareCheck,
    DataTransfer,
    ExportQueryResult
};

struct AutomationStep {
    QString id;
    QString name;
    AutomationStepKind kind = AutomationStepKind::RunSqlScript;
    QString connectionId;
    QString targetConnectionId;
    QString sourceSchema;
    QString targetSchema;
    QString tableName;
    QString sqlOrPath;
    QString exportPath;
    ResultExportFormat exportFormat = ResultExportFormat::Csv;
    bool failOnDrift = false;
    int maxRetries = 0;
    bool enabled = true;

    bool operator==(const AutomationStep &other) const;
    bool operator!=(const AutomationStep &other) const { return !(*this == other); }
};

struct AutomationPipeline {
    QString id;
    QString name;
    bool stopOnError = true;
    QVector<AutomationStep> steps;

    bool operator==(const AutomationPipeline &other) const;
    bool operator!=(const AutomationPipeline &other) const { return !(*this == other); }
};

struct AutomationStepReport {
    QString stepId;
    QString stepName;
    AutomationStepKind kind = AutomationStepKind::RunSqlScript;
    bool success = false;
    bool skipped = false;
    int attempts = 0;
    qint64 elapsedMs = 0;
    QString summary;
    QString error;
};

struct AutomationRunReport {
    QString pipelineName;
    bool success = false;
    bool cancelled = false;
    qint64 totalElapsedMs = 0;
    QVector<AutomationStepReport> stepReports;
    QString error;
};

using ProfileResolver = std::function<bool(const QString &connectionId, ConnectionProfile &out)>;

QString automationStepKindKey(AutomationStepKind kind);
AutomationStepKind automationStepKindFromKey(const QString &key);
QString automationStepKindLabel(AutomationStepKind kind);

QString resultExportFormatKey(ResultExportFormat format);
ResultExportFormat resultExportFormatFromKey(const QString &key);

QJsonObject serializeAutomationPipeline(const AutomationPipeline &pipeline);
AutomationPipeline parseAutomationPipeline(const QJsonObject &obj);

bool loadAutomationPipelineFile(const QString &path, AutomationPipeline &out, QString *error = nullptr);
bool saveAutomationPipelineFile(const QString &path, const AutomationPipeline &pipeline, QString *error = nullptr);

QJsonObject exportAutomationPipelinesBundle(const QVector<AutomationPipeline> &pipelines);
QVector<AutomationPipeline> importAutomationPipelinesBundle(const QJsonObject &bundle,
                                                            QStringList *warnings = nullptr);

AutomationRunReport runAutomationPipeline(
    const AutomationPipeline &pipeline,
    const ProfileResolver &resolver,
    const Cancellation &cancel = cancellation(),
    const std::function<void(int, int, const QString &)> &progress = {});

QString formatAutomationReportMarkdown(const AutomationRunReport &report);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::AutomationStepKind)
Q_DECLARE_METATYPE(quesail::AutomationStep)
Q_DECLARE_METATYPE(quesail::AutomationPipeline)
Q_DECLARE_METATYPE(quesail::AutomationStepReport)
Q_DECLARE_METATYPE(quesail::AutomationRunReport)

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Scope, Validation & Execution
// ---------------------------------------------------------------------------

struct ApolloScope {
    QString appId;
    QString env = QStringLiteral("DEV");
    QString cluster = QStringLiteral("default");
    QString namespaceName = QStringLiteral("application");
    QString operatorName = QStringLiteral("apollo");
};

QString apolloValidateSegment(const QString &value, const QString &label);
QString apolloShellQuote(const QString &value);
QString apolloNormalizeBaseUrl(const ConnectionProfile &profile);
QueryResult apolloExecuteCommand(const ConnectionProfile &profile,
                                 const QJsonObject &command,
                                 const Cancellation &cancel = {},
                                 QueryLimits limits = {500, 4 * 1024 * 1024, 65536});

// ---------------------------------------------------------------------------
// 1. Draft vs Published Diff & Cross-Env Sync Planner
// ---------------------------------------------------------------------------

struct ApolloConfigItem {
    QString key;
    QString value;
    QString comment;
    QString lastModifiedBy;
    QString lastModifiedTime;
};

enum class ApolloDiffKind {
    Added,
    Modified,
    Deleted,
    Unchanged
};

struct ApolloDiffEntry {
    ApolloDiffKind kind = ApolloDiffKind::Unchanged;
    QString key;
    QString oldValue;
    QString newValue;
    QString comment;
};

struct ApolloDiffSummary {
    QVector<ApolloDiffEntry> entries;
    int added = 0;
    int modified = 0;
    int deleted = 0;
    int unchanged = 0;
    QString unifiedDiff;
};

QVector<ApolloConfigItem> parseApolloItemsJson(const QString &rawJson, QString *error = nullptr);
QMap<QString, QString> parseApolloReleaseConfigsJson(const QString &rawJson,
                                                     QString *releaseKeyOut = nullptr,
                                                     QString *releaseNameOut = nullptr,
                                                     QString *error = nullptr);

ApolloDiffSummary diffApolloDraftVsPublished(const QVector<ApolloConfigItem> &items,
                                             const QJsonObject &publishedRelease);
ApolloDiffSummary diffApolloDraftVsPublished(const QVector<ApolloConfigItem> &items,
                                             const QMap<QString, QString> &publishedConfigs);

ApolloDiffSummary diffApolloEnvironments(const QVector<ApolloConfigItem> &sourceItems,
                                         const QVector<ApolloConfigItem> &targetItems);
QVector<QJsonObject> buildApolloSyncCommands(const ApolloScope &targetScope,
                                             const QVector<ApolloConfigItem> &sourceItems,
                                             const QVector<ApolloConfigItem> &targetItems,
                                             bool includeDeletes = false);
QString buildApolloSyncCurlScript(const ConnectionProfile &profile,
                                  const ApolloScope &targetScope,
                                  const QVector<ApolloConfigItem> &sourceItems,
                                  const QVector<ApolloConfigItem> &targetItems,
                                  bool includeDeletes = false);

// ---------------------------------------------------------------------------
// 2. Format Validator & Converter (properties <-> yaml <-> json)
// ---------------------------------------------------------------------------

enum class ApolloConfigFormat {
    Properties,
    Yaml,
    Json
};

struct ApolloFormatResult {
    bool ok = false;
    ApolloConfigFormat sourceFormat = ApolloConfigFormat::Properties;
    ApolloConfigFormat targetFormat = ApolloConfigFormat::Properties;
    QString converted;
    QStringList errors;
    QStringList warnings;
    int keyCount = 0;
};

QString apolloFormatKey(ApolloConfigFormat format);
ApolloConfigFormat parseApolloConfigFormat(const QString &text, bool *ok = nullptr);
ApolloFormatResult validateApolloConfig(const QString &content, ApolloConfigFormat format);
ApolloFormatResult convertApolloConfig(const QString &content,
                                       ApolloConfigFormat from,
                                       ApolloConfigFormat to);

// ---------------------------------------------------------------------------
// 3. Release, Gray Branch & Rollback Builders
// ---------------------------------------------------------------------------

struct ApolloGrayRule {
    QString clientAppId;
    QStringList clientIpList;
    QStringList clientLabelList;
};

QJsonObject buildApolloPublishCommand(const ApolloScope &scope,
                                      const QString &releaseTitle,
                                      const QString &releaseComment,
                                      bool emergencyPublish = false);
QJsonObject buildApolloRollbackCommand(const ApolloScope &scope, const QString &releaseId);
QJsonObject buildApolloGrayBranchPayload(const ApolloScope &scope,
                                         const QVector<ApolloGrayRule> &rules,
                                         const QString &branchName = QStringLiteral("gray"));
QString buildApolloPublishCurlScript(const ConnectionProfile &profile,
                                     const ApolloScope &scope,
                                     const QString &releaseTitle,
                                     const QString &releaseComment,
                                     bool emergencyPublish = false);
QString buildApolloRollbackCurlScript(const ConnectionProfile &profile,
                                      const ApolloScope &scope,
                                      const QString &releaseId);
QString buildApolloGrayBranchCurlScript(const ConnectionProfile &profile,
                                        const ApolloScope &scope,
                                        const QVector<ApolloGrayRule> &rules,
                                        const QString &branchName = QStringLiteral("gray"));

// ---------------------------------------------------------------------------
// 4. Client Instance Version Consistency Analyzer & Ops Scripts
// ---------------------------------------------------------------------------

struct ApolloInstanceInfo {
    QString ip;
    QString dataCenter;
    QString cluster;
    QString releaseKey;
    QString namespaceName;
    QString instanceId;
};

struct ApolloVersionBucket {
    QString releaseKey;
    int count = 0;
    double sharePercent = 0.0;
    bool isLatest = false;
};

struct ApolloInstanceAnalysis {
    int totalInstances = 0;
    int upToDateCount = 0;
    int outdatedCount = 0;
    int unknownCount = 0;
    double consistencyPercent = 0.0;
    QString latestReleaseKey;
    QString healthTone;
    QString healthLabel;
    QVector<ApolloVersionBucket> distribution;
    QVector<ApolloInstanceInfo> outdatedInstances;
};

QVector<ApolloInstanceInfo> parseApolloInstancesJson(const QString &rawJson, QString *error = nullptr);
ApolloInstanceAnalysis analyzeApolloInstances(const QVector<ApolloInstanceInfo> &instances,
                                              const QString &latestReleaseKey);
QString buildApolloInspectCurlScript(const ConnectionProfile &profile, const ApolloScope &scope);

} // namespace quesail

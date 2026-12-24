// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QChar>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Validation, URL & Hashing Helpers
// ---------------------------------------------------------------------------

QString nacosValidateIdentifier(const QString &value, const QString &label);
QString nacosShellQuoteArg(const QString &value);
QString nacosBaseUrl(const ConnectionProfile &profile);
QString nacosComputeMd5(const QString &content);

// ---------------------------------------------------------------------------
// 1. Cross-Namespace / Cross-Group Config Diff & Clone/Sync Planner
// ---------------------------------------------------------------------------

enum class NacosDiffKind {
    Unchanged,
    Added,
    Removed,
    Modified
};

struct NacosConfigSnapshot {
    QString namespaceId;
    QString groupName;
    QString dataId;
    QString content;
    QString type;
    QString md5;
    QString id;
    QString modifyTime;
    QString appName;
    QString configTags;
    QString desc;
};

struct NacosDiffLine {
    QChar marker = QLatin1Char(' ');
    int sourceLine = -1;
    int targetLine = -1;
    QString text;
};

struct NacosConfigDiffEntry {
    NacosDiffKind kind = NacosDiffKind::Unchanged;
    QString groupName;
    QString dataId;
    QString sourceMd5;
    QString targetMd5;
    QString sourceType;
    QString targetType;
    int addedLines = 0;
    int removedLines = 0;
    QVector<NacosDiffLine> lineDiff;
    NacosConfigSnapshot source;
    NacosConfigSnapshot target;
};

struct NacosConfigDiffReport {
    QString sourceNamespace;
    QString targetNamespace;
    int addedCount = 0;
    int removedCount = 0;
    int modifiedCount = 0;
    int unchangedCount = 0;
    QVector<NacosConfigDiffEntry> entries;
};

QVector<NacosDiffLine> diffNacosContentLines(const QString &sourceText,
                                             const QString &targetText);
QString formatNacosUnifiedDiff(const NacosConfigDiffEntry &entry);
NacosConfigDiffReport diffNacosConfigs(const QString &sourceNamespace,
                                       const QVector<NacosConfigSnapshot> &sourceConfigs,
                                       const QString &targetNamespace,
                                       const QVector<NacosConfigSnapshot> &targetConfigs);
QVector<QJsonObject> buildNacosSyncCommands(const NacosConfigDiffReport &report,
                                            bool includeUnchanged = false,
                                            bool includeDeletes = false);
QString formatNacosSyncCommandsJson(const QVector<QJsonObject> &commands);
QString buildNacosSyncCurlScript(const ConnectionProfile &profile,
                                 const NacosConfigDiffReport &report,
                                 bool includeDeletes = false);

// ---------------------------------------------------------------------------
// 2. Config Format Validator & Converter (properties / json / yaml)
// ---------------------------------------------------------------------------

enum class NacosConfigFormat {
    Auto,
    Properties,
    Json,
    Yaml
};

struct NacosValidationResult {
    bool valid = false;
    NacosConfigFormat detectedFormat = NacosConfigFormat::Properties;
    int errorLine = 0;
    int errorColumn = 0;
    QString reason;
    int keyCount = 0;
};

struct NacosConversionResult {
    bool ok = false;
    QString output;
    int errorLine = 0;
    QString reason;
};

NacosConfigFormat nacosFormatFromString(const QString &formatName);
QString nacosFormatKey(NacosConfigFormat format);
NacosValidationResult validateNacosConfigContent(const QString &content,
                                                 NacosConfigFormat format = NacosConfigFormat::Auto);
NacosConversionResult convertNacosConfigFormat(const QString &content,
                                               NacosConfigFormat sourceFormat,
                                               NacosConfigFormat targetFormat);

// ---------------------------------------------------------------------------
// 3. Config History, Rollback & Listener MD5 Consistency Checker
// ---------------------------------------------------------------------------

struct NacosHistoryQueryOptions {
    QString namespaceId;
    QString groupName;
    QString dataId;
    QString historyId;
    int pageNo = 1;
    int pageSize = 20;
    QString type;
    QString rollbackContent;
};

QJsonObject buildNacosHistoryCommand(const NacosHistoryQueryOptions &opts);
QJsonObject buildNacosHistoryVersionCommand(const NacosHistoryQueryOptions &opts);
QString buildNacosHistoryCurlScript(const ConnectionProfile &profile,
                                    const NacosHistoryQueryOptions &opts);
QString buildNacosRollbackCurlScript(const ConnectionProfile &profile,
                                     const NacosHistoryQueryOptions &opts);

struct NacosListenerCheckEntry {
    QString clientIp;
    QString reportedMd5;
    bool matches = false;
    QString status;
};

struct NacosListenerConsistencyReport {
    QString localMd5;
    int totalClients = 0;
    int consistentClients = 0;
    int inconsistentClients = 0;
    QVector<NacosListenerCheckEntry> clients;
};

NacosListenerConsistencyReport analyzeNacosListenerMd5(const QString &content,
                                                       const QString &listenerJsonOrLines);
QString buildNacosListenerInspectCurlScript(const ConnectionProfile &profile,
                                            const QString &namespaceId,
                                            const QString &groupName,
                                            const QString &dataId,
                                            const QString &localContent = {});

// ---------------------------------------------------------------------------
// 4. Service Registry & Instance Health Inspector
// ---------------------------------------------------------------------------

struct NacosInstanceInfo {
    QString instanceId;
    QString ip;
    int port = 0;
    double weight = 1.0;
    bool healthy = true;
    bool enabled = true;
    bool ephemeral = true;
    QString clusterName;
    QString serviceName;
    QString groupName;
    QString metadataJson;
};

struct NacosServiceHealthReport {
    QString serviceName;
    QString groupName;
    int totalCount = 0;
    int healthyCount = 0;
    int unhealthyCount = 0;
    int enabledCount = 0;
    int disabledCount = 0;
    int zeroWeightCount = 0;
    int ephemeralCount = 0;
    int persistentCount = 0;
    QMap<QString, int> clusterDistribution;
    double clusterSkewRatio = 0.0;
    bool hasClusterSkew = false;
    QStringList warnings;
    QVector<NacosInstanceInfo> instances;
};

QVector<NacosInstanceInfo> parseNacosInstances(const QString &rawJson);
NacosServiceHealthReport analyzeNacosServiceHealth(const QString &serviceName,
                                                   const QString &groupName,
                                                   const QVector<NacosInstanceInfo> &instances);
QString buildNacosInstanceListCurlScript(const ConnectionProfile &profile,
                                         const QString &namespaceId,
                                         const QString &groupName,
                                         const QString &serviceName,
                                         bool healthyOnly = false);

struct NacosInstanceUpdateOptions {
    QString namespaceId;
    QString groupName;
    QString serviceName;
    QString clusterName;
    QString ip;
    int port = 0;
    double weight = 1.0;
    bool enabled = true;
    bool ephemeral = true;
    QString metadataJson;
};

QString buildNacosInstanceUpdateCurlScript(const ConnectionProfile &profile,
                                           const NacosInstanceUpdateOptions &opts);

// ---------------------------------------------------------------------------
// 5. Cluster Node / Raft Health & RBAC Maintenance Script Builders
// ---------------------------------------------------------------------------

struct NacosClusterNodeInfo {
    QString address;
    QString state;
    QString raftRole;
    QString version;
    qint64 lastRefreshTime = 0;
    bool healthy = false;
};

QVector<NacosClusterNodeInfo> parseNacosClusterNodes(const QString &rawJson);
QString buildNacosClusterHealthScript(const ConnectionProfile &profile,
                                      bool includeV2 = true);

struct NacosRbacScriptOptions {
    QString namespaceId;
    QString namespaceName;
    QString namespaceDesc;
    QString username;
    QString roleName;
    QString resourcePattern;
    QString permissionAction;
};

QString buildNacosNamespaceMaintenanceScript(const ConnectionProfile &profile,
                                             const NacosRbacScriptOptions &opts);
QString buildNacosRbacMaintenanceScript(const ConnectionProfile &profile,
                                        const NacosRbacScriptOptions &opts);

// ---------------------------------------------------------------------------
// 6. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult nacosDbaExecuteCommand(const ConnectionProfile &profile,
                                   const QJsonObject &command,
                                   const Cancellation &cancel,
                                   QueryLimits limits = {200, 4 * 1024 * 1024, 65536});
QVector<NacosConfigSnapshot> parseNacosConfigListResult(const QueryResult &result,
                                                        const QString &fallbackNamespace = {});

} // namespace quesail

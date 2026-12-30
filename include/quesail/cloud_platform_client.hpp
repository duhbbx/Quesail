// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

constexpr qint64 kCloudPlatformMaxResponseBytes = 8 * 1024 * 1024;
constexpr int kCloudPlatformDefaultTimeoutMs = 15000;
constexpr int kCloudPlatformDefaultPageSize = 50;
constexpr int kCloudPlatformMaxPageSize = 200;

struct CloudPlatformTableInfo {
    QString name;
    QString schemaName;
    QString description;
    QStringList columns;
    QString rawJson;
};

struct CloudPlatformStorageBucket {
    QString id;
    QString name;
    bool isPublic = false;
    QString createdAt;
    QString updatedAt;
    qint64 fileSizeLimit = -1;
    QString rawJson;
};

struct CloudPlatformAuthUser {
    QString id;
    QString email;
    QString phone;
    QString role;
    QString createdAt;
    QString lastSignInAt;
    bool confirmed = false;
    QString rawJson;
};

struct CloudPlatformPageResult {
    bool ok = false;
    bool truncated = false;
    bool hasMore = false;
    int page = 1;
    int perPage = kCloudPlatformDefaultPageSize;
    int offset = 0;
    qint64 totalItems = -1;
    int totalPages = -1;
    QStringList columns;
    QVector<QStringList> rows;
    QStringList rawObjectsJson;
    QString error;
};

struct NeonProjectInfo {
    QString id;
    QString name;
    QString regionId;
    QString platformId;
    int pgVersion = 0;
    QString createdAt;
    QString rawJson;
};

struct NeonBranchInfo {
    QString id;
    QString projectId;
    QString name;
    bool isPrimary = false;
    bool isDefault = false;
    QString currentState;
    QString createdAt;
    QString rawJson;
};

struct NeonEndpointInfo {
    QString id;
    QString projectId;
    QString branchId;
    QString host;
    QString type;
    QString currentState;
    bool disabled = false;
    bool poolerEnabled = false;
    double minCu = 0.0;
    double maxCu = 0.0;
    QString rawJson;
};

struct PocketBaseHealthInfo {
    bool ok = false;
    int code = 0;
    QString message;
    bool canBackup = false;
    QString rawJson;
    QString error;
};

struct PocketBaseCollectionInfo {
    QString id;
    QString name;
    QString type;
    bool isSystem = false;
    QStringList fieldNames;
    QString rawJson;
};

struct CloudPlatformActionResult {
    bool ok = false;
    int statusCode = 0;
    QString message;
    QString responseJson;
    QString error;
};

// Pure URL & draft builders
QString buildCloudPlatformBaseUrl(const ConnectionProfile &profile);
QString buildSupabaseTableRowsUrl(const ConnectionProfile &profile,
                                  const QString &tableName,
                                  int limit = kCloudPlatformDefaultPageSize,
                                  int offset = 0);
QString buildPocketBaseRecordsUrl(const ConnectionProfile &profile,
                                  const QString &collectionName,
                                  int page = 1,
                                  int perPage = kCloudPlatformDefaultPageSize,
                                  const QString &filter = {});
ConnectionProfile buildSupabasePgDraft(const ConnectionProfile &profile);
ConnectionProfile buildNeonPgDraft(const ConnectionProfile &profile,
                                   const QString &endpointHost);

// Pure JSON parsers
QVector<CloudPlatformTableInfo> parseSupabaseOpenApiTablesJson(const QByteArray &json,
                                                               QString *errorOut = nullptr);
CloudPlatformPageResult parseSupabaseRowsJson(const QByteArray &json,
                                              int limit = kCloudPlatformDefaultPageSize,
                                              int offset = 0,
                                              QString *errorOut = nullptr);
QVector<CloudPlatformStorageBucket> parseSupabaseBucketsJson(const QByteArray &json,
                                                             QString *errorOut = nullptr);
QVector<CloudPlatformAuthUser> parseSupabaseAuthUsersJson(const QByteArray &json,
                                                          QString *errorOut = nullptr);

QVector<NeonProjectInfo> parseNeonProjectsJson(const QByteArray &json,
                                               QString *errorOut = nullptr);
QVector<NeonBranchInfo> parseNeonBranchesJson(const QByteArray &json,
                                              QString *errorOut = nullptr);
QVector<NeonEndpointInfo> parseNeonEndpointsJson(const QByteArray &json,
                                                 QString *errorOut = nullptr);

PocketBaseHealthInfo parsePocketBaseHealthJson(const QByteArray &json,
                                               QString *errorOut = nullptr);
QVector<PocketBaseCollectionInfo> parsePocketBaseCollectionsJson(const QByteArray &json,
                                                                 QString *errorOut = nullptr);
CloudPlatformPageResult parsePocketBaseRecordsJson(const QByteArray &json,
                                                   QString *errorOut = nullptr);

// Runtime operations (call off GUI thread; API keys/tokens live in profile.password in memory only)
bool testCloudPlatformConnection(const ConnectionProfile &profile,
                                 QString *summaryOut = nullptr,
                                 QString *errorOut = nullptr,
                                 int timeoutMs = kCloudPlatformDefaultTimeoutMs);

// Supabase
QVector<CloudPlatformTableInfo> listSupabaseTables(const ConnectionProfile &profile,
                                                   QString *errorOut = nullptr,
                                                   int timeoutMs = kCloudPlatformDefaultTimeoutMs);
CloudPlatformPageResult fetchSupabaseRows(const ConnectionProfile &profile,
                                          const QString &tableName,
                                          int limit = kCloudPlatformDefaultPageSize,
                                          int offset = 0,
                                          int timeoutMs = kCloudPlatformDefaultTimeoutMs);
QVector<CloudPlatformStorageBucket> listSupabaseBuckets(const ConnectionProfile &profile,
                                                        QString *errorOut = nullptr,
                                                        int timeoutMs = kCloudPlatformDefaultTimeoutMs);
QVector<CloudPlatformAuthUser> listSupabaseAuthUsers(const ConnectionProfile &profile,
                                                     QString *errorOut = nullptr,
                                                     int timeoutMs = kCloudPlatformDefaultTimeoutMs);

// Neon
QVector<NeonProjectInfo> listNeonProjects(const ConnectionProfile &profile,
                                          QString *errorOut = nullptr,
                                          int timeoutMs = kCloudPlatformDefaultTimeoutMs);
QVector<NeonBranchInfo> listNeonBranches(const ConnectionProfile &profile,
                                         const QString &projectId,
                                         QString *errorOut = nullptr,
                                         int timeoutMs = kCloudPlatformDefaultTimeoutMs);
QVector<NeonEndpointInfo> listNeonEndpoints(const ConnectionProfile &profile,
                                            const QString &projectId,
                                            QString *errorOut = nullptr,
                                            int timeoutMs = kCloudPlatformDefaultTimeoutMs);
CloudPlatformActionResult startNeonEndpoint(const ConnectionProfile &profile,
                                            const QString &projectId,
                                            const QString &endpointId,
                                            int timeoutMs = kCloudPlatformDefaultTimeoutMs);
CloudPlatformActionResult suspendNeonEndpoint(const ConnectionProfile &profile,
                                              const QString &projectId,
                                              const QString &endpointId,
                                              int timeoutMs = kCloudPlatformDefaultTimeoutMs);

// PocketBase
PocketBaseHealthInfo checkPocketBaseHealth(const ConnectionProfile &profile,
                                           int timeoutMs = kCloudPlatformDefaultTimeoutMs);
QVector<PocketBaseCollectionInfo> listPocketBaseCollections(const ConnectionProfile &profile,
                                                            QString *errorOut = nullptr,
                                                            int timeoutMs = kCloudPlatformDefaultTimeoutMs);
CloudPlatformPageResult listPocketBaseRecords(const ConnectionProfile &profile,
                                              const QString &collectionName,
                                              int page = 1,
                                              int perPage = kCloudPlatformDefaultPageSize,
                                              const QString &filter = {},
                                              int timeoutMs = kCloudPlatformDefaultTimeoutMs);
CloudPlatformActionResult createPocketBaseRecord(const ConnectionProfile &profile,
                                                 const QString &collectionName,
                                                 const QByteArray &jsonBody,
                                                 int timeoutMs = kCloudPlatformDefaultTimeoutMs);
CloudPlatformActionResult deletePocketBaseRecord(const ConnectionProfile &profile,
                                                 const QString &collectionName,
                                                 const QString &recordId,
                                                 int timeoutMs = kCloudPlatformDefaultTimeoutMs);

} // namespace quesail

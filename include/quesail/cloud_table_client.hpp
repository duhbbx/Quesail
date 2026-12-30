// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

constexpr qint64 kCloudTableMaxResponseBytes = 8 * 1024 * 1024;
constexpr int kCloudTableDefaultTimeoutMs = 15000;
constexpr int kCloudTableMaxPageSize = 100;

struct CloudTableMeta {
    QString id;
    QString name;
    QString description;
    QStringList fieldNames;
};

struct CloudTablePage {
    bool ok = false;
    bool truncated = false;
    bool hasMore = false;
    QString nextCursor;
    QString error;
    QStringList columns;
    QVector<QStringList> rows;
};

struct CloudTableExportResult {
    bool ok = false;
    qint64 rowCount = 0;
    QString error;
};

// Pure helpers & protocol parsers
QString buildCloudTableBaseUrl(const ConnectionProfile &profile);
QString extractGoogleSpreadsheetId(const ConnectionProfile &profile);

QVector<CloudTableMeta> parseFeishuTablesJson(const QByteArray &json,
                                              QString *errorOut = nullptr);
CloudTablePage parseFeishuRecordsJson(const QByteArray &json,
                                      QString *errorOut = nullptr);

QVector<CloudTableMeta> parseNotionDatabasesJson(const QByteArray &json,
                                                 QString *errorOut = nullptr);
CloudTablePage parseNotionQueryJson(const QByteArray &json,
                                    QString *errorOut = nullptr);

QVector<CloudTableMeta> parseAirtableTablesJson(const QByteArray &json,
                                                QString *errorOut = nullptr);
CloudTablePage parseAirtableRecordsJson(const QByteArray &json,
                                        QString *errorOut = nullptr);

QVector<CloudTableMeta> parseGoogleSheetsMetaJson(const QByteArray &json,
                                                  QString *errorOut = nullptr);
CloudTablePage parseGoogleSheetsValuesJson(const QByteArray &json,
                                           int startOffset = 0,
                                           int pageSize = kCloudTableMaxPageSize,
                                           QString *errorOut = nullptr);

// Runtime operations (call off GUI thread; token comes from profile.password in memory only)
bool testCloudTableConnection(const ConnectionProfile &profile,
                              QString *summaryOut = nullptr,
                              QString *errorOut = nullptr,
                              int timeoutMs = kCloudTableDefaultTimeoutMs);
QVector<CloudTableMeta> listCloudTables(const ConnectionProfile &profile,
                                        QString *errorOut = nullptr,
                                        int timeoutMs = kCloudTableDefaultTimeoutMs);
CloudTablePage fetchCloudTablePage(const ConnectionProfile &profile,
                                   const QString &tableId,
                                   const QString &cursor = {},
                                   int pageSize = 100,
                                   int timeoutMs = kCloudTableDefaultTimeoutMs);
CloudTableExportResult exportCloudTableToCsv(const CloudTablePage &page,
                                             const QString &localPath);

} // namespace quesail

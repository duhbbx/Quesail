// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

namespace quesail {

struct ConnectionProfile;

constexpr qint64 kUnityCatalogMaxResponseBytes = 8 * 1024 * 1024;
constexpr int kUnityCatalogDefaultTimeoutMs = 15000;

struct UcCatalog {
    QString name;
    QString comment;
    QString owner;
    QString storageRoot;
    QString catalogType;
    qint64 createdAtMs = 0;
    qint64 updatedAtMs = 0;
};

struct UcSchema {
    QString name;
    QString catalogName;
    QString fullName;
    QString comment;
    QString owner;
    QString storageRoot;
    qint64 createdAtMs = 0;
    qint64 updatedAtMs = 0;
};

struct UcColumn {
    QString name;
    QString typeText;
    QString typeName;
    bool nullable = true;
    int position = 0;
    QString comment;
};

struct UcTable {
    QString name;
    QString catalogName;
    QString schemaName;
    QString fullName;
    QString tableType;
    QString dataSourceFormat;
    QString storageLocation;
    QString comment;
    QString owner;
    qint64 createdAtMs = 0;
    qint64 updatedAtMs = 0;
    QVector<UcColumn> columns;
};

struct UcVolume {
    QString name;
    QString catalogName;
    QString schemaName;
    QString fullName;
    QString volumeType;
    QString storageLocation;
    QString comment;
    QString owner;
    qint64 createdAtMs = 0;
    qint64 updatedAtMs = 0;
};

struct UcFunction {
    QString name;
    QString catalogName;
    QString schemaName;
    QString fullName;
    QString dataType;
    QString fullDataType;
    QString routineBody;
    QString routineDefinition;
    QString parameterStyle;
    QString inputParamsSummary;
    QString comment;
    QString owner;
    qint64 createdAtMs = 0;
    qint64 updatedAtMs = 0;
};

// Pure helpers & protocol parsers
QString buildUnityCatalogBaseUrl(const ConnectionProfile &profile);

QVector<UcCatalog> parseUcCatalogsJson(const QByteArray &json,
                                       QString *errorOut = nullptr,
                                       QString *nextPageTokenOut = nullptr);
QVector<UcSchema> parseUcSchemasJson(const QByteArray &json,
                                     QString *errorOut = nullptr,
                                     QString *nextPageTokenOut = nullptr);
QVector<UcTable> parseUcTablesJson(const QByteArray &json,
                                   QString *errorOut = nullptr,
                                   QString *nextPageTokenOut = nullptr);
QVector<UcVolume> parseUcVolumesJson(const QByteArray &json,
                                     QString *errorOut = nullptr,
                                     QString *nextPageTokenOut = nullptr);
QVector<UcFunction> parseUcFunctionsJson(const QByteArray &json,
                                         QString *errorOut = nullptr,
                                         QString *nextPageTokenOut = nullptr);

QString buildUcDuckDbSnippet(const ConnectionProfile &profile, const UcTable &table);
QString buildUcSparkSqlSnippet(const UcTable &table);

// Runtime operations (call off GUI thread; Bearer/PAT token read from profile.password in memory only)
bool testUnityCatalogConnection(const ConnectionProfile &profile,
                                QString *summaryOut = nullptr,
                                QString *errorOut = nullptr,
                                int timeoutMs = kUnityCatalogDefaultTimeoutMs);

QVector<UcCatalog> listUcCatalogs(const ConnectionProfile &profile,
                                  QString *errorOut = nullptr,
                                  int timeoutMs = kUnityCatalogDefaultTimeoutMs);

QVector<UcSchema> listUcSchemas(const ConnectionProfile &profile,
                                const QString &catalogName,
                                QString *errorOut = nullptr,
                                int timeoutMs = kUnityCatalogDefaultTimeoutMs);

QVector<UcTable> listUcTables(const ConnectionProfile &profile,
                              const QString &catalogName,
                              const QString &schemaName,
                              QString *errorOut = nullptr,
                              int timeoutMs = kUnityCatalogDefaultTimeoutMs);

QVector<UcVolume> listUcVolumes(const ConnectionProfile &profile,
                                const QString &catalogName,
                                const QString &schemaName,
                                QString *errorOut = nullptr,
                                int timeoutMs = kUnityCatalogDefaultTimeoutMs);

QVector<UcFunction> listUcFunctions(const ConnectionProfile &profile,
                                    const QString &catalogName,
                                    const QString &schemaName,
                                    QString *errorOut = nullptr,
                                    int timeoutMs = kUnityCatalogDefaultTimeoutMs);

} // namespace quesail

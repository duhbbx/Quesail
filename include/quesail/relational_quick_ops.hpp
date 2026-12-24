// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/database_types.hpp"
#include "quesail/result_export.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class NavDropFileKind {
    Unknown,
    SqlScript,
    TabularImport
};

struct ClassifiedNavDropFiles {
    QStringList sqlFiles;
    QStringList tabularFiles;
    QStringList unsupportedFiles;
    bool hasDuckDbFiles = false;
};

NavDropFileKind classifyNavDropFileKind(const QString &path);
ClassifiedNavDropFiles classifyNavDroppedFiles(const QStringList &paths);
bool isRelationalDropTargetNodeKind(const QString &nodeKind);
bool canAcceptNavFileDrop(DatabaseKind driver, const CatalogNode &targetNode, const QStringList &paths);

enum class SaveResultTableMode {
    CreateAndInsertCached,
    CreateTableAsSelect
};

struct SaveResultTableOptions {
    SaveResultTableMode mode = SaveResultTableMode::CreateAndInsertCached;
    QString schema;
    QString tableName;
    bool includeData = true;
    int maxInsertRows = 1000;
    bool dropIfExists = false;
    bool wrapInTransaction = true;
};

struct SaveResultTablePlan {
    bool valid = false;
    QString createTableSql;
    QString insertSql;
    QString fullScript;
    QStringList inferredColumns;
    QStringList inferredTypes;
    int rowCount = 0;
    bool truncated = false;
    QString error;
};

QString inferSqlColumnTypeForResult(const QueryResult &result, int colIndex, DatabaseKind kind);
QString buildCtasSql(const QString &sourceSelectSql,
                     DatabaseKind kind,
                     const QString &schema,
                     const QString &tableName);
SaveResultTablePlan buildSaveResultTablePlan(const QueryResult &result,
                                             const QString &sourceSelectSql,
                                             DatabaseKind kind,
                                             const SaveResultTableOptions &opts);

QVector<SavedExportPreset> loadExportPresetsFromJson(const QByteArray &jsonBytes);
QByteArray saveExportPresetsToJson(const QVector<SavedExportPreset> &presets);
QVector<SavedExportPreset> upsertExportPreset(QVector<SavedExportPreset> presets,
                                              const SavedExportPreset &preset);
QVector<SavedExportPreset> removeExportPreset(QVector<SavedExportPreset> presets,
                                              const QString &presetName);

} // namespace quesail

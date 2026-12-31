// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "statement_templates.hpp"
#include "background_tasks.hpp"

class QIODevice;
#include <QPair>

namespace quesail {
enum class CatalogObjectChange {
    Drop, DropCascade, Compile, Rename, EnableTrigger, DisableTrigger, RefreshMaterializedView, RefreshIndexStatistics,
    SetMaterializedViewOwner, SetMaterializedViewTablespace, SetMaterializedViewComment,
    SetMaterializedViewRefreshMethod, SetMaterializedViewRefreshMode, SetMaterializedViewRewrite,
    SetMaterializedViewLogging, SetMaterializedViewParallel, SetMaterializedViewNestedRefresh,
    SetMaterializedViewTaskState, CreateMaterializedViewSchedule, SetContinuousAggregateMode,
    SetMaterializedViewRefreshInterval
};
struct CatalogObjectDetails {
    QVector<QPair<QString, QString>> properties;
    QString sql, warning, error;
    bool cancelled = false;
    bool incompleteDefinition = false;
    QVariantMap settings;
};
struct CatalogObjectChangeResult {
    QString error, diagnostics;
    bool applied = false, cancelled = false;
};
QString catalogObjectTypeName(const QString& kind);
bool supportsObjectProperties(DatabaseKind, const QString& kind);
bool supportsObjectCascade(DatabaseKind, const QString& kind);
bool supportsObjectCompile(DatabaseKind, const QString& kind);
bool supportsObjectRename(DatabaseKind, const QString& kind);
bool supportsObjectRename(DatabaseKind, const CatalogNode&);
bool supportsObjectBatchDrop(DatabaseKind, const QString& kind);
enum class CatalogDdl { Create, Alter, Drop };
enum class ObjectBatchSqlKind { Create, Select, Insert, Update, Delete, Truncate, Drop };
bool supportsCatalogDdl(DatabaseKind, const CatalogNode&, CatalogDdl);
QString readCatalogDdl(Database&, const ConnectionProfile&, const CatalogNode&, CatalogDdl, const Cancellation&);
QVector<CatalogObjectChange> materializedViewSettings(DatabaseKind, const CatalogNode& = {});
QString materializedViewSettingName(CatalogObjectChange);
QString materializedViewSettingKey(CatalogObjectChange);
bool supportsObjectBatchSql(DatabaseKind, const QString& kind, std::optional<StatementTemplate>);
bool supportsObjectBatchSql(DatabaseKind, const QString& kind, ObjectBatchSqlKind);
QString objectBatchSqlMenuTitle(DatabaseKind, const QString& kind, ObjectBatchSqlKind);
QString catalogObjectBatchTruncateSql(const ConnectionProfile&, const CatalogNode&);
bool supportsObjectBatchDdl(DatabaseKind, const QString& kind, CatalogDdl);
QString catalogObjectChangeSql(const ConnectionProfile&, const CatalogNode&, CatalogObjectChange, const QString& newName = {});
CatalogObjectDetails readCatalogObjectDetails(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
CatalogObjectChangeResult changeCatalogObject(const ConnectionProfile&, const CatalogNode&, CatalogObjectChange,
                                              const Cancellation&, const QString& newName = {});
CatalogObjectChangeResult changeCatalogObject(Database&, const ConnectionProfile&, const CatalogNode&,
                                              CatalogObjectChange, const Cancellation&, const QString& newName = {});
CatalogObjectChangeResult revalidateDb2Object(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
void prepareDamengCascade(Database&, const Cancellation&);
QStringList catalogBatchDropSql(const ConnectionProfile&, const QVector<CatalogNode>&, bool cascade);
struct CatalogBatchDropResult {
    QVector<CatalogNode> removed;
    QString error;
    bool cancelled = false, rolledBack = false;
};
CatalogBatchDropResult dropCatalogBatch(const ConnectionProfile&, const QVector<CatalogNode>&, bool cascade,
                                        const TaskContext&);
void writeCatalogBatchSql(Database&, const ConnectionProfile&, const QVector<CatalogNode>&,
                          std::optional<StatementTemplate>, QIODevice&, const TaskContext&, qint64 byteLimit = 0);
void writeCatalogBatchSql(const ConnectionProfile&, const QVector<CatalogNode>&,
                          std::optional<StatementTemplate>, QIODevice&, const TaskContext&, qint64 byteLimit = 0);
void writeCatalogBatchSql(Database&, const ConnectionProfile&, const QVector<CatalogNode>&,
                          ObjectBatchSqlKind, QIODevice&, const TaskContext&, qint64 byteLimit = 0);
void writeCatalogBatchSql(const ConnectionProfile&, const QVector<CatalogNode>&,
                          ObjectBatchSqlKind, QIODevice&, const TaskContext&, qint64 byteLimit = 0);
void writeCatalogBatchDdl(Database&, const ConnectionProfile&, const QVector<CatalogNode>&,
                          CatalogDdl, QIODevice&, const TaskContext&, qint64 byteLimit = 0);
void writeCatalogBatchDdl(const ConnectionProfile&, const QVector<CatalogNode>&,
                          CatalogDdl, QIODevice&, const TaskContext&, qint64 byteLimit = 0);
}
Q_DECLARE_METATYPE(quesail::CatalogObjectDetails)
Q_DECLARE_METATYPE(quesail::CatalogObjectChangeResult)
Q_DECLARE_METATYPE(quesail::CatalogBatchDropResult)

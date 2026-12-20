// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "data_edit.hpp"
#include "background_tasks.hpp"
#include "source_design.hpp"

namespace quesail {

bool tdengineNativeClient(const QString& libraryPath);
QString tdengineIdentifier(const QString&);
QString tdengineName(const CatalogNode&);
QString tdengineLiteral(const QVariant&, const QString& type = {});
QString tdengineDefinitionSql(const CatalogNode&);
QString exportTdengineSql(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&, bool withData);
CatalogResult loadTdengineCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readTdengineTable(Database&, const CatalogNode&, const Cancellation&, bool details);
bool tdengineTag(const TableColumn&);
bool tdengineCanWrite(const ConnectionProfile&, const TableDefinition&);
bool tdengineCanDelete(const TableDefinition&);
DataCommitResult writeTdengineRows(Database&, const ConnectionProfile&, const TableDefinition&,
                                  const QVector<DataRowChange>&, const Cancellation&);
QString tdengineCopyCreate(const TableDefinition&, const CatalogNode& destination);
QStringList tdengineTableChanges(const TableDefinition&, const TableDefinition&);
QString tdengineSourceTemplate(const CatalogNode&);
QString tdengineSourceStatement(const CatalogNode&, const QString&, bool existing, bool rewriteTarget = false);
QString tdengineSourceDrop(const CatalogNode&);
QString tdengineFunctionCall(const SourceDefinition&);
SourceDefinition readTdengineSource(Database&, const CatalogNode&, const Cancellation&);
SourceDesignResult applyTdengineSource(const ConnectionProfile&, const SourceDefinition&, const CatalogNode&,
                                       const QString&, bool remove, const Cancellation&);

bool isTdengineSupertableType(const QString& tableKind);
bool shouldSkipTdengineSupertableDirectDataExport(bool isSupertable);
QString buildTdengineSubtableInsertSql(const QString& database,
                                       const QString& subtableName,
                                       const QString& supertableName,
                                       const QStringList& tagValuesSql,
                                       const QStringList& columns,
                                       const QStringList& rowValuesSql);
QString buildTdengineCloudRestDisplayUrl(const QString& cloudHost,
                                         const QString& databaseName);
struct TdengineEndpointCompat {
    bool isLegacyV2 = false;
    QString restSqlPath;
    bool requiresDatabaseInUrl = false;
};
TdengineEndpointCompat resolveTdengineRestEndpointCompat(const QString& serverVersion,
                                                       const QString& database = {});
}

#pragma once
#include "table_design.hpp"
#include "background_tasks.hpp"
#include <optional>

namespace quesail {
bool hasOlapWorkbench(DatabaseKind);
QString olapName(const ConnectionProfile&,const CatalogNode&);
QString olapString(QString);
QString olapValue(const QVariant&,const QString& type);
TableDefinition readOlapTable(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details);
QStringList olapTableChanges(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
bool isOlapColumnChange(const ConnectionProfile&,const CatalogNode&,const QString&);
QString latestOlapColumnJob(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
void waitForOlapColumnChange(Database&,const ConnectionProfile&,const CatalogNode&,const QString& previousJob,
                            const QString& previousDefinition,const Cancellation&);
QString exportOlapDatabase(const ConnectionProfile&,const CatalogNode&,const QString& destination,const TaskContext&);
QString dorisTableSizesCatalogSql(const QString& database);
std::optional<qint64> parseDorisTableSizeBytes(const QString& humanSizeText);
struct ClickHouseNestedField {
    QString fullName;
    QString arrayType;
};
QVector<ClickHouseNestedField> expandClickHouseNestedColumn(const QString& columnName,
                                                            const QString& columnType);
QString formatClickHouseMapPreview(const QVector<QPair<QString, QString>>& entries, int maxEntries = 200);
bool isClickHouseExternalMetadataEngine(const QString& engineName);
}

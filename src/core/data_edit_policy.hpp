#pragma once

#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include <stdexcept>

namespace quesail {

/**
 * Describes dialect-varying capabilities and syntax rules for grid browsing and row-level data editing.
 */
struct DataEditDialectPolicy {
    bool usesDriverTransaction = false;
    bool explicitNullsLast = false;
    bool supportsDirectTableEditing = false;
    bool supportsTableBrowsing = false;
    bool supportsDefaultOnUpdate = false;
    bool isCqlFamily = false;
    bool isWarehouseAnalytical = false;
    DataRowIdentityMode noPkRowIdentityMode = DataRowIdentityMode::None;
    QString tableLockHint;
    QString rowLockSuffix;
    QString primaryKeyImmutableReason;
};

const DataEditDialectPolicy &dataEditDialectPolicy(DatabaseKind kind);

namespace data_edit_detail {

struct DataOrder {
    int column = -1;
    bool descending = false;
};

struct CqlDataQuery {
    QString sql;
    QVector<QVariant> bindings;
};

[[noreturn]] void failEdit(const QString &message);
inline bool isNullValue(const QVariant &v) { return !v.isValid() || v.isNull(); }

QueryResult checkBoundQuery(Database &db, const QString &sql, const QVector<QVariant> &args,
                            const Cancellation &cancel, QueryLimits limits = {});
QString bindParam(QVector<QVariant> &args, const QVariant &value, DatabaseKind kind);
QString bindTypedColumn(QVector<QVariant> &args, const QVariant &value, DatabaseKind kind,
                        const TableColumn &column);
QString dataIdentifier(QString name, DatabaseKind kind);
QStringList quotedColumnNames(const TableDefinition &d, DatabaseKind kind);
bool equalValue(const QVariant &a, const QVariant &b);
int findDataColumn(const TableDefinition &schema, const QString &name);
QVector<DataOrder> resolveOrder(const TableDefinition &schema, const DataPageRequest &request,
                                const QVector<int> &keys);
QString filterPredicate(const QString &column, const TableColumn &info, DataFilter condition,
                        const QVariant &value, QVector<QVariant> &args, DatabaseKind kind);
QString keyWhere(const TableDefinition &d, const QVector<QVariant> &original, QVector<QVariant> &args,
                 DatabaseKind kind, const QString &rowId = {});
void driverEditTransaction(Database &db, TransactionAction action, const Cancellation &cancel);
void finishEditTransaction(Database &db, DatabaseKind kind, TransactionAction action,
                           const Cancellation &cancel);
bool canUseNoPkRowIdentity(DatabaseKind kind, const TableDefinition &schema);
QString noPkRowIdSelectExpr(DataRowIdentityMode mode, DatabaseKind kind, const QString &alias);
QString noPkRowIdOrderExpr(DataRowIdentityMode mode, bool descending);
QString noPkRowIdReadOnlyError(DataRowIdentityMode mode);

// Implemented in data_edit_cql.cpp
bool canInsertCqlRow(const ConnectionProfile &profile, const TableDefinition &schema);
bool canModifyCqlRow(const ConnectionProfile &profile, const TableDefinition &schema);
QString cqlDataIdentity(Database &db, const CatalogNode &node, const Cancellation &cancel);
TableDefinition readCqlDataTable(Database &db, const ConnectionProfile &profile, CatalogNode node,
                                 const QString &identity, const Cancellation &cancel);
DataCommitResult insertCqlDataRow(const ConnectionProfile &profile, const TableDefinition &schema,
                                  const DataRowChange &row, const Cancellation &cancel);
DataCommitResult modifyCqlDataRows(const ConnectionProfile &profile, const TableDefinition &schema,
                                   const QVector<DataRowChange> &changes, const Cancellation &cancel);
CqlDataQuery cqlDataQuery(const ConnectionProfile &profile, const TableDefinition &schema,
                          const DataPageRequest &request);
QByteArray cqlQueryFingerprint(const ConnectionProfile &p, const TableDefinition &schema,
                               const CqlDataQuery &query, const DataPageRequest &request);

// Implemented in data_edit_warehouse.cpp
QString analyticalDataName(const CatalogNode &node, DatabaseKind kind);
bool prestoAcidTable(const QString &ddl);
QString prestoSqlWriteDefinition(Database &db, const ConnectionProfile &profile,
                                 const TableDefinition &table, const Cancellation &cancel);
QString trinoIcebergWriteVersion(Database &db, const ConnectionProfile &profile,
                                 const TableDefinition &table, const Cancellation &cancel);
TableDefinition readAnalyticalDataTable(Database &db, const ConnectionProfile &profile,
                                        CatalogNode node, const Cancellation &cancel);
DataCommitResult writeDremioRows(Database &db, const TableDefinition &schema,
                                 const QVector<DataRowChange> &changes, const Cancellation &cancel);
DataCommitResult writePrestoSqlRows(Database &db, const ConnectionProfile &profile,
                                    const TableDefinition &schema, const QVector<DataRowChange> &changes,
                                    const Cancellation &cancel);
DataCommitResult writeTrinoIcebergRow(Database &database, const ConnectionProfile &profile,
                                      const TableDefinition &schema, const QVector<DataRowChange> &changes,
                                      const Cancellation &cancel);

} // namespace data_edit_detail

} // namespace quesail

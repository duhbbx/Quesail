// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"
#include <QPair>
#include <QVector>

namespace quesail {
QString exportClickHouseDatabaseSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                                    const TaskContext&);

QString buildClickHouseKillQuerySql(const QString& queryId, bool sync = false);
QString buildClickHouseScopedTablesSql(const QString& databaseName);
bool isClickHouseGeoTypeName(const QString& typeName);
QString formatClickHousePointValueAsWkt(const QString& rawTupleValue);

QString mapCsvInferredTypeToClickHouse(const QString& inferredKind, bool nullable = true);
QString unwrapClickHouseWrapperType(const QString& rawType);
QString buildClickHouseUseDatabaseSql(const QString& databaseName);

struct ClickHouseMtlsValidation {
    bool valid = false;
    bool mutualTlsEnabled = false;
    QString error;
};

ClickHouseMtlsValidation validateClickHouseClientCertAuth(const QString& clientCertPath,
                                                          const QString& clientKeyPath,
                                                          const QString& caCertPath = {});

QString appendClickHouseTableSettingsClause(const QString& createTableSql,
                                            const QVector<QPair<QString, QString>>& settings);
bool isClickHouseAggregateFunctionType(const QString& typeName);
QString wrapClickHouseLowCardinalityType(const QString& innerType, bool nullable);
bool clickHouseLowCardinalityNeedsSuspiciousSetting(const QString& innerType);
QString formatClickHouseMapValueDisplay(const QVector<QPair<QString, QString>>& entries);
bool isClickHouseArrayColumnType(const QString& typeName);
QString extractClickHouseArrayElementType(const QString& typeName);
QString unwrapClickHouseNullableType(const QString& typeName);
bool clickHouseColumnSupportsValueFilterOperators(const QString& typeName);
bool isClickHouseJsonColumnType(const QString& typeName);
QString formatClickHouseNumericArrayLiteral(const QStringList& numericValues);
QString stripClickHouseIpLeadingSlash(const QString& rawIpText);
QString formatClickHouseNestedStringArrayDisplay(const QVector<QStringList>& groups);
bool clickHouseLowCardinalitySupportsFilterMenu(const QString& typeName);
QString formatClickHouseDateTimeNormalized(const QString& rawValue, const QString& columnType);
QString formatClickHouseUnsignedIntNormalized(const QVariant& value, const QString& columnType);
QString formatClickHouseComplexValueForDisplay(const QVariant& value, const QString& columnType);
QString formatClickHouseSpecialColumnPlaceholder(const QString& columnType, const QVariant& rawValue);
QString formatClickHouseDateTime64Exact(const QString& rawValue, int scale = 3);
bool isClickHouseBFloat16Type(const QString& columnType);
QString buildClickHouseDeleteWhereDateTimeExpr(const QString& columnName, const QString& isoDateTime);
struct ClickHouseNormalizedConnection {
    QString host;
    int port = 8123;
    bool useTls = false;
    bool disableLz4Compression = false;
    QString warning;
};
ClickHouseNormalizedConnection normalizeClickHouseConnectionConfig(const QString& host,
                                                                 int port,
                                                                 bool isCloudOrTls,
                                                                 bool viaSshTunnel);
QString parseClickHouseServerVersionLoose(const QString& rawVersion);
QString buildClickHouseSafeTablesCatalogSql(const QString& database);
}

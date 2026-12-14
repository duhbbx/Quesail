#pragma once
#include "database.hpp"

namespace quesail {
struct OceanBaseDumpObjects {
    QStringList ignoredTables;
    QByteArray definitions;
    bool events = false;
};

// Materialized views share the table namespace on OceanBase but cannot be
// passed to mysqldump as tables. Preserve the native definitions separately.
OceanBaseDumpObjects readOceanBaseDumpObjects(Database&, const ConnectionProfile&, const Cancellation&);

QString oceanBaseOracleSourceSql(const QString& owner, const QString& objectName,
                                 const QString& objectType = QStringLiteral("PROCEDURE"));
QString oceanBaseSafeClobSelectExpr(const QString& columnName, DatabaseKind kind,
                                    int maxChars = 4000);
std::optional<ConnectionProfile> parseObClientCommand(const QString& commandLine,
                                                      QString* error = nullptr);
}

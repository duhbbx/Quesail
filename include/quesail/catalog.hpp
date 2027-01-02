// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "database.hpp"
namespace quesail {
// Names are separate components; a dot inside a quoted identifier is never
// split.
struct CatalogNode {
  QString kind = "connection", name, database, schema, object, key, detail;
  bool expandable = true;
  QVariantMap tableProperties;
  QString comment;
};
// Display overload identity consistently in the tree and object list.
QString catalogNodeLabel(const CatalogNode&);
struct CatalogTableField {
  enum class Format { Text, Number, Bytes };
  const char* key;
  const char* label;
  Format format = Format::Text;
  int listWidth = 0;
};
const QVector<CatalogTableField>& catalogTableFields();
QString catalogTableValue(const CatalogTableField&, const QVariant&, bool exactBytes = false);
struct CatalogResult {
  QString serverVersion;
  DatabaseVersion detectedVersion = DatabaseVersion::Unknown;
  QVector<CatalogNode> nodes;
  QString error;
  bool truncated = false, cancelled = false;
  int filteredOutCount = 0;
  bool filterApplied = false;
  qint64 elapsedMs = 0;
  bool fromCache = false;
  bool appendedPage = false;
  QString nextCursor;
};
CatalogResult loadCatalog(Database &, const ConnectionProfile &,
                          const CatalogNode &, const Cancellation &);
struct CatalogChildCount {
  int count = -1; // Unavailable.
  bool truncated = false;
};
QVector<CatalogChildCount> countCatalogChildren(Database &, const ConnectionProfile &,
                                               const QVector<CatalogNode> &, bool showSystemObjects,
                                               const Cancellation &);
bool isSystemCatalogNode(DatabaseKind, const CatalogNode &);
enum class IdentifierQuoting { Always, Minimal };
bool identifierNeedsQuoting(const QString &name, quesail::DatabaseKind driver);
QString quoteIdentifier(QString, quesail::DatabaseKind driver);
QString quoteIdentifier(QString name, quesail::DatabaseKind driver, IdentifierQuoting mode);
int effectiveCatalogObjectLimit(const ConnectionProfile &profile, const CatalogNode &parent,
                                int fallbackLimit = 1000);
QString previewSql(const ConnectionProfile &, const CatalogNode &);
QString definitionSql(const ConnectionProfile &, const CatalogNode &);
QString effectivePostgresDatabaseName(const ConnectionProfile &, const QString &reportedDatabase);
void ensureConfiguredPostgresDatabaseListed(const ConnectionProfile &,
                                            const CatalogNode &parent,
                                            QVector<CatalogNode> &nodes);
QString formatOracleObjectStatusDetail(const QString &objectType, const QString &status);
enum class CatalogObjectHealth { Normal, Warning, Invalid };
CatalogObjectHealth catalogObjectHealth(const CatalogNode &node);
bool catalogObjectDisabled(const CatalogNode &node);
QString oracleCatalogParametersSql(const QString &ownerLiteral, const QString &objectLiteral,
                                   bool includeDefaulted = true);
QString oracleRoutineMetadataSql(const QString &ownerLiteral, bool oceanBase, bool includeDefaulted = true);
QString oracleParameterMetadataSql(const QString &ownerLiteral, bool oceanBase,
                                   bool includeDbmsTf = false, bool includeDefaulted = true);
QString kingbaseSchemaObjectsSql(const QString &schemaLiteral, bool includeSysPackageFilter = true);
} // namespace quesail
Q_DECLARE_METATYPE(quesail::CatalogNode)
Q_DECLARE_METATYPE(quesail::CatalogResult)
Q_DECLARE_METATYPE(quesail::CatalogChildCount)

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"

#include <QJsonObject>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

/**
 * DBeaver-style Include/Exclude object filter rules for navigation tree nodes.
 * Stored per scope (connection default or specific folder) inside tableSettings.
 */
struct CatalogObjectFilter {
    bool enabled = true;
    bool caseSensitive = false;
    bool useRegex = false;
    QStringList includePatterns;
    QStringList excludePatterns;

    bool isEmpty() const {
        return includePatterns.isEmpty() && excludePatterns.isEmpty();
    }
    bool isActive() const {
        return enabled && !isEmpty();
    }
    bool operator==(const CatalogObjectFilter &other) const {
        return enabled == other.enabled &&
               caseSensitive == other.caseSensitive &&
               useRegex == other.useRegex &&
               includePatterns == other.includePatterns &&
               excludePatterns == other.excludePatterns;
    }
    bool operator!=(const CatalogObjectFilter &other) const {
        return !(*this == other);
    }

    QJsonObject toJson() const;
    static CatalogObjectFilter fromJson(const QJsonObject &obj);
    QString summaryText() const;
    QString tooltipDetails() const;
};

struct CatalogFilterScope {
    QString profileId;
    QString database;
    QString schema;
    QString folderKind;

    bool isConnectionLevel() const {
        return database.isEmpty() && schema.isEmpty();
    }
    QString storageKey() const;
    QString connectionKey() const;
};

struct CatalogFilterPreset {
    QString id;
    QString label;
    QString description;
    CatalogObjectFilter filter;
};

inline constexpr const char *kCatalogObjectFiltersSettingsKey = "__catalogObjectFilters__";
inline constexpr const char *kCatalogFilterNodePropertyKey = "__quesailCatalogFilter__";
inline constexpr int kMaxCatalogFilterPatterns = 256;
inline constexpr int kMaxSqlPushdownPatterns = 16;

QVector<CatalogFilterPreset> builtinCatalogFilterPresets();

QStringList parseFilterPatternLines(const QString &rawText);

QRegularExpression compileCatalogFilterPattern(const QString &pattern,
                                               bool useRegex,
                                               bool caseSensitive,
                                               QString *errorOut = nullptr);

bool validateCatalogObjectFilter(const CatalogObjectFilter &filter,
                                 QString *errorOut = nullptr);

bool matchesCatalogObjectFilter(const QString &objectName,
                                const CatalogObjectFilter &filter);

QString suggestPrefixPatternForObject(const QString &objectName);

bool isFilterableCatalogFolderKind(const QString &kind);
bool isFilterableCatalogObjectKind(const QString &kind);
QString effectiveFilterFolderKind(const CatalogNode &node, DatabaseKind driver);
QString parentFolderKindForObjectKind(const QString &objectKind);
QString catalogFilterFolderDisplayName(const QString &folderKind);

CatalogObjectFilter loadExactCatalogObjectFilter(const QJsonObject &tableSettings,
                                                 const CatalogFilterScope &scope);

CatalogObjectFilter resolveCatalogObjectFilter(const QJsonObject &tableSettings,
                                               const QString &profileId,
                                               const CatalogNode &parentNode,
                                               DatabaseKind driver,
                                               bool *inheritedFromConnection = nullptr);

void saveCatalogObjectFilter(QJsonObject &tableSettings,
                             const CatalogFilterScope &scope,
                             const CatalogObjectFilter &filter);

void clearCatalogObjectFilter(QJsonObject &tableSettings,
                              const CatalogFilterScope &scope);

void clearAllConnectionCatalogFilters(QJsonObject &tableSettings,
                                      const QString &profileId);

bool hasAnyConnectionCatalogFilters(const QJsonObject &tableSettings,
                                    const QString &profileId);

void attachCatalogFilterToNode(CatalogNode &node,
                               const CatalogObjectFilter &filter);

CatalogObjectFilter extractCatalogFilterFromNode(const CatalogNode &node);

/**
 * Phase 2: Dialect-aware, injection-safe SQL WHERE-AND pushdown clause builder.
 * Returns empty string when the filter cannot be safely pushed down (disabled,
 * regex mode, >16 patterns, control characters, or overlong patterns).
 */
QString buildCatalogSqlPushdownClause(DatabaseKind driver,
                                      const QString &columnExpr,
                                      const CatalogObjectFilter &filter);

QString catalogFilterSqlClause(DatabaseKind driver,
                               const QString &columnExpr,
                               const CatalogNode &parentNode);

/**
 * Phase 1: Unified worker-side post-filter across all database kinds.
 * Never removes structural nodes ("note" or folder nodes).
 */
void applyCatalogObjectFilterToResult(const CatalogNode &parent,
                                      CatalogResult &result);

} // namespace quesail

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace quesail {

struct EngineCapabilities {
    bool transactions = true;
    bool storageUsage = false;
    bool catalogDdl = false;
    bool typedPgwire = false;
    bool gaussCatalog = false;
    bool renamedCatalog = false;
    bool distributed = false;
    bool tableDesignJdbc = false;
    bool supportsSchemas = false;
    bool supportsSequences = false;
    bool supportsExplain = true;
    bool supportsTransactionalDdl = false;
    bool supportsReturning = false;
    bool supportsSavepoints = false;
    bool statementErrorAbortsTransaction = false;
    bool supportsReleaseSavepoint = true;
    bool isNoSql = false;
    bool isSearchEngine = false;
    bool isMessageQueue = false;
    bool isTimeSeries = false;
    bool isGraphDb = false;
};

struct EngineManifest {
    DatabaseKind kind = DatabaseKind::Unknown;
    QString key;
    QString family;
    QString inherits;
    QString protocol;
    QString dialect;
    QString scopeMode;
    QString upsertStyle;
    QString dummyFromClause;
    QString identifierQuoteOpen;
    QString identifierQuoteClose;
    QString paginationStyle;
    QString defaultSchema;
    QString uriScheme;
    QString savepointStyle;
    int defaultPort = 0;
    EngineCapabilities capabilities;
};

class EngineRegistry {
public:
    EngineRegistry() = default;

    static const EngineRegistry &instance();

    bool loadManifestJson(const QByteArray &jsonBytes, QString *errorOut = nullptr);
    bool loadManifestResource(const QString &resourcePath, QString *errorOut = nullptr);

    bool contains(DatabaseKind kind) const;
    bool containsKey(const QString &key) const;
    int count() const;

    std::optional<EngineManifest> find(DatabaseKind kind) const;
    std::optional<EngineManifest> findByKey(const QString &key) const;
    QVector<EngineManifest> enginesInFamily(const QString &family) const;
    QVector<EngineManifest> allEngines() const;
    QStringList families() const;
    int defaultPortFor(DatabaseKind kind, int fallback = 0) const;
    bool isInFamily(DatabaseKind kind, const QString &family) const;
    QStringList loadErrors() const;

private:
    QStringList order_;
    QHash<QString, EngineManifest> byKey_;
    QHash<DatabaseKind, QString> keyByKind_;
    QStringList loadErrors_;
};

} // namespace quesail

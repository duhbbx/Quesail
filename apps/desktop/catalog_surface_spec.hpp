// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/table_design.hpp"
#include "quesail/types.hpp"

#include <QString>

namespace quesail {

struct QueryScopeSpec {
    bool schemaOnly = false;
    bool schemaOnDatabase = false;
    bool clearSchema = false;
    bool primarySelectable = false;
    bool secondarySelectable = false;
    bool primaryVisible = true;
    bool usesSchemaCatalogAtConnection = false;
    QString defaultPrimaryDatabase;
    QString primaryHelpKey;
    QString secondaryHelpKey;
    QString secondaryFallbackLabel;
};

struct ScopeNamespaceSpec {
    bool hasDatabase = false;
    bool hasSchema = false;
    bool schemaAtRoot = false;
    QString databaseLabel;
    QString schemaLabel;
    QString defaultSchema;
};

ScopeNamespaceSpec scopeNamespaceSpec(const ConnectionProfile &profile);
bool queryTransactionsSupported(const ConnectionProfile &profile);
QueryScopeSpec queryScopeSpec(const ConnectionProfile &profile, bool isQueryTab);
QString queryCatalogRequestNodeKind(const ConnectionProfile &profile, bool schemas);
QString queryCatalogLoadingStatusKey(DatabaseKind driver, bool schemas);
bool opensQueryOnNamespaceExpand(DatabaseKind driver);
QString queryTabNamespaceName(const ConnectionProfile &profile,
                              const QString &database,
                              const QString &schema);
QString defaultPrimaryDatabaseForConnection(const ConnectionProfile &profile);

enum class CatalogActivationAction {
    None,
    OpenConnection,
    OpenInfraNode,
    ExpandAndOpenInfraNode,
    ExpandAndOpenSsh,
    ToggleExpandAndOpenInfraNode,
    OpenObjects,
    ExpandAndOpenObjects,
    OpenServerAccounts,
    OpenScheduledJobs,
    OpenTablespaces,
    OpenEvent,
    PreviewNode,
    OpenSnippet,
    OpenQueryLibraryFile,
    OpenQueryLibrary,
    OpenSource,
    OpenTableChild,
    ToggleExpandAndOpenObjects,
};

CatalogActivationAction resolveCatalogActivation(const CatalogNode &node,
                                                 DatabaseKind driver,
                                                 bool triggerSourceDesignSupported);

} // namespace quesail

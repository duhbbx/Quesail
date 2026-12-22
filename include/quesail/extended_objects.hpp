// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/object_management.hpp"

#include <optional>

namespace quesail {

bool isExtendedObjectFolderKind(const QString &kind);
bool isExtendedObjectKind(const QString &kind);

QString extendedObjectTypeName(const QString &kind);
QString extendedObjectIconCategory(const QString &kind);
QString extendedObjectParentFolderKind(const QString &kind);

bool supportsExtendedObjectProperties(DatabaseKind driver, const QString &kind);
bool supportsExtendedObjectCascade(DatabaseKind driver, const QString &kind);
bool supportsExtendedObjectToggle(DatabaseKind driver, const QString &kind);
bool supportsExtendedObjectEdit(DatabaseKind driver, const QString &kind);

QVector<CatalogNode> extendedObjectFolders(const ConnectionProfile &profile, const CatalogNode &parent);
std::optional<CatalogResult> loadExtendedObjectCatalog(Database &db, const ConnectionProfile &profile,
                                                       const CatalogNode &parent, const Cancellation &cancel);

QString extendedObjectDefinitionSql(const ConnectionProfile &profile, const CatalogNode &node);
QString upgradeLegacyDamengTypeDefinitionSql(const QString &sql);
QString extendedObjectCreateTemplate(const ConnectionProfile &profile, const CatalogNode &parentOrNode);
QString extendedObjectEditScript(const ConnectionProfile &profile, const CatalogNode &node,
                                 const QString &currentDefinitionSql = {});
QString extendedObjectDropSql(const ConnectionProfile &profile, const CatalogNode &node, bool cascade = false);
QString extendedObjectToggleSql(const ConnectionProfile &profile, const CatalogNode &node, bool enable);

std::optional<CatalogObjectDetails> readExtendedObjectDetails(Database &db, const ConnectionProfile &profile,
                                                              const CatalogNode &node, const Cancellation &cancel);

} // namespace quesail

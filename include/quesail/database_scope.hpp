// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include <QString>

namespace quesail {

struct CatalogNode;
struct ConnectionProfile;

bool supportsDatabaseEdit(DatabaseKind);
ConnectionProfile scopeDatabase(ConnectionProfile, const CatalogNode&);

struct ErrorObjectReference {
    QString schema;
    QString object;
    QString kindHint;
    bool valid() const { return !object.trimmed().isEmpty(); }
    QString displayName() const { return schema.isEmpty() ? object : (schema + QLatin1Char('.') + object); }
};

ErrorObjectReference extractErrorObjectReference(const QString& errorMessage);

} // namespace quesail

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/table_design.hpp"

namespace quesail {

bool supportsStandaloneCommentOnDdl(DatabaseKind kind);

QStringList tableCommentStatements(const ConnectionProfile& profile, const TableDefinition& definition);

QString appendMissingTableCommentDdl(const QString& existingDdl,
                                     const ConnectionProfile& profile,
                                     const TableDefinition& definition);

QStringList composeTableStructureStatements(const ConnectionProfile& profile,
                                            const TableDefinition& definition,
                                            bool includeObjects = true);

QString composeTableStructureDdl(const ConnectionProfile& profile,
                                 const TableDefinition& definition,
                                 bool includeObjects = true);

void enrichVerifiedJdbcTableComments(Database& db,
                                     DatabaseKind kind,
                                     TableDefinition& table,
                                     const Cancellation& cancel);

void appendOracleTableCommentStatements(Database& db,
                                        const ConnectionProfile& profile,
                                        const CatalogNode& node,
                                        QStringList& statements,
                                        const Cancellation& cancel);

} // namespace quesail

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/metadata_cache.hpp"

#include <QVariantMap>

namespace quesail {

struct QueryOutcome;

void parseMysqlSqlModeInto(const QString &sqlMode, DatabaseKind kind, SessionLanguageState &out);
void parseSqlServerSessionOptionsInto(int optionsBitmask, SessionLanguageState &out);
void parseDamengCompatibleModeInto(const QString &raw, SessionLanguageState &out);

bool statementMayChangeSessionLanguageState(DatabaseKind kind, const QString &sql);

QVariantMap sessionLanguageStateToVariantMap(const SessionLanguageState &state);
SessionLanguageState sessionLanguageStateFromVariantMap(const QVariantMap &map);

SessionLanguageState probeSessionLanguageState(Database &db,
                                               DatabaseKind kind,
                                               const Cancellation &cancel);

void applySessionLanguageState(sql::compiler::LanguageOptions &options,
                               const SessionLanguageState &state,
                               DatabaseKind kind);

void registerPgExtensionTypesIntoSnapshot(MetadataSnapshot &snapshot);
void collectMetadataSessionLanguageState(Database &db,
                                         const ConnectionProfile &profile,
                                         MetadataSnapshot &out,
                                         const Cancellation &cancel);
void applyMetadataSnapshotLanguageOptions(sql::compiler::LanguageOptions &options,
                                          DatabaseKind kind,
                                          const QString &database,
                                          const MetadataSnapshotPtr &snapshot);
void maybeProbeQuerySessionLanguageState(Database &db,
                                         DatabaseKind kind,
                                         QueryOutcome &outcome,
                                         const QStringList &executedStatements,
                                         const Cancellation &cancel);

} // namespace quesail

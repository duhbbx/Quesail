// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "editor_completion.hpp"
#include "quesail/database_types.hpp"
#include "quesail/metadata_cache.hpp"

#include <QString>
#include <optional>

namespace quesail {

std::optional<EditorCompletionResult> completeNoSqlQuery(
    DatabaseKind kind,
    const QString &text,
    int cursor,
    const MetadataSnapshotPtr &metadata);

void appendSearchMappingFieldCompletions(
    const QString &text,
    const QString &prefix,
    int tokenBegin,
    int tokenEnd,
    bool hasOpeningQuote,
    bool hasClosingQuote,
    const MetadataSnapshotPtr &metadata,
    EditorCompletionResult &result);

} // namespace quesail

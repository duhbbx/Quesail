// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/data_generation_turbo.hpp"

namespace quesail::generation {

// Builds a single pushdown chunk SQL statement covering [offset, offset + chunkCount).
QString buildServerPushdownChunkSql(const TableDefinition &table,
                                    DatabaseKind kind,
                                    const QJsonObject &rules,
                                    qint64 offset,
                                    qint64 chunkCount,
                                    quint64 seed,
                                    bool fastLoadHint,
                                    QString &outError);

} // namespace quesail::generation

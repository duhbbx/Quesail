// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QStringList>

namespace quesail {

QString buildFirebirdUpsertSql(const QString &qualifiedTable,
                               const QStringList &quotedColumns,
                               const QStringList &quotedMatchingKeys,
                               const QStringList &valueExpressions);

QString mapColumnTypeToFirebird(const QString &sourceType);

} // namespace quesail

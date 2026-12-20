// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QVariant>
#include <optional>

namespace quesail {
QString cqlValueSql(const QVariant&, const QString& type);

enum class CqlConsistencyLevel {
    Any,
    One,
    Two,
    Three,
    Quorum,
    All,
    LocalQuorum,
    EachQuorum,
    Serial,
    LocalSerial,
    LocalOne
};
std::optional<CqlConsistencyLevel> parseCqlConsistencyLevel(const QString& raw);
QString formatCqlConsistencyLevel(CqlConsistencyLevel level);
bool isValidCqlWriteConsistency(CqlConsistencyLevel level, QString* reason = nullptr);
QString buildCqlConsistencyCommand(CqlConsistencyLevel level);
QString formatCqlUuidCanonicalString(const QVariant& rawValue);
}

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace quesail {

QStringList cassandraConsistencyLevels();
bool isValidCassandraConsistency(const QString &value);
QStringList parseCassandraContactPoints(const QString &primaryHost, const QString &extraHosts);
void writeCassandraConnectionOptions(const ConnectionProfile &profile, QJsonObject &out);
void readCassandraConnectionOptions(ConnectionProfile &profile, const QJsonObject &value);
void validateCassandraConnectionProfile(const ConnectionProfile &profile);

} // namespace quesail

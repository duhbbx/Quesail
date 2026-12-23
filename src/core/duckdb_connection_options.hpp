// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/connection_options.hpp"
#include "quesail/types.hpp"
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace quesail {

QJsonObject duckDbConnectionOptionsToJson(const DuckDbConnectionOptions &opt);
void readDuckDbConnectionOptions(DuckDbConnectionOptions &opt, const QJsonObject &obj);
QString effectiveDuckDbTarget(const ConnectionProfile &profile);
QString buildDuckDbEncryptedAttachSql(const QString &absPath, const QString &key, bool readOnly);
QString validateDuckDbConnectionOptions(const ConnectionProfile &profile);
QStringList buildDuckDbSessionBootstrapSql(const ConnectionProfile &profile);

} // namespace quesail

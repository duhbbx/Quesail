// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include <QVector>
#include <memory>

namespace quesail {

QVector<DriverInfo> extendedDriverInfos();
QVector<DatabaseKind> extendedAvailableDriverKinds();
std::unique_ptr<Database> tryConnectExtendedDatabase(const ConnectionProfile &profile);

} // namespace quesail

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QString>
#include <optional>

namespace quesail::ui {

struct DriverErrorHint {
    quesail::DatabaseKind driver = quesail::DatabaseKind::Unknown;
    bool javaRuntime = false;
    QString buttonLabel;
    QString subtitle;
};

std::optional<DriverErrorHint> detectMissingDriverError(
    const QString &errorText,
    quesail::DatabaseKind contextDriver = quesail::DatabaseKind::Unknown);

} // namespace quesail::ui

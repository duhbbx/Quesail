// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/connection_uri_format.hpp"
#include "quesail/types.hpp"
#include <functional>

class QMenu;
class QObject;

namespace quesail::ui {

QMenu *appendConnectionCopyMenu(QMenu &menu,
                                const quesail::ConnectionProfile &profile,
                                const QString &storePath,
                                QObject *context,
                                std::function<void(const QString &)> notifyStatus,
                                const quesail::ConnectionCopyScope &scope = {},
                                std::function<bool()> confirmSecretCopy = {});

} // namespace quesail::ui

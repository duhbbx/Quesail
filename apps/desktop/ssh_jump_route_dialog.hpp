// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/connection_options.hpp"
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

class QWidget;

namespace quesail::ui {

QString formatSshInlineJumpLabel(const quesail::SshInlineJumpHop &hop);

bool editSshJumpRouteDialog(QWidget *parent,
                            const QMap<QString, QString> &savedSshChoices,
                            QStringList &jumpIds,
                            QVector<quesail::SshInlineJumpHop> &inlineJumps,
                            bool readOnly = false);

} // namespace quesail::ui

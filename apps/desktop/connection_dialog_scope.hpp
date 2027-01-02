// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QString>
#include <QVector>

class ConnectionDialog;
class QFormLayout;

struct ConnectionDialogScopeAccess {
    static void setProjects(ConnectionDialog &dialog,
                            const QVector<quesail::ConnectionProject> &projects,
                            const QString &defaultActiveProjectId = {});
    static void installScopeSelector(ConnectionDialog &dialog, QFormLayout *form);
    static void loadScopeFromProfile(ConnectionDialog &dialog, const quesail::ConnectionProfile &p);
    static void applyScopeToProfile(const ConnectionDialog &dialog, quesail::ConnectionProfile &p);
    static void refreshGroupChoices(ConnectionDialog &dialog, const QString &preferredGroupId = {});
};

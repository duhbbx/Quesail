// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "workspace_pane.hpp"

#include <QJsonObject>

/**
 * Lightweight placeholder tab used during cold-start session restoration for
 * inactive tabs. Preserves the original serialized session entry verbatim so
 * re-saving before the user clicks the tab never drops tabs or external drafts.
 */
class LazyWorkspacePane final : public WorkspacePane {
public:
    explicit LazyWorkspacePane(QJsonObject entry, QWidget *parent = nullptr)
        : WorkspacePane(parent), entry_(std::move(entry)) {
        setObjectName(QStringLiteral("lazyWorkspacePane"));
        profileId = entry_.value(QStringLiteral("profileId")).toString();
        database = entry_.value(QStringLiteral("database")).toString();
        const QString kindKey = entry_.value(QStringLiteral("kind")).toString(QStringLiteral("query"));
        if (kindKey == QLatin1String("preview"))
            kind = quesail::WorkspaceTabKind::Preview;
        else if (kindKey == QLatin1String("definition"))
            kind = quesail::WorkspaceTabKind::Definition;
        else
            kind = quesail::WorkspaceTabKind::Query;
    }

    QJsonObject sessionState() const override { return entry_; }
    const QJsonObject &sessionEntry() const { return entry_; }

    bool mayHaveUnsavedChanges() const {
        const QString kindKey = entry_.value(QStringLiteral("kind")).toString(QStringLiteral("query"));
        if (kindKey == QLatin1String("source") || kindKey == QLatin1String("packageSplit") ||
            kindKey == QLatin1String("createTable") || kindKey == QLatin1String("alterTable") ||
            kindKey == QLatin1String("erModel") || kindKey == QLatin1String("querySnippet")) {
            return true;
        }
        if (kindKey == QLatin1String("query")) {
            const QJsonObject fileObj = entry_.value(QStringLiteral("file")).toObject();
            if (fileObj.value(QStringLiteral("modified")).toBool())
                return true;
            if (entry_.value(QStringLiteral("externalSql")).toBool())
                return true;
            if (!entry_.value(QStringLiteral("sql")).toString().trimmed().isEmpty() &&
                fileObj.value(QStringLiteral("path")).toString().isEmpty()) {
                return true;
            }
        }
        return false;
    }

private:
    QJsonObject entry_;
};

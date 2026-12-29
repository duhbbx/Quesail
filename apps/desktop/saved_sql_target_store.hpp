// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <functional>
#include <optional>

class QObject;

struct SavedSqlTarget {
    QString profileId;
    QString database;
    QString schema;
};

void recordSavedSqlTarget(const QString &dataDirectory,
                          const QString &filePath,
                          const SavedSqlTarget &target);

std::optional<SavedSqlTarget> lookupSavedSqlTarget(const QString &dataDirectory,
                                                   const QString &filePath);

void registerQueryPaneSaveHooks(QObject *pane,
                                std::function<void(const QString &targetPath)> beforeSave,
                                std::function<void(const QString &savedPath)> afterSave);

void notifyQueryPaneBeforeSave(QObject *pane, const QString &targetPath);
void notifyQueryPaneAfterSave(QObject *pane, const QString &savedPath);

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/local_history_store.hpp"

#include <QVector>
#include <optional>

class QLabel;
class QPlainTextEdit;
class QTreeWidget;

namespace quesail::ui {

class Button;
class PushButton;
class TextInput;

class LocalHistoryDialog final : public Dialog {
    Q_OBJECT

public:
    LocalHistoryDialog(const QString &documentKey,
                       const QString &documentTitle,
                       const QString &currentContent,
                       quesail::LocalHistoryStore *store = nullptr,
                       QWidget *parent = nullptr);

    std::optional<QString> restoredContent() const { return restoredContent_; }
    int snapshotCount() const { return entries_.size(); }

private:
    void reloadEntries();
    void updateDiffPreview();
    void saveNamedCheckpoint();
    void deleteSelectedSnapshot();
    void applyThemeStyles();

    QString documentKey_;
    QString currentContent_;
    quesail::LocalHistoryStore *store_ = nullptr;
    QVector<quesail::LocalHistoryEntry> entries_;
    std::optional<QString> restoredContent_;

    TextInput *filterInput_ = nullptr;
    QTreeWidget *snapshotList_ = nullptr;
    Button *checkpointBtn_ = nullptr;
    Button *deleteBtn_ = nullptr;

    QLabel *addedBadge_ = nullptr;
    QLabel *removedBadge_ = nullptr;
    QLabel *truncatedLabel_ = nullptr;
    QPlainTextEdit *diffView_ = nullptr;
    Button *copyBtn_ = nullptr;
    PushButton *restoreBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui

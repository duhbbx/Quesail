// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QDialog>
#include <atomic>

namespace quesail::ui {
class CheckBox;
class PushButton;
class Select;
class TextInput;
}

class QLabel;
class QPlainTextEdit;
class QTabWidget;

class FirebirdToolsDialog final : public QDialog {
public:
    explicit FirebirdToolsDialog(quesail::ConnectionProfile profile, QWidget *parent = nullptr);
    ~FirebirdToolsDialog() override;

private:
    void buildUi();
    void setBusy(bool busy, const QString &statusText = {});
    void appendLog(const QString &text);
    void runTask(const QString &label, std::function<QString(const quesail::Cancellation &)> work);

    quesail::ConnectionProfile profile_;
    quesail::Cancellation cancel_;
    std::atomic<bool> running_{false};

    QTabWidget *tabs_ = nullptr;
    quesail::ui::TextInput *backupPath_ = nullptr;
    quesail::ui::TextInput *restoreSrc_ = nullptr;
    quesail::ui::TextInput *restoreDst_ = nullptr;
    quesail::ui::CheckBox *restoreReplace_ = nullptr;
    quesail::ui::Select *restorePageSize_ = nullptr;

    quesail::ui::CheckBox *validateReadOnly_ = nullptr;
    quesail::ui::TextInput *newDbPath_ = nullptr;
    quesail::ui::Select *newDbCharset_ = nullptr;
    quesail::ui::Select *newDbPageSize_ = nullptr;

    quesail::ui::TextInput *eventNames_ = nullptr;
    quesail::ui::Select *eventTimeout_ = nullptr;
    quesail::ui::Select *traceTimeout_ = nullptr;

    QPlainTextEdit *output_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::PushButton *cancelBtn_ = nullptr;
    quesail::ui::PushButton *closeBtn_ = nullptr;
};

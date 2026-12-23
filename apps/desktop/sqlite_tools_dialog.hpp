// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QDialog>
#include <atomic>
#include <functional>

namespace quesail::ui {
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;
}

class QLabel;
class QPlainTextEdit;
class QTabWidget;

class SqliteToolsDialog final : public QDialog {
public:
    explicit SqliteToolsDialog(quesail::ConnectionProfile profile, QWidget *parent = nullptr);
    ~SqliteToolsDialog() override;

private:
    void buildUi();
    void setBusy(bool busy, const QString &statusText = {});
    void appendLog(const QString &text);
    void runTask(const QString &label, std::function<QString(const quesail::Cancellation &)> work);
    void loadPragmas();

    quesail::ConnectionProfile profile_;
    quesail::Cancellation cancel_;
    std::atomic<bool> running_{false};

    QTabWidget *tabs_ = nullptr;
    quesail::ui::Select *journalMode_ = nullptr;
    quesail::ui::Select *syncMode_ = nullptr;
    quesail::ui::Select *tempStore_ = nullptr;
    quesail::ui::Select *autoVacuum_ = nullptr;
    quesail::ui::CheckBox *foreignKeys_ = nullptr;
    quesail::ui::NumberInput *busyTimeout_ = nullptr;
    quesail::ui::NumberInput *cacheSize_ = nullptr;
    quesail::ui::NumberInput *userVersion_ = nullptr;
    quesail::ui::NumberInput *applicationId_ = nullptr;

    quesail::ui::Select *walMode_ = nullptr;
    quesail::ui::TextInput *vacuumIntoPath_ = nullptr;
    quesail::ui::TextInput *fts5Table_ = nullptr;
    quesail::ui::TextInput *rekeyInput_ = nullptr;
    quesail::ui::TextInput *explainSql_ = nullptr;

    QPlainTextEdit *output_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::PushButton *cancelBtn_ = nullptr;
    quesail::ui::PushButton *closeBtn_ = nullptr;
};

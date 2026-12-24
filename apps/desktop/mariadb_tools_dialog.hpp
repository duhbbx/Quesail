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
class PushButton;
class Select;
class TextInput;
class NumberInput;
}

class QLabel;
class QPlainTextEdit;
class QTabWidget;

class MariaDbToolsDialog final : public QDialog {
public:
    explicit MariaDbToolsDialog(quesail::ConnectionProfile profile,
                                const QString &initialDatabase = {},
                                QWidget *parent = nullptr);
    ~MariaDbToolsDialog() override;

private:
    void buildUi();
    void setBusy(bool busy, const QString &statusText = {});
    void appendLog(const QString &text);
    void runTask(const QString &label, std::function<QString(const quesail::Cancellation &)> work);

    quesail::ConnectionProfile profile_;
    QString initialDatabase_;
    quesail::Cancellation cancel_;
    std::atomic<bool> running_{false};

    QTabWidget *tabs_ = nullptr;

    // Tab 1: Temporal tables & time-travel
    quesail::ui::TextInput *temporalSchema_ = nullptr;
    quesail::ui::TextInput *temporalTable_ = nullptr;
    quesail::ui::Select *timeTravelMode_ = nullptr;
    quesail::ui::TextInput *tsFrom_ = nullptr;
    quesail::ui::TextInput *tsTo_ = nullptr;

    // Tab 3: Engines, plugins & EITS
    quesail::ui::TextInput *maintSchema_ = nullptr;
    quesail::ui::TextInput *maintTable_ = nullptr;

    // Tab 5: Live explain / ANALYZE JSON
    quesail::ui::NumberInput *explainThreadId_ = nullptr;
    QPlainTextEdit *analyzeSql_ = nullptr;

    // Tab 6: Vector / Period / Storage / Special Engines & Flashback
    quesail::ui::TextInput *extTable_ = nullptr;
    quesail::ui::TextInput *extParam_ = nullptr;
    quesail::ui::NumberInput *vecDims_ = nullptr;
    quesail::ui::TextInput *flashbackLog_ = nullptr;
    quesail::ui::TextInput *flashbackOut_ = nullptr;

    // Tab 7: Oracle -> MariaDB migration assessment
    QPlainTextEdit *oracleSql_ = nullptr;

    // Tab 8: Physical hot backup (mariadb-backup), Galera & InnoDB deadlock
    quesail::ui::Select *backupMode_ = nullptr;
    quesail::ui::TextInput *backupTarget_ = nullptr;
    quesail::ui::TextInput *backupIncrBase_ = nullptr;
    quesail::ui::NumberInput *backupParallel_ = nullptr;
    quesail::ui::CheckBox *backupStream_ = nullptr;

    // Tab 9: RBAC roles & composite auth
    quesail::ui::TextInput *rbacRole_ = nullptr;
    quesail::ui::TextInput *rbacUser_ = nullptr;
    quesail::ui::TextInput *rbacHost_ = nullptr;
    quesail::ui::Select *rbacPluginPreset_ = nullptr;

    QPlainTextEdit *output_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::PushButton *cancelBtn_ = nullptr;
    quesail::ui::PushButton *closeBtn_ = nullptr;
};

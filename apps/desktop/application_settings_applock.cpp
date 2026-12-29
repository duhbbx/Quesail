// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings_applock.hpp"

#include "components.hpp"
#include "preferences_widgets.hpp"
#include "quesail/app_lock.hpp"
#include "quesail/credentials.hpp"
#include "quesail/i18n.hpp"
#include "system_auth.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>
#include <memory>

namespace {

bool promptVerifyCurrentPasscode(QWidget *parent,
                                 const quesail::AppLockPolicyConfig &cfg,
                                 const QString &title,
                                 const QString &prompt) {
    QDialog dlg(parent);
    dlg.setWindowTitle(title);
    dlg.setModal(true);
    dlg.setMinimumWidth(380);
    auto *layout = new QVBoxLayout(&dlg);
    layout->setContentsMargins(18, 16, 18, 16);
    layout->setSpacing(10);

    auto *desc = new QLabel(prompt, &dlg);
    desc->setWordWrap(true);
    layout->addWidget(desc);

    auto *input = new quesail::ui::TextInput(&dlg);
    input->setEchoMode(QLineEdit::Password);
    input->setPlaceholderText(quesail::trText(QStringLiteral("输入当前主密码")));
    layout->addWidget(input);

    auto *err = new QLabel(&dlg);
    err->setWordWrap(true);
    err->setVisible(false);
    quesail::ui::setStatusLabelTone(err, QStringLiteral("danger"));
    layout->addWidget(err);

    auto *btnRow = new QHBoxLayout;
    btnRow->addStretch(1);
    auto *cancelBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), &dlg);
    auto *okBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("确认")), &dlg);
    okBtn->setProperty("primary", true);
    okBtn->setDefault(true);
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(okBtn);
    layout->addLayout(btnRow);

    QObject::connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    QObject::connect(okBtn, &QPushButton::clicked, &dlg, [&] {
        if (quesail::verifyMasterPasscode(cfg, input->text())) {
            dlg.accept();
            return;
        }
        err->setText(quesail::trText(QStringLiteral("当前主密码不正确")));
        err->setVisible(true);
        input->selectAll();
        input->setFocus();
    });
    QObject::connect(input, &QLineEdit::returnPressed, okBtn, &QPushButton::click);
    return dlg.exec() == QDialog::Accepted;
}

bool promptSetOrChangePasscode(QWidget *parent,
                               const quesail::AppLockPolicyConfig &current,
                               bool requireCurrent,
                               quesail::AppLockPolicyConfig &outConfig) {
    QDialog dlg(parent);
    dlg.setWindowTitle(requireCurrent ? quesail::trText(QStringLiteral("修改主密码"))
                                      : quesail::trText(QStringLiteral("设置主密码")));
    dlg.setModal(true);
    dlg.setMinimumWidth(420);
    auto *layout = new QVBoxLayout(&dlg);
    layout->setContentsMargins(18, 16, 18, 16);
    layout->setSpacing(10);

    auto *hint = new QLabel(
        quesail::trText(QStringLiteral("主密码用于锁定与解锁 Quesail 全部窗口，采用 PBKDF2-HMAC-SHA256（600,000 轮）加盐哈希保存。请牢记密码。")),
        &dlg);
    hint->setWordWrap(true);
    layout->addWidget(hint);

    quesail::ui::TextInput *oldInput = nullptr;
    if (requireCurrent) {
        oldInput = new quesail::ui::TextInput(&dlg);
        oldInput->setEchoMode(QLineEdit::Password);
        oldInput->setPlaceholderText(quesail::trText(QStringLiteral("当前主密码")));
        layout->addWidget(oldInput);
    }

    auto *newInput = new quesail::ui::TextInput(&dlg);
    newInput->setEchoMode(QLineEdit::Password);
    newInput->setPlaceholderText(quesail::trText(QStringLiteral("新主密码（至少 4 个字符）")));
    layout->addWidget(newInput);

    auto *confirmInput = new quesail::ui::TextInput(&dlg);
    confirmInput->setEchoMode(QLineEdit::Password);
    confirmInput->setPlaceholderText(quesail::trText(QStringLiteral("再次输入新主密码")));
    layout->addWidget(confirmInput);

    auto *err = new QLabel(&dlg);
    err->setWordWrap(true);
    err->setVisible(false);
    quesail::ui::setStatusLabelTone(err, QStringLiteral("danger"));
    layout->addWidget(err);

    auto *btnRow = new QHBoxLayout;
    btnRow->addStretch(1);
    auto *cancelBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), &dlg);
    auto *saveBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("保存密码")), &dlg);
    saveBtn->setProperty("primary", true);
    saveBtn->setDefault(true);
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(saveBtn);
    layout->addLayout(btnRow);

    QObject::connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    QObject::connect(saveBtn, &QPushButton::clicked, &dlg, [&] {
        const bool oldOk = !requireCurrent ||
                           (oldInput && quesail::verifyMasterPasscode(current, oldInput->text()));
        QString reason;
        if (!quesail::verifyMasterPasswordRotation(oldOk, newInput->text(), confirmInput->text(), &reason)) {
            err->setText(reason.isEmpty() ? quesail::trText(QStringLiteral("主密码校验未通过")) : reason);
            err->setVisible(true);
            return;
        }
        if (newInput->text().trimmed().size() < 4) {
            err->setText(quesail::trText(QStringLiteral("新主密码长度至少需要 4 个字符")));
            err->setVisible(true);
            newInput->setFocus();
            return;
        }
        quesail::AppLockPolicyConfig next = current;
        next.enabled = true;
        outConfig = quesail::configureMasterPasscode(newInput->text(), next);
        dlg.accept();
    });
    return dlg.exec() == QDialog::Accepted;
}

} // namespace

AppLockSettingsSectionHandle buildAppLockSettingsSection(
    quesail::ui::PreferenceForm *safety,
    QDialog *dialog,
    const ApplicationSettings &settings,
    std::function<void()> onLockNowRequested) {
    safety->section(quesail::trText(QStringLiteral("应用锁定与主密码保护")));

    auto state = std::make_shared<quesail::AppLockPolicyConfig>(toAppLockPolicyConfig(settings));
    const quesail::ui::SystemAuthCapabilities sysCaps = quesail::ui::querySystemAuthCapabilities();

    const auto makeSwitch = [&](const QString &text, const char *name, bool checked) {
        auto *box = new quesail::ui::PreferenceSwitch(text);
        box->setObjectName(QLatin1String(name));
        box->setChecked(checked);
        safety->addRow(box);
        return box;
    };

    auto *statusLabel = new QLabel(dialog);
    statusLabel->setWordWrap(true);
    safety->addNote(statusLabel);

    auto *enableBox = makeSwitch(quesail::trText(QStringLiteral("启用主密码保护")),
                                 "settingsAppLockEnabled", state->enabled);

    auto *actionRow = new QWidget(dialog);
    auto *actionLayout = new QHBoxLayout(actionRow);
    actionLayout->setContentsMargins(0, 0, 0, 0);
    actionLayout->setSpacing(8);
    auto *changeBtn = new quesail::ui::PushButton(
        state->passcodeHashHex.isEmpty() ? quesail::trText(QStringLiteral("设置主密码"))
                                         : quesail::trText(QStringLiteral("修改主密码")),
        actionRow);
    changeBtn->setObjectName(QStringLiteral("settingsAppLockChangePassword"));
    auto *lockNowBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("立即锁定")), actionRow);
    lockNowBtn->setObjectName(QStringLiteral("settingsAppLockNow"));
    actionLayout->addWidget(changeBtn);
    actionLayout->addWidget(lockNowBtn);
    actionLayout->addStretch(1);
    safety->addRow(quesail::trText(QStringLiteral("主密码管理")), actionRow,
                   quesail::trText(QStringLiteral("修改或关闭主密码保护前均需验证当前主密码。")));

    auto *biometricBox = makeSwitch(quesail::trText(QStringLiteral("允许使用系统认证解锁")),
                                    "settingsAppLockBiometricEnabled", state->biometricEnabled);
    auto *biometricNote = new QLabel(
        sysCaps.available
            ? quesail::trText(QStringLiteral("当前平台支持：%1（仍可随时输入主密码解锁）。")).arg(sysCaps.label)
            : quesail::trText(QStringLiteral("当前平台未提供系统快捷认证，将使用主密码解锁。")),
        dialog);
    biometricNote->setWordWrap(true);
    safety->addNote(biometricNote);

    auto *idleSpin = new quesail::ui::NumberInput;
    idleSpin->setObjectName(QStringLiteral("settingsAppLockIdleMinutes"));
    idleSpin->setRange(1, 1440);
    idleSpin->setValue(qBound(1, state->idleMinutes, 1440));
    idleSpin->setSuffix(quesail::trText(QStringLiteral(" 分钟")));
    safety->addRow(quesail::trText(QStringLiteral("空闲自动锁定")), idleSpin,
                   quesail::trText(QStringLiteral("超过指定分钟无键鼠操作后自动锁定全部窗口。")));

    auto *screenLockBox = makeSwitch(quesail::trText(QStringLiteral("系统锁屏时自动锁定")),
                                     "settingsAppLockOnScreenLock", state->lockOnScreenLock);
    auto *sleepBox = makeSwitch(quesail::trText(QStringLiteral("系统休眠或合盖时自动锁定")),
                                "settingsAppLockOnSystemSleep", state->lockOnSystemSleep);
    auto *coldStartBox = makeSwitch(quesail::trText(QStringLiteral("冷启动时要求解锁")),
                                    "settingsAppLockOnColdStart", state->lockOnColdStart);
    auto *pauseMcpBox = makeSwitch(quesail::trText(QStringLiteral("锁定时暂停 MCP 与 AI 助手访问")),
                                   "settingsAppLockPauseMcp", state->pauseMcp);

    const auto refreshUi = [=] {
        const bool hasHash = !state->passcodeHashHex.isEmpty();
        const bool enabled = enableBox->isChecked() && hasHash;
        changeBtn->setText(hasHash ? quesail::trText(QStringLiteral("修改主密码"))
                                   : quesail::trText(QStringLiteral("设置主密码")));
        lockNowBtn->setEnabled(enabled && bool(onLockNowRequested));
        biometricBox->setEnabled(enabled && sysCaps.available);
        idleSpin->setEnabled(enabled);
        screenLockBox->setEnabled(enabled);
        sleepBox->setEnabled(enabled);
        coldStartBox->setEnabled(enabled);
        pauseMcpBox->setEnabled(enabled);
        if (enabled) {
            statusLabel->setText(quesail::trText(QStringLiteral("状态：主密码保护已启用（保存设置后生效）。")));
            quesail::ui::setStatusLabelTone(statusLabel, QStringLiteral("success"));
        } else {
            statusLabel->setText(quesail::trText(QStringLiteral("状态：未启用主密码保护。开启后离开座位可一键锁定全部窗口并暂停 MCP 访问。")));
            quesail::ui::setStatusLabelTone(statusLabel, {});
        }
    };

    QObject::connect(enableBox, &QCheckBox::toggled, dialog, [=](bool checked) {
        if (checked) {
            if (state->passcodeHashHex.isEmpty()) {
                quesail::AppLockPolicyConfig updated;
                if (!promptSetOrChangePasscode(dialog, *state, false, updated)) {
                    const QSignalBlocker block(enableBox);
                    enableBox->setChecked(false);
                    refreshUi();
                    return;
                }
                *state = updated;
            } else {
                state->enabled = true;
            }
        } else {
            if (state->enabled && !state->passcodeHashHex.isEmpty()) {
                if (!promptVerifyCurrentPasscode(
                        dialog, *state,
                        quesail::trText(QStringLiteral("关闭主密码保护")),
                        quesail::trText(QStringLiteral("关闭主密码保护前，请输入当前主密码进行验证。")))) {
                    const QSignalBlocker block(enableBox);
                    enableBox->setChecked(true);
                    refreshUi();
                    return;
                }
            }
            state->enabled = false;
            state->lockOnColdStart = false;
            state->passcodeSaltHex.clear();
            state->passcodeHashHex.clear();
            const QSignalBlocker block(coldStartBox);
            coldStartBox->setChecked(false);
        }
        refreshUi();
    });

    QObject::connect(changeBtn, &QPushButton::clicked, dialog, [=] {
        const bool hasHash = !state->passcodeHashHex.isEmpty();
        quesail::AppLockPolicyConfig updated;
        if (promptSetOrChangePasscode(dialog, *state, hasHash, updated)) {
            *state = updated;
            const QSignalBlocker block(enableBox);
            enableBox->setChecked(true);
            refreshUi();
        }
    });

    QObject::connect(lockNowBtn, &QPushButton::clicked, dialog, [=] {
        if (onLockNowRequested)
            onLockNowRequested();
    });

    refreshUi();

    AppLockSettingsSectionHandle handle;
    handle.load = [=](const ApplicationSettings &next) {
        *state = toAppLockPolicyConfig(next);
        const QSignalBlocker b1(enableBox);
        const QSignalBlocker b2(biometricBox);
        const QSignalBlocker b3(idleSpin);
        const QSignalBlocker b4(screenLockBox);
        const QSignalBlocker b5(sleepBox);
        const QSignalBlocker b6(coldStartBox);
        const QSignalBlocker b7(pauseMcpBox);
        enableBox->setChecked(state->enabled && !state->passcodeHashHex.isEmpty());
        biometricBox->setChecked(state->biometricEnabled);
        idleSpin->setValue(qBound(1, state->idleMinutes, 1440));
        screenLockBox->setChecked(state->lockOnScreenLock);
        sleepBox->setChecked(state->lockOnSystemSleep);
        coldStartBox->setChecked(state->lockOnColdStart);
        pauseMcpBox->setChecked(state->pauseMcp);
        refreshUi();
    };
    handle.commit = [=](ApplicationSettings &target) {
        state->enabled = enableBox->isChecked() && !state->passcodeHashHex.isEmpty();
        state->biometricEnabled = biometricBox->isChecked();
        state->idleMinutes = qBound(1, idleSpin->value(), 1440);
        state->lockOnScreenLock = screenLockBox->isChecked();
        state->lockOnSystemSleep = sleepBox->isChecked();
        state->lockOnColdStart = state->enabled && coldStartBox->isChecked();
        state->pauseMcp = pauseMcpBox->isChecked();
        applyAppLockPolicyConfig(target, *state);
    };
    return handle;
}

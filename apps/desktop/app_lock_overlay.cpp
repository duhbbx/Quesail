// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "app_lock_overlay.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace quesail::ui {

AppLockOverlay::AppLockOverlay(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("appLockOverlay"));
    setAutoFillBackground(true);
    buildUi();
    applyThemeColors();
    bindThemeRefresh(this, [this] { applyThemeColors(); });
}

void AppLockOverlay::buildUi() {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(32, 32, 32, 32);
    outer->addStretch(1);

    auto *centerRow = new QHBoxLayout;
    centerRow->addStretch(1);

    card_ = new QFrame(this);
    card_->setObjectName(QStringLiteral("appLockCard"));
    card_->setFixedWidth(420);
    auto *cardLayout = new QVBoxLayout(card_);
    cardLayout->setContentsMargins(32, 28, 32, 24);
    cardLayout->setSpacing(12);

    iconLabel_ = new QLabel(card_);
    iconLabel_->setAlignment(Qt::AlignCenter);
    cardLayout->addWidget(iconLabel_);

    titleLabel_ = new QLabel(quesail::trText(QStringLiteral("Quesail 已锁定")), card_);
    titleLabel_->setObjectName(QStringLiteral("appLockTitle"));
    titleLabel_->setAlignment(Qt::AlignCenter);
    titleLabel_->setFont(adjustedFont(titleLabel_->font(), 6, QFont::DemiBold));
    cardLayout->addWidget(titleLabel_);

    reasonLabel_ = new QLabel(quesail::trText(QStringLiteral("请输入主密码解锁工作区")), card_);
    reasonLabel_->setObjectName(QStringLiteral("appLockReason"));
    reasonLabel_->setAlignment(Qt::AlignCenter);
    reasonLabel_->setWordWrap(true);
    cardLayout->addWidget(reasonLabel_);

    mcpBadge_ = new QLabel(quesail::trText(QStringLiteral("MCP 与 AI 助手访问已暂停")), card_);
    mcpBadge_->setObjectName(QStringLiteral("appLockMcpBadge"));
    mcpBadge_->setAlignment(Qt::AlignCenter);
    mcpBadge_->setVisible(false);
    cardLayout->addWidget(mcpBadge_);

    cardLayout->addSpacing(6);

    passwordInput_ = new TextInput(card_);
    passwordInput_->setObjectName(QStringLiteral("appLockPasswordInput"));
    passwordInput_->setEchoMode(QLineEdit::Password);
    passwordInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入主密码")));
    passwordInput_->setMinimumHeight(34);
    cardLayout->addWidget(passwordInput_);

    unlockBtn_ = new PushButton(quesail::trText(QStringLiteral("解锁")), card_);
    unlockBtn_->setObjectName(QStringLiteral("appLockUnlockButton"));
    unlockBtn_->setProperty("primary", true);
    unlockBtn_->setMinimumHeight(34);
    cardLayout->addWidget(unlockBtn_);

    systemAuthBtn_ = new PushButton(quesail::trText(QStringLiteral("使用系统认证解锁")), card_);
    systemAuthBtn_->setObjectName(QStringLiteral("appLockSystemAuthButton"));
    systemAuthBtn_->setMinimumHeight(34);
    systemAuthBtn_->setVisible(false);
    cardLayout->addWidget(systemAuthBtn_);

    errorLabel_ = new QLabel(card_);
    errorLabel_->setObjectName(QStringLiteral("appLockErrorLabel"));
    errorLabel_->setAlignment(Qt::AlignCenter);
    errorLabel_->setWordWrap(true);
    errorLabel_->setVisible(false);
    cardLayout->addWidget(errorLabel_);

    forgotBtn_ = new PushButton(quesail::trText(QStringLiteral("忘记主密码")), card_);
    forgotBtn_->setObjectName(QStringLiteral("appLockForgotButton"));
    forgotBtn_->setFlat(true);
    cardLayout->addWidget(forgotBtn_, 0, Qt::AlignCenter);

    centerRow->addWidget(card_);
    centerRow->addStretch(1);
    outer->addLayout(centerRow);
    outer->addStretch(1);

    auto submitPassword = [this] {
        if (cooldownSeconds_ > 0)
            return;
        const QString value = passwordInput_->text();
        if (value.isEmpty()) {
            setErrorText(quesail::trText(QStringLiteral("请输入主密码")));
            passwordInput_->setFocus();
            return;
        }
        emit unlockRequested(value);
    };
    connect(unlockBtn_, &QPushButton::clicked, this, submitPassword);
    connect(passwordInput_, &QLineEdit::returnPressed, this, submitPassword);
    connect(systemAuthBtn_, &QPushButton::clicked, this, &AppLockOverlay::systemAuthRequested);
    connect(forgotBtn_, &QPushButton::clicked, this, &AppLockOverlay::forgotPasswordRequested);
}

void AppLockOverlay::applyThemeColors() {
    const auto &c = quesail::activeThemeSpec().colors;
    QPalette pal = palette();
    pal.setColor(QPalette::Window, QColor(c.bgCanvas));
    setPalette(pal);

    if (card_) {
        QPalette cardPal = card_->palette();
        cardPal.setColor(QPalette::Window, QColor(c.bgSurface));
        cardPal.setColor(QPalette::Base, QColor(c.bgSurface));
        card_->setAutoFillBackground(true);
        card_->setPalette(cardPal);
        card_->setFrameShape(QFrame::StyledPanel);
    }
    if (iconLabel_) {
        iconLabel_->setPixmap(
            quickActionIcon(QuickActionIcon::Protection, false, QColor(c.accent)).pixmap(QSize(44, 44)));
    }
    if (titleLabel_) {
        QPalette tp = titleLabel_->palette();
        tp.setColor(QPalette::WindowText, QColor(c.textPrimary));
        titleLabel_->setPalette(tp);
    }
    if (reasonLabel_) {
        QPalette rp = reasonLabel_->palette();
        rp.setColor(QPalette::WindowText, QColor(c.textSecondary));
        reasonLabel_->setPalette(rp);
    }
    if (mcpBadge_)
        setStatusLabelTone(mcpBadge_, QStringLiteral("warning"));
    if (errorLabel_)
        setStatusLabelTone(errorLabel_, QStringLiteral("danger"));
    if (forgotBtn_) {
        QPalette fp = forgotBtn_->palette();
        fp.setColor(QPalette::ButtonText, QColor(c.textSecondary));
        forgotBtn_->setPalette(fp);
    }
}

void AppLockOverlay::setLockContext(const QString &reasonText,
                                    bool pauseMcp,
                                    bool showSystemAuth,
                                    const QString &systemAuthLabel) {
    if (reasonLabel_) {
        reasonLabel_->setText(reasonText.isEmpty()
                                  ? quesail::trText(QStringLiteral("请输入主密码解锁工作区"))
                                  : reasonText);
    }
    if (mcpBadge_)
        mcpBadge_->setVisible(pauseMcp);
    if (systemAuthBtn_) {
        systemAuthBtn_->setVisible(showSystemAuth);
        if (!systemAuthLabel.isEmpty()) {
            systemAuthBtn_->setText(
                quesail::trText(QStringLiteral("使用 %1 解锁")).arg(systemAuthLabel));
        } else {
            systemAuthBtn_->setText(quesail::trText(QStringLiteral("使用系统认证解锁")));
        }
    }
}

void AppLockOverlay::setErrorText(const QString &text) {
    if (!errorLabel_)
        return;
    errorLabel_->setText(text);
    errorLabel_->setVisible(!text.trimmed().isEmpty());
}

void AppLockOverlay::setCooldownSeconds(int seconds) {
    cooldownSeconds_ = qMax(0, seconds);
    const bool cooling = cooldownSeconds_ > 0;
    if (passwordInput_)
        passwordInput_->setEnabled(!cooling);
    if (unlockBtn_)
        unlockBtn_->setEnabled(!cooling);
    if (cooling) {
        setErrorText(
            quesail::trText(QStringLiteral("错误次数过多，请在 %1 秒后重试")).arg(cooldownSeconds_));
    }
}

void AppLockOverlay::clearAndFocus() {
    if (passwordInput_) {
        passwordInput_->clear();
        if (cooldownSeconds_ <= 0)
            passwordInput_->setFocus(Qt::OtherFocusReason);
    }
    if (cooldownSeconds_ <= 0)
        setErrorText({});
}

void AppLockOverlay::setSystemAuthBusy(bool busy) {
    if (systemAuthBtn_)
        systemAuthBtn_->setEnabled(!busy);
}

void AppLockOverlay::refreshTheme() {
    applyThemeColors();
}

} // namespace quesail::ui

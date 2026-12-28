// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_form.hpp"
#include "expired_password_dialog.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QAction>
#include <QEvent>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QMetaObject>
#include <QPointer>
#include <QThreadPool>
#include <QVBoxLayout>

namespace quesail::ui {

ExpiredPasswordDialog::ExpiredPasswordDialog(const ConnectionProfile &profile,
                                             const QString &initialOldPassword,
                                             const QString &serverError,
                                             QWidget *parent,
                                             Executor executor)
    : Dialog(parent),
      profile_(profile),
      executor_(std::move(executor)) {
    if (!executor_) {
        executor_ = [](const ConnectionProfile &p,
                       const QString &oldPwd,
                       const QString &newPwd,
                       const Cancellation &cancel) {
            return changeExpiredDatabasePassword(p, oldPwd, newPwd, cancel);
        };
    }
    setObjectName(QStringLiteral("expiredPasswordDialog"));
    setWindowTitle(trText(QStringLiteral("修改过期密码")));
    setMinimumWidth(460);
    buildUi(initialOldPassword, serverError);
    applyThemeColors();
    bindThemeRefresh(this, [this] { applyThemeColors(); });
}

ExpiredPasswordDialog::~ExpiredPasswordDialog() {
    if (cancelToken_)
        cancelToken_->store(true);
}

void ExpiredPasswordDialog::buildUi(const QString &initialOldPassword,
                                    const QString &serverError) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(12);

    // Header: icon + connection name + env badge + subtitle
    auto *header = new QHBoxLayout;
    header->setSpacing(12);
    auto *iconLbl = new QLabel(this);
    iconLbl->setFixedSize(32, 32);
    iconLbl->setPixmap(connectionListIcon(profile_.driver).pixmap(32, 32));
    header->addWidget(iconLbl, 0, Qt::AlignTop);

    auto *titleCol = new QVBoxLayout;
    titleCol->setSpacing(3);
    auto *titleRow = new QHBoxLayout;
    titleRow->setSpacing(8);
    auto *titleLbl = new QLabel(profile_.name, this);
    titleLbl->setProperty("i18nSkip", true);
    applyRelativeFont(titleLbl, 1, true);
    titleRow->addWidget(titleLbl);
    if (profile_.environment != ConnectionEnvironment::Unspecified) {
        envBadge_ = new QLabel(trText(connectionEnvironmentLabel(profile_.environment)), this);
        envBadge_->setObjectName(QStringLiteral("expiredPasswordEnvBadge"));
        applyRelativeFont(envBadge_, -1, true);
        titleRow->addWidget(envBadge_);
    }
    titleRow->addStretch();
    titleCol->addLayout(titleRow);

    const QString hostText = profile_.host.trimmed().isEmpty()
        ? QStringLiteral("-")
        : (profile_.port > 0
               ? QStringLiteral("%1:%2").arg(profile_.host.trimmed()).arg(profile_.port)
               : profile_.host.trimmed());
    const QString sub = QStringLiteral("%1 · %2 · %3")
                            .arg(databaseKindName(profile_.driver),
                                 hostText,
                                 profile_.user.trimmed().isEmpty() ? QStringLiteral("-") : profile_.user.trimmed());
    auto *subLbl = new QLabel(sub, this);
    subLbl->setProperty("i18nSkip", true);
    applyRelativeFont(subLbl, -1, false);
    titleCol->addWidget(subLbl);
    header->addLayout(titleCol, 1);
    root->addLayout(header);

    // Info banner
    infoBanner_ = new QFrame(this);
    infoBanner_->setObjectName(QStringLiteral("expiredPasswordBanner"));
    auto *bannerLayout = new QVBoxLayout(infoBanner_);
    bannerLayout->setContentsMargins(12, 9, 12, 9);
    bannerLayout->setSpacing(2);
    infoLabel_ = new QLabel(
        trText(QStringLiteral("数据库提示当前账号密码已过期。请设置新密码，修改成功后将自动重新连接。")),
        infoBanner_);
    infoLabel_->setWordWrap(true);
    if (!serverError.trimmed().isEmpty())
        infoBanner_->setToolTip(serverError.trimmed());
    applyRelativeFont(infoLabel_, -1, false);
    bannerLayout->addWidget(infoLabel_);
    root->addWidget(infoBanner_);

    // Password form
    auto *form = new QFormLayout;
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(10);

    currentPasswordInput_ = new connectionForm::PasswordInput(this);
    currentPasswordInput_->setObjectName(QStringLiteral("expiredCurrentPassword"));
    currentPasswordInput_->setPlaceholderText(trText(QStringLiteral("请输入当前密码")));
    currentPasswordInput_->setText(initialOldPassword);
    form->addRow(trText(QStringLiteral("当前密码")), currentPasswordInput_);

    newPasswordInput_ = new connectionForm::PasswordInput(this);
    newPasswordInput_->setObjectName(QStringLiteral("expiredNewPassword"));
    newPasswordInput_->setPlaceholderText(trText(QStringLiteral("请输入新密码")));
    form->addRow(trText(QStringLiteral("新密码")), newPasswordInput_);

    confirmPasswordInput_ = new connectionForm::PasswordInput(this);
    confirmPasswordInput_->setObjectName(QStringLiteral("expiredConfirmPassword"));
    confirmPasswordInput_->setPlaceholderText(trText(QStringLiteral("请再次输入新密码")));
    form->addRow(trText(QStringLiteral("确认新密码")), confirmPasswordInput_);
    root->addLayout(form);

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(QStringLiteral("expiredPasswordStatus"));
    statusLabel_->setWordWrap(true);
    statusLabel_->setMinimumHeight(20);
    applyRelativeFont(statusLabel_, -1, false);
    root->addWidget(statusLabel_);

    auto *footer = new QHBoxLayout;
    footer->addStretch();
    cancelButton_ = new PushButton(trText(QStringLiteral("取消")), this);
    cancelButton_->setObjectName(QStringLiteral("expiredPasswordCancel"));
    connect(cancelButton_, &QPushButton::clicked, this, &QDialog::reject);

    submitButton_ = new PushButton(trText(QStringLiteral("修改密码")), this);
    submitButton_->setObjectName(QStringLiteral("expiredPasswordSubmit"));
    submitButton_->setProperty("primary", true);
    submitButton_->setDefault(true);
    connect(submitButton_, &QPushButton::clicked, this, &ExpiredPasswordDialog::onSubmitClicked);

    footer->addWidget(cancelButton_);
    footer->addWidget(submitButton_);
    root->addLayout(footer);

    if (initialOldPassword.isEmpty())
        currentPasswordInput_->setFocus();
    else
        newPasswordInput_->setFocus();
}

void ExpiredPasswordDialog::applyThemeColors() {
    const auto spec = activeThemeSpec();
    const auto &c = spec.colors;
    styleCardPanel(infoBanner_, currentThemeMode());
    if (infoLabel_) {
        QPalette pal = infoLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        infoLabel_->setPalette(pal);
    }
    if (envBadge_) {
        QString bg = c.badgeDevBg;
        QString fg = c.badgeDevFg;
        switch (profile_.environment) {
        case ConnectionEnvironment::Production: bg = c.badgeProdBg; fg = c.badgeProdFg; break;
        case ConnectionEnvironment::Staging: bg = c.badgeStagingBg; fg = c.badgeStagingFg; break;
        case ConnectionEnvironment::Testing: bg = c.badgeTestBg; fg = c.badgeTestFg; break;
        default: break;
        }
        envBadge_->setStyleSheet(
            QStringLiteral("background:%1; color:%2; border-radius:4px; padding:2px 6px;").arg(bg, fg));
    }
    if (statusLabel_) {
        QColor color(c.textMuted);
        if (statusColorKey_ == QLatin1String("danger"))
            color = QColor(c.danger);
        else if (statusColorKey_ == QLatin1String("success"))
            color = QColor(c.success);
        QPalette pal = statusLabel_->palette();
        pal.setColor(QPalette::WindowText, color);
        statusLabel_->setPalette(pal);
    }
}

void ExpiredPasswordDialog::setWorking(bool working) {
    working_ = working;
    if (currentPasswordInput_) currentPasswordInput_->setEnabled(!working);
    if (newPasswordInput_) newPasswordInput_->setEnabled(!working);
    if (confirmPasswordInput_) confirmPasswordInput_->setEnabled(!working);
    if (submitButton_) submitButton_->setEnabled(!working);
}

void ExpiredPasswordDialog::setStatus(const QString &text, const QString &colorKey) {
    statusColorKey_ = colorKey;
    if (statusLabel_)
        statusLabel_->setText(text);
    applyThemeColors();
}

void ExpiredPasswordDialog::onSubmitClicked() {
    if (working_)
        return;
    const QString oldPwd = currentPasswordInput_->text();
    const QString newPwd = newPasswordInput_->text();
    const QString confirmPwd = confirmPasswordInput_->text();

    QString valError;
    if (!validateExpiredPasswordInputs(oldPwd, newPwd, confirmPwd, &valError)) {
        setStatus(valError, QStringLiteral("danger"));
        return;
    }

    if (cancelToken_)
        cancelToken_->store(true);
    cancelToken_ = std::make_shared<std::atomic_bool>(false);
    const auto token = cancelToken_;
    const ConnectionProfile profCopy = profile_;
    const Executor execFn = executor_;

    setWorking(true);
    setStatus(trText(QStringLiteral("正在向数据库提交新密码")), QStringLiteral("muted"));

    QPointer<ExpiredPasswordDialog> guard(this);
    QThreadPool::globalInstance()->start([guard, execFn, profCopy, oldPwd, newPwd, token] {
        const auto res = execFn(profCopy, oldPwd, newPwd, token);
        if (token->load() || !guard)
            return;
        QMetaObject::invokeMethod(guard, [guard, res, newPwd] {
            if (!guard)
                return;
            guard->setWorking(false);
            if (res.cancelled) {
                guard->setStatus(trText(QStringLiteral("已取消修改密码。")), QStringLiteral("muted"));
                return;
            }
            if (!res.succeeded) {
                const QString msg = res.error.trimmed().isEmpty()
                    ? trText(QStringLiteral("修改密码失败，请检查当前密码或新密码策略。"))
                    : res.error.trimmed();
                guard->setStatus(msg, QStringLiteral("danger"));
                return;
            }
            guard->updatedPassword_ = newPwd;
            guard->setStatus(trText(QStringLiteral("密码已修改。")), QStringLiteral("success"));
            guard->accept();
        }, Qt::QueuedConnection);
    });
}

void ExpiredPasswordDialog::changeEvent(QEvent *event) {
    Dialog::changeEvent(event);
    if (event && event->type() == QEvent::PaletteChange)
        applyThemeColors();
}

ExpiredPasswordFlow runExpiredPasswordFlow(const ConnectionProfile &profile,
                                           const QString &serverError,
                                           QWidget *parent,
                                           QString *newPasswordOut,
                                           QString *reasonOut) {
    const auto support = detectExpiredPasswordSupport(profile, serverError);
    if (support.supported) {
        ExpiredPasswordDialog dlg(profile, profile.password, serverError, parent);
        if (dlg.exec() == QDialog::Accepted) {
            if (newPasswordOut)
                *newPasswordOut = dlg.updatedPassword();
            return ExpiredPasswordFlow::RetestWithNewPassword;
        }
        return ExpiredPasswordFlow::Cancelled;
    }
    if (!support.reason.isEmpty()) {
        if (reasonOut)
            *reasonOut = support.reason;
        return ExpiredPasswordFlow::ShowReason;
    }
    return ExpiredPasswordFlow::NotApplicable;
}

} // namespace quesail::ui

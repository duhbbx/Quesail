// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "rename_connection_dialog.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QShowEvent>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

namespace {

QString connectionEndpointSummary(const quesail::ConnectionProfile &profile) {
    const QString kindName = quesail::databaseKindName(profile.driver);
    if (quesail::isFileDatabase(profile.driver)) {
        const QString file = QFileInfo(profile.database).fileName();
        return file.isEmpty() ? kindName : (kindName + QStringLiteral(" · ") + file);
    }
    QString hostPart = profile.host.trimmed();
    if (!hostPart.isEmpty() && profile.port > 0)
        hostPart += QLatin1Char(':') + QString::number(profile.port);
    if (!hostPart.isEmpty())
        return kindName + QStringLiteral(" · ") + hostPart;
    if (!profile.database.trimmed().isEmpty())
        return kindName + QStringLiteral(" · ") + profile.database.trimmed();
    return kindName;
}

} // namespace

RenameConnectionDialog::RenameConnectionDialog(const quesail::ConnectionProfile &profile,
                                               const QStringList &otherConnectionNames,
                                               QWidget *parent)
    : quesail::ui::Dialog(parent),
      originalName_(profile.name.trimmed()),
      otherNames_(otherConnectionNames) {
    setObjectName(QStringLiteral("renameConnectionDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("重命名连接")));
    setMinimumWidth(420);
    setModal(true);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 16);
    root->setSpacing(14);

    // Header row: database icon badge + title + endpoint subtitle
    auto *header = new QHBoxLayout;
    header->setSpacing(12);

    auto *badge = new QFrame(this);
    badge->setObjectName(QStringLiteral("renameConnectionBadge"));
    badge->setFixedSize(38, 38);
    auto *badgeLayout = new QHBoxLayout(badge);
    badgeLayout->setContentsMargins(0, 0, 0, 0);
    auto *iconLabel = new QLabel(badge);
    iconLabel->setAlignment(Qt::AlignCenter);
    iconLabel->setPixmap(quesail::ui::databaseIcon(profile.driver).pixmap(22, 22));
    badgeLayout->addWidget(iconLabel);
    header->addWidget(badge, 0, Qt::AlignVCenter);

    auto *titleCol = new QVBoxLayout;
    titleCol->setContentsMargins(0, 0, 0, 0);
    titleCol->setSpacing(2);
    auto *titleLabel = new QLabel(quesail::trText(QStringLiteral("重命名连接")), this);
    titleLabel->setObjectName(QStringLiteral("renameConnectionTitle"));
    QFont titleFont = quesail::ui::adjustedFont(font(), 2, 13.0);
    titleFont.setBold(true);
    titleLabel->setFont(titleFont);
    titleCol->addWidget(titleLabel);

    auto *subtitleLabel = new QLabel(connectionEndpointSummary(profile), this);
    subtitleLabel->setObjectName(QStringLiteral("renameConnectionSubtitle"));
    subtitleLabel->setProperty("i18nSkip", true);
    subtitleLabel->setTextFormat(Qt::PlainText);
    subtitleLabel->setFont(quesail::ui::adjustedFont(font(), -1, 10.0));
    titleCol->addWidget(subtitleLabel);
    header->addLayout(titleCol, 1);
    root->addLayout(header);

    // Input section
    auto *fieldCol = new QVBoxLayout;
    fieldCol->setContentsMargins(0, 0, 0, 0);
    fieldCol->setSpacing(6);

    auto *fieldLabel = new QLabel(quesail::trText(QStringLiteral("连接名称")), this);
    fieldLabel->setObjectName(QStringLiteral("renameConnectionLabel"));
    QFont labelFont = fieldLabel->font();
    labelFont.setBold(true);
    fieldLabel->setFont(labelFont);
    fieldCol->addWidget(fieldLabel);

    input_ = new quesail::ui::TextInput(this);
    input_->setObjectName(QStringLiteral("renameConnectionInput"));
    input_->setText(profile.name);
    input_->setPlaceholderText(quesail::trText(QStringLiteral("输入新的连接名称")));
    input_->setClearButtonEnabled(true);
    input_->setMaxLength(128);
    input_->setMinimumHeight(34);
    fieldCol->addWidget(input_);

    errorLabel_ = new QLabel(this);
    errorLabel_->setObjectName(QStringLiteral("renameConnectionError"));
    errorLabel_->setWordWrap(true);
    errorLabel_->setFont(quesail::ui::adjustedFont(font(), -1, 10.0));
    errorLabel_->setMinimumHeight(18);
    fieldCol->addWidget(errorLabel_);
    root->addLayout(fieldCol);

    // Divider
    auto *divider = new QFrame(this);
    divider->setObjectName(QStringLiteral("renameConnectionDivider"));
    divider->setFrameShape(QFrame::NoFrame);
    divider->setFixedHeight(1);
    root->addWidget(divider);

    // Footer buttons
    auto *footer = new QHBoxLayout;
    footer->setContentsMargins(0, 0, 0, 0);
    footer->setSpacing(8);
    footer->addStretch();

    auto *cancelBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), this);
    cancelBtn->setObjectName(QStringLiteral("cancelRenameConnection"));
    cancelBtn->setMinimumWidth(78);
    cancelBtn->setAutoDefault(false);
    footer->addWidget(cancelBtn);

    confirmButton_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("确定")), this);
    confirmButton_->setObjectName(QStringLiteral("confirmRenameConnection"));
    confirmButton_->setProperty("role", QStringLiteral("primary"));
    confirmButton_->setMinimumWidth(82);
    confirmButton_->setDefault(true);
    confirmButton_->setAutoDefault(true);
    footer->addWidget(confirmButton_);
    root->addLayout(footer);

    connect(input_, &QLineEdit::textChanged, this, &RenameConnectionDialog::updateValidation);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(confirmButton_, &QPushButton::clicked, this, [this] {
        updateValidation();
        if (confirmButton_->isEnabled())
            accept();
    });

    quesail::ui::bindThemeRefresh(this, [this] {
        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        setPalette(quesail::ui::buildThemePalette(spec));
        setStyleSheet(
            QStringLiteral(
                "QDialog#renameConnectionDialog { background:%1; color:%2; }"
                "QFrame#renameConnectionBadge { background:%3; border:1px solid %4; border-radius:9px; }"
                "QLabel#renameConnectionTitle { color:%2; }"
                "QLabel#renameConnectionSubtitle { color:%5; }"
                "QLabel#renameConnectionLabel { color:%2; }"
                "QLabel#renameConnectionError[severity=\"error\"] { color:%6; }"
                "QLabel#renameConnectionError[severity=\"muted\"] { color:%5; }"
                "QFrame#renameConnectionDivider { background:%4; }")
                .arg(c.bgCanvas, c.textPrimary, c.bgSurface, c.borderSubtle, c.textSecondary, c.danger));
    });

    updateValidation();
}

QString RenameConnectionDialog::connectionName() const {
    return input_ ? input_->text().trimmed() : QString();
}

void RenameConnectionDialog::showEvent(QShowEvent *event) {
    quesail::ui::Dialog::showEvent(event);
    QTimer::singleShot(0, this, [this] {
        if (input_) {
            input_->setFocus(Qt::ActiveWindowFocusReason);
            input_->selectAll();
        }
    });
}

void RenameConnectionDialog::updateValidation() {
    if (!input_ || !errorLabel_ || !confirmButton_)
        return;
    const QString trimmed = input_->text().trimmed();
    QString message;
    QString severity = QStringLiteral("muted");
    bool valid = false;

    if (trimmed.isEmpty()) {
        message = quesail::trText(QStringLiteral("连接名称不能为空。"));
        severity = QStringLiteral("error");
    } else {
        bool duplicate = false;
        for (const QString &other : otherNames_) {
            if (other.compare(trimmed, Qt::CaseInsensitive) == 0) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) {
            message = quesail::trText(QStringLiteral("已有同名连接，请使用其他名称。"));
            severity = QStringLiteral("error");
        } else if (trimmed == originalName_) {
            message = quesail::trText(QStringLiteral("请输入与当前不同的名称"));
            severity = QStringLiteral("muted");
        } else {
            valid = true;
        }
    }

    errorLabel_->setText(message);
    if (errorLabel_->property("severity").toString() != severity) {
        errorLabel_->setProperty("severity", severity);
        errorLabel_->style()->unpolish(errorLabel_);
        errorLabel_->style()->polish(errorLabel_);
    }
    confirmButton_->setEnabled(valid);
}

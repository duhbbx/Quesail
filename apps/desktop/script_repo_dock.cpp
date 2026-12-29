// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "script_repo_dock.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"
#include "script_repo_sidebar.hpp"

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>

ScriptRepoDock::ScriptRepoDock(const QString &dataDirectory, QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("scriptRepoDock"));
    setAttribute(Qt::WA_StyledBackground, true);
    setMinimumWidth(240);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *header = new QWidget(this);
    header->setObjectName(QStringLiteral("scriptRepoDockHeader"));
    header->setAttribute(Qt::WA_StyledBackground, true);
    header->setFixedHeight(34);
    auto *headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(10, 0, 6, 0);
    headerLayout->setSpacing(6);

    iconLabel_ = new QLabel(header);
    iconLabel_->setFixedSize(16, 16);
    iconLabel_->setScaledContents(true);
    titleLabel_ = new QLabel(header);
    titleLabel_->setObjectName(QStringLiteral("scriptRepoDockTitle"));
    QFont titleFont = titleLabel_->font();
    titleFont.setBold(true);
    titleLabel_->setFont(titleFont);

    closeBtn_ = new quesail::ui::Button(QString(), QStringLiteral("scriptRepoDockClose"),
                                        quesail::ui::QuickActionIcon::Close, header);
    closeBtn_->setAutoRaise(true);
    closeBtn_->setIconSize(QSize(14, 14));
    closeBtn_->setFixedSize(26, 26);
    closeBtn_->setCursor(Qt::PointingHandCursor);

    headerLayout->addWidget(iconLabel_);
    headerLayout->addWidget(titleLabel_);
    headerLayout->addStretch(1);
    headerLayout->addWidget(closeBtn_);
    root->addWidget(header);

    scriptRepos_ = new ScriptRepoSidebar(dataDirectory, this);
    root->addWidget(scriptRepos_, 1);

    connect(closeBtn_, &QToolButton::clicked, this, &ScriptRepoDock::closeRequested);

    quesail::ui::bindThemeRefresh(this, [this] { refreshTheme(); });
    retranslate();
    refreshTheme();
}

void ScriptRepoDock::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (!event)
        return;
    if (event->type() == QEvent::LanguageChange) {
        retranslate();
    } else if (event->type() == QEvent::PaletteChange ||
               event->type() == QEvent::ApplicationPaletteChange) {
        refreshTheme();
    }
}

void ScriptRepoDock::retranslate() {
    if (titleLabel_)
        titleLabel_->setText(quesail::trText(QStringLiteral("脚本仓库")));
    if (closeBtn_)
        closeBtn_->setToolTip(quesail::trText(QStringLiteral("隐藏脚本仓库")));
}

void ScriptRepoDock::refreshTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    const QColor iconColor(c.textSecondary);
    if (iconLabel_) {
        iconLabel_->setPixmap(
            quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Folder, false, iconColor)
                .pixmap(QSize(16, 16)));
    }
    if (closeBtn_) {
        closeBtn_->setIcon(
            quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Close, false, iconColor));
    }
}

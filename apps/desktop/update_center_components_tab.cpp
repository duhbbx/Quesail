// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "update_center_components_tab.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QScrollArea>
#include <QVBoxLayout>

namespace {

QString formatBytesLabel(qint64 bytes) {
    if (bytes <= 0)
        return {};
    double value = double(bytes);
    const char *units[] = {"B", "KB", "MB", "GB"};
    int unit = 0;
    while (value >= 1024.0 && unit < 3) {
        value /= 1024.0;
        ++unit;
    }
    if (unit == 0)
        return QStringLiteral("%1 B").arg(bytes);
    return QStringLiteral("%1 %2").arg(QString::number(value, 'f', 1), QLatin1String(units[unit]));
}

} // namespace

UpdateCenterComponentsTab::UpdateCenterComponentsTab(quesail::UpdateService *service,
                                                     quesail::UpdateItemCategory category,
                                                     const QString &heading,
                                                     const QString &subtitle,
                                                     QWidget *parent)
    : QWidget(parent),
      service_(service),
      category_(category),
      heading_(heading),
      subtitle_(subtitle) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(12);

    auto *hdr = new QHBoxLayout;
    auto *titleCol = new QVBoxLayout;
    titleCol->setSpacing(2);
    titleLabel_ = new QLabel(heading_, this);
    titleLabel_->setObjectName(QStringLiteral("updateCompTitle"));
    subtitleLabel_ = new QLabel(subtitle_, this);
    subtitleLabel_->setObjectName(QStringLiteral("updateCompSubtitle"));
    subtitleLabel_->setWordWrap(true);
    titleCol->addWidget(titleLabel_);
    titleCol->addWidget(subtitleLabel_);
    hdr->addLayout(titleCol, 1);

    checkBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("检查更新")), this);
    manageBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("管理全部驱动")), this);
    hdr->addWidget(checkBtn_);
    hdr->addWidget(manageBtn_);
    root->addLayout(hdr);

    scroll_ = new QScrollArea(this);
    scroll_->setObjectName(QStringLiteral("updateCompScroll"));
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->viewport()->setAutoFillBackground(false);
    listHost_ = new QWidget(scroll_);
    listHost_->setObjectName(QStringLiteral("updateCompListHost"));
    listLayout_ = new QVBoxLayout(listHost_);
    listLayout_->setContentsMargins(0, 0, 0, 0);
    listLayout_->setSpacing(8);
    scroll_->setWidget(listHost_);
    root->addWidget(scroll_, 1);

    connect(checkBtn_, &QPushButton::clicked, this, &UpdateCenterComponentsTab::checkRequested);
    connect(manageBtn_, &QPushButton::clicked, this, &UpdateCenterComponentsTab::openDriverManagerRequested);

    applyTheme();
    refresh();
}

void UpdateCenterComponentsTab::refresh() {
    while (QLayoutItem *child = listLayout_->takeAt(0)) {
        if (QWidget *w = child->widget())
            w->deleteLater();
        delete child;
    }
    if (!service_)
        return;

    const auto &items = (category_ == quesail::UpdateItemCategory::Component)
        ? service_->componentItems()
        : service_->jdbcItems();

    checkBtn_->setEnabled(!service_->isChecking());
    const auto &c = quesail::activeThemeSpec().colors;

    if (items.isEmpty()) {
        auto *emptyCard = new QFrame(listHost_);
        emptyCard->setObjectName(QStringLiteral("updateCompEmptyCard"));
        auto *emptyLayout = new QVBoxLayout(emptyCard);
        emptyLayout->setContentsMargins(24, 36, 24, 36);
        emptyLayout->setSpacing(10);
        auto *iconLbl = new QLabel(emptyCard);
        iconLbl->setObjectName(QStringLiteral("updateCompEmptyIcon"));
        iconLbl->setAlignment(Qt::AlignCenter);
        iconLbl->setPixmap(quesail::ui::quickActionIcon(
                               quesail::ui::QuickActionIcon::Check, false, QColor(c.success))
                               .pixmap(24, 24));
        emptyLayout->addWidget(iconLbl);
        auto *emptyLabel = new QLabel(
            category_ == quesail::UpdateItemCategory::Component
                ? quesail::trText(QStringLiteral("所有已安装的驱动与组件均为最新版本。"))
                : quesail::trText(QStringLiteral("所有已安装的托管 JDBC 驱动均为最新版本。")),
            emptyCard);
        emptyLabel->setObjectName(QStringLiteral("updateCompEmptyLabel"));
        emptyLabel->setAlignment(Qt::AlignCenter);
        emptyLayout->addWidget(emptyLabel);
        listLayout_->addWidget(emptyCard);
        listLayout_->addStretch(1);
        return;
    }

    for (const auto &item : items) {
        auto *card = new QFrame(listHost_);
        card->setObjectName(QStringLiteral("updateCompItemCard"));
        auto *outer = new QVBoxLayout(card);
        outer->setContentsMargins(14, 12, 14, 12);
        outer->setSpacing(6);

        auto *row = new QHBoxLayout;
        row->setSpacing(10);

        auto *infoCol = new QVBoxLayout;
        infoCol->setSpacing(2);
        auto *nameRow = new QHBoxLayout;
        nameRow->setSpacing(8);
        auto *nameLbl = new QLabel(item.name, card);
        nameLbl->setProperty("i18nSkip", true);
        nameLbl->setObjectName(QStringLiteral("updateCompItemName"));
        nameRow->addWidget(nameLbl);

        auto *badge = new QLabel(card);
        badge->setObjectName(QStringLiteral("updateCompStateBadge"));
        using S = quesail::UpdateItemState;
        QString stateKind = QStringLiteral("warn");
        if (item.state == S::ReadyToApply) {
            badge->setText(quesail::trText(QStringLiteral("已预下载就绪")));
            stateKind = QStringLiteral("ok");
        } else if (item.state == S::Downloading) {
            badge->setText(quesail::trText(QStringLiteral("下载中")));
            stateKind = QStringLiteral("info");
        } else if (item.state == S::Verifying) {
            badge->setText(quesail::trText(QStringLiteral("校验中")));
            stateKind = QStringLiteral("info");
        } else if (item.state == S::Applying) {
            badge->setText(quesail::trText(QStringLiteral("正在更新")));
            stateKind = QStringLiteral("info");
        } else if (item.state == S::Applied) {
            badge->setText(quesail::trText(QStringLiteral("已更新")));
            stateKind = QStringLiteral("ok");
        } else if (item.state == S::AppliedPendingRestart) {
            badge->setText(quesail::trText(QStringLiteral("已暂存待重启生效")));
            stateKind = QStringLiteral("warn");
        } else if (item.state == S::Failed) {
            badge->setText(quesail::trText(QStringLiteral("失败")));
            stateKind = QStringLiteral("error");
        } else {
            badge->setText(quesail::trText(QStringLiteral("可更新")));
            stateKind = QStringLiteral("warn");
        }
        badge->setProperty("stateKind", stateKind);
        nameRow->addWidget(badge);
        if (item.activeUsageCount > 0) {
            auto *busyLbl = new QLabel(quesail::trText(QString("使用中 (%1)")).arg(item.activeUsageCount), card);
            busyLbl->setObjectName(QStringLiteral("updateCompItemBusy"));
            nameRow->addWidget(busyLbl);
        }
        nameRow->addStretch(1);
        infoCol->addLayout(nameRow);

        QString meta;
        if (!item.description.isEmpty())
            meta += item.description + QStringLiteral(" · ");
        if (!item.currentVersion.isEmpty() && !item.latestVersion.isEmpty())
            meta += item.currentVersion + QStringLiteral(" → ") + item.latestVersion;
        else if (!item.latestVersion.isEmpty())
            meta += item.latestVersion;
        const qint64 displaySize = qMax(item.totalBytes, item.byteSize);
        if (displaySize > 0)
            meta += QStringLiteral(" · ") + formatBytesLabel(displaySize);
        auto *metaLbl = new QLabel(meta, card);
        metaLbl->setObjectName(QStringLiteral("updateCompItemMeta"));
        metaLbl->setProperty("i18nSkip", true);
        infoCol->addWidget(metaLbl);

        row->addLayout(infoCol, 1);

        auto *btn = new quesail::ui::PushButton(card);
        const QString itemId = item.id;
        if (item.state == S::ReadyToApply) {
            btn->setText(quesail::trText(QStringLiteral("立即更新")));
            btn->setProperty("primary", true);
        } else if (item.state == S::Downloading) {
            btn->setText(quesail::trText(QStringLiteral("取消")));
        } else if (item.state == S::Applying || item.state == S::Verifying) {
            btn->setText(quesail::trText(QStringLiteral("处理中")));
            btn->setEnabled(false);
        } else if (item.state == S::Applied || item.state == S::AppliedPendingRestart) {
            btn->setText(quesail::trText(QStringLiteral("完成")));
            btn->setEnabled(false);
        } else if (item.state == S::Failed) {
            btn->setText(quesail::trText(QStringLiteral("重试")));
        } else {
            btn->setText(quesail::trText(QStringLiteral("更新")));
        }
        connect(btn, &QPushButton::clicked, this, [this, itemId] {
            if (!service_)
                return;
            const auto found = service_->findItem(itemId);
            if (!found.has_value())
                return;
            if (found->state == S::ReadyToApply)
                service_->applyComponentOrJdbcUpdate(itemId);
            else if (found->state == S::Downloading)
                service_->cancelDownload(itemId);
            else
                service_->downloadItem(itemId);
        });
        row->addWidget(btn);
        outer->addLayout(row);

        if (item.state == S::Downloading) {
            auto *bar = new QProgressBar(card);
            bar->setObjectName(QStringLiteral("updateCompProgressBar"));
            bar->setFixedHeight(4);
            bar->setTextVisible(false);
            const qint64 total = item.totalBytes > 0 ? item.totalBytes : item.byteSize;
            if (total > 0) {
                bar->setRange(0, 100);
                bar->setValue(qBound(0, int((item.downloadedBytes * 100) / total), 100));
            } else {
                bar->setRange(0, 0);
            }
            outer->addWidget(bar);
        } else if (item.state == S::Failed && !item.errorMessage.isEmpty()) {
            auto *errLbl = new QLabel(item.errorMessage, card);
            errLbl->setObjectName(QStringLiteral("updateCompItemError"));
            errLbl->setWordWrap(true);
            outer->addWidget(errLbl);
        }

        listLayout_->addWidget(card);
    }
    listLayout_->addStretch(1);
    applyTheme();
}

void UpdateCenterComponentsTab::applyTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QLabel#updateCompTitle { font-size: 15px; font-weight: 700; color: %1; }"
        "QLabel#updateCompSubtitle, QLabel#updateCompItemMeta, QLabel#updateCompEmptyLabel { font-size: 12px; color: %4; }"
        "QFrame#updateCompItemCard, QFrame#updateCompEmptyCard { background: %2; border: 1px solid %3; border-radius: 3px; }"
        "QLabel#updateCompItemName { font-size: 13px; font-weight: 600; color: %1; }"
        "QLabel#updateCompStateBadge { border-radius: 2px; padding: 2px 8px; font-size: 11px; font-weight: 600; }"
        "QLabel#updateCompStateBadge[stateKind=\"ok\"] { background: %5; color: %6; }"
        "QLabel#updateCompStateBadge[stateKind=\"info\"] { background: %7; color: %8; }"
        "QLabel#updateCompStateBadge[stateKind=\"warn\"] { background: %9; color: %10; }"
        "QLabel#updateCompStateBadge[stateKind=\"error\"] { background: %11; color: %12; }"
        "QLabel#updateCompItemBusy { background: %13; color: %4; border-radius: 2px; padding: 2px 8px; font-size: 11px; }"
        "QLabel#updateCompItemError { color: %14; font-size: 12px; }"
        "QProgressBar#updateCompProgressBar { background: %13; border: none; border-radius: 2px; min-height: 4px; max-height: 4px; }"
        "QProgressBar#updateCompProgressBar::chunk { background: %8; border-radius: 2px; }"
        "QScrollArea#updateCompScroll, QScrollArea#updateCompScroll > QWidget, QWidget#updateCompListHost { background: transparent; border: none; }")
                      .arg(c.textPrimary, c.bgSurface, c.borderSubtle, c.textSecondary,
                           c.badgeDevBg, c.badgeDevFg,
                           c.accentSoft, c.accent,
                           c.badgeStagingBg, c.badgeStagingFg,
                           c.badgeProdBg, c.badgeProdFg,
                           c.bgSubtle, c.danger));
    if (auto *iconLbl = findChild<QLabel *>(QStringLiteral("updateCompEmptyIcon"))) {
        iconLbl->setPixmap(quesail::ui::quickActionIcon(
                               quesail::ui::QuickActionIcon::Check, false, QColor(c.success))
                               .pixmap(24, 24));
    }
}

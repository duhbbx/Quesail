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
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    listHost_ = new QWidget(scroll_);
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
        emptyLayout->setContentsMargins(20, 28, 20, 28);
        auto *emptyLabel = new QLabel(
            category_ == quesail::UpdateItemCategory::Component
                ? quesail::trText(QStringLiteral("所有已安装的驱动与组件均为最新版本。"))
                : quesail::trText(QStringLiteral("所有已安装的托管 JDBC 驱动均为最新版本。")),
            emptyCard);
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
        QString badgeBg = c.bgSubtle;
        QString badgeFg = c.textSecondary;
        if (item.state == S::ReadyToApply) {
            badge->setText(quesail::trText(QStringLiteral("已预下载就绪")));
            badgeBg = c.badgeDevBg;
            badgeFg = c.badgeDevFg;
        } else if (item.state == S::Downloading) {
            badge->setText(quesail::trText(QStringLiteral("下载中")));
            badgeBg = c.accentSoft;
            badgeFg = c.accent;
        } else if (item.state == S::Verifying) {
            badge->setText(quesail::trText(QStringLiteral("校验中")));
            badgeBg = c.accentSoft;
            badgeFg = c.accent;
        } else if (item.state == S::Applying) {
            badge->setText(quesail::trText(QStringLiteral("正在更新")));
            badgeBg = c.accentSoft;
            badgeFg = c.accent;
        } else if (item.state == S::Applied) {
            badge->setText(quesail::trText(QStringLiteral("已更新")));
            badgeBg = c.badgeDevBg;
            badgeFg = c.badgeDevFg;
        } else if (item.state == S::AppliedPendingRestart) {
            badge->setText(quesail::trText(QStringLiteral("已暂存待重启生效")));
            badgeBg = c.badgeStagingBg;
            badgeFg = c.badgeStagingFg;
        } else if (item.state == S::Failed) {
            badge->setText(quesail::trText(QStringLiteral("失败")));
            badgeBg = c.badgeProdBg;
            badgeFg = c.badgeProdFg;
        } else {
            badge->setText(quesail::trText(QStringLiteral("可更新")));
            badgeBg = c.badgeStagingBg;
            badgeFg = c.badgeStagingFg;
        }
        badge->setStyleSheet(QStringLiteral("background:%1;color:%2;border-radius:9px;padding:2px 8px;font-size:11px;font-weight:600;")
                                 .arg(badgeBg, badgeFg));
        nameRow->addWidget(badge);
        if (item.activeUsageCount > 0) {
            auto *busyLbl = new QLabel(quesail::trText(QString("使用中 (%1)")).arg(item.activeUsageCount), card);
            busyLbl->setStyleSheet(QStringLiteral("background:%1;color:%2;border-radius:9px;padding:2px 8px;font-size:11px;")
                                       .arg(c.bgSubtle, c.textSecondary));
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
        if (item.byteSize > 0)
            meta += QStringLiteral(" · ") + formatBytesLabel(item.byteSize);
        auto *metaLbl = new QLabel(meta, card);
        metaLbl->setProperty("i18nSkip", true);
        metaLbl->setStyleSheet(QStringLiteral("color:%1;font-size:12px;").arg(c.textSecondary));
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
            bar->setFixedHeight(5);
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
            errLbl->setWordWrap(true);
            errLbl->setStyleSheet(QStringLiteral("color:%1;font-size:12px;").arg(c.danger));
            outer->addWidget(errLbl);
        }

        listLayout_->addWidget(card);
    }
    listLayout_->addStretch(1);
}

void UpdateCenterComponentsTab::applyTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QLabel#updateCompTitle { font-size: 16px; font-weight: 700; color: %1; }"
        "QFrame#updateCompItemCard, QFrame#updateCompEmptyCard { background: %2; border: 1px solid %3; border-radius: 10px; }"
        "QLabel#updateCompItemName { font-size: 13px; font-weight: 600; color: %1; }"
        "QScrollArea { background: transparent; }")
                      .arg(c.textPrimary, c.bgSurface, c.border));
}

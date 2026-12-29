// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "update_center_changelog_tab.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QTextBrowser>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

QString formatPublishedDate(const QString &iso) {
    const QDateTime dt = QDateTime::fromString(iso, Qt::ISODate);
    if (!dt.isValid())
        return iso;
    const QDate d = dt.date();
    return quesail::trText(QString("发布于 %1年%2月%3日")).arg(d.year()).arg(d.month()).arg(d.day());
}

} // namespace

UpdateCenterChangelogTab::UpdateCenterChangelogTab(quesail::UpdateService *service, QWidget *parent)
    : QWidget(parent), service_(service) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(12);

    // Header row matching reference screenshot
    auto *hdr = new QHBoxLayout;
    hdr->setSpacing(8);
    auto *titleCol = new QVBoxLayout;
    titleCol->setSpacing(2);
    titleLabel_ = new QLabel(quesail::trText(QStringLiteral("更新日志")), this);
    titleLabel_->setObjectName(QStringLiteral("updateChangelogTitle"));
    subtitleLabel_ = new QLabel(quesail::trText(QStringLiteral("查看各版本的更新内容。")), this);
    titleCol->addWidget(titleLabel_);
    titleCol->addWidget(subtitleLabel_);
    hdr->addLayout(titleCol, 1);

    checkBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("检查更新")), this);
    checkBtn_->setObjectName(QStringLiteral("updateChangelogCheckBtn"));
    openSiteBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("在发布页查看")), this);
    openSiteBtn_->setObjectName(QStringLiteral("updateChangelogOpenSiteBtn"));
    refreshBtn_ = new quesail::ui::PushButton(QString(), this);
    refreshBtn_->setObjectName(QStringLiteral("updateChangelogRefreshBtn"));
    refreshBtn_->setToolTip(quesail::trText(QStringLiteral("刷新更新日志")));
    refreshBtn_->setFixedWidth(34);
    hdr->addWidget(checkBtn_);
    hdr->addWidget(openSiteBtn_);
    hdr->addWidget(refreshBtn_);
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

    connect(checkBtn_, &QPushButton::clicked, this, &UpdateCenterChangelogTab::checkRequested);
    connect(openSiteBtn_, &QPushButton::clicked, this, &UpdateCenterChangelogTab::openReleasePageRequested);
    connect(refreshBtn_, &QPushButton::clicked, this, &UpdateCenterChangelogTab::checkRequested);

    applyTheme();
    refresh();
}

void UpdateCenterChangelogTab::refresh() {
    while (QLayoutItem *child = listLayout_->takeAt(0)) {
        if (QWidget *w = child->widget())
            w->deleteLater();
        delete child;
    }
    if (!service_)
        return;

    const auto &entries = service_->changelogEntries();
    checkBtn_->setEnabled(!service_->isChecking());
    refreshBtn_->setEnabled(!service_->isChecking());

    if (!initializedFirstExpand_ && !entries.isEmpty()) {
        expandedTags_.insert(entries.first().tag);
        initializedFirstExpand_ = true;
    }

    const auto &c = quesail::activeThemeSpec().colors;
    if (entries.isEmpty()) {
        auto *emptyCard = new QFrame(listHost_);
        emptyCard->setObjectName(QStringLiteral("updateChangelogRow"));
        auto *emptyLay = new QVBoxLayout(emptyCard);
        emptyLay->setContentsMargins(20, 28, 20, 28);
        auto *emptyLbl = new QLabel(
            service_->isChecking()
                ? quesail::trText(QStringLiteral("正在加载更新日志"))
                : quesail::trText(QStringLiteral("暂无更新日志，点击“检查更新”拉取最新版本说明。")),
            emptyCard);
        emptyLbl->setAlignment(Qt::AlignCenter);
        emptyLay->addWidget(emptyLbl);
        listLayout_->addWidget(emptyCard);
        listLayout_->addStretch(1);
        return;
    }

    for (const auto &entry : entries) {
        const bool expanded = expandedTags_.contains(entry.tag);
        auto *rowCard = new QFrame(listHost_);
        rowCard->setObjectName(QStringLiteral("updateChangelogRow"));
        auto *rowOuter = new QVBoxLayout(rowCard);
        rowOuter->setContentsMargins(14, 10, 14, 10);
        rowOuter->setSpacing(8);

        auto *headBtn = new QToolButton(rowCard);
        headBtn->setObjectName(QStringLiteral("changelogRowToggle_") + entry.tag);
        headBtn->setAutoRaise(true);
        headBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        headBtn->setStyleSheet(QStringLiteral("QToolButton { border: none; background: transparent; padding: 0; }"));

        auto *headLay = new QHBoxLayout(headBtn);
        headLay->setContentsMargins(0, 2, 0, 2);
        headLay->setSpacing(10);

        auto *verPill = new QLabel(entry.version, headBtn);
        verPill->setProperty("i18nSkip", true);
        verPill->setStyleSheet(QStringLiteral("background:%1;color:%2;border-radius:10px;padding:2px 10px;font-weight:600;font-size:12px;")
                                   .arg(c.bgSubtle, c.textPrimary));
        headLay->addWidget(verPill);

        if (entry.isNewest) {
            auto *newPill = new QLabel(QStringLiteral("NEW"), headBtn);
            newPill->setProperty("i18nSkip", true);
            newPill->setStyleSheet(QStringLiteral("background:%1;color:%2;border-radius:9px;padding:2px 8px;font-weight:700;font-size:11px;")
                                       .arg(c.textPrimary, c.bgSurface));
            headLay->addWidget(newPill);
        } else if (entry.isPrerelease) {
            auto *betaPill = new QLabel(QStringLiteral("BETA"), headBtn);
            betaPill->setProperty("i18nSkip", true);
            betaPill->setStyleSheet(QStringLiteral("background:%1;color:%2;border-radius:9px;padding:2px 8px;font-weight:600;font-size:11px;")
                                        .arg(c.badgeStagingBg, c.badgeStagingFg));
            headLay->addWidget(betaPill);
        }

        auto *dateLbl = new QLabel(formatPublishedDate(entry.publishedAtIso), headBtn);
        dateLbl->setStyleSheet(QStringLiteral("color:%1;font-size:12px;").arg(c.textSecondary));
        headLay->addWidget(dateLbl);
        headLay->addStretch(1);

        auto *chevron = new QLabel(expanded ? QStringLiteral("⌃") : QStringLiteral("⌄"), headBtn);
        chevron->setProperty("i18nSkip", true);
        chevron->setStyleSheet(QStringLiteral("color:%1;font-size:14px;").arg(c.textSecondary));
        headLay->addWidget(chevron);

        headBtn->setMinimumHeight(28);
        const QString tag = entry.tag;
        connect(headBtn, &QToolButton::clicked, this, [this, tag] {
            if (expandedTags_.contains(tag))
                expandedTags_.remove(tag);
            else
                expandedTags_.insert(tag);
            refresh();
        });
        rowOuter->addWidget(headBtn);

        if (expanded) {
            auto *notes = new QTextBrowser(rowCard);
            notes->setObjectName(QStringLiteral("changelogRowBody_") + entry.tag);
            notes->setOpenExternalLinks(true);
            notes->setFrameShape(QFrame::NoFrame);
            notes->setMinimumHeight(110);
            notes->setMaximumHeight(240);
            notes->setStyleSheet(QStringLiteral("QTextBrowser { background:%1; color:%2; border-radius:8px; padding:8px; }")
                                     .arg(c.bgSubtle, c.textPrimary));
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
            notes->setMarkdown(entry.summaryMarkdown.isEmpty()
                                   ? quesail::trText(QStringLiteral("该版本暂无详细说明。"))
                                   : entry.summaryMarkdown);
#else
            notes->setPlainText(entry.summaryMarkdown.isEmpty()
                                    ? quesail::trText(QStringLiteral("该版本暂无详细说明。"))
                                    : entry.summaryMarkdown);
#endif
            rowOuter->addWidget(notes);
        }

        listLayout_->addWidget(rowCard);
    }

    if (service_->hasMoreChangelog()) {
        auto *moreBtn = new quesail::ui::PushButton(
            service_->isLoadingMoreChangelog()
                ? quesail::trText(QStringLiteral("正在加载"))
                : quesail::trText(QStringLiteral("加载更多")),
            listHost_);
        moreBtn->setObjectName(QStringLiteral("updateChangelogLoadMoreBtn"));
        moreBtn->setEnabled(!service_->isLoadingMoreChangelog());
        moreBtn->setMinimumHeight(36);
        connect(moreBtn, &QPushButton::clicked, this, [this] {
            if (service_)
                service_->loadMoreChangelog();
        });
        listLayout_->addWidget(moreBtn);
    }
    listLayout_->addStretch(1);
}

void UpdateCenterChangelogTab::applyTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    refreshBtn_->setIcon(quesail::ui::quickActionIcon(
        quesail::ui::QuickActionIcon::Refresh, false, QColor(c.textPrimary)));
    setStyleSheet(QStringLiteral(
        "QLabel#updateChangelogTitle { font-size: 16px; font-weight: 700; color: %1; }"
        "QFrame#updateChangelogRow { background: %2; border: 1px solid %3; border-radius: 10px; }"
        "QScrollArea { background: transparent; }")
                      .arg(c.textPrimary, c.bgSurface, c.border));
}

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
    subtitleLabel_->setObjectName(QStringLiteral("updateChangelogSubtitle"));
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
    scroll_->setObjectName(QStringLiteral("updateChangelogScroll"));
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->viewport()->setAutoFillBackground(false);
    listHost_ = new QWidget(scroll_);
    listHost_->setObjectName(QStringLiteral("updateChangelogListHost"));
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
        emptyCard->setObjectName(QStringLiteral("updateChangelogEmptyCard"));
        auto *emptyLay = new QVBoxLayout(emptyCard);
        emptyLay->setContentsMargins(24, 36, 24, 36);
        emptyLay->setSpacing(10);
        const QString errMsg = service_->changelogError();
        const bool hasErr = !service_->isChecking() && !errMsg.isEmpty();

        auto *iconLbl = new QLabel(emptyCard);
        iconLbl->setObjectName(QStringLiteral("updateChangelogEmptyIcon"));
        iconLbl->setProperty("isError", hasErr);
        iconLbl->setAlignment(Qt::AlignCenter);
        iconLbl->setPixmap(quesail::ui::quickActionIcon(
                               hasErr ? quesail::ui::QuickActionIcon::Info : quesail::ui::QuickActionIcon::Document,
                               false, QColor(hasErr ? c.warning : c.textMuted))
                               .pixmap(24, 24));
        emptyLay->addWidget(iconLbl);

        auto *emptyLbl = new QLabel(
            service_->isChecking()
                ? quesail::trText(QStringLiteral("正在加载更新日志"))
                : (hasErr ? errMsg
                          : quesail::trText(QStringLiteral("暂无更新日志，点击“检查更新”拉取最新版本说明。"))),
            emptyCard);
        emptyLbl->setObjectName(QStringLiteral("updateChangelogEmptyLabel"));
        emptyLbl->setWordWrap(true);
        emptyLbl->setAlignment(Qt::AlignCenter);
        emptyLay->addWidget(emptyLbl);

        if (hasErr) {
            auto *hintLbl = new QLabel(
                quesail::trText(QStringLiteral("可点击“检查更新”重试，或点击“在发布页查看”浏览完整发行说明。")),
                emptyCard);
            hintLbl->setObjectName(QStringLiteral("updateChangelogEmptyHint"));
            hintLbl->setWordWrap(true);
            hintLbl->setAlignment(Qt::AlignCenter);
            emptyLay->addWidget(hintLbl);
        }

        listLayout_->addWidget(emptyCard);
        listLayout_->addStretch(1);
        applyTheme();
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
        headBtn->setProperty("changelogToggle", true);
        headBtn->setAutoRaise(true);
        headBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

        auto *headLay = new QHBoxLayout(headBtn);
        headLay->setContentsMargins(0, 2, 0, 2);
        headLay->setSpacing(10);

        auto *verPill = new QLabel(entry.version, headBtn);
        verPill->setObjectName(QStringLiteral("changelogVerPill"));
        verPill->setProperty("i18nSkip", true);
        headLay->addWidget(verPill);

        if (entry.isNewest) {
            auto *newPill = new QLabel(QStringLiteral("NEW"), headBtn);
            newPill->setObjectName(QStringLiteral("changelogNewPill"));
            newPill->setProperty("i18nSkip", true);
            headLay->addWidget(newPill);
        } else if (entry.isPrerelease) {
            auto *betaPill = new QLabel(QStringLiteral("BETA"), headBtn);
            betaPill->setObjectName(QStringLiteral("changelogBetaPill"));
            betaPill->setProperty("i18nSkip", true);
            headLay->addWidget(betaPill);
        }

        auto *dateLbl = new QLabel(formatPublishedDate(entry.publishedAtIso), headBtn);
        dateLbl->setObjectName(QStringLiteral("changelogDateLabel"));
        headLay->addWidget(dateLbl);
        headLay->addStretch(1);

        auto *chevron = new QLabel(expanded ? QStringLiteral("⌃") : QStringLiteral("⌄"), headBtn);
        chevron->setObjectName(QStringLiteral("changelogChevron"));
        chevron->setProperty("i18nSkip", true);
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
            notes->setProperty("changelogNotes", true);
            notes->setOpenExternalLinks(true);
            notes->setFrameShape(QFrame::NoFrame);
            notes->setMinimumHeight(110);
            notes->setMaximumHeight(240);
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
    applyTheme();
}

void UpdateCenterChangelogTab::applyTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    refreshBtn_->setIcon(quesail::ui::quickActionIcon(
        quesail::ui::QuickActionIcon::Refresh, false, QColor(c.textPrimary)));
    setStyleSheet(QStringLiteral(
        "QLabel#updateChangelogTitle { font-size: 15px; font-weight: 700; color: %1; }"
        "QLabel#updateChangelogSubtitle, QLabel#updateChangelogEmptyHint, QLabel#changelogDateLabel { font-size: 12px; color: %4; }"
        "QLabel#updateChangelogEmptyLabel { font-size: 13px; color: %1; font-weight: 500; }"
        "QFrame#updateChangelogRow, QFrame#updateChangelogEmptyCard { background: %2; border: 1px solid %3; border-radius: 8px; }"
        "QToolButton[changelogToggle=\"true\"] { border: none; background: transparent; padding: 0; }"
        "QLabel#changelogVerPill { background: %5; color: %1; border-radius: 9px; padding: 2px 10px; font-weight: 600; font-size: 12px; }"
        "QLabel#changelogNewPill { background: %6; color: %7; border-radius: 9px; padding: 2px 8px; font-weight: 700; font-size: 11px; }"
        "QLabel#changelogBetaPill { background: %8; color: %9; border-radius: 9px; padding: 2px 8px; font-weight: 600; font-size: 11px; }"
        "QLabel#changelogChevron { color: %4; font-size: 14px; }"
        "QTextBrowser[changelogNotes=\"true\"] { background: %5; color: %1; border-radius: 6px; padding: 8px; }"
        "QScrollArea#updateChangelogScroll, QScrollArea#updateChangelogScroll > QWidget, QWidget#updateChangelogListHost { background: transparent; border: none; }")
                      .arg(c.textPrimary, c.bgSurface, c.borderSubtle, c.textSecondary,
                           c.bgSubtle, c.accent, c.menuPopupSelectedFg,
                           c.badgeStagingBg, c.badgeStagingFg));
    if (auto *iconLbl = findChild<QLabel *>(QStringLiteral("updateChangelogEmptyIcon"))) {
        const bool isErr = iconLbl->property("isError").toBool();
        iconLbl->setPixmap(quesail::ui::quickActionIcon(
                               isErr ? quesail::ui::QuickActionIcon::Info : quesail::ui::QuickActionIcon::Document,
                               false, QColor(isErr ? c.warning : c.textMuted))
                               .pixmap(24, 24));
    }
}

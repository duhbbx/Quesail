// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "update_center_changelog_tab.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractTextDocumentLayout>
#include <QDateTime>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QResizeEvent>
#include <QScrollArea>
#include <QSet>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextList>
#include <QTextListFormat>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtMath>

namespace {

QString formatPublishedDate(const QString &iso) {
    const QDateTime dt = QDateTime::fromString(iso, Qt::ISODate);
    if (!dt.isValid())
        return iso;
    const QDate d = dt.date();
    return quesail::trText(QString("发布于 %1年%2月%3日")).arg(d.year()).arg(d.month()).arg(d.day());
}

QString stripRedundantVersionHeading(const QString &markdown, const QString &version, const QString &tag) {
    const QStringList lines = markdown.split(QLatin1Char('\n'));
    int idx = 0;
    while (idx < lines.size() && lines[idx].trimmed().isEmpty())
        ++idx;
    if (idx >= lines.size())
        return markdown;

    const QString first = lines[idx].trimmed();
    if (first.startsWith(QLatin1String("# ")) && !first.startsWith(QLatin1String("##"))) {
        const QString headingText = first.mid(2).trimmed();
        const bool matchesVersion = !version.isEmpty() && headingText.contains(version, Qt::CaseInsensitive);
        const bool matchesTag = !tag.isEmpty() && headingText.contains(tag, Qt::CaseInsensitive);
        if (matchesVersion || matchesTag) {
            ++idx;
            while (idx < lines.size() && lines[idx].trimmed().isEmpty())
                ++idx;
            return lines.mid(idx).join(QLatin1Char('\n'));
        }
    }
    return markdown;
}

class ChangelogNotesView final : public QTextBrowser {
public:
    explicit ChangelogNotesView(QWidget *parent = nullptr) : QTextBrowser(parent) {
        setReadOnly(true);
        setUndoRedoEnabled(false);
        setOpenExternalLinks(true);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        document()->setDocumentMargin(10);
        connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
                this, [this](const QSizeF &) { fitContent(); });
    }

    void setReleaseMarkdown(const QString &markdown) {
        rawMarkdown_ = markdown;
        renderStyledDocument();
    }

    void applyTheme() {
        renderStyledDocument();
    }

protected:
    void resizeEvent(QResizeEvent *event) override {
        QTextBrowser::resizeEvent(event);
        const int w = qMax(120, viewport() ? viewport()->width() : width());
        if (qAbs(document()->textWidth() - double(w)) > 0.5)
            document()->setTextWidth(double(w));
        fitContent();
    }

private:
    void renderStyledDocument() {
        const auto &c = quesail::activeThemeSpec().colors;

        QFont bodyFont = font();
        qreal rawPt = bodyFont.pointSizeF();
        if (rawPt <= 0.0) {
            const int px = bodyFont.pixelSize();
            rawPt = px > 0 ? px * 72.0 / qMax(1, logicalDpiY()) : 12.0;
        }
        const qreal bodyPoints = qBound(9.5, rawPt, 12.5);
        bodyFont.setPointSizeF(bodyPoints);
        document()->setDefaultFont(bodyFont);

#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
        document()->setMarkdown(
            rawMarkdown_,
            QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub | QTextDocument::MarkdownNoHTML));
#else
        setPlainText(rawMarkdown_);
#endif

        QTextCursor edits(document());
        edits.beginEditBlock();
        QSet<QTextList *> styledLists;
        for (QTextBlock block = document()->begin(); block.isValid(); block = block.next()) {
            const bool isFirstBlock = (block == document()->begin());
            QTextBlockFormat fmt = block.blockFormat();
            QTextCursor cursor(block);
            const int heading = fmt.headingLevel();
            const int quoteLevel = fmt.intProperty(QTextFormat::BlockQuoteLevel);

            if (heading > 0) {
                fmt.setTopMargin(isFirstBlock ? 2.0 : (heading <= 2 ? 10.0 : 7.0));
                fmt.setBottomMargin(4.0);
                fmt.setLineHeight(125.0, QTextBlockFormat::ProportionalHeight);
                cursor.setBlockFormat(fmt);

                QTextCharFormat titleFmt;
                titleFmt.setProperty(QTextFormat::FontSizeAdjustment, 0);
                titleFmt.setFontWeight(QFont::DemiBold);
                titleFmt.setForeground(QColor(c.textPrimary));
                titleFmt.setFontPointSize(bodyPoints + (heading == 1 ? 1.5 : (heading == 2 ? 0.8 : 0.3)));
                cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
                cursor.mergeCharFormat(titleFmt);
            } else if (quoteLevel > 0) {
                fmt.setLeftMargin(8.0);
                fmt.setTopMargin(isFirstBlock ? 0.0 : 4.0);
                fmt.setBottomMargin(8.0);
                fmt.setLineHeight(130.0, QTextBlockFormat::ProportionalHeight);
                cursor.setBlockFormat(fmt);

                QTextCharFormat quoteFmt;
                quoteFmt.setForeground(QColor(c.textSecondary));
                quoteFmt.setFontPointSize(qMax(8.5, bodyPoints - 0.5));
                cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
                cursor.mergeCharFormat(quoteFmt);
            } else if (QTextList *list = block.textList()) {
                fmt.setTopMargin(1.5);
                fmt.setBottomMargin(3.0);
                fmt.setLineHeight(135.0, QTextBlockFormat::ProportionalHeight);
                cursor.setBlockFormat(fmt);

                if (!styledLists.contains(list)) {
                    styledLists.insert(list);
                    QTextListFormat listFmt = list->format();
                    if (listFmt.indent() > 1) {
                        listFmt.setIndent(1);
                        list->setFormat(listFmt);
                    }
                }
            } else {
                fmt.setTopMargin(isFirstBlock ? 0.0 : 3.0);
                fmt.setBottomMargin(5.0);
                fmt.setLineHeight(135.0, QTextBlockFormat::ProportionalHeight);
                cursor.setBlockFormat(fmt);
            }

            // Style inline code and links uniformly across all block types.
            QList<QPair<int, int>> codeRanges;
            QList<QPair<int, int>> linkRanges;
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                const QTextFragment frag = it.fragment();
                if (!frag.isValid() || frag.length() <= 0)
                    continue;
                const QTextCharFormat cf = frag.charFormat();
                if (cf.fontFixedPitch())
                    codeRanges.append({frag.position(), frag.length()});
                if (!cf.anchorHref().isEmpty())
                    linkRanges.append({frag.position(), frag.length()});
            }
            if (!codeRanges.isEmpty()) {
                QTextCharFormat codeFmt;
                codeFmt.setFontPointSize(qMax(8.5, bodyPoints - 1.0));
                codeFmt.setBackground(QColor(c.bgSurface));
                codeFmt.setForeground(QColor(c.textSecondary));
                for (const auto &range : codeRanges) {
                    cursor.setPosition(range.first);
                    cursor.setPosition(range.first + range.second, QTextCursor::KeepAnchor);
                    cursor.mergeCharFormat(codeFmt);
                }
            }
            if (!linkRanges.isEmpty()) {
                QTextCharFormat linkFmt;
                linkFmt.setForeground(QColor(c.accent));
                for (const auto &range : linkRanges) {
                    cursor.setPosition(range.first);
                    cursor.setPosition(range.first + range.second, QTextCursor::KeepAnchor);
                    cursor.mergeCharFormat(linkFmt);
                }
            }
        }
        edits.endEditBlock();

        const int w = viewport() && viewport()->width() > 120 ? viewport()->width() : qMax(120, width());
        if (w > 120)
            document()->setTextWidth(double(w));
        fitContent();
    }

    void fitContent() {
        const int target = qMax(48, qCeil(document()->documentLayout()->documentSize().height()) + 4);
        if (minimumHeight() != target || maximumHeight() != target) {
            setFixedHeight(target);
            updateGeometry();
        }
    }

    QString rawMarkdown_;
};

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
            auto *notes = new ChangelogNotesView(rowCard);
            notes->setObjectName(QStringLiteral("changelogRowBody_") + entry.tag);
            notes->setProperty("changelogNotes", true);
            const QString bodyMd = entry.summaryMarkdown.isEmpty()
                                       ? quesail::trText(QStringLiteral("该版本暂无详细说明。"))
                                       : stripRedundantVersionHeading(entry.summaryMarkdown, entry.version, entry.tag);
            notes->setReleaseMarkdown(bodyMd);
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
        "QFrame#updateChangelogRow, QFrame#updateChangelogEmptyCard { background: %2; border: 1px solid %3; border-radius: 3px; }"
        "QToolButton[changelogToggle=\"true\"] { border: none; background: transparent; padding: 0; }"
        "QLabel#changelogVerPill { background: %5; color: %1; border-radius: 2px; padding: 2px 10px; font-weight: 600; font-size: 12px; }"
        "QLabel#changelogNewPill { background: %6; color: %7; border-radius: 2px; padding: 2px 8px; font-weight: 700; font-size: 11px; }"
        "QLabel#changelogBetaPill { background: %8; color: %9; border-radius: 2px; padding: 2px 8px; font-weight: 600; font-size: 11px; }"
        "QLabel#changelogChevron { color: %4; font-size: 14px; }"
        "QTextBrowser[changelogNotes=\"true\"] { background: %5; color: %1; border-radius: 2px; padding: 0px; }"
        "QScrollArea#updateChangelogScroll, QScrollArea#updateChangelogScroll > QWidget, QWidget#updateChangelogListHost { background: transparent; border: none; }")
                      .arg(c.textPrimary, c.bgSurface, c.borderSubtle, c.textSecondary,
                           c.bgSubtle, c.accent, c.menuPopupSelectedFg,
                           c.badgeStagingBg, c.badgeStagingFg));
    const auto browsers = findChildren<QTextBrowser *>();
    for (auto *tb : browsers) {
        if (auto *notes = dynamic_cast<ChangelogNotesView *>(tb))
            notes->applyTheme();
    }
    if (auto *iconLbl = findChild<QLabel *>(QStringLiteral("updateChangelogEmptyIcon"))) {
        const bool isErr = iconLbl->property("isError").toBool();
        iconLbl->setPixmap(quesail::ui::quickActionIcon(
                               isErr ? quesail::ui::QuickActionIcon::Info : quesail::ui::QuickActionIcon::Document,
                               false, QColor(isErr ? c.warning : c.textMuted))
                               .pixmap(24, 24));
    }
}

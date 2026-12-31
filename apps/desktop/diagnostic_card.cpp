#include "chrome_buttons.hpp"
#include "quesail/ui_theme.hpp"
#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScreen>
#include <QSizePolicy>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::ui {
namespace {

int longestLineWidth(const QFontMetrics &metrics, const QString &text) {
    int maxW = 0;
    int start = 0;
    const int n = int(text.size());
    while (start <= n) {
        const int nl = text.indexOf(QLatin1Char('\n'), start);
        const int len = (nl < 0 ? n : nl) - start;
        if (len > 0)
            maxW = qMax(maxW, metrics.horizontalAdvance(text.mid(start, qMin(len, 240))));
        if (nl < 0)
            break;
        start = nl + 1;
    }
    return maxW;
}

int computeAdaptiveCardWidth(const QWidget *card, const QRect &caret,
                             const QString &titleText, const QString &subtitleText,
                             const QString &metaText, const QString &bodyText,
                             const QString &footerText, int fixBarWidth,
                             const QToolButton *locateBtn, const QPushButton *copyBtn,
                             int minW, int maxW) {
    auto *screen = QGuiApplication::screenAt(caret.center());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    const int cap = qMin(maxW, screen ? screen->availableGeometry().width() - 32 : maxW);
    const int floorW = qMin(minW, cap);

    constexpr int kHorizontalMargins = 28; // 14 left + 14 right
    constexpr int kFooterSpacing = 12;
    QFont titleFont = card->font();
    titleFont.setPixelSize(13);
    titleFont.setWeight(QFont::DemiBold);
    QFont bodyFont = card->font();
    bodyFont.setPixelSize(12);
    QFont footerFont = card->font();
    footerFont.setPixelSize(11);

    const QFontMetrics titleFm(titleFont);
    const QFontMetrics bodyFm(bodyFont);
    const QFontMetrics footerFm(footerFont);

    int desired = titleFm.horizontalAdvance(titleText) + kHorizontalMargins + 8;
    if (!subtitleText.isEmpty())
        desired = qMax(desired, longestLineWidth(bodyFm, subtitleText) + kHorizontalMargins + 4);
    if (!metaText.isEmpty())
        desired = qMax(desired, longestLineWidth(footerFm, metaText) + kHorizontalMargins + 4);
    if (!bodyText.isEmpty())
        desired = qMax(desired, longestLineWidth(bodyFm, bodyText.left(1600)) + kHorizontalMargins + 6);
    if (fixBarWidth > 0)
        desired = qMax(desired, fixBarWidth + kHorizontalMargins);

    int buttonsW = 0;
    if (locateBtn && !locateBtn->isHidden())
        buttonsW += locateBtn->sizeHint().width() + 6;
    if (copyBtn)
        buttonsW += copyBtn->sizeHint().width();
    const int footerW = footerText.isEmpty() ? 0 : footerFm.horizontalAdvance(footerText) + kFooterSpacing;
    desired = qMax(desired, footerW + buttonsW + kHorizontalMargins + 6);

    return qBound(floorW, desired, cap);
}

} // namespace

bool placeEditorHint(QWidget *hint, const QRect &caret, int gap) {
    auto *screen = QGuiApplication::screenAt(caret.center());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen)
        return false;
    const auto available = screen->availableGeometry().adjusted(8, 8, -8, -8);
    const int below = qMax(0, available.bottom() - caret.bottom() - gap);
    const int above = qMax(0, caret.top() - gap - available.top());
    const bool down = below >= hint->height() || below >= above;
    const int room = down ? below : above;
    if (room < 28) {
        hint->hide();
        return false;
    }
    hint->resize(qMin(hint->width(), available.width()), qMin(hint->height(), room));
    const int x = qBound(available.left(), caret.left(), qMax(available.left(), available.right() - hint->width() + 1));
    const int y = down ? caret.bottom() + gap + 1 : caret.top() - gap - hint->height();
    hint->move(x, y);
    return true;
}

DiagnosticCard::DiagnosticCard(QWidget *owner) : PopupSurface(owner, Qt::Tool | Qt::WindowDoesNotAcceptFocus) {
    setObjectName("sqlDiagnosticCard");
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_ShowWithoutActivating);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 11, 14, 10);
    layout->setSpacing(6);

    title_ = new QLabel(this);
    title_->setObjectName("diagnosticCardTitle");
    subtitle_ = new QLabel(this);
    subtitle_->setObjectName("diagnosticCardSubtitle");
    subtitle_->setWordWrap(true);
    subtitle_->setProperty("i18nSkip", true);
    meta_ = new QLabel(this);
    meta_->setObjectName("diagnosticCardMeta");
    meta_->setWordWrap(true);
    meta_->setProperty("i18nSkip", true);
    tableFrame_ = new QFrame(this);
    tableFrame_->setObjectName("diagnosticCardTable");
    tableLayout_ = new QGridLayout(tableFrame_);
    tableLayout_->setContentsMargins(0, 0, 0, 0);
    tableLayout_->setHorizontalSpacing(0);
    tableLayout_->setVerticalSpacing(0);
    body_ = new QLabel(this);
    body_->setObjectName("diagnosticCardBody");
    body_->setWordWrap(true);

    for (auto *label : {title_, subtitle_, meta_}) {
        label->setTextFormat(Qt::PlainText);
        layout->addWidget(label);
    }
    subtitle_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    meta_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    subtitle_->hide();
    meta_->hide();
    layout->addWidget(tableFrame_);
    tableFrame_->hide();
    body_->setTextFormat(Qt::PlainText);
    body_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(body_);

    fixBar_ = new QWidget(this);
    fixBar_->setObjectName("diagnosticQuickFixBar");
    fixLayout_ = new QHBoxLayout(fixBar_);
    fixLayout_->setContentsMargins(0, 2, 0, 0);
    fixLayout_->setSpacing(6);
    fixBar_->hide();
    layout->addWidget(fixBar_);

    footerDivider_ = new QFrame(this);
    footerDivider_->setObjectName("diagnosticCardDivider");
    footerDivider_->setFixedHeight(1);
    layout->addWidget(footerDivider_);

    auto *actionsRow = new QHBoxLayout();
    actionsRow->setContentsMargins(0, 2, 0, 0);
    actionsRow->setSpacing(6);

    footer_ = new QLabel(this);
    footer_->setObjectName("diagnosticCardFooter");
    footer_->setTextFormat(Qt::PlainText);
    footer_->setWordWrap(true);
    footer_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    footer_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    actionsRow->addWidget(footer_, 1);

    footerSpacer_ = new QWidget(this);
    footerSpacer_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    footerSpacer_->hide();
    actionsRow->addWidget(footerSpacer_, 1);

    locateBtn_ = new QToolButton(this);
    locateBtn_->setObjectName("locateSqlObject");
    locateBtn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    locateBtn_->setText(quesail::trText(QStringLiteral("定位")));
    locateBtn_->setIconSize(QSize(16, 16));
    locateBtn_->setAutoRaise(false);
    locateBtn_->setFocusPolicy(Qt::NoFocus);
    locateBtn_->setCursor(Qt::PointingHandCursor);
    locateBtn_->setToolTip(quesail::trText(QStringLiteral("在左侧导航中定位")));
    locateBtn_->hide();
    connect(locateBtn_, &QToolButton::clicked, this, [this] {
        auto cb = locateCallback_;
        hide();
        if (cb)
            cb();
    });
    actionsRow->addWidget(locateBtn_, 0, Qt::AlignVCenter);

    copyBtn_ = new QPushButton(quesail::trText(QStringLiteral("复制详情")), this);
    copyBtn_->setObjectName("copySqlDiagnostic");
    copyBtn_->setIconSize(QSize(15, 15));
    copyBtn_->setFocusPolicy(Qt::NoFocus);
    copyBtn_->setCursor(Qt::PointingHandCursor);
    connect(copyBtn_, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(fullMessage_); });
    actionsRow->addWidget(copyBtn_, 0, Qt::AlignVCenter);

    layout->addLayout(actionsRow);
    applyCardTheme();
    expiry_.setSingleShot(true);
    connect(&expiry_, &QTimer::timeout, this, &QWidget::hide);
}

void DiagnosticCard::clearTableLayout() {
    if (!tableLayout_)
        return;
    while (QLayoutItem *item = tableLayout_->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }
}

void DiagnosticCard::clearFixBar() {
    if (!fixBar_ || !fixLayout_)
        return;
    while (QLayoutItem *item = fixLayout_->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }
    fixBar_->hide();
}

void DiagnosticCard::applyCardTheme() {
    const auto &c = activeThemeSpec().colors;
    if (locateBtn_)
        locateBtn_->setIcon(quickActionIcon(QuickActionIcon::Locate, false, QColor(c.accent)));
    if (copyBtn_)
        copyBtn_->setIcon(quickActionIcon(QuickActionIcon::Copy, false, QColor(c.textSecondary)));
    const QString sig = c.textPrimary + QLatin1Char('|') + c.textSecondary + QLatin1Char('|') +
                        c.textMuted + QLatin1Char('|') + c.bgSubtle + QLatin1Char('|') +
                        c.borderSubtle + QLatin1Char('|') + c.accent + QLatin1Char('|') +
                        c.bgHover + QLatin1Char('|') + c.border;
    if (appliedThemeSig_ == sig)
        return;
    appliedThemeSig_ = sig;
    setStyleSheet(QStringLiteral(
                      "QLabel{background:transparent;border:0;color:%1;font-size:12px;}"
                      "QLabel#diagnosticCardTitle{font-size:13px;font-weight:600;}"
                      "QLabel#diagnosticCardSubtitle{color:%2;font-size:12px;}"
                      "QLabel#diagnosticCardMeta{color:%6;font-size:11px;font-weight:600;}"
                      "QLabel#diagnosticCardFooter{color:%3;font-size:11px;}"
                      "QFrame#diagnosticCardDivider{background:%5;border:0;}"
                      "QFrame#diagnosticCardTable{background:transparent;border:1px solid %5;border-radius:2px;}"
                      "QLabel[tableHeader=\"true\"]{background:%4;color:%2;font-size:11px;font-weight:600;padding:5px 10px;border:0;border-bottom:1px solid %5;}"
                      "QLabel[tableHeaderFirst=\"true\"]{border-top-left-radius:3px;}"
                      "QLabel[tableHeaderLast=\"true\"]{border-top-right-radius:3px;}"
                      "QLabel[tableCell=\"true\"]{background:transparent;border:0;border-bottom:1px solid %5;padding:4px 10px;font-size:11px;}"
                      "QLabel[tableCellLastRow=\"true\"]{background:transparent;border:0;border-bottom:1px solid transparent;padding:4px 10px;font-size:11px;}"
                      "QWidget[tablePkCell=\"true\"]{background:transparent;border:0;border-bottom:1px solid %5;padding:0px;}"
                      "QWidget[tablePkCellLastRow=\"true\"]{background:transparent;border:0;border-bottom:1px solid transparent;padding:0px;}"
                      "QLabel[tableCellMuted=\"true\"]{color:%2;}"
                      "QLabel[tableCellPk=\"true\"]{color:%1;font-weight:600;padding:0px;border:0;font-size:11px;}"
                      "QLabel[tablePkBadge=\"true\"]{color:%6;border:1px solid %6;border-radius:3px;padding:0px 4px;font-size:10px;font-weight:600;}"
                      "QToolButton#locateSqlObject{background:%4;color:%1;border:1px solid %5;border-radius:3px;padding:3px 9px;min-height:22px;font-size:12px;font-weight:500;}"
                      "QToolButton#locateSqlObject:hover{background:%7;border-color:%6;color:%6;}"
                      "QPushButton#copySqlDiagnostic{background:transparent;color:%2;border:1px solid %5;border-radius:3px;padding:3px 9px;min-height:22px;font-size:12px;}"
                      "QPushButton#copySqlDiagnostic:hover{background:%7;border-color:%8;color:%1;}")
                      .arg(c.textPrimary, c.textSecondary, c.textMuted, c.bgSubtle,
                           c.borderSubtle, c.accent, c.bgHover, c.border));
}

void DiagnosticCard::present(const QString &title, const QString &body, const QString &footer, bool error,
                             const QRect &caret, const QVector<QPair<QString, std::function<void()>>> &fixes,
                             std::function<void()> onLocate) {
    applyCardTheme();
    locateCallback_ = std::move(onLocate);
    if (locateBtn_)
        locateBtn_->setVisible(bool(locateCallback_));
    const auto &c = activeThemeSpec().colors;
    const bool neutralSymbolHover = !error && bool(locateCallback_);
    const QString titleColor = error ? c.danger : (neutralSymbolHover ? c.textPrimary : c.warning);
    title_->setProperty("i18nSkip", neutralSymbolHover);
    const QString heading = error ? QString::fromUtf8("●  ") + title
                                  : (neutralSymbolHover ? title : QString::fromUtf8("ℹ  ") + title);
    title_->setText(heading);
    if (appliedTitleColor_ != titleColor) {
        appliedTitleColor_ = titleColor;
        title_->setStyleSheet(QStringLiteral("color:%1").arg(titleColor));
    }
    subtitle_->clear();
    subtitle_->hide();
    meta_->clear();
    meta_->hide();
    clearTableLayout();
    tableFrame_->hide();
    fullMessage_ = body.left(32768);
    const QString shownBody = body.size() <= 1600 ? body : body.left(1600) + QChar(0x2026);
    body_->setText(shownBody);
    body_->setVisible(!shownBody.isEmpty());
    footer_->setText(footer);
    const bool hasFooter = !footer.isEmpty();
    footer_->setVisible(hasFooter);
    if (footerSpacer_)
        footerSpacer_->setVisible(!hasFooter);
    clearFixBar();
    int fixBarWidth = 0;
    if (fixBar_ && fixLayout_) {
        const int maxFixes = qMin(fixes.size(), 3);
        for (int i = 0; i < maxFixes; ++i) {
            auto *btn = new QPushButton(fixes.at(i).first, fixBar_);
            btn->setFocusPolicy(Qt::NoFocus);
            btn->setProperty("i18nSkip", true);
            const auto cb = fixes.at(i).second;
            connect(btn, &QPushButton::clicked, this, [this, cb] {
                hide();
                if (cb)
                    cb();
            });
            fixLayout_->addWidget(btn);
            fixBarWidth += btn->sizeHint().width() + (i > 0 ? 6 : 0);
        }
        fixLayout_->addStretch(1);
        fixBar_->setVisible(maxFixes > 0);
    }
    const int width = computeAdaptiveCardWidth(this, caret, heading, {}, {}, shownBody, footer,
                                               fixBarWidth, locateBtn_, copyBtn_, 300, 440);
    setFixedWidth(width);
    adjustSize();
    if (placeEditorHint(this, caret, 10)) {
        show();
        expiry_.start(12000);
    }
}

void DiagnosticCard::presentObject(const ObjectPreview &preview, const QRect &caret) {
    applyCardTheme();
    locateCallback_ = preview.onLocate;
    if (locateBtn_)
        locateBtn_->setVisible(bool(locateCallback_));
    const auto &c = activeThemeSpec().colors;
    title_->setProperty("i18nSkip", true);
    title_->setText(preview.title);
    if (appliedTitleColor_ != c.textPrimary) {
        appliedTitleColor_ = c.textPrimary;
        title_->setStyleSheet(QStringLiteral("color:%1").arg(c.textPrimary));
    }
    subtitle_->setText(preview.comment);
    subtitle_->setVisible(!preview.comment.isEmpty());
    QString metaText;
    if (!preview.metaLine.isEmpty()) {
        metaText = preview.metaLine;
        meta_->setText(metaText);
        meta_->show();
    } else if (!preview.primaryKey.isEmpty()) {
        metaText = quesail::trText(QStringLiteral("主键")) + QStringLiteral("：") +
                   preview.primaryKey.join(QStringLiteral(", "));
        meta_->setText(metaText);
        meta_->show();
    } else {
        meta_->clear();
        meta_->hide();
    }
    clearTableLayout();
    if (!preview.columns.isEmpty()) {
        const QString headers[3] = {
            quesail::trText(QStringLiteral("字段名")),
            quesail::trText(QStringLiteral("类型")),
            quesail::trText(QStringLiteral("注释"))
        };
        for (int colIdx = 0; colIdx < 3; ++colIdx) {
            auto *hdr = new QLabel(headers[colIdx], tableFrame_);
            hdr->setTextFormat(Qt::PlainText);
            hdr->setIndent(0);
            hdr->setMargin(0);
            hdr->setProperty("tableHeader", true);
            if (colIdx == 0)
                hdr->setProperty("tableHeaderFirst", true);
            else if (colIdx == 2)
                hdr->setProperty("tableHeaderLast", true);
            hdr->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            tableLayout_->addWidget(hdr, 0, colIdx);
        }
        const int rowCount = preview.columns.size();
        for (int i = 0; i < rowCount; ++i) {
            const auto &col = preview.columns.at(i);
            const bool isLast = (i + 1 == rowCount);
            const char *rowProp = isLast ? "tableCellLastRow" : "tableCell";
            const char *pkRowProp = isLast ? "tablePkCellLastRow" : "tablePkCell";
            if (col.primaryKey) {
                auto *cell = new QWidget(tableFrame_);
                cell->setAttribute(Qt::WA_StyledBackground, true);
                cell->setProperty(pkRowProp, true);
                auto *rowLayout = new QHBoxLayout(cell);
                rowLayout->setContentsMargins(10, 4, 10, 4);
                rowLayout->setSpacing(5);
                auto *nameLbl = new QLabel(col.name, cell);
                nameLbl->setTextFormat(Qt::PlainText);
                nameLbl->setIndent(0);
                nameLbl->setMargin(0);
                nameLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
                nameLbl->setProperty("i18nSkip", true);
                nameLbl->setProperty("tableCellPk", true);
                auto *pkBadge = new QLabel(QStringLiteral("PK"), cell);
                pkBadge->setTextFormat(Qt::PlainText);
                pkBadge->setIndent(0);
                pkBadge->setMargin(0);
                pkBadge->setProperty("i18nSkip", true);
                pkBadge->setProperty("tablePkBadge", true);
                rowLayout->addWidget(nameLbl);
                rowLayout->addWidget(pkBadge);
                rowLayout->addStretch(1);
                tableLayout_->addWidget(cell, i + 1, 0);
            } else {
                auto *nameLbl = new QLabel(col.name, tableFrame_);
                nameLbl->setTextFormat(Qt::PlainText);
                nameLbl->setIndent(0);
                nameLbl->setMargin(0);
                nameLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
                nameLbl->setProperty("i18nSkip", true);
                nameLbl->setProperty(rowProp, true);
                nameLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
                tableLayout_->addWidget(nameLbl, i + 1, 0);
            }
            auto *typeLbl = new QLabel(col.type.isEmpty() ? QStringLiteral("-") : col.type, tableFrame_);
            typeLbl->setTextFormat(Qt::PlainText);
            typeLbl->setIndent(0);
            typeLbl->setMargin(0);
            typeLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
            typeLbl->setProperty("i18nSkip", true);
            typeLbl->setProperty(rowProp, true);
            typeLbl->setProperty("tableCellMuted", true);
            typeLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            tableLayout_->addWidget(typeLbl, i + 1, 1);

            auto *commentLbl = new QLabel(col.comment, tableFrame_);
            commentLbl->setTextFormat(Qt::PlainText);
            commentLbl->setIndent(0);
            commentLbl->setMargin(0);
            commentLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
            commentLbl->setWordWrap(true);
            commentLbl->setProperty("i18nSkip", true);
            commentLbl->setProperty(rowProp, true);
            commentLbl->setProperty("tableCellMuted", true);
            commentLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            tableLayout_->addWidget(commentLbl, i + 1, 2);
        }
        tableLayout_->setColumnStretch(0, 0);
        tableLayout_->setColumnStretch(1, 0);
        tableLayout_->setColumnStretch(2, 1);
        tableFrame_->show();
    } else {
        tableFrame_->hide();
    }
    fullMessage_ = preview.copyText.left(32768);
    const QString shownBody = preview.body.size() <= 1600 ? preview.body : preview.body.left(1600) + QChar(0x2026);
    body_->setText(shownBody);
    body_->setVisible(!shownBody.isEmpty());
    footer_->setText(preview.footer);
    const bool hasFooter = !preview.footer.isEmpty();
    footer_->setVisible(hasFooter);
    if (footerSpacer_)
        footerSpacer_->setVisible(!hasFooter);
    clearFixBar();

    int width = 0;
    if (preview.columns.isEmpty()) {
        width = computeAdaptiveCardWidth(this, caret, preview.title, preview.comment, metaText,
                                         shownBody, preview.footer, 0, locateBtn_, copyBtn_, 300, 460);
    } else {
        auto *screen = QGuiApplication::screenAt(caret.center());
        if (!screen)
            screen = QGuiApplication::primaryScreen();
        const int cap = qMin(560, screen ? screen->availableGeometry().width() - 32 : 560);
        width = qMax(qMin(360, cap), cap);
    }
    setFixedWidth(width);
    adjustSize();
    if (placeEditorHint(this, caret, 10)) {
        show();
        expiry_.start(12000);
    }
}

void DiagnosticCard::leaveEditor() {
    if (isVisible() && !underMouse())
        expiry_.start(450);
}

bool DiagnosticCard::event(QEvent *event) {
    if (event->type() == QEvent::Enter)
        expiry_.stop();
    if (event->type() == QEvent::Leave)
        expiry_.start(450);
    return QFrame::event(event);
}

void DiagnosticCard::changeEvent(QEvent *event) {
    PopupSurface::changeEvent(event);
    if (event && (event->type() == QEvent::ApplicationPaletteChange ||
                  event->type() == QEvent::PaletteChange)) {
        applyCardTheme();
        update();
    }
}

} // namespace quesail::ui

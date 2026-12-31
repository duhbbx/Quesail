#include "editor_completion_popup.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/completion_match.hpp"
#include "popup_surface.hpp"
#include "sql_i18n_adapter.hpp"

#include <QAbstractItemModel>
#include <QApplication>
#include <QEvent>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <cmath>

namespace {

struct KindBadgeStyle {
    const char *glyph;
    QColor fill;
    QColor border;
    QColor text;
};

KindBadgeStyle badgeStyleForKind(const QString &kind) {
    const auto &c = quesail::activeThemeSpec().colors;
    const auto badge = [&](const char *glyph, const QString &bg, const QString &border, const QString &fg) -> KindBadgeStyle {
        return {glyph, QColor(bg), QColor(border), QColor(fg)};
    };
    if (kind == QLatin1String("table") || kind == QLatin1String("tableGroup"))
        return badge("T", c.accentSoft, c.accentBorder, c.accentText);
    if (kind == QLatin1String("view") || kind == QLatin1String("materializedView"))
        return badge("V", c.badgeDevBg, c.badgeDevFg, c.badgeDevFg);
    if (kind == QLatin1String("column"))
        return badge("C", c.badgeDevBg, c.badgeDevFg, c.badgeDevFg);
    if (kind == QLatin1String("keyword"))
        return badge("K", c.accentSoft, c.accentBorder, c.accentText);
    if (kind == QLatin1String("function"))
        return badge("f", c.badgeProdBg, c.badgeProdFg, c.badgeProdFg);
    if (kind == QLatin1String("procedure") || kind == QLatin1String("package"))
        return badge("P", c.badgeProdBg, c.badgeProdFg, c.badgeProdFg);
    if (kind == QLatin1String("snippet"))
        return badge("S", c.badgeTestBg, c.badgeTestFg, c.badgeTestFg);
    if (kind == QLatin1String("schema") || kind == QLatin1String("database"))
        return badge("D", c.bgSubtle, c.border, c.textSecondary);
    if (kind == QLatin1String("alias") || kind == QLatin1String("cursor"))
        return badge("A", c.badgeStagingBg, c.badgeStagingFg, c.badgeStagingFg);
    if (kind == QLatin1String("variable"))
        return badge("$", c.badgeStagingBg, c.badgeStagingFg, c.badgeStagingFg);
    if (kind == QLatin1String("parameter"))
        return badge("@", c.badgeStagingBg, c.badgeStagingFg, c.badgeStagingFg);
    if (kind == QLatin1String("type"))
        return badge("T", c.badgeDevBg, c.badgeDevFg, c.badgeDevFg);
    if (kind == QLatin1String("sequence"))
        return badge("N", c.badgeDevBg, c.badgeDevFg, c.badgeDevFg);
    if (kind == QLatin1String("index"))
        return badge("I", c.bgSubtle, c.border, c.textSecondary);
    if (kind == QLatin1String("trigger") || kind == QLatin1String("event"))
        return badge("E", c.bgSubtle, c.border, c.textSecondary);
    return badge("#", c.bgSubtle, c.border, c.textSecondary);
}

QVector<bool> computeMatchedChars(const QString &label, const QString &prefix) {
    if (label.isEmpty() || prefix.isEmpty())
        return {};
    QVector<bool> matched(label.size(), false);
    if (label.startsWith(prefix, Qt::CaseInsensitive)) {
        const int count = qMin(label.size(), prefix.size());
        for (int i = 0; i < count; ++i)
            matched[i] = true;
        return matched;
    }
    const int lastDot = label.lastIndexOf(QLatin1Char('.'));
    const int partStart = lastDot >= 0 ? lastDot + 1 : 0;
    if (lastDot >= 0 && QStringView(label).mid(partStart).startsWith(prefix, Qt::CaseInsensitive)) {
        const int count = qMin(label.size() - partStart, prefix.size());
        for (int i = 0; i < count; ++i)
            matched[partStart + i] = true;
        return matched;
    }
    // Fuzzy subsequence match (ignoring underscores in needle, matching SQL compiler fuzzyPenalty).
    QString needle;
    needle.reserve(prefix.size());
    for (const QChar ch : prefix) {
        if (ch != QLatin1Char('_'))
            needle.append(ch.toUpper());
    }
    // Use the compiler's word boundaries instead of highlighting an earlier
    // occurrence in the middle of a word. These positions are ASCII offsets
    // relative to the last component, after any Unicode owner.
    if (needle.size() > 1) {
        namespace sc = quesail::sql::compiler;
        std::vector<std::size_t> positions;
        const auto spelling = label.mid(partStart).toStdString();
        const auto key = needle.toStdString();
        if (sc::matchIdentifierWordPrefixes(spelling, key, &positions) ||
            sc::matchIdentifierInitials(spelling, key, &positions) != sc::InitialsMatch::None) {
            for (const auto pos : positions)
                matched[partStart + int(pos)] = true;
            return matched;
        }
    }
    const int subAt = label.indexOf(prefix, partStart, Qt::CaseInsensitive);
    if (subAt >= 0) {
        const int count = qMin(label.size() - subAt, prefix.size());
        for (int i = 0; i < count; ++i)
            matched[subAt + i] = true;
        return matched;
    }
    if (needle.isEmpty())
        return {};
    int needlePos = 0;
    for (int i = partStart; i < label.size() && needlePos < needle.size(); ++i) {
        if (label.at(i).toUpper() == needle.at(needlePos)) {
            matched[i] = true;
            ++needlePos;
        }
    }
    if (needlePos == needle.size())
        return matched;
    if (partStart > 0) {
        std::fill(matched.begin(), matched.end(), false);
        needlePos = 0;
        for (int i = 0; i < label.size() && needlePos < needle.size(); ++i) {
            if (label.at(i).toUpper() == needle.at(needlePos)) {
                matched[i] = true;
                ++needlePos;
            }
        }
        if (needlePos == needle.size())
            return matched;
    }
    return {};
}

int completionNameWidth(const QString &label, const QFontMetrics &normal, const QFontMetrics &bold) {
    return qMax(normal.horizontalAdvance(label), bold.horizontalAdvance(label)) + 4;
}

int measuredTextAdvance(const QFont &font, const QString &text, QPaintDevice *device = nullptr) {
    if (text.isEmpty()) return 0;
    const QFontMetricsF fm = device ? QFontMetricsF(font, device) : QFontMetricsF(font);
    return int(std::ceil(fm.horizontalAdvance(text))) + 4;
}

class CompletionRowDelegate final : public QStyledItemDelegate {
public:
    explicit CompletionRowDelegate(SqlCompletionPopup *popup)
        : QStyledItemDelegate(popup), popup_(popup) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        Q_UNUSED(option);
        Q_UNUSED(index);
        const QFontMetrics metrics(popup_->sqlFont());
        return {220, qMax(28, metrics.height() + 10)};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override {
        const QRect row = option.rect.adjusted(2, 1, -2, -1);
        if (row.width() <= 0 || row.height() <= 0)
            return;

        const auto &c = quesail::activeThemeSpec().colors;
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool hovered = !selected && option.state.testFlag(QStyle::State_MouseOver);

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);

        if (selected || hovered) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(selected ? c.accentSoft : c.bgHover));
            painter->drawRoundedRect(row, 2, 2);
        }
        if (selected) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(c.accent));
            painter->drawRoundedRect(QRectF(row.left() + 2, row.top() + 5, 3, row.height() - 10), 1.5, 1.5);
        }

        const int centerY = row.center().y();
        const int badgeSize = 18;
        const int badgeLeft = row.left() + 9;
        const QRect badgeRect(badgeLeft, centerY - badgeSize / 2, badgeSize, badgeSize);
        const QString kind = index.data(CompletionKindRole).toString();
        const auto badge = badgeStyleForKind(kind);

        painter->setPen(QPen(badge.border, 1.0));
        painter->setBrush(badge.fill);
        painter->drawRoundedRect(QRectF(badgeRect).adjusted(0.5, 0.5, -0.5, -0.5), 2, 2);

        QFont badgeFont = popup_->font();
        badgeFont.setPixelSize(11);
        badgeFont.setWeight(QFont::DemiBold);
        painter->setFont(badgeFont);
        painter->setPen(badge.text);
        painter->drawText(badgeRect, Qt::AlignCenter, QString::fromLatin1(badge.glyph));

        const int contentLeft = badgeRect.right() + 9;
        int contentRight = row.right() - 8;

        const QString label = index.data(Qt::DisplayRole).toString();
        const QFont baseSqlFont = popup_->sqlFont();
        QFont boldSqlFont = baseSqlFont;
        boldSqlFont.setWeight(QFont::Bold);
        const QFontMetrics sqlMetrics(baseSqlFont);
        const QFontMetrics boldMetrics(boldSqlFont);

        // The name identifies the candidate. Both the tag and the description
        // are optional and may only occupy space left after the full name.
        const int nameWidth = completionNameWidth(label, sqlMetrics, boldMetrics);
        const QString kindLabel = index.data(CompletionKindLabelRole).toString();
        if (!kindLabel.isEmpty() && contentRight - contentLeft > nameWidth + 8) {
            QFont tagFont = popup_->font();
            tagFont.setPixelSize(10);
            tagFont.setWeight(QFont::Medium);
            const int tagWidth = measuredTextAdvance(tagFont, kindLabel, painter->device()) + 10;
            if (tagWidth + 8 + nameWidth <= contentRight - contentLeft) {
                const int tagHeight = 18;
                const QRect tagRect(contentRight - tagWidth, centerY - tagHeight / 2, tagWidth, tagHeight);
                painter->setPen(Qt::NoPen);
                painter->setBrush(QColor(selected ? c.accentSoft : c.bgSubtle));
                painter->drawRoundedRect(tagRect, 2, 2);
                painter->setFont(tagFont);
                painter->setPen(QColor(selected ? c.accentText : c.textMuted));
                painter->drawText(tagRect, Qt::AlignCenter, kindLabel);
                contentRight = tagRect.left() - 8;
            }
        }

        const QString detailRaw = quesail::desktop::localizeCompletionDetail(
            index.data(CompletionDetailRole).toString().simplified());
        const QString commentRaw = index.data(CompletionCommentRole).toString().simplified();
        const QString sep = QStringLiteral(" · ");
        const QString secondary = !commentRaw.isEmpty() && !detailRaw.isEmpty()
            ? commentRaw + sep + detailRaw
            : (!commentRaw.isEmpty() ? commentRaw : detailRaw);

        const int availableWidth = qMax(0, contentRight - contentLeft);
        int labelWidth = availableWidth;

        // Reserve space for secondary metadata if there is sufficient room alongside the label.
        if (!secondary.isEmpty() && availableWidth > 140) {
            QFont detailFont = popup_->font();
            detailFont.setPixelSize(11);
            const QFontMetrics detailMetrics(detailFont, painter->device());
            const int maxDetailWidth = availableWidth - qMax(80, nameWidth) - 10;
            if (maxDetailWidth >= 48) {
                painter->setFont(detailFont);
                const QColor commentColor(selected ? c.textSelected : c.textSecondary);
                const QColor detailColor(selected ? c.textSecondary : c.textMuted);
                if (!commentRaw.isEmpty() && !detailRaw.isEmpty()) {
                    const QString sepDetailText = sep + detailRaw;
                    const int sepDetailWidth = measuredTextAdvance(detailFont, sepDetailText, painter->device());
                    const int totalWidth = measuredTextAdvance(detailFont, secondary, painter->device());
                    if (totalWidth <= maxDetailWidth) {
                        painter->setPen(detailColor);
                        painter->drawText(QRect(contentRight - sepDetailWidth, row.top(), sepDetailWidth, row.height()),
                                          Qt::AlignRight | Qt::AlignVCenter, sepDetailText);
                        const int commentWidth = totalWidth - sepDetailWidth;
                        painter->setPen(commentColor);
                        painter->drawText(QRect(contentRight - totalWidth, row.top(), commentWidth, row.height()),
                                          Qt::AlignRight | Qt::AlignVCenter, commentRaw);
                        labelWidth = qMax(0, contentRight - totalWidth - 10 - contentLeft);
                    } else if (sepDetailWidth < maxDetailWidth - 36) {
                        painter->setPen(detailColor);
                        painter->drawText(QRect(contentRight - sepDetailWidth, row.top(), sepDetailWidth, row.height()),
                                          Qt::AlignRight | Qt::AlignVCenter, sepDetailText);
                        const int commentAvail = maxDetailWidth - sepDetailWidth;
                        painter->setPen(commentColor);
                        painter->drawText(QRect(contentRight - maxDetailWidth, row.top(), commentAvail, row.height()),
                                          Qt::AlignRight | Qt::AlignVCenter,
                                          detailMetrics.elidedText(commentRaw, Qt::ElideRight, commentAvail));
                        labelWidth = qMax(0, contentRight - maxDetailWidth - 10 - contentLeft);
                    } else {
                        painter->setPen(detailColor);
                        painter->drawText(QRect(contentRight - maxDetailWidth, row.top(), maxDetailWidth, row.height()),
                                          Qt::AlignRight | Qt::AlignVCenter,
                                          detailMetrics.elidedText(secondary, Qt::ElideRight, maxDetailWidth));
                        labelWidth = qMax(0, contentRight - maxDetailWidth - 10 - contentLeft);
                    }
                } else {
                    const int neededWidth = measuredTextAdvance(detailFont, secondary, painter->device());
                    painter->setPen(!commentRaw.isEmpty() ? commentColor : detailColor);
                    if (neededWidth <= maxDetailWidth) {
                        painter->drawText(QRect(contentRight - neededWidth, row.top(), neededWidth, row.height()),
                                          Qt::AlignRight | Qt::AlignVCenter, secondary);
                        labelWidth = qMax(0, contentRight - neededWidth - 10 - contentLeft);
                    } else {
                        painter->drawText(QRect(contentRight - maxDetailWidth, row.top(), maxDetailWidth, row.height()),
                                          Qt::AlignRight | Qt::AlignVCenter,
                                          detailMetrics.elidedText(secondary, Qt::ElideRight, maxDetailWidth));
                        labelWidth = qMax(0, contentRight - maxDetailWidth - 10 - contentLeft);
                    }
                }
            }
        }

        if (labelWidth > 0 && !label.isEmpty()) {
            const QString prefix = index.data(CompletionMatchPrefixRole).toString();
            const QVector<bool> matched = computeMatchedChars(label, prefix);
            const auto &metrics = matched.isEmpty() ? sqlMetrics : boldMetrics;
            const QString drawn = metrics.elidedText(label, Qt::ElideRight, labelWidth);
            painter->setClipRect(QRect(contentLeft, row.top(), labelWidth, row.height()), Qt::IntersectClip);
            const bool elided = drawn != label;
            const int matchLimit = elided ? qMax(0, int(drawn.size()) - 1) : int(drawn.size());

            const QColor normalColor(selected ? c.textSelected : c.textPrimary);
            const QColor matchColor(c.accentText);
            const int baselineY = row.top() + (row.height() + sqlMetrics.ascent() - sqlMetrics.descent()) / 2;

            if (matched.isEmpty()) {
                painter->setFont(baseSqlFont);
                painter->setPen(normalColor);
                painter->drawText(QRect(contentLeft, row.top(), labelWidth, row.height()),
                                  Qt::AlignLeft | Qt::AlignVCenter, drawn);
            } else {
                int x = contentLeft;
                int pos = 0;
                while (pos < drawn.size()) {
                    const bool isMatch = pos < matchLimit && pos < matched.size() && matched.at(pos);
                    int end = pos + 1;
                    while (end < drawn.size()) {
                        const bool nextMatch = end < matchLimit && end < matched.size() && matched.at(end);
                        if (nextMatch != isMatch)
                            break;
                        ++end;
                    }
                    const QString segment = drawn.mid(pos, end - pos);
                    const QFont &segFont = isMatch ? boldSqlFont : baseSqlFont;
                    const QFontMetrics &segMetrics = isMatch ? boldMetrics : sqlMetrics;
                    painter->setFont(segFont);
                    painter->setPen(isMatch ? matchColor : normalColor);
                    painter->drawText(x, baselineY, segment);
                    x += segMetrics.horizontalAdvance(segment);
                    pos = end;
                }
            }
        }

        painter->restore();
    }

private:
    SqlCompletionPopup *popup_;
};

} // namespace

QString completionKindDisplayName(const QString &kind) {
    if (kind == QLatin1String("table")) return QStringLiteral("表");
    if (kind == QLatin1String("view")) return QStringLiteral("视图");
    if (kind == QLatin1String("column")) return QStringLiteral("字段");
    if (kind == QLatin1String("alias")) return QStringLiteral("别名");
    if (kind == QLatin1String("function")) return QStringLiteral("函数");
    if (kind == QLatin1String("procedure")) return QStringLiteral("过程");
    if (kind == QLatin1String("cursor")) return QStringLiteral("游标");
    if (kind == QLatin1String("label")) return QStringLiteral("标签");
    if (kind == QLatin1String("statistic")) return QStringLiteral("统计");
    if (kind == QLatin1String("prepared-statement")) return QStringLiteral("预处理");
    if (kind == QLatin1String("variable")) return QStringLiteral("变量");
    if (kind == QLatin1String("parameter")) return QStringLiteral("例程参数");
    if (kind == QLatin1String("keyword")) return QStringLiteral("关键字");
    if (kind == QLatin1String("snippet")) return QStringLiteral("模板");
    if (kind == QLatin1String("type")) return QStringLiteral("类型");
    if (kind == QLatin1String("schema")) return QStringLiteral("模式");
    if (kind == QLatin1String("database")) return QStringLiteral("数据库");
    if (kind == QLatin1String("index")) return QStringLiteral("索引");
    if (kind == QLatin1String("sequence")) return QStringLiteral("序列");
    if (kind == QLatin1String("trigger")) return QStringLiteral("触发器");
    if (kind == QLatin1String("materializedView")) return QStringLiteral("物化视图");
    if (kind == QLatin1String("synonym")) return QStringLiteral("同义词");
    if (kind == QLatin1String("package")) return QStringLiteral("包");
    if (kind == QLatin1String("event")) return QStringLiteral("事件");
    if (kind == QLatin1String("tableGroup")) return QStringLiteral("表组");
    return kind;
}

SqlCompletionPopup::SqlCompletionPopup(QWidget *parent)
    : QTreeView(parent), sqlFont_(QApplication::font()) {
    setObjectName("sqlCompletionPopup");
    setAccessibleName("SQL 补全");
    setFocusPolicy(Qt::NoFocus);
    setFrameShape(QFrame::NoFrame);
    setAutoFillBackground(false);
    viewport()->setAutoFillBackground(false);
    viewport()->setAttribute(Qt::WA_OpaquePaintEvent, false);
    setMouseTracking(true);
    viewport()->setMouseTracking(true);
    setRootIsDecorated(false);
    setUniformRowHeights(true);
    setHeaderHidden(true);
    setItemsExpandable(false);
    setSelectionMode(QAbstractItemView::SingleSelection);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    header()->setStretchLastSection(true);

    auto *model = new QStandardItemModel(0, 2, this);
    setModel(model);
    setColumnHidden(1, true);
    setItemDelegate(new CompletionRowDelegate(this));
    if (selectionModel()) {
        connect(selectionModel(), &QItemSelectionModel::currentChanged,
                this, [this] { update(); });
    }
    applyPopupStyle();
}

void SqlCompletionPopup::setSqlFont(const QFont &font) {
    QFont normalized = font;
    const int pt = normalized.pointSize();
    if (pt > 0)
        normalized.setPointSize(qBound(11, pt, 13));
    if (sqlFont_ == normalized)
        return;
    sqlFont_ = normalized;
    doItemsLayout();
}

void SqlCompletionPopup::setStatusText(const QString &status) {
    if (status_ == status)
        return;
    status_ = status;
    if (isVisible())
        update();
}

void SqlCompletionPopup::setLoadingText(const QString &text) {
    if (loadingText_ == text) return;
    loadingText_ = text;
    if (isVisible()) update();
}

void SqlCompletionPopup::setMetadataHint(const QString &hint, bool attention) {
    if (metadataHint_ == hint && metadataAttention_ == attention)
        return;
    metadataHint_ = hint;
    metadataAttention_ = attention;
    if (isVisible())
        update();
}

void SqlCompletionPopup::setShowFooter(bool show) {
    if (showFooter_ == show)
        return;
    showFooter_ = show;
    applyPopupStyle();
}

void SqlCompletionPopup::applyPopupStyle() {
    const auto &c = quesail::activeThemeSpec().colors;
    const int bottomPadding = showFooter_ ? footerHeight_ + 4 : 5;
    setStyleSheet(QStringLiteral(
        "QTreeView#sqlCompletionPopup { background: transparent; border: 0; outline: 0; padding: 5px 4px %1px 4px; }"
        "QTreeView#sqlCompletionPopup::item { background: transparent; border: 0; }"
        "QTreeView#sqlCompletionPopup QScrollBar:vertical { width: 7px; background: transparent; margin: 2px 1px; }"
        "QTreeView#sqlCompletionPopup QScrollBar::handle:vertical { background: %2; min-height: 24px; border-radius: 3px; }"
        "QTreeView#sqlCompletionPopup QScrollBar::handle:vertical:hover { background: %3; }"
        "QTreeView#sqlCompletionPopup QScrollBar::add-line:vertical, "
        "QTreeView#sqlCompletionPopup QScrollBar::sub-line:vertical { height: 0; }"
        "QTreeView#sqlCompletionPopup QScrollBar::add-page:vertical, "
        "QTreeView#sqlCompletionPopup QScrollBar::sub-page:vertical { background: transparent; }")
        .arg(bottomPadding)
        .arg(c.scrollHandle, c.borderFocus));
}

int SqlCompletionPopup::preferredWidth(int maxWidth) const {
    if (maxWidth <= 0)
        return 0;
    const auto *m = model();
    const int rows = m ? qMin(40, m->rowCount()) : 0;
    const QFontMetrics sqlMetrics(sqlFont_);
    QFont boldSql = sqlFont_;
    boldSql.setWeight(QFont::Bold);
    const QFontMetrics boldMetrics(boldSql);
    QFont uiFont = font();
    uiFont.setPixelSize(11);
    QFont tagFont = font();
    tagFont.setPixelSize(10);
    tagFont.setWeight(QFont::Medium);

    int needed = 380;
    int nameBound = 680;
    for (int row = 0; row < rows; ++row) {
        const auto idx = m->index(row, 0);
        const QString label = idx.data(Qt::DisplayRole).toString();
        const QString kindLabel = idx.data(CompletionKindLabelRole).toString();
        const QString detail = quesail::desktop::localizeCompletionDetail(
            idx.data(CompletionDetailRole).toString().simplified());
        const QString comment = idx.data(CompletionCommentRole).toString().simplified();
        const QString secondary = !comment.isEmpty() && !detail.isEmpty()
            ? comment + QStringLiteral(" · ") + detail
            : (!comment.isEmpty() ? comment : detail);

        // Left margins + badge(18) + gap(9) + label + right padding + scroll margin.
        int rowWidth = 4 + 4 + 9 + 18 + 9 + completionNameWidth(label, sqlMetrics, boldMetrics) + 22 + 14;
        // Allow a long column to widen the popup, and allow comments enough room.
        if (idx.data(CompletionKindRole).toString() == QLatin1String("column"))
            nameBound = qMax(nameBound, qMin(960, rowWidth));
        if (!comment.isEmpty())
            nameBound = qMax(nameBound, 760);
        if (!kindLabel.isEmpty())
            rowWidth += measuredTextAdvance(tagFont, kindLabel) + 10 + 10;
        if (!secondary.isEmpty())
            rowWidth += qMin(360, measuredTextAdvance(uiFont, secondary)) + 18;
        needed = qMax(needed, rowWidth);
    }
    const int minBound = qMin(420, maxWidth);
    const int maxBound = qMin(nameBound, maxWidth);
    return qBound(minBound, needed, maxBound);
}

int SqlCompletionPopup::preferredHeight(int maxHeight, bool *useFooter) const {
    const auto *m = model();
    const int rows = m ? m->rowCount() : 0;
    if (rows <= 0 || maxHeight <= 0) {
        if (useFooter) *useFooter = false;
        return 0;
    }
    const int rowHeight = qMax(28, sizeHintForRow(0));
    const int visibleRows = qMin(8, rows);
    const int footerExtra = footerHeight_ + 4;
    const bool fitFooter = maxHeight >= 2 * rowHeight + 5 + footerExtra;
    if (useFooter)
        *useFooter = fitFooter;
    const int verticalChrome = 5 + (fitFooter ? footerExtra : 5);
    const int desired = visibleRows * rowHeight + verticalChrome;
    return qMin(desired, maxHeight);
}

bool SqlCompletionPopup::event(QEvent *event) {
    if (event->type() == QEvent::Paint) {
        paintCard();
        return true;
    }
    return QTreeView::event(event);
}

void SqlCompletionPopup::changeEvent(QEvent *event) {
    QTreeView::changeEvent(event);
    if (event->type() == QEvent::FontChange)
        doItemsLayout();
}

void SqlCompletionPopup::paintCard() {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);

    const auto c = quesail::activeThemeSpec().colors;
    const QRectF cardRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    QPainterPath cardPath;
    cardPath.addRoundedRect(cardRect, quesail::ui::popupCornerRadius, quesail::ui::popupCornerRadius);

    painter.fillPath(cardPath, QColor(quesail::ui::popupFillColor()));

    if (showFooter_ && height() > footerHeight_ + 16) {
        painter.save();
        painter.setClipPath(cardPath);
        const QRectF footerRect(0, height() - footerHeight_, width(), footerHeight_);
        painter.fillRect(footerRect, QColor(c.bgPanelHeader));
        painter.setPen(QColor(c.borderSubtle));
        painter.drawLine(QPointF(0, footerRect.top() + 0.5), QPointF(width(), footerRect.top() + 0.5));

        QFont footerFont = font();
        footerFont.setPixelSize(11);
        painter.setFont(footerFont);
        const QFontMetrics fm(footerFont, this);

        QString hint;
        if (width() >= 360)
            hint = quesail::trText(QStringLiteral("Tab / Enter 接受 · Esc 关闭"));
        else if (width() >= 270)
            hint = quesail::trText(QStringLiteral("Tab 接受 · Esc 关闭"));

        const int leftPad = 11;
        const int rightPad = 11;
        int infoRight = width() - rightPad;
        if (!hint.isEmpty()) {
            const int hintWidth = measuredTextAdvance(footerFont, hint, this);
            painter.setPen(QColor(c.textMuted));
            painter.drawText(QRect(width() - rightPad - hintWidth, int(footerRect.top()),
                                   hintWidth, footerHeight_),
                             Qt::AlignRight | Qt::AlignVCenter, hint);
            infoRight -= hintWidth + 10;
        }

        const QModelIndex current = currentIndex();
        QString info = loadingText_;
        bool useAttentionColor = false;
        bool useMutedColor = false;
        if (info.isEmpty() && metadataAttention_ && !metadataHint_.isEmpty()) {
            info = metadataHint_;
            useAttentionColor = true;
        }
        if (info.isEmpty() && current.isValid()) {
            info = current.data(CompletionCommentRole).toString().simplified();
        }
        if (info.isEmpty() && !metadataHint_.isEmpty()) {
            info = metadataHint_;
            useMutedColor = true;
        }
        if (info.isEmpty() && current.isValid()) {
            info = quesail::desktop::localizeCompletionDetail(
                current.data(CompletionDetailRole).toString().simplified());
        }
        if (info.isEmpty())
            info = status_;
        if (!info.isEmpty() && infoRight > leftPad + 20) {
            const int maxInfoWidth = infoRight - leftPad;
            const QString drawnInfo = measuredTextAdvance(footerFont, info, this) > maxInfoWidth
                ? fm.elidedText(info, Qt::ElideRight, maxInfoWidth)
                : info;
            painter.setPen(QColor(useAttentionColor ? c.warning : (useMutedColor ? c.textMuted : c.textSecondary)));
            painter.drawText(QRect(leftPad, int(footerRect.top()), maxInfoWidth, footerHeight_),
                             Qt::AlignLeft | Qt::AlignVCenter,
                             drawnInfo);
        }
        painter.restore();
    }

    painter.setPen(QPen(QColor(quesail::ui::popupBorderColor()), 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(cardPath);
}

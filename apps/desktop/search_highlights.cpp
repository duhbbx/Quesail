// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "search_highlights.hpp"

#include "quesail/ui_theme.hpp"
#include <QAbstractItemView>
#include <QApplication>
#include <QDialog>
#include <QEvent>
#include <QLineEdit>
#include <QMainWindow>
#include <QPainter>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QStackedWidget>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTabWidget>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <algorithm>
#include <typeinfo>

namespace quesail::ui {
namespace {

constexpr auto kQueryProp = "quesailSearchHighlightQuery";
constexpr auto kCaseProp = "quesailSearchHighlightCase";
constexpr auto kWildcardProp = "quesailSearchHighlightWildcard";
constexpr auto kExplicitProp = "quesailExplicitSearchHighlight";
constexpr auto kAutoBoundProp = "quesailAutoSearchHighlightBound";

QVector<QPair<int, int>> mergeRanges(QVector<QPair<int, int>> ranges) {
    if (ranges.size() <= 1)
        return ranges;
    std::sort(ranges.begin(), ranges.end(), [](const auto &a, const auto &b) {
        return a.first != b.first ? a.first < b.first : a.second > b.second;
    });
    QVector<QPair<int, int>> merged;
    merged.reserve(ranges.size());
    for (const auto &r : ranges) {
        if (r.second <= 0)
            continue;
        if (merged.isEmpty() || r.first > merged.last().first + merged.last().second) {
            merged.append(r);
        } else {
            const int end = qMax(merged.last().first + merged.last().second, r.first + r.second);
            merged.last().second = end - merged.last().first;
        }
    }
    return merged;
}

void appendAllOccurrences(const QString &text, const QString &needle,
                          Qt::CaseSensitivity cs, QVector<QPair<int, int>> &out) {
    if (needle.isEmpty())
        return;
    int pos = 0;
    const int nLen = int(needle.size());
    while (pos <= text.size() - nLen) {
        const int hit = int(text.indexOf(needle, pos, cs));
        if (hit < 0)
            break;
        out.append({hit, nLen});
        pos = hit + nLen;
    }
}

bool paintFormattedRanges(QPainter *painter, const QStyle &style,
                          const QStyleOptionViewItem &option,
                          const QVector<QPair<int, int>> &ranges,
                          bool active) {
    if (ranges.isEmpty() || option.text.isEmpty())
        return false;
    const int hmargin = style.pixelMetric(QStyle::PM_FocusFrameHMargin, &option, option.widget) + 1;
    const QRect textRect = style.subElementRect(QStyle::SE_ItemViewItemText, &option, option.widget)
                               .adjusted(hmargin, 0, -hmargin, 0);
    if (textRect.isEmpty())
        return false;
    const QString text = option.fontMetrics.elidedText(option.text, Qt::ElideRight, textRect.width());
    const int visibleLength = int(text.size()) -
        (text != option.text && text.endsWith(QChar(0x2026)) ? 1 : 0);

    const auto pal = searchHighlightPalette();
    QTextCharFormat matchFmt;
    matchFmt.setBackground(active ? pal.activeBg : pal.matchBg);
    matchFmt.setForeground(active ? pal.activeFg : pal.matchFg);
    QVector<QTextLayout::FormatRange> formats;
    formats.reserve(ranges.size());
    for (const auto &r : ranges) {
        if (r.first >= 0 && r.first < visibleLength && r.second > 0)
            formats.append({r.first, qMin(r.second, visibleLength - r.first), matchFmt});
    }
    if (formats.isEmpty())
        return false;

    QTextLayout line(text, option.font);
    line.setFormats(formats);
    line.beginLayout();
    QTextLine row = line.createLine();
    if (row.isValid())
        row.setLineWidth(textRect.width());
    line.endLayout();
    if (!row.isValid())
        return false;

    QStyleOptionViewItem bgOpt = option;
    bgOpt.text.clear();
    style.drawControl(QStyle::CE_ItemViewItem, &bgOpt, painter, bgOpt.widget);

    const auto group = !(option.state & QStyle::State_Enabled) ? QPalette::Disabled
        : (option.state & QStyle::State_Active) ? QPalette::Active : QPalette::Inactive;
    const auto role = (option.state & QStyle::State_Selected) ? QPalette::HighlightedText : QPalette::Text;

    qreal x = textRect.left();
    const Qt::Alignment hAlign = option.displayAlignment & Qt::AlignHorizontal_Mask;
    const qreal natW = row.naturalTextWidth();
    if (hAlign == Qt::AlignRight)
        x = textRect.right() - natW;
    else if (hAlign == Qt::AlignHCenter)
        x = textRect.left() + (textRect.width() - natW) / 2.0;
    const qreal y = textRect.top() + (textRect.height() - row.height()) / 2.0;

    painter->save();
    painter->setClipRect(textRect, Qt::IntersectClip);
    painter->setPen(option.palette.color(group, role));
    line.draw(painter, QPointF(x, y));
    painter->restore();
    return true;
}

bool isExcludedAncestor(QWidget *w) {
    for (QWidget *cur = w; cur; cur = cur->parentWidget()) {
        const QString name = cur->objectName();
        const QByteArray cls = cur->metaObject()->className();
        if (cls == "quesail::ui::InlineFindBar" || cls == "SqlEditor" ||
            cls == "NavigationPane" || cls == "quesail::ui::ContextSelect" ||
            cls == "quesail::ui::Select" || cls == "QueryMessages" ||
            name == QLatin1String("inlineFindBar") ||
            name == QLatin1String("sqlFindBar") ||
            name == QLatin1String("queryMessagesFindBar") ||
            name == QLatin1String("queryFilterBar") ||
            name == QLatin1String("workspaceTabQuickFilter") ||
            name == QLatin1String("workspaceTabSearch") ||
            name == QLatin1String("objectListFilter") ||
            name == QLatin1String("contextPickerSearch")) {
            return true;
        }
    }
    return false;
}

bool isLikelySearchInput(QLineEdit *edit) {
    if (!edit || edit->isReadOnly() || edit->echoMode() != QLineEdit::Normal)
        return false;
    if (edit->property(kExplicitProp).toBool())
        return false;
    const QString obj = edit->objectName().toLower();
    const QString ph = edit->placeholderText();
    const QString i18nKey = edit->property("i18nKey").toString();
    const QString combined = ph + QLatin1Char(' ') + i18nKey;
    if (combined.contains(QStringLiteral("JSON"), Qt::CaseInsensitive) ||
        combined.contains(QStringLiteral("筛选值")) ||
        combined.contains(QStringLiteral("留空")) ||
        combined.contains(QStringLiteral("过滤查询")) ||
        combined.contains(QStringLiteral("filterExpression"), Qt::CaseInsensitive)) {
        return false;
    }
    const bool nameHint = obj.contains(QLatin1String("search")) ||
                          obj.contains(QLatin1String("filter")) ||
                          obj.contains(QLatin1String("find"));
    const bool textHint = combined.contains(QStringLiteral("搜索")) ||
                          combined.contains(QStringLiteral("查找")) ||
                          combined.contains(QStringLiteral("筛选")) ||
                          combined.contains(QStringLiteral("过滤")) ||
                          combined.contains(QStringLiteral("Search"), Qt::CaseInsensitive) ||
                          combined.contains(QStringLiteral("Filter"), Qt::CaseInsensitive) ||
                          combined.contains(QStringLiteral("Find"), Qt::CaseInsensitive);
    if (!nameHint && !textHint)
        return false;
    if (isExcludedAncestor(edit))
        return false;
    return true;
}

QList<QAbstractItemView *> siblingItemViews(QLineEdit *edit) {
    QWidget *container = edit->parentWidget();
    for (int depth = 0; depth < 3 && container; ++depth) {
        auto views = container->findChildren<QAbstractItemView *>();
        if (!views.isEmpty())
            return views;
        if (qobject_cast<QTabWidget *>(container) ||
            qobject_cast<QStackedWidget *>(container) ||
            qobject_cast<QDialog *>(container) ||
            qobject_cast<QMainWindow *>(container)) {
            break;
        }
        container = container->parentWidget();
    }
    return {};
}

class GlobalSearchHighlightFilter final : public QObject {
public:
    explicit GlobalSearchHighlightFilter(QObject *parent) : QObject(parent) {}

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        const auto type = event->type();
        if (type != QEvent::FocusIn && type != QEvent::Show)
            return false;
        auto *edit = qobject_cast<QLineEdit *>(watched);
        if (!edit || edit->property(kAutoBoundProp).toBool())
            return false;
        if (!isLikelySearchInput(edit))
            return false;
        edit->setProperty(kAutoBoundProp, true);
        QPointer<QLineEdit> guardedEdit(edit);
        auto sync = [guardedEdit] {
            if (!guardedEdit || guardedEdit->property(kExplicitProp).toBool())
                return;
            const auto views = siblingItemViews(guardedEdit);
            const QString query = guardedEdit->text();
            for (QAbstractItemView *view : views) {
                if (!view || view->property("quesailExplicitViewHighlight").toBool())
                    continue;
                setViewSearchHighlight(view, query, Qt::CaseInsensitive, false);
            }
        };
        QObject::connect(edit, &QLineEdit::textChanged, edit, [sync](const QString &) { sync(); });
        if (!edit->text().trimmed().isEmpty())
            sync();
        return false;
    }
};

QVariantList explicitHighlightList(const QModelIndex &index) {
    if (!index.isValid())
        return {};
    const QVariant raw = index.data(searchHighlightRole);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return raw.typeId() == QMetaType::QVariantList ? raw.toList() : QVariantList{};
#else
    return raw.type() == QVariant::List ? raw.toList() : QVariantList{};
#endif
}

} // namespace

SearchHighlightPalette searchHighlightPalette() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    SearchHighlightPalette pal;
    pal.matchBg = QColor(c.warning);
    pal.matchBg.setAlpha(spec.isDark ? 92 : 82);
    pal.matchFg = QColor(c.textPrimary);
    pal.activeBg = QColor(c.warning);
    pal.activeBg.setAlpha(spec.isDark ? 175 : 155);
    pal.activeFg = QColor(c.textPrimary);
    return pal;
}

QVector<QPair<int, int>> findSearchHighlightRanges(const QString &text,
                                                   const QString &query,
                                                   Qt::CaseSensitivity cs,
                                                   bool wildcardOrMultiToken) {
    const QString trimmed = query.trimmed();
    if (text.isEmpty() || trimmed.isEmpty())
        return {};
    QVector<QPair<int, int>> ranges;
    if (!wildcardOrMultiToken) {
        appendAllOccurrences(text, trimmed, cs, ranges);
        return mergeRanges(std::move(ranges));
    }
    static const QRegularExpression sep(QStringLiteral("[,\\s]+"));
    const QStringList terms = trimmed.split(sep, Qt::SkipEmptyParts);
    for (const QString &term : terms) {
        if (term.startsWith(QLatin1Char('!')))
            continue;
        const QStringList pieces = term.split(QRegularExpression(QStringLiteral("[*?]+")), Qt::SkipEmptyParts);
        if (pieces.isEmpty())
            continue;
        for (const QString &piece : pieces)
            appendAllOccurrences(text, piece, cs, ranges);
    }
    return mergeRanges(std::move(ranges));
}

QVector<QPair<int, int>> findSubsequenceHighlightRanges(const QString &text,
                                                        const QString &query) {
    const QString trimmed = query.trimmed();
    if (text.isEmpty() || trimmed.isEmpty())
        return {};
    const int direct = int(text.indexOf(trimmed, 0, Qt::CaseInsensitive));
    if (direct >= 0)
        return {{direct, int(trimmed.size())}};

    QVector<QPair<int, int>> ranges;
    const QString hay = text.toLower();
    const QString needle = trimmed.toLower();
    int hi = 0;
    for (int ni = 0; ni < needle.size(); ++ni) {
        const QChar ch = needle.at(ni);
        if (ch.isSpace())
            continue;
        const int hit = int(hay.indexOf(ch, hi));
        if (hit < 0)
            return {};
        ranges.append({hit, 1});
        hi = hit + 1;
    }
    return mergeRanges(std::move(ranges));
}

bool paintSearchHighlights(QPainter *painter, const QStyle &style,
                           const QStyleOptionViewItem &option,
                           const QVariantList &highlights) {
    if (highlights.isEmpty())
        return false;
    QVector<QPair<int, int>> ranges;
    ranges.reserve(highlights.size());
    for (const auto &value : highlights) {
        const QPoint pt = value.toPoint();
        if (pt.x() >= 0 && pt.y() > 0)
            ranges.append({pt.x(), pt.y()});
    }
    return paintFormattedRanges(painter, style, option, mergeRanges(std::move(ranges)), false);
}

bool paintQuerySearchHighlights(QPainter *painter, const QStyle &style,
                                const QStyleOptionViewItem &option,
                                const QString &query,
                                Qt::CaseSensitivity cs,
                                bool wildcardOrMultiToken,
                                bool active) {
    if (query.trimmed().isEmpty() || option.text.isEmpty())
        return false;
    const auto ranges = findSearchHighlightRanges(option.text, query, cs, wildcardOrMultiToken);
    return paintFormattedRanges(painter, style, option, ranges, active);
}

bool paintViewSearchHighlights(QPainter *painter, const QStyle &style,
                               const QStyleOptionViewItem &option,
                               const QModelIndex &index) {
    const QVariantList explicitRanges = explicitHighlightList(index);
    if (!explicitRanges.isEmpty() && paintSearchHighlights(painter, style, option, explicitRanges))
        return true;

    const QString modelQuery = index.data(searchHighlightQueryRole).toString();
    if (!modelQuery.isEmpty()) {
        const bool cs = index.data(searchHighlightCaseRole).toBool();
        const bool focused = index.data(searchHighlightFocusedRole).toBool();
        return paintQuerySearchHighlights(painter, style, option, modelQuery,
                                          cs ? Qt::CaseSensitive : Qt::CaseInsensitive,
                                          false, focused);
    }

    if (option.widget) {
        const QString propQuery = option.widget->property(kQueryProp).toString();
        if (!propQuery.isEmpty()) {
            const bool cs = option.widget->property(kCaseProp).toBool();
            const bool wildcard = option.widget->property(kWildcardProp).toBool();
            return paintQuerySearchHighlights(painter, style, option, propQuery,
                                              cs ? Qt::CaseSensitive : Qt::CaseInsensitive,
                                              wildcard, false);
        }
    }
    return false;
}

void drawHighlightedLabelText(QPainter *painter, const QRect &rect,
                              const QFont &font, const QColor &textColor,
                              const QString &text, Qt::Alignment alignment,
                              const QString &query, bool subsequence,
                              Qt::CaseSensitivity cs, Qt::TextElideMode elide) {
    if (rect.isEmpty() || text.isEmpty())
        return;
    const QFontMetrics fm(font);
    const QString elided = fm.elidedText(text, elide, rect.width());
    if (query.trimmed().isEmpty()) {
        painter->save();
        painter->setFont(font);
        painter->setPen(textColor);
        painter->drawText(rect, alignment, elided);
        painter->restore();
        return;
    }

    const auto ranges = subsequence
        ? findSubsequenceHighlightRanges(elided, query)
        : findSearchHighlightRanges(elided, query, cs, false);
    if (ranges.isEmpty()) {
        painter->save();
        painter->setFont(font);
        painter->setPen(textColor);
        painter->drawText(rect, alignment, elided);
        painter->restore();
        return;
    }

    const auto pal = searchHighlightPalette();
    QTextCharFormat fmt;
    fmt.setBackground(pal.matchBg);
    fmt.setForeground(pal.matchFg);
    QVector<QTextLayout::FormatRange> formats;
    formats.reserve(ranges.size());
    for (const auto &r : ranges)
        formats.append({r.first, r.second, fmt});

    QTextLayout layout(elided, font);
    layout.setFormats(formats);
    layout.beginLayout();
    QTextLine line = layout.createLine();
    if (line.isValid())
        line.setLineWidth(rect.width());
    layout.endLayout();
    if (!line.isValid()) {
        painter->save();
        painter->setFont(font);
        painter->setPen(textColor);
        painter->drawText(rect, alignment, elided);
        painter->restore();
        return;
    }

    qreal x = rect.left();
    const Qt::Alignment hAlign = alignment & Qt::AlignHorizontal_Mask;
    const qreal natW = line.naturalTextWidth();
    if (hAlign == Qt::AlignRight)
        x = rect.right() - natW;
    else if (hAlign == Qt::AlignHCenter)
        x = rect.left() + (rect.width() - natW) / 2.0;
    qreal y = rect.top();
    const Qt::Alignment vAlign = alignment & Qt::AlignVertical_Mask;
    if (vAlign == Qt::AlignVCenter || vAlign == 0)
        y = rect.top() + (rect.height() - line.height()) / 2.0;
    else if (vAlign == Qt::AlignBottom)
        y = rect.bottom() - line.height();

    painter->save();
    painter->setClipRect(rect, Qt::IntersectClip);
    painter->setPen(textColor);
    layout.draw(painter, QPointF(x, y));
    painter->restore();
}

void SearchHighlightDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                                    const QModelIndex &index) const {
    const bool hasPropQuery = option.widget && !option.widget->property(kQueryProp).toString().isEmpty();
    const bool hasRole = index.isValid() &&
        (!explicitHighlightList(index).isEmpty() ||
         !index.data(searchHighlightQueryRole).toString().isEmpty());
    const bool muted = index.isValid() && index.data(searchMatchMutedRole).toBool();
    if (!hasPropQuery && !hasRole && !muted) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }
    QStyleOptionViewItem item(option);
    initStyleOption(&item, index);
    if (muted && !(item.state & QStyle::State_Selected)) {
        item.palette.setColor(QPalette::Text, QColor(quesail::activeThemeSpec().colors.textMuted));
    }
    const QStyle *style = item.widget ? item.widget->style() : QApplication::style();
    if (style && paintViewSearchHighlights(painter, *style, item, index))
        return;
    QStyledItemDelegate::paint(painter, item, index);
}

void setViewSearchHighlight(QAbstractItemView *view, const QString &query,
                            Qt::CaseSensitivity cs, bool wildcardOrMultiToken) {
    if (!view)
        return;
    const QString trimmed = query.trimmed();
    const bool changed = view->property(kQueryProp).toString() != trimmed ||
                         view->property(kCaseProp).toBool() != (cs == Qt::CaseSensitive) ||
                         view->property(kWildcardProp).toBool() != wildcardOrMultiToken;
    view->setProperty(kQueryProp, trimmed);
    view->setProperty(kCaseProp, cs == Qt::CaseSensitive);
    view->setProperty(kWildcardProp, wildcardOrMultiToken);
    if (auto *delegate = view->itemDelegate()) {
        if (typeid(*delegate) == typeid(QStyledItemDelegate))
            view->setItemDelegate(new SearchHighlightDelegate(view));
    } else {
        view->setItemDelegate(new SearchHighlightDelegate(view));
    }
    if (changed && view->viewport())
        view->viewport()->update();
}

void bindViewSearchHighlight(QAbstractItemView *view, QLineEdit *input,
                             bool wildcardOrMultiToken) {
    if (!view || !input)
        return;
    input->setProperty(kExplicitProp, true);
    view->setProperty("quesailExplicitViewHighlight", true);
    QPointer<QAbstractItemView> guardedView(view);
    QObject::connect(input, &QLineEdit::textChanged, view,
                     [guardedView, wildcardOrMultiToken](const QString &text) {
                         if (guardedView)
                             setViewSearchHighlight(guardedView, text, Qt::CaseInsensitive, wildcardOrMultiToken);
                     });
    setViewSearchHighlight(view, input->text(), Qt::CaseInsensitive, wildcardOrMultiToken);
}

int appendPlainTextSearchSelections(QTextDocument *doc, const QString &query,
                                    int activeStartPos,
                                    QList<QTextEdit::ExtraSelection> &out,
                                    Qt::CaseSensitivity cs, int maxMatches) {
    if (!doc || query.isEmpty())
        return 0;
    const auto pal = searchHighlightPalette();
    QTextDocument::FindFlags flags;
    if (cs == Qt::CaseSensitive)
        flags |= QTextDocument::FindCaseSensitively;

    int count = 0;
    QTextCursor cursor(doc);
    while (count < maxMatches) {
        cursor = doc->find(query, cursor, flags);
        if (cursor.isNull())
            break;
        if (cursor.selectionEnd() <= cursor.selectionStart())
            break;
        QTextEdit::ExtraSelection sel;
        sel.cursor = cursor;
        const bool isActive = (activeStartPos >= 0 && cursor.selectionStart() == activeStartPos);
        sel.format.setBackground(isActive ? pal.activeBg : pal.matchBg);
        sel.format.setForeground(isActive ? pal.activeFg : pal.matchFg);
        out.append(sel);
        ++count;
    }
    return count;
}

void installGlobalSearchHighlight(QApplication *app) {
    if (!app)
        return;
    auto *filter = new GlobalSearchHighlightFilter(app);
    app->installEventFilter(filter);
}

QVariantList explicitHighlightList(const QModelIndex &index) {
    if (!index.isValid())
        return {};
    const QVariant raw = index.data(searchHighlightRole);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return raw.typeId() == QMetaType::QVariantList ? raw.toList() : QVariantList{};
#else
    return raw.type() == QVariant::List ? raw.toList() : QVariantList{};
#endif
}

} // namespace quesail::ui

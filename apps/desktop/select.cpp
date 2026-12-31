#include "select.hpp"
#include "chrome_buttons.hpp"
#include "popup_surface.hpp"
#include "search_highlights.hpp"
#include "theme_style.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include <QApplication>
#include <QCompleter>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QStyleOptionComboBox>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {
constexpr int rowPadding = 12;
constexpr int trailingSpace = 27;
constexpr int popupGap = 4;
constexpr int searchRowHeight = 30;
constexpr int maxSearchRows = 10;

bool isBoundaryChar(const QString &text, int idx) {
    if (idx <= 0)
        return true;
    const QChar prev = text.at(idx - 1);
    const QChar cur = text.at(idx);
    if (!prev.isLetterOrNumber())
        return true;
    return prev.isLower() && cur.isUpper();
}

bool charEqInsensitive(QChar a, QChar b) {
    return a == b || a.toLower() == b.toLower();
}

SubsequenceMatch matchSingleToken(const QString &hay, const QString &tok) {
    if (tok.isEmpty())
        return {true, 4, true, 0, 0, 0};
    const int hLen = hay.size();
    const int tLen = tok.size();
    if (tLen > hLen)
        return {};

    if (hay.compare(tok, Qt::CaseInsensitive) == 0)
        return {true, 4, true, 1, hLen, 0};

    if (hay.startsWith(tok, Qt::CaseInsensitive))
        return {true, 3, true, 1, tLen, 0};

    int bestSubIdx = -1;
    int bestSubBoundary = -1;
    int searchFrom = 0;
    while (searchFrom <= hLen - tLen) {
        const int idx = hay.indexOf(tok, searchFrom, Qt::CaseInsensitive);
        if (idx < 0)
            break;
        const int b = isBoundaryChar(hay, idx) ? 1 : 0;
        if (bestSubIdx < 0 || b > bestSubBoundary) {
            bestSubIdx = idx;
            bestSubBoundary = b;
            if (b > 0)
                break;
        }
        searchFrom = idx + 1;
    }
    if (bestSubIdx >= 0)
        return {true, 2, true, bestSubBoundary, tLen, bestSubIdx};

    SubsequenceMatch bestSubseq;
    int attempts = 0;
    for (int start = 0; start <= hLen - tLen && attempts < 64; ++start) {
        if (!charEqInsensitive(hay.at(start), tok.at(0)))
            continue;
        ++attempts;
        int boundaryHits = isBoundaryChar(hay, start) ? 1 : 0;
        int hi = start + 1;
        int ti = 1;
        int lastPos = start;
        while (hi < hLen && ti < tLen) {
            if (charEqInsensitive(hay.at(hi), tok.at(ti))) {
                if (isBoundaryChar(hay, hi))
                    ++boundaryHits;
                lastPos = hi;
                ++ti;
            }
            ++hi;
        }
        if (ti == tLen) {
            const SubsequenceMatch candidate{true, 1, true, boundaryHits, lastPos - start + 1, start};
            if (isBetterSubsequenceMatch(candidate, bestSubseq))
                bestSubseq = candidate;
        }
    }
    return bestSubseq;
}

void applySelectSearchPopupTheme(QWidget *popup) {
    if (!popup)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    popup->setStyleSheet(
        QStringLiteral(
            "QLineEdit#selectPopupSearch { background:%1; color:%2; border:1px solid %3; border-radius:3px; padding:4px 7px 4px 3px; }"
            "QLineEdit#selectPopupSearch:focus { border-color:%4; }"
            "QListView#selectPopupList { border:0; outline:0; background:%5; color:%2; }"
            "QListView#selectPopupList::item { padding:0px; }"
            "QLabel#selectPopupEmpty { color:%6; }")
            .arg(c.bgSubtle, c.textPrimary, c.border, c.borderFocus, c.bgSurface, c.textSecondary));
}

bool isSeparatorIndex(const QModelIndex &index) {
    return index.data(Qt::AccessibleDescriptionRole) == QStringLiteral("separator");
}

bool isRowSelectableAndEnabled(const QModelIndex &index) {
    return index.isValid() && !isSeparatorIndex(index) &&
           index.flags().testFlag(Qt::ItemIsEnabled) &&
           index.flags().testFlag(Qt::ItemIsSelectable);
}

class SelectSearchFilter final : public QSortFilterProxyModel {
public:
    explicit SelectSearchFilter(QObject *parent = nullptr) : QSortFilterProxyModel(parent) {}

    void setNeedle(const QString &text) {
        if (needle_ == text)
            return;
        needle_ = text;
        setProperty("quesailFilterNeedle", needle_);
        invalidateFilter();
    }

    const QString &needle() const { return needle_; }

    QModelIndex preferred(const QModelIndex &root, int column) const {
        const int rows = rowCount(root);
        if (rows <= 0)
            return {};
        if (needle_.isEmpty()) {
            for (int r = 0; r < rows; ++r) {
                const auto idx = index(r, column, root);
                if (isRowSelectableAndEnabled(idx))
                    return idx;
            }
            return index(0, column, root);
        }
        QModelIndex bestIdx;
        SubsequenceMatch bestMatch;
        const int limit = qMin(rows, 512);
        for (int r = 0; r < limit; ++r) {
            const auto idx = index(r, column, root);
            if (!isRowSelectableAndEnabled(idx))
                continue;
            const auto match = matchSubsequenceQuery(idx.data(Qt::DisplayRole).toString(), needle_);
            if (match.matched && (!bestIdx.isValid() || isBetterSubsequenceMatch(match, bestMatch))) {
                bestMatch = match;
                bestIdx = idx;
            }
        }
        return bestIdx.isValid() ? bestIdx : index(0, column, root);
    }

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override {
        if (needle_.isEmpty())
            return true;
        const auto *src = sourceModel();
        if (!src)
            return true;
        const auto idx = src->index(row, filterKeyColumn(), parent);
        if (isSeparatorIndex(idx))
            return false;
        return matchSubsequenceQuery(idx.data(Qt::DisplayRole).toString(), needle_).matched;
    }

private:
    QString needle_;
};

class SelectRowDelegate final : public QStyledItemDelegate {
public:
    SelectRowDelegate(Select* combo, QAbstractItemView* view) : QStyledItemDelegate(view), combo_(combo) {}

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (isSeparator(index)) return {0, 7};
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.rwidth() += rowPadding + trailingSpace + 8;
        size.setHeight(qMax(30, size.height() + 10));
        return size;
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyleOptionViewItem item(option);
        initStyleOption(&item, index);
        const QRect row = item.rect.adjusted(3, 1, -3, -1);
        const int center = row.center().y();
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const auto &c = quesail::activeThemeSpec().colors;
        if (isSeparator(index)) {
            painter->setPen(QColor(c.borderSubtle));
            painter->drawLine(row.left() + 8, center, row.right() - 8, center);
            painter->restore();
            return;
        }

        const auto selected = combo_->model()->index(combo_->currentIndex(), combo_->modelColumn(),
                                                      combo_->rootModelIndex());
        bool sameItem = (index == selected);
        if (!sameItem && index.model() != selected.model()) {
            if (const auto *proxy = qobject_cast<const QSortFilterProxyModel *>(index.model()))
                sameItem = (proxy->mapToSource(index) == selected);
            else
                sameItem = selected.isValid() && selected.data().toString() == item.text;
        }
        const bool current = sameItem && (!combo_->isEditable() || combo_->currentText() == item.text);
        const bool enabled = item.state.testFlag(QStyle::State_Enabled);
        const bool highlighted = enabled && (item.state & (QStyle::State_MouseOver | QStyle::State_Selected));
        if (current || highlighted) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(current ? c.accentSoft : c.bgHover));
            painter->drawRoundedRect(row, 2, 2);
        }

        int left = row.left() + rowPadding;
        if (!item.icon.isNull()) {
            const QRect icon(left, center - 8, 16, 16);
            item.icon.paint(painter, QStyle::visualRect(item.direction, row, icon), Qt::AlignCenter,
                            enabled ? QIcon::Normal : QIcon::Disabled);
            left += 23;
        }
        QString displayText = item.text;
        bool usingPlaceholder = false;
        if (displayText.isEmpty() && combo_->isEditable() && combo_->lineEdit() &&
            !combo_->lineEdit()->placeholderText().isEmpty()) {
            displayText = combo_->lineEdit()->placeholderText();
            usingPlaceholder = true;
        }
        if (current) item.font.setWeight(QFont::DemiBold);
        painter->setFont(item.font);
        painter->setPen(QColor(!enabled ? c.textDisabled
                                        : current ? c.accentText
                                                  : usingPlaceholder ? c.textSecondary : c.textPrimary));
        const QString filterNeedle = (index.model() && !usingPlaceholder)
            ? index.model()->property("quesailFilterNeedle").toString() : QString{};
        const QRect label(left, row.top(), qMax(0, row.right() - trailingSpace - left + 1), row.height());
        drawHighlightedLabelText(
            painter, QStyle::visualRect(item.direction, row, label), item.font,
            QColor(!enabled ? c.textDisabled : current ? c.accentText : usingPlaceholder ? c.textSecondary : c.textPrimary),
            displayText, QStyle::visualAlignment(item.direction, Qt::AlignLeft | Qt::AlignVCenter),
            filterNeedle, true, Qt::CaseInsensitive, Qt::ElideRight);
        if (current) {
            const QRect mark(row.right() - 22, center - 7, 14, 14);
            const auto position = QStyle::visualRect(item.direction, row, mark).center();
            painter->setPen(QPen(QColor(enabled ? c.accentText : c.textDisabled), 1.6, Qt::SolidLine,
                                 Qt::RoundCap, Qt::RoundJoin));
            const QPointF checkmark[] = {position + QPoint(-4, 0), position + QPoint(-1, 3),
                                         position + QPoint(5, -3)};
            painter->drawPolyline(checkmark, 3);
        }
        painter->restore();
    }

private:
    static bool isSeparator(const QModelIndex& index) {
        return index.data(Qt::AccessibleDescriptionRole) == QStringLiteral("separator");
    }

    Select* combo_;
};

void styleSelectRows(Select* combo, QAbstractItemView* view) {
    view->setMouseTracking(true);
    view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->setItemDelegate(new SelectRowDelegate(combo, view));
}
} // namespace

SubsequenceMatch matchSubsequenceQuery(const QString &haystack, const QString &query, bool ignoreUnderscore) {
    const QString trimmed = query.trimmed();
    if (trimmed.isEmpty())
        return {true, 4, true, 0, 0, 0};

    QStringList tokens;
    int tokStart = -1;
    for (int i = 0; i < trimmed.size(); ++i) {
        if (trimmed.at(i).isSpace()) {
            if (tokStart >= 0) {
                tokens.push_back(trimmed.mid(tokStart, i - tokStart));
                tokStart = -1;
            }
        } else if (tokStart < 0) {
            tokStart = i;
        }
    }
    if (tokStart >= 0)
        tokens.push_back(trimmed.mid(tokStart));
    if (tokens.isEmpty())
        return {true, 4, true, 0, 0, 0};

    SubsequenceMatch combined;
    combined.matched = true;
    combined.tier = 4;
    combined.literal = true;
    combined.firstPos = haystack.size();
    QString strippedHay;
    bool strippedBuilt = false;

    for (const QString &tok : tokens) {
        SubsequenceMatch best = matchSingleToken(haystack, tok);
        if (ignoreUnderscore && !tok.contains(QLatin1Char('_'))) {
            if (!strippedBuilt) {
                strippedHay = haystack;
                strippedHay.remove(QLatin1Char('_'));
                strippedBuilt = true;
            }
            SubsequenceMatch stripped = matchSingleToken(strippedHay, tok);
            stripped.literal = false;
            if (isBetterSubsequenceMatch(stripped, best))
                best = stripped;
        }
        if (!best.matched)
            return {};
        combined.tier = qMin(combined.tier, best.tier);
        combined.literal = combined.literal && best.literal;
        combined.boundaryHits += best.boundaryHits;
        combined.span += best.span;
        combined.firstPos = qMin(combined.firstPos, best.firstPos);
    }
    return combined;
}

bool isBetterSubsequenceMatch(const SubsequenceMatch &a, const SubsequenceMatch &b) {
    if (a.matched != b.matched)
        return a.matched;
    if (!a.matched)
        return false;
    if (a.tier != b.tier)
        return a.tier > b.tier;
    if (a.literal != b.literal)
        return a.literal;
    if (a.boundaryHits != b.boundaryHits)
        return a.boundaryHits > b.boundaryHits;
    if (a.span != b.span)
        return a.span < b.span;
    return a.firstPos < b.firstPos;
}

Select::Select(QWidget* parent) : QComboBox(parent) {
    // Use Qt's item view popup on macOS as well, so it can share the row styles.
    // When the global theme stylesheet is already installed, rely on it to avoid per-widget QSS parsing.
    if (!qApp || qApp->property("_quesailAppliedThemeKey").toString().isEmpty()) {
        setStyleSheet("QComboBox { combobox-popup:0; border-radius:4px; }"
                      "QComboBox QLineEdit, QComboBox QLineEdit:focus { border:0; border-radius:0; padding:0; min-height:0; background:transparent; }"
                      "QComboBox QLineEdit QToolButton, QComboBox QLineEdit QToolButton:hover, QComboBox QLineEdit QToolButton:pressed { border:0; padding:0; background:transparent; }");
    }
}

void Select::setSearchMode(SearchMode mode) {
    searchMode_ = mode;
}

void Select::setPopupOnFocus(bool enabled) {
    popupOnFocus_ = enabled;
    if (enabled) {
        installEventFilter(this);
        if (auto *editor = lineEdit(); editor && editor != focusPopupEditor_) {
            if (focusPopupEditor_)
                focusPopupEditor_->removeEventFilter(this);
            focusPopupEditor_ = editor;
            editor->installEventFilter(this);
        }
    } else if (focusPopupEditor_) {
        focusPopupEditor_->removeEventFilter(this);
        focusPopupEditor_.clear();
    }
}

bool Select::hasPopupCandidates() const {
    const int n = count();
    if (n > 1)
        return true;
    return n == 1 && !itemText(0).isEmpty();
}

bool Select::isInlineFilterPopupVisible() const {
    return inlineFilterPopup_ && inlineFilterPopup_->isVisible();
}

void Select::hideInlineFilterPopup() {
    inlineFilterNavigated_ = false;
    if (inlineFilterPopup_ && inlineFilterPopup_->isVisible()) {
        popupClosedTimer_.restart();
        inlineFilterPopup_->hide();
    }
}

void Select::enableInlineFilter(bool openOnFocus) {
    inlineFilterEnabled_ = true;
    inlineFilterOpenOnFocus_ = openOnFocus;
    if (!isEditable())
        setEditable(true);
    installEventFilter(this);
    if (auto *editor = lineEdit(); editor && editor != inlineFilterEditor_) {
        if (inlineFilterEditor_)
            inlineFilterEditor_->removeEventFilter(this);
        inlineFilterEditor_ = editor;
        editor->installEventFilter(this);
        connect(editor, &QLineEdit::textEdited, this, [this](const QString &text) {
            if (!inlineFilterEnabled_)
                return;
            if (isPopupCurrentlyOpen() && !isInlineFilterPopupVisible())
                QComboBox::hidePopup();
            inlineFilterNavigated_ = false;
            updateInlineFilter(text, true);
        });
    }
}

void Select::setInlineFilterQueryExtractor(std::function<QString(const QString &)> extractor) {
    inlineFilterQueryExtractor_ = std::move(extractor);
}

void Select::setInlineFilterItemActivated(std::function<bool(int sourceRow)> handler) {
    inlineFilterItemActivated_ = std::move(handler);
}

void Select::ensureInlineFilterPopup() {
    if (inlineFilterPopup_)
        return;
    inlineFilterPopup_ = new PopupSurface(this, Qt::ToolTip);
    inlineFilterPopup_->setObjectName(QStringLiteral("selectInlineFilterPopup"));
    inlineFilterPopup_->setAttribute(Qt::WA_ShowWithoutActivating);
    inlineFilterPopup_->setFocusPolicy(Qt::NoFocus);
    inlineFilterPopup_->installEventFilter(this);
    applySelectSearchPopupTheme(inlineFilterPopup_);

    auto *layout = new QVBoxLayout(inlineFilterPopup_);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(0);
    layout->setAlignment(Qt::AlignTop);

    inlineFilter_ = new SelectSearchFilter(inlineFilterPopup_);
    inlineFilter_->setFilterCaseSensitivity(Qt::CaseInsensitive);

    inlineFilterList_ = new QListView(inlineFilterPopup_);
    inlineFilterList_->setObjectName(QStringLiteral("selectPopupList"));
    inlineFilterList_->setFocusPolicy(Qt::NoFocus);
    inlineFilterList_->setUniformItemSizes(true);
    inlineFilterList_->setFrameShape(QFrame::NoFrame);
    inlineFilterList_->setModel(inlineFilter_);
    inlineFilterList_->setItemDelegate(new SelectRowDelegate(this, inlineFilterList_));
    inlineFilterList_->setMouseTracking(true);
    inlineFilterList_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    inlineFilterList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    inlineFilterList_->setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
    inlineFilterList_->viewport()->installEventFilter(this);
    layout->addWidget(inlineFilterList_);

    inlineFilterEmpty_ = new QLabel(quesail::trText(QStringLiteral("没有匹配的选项")), inlineFilterPopup_);
    inlineFilterEmpty_->setObjectName(QStringLiteral("selectPopupEmpty"));
    inlineFilterEmpty_->setAlignment(Qt::AlignCenter);
    inlineFilterEmpty_->setMinimumHeight(searchRowHeight);
    layout->addWidget(inlineFilterEmpty_);

    connect(inlineFilterList_, &QAbstractItemView::clicked, this, &Select::selectInlineFilterRow);
}

int Select::idealPopupWidth(const QFont &baseFont, int availableWidth, int minWidth,
                            int extraChromeWidth) const {
    int popupWidth = qMax(width(), minWidth);
    QFont labelFont = baseFont;
    labelFont.setWeight(QFont::DemiBold);
    const QFontMetrics metrics(labelFont);
    const int baseChrome = rowPadding + trailingSpace + extraChromeWidth;
    const QString placeholder = (isEditable() && lineEdit()) ? lineEdit()->placeholderText() : QString{};
    const int sampleLimit = qMin(count(), 256);
    for (int row = 0; row < sampleLimit && popupWidth < availableWidth; ++row) {
        QString text = itemText(row);
        if (text.isEmpty() && !placeholder.isEmpty())
            text = placeholder;
        const int iconWidth = itemIcon(row).isNull() ? 0 : 23;
        popupWidth = qMax(popupWidth, metrics.horizontalAdvance(text) + iconWidth + baseChrome);
    }
    return qMin(popupWidth, availableWidth);
}

void Select::layoutInlineFilterPopup() {
    if (!inlineFilterPopup_ || !inlineFilterList_ || !inlineFilterEmpty_ || !inlineFilter_)
        return;
    const auto *display = QGuiApplication::screenAt(mapToGlobal(rect().center()));
    if (!display)
        display = screen();
    if (!display)
        return;
    const auto available = display->availableGeometry().adjusted(5, 5, -5, -5);
    const auto below = mapToGlobal(QPoint(0, height() + popupGap));
    const int aboveY = mapToGlobal(QPoint(0, -popupGap)).y();
    const int belowSpace = available.bottom() - below.y() + 1;
    const int aboveSpace = aboveY - available.top();
    const int rows = inlineFilter_->rowCount(inlineFilterList_->rootIndex());
    const bool hasRows = rows > 0;
    int itemHeight = qMax(searchRowHeight, inlineFilterList_->fontMetrics().height() + 10);
    if (hasRows) {
        const int rowHint = inlineFilterList_->sizeHintForRow(0);
        if (rowHint > 0)
            itemHeight = qMax(itemHeight, rowHint);
    }
    const int contentHeight = itemHeight * qBound(1, rows, maxSearchRows);
    const int chromeHeight = 14;
    const bool placeAbove = belowSpace < contentHeight + chromeHeight && aboveSpace > belowSpace;
    const int listHeight = qBound(0, (placeAbove ? aboveSpace : belowSpace) - chromeHeight, contentHeight);
    inlineFilterList_->setVisible(hasRows);
    inlineFilterEmpty_->setVisible(!hasRows);
    inlineFilterList_->setFixedHeight(listHeight);
    int popupWidth = idealPopupWidth(inlineFilterList_->font(), available.width(), 220, 36);
    const int alignment = layoutDirection() == Qt::RightToLeft ? below.x() + width() - popupWidth : below.x();
    const int x = qBound(available.left(), alignment, qMax(available.left(), available.right() + 1 - popupWidth));
    inlineFilterPopup_->setMinimumSize(0, 0);
    if (auto *lay = inlineFilterPopup_->layout())
        lay->activate();
    inlineFilterPopup_->resize(popupWidth, chromeHeight + (hasRows ? listHeight : searchRowHeight));
    inlineFilterPopup_->move(x, placeAbove ? aboveY - inlineFilterPopup_->height() : below.y());
}

void Select::updateInlineFilter(const QString &rawText, bool forceShow) {
    if (!inlineFilterEnabled_ || !isEnabled())
        return;
    if (!forceShow && !isInlineFilterPopupVisible())
        return;
    if (!count()) {
        hideInlineFilterPopup();
        return;
    }
    ensureInlineFilterPopup();
    applySelectSearchPopupTheme(inlineFilterPopup_);
    if (inlineFilter_->sourceModel() != model())
        inlineFilter_->setSourceModel(model());
    inlineFilter_->setFilterKeyColumn(modelColumn());
    inlineFilterList_->setModelColumn(modelColumn());
    inlineFilterList_->setRootIndex(inlineFilter_->mapFromSource(rootModelIndex()));
    const QString needle = inlineFilterQueryExtractor_
        ? inlineFilterQueryExtractor_(rawText)
        : rawText.trimmed();
    static_cast<SelectSearchFilter *>(inlineFilter_)->setNeedle(needle);
    layoutInlineFilterPopup();
    const auto next = static_cast<SelectSearchFilter *>(inlineFilter_)
        ->preferred(inlineFilterList_->rootIndex(), modelColumn());
    inlineFilterList_->setCurrentIndex(next);
    if (next.isValid())
        inlineFilterList_->scrollTo(next);
    if (!inlineFilterPopup_->isVisible())
        inlineFilterPopup_->show();
}

void Select::refreshInlineFilterPopup(bool openIfFocused) {
    if (!inlineFilterEnabled_ || !isVisible() || !isEnabled())
        return;
    const bool editorFocused = hasFocus() || (inlineFilterEditor_ && inlineFilterEditor_->hasFocus());
    if (!isInlineFilterPopupVisible() && !(openIfFocused && editorFocused))
        return;
    const QString text = inlineFilterEditor_ ? inlineFilterEditor_->text() : currentText();
    updateInlineFilter(text, openIfFocused && editorFocused);
}

void Select::selectInlineFilterRow(const QModelIndex &index) {
    if (!isRowSelectableAndEnabled(index) || !inlineFilter_)
        return;
    const int srcRow = inlineFilter_->mapToSource(index).row();
    if (inlineFilterItemActivated_ && inlineFilterItemActivated_(srcRow))
        return;
    hideInlineFilterPopup();
    if (srcRow == currentIndex() && isEditable())
        setEditText(itemText(srcRow));
    setCurrentIndex(srcRow);
    emit activated(srcRow);
}

bool Select::isPopupCurrentlyOpen() const {
    if (searchPopup_ && searchPopup_->isVisible())
        return true;
    if (inlineFilterPopup_ && inlineFilterPopup_->isVisible())
        return true;
    const auto *v = view();
    return v && v->window() != window() && v->window()->isVisible();
}

void Select::maybeOpenPopupOnFocus(bool requireFocus) {
    if (!popupOnFocus_ || !isEnabled() || !isVisible() || isPopupCurrentlyOpen() || !hasPopupCandidates())
        return;
    if (popupClosedTimer_.isValid() && popupClosedTimer_.elapsed() < 200)
        return;
    const auto *editor = lineEdit();
    if (requireFocus && !hasFocus() && !(editor && editor->hasFocus()))
        return;
    showPopup();
}

void Select::setSearchPlaceholder(const QString &text) {
    searchPlaceholder_ = text;
    if (searchInput_) {
        const QString ph = text.isEmpty() ? quesail::trText(QStringLiteral("搜索选项…")) : text;
        searchInput_->setPlaceholderText(ph);
        searchInput_->setAccessibleName(ph);
    }
}

bool Select::usesSearchablePopup() const {
    if (searchMode_ == SearchMode::Always)
        return true;
    if (searchMode_ == SearchMode::Never)
        return false;
    return count() >= 6;
}

void Select::ensureSearchPopup() {
    if (searchPopup_)
        return;
    searchPopup_ = new PopupSurface(this);
    searchPopup_->setObjectName(QStringLiteral("selectSearchPopup"));
    searchPopup_->installEventFilter(this);
    applySelectSearchPopupTheme(searchPopup_);
    auto *layout = new QVBoxLayout(searchPopup_);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(5);
    layout->setAlignment(Qt::AlignTop);

    searchInput_ = new TextInput(searchPopup_);
    searchInput_->setObjectName(QStringLiteral("selectPopupSearch"));
    const QString ph = searchPlaceholder_.isEmpty() ? quesail::trText(QStringLiteral("搜索选项…")) : searchPlaceholder_;
    searchInput_->setPlaceholderText(ph);
    searchInput_->setAccessibleName(ph);
    searchInput_->addAction(quickActionIcon(QuickActionIcon::Search, false), QLineEdit::LeadingPosition);
    searchInput_->installEventFilter(this);
    layout->addWidget(searchInput_);

    searchFilter_ = new SelectSearchFilter(searchPopup_);
    searchFilter_->setFilterCaseSensitivity(Qt::CaseInsensitive);

    searchList_ = new QListView(searchPopup_);
    searchList_->setObjectName(QStringLiteral("selectPopupList"));
    searchList_->setUniformItemSizes(true);
    searchList_->setFrameShape(QFrame::NoFrame);
    searchList_->setModel(searchFilter_);
    searchList_->setItemDelegate(new SelectRowDelegate(this, searchList_));
    searchList_->setMouseTracking(true);
    searchList_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    searchList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    searchList_->setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
    searchList_->installEventFilter(this);
    searchList_->viewport()->installEventFilter(this);
    layout->addWidget(searchList_);

    searchEmpty_ = new QLabel(quesail::trText(QStringLiteral("没有匹配的选项")), searchPopup_);
    searchEmpty_->setObjectName(QStringLiteral("selectPopupEmpty"));
    searchEmpty_->setAlignment(Qt::AlignCenter);
    searchEmpty_->setMinimumHeight(searchRowHeight);
    layout->addWidget(searchEmpty_);

    connect(searchInput_, &QLineEdit::textChanged, this, [this](const QString &text) {
        auto *filter = static_cast<SelectSearchFilter *>(searchFilter_);
        filter->setNeedle(text.trimmed());
        layoutSearchPopup(false);
        const auto next = filter->preferred(searchList_->rootIndex(), modelColumn());
        searchList_->setCurrentIndex(next);
        if (next.isValid())
            searchList_->scrollTo(next);
    });
    connect(searchList_, &QAbstractItemView::clicked, this, &Select::selectSearchRow);
}

void Select::layoutSearchPopup(bool fitWidth) {
    if (!searchPopup_ || !searchList_ || !searchInput_ || !searchEmpty_ || !searchFilter_)
        return;
    const auto *display = QGuiApplication::screenAt(mapToGlobal(rect().center()));
    if (!display)
        display = screen();
    if (!display)
        return;
    const auto available = display->availableGeometry().adjusted(5, 5, -5, -5);
    const auto below = mapToGlobal(QPoint(0, height() + popupGap));
    const int aboveY = mapToGlobal(QPoint(0, -popupGap)).y();
    const int belowSpace = available.bottom() - below.y() + 1;
    const int aboveSpace = aboveY - available.top();
    const int rows = searchFilter_->rowCount(searchList_->rootIndex());
    const bool hasRows = rows > 0;
    int itemHeight = qMax(searchRowHeight, searchList_->fontMetrics().height() + 10);
    if (hasRows) {
        const int rowHint = searchList_->sizeHintForRow(0);
        if (rowHint > 0)
            itemHeight = qMax(itemHeight, rowHint);
    }
    const int contentHeight = itemHeight * qBound(1, rows, maxSearchRows);
    const int chromeHeight = searchInput_->sizeHint().height() + 23;
    if (fitWidth)
        searchPlacedAbove_ = belowSpace < contentHeight + chromeHeight && aboveSpace > belowSpace;
    const int maxAvailableList = qMax(0, (searchPlacedAbove_ ? aboveSpace : belowSpace) - chromeHeight);
    const int naturalListHeight = qBound(0, maxAvailableList, contentHeight);
    const int emptyMinHeight = qMin(qMax(searchRowHeight, 48), qMax(searchRowHeight, maxAvailableList));
    if (fitWidth)
        searchOpenedListHeight_ = hasRows ? naturalListHeight : emptyMinHeight;
    const int desiredBody = hasRows ? naturalListHeight : emptyMinHeight;
    const int bodyHeight = (searchPlacedAbove_ && searchOpenedListHeight_ > 0)
                               ? qMin(qMax(desiredBody, searchOpenedListHeight_), qMax(emptyMinHeight, maxAvailableList))
                               : desiredBody;
    searchList_->setVisible(hasRows);
    searchEmpty_->setVisible(!hasRows);
    searchList_->setFixedHeight(hasRows ? bodyHeight : 0);
    searchEmpty_->setFixedHeight(hasRows ? 0 : bodyHeight);
    int popupWidth = searchPopup_->width();
    if (fitWidth)
        popupWidth = idealPopupWidth(searchList_->font(), available.width(), 240, 36);
    popupWidth = qMin(popupWidth, available.width());
    const int alignment = layoutDirection() == Qt::RightToLeft ? below.x() + width() - popupWidth : below.x();
    const int x = qBound(available.left(), alignment, qMax(available.left(), available.right() + 1 - popupWidth));
    searchPopup_->setMinimumSize(0, 0);
    if (auto *lay = searchPopup_->layout())
        lay->activate();
    searchPopup_->resize(popupWidth, chromeHeight + bodyHeight);
    searchPopup_->move(x, searchPlacedAbove_ ? aboveY - searchPopup_->height() : below.y());
}

void Select::selectSearchRow(const QModelIndex &index) {
    if (!isRowSelectableAndEnabled(index) || !searchFilter_)
        return;
    const int row = searchFilter_->mapToSource(index).row();
    hidePopup();
    if (row == currentIndex() && isEditable())
        setEditText(itemText(row));
    setCurrentIndex(row);
    emit activated(row);
}

void Select::enableTextFilter() {
    auto* suggestions = completer();
    if (!suggestions) return;
    suggestions->setCompletionMode(QCompleter::PopupCompletion);
    suggestions->setFilterMode(Qt::MatchContains);
    suggestions->setCaseSensitivity(Qt::CaseInsensitive);
    suggestions->setMaxVisibleItems(maxVisibleItems());
    auto* choices = suggestions->popup();
    choices->setObjectName("selectFilterPopup");
    styleSelectRows(this, choices);
    stylePopupList(*choices);
    choices->installEventFilter(this);
}

void Select::showPopup() {
    if (!count() || !isEnabled())
        return;
    hideInlineFilterPopup();
    if (usesSearchablePopup()) {
        if (searchPopup_ && searchPopup_->isVisible())
            return;
        ensureSearchPopup();
        applySelectSearchPopupTheme(searchPopup_);
        searchFilter_->setSourceModel(model());
        searchFilter_->setFilterKeyColumn(modelColumn());
        searchList_->setModelColumn(modelColumn());
        searchList_->setRootIndex(searchFilter_->mapFromSource(rootModelIndex()));
        {
            const QSignalBlocker blocker(searchInput_);
            searchInput_->clear();
        }
        static_cast<SelectSearchFilter *>(searchFilter_)->setNeedle({});
        layoutSearchPopup(true);
        const auto curSrc = model()->index(currentIndex(), modelColumn(), rootModelIndex());
        auto mapped = searchFilter_->mapFromSource(curSrc);
        if (!isRowSelectableAndEnabled(mapped))
            mapped = static_cast<SelectSearchFilter *>(searchFilter_)->preferred(searchList_->rootIndex(), modelColumn());
        searchList_->setCurrentIndex(mapped);
        searchPopup_->show();
        searchInput_->setFocus(Qt::PopupFocusReason);
        if (mapped.isValid())
            searchList_->scrollTo(mapped, QAbstractItemView::EnsureVisible);
        return;
    }
    auto* choices = view();
    auto* popup = choices->window();
    if (popup != window() && choices->objectName() != "selectPopupList") {
        choices->setObjectName("selectPopupList");
        if (choices->viewport())
            choices->viewport()->setAutoFillBackground(false);
        styleSelectRows(this, choices);
        popup->setObjectName("selectPopup");
        preparePopupWindow(*popup);
        popup->installEventFilter(this);
        popup->setStyleSheet(
            "QFrame#selectPopup { border:1px solid transparent; padding:3px; }"
            "QAbstractItemView#selectPopupList { border:0; outline:0; background:transparent; }");
    }
    QComboBox::showPopup();
    if (popup == window() || !popup->isVisible()) return;
    if (!qFuzzyCompare(popup->windowOpacity(), 1.0))
        popup->setWindowOpacity(1.0);

    const auto refreshPopupView = [&] {
        popup->update();
        if (choices->viewport())
            choices->viewport()->update();
    };

    const auto* display = QGuiApplication::screenAt(mapToGlobal(rect().center()));
    if (!display) display = screen();
    if (!display) {
        refreshPopupView();
        return;
    }
    const auto available = display->availableGeometry().adjusted(5, 5, -5, -5);
    const QRect anchor(mapToGlobal(QPoint{}), size());
    const int below = anchor.bottom() + 1 + popupGap;
    const int above = anchor.top() - popupGap;
    const int belowSpace = available.bottom() + 1 - below;
    const int aboveSpace = above - available.top();
    const bool placeAbove = popup->height() > belowSpace && aboveSpace > belowSpace;
    const int height = qMin(popup->height(), placeAbove ? aboveSpace : belowSpace);
    if (height <= 0) {
        refreshPopupView();
        return;
    }
    int vScrollWidth = 0;
    if (auto *vbar = choices->verticalScrollBar();
        (vbar && vbar->isVisible()) || count() > maxVisibleItems()) {
        vScrollWidth = vbar ? qMax(14, vbar->sizeHint().width()) : 14;
    }
    const int popupWidth = idealPopupWidth(choices->font(), available.width(), qMax(width(), 120), 22 + vScrollWidth);
    if (popup->maximumWidth() < popupWidth)
        popup->setMaximumWidth(available.width());
    const int alignment = layoutDirection() == Qt::RightToLeft ? anchor.right() + 1 - popupWidth : anchor.left();
    const int x = qBound(available.left(), alignment, qMax(available.left(), available.right() + 1 - popupWidth));
    const QRect targetRect(x, placeAbove ? above - height : below, popupWidth, height);
    if (popup->geometry() != targetRect)
        popup->setGeometry(targetRect);
    choices->scrollTo(choices->currentIndex());
    refreshPopupView();
}

bool Select::eventFilter(QObject* watched, QEvent* event) {
    if (searchPopup_ && event->type() == QEvent::KeyPress && (watched == searchInput_ || watched == searchList_)) {
        const auto *key = static_cast<QKeyEvent *>(event);
        switch (key->key()) {
        case Qt::Key_Escape:
            hidePopup();
            return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            selectSearchRow(searchList_->currentIndex());
            return true;
        case Qt::Key_Up:
        case Qt::Key_Down:
            if (watched == searchInput_) {
                const int rows = searchFilter_->rowCount(searchList_->rootIndex());
                if (rows > 0) {
                    const int step = key->key() == Qt::Key_Down ? 1 : -1;
                    int row = searchList_->currentIndex().isValid() ? searchList_->currentIndex().row() : -1;
                    for (int tries = 0; tries < rows; ++tries) {
                        row = row < 0 ? (step > 0 ? 0 : rows - 1) : qBound(0, row + step, rows - 1);
                        const auto next = searchFilter_->index(row, modelColumn(), searchList_->rootIndex());
                        if (isRowSelectableAndEnabled(next)) {
                            searchList_->setCurrentIndex(next);
                            searchList_->scrollTo(next);
                            break;
                        }
                        if ((step < 0 && row == 0) || (step > 0 && row == rows - 1))
                            break;
                    }
                    return true;
                }
            }
            break;
        default:
            break;
        }
    }
    if (event->type() == QEvent::Hide &&
        ((searchPopup_ && watched == searchPopup_) || watched->objectName() == QLatin1String("selectPopup"))) {
        popupClosedTimer_.restart();
    }
    if (inlineFilterEnabled_ && watched == inlineFilterEditor_) {
        if (event->type() == QEvent::KeyPress) {
            const auto *key = static_cast<QKeyEvent *>(event);
            switch (key->key()) {
            case Qt::Key_Escape:
                if (isInlineFilterPopupVisible()) {
                    hideInlineFilterPopup();
                    return true;
                }
                break;
            case Qt::Key_Up:
            case Qt::Key_Down:
                if (!isInlineFilterPopupVisible()) {
                    if (key->key() == Qt::Key_Down && count() > 0) {
                        updateInlineFilter(inlineFilterEditor_->text(), true);
                        return true;
                    }
                    break;
                }
                if (inlineFilter_) {
                    const int rows = inlineFilter_->rowCount(inlineFilterList_->rootIndex());
                    if (rows > 0) {
                        const int step = key->key() == Qt::Key_Down ? 1 : -1;
                        int row = inlineFilterList_->currentIndex().isValid()
                            ? inlineFilterList_->currentIndex().row()
                            : -1;
                        for (int tries = 0; tries < rows; ++tries) {
                            row = row < 0 ? (step > 0 ? 0 : rows - 1) : qBound(0, row + step, rows - 1);
                            const auto next = inlineFilter_->index(row, modelColumn(), inlineFilterList_->rootIndex());
                            if (isRowSelectableAndEnabled(next)) {
                                inlineFilterList_->setCurrentIndex(next);
                                inlineFilterList_->scrollTo(next);
                                inlineFilterNavigated_ = true;
                                break;
                            }
                            if ((step < 0 && row == 0) || (step > 0 && row == rows - 1))
                                break;
                        }
                        return true;
                    }
                }
                break;
            case Qt::Key_Return:
            case Qt::Key_Enter:
                if (isInlineFilterPopupVisible() && inlineFilter_) {
                    const bool hasNeedle =
                        !static_cast<SelectSearchFilter *>(inlineFilter_)->needle().isEmpty();
                    if ((inlineFilterNavigated_ || hasNeedle) && inlineFilterList_->currentIndex().isValid()) {
                        selectInlineFilterRow(inlineFilterList_->currentIndex());
                        return true;
                    }
                    hideInlineFilterPopup();
                }
                break;
            default:
                break;
            }
        } else if (event->type() == QEvent::FocusIn) {
            const auto reason = static_cast<QFocusEvent *>(event)->reason();
            if (inlineFilterOpenOnFocus_ && reason != Qt::PopupFocusReason &&
                reason != Qt::ActiveWindowFocusReason) {
                const QPointer<Select> self(this);
                QTimer::singleShot(0, this, [self] {
                    if (!self || !self->inlineFilterEnabled_ || !self->isVisible() ||
                        !self->isEnabled() || !self->count() || self->isPopupCurrentlyOpen())
                        return;
                    if (!self->hasFocus() && !(self->inlineFilterEditor_ && self->inlineFilterEditor_->hasFocus()))
                        return;
                    const QString txt = self->inlineFilterEditor_ ? self->inlineFilterEditor_->text() : QString{};
                    self->updateInlineFilter(txt, true);
                });
            }
        } else if (event->type() == QEvent::MouseButtonDblClick) {
            if (inlineFilterOpenOnFocus_ && count() > 0) {
                const QPointer<Select> self(this);
                QTimer::singleShot(0, this, [self] {
                    if (self && self->isVisible() && self->isEnabled() && self->count())
                        self->updateInlineFilter(self->inlineFilterEditor_ ? self->inlineFilterEditor_->text() : QString{}, true);
                });
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            if (inlineFilterOpenOnFocus_ && mouse->button() == Qt::LeftButton &&
                inlineFilterEditor_->rect().contains(mouse->pos()) &&
                !inlineFilterEditor_->hasSelectedText() && !isPopupCurrentlyOpen() && count() > 0) {
                updateInlineFilter(inlineFilterEditor_->text(), true);
            }
        } else if (event->type() == QEvent::FocusOut) {
            QWidget *nextFocus = QApplication::focusWidget();
            if (!inlineFilterPopup_ || !nextFocus || !inlineFilterPopup_->isAncestorOf(nextFocus))
                hideInlineFilterPopup();
        } else if (event->type() == QEvent::Hide) {
            hideInlineFilterPopup();
        }
    }
    if (inlineFilterEnabled_ && event->type() == QEvent::KeyPress &&
        watched->objectName() == QLatin1String("selectPopup")) {
        const auto *key = static_cast<QKeyEvent *>(event);
        const bool hasMod = key->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
        if (!hasMod && inlineFilterEditor_ &&
            (key->key() == Qt::Key_Backspace ||
             (!key->text().isEmpty() && key->text().at(0).isPrint()))) {
            QComboBox::hidePopup();
            inlineFilterEditor_->setFocus(Qt::PopupFocusReason);
            if (key->key() == Qt::Key_Backspace)
                inlineFilterEditor_->backspace();
            else
                inlineFilterEditor_->insert(key->text());
            updateInlineFilter(inlineFilterEditor_->text(), true);
            return true;
        }
    }
    if (popupOnFocus_ && (watched == this || watched == focusPopupEditor_)) {
        if (event->type() == QEvent::FocusIn && watched == this) {
            const auto reason = static_cast<QFocusEvent *>(event)->reason();
            if (reason != Qt::PopupFocusReason && reason != Qt::ActiveWindowFocusReason &&
                reason != Qt::MouseFocusReason) {
                const QPointer<Select> self(this);
                QTimer::singleShot(0, this, [self] {
                    if (self)
                        self->maybeOpenPopupOnFocus();
                });
            }
        } else if (event->type() == QEvent::MouseButtonRelease && watched == focusPopupEditor_ && isEditable()) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton && focusPopupEditor_->rect().contains(mouse->pos()) &&
                !focusPopupEditor_->hasSelectedText()) {
                maybeOpenPopupOnFocus(false);
            }
        }
    }
    if (event->type() == QEvent::Show && watched->objectName() == "selectFilterPopup")
        static_cast<QWidget*>(watched)->setFont(font());
    if (event->type() == QEvent::Show && watched->objectName() == "selectPopup") {
        if (auto* popup = static_cast<QWidget*>(watched); !qFuzzyCompare(popup->windowOpacity(), 1.0))
            popup->setWindowOpacity(1.0);
    }
    if (event->type() == QEvent::Paint && watched->objectName() == "selectPopup") {
        paintPopupSurface(*static_cast<QWidget*>(watched));
        return true;
    }
    return QComboBox::eventFilter(watched, event);
}

void Select::hidePopup() {
    searchOpenedListHeight_ = 0;
    hideInlineFilterPopup();
    const bool hadSearchFocus =
        searchPopup_ && searchPopup_->isAncestorOf(QApplication::focusWidget());
    if (searchPopup_ && searchPopup_->isVisible()) {
        popupClosedTimer_.restart();
        searchPopup_->hide();
    } else if (isPopupCurrentlyOpen()) {
        popupClosedTimer_.restart();
    }
    QComboBox::hidePopup();
    if (hadSearchFocus && isVisible() && isEnabled()) {
        if (isEditable() && lineEdit())
            lineEdit()->setFocus(Qt::PopupFocusReason);
        else
            setFocus(Qt::PopupFocusReason);
    }
}

void Select::paintEvent(QPaintEvent *event) {
    QStyleOptionComboBox option;
    initStyleOption(&option);
    const auto arrowRect =
        style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
    const auto spec = activeThemeSpec();
    if (isEditable()) {
        QComboBox::paintEvent(event);
    } else {
        QPainter painter(this);
        style()->drawComplexControl(QStyle::CC_ComboBox, &option, &painter, this);
        const auto editField =
            style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, this);
        const int leftPad = (editField.isValid() && editField.left() > 0) ? editField.left() : 8;
        const bool rtl = layoutDirection() == Qt::RightToLeft;
        const int contentLeft = rtl
            ? (arrowRect.isValid() ? arrowRect.right() + 3 : 24)
            : leftPad;
        const int contentRight = rtl
            ? (width() - leftPad)
            : (arrowRect.isValid() ? arrowRect.left() - 2 : width() - 24);
        const QRect contentRect(contentLeft, 0, qMax(0, contentRight - contentLeft), height());
        int textOffset = 0;
        if (!option.currentIcon.isNull()) {
            const QSize iconSz = option.iconSize.isValid() ? option.iconSize : QSize(16, 16);
            const QRect iconLocal(contentRect.left(),
                                  contentRect.top() + (contentRect.height() - iconSz.height()) / 2,
                                  iconSz.width(), iconSz.height());
            option.currentIcon.paint(
                &painter,
                QStyle::visualRect(layoutDirection(), contentRect, iconLocal),
                Qt::AlignCenter,
                isEnabled() ? QIcon::Normal : QIcon::Disabled);
            textOffset = iconSz.width() + 5;
        }
        const QRect textLocal = rtl
            ? contentRect.adjusted(0, 0, -textOffset, 0)
            : contentRect.adjusted(textOffset, 0, 0, 0);
        const bool isPlaceholder = option.currentText.isEmpty() && !placeholderText().isEmpty();
        const QString displayText = isPlaceholder ? placeholderText() : option.currentText;
        QColor textColor;
        if (!isEnabled()) {
            textColor = QColor(spec.colors.textDisabled);
        } else if (isPlaceholder) {
            textColor = QColor(spec.colors.textMuted);
        } else {
            textColor = option.palette.color(QPalette::Active, QPalette::Text);
            if (!textColor.isValid())
                textColor = QColor(spec.colors.textPrimary);
        }
        painter.setFont(font());
        painter.setPen(textColor);
        const QString elided =
            fontMetrics().elidedText(displayText, Qt::ElideRight, qMax(0, textLocal.width()));
        painter.drawText(
            textLocal,
            QStyle::visualAlignment(layoutDirection(), Qt::AlignLeft | Qt::AlignVCenter) |
                Qt::TextSingleLine,
            elided);
    }
    QPainter painter(this);
    drawChevron(painter, arrowRect, isEnabled()
                    ? QColor(spec.isDark ? spec.colors.textMuted : spec.colors.textSecondary)
                    : QColor(spec.colors.textDisabled),
                Qt::DownArrow, 3.5, 1.75);
}
} // namespace quesail::ui

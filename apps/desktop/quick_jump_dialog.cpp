#include "quick_jump_dialog.hpp"
#include "quesail/i18n.hpp"

#include "quesail/navigation_display.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QEvent>
#include <QFont>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QPainter>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QShowEvent>
#include <QSize>
#include <QStringList>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>
#include <QTextCharFormat>
#include <QTextLayout>
#include <QVBoxLayout>
#include <QVariant>
#include <QVariantList>
#include <QVector>

#include <algorithm>

namespace quesail {
namespace {

constexpr int kEntryIndexRole = Qt::UserRole + 1;
constexpr int kKindRole = Qt::UserRole + 2;
constexpr int kKindLabelRole = Qt::UserRole + 3;
constexpr int kTitleRole = Qt::UserRole + 4;
constexpr int kSubtitleRole = Qt::UserRole + 5;
constexpr int kTitleRangesRole = Qt::UserRole + 6;
constexpr int kMaxQueryLength = 512;

QString kindDisplayLabel(QuickJumpKind kind) {
    switch (kind) {
    case QuickJumpKind::Tab:
        return QStringLiteral("标签页");
    case QuickJumpKind::Connection:
        return QStringLiteral("连接");
    case QuickJumpKind::Table:
        return QStringLiteral("表");
    case QuickJumpKind::View:
        return QStringLiteral("视图");
    case QuickJumpKind::Routine:
        return QStringLiteral("程序");
    }
    return QStringLiteral("对象");
}

QString kindObjectSuffix(QuickJumpKind kind) {
    switch (kind) {
    case QuickJumpKind::Tab:
        return QStringLiteral("Tab");
    case QuickJumpKind::Connection:
        return QStringLiteral("Connection");
    case QuickJumpKind::Table:
        return QStringLiteral("Table");
    case QuickJumpKind::View:
        return QStringLiteral("View");
    case QuickJumpKind::Routine:
        return QStringLiteral("Routine");
    }
    return QStringLiteral("Other");
}

QIcon kindDisplayIcon(QuickJumpKind kind) {
    using Icon = quesail::ui::QuickActionIcon;
    switch (kind) {
    case QuickJumpKind::Tab:
        return quesail::ui::quickActionIcon(Icon::Document, false);
    case QuickJumpKind::Connection:
        return quesail::ui::quickActionIcon(Icon::Plug, false);
    case QuickJumpKind::Table:
        return quesail::ui::quickActionIcon(Icon::Tables, false);
    case QuickJumpKind::View:
        return quesail::ui::quickActionIcon(Icon::Views, false);
    case QuickJumpKind::Routine:
        return quesail::ui::quickActionIcon(Icon::Functions, false);
    }
    return quesail::ui::quickActionIcon(Icon::Document, false);
}

struct BadgeColors {
    QColor background;
    QColor foreground;
    QColor border;
};

BadgeColors kindBadgeColors(QuickJumpKind kind, const quesail::ui::ThemePalette &palette,
                            quesail::ui::ThemeMode mode) {
    const bool dark = mode == quesail::ui::ThemeMode::Dark;
    switch (kind) {
    case QuickJumpKind::Tab:
        return {
            QColor(palette.bgSelected),
            QColor(dark ? QStringLiteral("#93c5fd") : palette.accent),
            QColor(dark ? QStringLiteral("#3b82f6") : palette.borderFocus),
        };
    case QuickJumpKind::Connection:
        return {QColor(palette.badgeDevBg), QColor(palette.badgeDevFg), QColor(palette.badgeDevFg)};
    case QuickJumpKind::Table:
        return {QColor(palette.bgSubtle), QColor(palette.textSecondary), QColor(palette.border)};
    case QuickJumpKind::View:
        return {QColor(palette.badgeStagingBg), QColor(palette.badgeStagingFg), QColor(palette.badgeStagingFg)};
    case QuickJumpKind::Routine:
        return {QColor(palette.badgeTestBg), QColor(palette.badgeTestFg), QColor(palette.badgeTestFg)};
    }
    return {QColor(palette.bgSubtle), QColor(palette.textSecondary), QColor(palette.border)};
}

struct MatchOutcome {
    bool matched = false;
    int score = 0;
    QVector<QPoint> titleRanges;
};

MatchOutcome evaluateEntryMatch(const QString &query, const QuickJumpEntry &entry) {
    if (query.isEmpty())
        return {true, 0, {}};

    const FuzzyMatchResult titleMatch = fuzzyMatchObjectName(query, entry.title);
    const FuzzyMatchResult subtitleMatch =
        entry.subtitle.isEmpty() ? FuzzyMatchResult{} : fuzzyMatchObjectName(query, entry.subtitle);

    if (titleMatch.matched) {
        int score = 100000 + titleMatch.score;
        if (subtitleMatch.matched)
            score += 50 + qMax(0, subtitleMatch.score / 4);
        return {true, score, titleMatch.ranges};
    }

    if (subtitleMatch.matched)
        return {true, 1000 + subtitleMatch.score, {}};

    static const QRegularExpression whitespaceRe(QStringLiteral("\\s+"));
    const QStringList tokens = query.split(whitespaceRe, Qt::SkipEmptyParts);
    if (tokens.size() > 1) {
        int tokenScore = 0;
        QVector<QPoint> combinedRanges;
        bool allMatched = true;
        for (const QString &token : tokens) {
            const FuzzyMatchResult tMatch = fuzzyMatchObjectName(token, entry.title);
            const FuzzyMatchResult sMatch =
                entry.subtitle.isEmpty() ? FuzzyMatchResult{} : fuzzyMatchObjectName(token, entry.subtitle);
            if (!tMatch.matched && !sMatch.matched) {
                allMatched = false;
                break;
            }
            if (tMatch.matched) {
                tokenScore += 100 + tMatch.score;
                for (const QPoint &range : tMatch.ranges)
                    combinedRanges.append(range);
            } else {
                tokenScore += 20 + sMatch.score;
            }
        }
        if (allMatched)
            return {true, tokenScore, combinedRanges};
    }

    return {};
}

class QuickJumpItemDelegate final : public QStyledItemDelegate {
public:
    explicit QuickJumpItemDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &) const override {
        return QSize(qMax(120, option.rect.width()), 48);
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        if (!index.isValid())
            return;

        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        const auto mode = quesail::ui::currentThemeMode();
        const auto palette = quesail::ui::themePalette(mode);
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool hovered = option.state.testFlag(QStyle::State_MouseOver);

        const QRectF cardRect = QRectF(option.rect).adjusted(2.0, 1.0, -2.0, -1.0);
        if (selected || hovered) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(selected ? palette.bgSelected : palette.bgHover));
            painter->drawRoundedRect(cardRect, 5.0, 5.0);
        }

        const QRect bounds = option.rect;
        constexpr int kPadX = 10;
        constexpr int kIconSize = 16;
        const int iconX = bounds.left() + kPadX;
        const int iconY = bounds.top() + (bounds.height() - kIconSize) / 2;
        const QIcon icon = index.data(Qt::DecorationRole).value<QIcon>();
        if (!icon.isNull()) {
            const QIcon::Mode iconMode = selected ? QIcon::Selected : QIcon::Normal;
            icon.paint(painter, QRect(iconX, iconY, kIconSize, kIconSize), Qt::AlignCenter, iconMode);
        }

        const int contentLeft = iconX + kIconSize + 10;
        const int contentWidth = qMax(0, bounds.right() - contentLeft - kPadX);
        const QString title = index.data(kTitleRole).toString();
        const QString subtitle = index.data(kSubtitleRole).toString();
        const QString kindLabel = index.data(kKindLabelRole).toString();
        const auto kind = static_cast<QuickJumpKind>(index.data(kKindRole).toInt());

        const int topY = subtitle.isEmpty() ? bounds.top() + (bounds.height() - 20) / 2 : bounds.top() + 5;
        const QRect topRow(contentLeft, topY, contentWidth, 20);

        QFont badgeFont = option.font;
        if (badgeFont.pointSizeF() > 0)
            badgeFont.setPointSizeF(qMax(8.5, badgeFont.pointSizeF() - 1.5));
        else if (badgeFont.pixelSize() > 0)
            badgeFont.setPixelSize(qMax(10, badgeFont.pixelSize() - 2));
        badgeFont.setWeight(QFont::DemiBold);

        const QFontMetrics badgeFm(badgeFont);
        const int badgeWidth = badgeFm.horizontalAdvance(kindLabel) + 12;
        constexpr int kBadgeHeight = 18;
        const QRectF badgeRect(topRow.left(), topRow.top() + (topRow.height() - kBadgeHeight) / 2.0,
                               badgeWidth, kBadgeHeight);
        const BadgeColors badgeColors = kindBadgeColors(kind, palette, mode);

        painter->setPen(QPen(badgeColors.border, 1.0));
        painter->setBrush(badgeColors.background);
        painter->drawRoundedRect(badgeRect.adjusted(0.5, 0.5, -0.5, -0.5), 4.0, 4.0);
        painter->setFont(badgeFont);
        painter->setPen(badgeColors.foreground);
        painter->drawText(badgeRect, Qt::AlignCenter, kindLabel);

        const int titleLeft = topRow.left() + badgeWidth + 8;
        const QRect titleRect(titleLeft, topRow.top(), qMax(0, topRow.right() - titleLeft + 1), topRow.height());
        if (titleRect.width() > 0 && !title.isEmpty()) {
            QFont titleFont = option.font;
            titleFont.setWeight(QFont::DemiBold);
            const QFontMetrics titleFm(titleFont);
            const QString elidedTitle = titleFm.elidedText(title, Qt::ElideRight, titleRect.width());
            const int visibleLength = elidedTitle.size() -
                (elidedTitle != title && elidedTitle.endsWith(QChar(0x2026)) ? 1 : 0);

            const QVariantList ranges = index.data(kTitleRangesRole).toList();
            QVector<QTextLayout::FormatRange> formats;
            if (!ranges.isEmpty() && visibleLength > 0) {
                QTextCharFormat matchFmt;
                if (mode == quesail::ui::ThemeMode::Dark) {
                    matchFmt.setBackground(QColor(QStringLiteral("#785212")));
                    matchFmt.setForeground(QColor(QStringLiteral("#fde68a")));
                } else {
                    matchFmt.setBackground(QColor(QStringLiteral("#ffe2a7")));
                    matchFmt.setForeground(QColor(QStringLiteral("#543508")));
                }
                for (const QVariant &value : ranges) {
                    const QPoint range = value.toPoint();
                    if (range.x() >= 0 && range.x() < visibleLength && range.y() > 0)
                        formats.append({range.x(), qMin(range.y(), visibleLength - range.x()), matchFmt});
                }
            }

            painter->setPen(QColor(palette.textPrimary));
            if (!formats.isEmpty()) {
                QTextLayout layout(elidedTitle, titleFont);
                layout.setFormats(formats);
                layout.beginLayout();
                auto line = layout.createLine();
                if (line.isValid())
                    line.setLineWidth(titleRect.width());
                layout.endLayout();
                if (line.isValid()) {
                    painter->save();
                    painter->setClipRect(titleRect, Qt::IntersectClip);
                    line.draw(painter,
                              QPointF(titleRect.left(),
                                      titleRect.top() + (titleRect.height() - line.height()) / 2.0));
                    painter->restore();
                } else {
                    painter->setFont(titleFont);
                    painter->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, elidedTitle);
                }
            } else {
                painter->setFont(titleFont);
                painter->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, elidedTitle);
            }
        }

        if (!subtitle.isEmpty()) {
            const QRect subRect(contentLeft, bounds.top() + 26, contentWidth, 17);
            if (subRect.width() > 0) {
                QFont subFont = option.font;
                if (subFont.pointSizeF() > 0)
                    subFont.setPointSizeF(qMax(8.5, subFont.pointSizeF() - 1.0));
                else if (subFont.pixelSize() > 0)
                    subFont.setPixelSize(qMax(10, subFont.pixelSize() - 1));
                const QFontMetrics subFm(subFont);
                const QString elidedSub = subFm.elidedText(subtitle, Qt::ElideRight, subRect.width());
                painter->setFont(subFont);
                painter->setPen(QColor(palette.textSecondary));
                painter->drawText(subRect, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, elidedSub);
            }
        }

        painter->restore();
    }
};

} // namespace

QuickJumpDialog::QuickJumpDialog(const QList<QuickJumpEntry> &entries, QWidget *parent)
    : quesail::ui::Dialog(parent), entries_(entries) {
    enabledKinds_.fill(true);

    setObjectName(QStringLiteral("quickJumpDialog"));
    setWindowTitle(QStringLiteral("快速跳转"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(680, 480);
    setMinimumSize(520, 360);

    const auto mode = quesail::ui::currentThemeMode();
    const auto palette = quesail::ui::themePalette(mode);
    const QString checkedChipFg =
        mode == quesail::ui::ThemeMode::Dark ? QStringLiteral("#93c5fd") : palette.accent;

    setStyleSheet(QStringLiteral(R"(
        QDialog#quickJumpDialog { background:%1; color:%2; }
        QLineEdit#quickJumpSearchInput {
            background:%3; border:1px solid %4; border-radius:6px;
            padding:5px 8px; min-height:22px; font-size:13px; color:%2;
        }
        QLineEdit#quickJumpSearchInput:focus { border-color:%5; }
        QToolButton[quickJumpChip="true"] {
            background:%6; border:1px solid %4; border-radius:11px;
            padding:3px 10px; color:%7; font-size:11px;
        }
        QToolButton[quickJumpChip="true"]:hover {
            background:%8; border-color:%5; color:%2;
        }
        QToolButton[quickJumpChip="true"]:checked {
            background:%9; border-color:%10; color:%11; font-weight:600;
        }
        QListWidget#quickJumpResultList {
            background:%3; border:1px solid %4; border-radius:6px; padding:3px; outline:0;
        }
        QLabel#quickJumpStatus, QLabel#quickJumpHint { color:%12; font-size:11px; }
    )")
                      .arg(palette.bgCanvas, palette.textPrimary, palette.bgSurface, palette.border,
                           palette.borderFocus, palette.bgSubtle, palette.textSecondary, palette.bgHover,
                           palette.bgSelected, palette.accent, checkedChipFg, palette.textMuted));

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(14, 14, 14, 12);
    rootLayout->setSpacing(10);

    searchInput_ = new quesail::ui::TextInput(this);
    searchInput_->setObjectName(QStringLiteral("quickJumpSearchInput"));
    searchInput_->setPlaceholderText(QStringLiteral("输入名称、缩写或连接关键字"));
    searchInput_->setAccessibleName(QStringLiteral("快速跳转搜索"));
    searchInput_->setMaxLength(kMaxQueryLength);
    searchInput_->setClearButtonEnabled(true);
    searchInput_->addAction(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Search, false),
                            QLineEdit::LeadingPosition);
    searchInput_->installEventFilter(this);
    rootLayout->addWidget(searchInput_);

    auto *scopeRow = new QHBoxLayout();
    scopeRow->setContentsMargins(0, 0, 0, 0);
    scopeRow->setSpacing(6);

    allScopeButton_ = new quesail::ui::Button(QStringLiteral("全部"), QStringLiteral("quickJumpScopeAll"), this);
    allScopeButton_->setProperty("quickJumpChip", true);
    allScopeButton_->setCheckable(true);
    allScopeButton_->setChecked(true);
    allScopeButton_->setFocusPolicy(Qt::NoFocus);
    scopeRow->addWidget(allScopeButton_);
    connect(allScopeButton_, &QToolButton::clicked, this, &QuickJumpDialog::onScopeAllClicked);

    constexpr QuickJumpKind kKinds[kKindCount] = {
        QuickJumpKind::Tab,
        QuickJumpKind::Connection,
        QuickJumpKind::Table,
        QuickJumpKind::View,
        QuickJumpKind::Routine,
    };
    for (int i = 0; i < kKindCount; ++i) {
        const QuickJumpKind kind = kKinds[i];
        auto *chip = new quesail::ui::Button(kindDisplayLabel(kind),
                                             QStringLiteral("quickJumpScope") + kindObjectSuffix(kind),
                                             this);
        chip->setProperty("quickJumpChip", true);
        chip->setCheckable(true);
        chip->setChecked(false);
        chip->setFocusPolicy(Qt::NoFocus);
        scopeButtons_[i] = chip;
        scopeRow->addWidget(chip);
        connect(chip, &QToolButton::clicked, this, [this, kind] { onScopeKindClicked(kind); });
    }

    scopeRow->addStretch(1);

    statusLabel_ = new QLabel(this);
    statusLabel_->setObjectName(QStringLiteral("quickJumpStatus"));
    statusLabel_->setTextFormat(Qt::PlainText);
    scopeRow->addWidget(statusLabel_);

    rootLayout->addLayout(scopeRow);

    resultList_ = new QListWidget(this);
    resultList_->setObjectName(QStringLiteral("quickJumpResultList"));
    resultList_->setAccessibleName(QStringLiteral("快速跳转结果列表"));
    resultList_->setSelectionMode(QAbstractItemView::SingleSelection);
    resultList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    resultList_->setUniformItemSizes(true);
    resultList_->setMouseTracking(true);
    resultList_->setItemDelegate(new QuickJumpItemDelegate(resultList_));
    resultList_->installEventFilter(this);
    rootLayout->addWidget(resultList_, 1);

    auto *footerRow = new QHBoxLayout();
    footerRow->setContentsMargins(0, 0, 0, 0);
    footerRow->setSpacing(8);

    hintLabel_ = new QLabel(QStringLiteral("↑↓ 选择 · Enter 跳转 · Esc 关闭"), this);
    hintLabel_->setObjectName(QStringLiteral("quickJumpHint"));
    hintLabel_->setTextFormat(Qt::PlainText);
    footerRow->addWidget(hintLabel_);
    footerRow->addStretch(1);

    closeButton_ = new quesail::ui::PushButton(QStringLiteral("关闭"), this);
    closeButton_->setObjectName(QStringLiteral("quickJumpCloseButton"));
    closeButton_->setAutoDefault(false);
    closeButton_->setDefault(false);
    footerRow->addWidget(closeButton_);

    jumpButton_ = new quesail::ui::PushButton(QStringLiteral("跳转"), this);
    jumpButton_->setObjectName(QStringLiteral("quickJumpAcceptButton"));
    jumpButton_->setProperty("primary", true);
    jumpButton_->setAutoDefault(false);
    jumpButton_->setDefault(false);
    footerRow->addWidget(jumpButton_);

    rootLayout->addLayout(footerRow);

    connect(searchInput_, &QLineEdit::textChanged, this, [this] { refreshResults(); });
    connect(resultList_, &QListWidget::currentRowChanged, this, [this](int) { updateActionStates(); });
    connect(resultList_, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem *) { acceptCurrentSelection(); });
    connect(closeButton_, &QPushButton::clicked, this, &QDialog::reject);
    connect(jumpButton_, &QPushButton::clicked, this, &QuickJumpDialog::acceptCurrentSelection);

    refreshResults();
}

QuickJumpDialog::~QuickJumpDialog() = default;

std::optional<QuickJumpEntry> QuickJumpDialog::selectedEntry() const {
    if (!resultList_)
        return std::nullopt;
    const QListWidgetItem *item = resultList_->currentItem();
    if (!item)
        return std::nullopt;
    bool ok = false;
    const int entryIndex = item->data(kEntryIndexRole).toInt(&ok);
    if (!ok || entryIndex < 0 || entryIndex >= entries_.size())
        return std::nullopt;
    return entries_.at(entryIndex);
}

void QuickJumpDialog::setQueryForTest(const QString &query) {
    if (!searchInput_)
        return;
    if (searchInput_->text() == query) {
        refreshResults();
        return;
    }
    searchInput_->setText(query);
}

void QuickJumpDialog::setKindEnabled(QuickJumpKind kind, bool enabled) {
    const int idx = kindIndex(kind);
    if (enabledKinds_[idx] == enabled)
        return;
    enabledKinds_[idx] = enabled;
    syncScopeButtons();
    refreshResults();
}

bool QuickJumpDialog::isKindEnabled(QuickJumpKind kind) const {
    return enabledKinds_[kindIndex(kind)];
}

int QuickJumpDialog::visibleMatchCount() const {
    return resultList_ ? resultList_->count() : 0;
}

QString QuickJumpDialog::query() const {
    return searchInput_ ? searchInput_->text() : QString();
}

bool QuickJumpDialog::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        const int key = keyEvent->key();

        if (watched == searchInput_ || watched == resultList_) {
            if (key == Qt::Key_Escape) {
                reject();
                return true;
            }
            if (key == Qt::Key_Return || key == Qt::Key_Enter) {
                acceptCurrentSelection();
                return true;
            }
        }

        if (watched == searchInput_) {
            if (key == Qt::Key_Down) {
                moveSelection(1);
                return true;
            }
            if (key == Qt::Key_Up) {
                moveSelection(-1);
                return true;
            }
            if (key == Qt::Key_PageDown) {
                moveSelection(8);
                return true;
            }
            if (key == Qt::Key_PageUp) {
                moveSelection(-8);
                return true;
            }
        }
    }
    return quesail::ui::Dialog::eventFilter(watched, event);
}

void QuickJumpDialog::showEvent(QShowEvent *event) {
    quesail::ui::Dialog::showEvent(event);
    if (searchInput_) {
        searchInput_->setFocus();
        searchInput_->selectAll();
    }
}

int QuickJumpDialog::kindIndex(QuickJumpKind kind) {
    switch (kind) {
    case QuickJumpKind::Tab:
        return 0;
    case QuickJumpKind::Connection:
        return 1;
    case QuickJumpKind::Table:
        return 2;
    case QuickJumpKind::View:
        return 3;
    case QuickJumpKind::Routine:
        return 4;
    }
    return 0;
}

void QuickJumpDialog::onScopeAllClicked() {
    enabledKinds_.fill(true);
    syncScopeButtons();
    refreshResults();
    if (searchInput_)
        searchInput_->setFocus();
}

void QuickJumpDialog::onScopeKindClicked(QuickJumpKind kind) {
    const bool allEnabled =
        std::all_of(enabledKinds_.cbegin(), enabledKinds_.cend(), [](bool value) { return value; });
    const int idx = kindIndex(kind);
    if (allEnabled) {
        enabledKinds_.fill(false);
        enabledKinds_[idx] = true;
    } else {
        bool onlyThisEnabled = enabledKinds_[idx];
        for (int i = 0; i < kKindCount; ++i) {
            if (i != idx && enabledKinds_[i]) {
                onlyThisEnabled = false;
                break;
            }
        }
        if (onlyThisEnabled)
            enabledKinds_.fill(true);
        else
            enabledKinds_[idx] = !enabledKinds_[idx];
    }
    syncScopeButtons();
    refreshResults();
    if (searchInput_)
        searchInput_->setFocus();
}

void QuickJumpDialog::syncScopeButtons() {
    const bool allEnabled =
        std::all_of(enabledKinds_.cbegin(), enabledKinds_.cend(), [](bool value) { return value; });
    if (allScopeButton_)
        allScopeButton_->setChecked(allEnabled);
    for (int i = 0; i < kKindCount; ++i) {
        if (scopeButtons_[i])
            scopeButtons_[i]->setChecked(!allEnabled && enabledKinds_[i]);
    }
}

void QuickJumpDialog::refreshResults() {
    if (!resultList_)
        return;

    struct RankedMatch {
        int entryIndex = 0;
        int score = 0;
        QVector<QPoint> titleRanges;
    };

    const QString trimmedQuery = searchInput_ ? searchInput_->text().trimmed().left(kMaxQueryLength) : QString();
    QVector<RankedMatch> matches;
    matches.reserve(qMin(entries_.size(), kMaxVisibleMatches));

    for (int i = 0; i < entries_.size(); ++i) {
        const QuickJumpEntry &entry = entries_.at(i);
        if (!enabledKinds_[kindIndex(entry.kind)])
            continue;
        const MatchOutcome outcome = evaluateEntryMatch(trimmedQuery, entry);
        if (outcome.matched)
            matches.append({i, outcome.score, outcome.titleRanges});
    }

    const int totalMatches = matches.size();
    const int visibleCount = qMin(totalMatches, kMaxVisibleMatches);

    if (!trimmedQuery.isEmpty() && visibleCount > 1) {
        auto byScoreDesc = [](const RankedMatch &a, const RankedMatch &b) {
            return a.score != b.score ? a.score > b.score : a.entryIndex < b.entryIndex;
        };
        if (totalMatches > visibleCount)
            std::partial_sort(matches.begin(), matches.begin() + visibleCount, matches.end(), byScoreDesc);
        else
            std::sort(matches.begin(), matches.end(), byScoreDesc);
    }

    resultList_->setUpdatesEnabled(false);
    const auto restoreResultListUpdates = qScopeGuard([this] { resultList_->setUpdatesEnabled(true); });
    resultList_->clear();

    for (int i = 0; i < visibleCount; ++i) {
        const RankedMatch &match = matches.at(i);
        const QuickJumpEntry &entry = entries_.at(match.entryIndex);
        const QString kindLabel = kindDisplayLabel(entry.kind);

        auto *item = new QListWidgetItem(resultList_);
        item->setIcon(kindDisplayIcon(entry.kind));
        item->setText(entry.subtitle.isEmpty()
                          ? QStringLiteral("[%1] %2").arg(kindLabel, entry.title)
                          : QStringLiteral("[%1] %2 — %3").arg(kindLabel, entry.title, entry.subtitle));
        item->setData(kEntryIndexRole, match.entryIndex);
        item->setData(kKindRole, static_cast<int>(entry.kind));
        item->setData(kKindLabelRole, kindLabel);
        item->setData(kTitleRole, entry.title);
        item->setData(kSubtitleRole, entry.subtitle);

        if (!match.titleRanges.isEmpty()) {
            QVariantList rangeList;
            rangeList.reserve(match.titleRanges.size());
            for (const QPoint &r : match.titleRanges)
                rangeList.append(r);
            item->setData(kTitleRangesRole, rangeList);
        }

        if (!entry.subtitle.isEmpty())
            item->setToolTip(QStringLiteral("%1\n%2").arg(entry.title, entry.subtitle));
        else
            item->setToolTip(entry.title);
    }

    if (visibleCount > 0)
        resultList_->setCurrentRow(0);

    if (statusLabel_) {
        if (totalMatches == 0)
            statusLabel_->setText(QStringLiteral("无匹配结果"));
        else if (totalMatches > visibleCount)
            statusLabel_->setText(quesail::trText(QStringLiteral("显示前 %1 项（共 %2 项匹配）")).arg(visibleCount).arg(totalMatches));
        else
            statusLabel_->setText(quesail::trText(QStringLiteral("共 %1 项")).arg(totalMatches));
    }

    updateActionStates();
}

void QuickJumpDialog::moveSelection(int delta) {
    if (!resultList_)
        return;
    const int count = resultList_->count();
    if (count <= 0)
        return;
    int nextRow = resultList_->currentRow();
    if (nextRow < 0)
        nextRow = 0;
    else
        nextRow = qBound(0, nextRow + delta, count - 1);
    resultList_->setCurrentRow(nextRow);
    if (QListWidgetItem *item = resultList_->item(nextRow))
        resultList_->scrollToItem(item, QAbstractItemView::EnsureVisible);
}

void QuickJumpDialog::acceptCurrentSelection() {
    if (selectedEntry().has_value())
        accept();
}

void QuickJumpDialog::updateActionStates() {
    if (jumpButton_)
        jumpButton_->setEnabled(selectedEntry().has_value());
}

} // namespace quesail

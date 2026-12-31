#include "quick_jump_dialog.hpp"
#include "command_registry.hpp"
#include "editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/navigation_display.hpp"
#include "quesail/query_history.hpp"
#include "quesail/query_snippets.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QIcon>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMenu>
#include <QMenuBar>
#include <QPainter>
#include <QPoint>
#include <QPointF>
#include <QRect>
#include <QRectF>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QShowEvent>
#include <QSize>
#include <QStandardPaths>
#include <QStringList>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>
#include <QTabWidget>
#include <QTextCharFormat>
#include <QTextLayout>
#include <QTimer>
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
constexpr int kShortcutRole = Qt::UserRole + 7;
constexpr int kMaxQueryLength = 512;

QString kindDisplayLabel(QuickJumpKind kind) {
    switch (kind) {
    case QuickJumpKind::Tab:
        return quesail::trText(QStringLiteral("标签页"));
    case QuickJumpKind::Connection:
        return quesail::trText(QStringLiteral("连接"));
    case QuickJumpKind::Table:
        return quesail::trText(QStringLiteral("表"));
    case QuickJumpKind::View:
        return quesail::trText(QStringLiteral("视图"));
    case QuickJumpKind::Routine:
        return quesail::trText(QStringLiteral("程序"));
    case QuickJumpKind::Action:
        return quesail::trText(QStringLiteral("动作"));
    case QuickJumpKind::History:
        return quesail::trText(QStringLiteral("历史"));
    case QuickJumpKind::Snippet:
        return quesail::trText(QStringLiteral("片段"));
    }
    return quesail::trText(QStringLiteral("对象"));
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
    case QuickJumpKind::Action:
        return QStringLiteral("Action");
    case QuickJumpKind::History:
        return QStringLiteral("History");
    case QuickJumpKind::Snippet:
        return QStringLiteral("Snippet");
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
    case QuickJumpKind::Action:
        return quesail::ui::quickActionIcon(Icon::Run, false);
    case QuickJumpKind::History:
        return quesail::ui::quickActionIcon(Icon::Query, false);
    case QuickJumpKind::Snippet:
        return quesail::ui::quickActionIcon(Icon::Folder, false);
    }
    return quesail::ui::quickActionIcon(Icon::Document, false);
}

struct BadgeColors {
    QColor background;
    QColor foreground;
    QColor border;
};

BadgeColors kindBadgeColors(QuickJumpKind kind, const ThemeColorTokens &c) {
    switch (kind) {
    case QuickJumpKind::Tab:
        return {QColor(c.bgSelected), QColor(c.accent), QColor(c.accentBorder)};
    case QuickJumpKind::Connection:
        return {QColor(c.badgeDevBg), QColor(c.badgeDevFg), QColor(c.badgeDevFg)};
    case QuickJumpKind::Table:
        return {QColor(c.bgSubtle), QColor(c.textSecondary), QColor(c.border)};
    case QuickJumpKind::View:
        return {QColor(c.badgeStagingBg), QColor(c.badgeStagingFg), QColor(c.badgeStagingFg)};
    case QuickJumpKind::Routine:
        return {QColor(c.badgeTestBg), QColor(c.badgeTestFg), QColor(c.badgeTestFg)};
    case QuickJumpKind::Action:
        return {QColor(c.accentSoft), QColor(c.accent), QColor(c.accentBorder)};
    case QuickJumpKind::History:
        return {QColor(c.bgSubtle), QColor(c.warning), QColor(c.border)};
    case QuickJumpKind::Snippet:
        return {QColor(c.badgeDevBg), QColor(c.success), QColor(c.border)};
    }
    return {QColor(c.bgSubtle), QColor(c.textSecondary), QColor(c.border)};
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
    const FuzzyMatchResult sqlMatch =
        entry.sqlText.isEmpty() ? FuzzyMatchResult{} : fuzzyMatchObjectName(query, entry.sqlText.left(256));

    if (titleMatch.matched) {
        int score = 100000 + titleMatch.score;
        if (subtitleMatch.matched)
            score += 50 + qMax(0, subtitleMatch.score / 4);
        if (sqlMatch.matched)
            score += 20;
        return {true, score, titleMatch.ranges};
    }

    if (subtitleMatch.matched)
        return {true, 1000 + subtitleMatch.score, {}};

    if (sqlMatch.matched)
        return {true, 500 + sqlMatch.score, {}};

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
            const FuzzyMatchResult qMatch =
                entry.sqlText.isEmpty() ? FuzzyMatchResult{} : fuzzyMatchObjectName(token, entry.sqlText.left(256));
            if (!tMatch.matched && !sMatch.matched && !qMatch.matched) {
                allMatched = false;
                break;
            }
            if (tMatch.matched) {
                tokenScore += 100 + tMatch.score;
                for (const QPoint &range : tMatch.ranges)
                    combinedRanges.append(range);
            } else if (sMatch.matched) {
                tokenScore += 20 + sMatch.score;
            } else {
                tokenScore += 10 + qMatch.score;
            }
        }
        if (allMatched)
            return {true, tokenScore, combinedRanges};
    }

    return {};
}

QString cleanActionLabel(QString raw) {
    raw.replace(QStringLiteral("&&"), QStringLiteral("\x01"));
    raw.remove(QLatin1Char('&'));
    raw.replace(QStringLiteral("\x01"), QStringLiteral("&"));
    return raw.trimmed();
}

QString compactSqlPreview(QString sql) {
    sql = sql.simplified();
    if (sql.size() > 120)
        sql = sql.left(120) + QStringLiteral("...");
    return sql;
}

QString resolveDataDirectoryFromWidget(QWidget *widget) {
    for (QWidget *cur = widget; cur; cur = cur->parentWidget()) {
        const QString prop = cur->property("quesailDataDirectory").toString().trimmed();
        if (!prop.isEmpty())
            return prop;
    }
    const QString fallback = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!fallback.isEmpty() && QFileInfo::exists(fallback))
        return fallback;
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

        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool hovered = option.state.testFlag(QStyle::State_MouseOver);

        const QRectF cardRect = QRectF(option.rect).adjusted(2.0, 1.0, -2.0, -1.0);
        if (selected || hovered) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(selected ? c.bgSelected : c.bgHover));
            painter->drawRoundedRect(cardRect, 3.0, 3.0);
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
        int contentRight = bounds.right() - kPadX;

        const QString shortcutText = index.data(kShortcutRole).toString();
        if (!shortcutText.isEmpty()) {
            QFont keyFont = option.font;
            if (keyFont.pointSizeF() > 0)
                keyFont.setPointSizeF(qMax(8.0, keyFont.pointSizeF() - 1.5));
            else if (keyFont.pixelSize() > 0)
                keyFont.setPixelSize(qMax(9, keyFont.pixelSize() - 2));
            const QFontMetrics keyFm(keyFont);
            const int pillW = keyFm.horizontalAdvance(shortcutText) + 12;
            constexpr int pillH = 18;
            const QRectF pillRect(contentRight - pillW,
                                  bounds.top() + (bounds.height() - pillH) / 2.0,
                                  pillW, pillH);
            painter->setPen(QPen(QColor(c.border), 1.0));
            painter->setBrush(QColor(c.bgSubtle));
            painter->drawRoundedRect(pillRect, 2.0, 2.0);
            painter->setFont(keyFont);
            painter->setPen(QColor(c.textSecondary));
            painter->drawText(pillRect, Qt::AlignCenter, shortcutText);
            contentRight -= pillW + 8;
        }

        const int contentWidth = qMax(0, contentRight - contentLeft);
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
        const BadgeColors badgeColors = kindBadgeColors(kind, c);

        painter->setPen(QPen(badgeColors.border, 1.0));
        painter->setBrush(badgeColors.background);
        painter->drawRoundedRect(badgeRect.adjusted(0.5, 0.5, -0.5, -0.5), 2.0, 2.0);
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
                matchFmt.setBackground(QColor(c.accentSoft));
                matchFmt.setForeground(QColor(c.accent));
                matchFmt.setFontWeight(QFont::Bold);
                for (const QVariant &value : ranges) {
                    const QPoint range = value.toPoint();
                    if (range.x() >= 0 && range.x() < visibleLength && range.y() > 0)
                        formats.append({range.x(), qMin(range.y(), visibleLength - range.x()), matchFmt});
                }
            }

            painter->setPen(QColor(c.textPrimary));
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
                painter->setPen(QColor(c.textSecondary));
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
    setWindowTitle(quesail::trText(QStringLiteral("统一命令面板")));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(740, 510);
    setMinimumSize(560, 380);

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(14, 14, 14, 12);
    rootLayout->setSpacing(10);

    searchInput_ = new quesail::ui::TextInput(this);
    searchInput_->setObjectName(QStringLiteral("quickJumpSearchInput"));
    searchInput_->setPlaceholderText(quesail::trText(
        QStringLiteral("搜索标签、对象、菜单动作、历史或片段（前缀 > 动作 · # 对象 · ! 历史 · / 片段）")));
    searchInput_->setAccessibleName(quesail::trText(QStringLiteral("统一命令面板搜索")));
    searchInput_->setMaxLength(kMaxQueryLength);
    searchInput_->setClearButtonEnabled(true);
    searchInput_->addAction(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Search, false),
                            QLineEdit::LeadingPosition);
    searchInput_->installEventFilter(this);
    rootLayout->addWidget(searchInput_);

    auto *scopeRow = new QHBoxLayout();
    scopeRow->setContentsMargins(0, 0, 0, 0);
    scopeRow->setSpacing(5);

    allScopeButton_ = new quesail::ui::Button(quesail::trText(QStringLiteral("全部")),
                                              QStringLiteral("quickJumpScopeAll"), this);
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
        QuickJumpKind::Action,
        QuickJumpKind::History,
        QuickJumpKind::Snippet,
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
    resultList_->setAccessibleName(quesail::trText(QStringLiteral("统一命令面板结果列表")));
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

    hintLabel_ = new QLabel(quesail::trText(QStringLiteral("↑↓ 选择 · Enter 执行 / 跳转 · Esc 关闭")), this);
    hintLabel_->setObjectName(QStringLiteral("quickJumpHint"));
    hintLabel_->setTextFormat(Qt::PlainText);
    footerRow->addWidget(hintLabel_);
    footerRow->addStretch(1);

    closeButton_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    closeButton_->setObjectName(QStringLiteral("quickJumpCloseButton"));
    closeButton_->setAutoDefault(false);
    closeButton_->setDefault(false);
    footerRow->addWidget(closeButton_);

    jumpButton_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("执行")), this);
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

    if (parent != nullptr)
        populateUnifiedPaletteSources(parent);

    applyPaletteTheme();
    quesail::ui::bindThemeRefresh(this, [this] { applyPaletteTheme(); });

    refreshResults();
}

QuickJumpDialog::~QuickJumpDialog() = default;

void QuickJumpDialog::applyPaletteTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(R"(
        QDialog#quickJumpDialog { background:%1; color:%2; }
        QLineEdit#quickJumpSearchInput {
            background:%3; border:1px solid %4; border-radius:3px;
            padding:5px 8px 5px 4px; min-height:22px; font-size:13px; color:%2;
        }
        QLineEdit#quickJumpSearchInput:focus { border-color:%5; }
        QToolButton[quickJumpChip="true"] {
            background:%6; border:1px solid %4; border-radius:3px;
            padding:3px 9px; color:%7; font-size:11px;
        }
        QToolButton[quickJumpChip="true"]:hover {
            background:%8; border-color:%5; color:%2;
        }
        QToolButton[quickJumpChip="true"]:checked {
            background:%9; border-color:%10; color:%11; font-weight:600;
        }
        QListWidget#quickJumpResultList {
            background:%3; border:1px solid %4; border-radius:3px; padding:3px; outline:0;
        }
        QLabel#quickJumpStatus, QLabel#quickJumpHint { color:%12; font-size:11px; }
    )")
                      .arg(c.bgCanvas, c.textPrimary, c.bgSurface, c.border,
                           c.borderFocus, c.bgSubtle, c.textSecondary, c.bgHover,
                           c.bgSelected, c.accentBorder, c.accent, c.textMuted));
    if (resultList_ && resultList_->viewport())
        resultList_->viewport()->update();
}

QList<QuickJumpEntry> QuickJumpDialog::collectRegisteredCommandEntries(QWidget *rootWindow,
                                                                        QSet<QString> *claimedActionNames) {
    QList<QuickJumpEntry> out;
    if (!rootWindow)
        return out;
    QWidget *win = rootWindow->window() ? rootWindow->window() : rootWindow;
    auto *registry = win->findChild<quesail::ui::CommandRegistry *>();
    if (!registry)
        return out;
    const auto commands = registry->allCommands();
    for (int i = 0; i < int(commands.size()); ++i) {
        const auto &desc = commands.at(i);
        if (claimedActionNames) {
            if (!desc.actionObjectName.isEmpty())
                claimedActionNames->insert(desc.actionObjectName);
            if (!desc.id.isEmpty())
                claimedActionNames->insert(desc.id);
        }
        if (!registry->isEnabled(desc.id))
            continue;
        QuickJumpEntry entry;
        entry.kind = QuickJumpKind::Action;
        entry.id = QStringLiteral("cmd:%1").arg(desc.id);
        entry.title = quesail::trText(desc.titleKey);
        entry.subtitle = desc.categoryPath.isEmpty()
            ? quesail::trText(QStringLiteral("菜单命令"))
            : quesail::trText(QStringLiteral("菜单 · %1")).arg(quesail::trText(desc.categoryPath));
        entry.shortcutText = desc.defaultShortcut.isEmpty()
            ? QString{}
            : QKeySequence(desc.defaultShortcut).toString(QKeySequence::NativeText);
        QPointer<quesail::ui::CommandRegistry> regGuard(registry);
        const QString cmdId = desc.id;
        entry.callback = [regGuard, cmdId] {
            if (!regGuard)
                return;
            QTimer::singleShot(0, regGuard, [regGuard, cmdId] {
                if (regGuard)
                    regGuard->execute(cmdId);
            });
        };
        out.append(std::move(entry));
    }
    return out;
}

QList<QuickJumpEntry> QuickJumpDialog::collectMenuActionEntries(QWidget *rootWindow) {
    QList<QuickJumpEntry> out;
    if (!rootWindow)
        return out;
    QWidget *win = rootWindow->window() ? rootWindow->window() : rootWindow;
    QSet<QAction *> seen;

    auto appendAction = [&](QAction *act, const QString &menuPath) {
        if (!act || seen.contains(act))
            return;
        seen.insert(act);
        if (act->isSeparator() || !act->isVisible() || !act->isEnabled())
            return;
        if (act->menu())
            return;
        const QString title = cleanActionLabel(act->text());
        if (title.isEmpty())
            return;
        QuickJumpEntry entry;
        entry.kind = QuickJumpKind::Action;
        entry.id = act->objectName().isEmpty()
            ? QStringLiteral("act:%1:%2").arg(menuPath, title)
            : QStringLiteral("act:%1").arg(act->objectName());
        entry.title = title;
        entry.subtitle = menuPath.isEmpty()
            ? quesail::trText(QStringLiteral("菜单命令"))
            : quesail::trText(QStringLiteral("菜单 · %1")).arg(menuPath);
        entry.shortcutText = act->shortcut().toString(QKeySequence::NativeText);
        entry.action = act;
        out.append(std::move(entry));
    };

    std::function<void(QMenu *, const QString &)> walkMenu = [&](QMenu *menu, const QString &prefix) {
        if (!menu)
            return;
        const QString menuTitle = cleanActionLabel(menu->title());
        const QString path = prefix.isEmpty() ? menuTitle
            : (menuTitle.isEmpty() ? prefix : (prefix + QStringLiteral(" / ") + menuTitle));
        for (QAction *act : menu->actions()) {
            if (!act)
                continue;
            if (act->menu())
                walkMenu(act->menu(), path);
            else
                appendAction(act, path);
        }
    };

    if (auto *bar = win->findChild<QMenuBar *>()) {
        for (QAction *topAct : bar->actions()) {
            if (topAct && topAct->menu())
                walkMenu(topAct->menu(), {});
            else
                appendAction(topAct, {});
        }
    }
    for (QAction *act : win->findChildren<QAction *>())
        appendAction(act, {});

    return out;
}

QList<QuickJumpEntry> QuickJumpDialog::collectHistoryEntries(const QString &historyDbPath, int limit) {
    QList<QuickJumpEntry> out;
    if (historyDbPath.isEmpty() || !QFileInfo::exists(historyDbPath))
        return out;
    try {
        QueryHistoryStore store(historyDbPath);
        QueryHistoryFilter filter;
        filter.limit = qBound(1, limit, 200);
        const QVector<QueryHistoryEntry> rows = store.query(filter);
        QSet<QString> seenSql;
        for (const QueryHistoryEntry &row : rows) {
            const QString trimmed = row.sql.trimmed();
            if (trimmed.isEmpty() || seenSql.contains(trimmed))
                continue;
            seenSql.insert(trimmed);
            QuickJumpEntry entry;
            entry.kind = QuickJumpKind::History;
            entry.id = QStringLiteral("hist:%1").arg(row.id);
            entry.title = compactSqlPreview(trimmed);
            QStringList subParts;
            if (!row.connectionName.isEmpty())
                subParts << row.connectionName;
            if (!row.database.isEmpty())
                subParts << row.database;
            if (row.executedAtUtcMs > 0) {
                subParts << QDateTime::fromMSecsSinceEpoch(row.executedAtUtcMs)
                                .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            }
            entry.subtitle = subParts.isEmpty()
                ? quesail::trText(QStringLiteral("本地查询历史"))
                : subParts.join(QStringLiteral(" · "));
            entry.connectionId = row.profileId;
            entry.sqlText = trimmed;
            out.append(std::move(entry));
        }
    } catch (...) {
        return {};
    }
    return out;
}

QList<QuickJumpEntry> QuickJumpDialog::collectSnippetEntries(const QString &localStoreFilePath, int limit) {
    QList<QuickJumpEntry> out;
    if (localStoreFilePath.isEmpty() || !QFileInfo::exists(localStoreFilePath))
        return out;
    try {
        const QuerySnippetLibrary lib = loadQuerySnippets(localStoreFilePath);
        QHash<QString, QString> groupNames;
        for (const QuerySnippetGroup &g : lib.groups)
            groupNames.insert(g.id, g.name);
        const int cap = qBound(1, limit, 500);
        for (const QuerySnippet &s : lib.snippets) {
            if (s.archived)
                continue;
            QuickJumpEntry entry;
            entry.kind = QuickJumpKind::Snippet;
            entry.id = QStringLiteral("snippet:%1").arg(s.id);
            entry.title = s.name.isEmpty() ? compactSqlPreview(s.sql) : s.name;
            QStringList subParts;
            const QString grp = groupNames.value(s.groupId);
            if (!grp.isEmpty())
                subParts << grp;
            if (!s.description.isEmpty())
                subParts << s.description.simplified().left(48);
            const QString sqlPreview = compactSqlPreview(s.sql);
            if (!sqlPreview.isEmpty())
                subParts << sqlPreview;
            entry.subtitle = subParts.isEmpty()
                ? quesail::trText(QStringLiteral("已保存 SQL 片段"))
                : subParts.join(QStringLiteral(" · "));
            entry.sqlText = s.sql;
            out.append(std::move(entry));
            if (out.size() >= cap)
                break;
        }
    } catch (...) {
        return {};
    }
    return out;
}

void QuickJumpDialog::populateUnifiedPaletteSources(QWidget *parentWidget) {
    QSet<QString> existingIds;
    for (const QuickJumpEntry &e : entries_) {
        if (!e.id.isEmpty())
            existingIds.insert(e.id);
    }
    auto appendUnique = [&](const QList<QuickJumpEntry> &list) {
        for (const QuickJumpEntry &e : list) {
            if (!e.id.isEmpty() && existingIds.contains(e.id))
                continue;
            if (!e.id.isEmpty())
                existingIds.insert(e.id);
            entries_.append(e);
        }
    };

    QSet<QString> claimedActions;
    appendUnique(collectRegisteredCommandEntries(parentWidget, &claimedActions));
    for (const QString &name : claimedActions)
        existingIds.insert(QStringLiteral("act:") + name);
    appendUnique(collectMenuActionEntries(parentWidget));
    const QString dataDir = resolveDataDirectoryFromWidget(parentWidget);
    if (!dataDir.isEmpty()) {
        appendUnique(collectHistoryEntries(quesail::queryHistoryPath(dataDir), 60));
        appendUnique(collectSnippetEntries(quesail::localStorePath(dataDir), 100));
    }
}

void QuickJumpDialog::addEntries(const QList<QuickJumpEntry> &extraEntries) {
    entries_.append(extraEntries);
    refreshResults();
}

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
    case QuickJumpKind::Action:
        return 5;
    case QuickJumpKind::History:
        return 6;
    case QuickJumpKind::Snippet:
        return 7;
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

    QString trimmedQuery = searchInput_ ? searchInput_->text().trimmed().left(kMaxQueryLength) : QString();
    std::optional<QVector<QuickJumpKind>> prefixScope;
    if (trimmedQuery.startsWith(QLatin1Char('>'))) {
        prefixScope = QVector<QuickJumpKind>{QuickJumpKind::Action};
        trimmedQuery = trimmedQuery.mid(1).trimmed();
    } else if (trimmedQuery.startsWith(QLatin1Char('#')) || trimmedQuery.startsWith(QLatin1Char('@'))) {
        prefixScope = QVector<QuickJumpKind>{
            QuickJumpKind::Connection, QuickJumpKind::Table, QuickJumpKind::View, QuickJumpKind::Routine
        };
        trimmedQuery = trimmedQuery.mid(1).trimmed();
    } else if (trimmedQuery.startsWith(QLatin1Char('!'))) {
        prefixScope = QVector<QuickJumpKind>{QuickJumpKind::History};
        trimmedQuery = trimmedQuery.mid(1).trimmed();
    } else if (trimmedQuery.startsWith(QLatin1Char('/'))) {
        prefixScope = QVector<QuickJumpKind>{QuickJumpKind::Snippet};
        trimmedQuery = trimmedQuery.mid(1).trimmed();
    }

    QVector<RankedMatch> matches;
    matches.reserve(qMin(entries_.size(), kMaxVisibleMatches));

    for (int i = 0; i < entries_.size(); ++i) {
        const QuickJumpEntry &entry = entries_.at(i);
        if (!enabledKinds_[kindIndex(entry.kind)])
            continue;
        if (prefixScope && !prefixScope->contains(entry.kind))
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
        item->setData(kShortcutRole, entry.shortcutText);

        if (!match.titleRanges.isEmpty()) {
            QVariantList rangeList;
            rangeList.reserve(match.titleRanges.size());
            for (const QPoint &r : match.titleRanges)
                rangeList.append(r);
            item->setData(kTitleRangesRole, rangeList);
        }

        if (!entry.sqlText.isEmpty()) {
            item->setToolTip(QStringLiteral("%1\n\n%2")
                                 .arg(entry.subtitle, entry.sqlText.left(1024)));
        } else if (!entry.subtitle.isEmpty()) {
            item->setToolTip(QStringLiteral("%1\n%2").arg(entry.title, entry.subtitle));
        } else {
            item->setToolTip(entry.title);
        }
    }

    if (visibleCount > 0)
        resultList_->setCurrentRow(0);

    if (statusLabel_) {
        if (totalMatches == 0)
            statusLabel_->setText(quesail::trText(QStringLiteral("无匹配结果")));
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
    const auto chosen = selectedEntry();
    if (!chosen)
        return;
    accept();
    dispatchActivatedEntry(*chosen);
}

void QuickJumpDialog::dispatchActivatedEntry(const QuickJumpEntry &entry) {
    if (entry.callback) {
        entry.callback();
        return;
    }
    if (entry.kind == QuickJumpKind::Action && entry.action) {
        QPointer<QAction> act = entry.action;
        QTimer::singleShot(0, act, [act] {
            if (act && act->isEnabled())
                act->trigger();
        });
        return;
    }
    if ((entry.kind == QuickJumpKind::History || entry.kind == QuickJumpKind::Snippet) &&
        !entry.sqlText.isEmpty()) {
        emit sqlEntryActivated(entry.sqlText, entry);
        if (QClipboard *cb = QApplication::clipboard())
            cb->setText(entry.sqlText);
        QWidget *win = parentWidget() ? parentWidget()->window() : nullptr;
        if (win) {
            if (auto *tabs = win->findChild<QTabWidget *>(QStringLiteral("queryTabs"))) {
                if (QWidget *cur = tabs->currentWidget()) {
                    if (auto *ed = cur->findChild<SqlEditor *>()) {
                        if (!ed->isReadOnly()) {
                            if (entry.kind == QuickJumpKind::Snippet)
                                ed->insertSnippetWithPlaceholders(entry.sqlText);
                            else
                                ed->textCursor().insertText(entry.sqlText);
                            ed->setFocus();
                            return;
                        }
                    }
                }
            }
        }
    }
}

void QuickJumpDialog::updateActionStates() {
    const auto chosen = selectedEntry();
    if (jumpButton_) {
        jumpButton_->setEnabled(chosen.has_value());
        if (chosen && chosen->kind == QuickJumpKind::Action)
            jumpButton_->setText(quesail::trText(QStringLiteral("执行")));
        else if (chosen && (chosen->kind == QuickJumpKind::History || chosen->kind == QuickJumpKind::Snippet))
            jumpButton_->setText(quesail::trText(QStringLiteral("插入 / 复制")));
        else
            jumpButton_->setText(quesail::trText(QStringLiteral("跳转")));
    }
}

} // namespace quesail

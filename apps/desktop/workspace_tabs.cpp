#include "workspace_tabs.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "search_highlights.hpp"

#include <QCursor>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLayout>
#include <QLineEdit>
#include <QPainter>
#include <QPaintEvent>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <optional>

namespace quesail::ui {
namespace {
constexpr auto pinnedProperty = "workspaceTabPinned";
constexpr auto titleProperty = "workspacePinnedTitle";
constexpr auto baseTitleProperty = "workspaceBaseTitle";
constexpr auto customTitleProperty = "workspaceCustomTitle";
constexpr auto recentProperty = "workspaceTabRecency";
constexpr auto accentColorProperty = "workspaceTabAccentColor";
constexpr auto unsavedSuffix = " *";

class WorkspaceTabStyle final : public QProxyStyle {
    static constexpr int closeTrailingPadding = 1;
    static QStyle* freshBase() {
        auto* base=QStyleFactory::create(QApplication::style()->objectName());
        return base?base:QStyleFactory::create("Fusion");
    }
public:
    WorkspaceTabStyle():QProxyStyle(freshBase()){}
    int pixelMetric(PixelMetric metric, const QStyleOption* option = nullptr,
                    const QWidget* widget = nullptr) const override {
        if (metric == PM_TabBarTabHSpace) {
            return (widget && widget->property("compactWorkspaceTabs").toBool()) ? 6 : 10;
        }
        const int size = QProxyStyle::pixelMetric(metric, option, widget);
        return metric == PM_TabCloseIndicatorWidth ? size + closeTrailingPadding : size;
    }
    int styleHint(StyleHint hint,const QStyleOption* option=nullptr,const QWidget* widget=nullptr,QStyleHintReturn* result=nullptr) const override {
        if(hint==QStyle::SH_TabBar_CloseButtonPosition)return QTabBar::RightSide;
        return QProxyStyle::styleHint(hint,option,widget,result);
    }
    void drawPrimitive(PrimitiveElement element,const QStyleOption* option,QPainter* painter,const QWidget* widget=nullptr) const override {
        if(element!=QStyle::PE_IndicatorTabClose || !option || !painter) {
            QProxyStyle::drawPrimitive(element,option,painter,widget);return;
        }
        // The macOS style hides the selected-tab glyph against our light theme.
        // Keep Qt's native button and hit testing, with a visible themed glyph.
        painter->save();painter->setRenderHint(QPainter::Antialiasing);
        // Reserve room after the glyph and hover background inside Qt's close button.
        auto iconArea = QRectF(option->rect);
        if (option->direction == Qt::RightToLeft)
            iconArea.adjust(closeTrailingPadding, 0, 0, 0);
        else
            iconArea.adjust(0, 0, -closeTrailingPadding, 0);
        const auto &c = quesail::activeThemeSpec().colors;
        const auto center = iconArea.center();
        if(option->state & QStyle::State_MouseOver) {
            painter->setPen(Qt::NoPen);painter->setBrush(QColor(c.bgHover));
            painter->drawRoundedRect(QRectF(center.x()-8,center.y()-8,16,16),3,3);
        }
        painter->setPen(QPen(QColor(option->state & QStyle::State_Enabled?c.textSecondary:c.textDisabled),1.4,Qt::SolidLine,Qt::RoundCap));
        painter->drawLine(center+QPointF(-3.5,-3.5),center+QPointF(3.5,3.5));
        painter->drawLine(center+QPointF(-3.5,3.5),center+QPointF(3.5,-3.5));painter->restore();
    }
    void drawControl(ControlElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget = nullptr) const override {
        if (element == QStyle::CE_TabBarTabLabel && option && painter && widget) {
            const QString filter = widget->property("workspaceTabFilterText").toString().trimmed();
            if (!filter.isEmpty()) {
                if (const auto* tabOpt = qstyleoption_cast<const QStyleOptionTab*>(option)) {
                    QStyleOptionTab bgOpt(*tabOpt);
                    bgOpt.text.clear();
                    QProxyStyle::drawControl(element, &bgOpt, painter, widget);
                    const QRect textRect = subElementRect(QStyle::SE_TabBarTabText, tabOpt, widget);
                    const QColor fg = tabOpt->palette.color(
                        (tabOpt->state & QStyle::State_Enabled) ? QPalette::Active : QPalette::Disabled,
                        QPalette::WindowText);
                    drawHighlightedLabelText(painter, textRect, widget->font(), fg, tabOpt->text,
                                             Qt::AlignLeft | Qt::AlignVCenter, filter, false,
                                             Qt::CaseInsensitive, Qt::ElideMiddle);
                    return;
                }
            }
        }
        QProxyStyle::drawControl(element, option, painter, widget);
    }
};
class WorkspaceTabBar final : public QTabBar {
public:
    explicit WorkspaceTabBar(QWidget* parent) : QTabBar(parent), dropMarker_(new QFrame(this)) {
        auto* closeStyle = new WorkspaceTabStyle;
        closeStyle->setParent(this);
        setStyle(closeStyle);
        setObjectName("workspaceTabBar");
        setExpanding(false);
        setMovable(true);
        setMouseTracking(true);
        setElideMode(Qt::ElideMiddle);
        setUsesScrollButtons(true);
        dropMarker_->setAttribute(Qt::WA_TransparentForMouseEvents);
        quesail::ui::bindThemeRefresh(this, [this] {
            dropMarker_->setStyleSheet(QStringLiteral("QFrame { background:%1; border:0; }")
                                           .arg(quesail::activeThemeSpec().colors.accent));
        });
        dropMarker_->hide();
    }

    int preferredWidth(int index) const { return tabSizeHint(index).width(); }

    void updateCloseButtons(int hoverIndex) {
        for (int i = 0; i < count(); ++i)
            if (auto* button = tabButton(i, QTabBar::RightSide))
                button->setVisible(isTabVisible(i) &&
                                   (!hoverClose || i == currentIndex() || i == hoverIndex));
    }

    bool hoverClose = true;

protected:
    QSize tabSizeHint(int index) const override {
        auto size = QTabBar::tabSizeHint(index);
        if (tabData(index).toBool()) {
            size.setWidth(qMin(size.width(), qMax(24, iconSize().width() + 10)));
            return size;
        }
        const bool compact = property("compactWorkspaceTabs").toBool();
        const int textW = fontMetrics().horizontalAdvance(tabText(index));
        const int iconW = tabIcon(index).isNull() ? 0 : iconSize().width() + 4;
        const auto* closeBtn = tabButton(index, QTabBar::RightSide);
        const int closeW = closeBtn ? closeBtn->sizeHint().width() + 3 : (!tabData(index).toBool() ? 19 : 0);
        const int pad = compact ? 14 : 20;
        const int idealWidth = textW + iconW + closeW + pad;
        const int minW = compact ? 48 : 60;
        const int maxW = compact ? 164 : 210;
        size.setWidth(qBound(minW, qMin(size.width(), idealWidth), maxW));
        return size;
    }

    QSize minimumTabSizeHint(int index) const override {
        return QTabBar::minimumTabSizeHint(index).boundedTo(tabSizeHint(index));
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && tabAt(event->pos()) >= 0)
            dragOrigin_ = event->pos();
        QTabBar::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        QTabBar::mouseMoveEvent(event);
        const int index = tabAt(event->pos());
        updateCloseButtons(index);
        const bool dragging = event->buttons().testFlag(Qt::LeftButton) && dragOrigin_ &&
                              (event->pos() - *dragOrigin_).manhattanLength() >= QApplication::startDragDistance();
        if (dragging && index >= 0) {
            const auto destination = tabRect(index);
            const int edge = event->pos().x() < destination.center().x() ? destination.left() : destination.right();
            dropMarker_->setGeometry(qBound(0, edge, width() - 2), 2, 2, qMax(1, height() - 4));
            dropMarker_->show();
            dropMarker_->raise();
        } else {
            dropMarker_->hide();
        }
    }

    void leaveEvent(QEvent* event) override {
        QTabBar::leaveEvent(event);
        updateCloseButtons(-1);
        dropMarker_->hide();
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        dragOrigin_.reset();
        dropMarker_->hide();
        const int index = tabAt(event->pos());
        if (event->button() == Qt::MiddleButton && index >= 0) {
            if (!tabData(index).toBool())
                emit tabCloseRequested(index);
            event->accept();
            return;
        }
        QTabBar::mouseReleaseEvent(event);
    }

    void wheelEvent(QWheelEvent* event) override {
        if (!handleTabBarWheelEvent(this, event))
            QTabBar::wheelEvent(event);
    }

    void paintEvent(QPaintEvent* event) override {
        QTabBar::paintEvent(event);
        auto* tabsWidget = qobject_cast<QTabWidget*>(parentWidget());
        if (!tabsWidget)
            return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        for (int i = 0; i < count(); ++i) {
            if (!isTabVisible(i))
                continue;
            const QWidget* page = tabsWidget->widget(i);
            if (!page)
                continue;
            const QColor accent = page->property(accentColorProperty).value<QColor>();
            if (!accent.isValid())
                continue;
            const QRect rect = tabRect(i);
            if (rect.width() < 12)
                continue;
            const QRectF stripe(rect.left() + 4.0, rect.top() + 1.5, rect.width() - 8.0, 2.5);
            painter.setPen(Qt::NoPen);
            painter.setBrush(accent);
            painter.drawRoundedRect(stripe, 1.25, 1.25);
        }
    }

private:
    QFrame* dropMarker_;
    std::optional<QPoint> dragOrigin_;
};

bool matchesTab(const QString& title, const QString& context, const QString& needle) {
    if (needle.isEmpty() || title.contains(needle, Qt::CaseInsensitive) ||
        context.contains(needle, Qt::CaseInsensitive))
        return true;
    qsizetype from = 0;
    for (QChar character : needle.toCaseFolded()) {
        const auto next = title.indexOf(character, from, Qt::CaseInsensitive);
        if (next < 0)
            return false;
        from = next + 1;
    }
    return true;
}
} // namespace

bool handleTabBarWheelEvent(QTabBar* bar, QWheelEvent* event) {
    if (!bar || !event || bar->count() <= 1)
        return false;
    const QPoint pixel = event->pixelDelta();
    const QPoint angle = event->angleDelta();
    const int delta = !pixel.isNull()
        ? (qAbs(pixel.x()) >= qAbs(pixel.y()) ? pixel.x() : pixel.y())
        : (!angle.isNull() ? (qAbs(angle.x()) >= qAbs(angle.y()) ? angle.x() : angle.y()) : 0);
    if (delta == 0)
        return false;

    QToolButton* leftButton = nullptr;
    QToolButton* rightButton = nullptr;
    for (auto* button : bar->findChildren<QToolButton*>(QString(), Qt::FindDirectChildrenOnly)) {
        if (button->arrowType() == Qt::LeftArrow)
            leftButton = button;
        else if (button->arrowType() == Qt::RightArrow)
            rightButton = button;
    }
    const bool overflowed =
        (leftButton && leftButton->isVisible()) || (rightButton && rightButton->isVisible());
    if (!overflowed)
        return false;

    auto* target = delta > 0 ? leftButton : rightButton;
    const int steps = !pixel.isNull() ? 1 : qBound(1, qAbs(delta) / 120, 6);
    if (target && target->isEnabled()) {
        for (int i = 0; i < steps && target->isEnabled(); ++i)
            target->click();
    }
    event->accept();
    return true;
}

WorkspaceTabs::WorkspaceTabs(QWidget* parent) : QTabWidget(parent) {
    auto* bar = new WorkspaceTabBar(this);
    setTabBar(bar);
    setIconSize({14, 14});
    setTabsClosable(true);
    bar->setExpanding(false);
    leftTools_ = new QWidget(this);
    rightTools_ = new QWidget(this);
    for (auto* tools : {leftTools_, rightTools_}) {
        auto* layout = new QHBoxLayout(tools);
        layout->setContentsMargins(1, 0, 1, 0);
        layout->setSpacing(1);
    }
    setCornerWidget(leftTools_, Qt::TopLeftCorner);
    setCornerWidget(rightTools_, Qt::TopRightCorner);
    expandNavigation_ = new Button({}, "expandNavigationPanel", QuickActionIcon::Sidebar, leftTools_);
    expandNavigation_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    expandNavigation_->setAccessibleName("展开左侧导航面板");
    expandNavigation_->setToolTip("展开左侧导航面板 (Ctrl+B)");
    static_cast<QHBoxLayout*>(leftTools_->layout())->addWidget(expandNavigation_);
    expandNavigation_->hide();
    connect(expandNavigation_, &QToolButton::clicked, this, &WorkspaceTabs::expandNavigationRequested);
    newQuery_ = new Button("新建查询", "workspaceNewTab", QuickActionIcon::NewQuery);
    newQuery_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    newQuery_->setAccessibleName("新建查询");
    newQuery_->setToolTip("新建查询");
    tabFilterInput_ = new TextInput(rightTools_);
    tabFilterInput_->setObjectName("workspaceTabQuickFilter");
    tabFilterInput_->setPlaceholderText("过滤标签页");
    tabFilterInput_->setClearButtonEnabled(true);
    tabFilterInput_->setFixedWidth(148);
    tabFilterInput_->hide();
    tabFilterButton_ = new Button({}, "workspaceTabFilterToggle", QuickActionIcon::Search);
    tabFilterButton_->setCheckable(true);
    tabFilterButton_->setToolTip("快速过滤标签页");
    tabFilterButton_->setAccessibleName("快速过滤标签页");
    overflow_ = new Button({}, "workspaceTabPicker", QuickActionIcon::Down);
    overflow_->setAccessibleName("已收起的标签页");
    overflow_->hide();
    auto* rightBox = static_cast<QHBoxLayout*>(rightTools_->layout());
    rightBox->addWidget(tabFilterInput_);
    rightBox->addWidget(tabFilterButton_);
    rightBox->addWidget(overflow_);
    connect(newQuery_, &QToolButton::clicked, this, &WorkspaceTabs::newQueryRequested);
    connect(overflow_, &QToolButton::clicked, this, [this] { showTabPicker(false); });
    connect(tabFilterButton_, &QToolButton::toggled, this, [this](bool visible) {
        tabFilterInput_->setVisible(visible);
        if (visible) {
            tabFilterInput_->setFocus();
            tabFilterInput_->selectAll();
        } else {
            tabFilterInput_->clear();
        }
        scheduleLayout();
    });
    connect(tabFilterInput_, &QLineEdit::textChanged, this, [this](const QString& text) {
        setTabFilterText(text);
    });
    connect(this, &QTabWidget::currentChanged, this, [this](int index) {
        if (auto* pane = widget(index); pane && !restoring_)
            pane->setProperty(recentProperty, ++clock_);
        scheduleLayout();
    });
    connect(bar, &QTabBar::tabMoved, this, [this] {
        if (isRenamingTab())
            finishInlineRename(false);
        scheduleLayout();
    });
    connect(bar, &QTabBar::tabBarDoubleClicked, this, &WorkspaceTabs::beginInlineRename);
    quesail::ui::bindThemeRefresh(this, [this] { updateRenameEditorTheme(); });
    applyPreferences(settings_);
}

void WorkspaceTabs::applyPreferences(const WorkspaceTabSettings& settings) {
    settings_ = settings;
    auto* bar = static_cast<WorkspaceTabBar*>(tabBar());
    bar->hoverClose = settings_.hoverClose;
    bar->setProperty("compactWorkspaceTabs", settings_.compact);
    bar->style()->unpolish(bar);
    bar->style()->polish(bar);
    leftTools_->layout()->removeWidget(newQuery_);
    rightTools_->layout()->removeWidget(newQuery_);
    auto* controls = settings_.newButtonOnLeft ? leftTools_ : rightTools_;
    static_cast<QHBoxLayout*>(controls->layout())->insertWidget(
        settings_.newButtonOnLeft && expandNavigation_ ? 1 : 0, newQuery_);
    leftTools_->setVisible(settings_.newButtonOnLeft || !navigationSidebarVisible_);
    newQuery_->show();
    refreshAllTabTitles();
    scheduleLayout();
}

void WorkspaceTabs::setNavigationSidebarVisible(bool visible) {
    navigationSidebarVisible_ = visible;
    if (expandNavigation_)
        expandNavigation_->setVisible(!visible);
    if (leftTools_)
        leftTools_->setVisible(settings_.newButtonOnLeft || !visible);
    scheduleLayout();
}

void WorkspaceTabs::setConnectionNameResolver(std::function<QString(const QWidget*)> resolver) {
    connectionNameResolver_ = std::move(resolver);
    refreshAllTabTitles();
    scheduleLayout();
}

QString WorkspaceTabs::formatTabTitleWithConnectionPrefix(const QString& title,
                                                          const QString& connectionName,
                                                          bool enabled) {
    if (!enabled)
        return title;
    const QString conn = connectionName.trimmed();
    if (conn.isEmpty() || title.isEmpty())
        return title;
    if (title == conn ||
        title.startsWith(conn + QStringLiteral(" · ")) ||
        title.startsWith(conn + QStringLiteral(" / ")) ||
        title.startsWith(conn + QLatin1Char(':')) ||
        title.startsWith(conn + QStringLiteral(" - "))) {
        return title;
    }
    return conn + QStringLiteral(" · ") + title;
}

QString WorkspaceTabs::formatConnectionPrefixLabel(const QString& connectionName,
                                                   const QString& userName,
                                                   bool includeUser) {
    const QString conn = connectionName.trimmed();
    const QString user = userName.trimmed();
    if (!includeUser || conn.isEmpty() || user.isEmpty())
        return conn;
    if (conn.startsWith(user + QLatin1Char('@'), Qt::CaseInsensitive))
        return conn;
    return user + QLatin1Char('@') + conn;
}

QString WorkspaceTabs::effectiveTabTitle(const QWidget* pane, const QString& baseTitle) const {
    if (!settings_.showConnectionPrefix || !pane || !connectionNameResolver_)
        return baseTitle;
    return formatTabTitleWithConnectionPrefix(baseTitle, connectionNameResolver_(pane), true);
}

void WorkspaceTabs::refreshAllTabTitles() {
    for (int i = 0; i < count(); ++i) {
        auto* pane = widget(i);
        if (!pane)
            continue;
        QString base = pane->property(baseTitleProperty).toString();
        if (base.isEmpty()) {
            base = isPinned(i) ? pane->property(titleProperty).toString() : QTabWidget::tabText(i);
            if (!base.isEmpty())
                pane->setProperty(baseTitleProperty, base);
        }
        const QString display = effectiveTabTitle(pane, base);
        if (isPinned(i)) {
            pane->setProperty(titleProperty, display);
            tabBar()->setAccessibleTabName(i, display);
        } else {
            QTabWidget::setTabText(i, display);
        }
    }
}

int WorkspaceTabs::insertWorkspace(QWidget* pane, const QIcon& icon, const QString& title) {
    if (pane)
        pane->setProperty(baseTitleProperty, title);
    const QString display = effectiveTabTitle(pane, title);
    if (restoring_ || settings_.insertion == WorkspaceTabSettings::Insertion::End)
        return addTab(pane, icon, display);
    const int afterPins = pinnedCount();
    const int position = settings_.insertion == WorkspaceTabSettings::Insertion::Start
        ? afterPins : qMax(afterPins, currentIndex() + 1);
    return insertTab(position, pane, icon, display);
}

void WorkspaceTabs::setCurrentIndex(int index) {
    if (index < 0 || index >= count())
        return;
    if (!isTabVisible(index))
        setTabVisible(index, true);
    if (!isPinned(index) && !tabBar()->tabButton(index, QTabBar::RightSide))
        addCloseButton(index);
    QTabWidget::setCurrentIndex(index);
}

void WorkspaceTabs::setCurrentWidget(QWidget* pane) {
    setCurrentIndex(indexOf(pane));
}

void WorkspaceTabs::setTabText(int index, const QString& title) {
    auto* pane = widget(index);
    if (pane)
        pane->setProperty(baseTitleProperty, title);
    const QString display = effectiveTabTitle(pane, title);
    if (pane && isPinned(index)) {
        pane->setProperty(titleProperty, display);
        tabBar()->setAccessibleTabName(index, display);
    } else {
        QTabWidget::setTabText(index, display);
    }
    scheduleLayout();
}

QString WorkspaceTabs::tabText(int index) const {
    const auto* pane = widget(index);
    return pane && isPinned(index) ? pane->property(titleProperty).toString() : QTabWidget::tabText(index);
}

bool WorkspaceTabs::isPinned(int index) const {
    const auto* pane = widget(index);
    return pane && pane->property(pinnedProperty).toBool();
}

void WorkspaceTabs::setPinned(int index, bool pinned) {
    auto* pane = widget(index);
    if (!pane || isPinned(index) == pinned)
        return;
    const auto title = tabText(index);
    const int start = pinnedCount();
    pane->setProperty(pinnedProperty, pinned);
    tabBar()->setTabData(index, pinned);
    if (pinned) {
        if (!isTabVisible(index))
            setTabVisible(index, true);
        pane->setProperty(titleProperty, title);
        if (auto* close = tabBar()->tabButton(index, QTabBar::RightSide)) {
            tabBar()->setTabButton(index, QTabBar::RightSide, nullptr);
            close->deleteLater();
        }
        if (tabIcon(index).isNull())
            setTabIcon(index, quickActionIcon(QuickActionIcon::Document, false));
        QTabWidget::setTabText(index, {});
        tabBar()->setAccessibleTabName(index, title);
    } else {
        QTabWidget::setTabText(index, title);
        tabBar()->setAccessibleTabName(index, {});
        addCloseButton(index);
    }
    if (!restoring_)
        tabBar()->moveTab(index, pinned ? start : start - 1);
    scheduleLayout();
}

int WorkspaceTabs::pinnedCount() const {
    int countPinned = 0;
    for (int i = 0; i < count(); ++i)
        countPinned += isPinned(i);
    return countPinned;
}

void WorkspaceTabs::setRestoring(bool restoring) {
    restoring_ = restoring;
    if (auto *bar = tabBar())
        bar->setUpdatesEnabled(!restoring);
    if (!restoring) {
        if (currentWidget())
            currentWidget()->setProperty(recentProperty, ++clock_);
        scheduleLayout();
    }
}

void WorkspaceTabs::restoreTabState(int index, bool pinned, qulonglong recent) {
    if (auto* pane = widget(index)) {
        pane->setProperty(recentProperty, recent);
        clock_ = qMax(clock_, recent);
        setPinned(index, pinned);
    }
}

qulonglong WorkspaceTabs::lastUsed(int index) const {
    const auto* pane = widget(index);
    return pane ? pane->property(recentProperty).toULongLong() : 0;
}

void WorkspaceTabs::addCloseButton(int index) {
    auto* button = tabBar()->tabButton(index, QTabBar::RightSide);
    if (!button) {
        auto* close = new Button("关闭标签页", "closeWorkspaceTab", QuickActionIcon::Close, tabBar());
        close->setToolButtonStyle(Qt::ToolButtonIconOnly);
        close->setIconSize({11, 11});
        close->setFixedSize(16, 16);
        const QPointer<QWidget> pane(widget(index));
        connect(close, &QToolButton::clicked, this, [this, pane] {
            if (pane && indexOf(pane) >= 0)
                emit tabCloseRequested(indexOf(pane));
        });
        tabBar()->setTabButton(index, QTabBar::RightSide, close);
        button = close;
    }
    button->setObjectName("closeWorkspaceTab");
    button->setAccessibleName("关闭标签页");
    button->setToolTip("关闭此标签页");
}

void WorkspaceTabs::resizeEvent(QResizeEvent* event) {
    QTabWidget::resizeEvent(event);
    if (isRenamingTab())
        finishInlineRename(false);
    scheduleLayout();
}

void WorkspaceTabs::tabInserted(int index) {
    if (restoring_)
        return;
    addCloseButton(index);
    scheduleLayout();
}

void WorkspaceTabs::tabRemoved(int) {
    if (isRenamingTab())
        finishInlineRename(false);
    scheduleLayout();
}

void WorkspaceTabs::scheduleLayout() {
    if (layoutPending_)
        return;
    layoutPending_ = true;
    QTimer::singleShot(0, this, [this] {
        layoutPending_ = false;
        fitTabs();
        if (picker_ && picker_->isVisible())
            rebuildPicker();
    });
}

void WorkspaceTabs::setTabFilterText(const QString& text) {
    if (tabFilterText_ == text && (!tabFilterInput_ || tabFilterInput_->text() == text))
        return;
    tabFilterText_ = text;
    if (tabFilterInput_) {
        const QSignalBlocker blocker(tabFilterInput_);
        tabFilterInput_->setText(text);
        if (!text.trimmed().isEmpty() && tabFilterButton_ && !tabFilterButton_->isChecked()) {
            const QSignalBlocker btnBlocker(tabFilterButton_);
            tabFilterButton_->setChecked(true);
            tabFilterInput_->show();
        }
    }
    fitTabs();
    if (tabBar()) {
        tabBar()->setProperty("workspaceTabFilterText", text.trimmed());
        tabBar()->update();
    }
}

QString WorkspaceTabs::tabFilterText() const {
    return tabFilterText_;
}

bool WorkspaceTabs::matchesTabFilter(const QString& tabTitle, const QString& filterText) {
    const QString trimmed = filterText.trimmed();
    if (trimmed.isEmpty())
        return true;
    const QStringList terms = trimmed.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    for (const QString& term : terms) {
        if (!tabTitle.contains(term, Qt::CaseInsensitive))
            return false;
    }
    return true;
}

QColor tabAccentColorForEnvironment(quesail::ConnectionEnvironment env, bool darkTheme) {
    const auto colors = themePalette(darkTheme ? ThemeMode::Dark : ThemeMode::Light);
    switch (env) {
    case quesail::ConnectionEnvironment::Production:
        return QColor(colors.badgeProdFg);
    case quesail::ConnectionEnvironment::Staging:
        return QColor(colors.badgeStagingFg);
    case quesail::ConnectionEnvironment::Testing:
        return QColor(colors.badgeTestFg);
    case quesail::ConnectionEnvironment::Development:
        return QColor(colors.badgeDevFg);
    case quesail::ConnectionEnvironment::Unspecified:
        return {};
    }
    return {};
}

void WorkspaceTabs::setTabAccentColor(int index, const QColor& color) {
    QWidget* page = widget(index);
    if (!page)
        return;
    page->setProperty(accentColorProperty, color);
    if (auto* bar = tabBar())
        bar->update(bar->tabRect(index));
}

QColor WorkspaceTabs::tabAccentColor(int index) const {
    const QWidget* page = widget(index);
    return page ? page->property(accentColorProperty).value<QColor>() : QColor{};
}

void WorkspaceTabs::updateRenameEditorTheme() {
    if (!renameEditor_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    const auto &e = quesail::activeThemeSpec().editor;
    renameEditor_->setStyleSheet(
        QStringLiteral("QLineEdit#workspaceTabRenameEditor { background:%1; color:%2; border:1px solid %3; "
                       "border-radius:4px; padding:1px 6px; selection-background-color:%4; selection-color:%5; }")
            .arg(c.bgSurface, c.textPrimary, c.borderFocus, e.selectionBg, e.selectionFg));
}

bool WorkspaceTabs::isRenamingTab() const {
    return renameEditor_ && renameEditor_->isVisible() && renameTargetPane_;
}

QString WorkspaceTabs::customTabTitle(int index) const {
    const QWidget* page = widget(index);
    return page ? page->property(customTitleProperty).toString().trimmed() : QString();
}

void WorkspaceTabs::setCustomTabTitle(int index, const QString& title) {
    QWidget* page = widget(index);
    if (!page)
        return;
    const QString cleaned = title.trimmed();
    if (cleaned.isEmpty())
        return;
    const QString normalized = normalizeCustomWorkspaceTabTitle(cleaned, cleaned, 64);
    const QString currentBase = page->property(baseTitleProperty).toString();
    const bool hasUnsaved = currentBase.endsWith(QLatin1String(unsavedSuffix)) ||
                            tabText(index).endsWith(QLatin1String(unsavedSuffix));
    page->setProperty(customTitleProperty, normalized);
    setTabText(index, normalized + (hasUnsaved ? QStringLiteral(" *") : QString()));
}

void WorkspaceTabs::beginInlineRename(int index) {
    if (isRenamingTab())
        finishInlineRename(true);
    if (index < 0 || index >= count() || isPinned(index) || !isTabVisible(index))
        return;
    QWidget* pane = widget(index);
    auto* bar = tabBar();
    if (!pane || !bar)
        return;

    QString editable = pane->property(baseTitleProperty).toString();
    if (editable.isEmpty())
        editable = QTabWidget::tabText(index);
    renameHadUnsavedSuffix_ = editable.endsWith(QLatin1String(unsavedSuffix));
    if (renameHadUnsavedSuffix_)
        editable.chop(QLatin1String(unsavedSuffix).size());

    if (!renameEditor_) {
        renameEditor_ = new QLineEdit(bar);
        renameEditor_->setObjectName(QStringLiteral("workspaceTabRenameEditor"));
        renameEditor_->setAccessibleName(QStringLiteral("重命名标签页"));
        renameEditor_->setMaxLength(64);
        renameEditor_->installEventFilter(this);
        connect(renameEditor_, &QLineEdit::returnPressed, this, [this] { finishInlineRename(true); });
    }
    updateRenameEditorTheme();

    QRect rect = bar->tabRect(index).adjusted(3, 2, -3, -2);
    const QRect bounds = bar->rect().adjusted(2, 1, -2, -1);
    if (rect.width() < 96 && bounds.width() >= 96)
        rect.setWidth(qMin(160, bounds.right() - rect.left() + 1));
    rect = rect.intersected(bounds);
    if (!rect.isValid())
        rect = bounds;

    renameTargetPane_ = pane;
    renameEditor_->setGeometry(rect);
    renameEditor_->setText(editable);
    renameEditor_->selectAll();
    renameEditor_->show();
    renameEditor_->raise();
    renameEditor_->setFocus(Qt::MouseFocusReason);
}

bool WorkspaceTabs::eventFilter(QObject* watched, QEvent* event) {
    if (watched == renameEditor_ && renameEditor_ && renameEditor_->isVisible()) {
        if (event->type() == QEvent::KeyPress) {
            auto* keyEvent = static_cast<QKeyEvent*>(event);
            if (keyEvent->key() == Qt::Key_Escape) {
                finishInlineRename(false);
                return true;
            }
        } else if (event->type() == QEvent::FocusOut) {
            finishInlineRename(true);
        }
    }
    return QTabWidget::eventFilter(watched, event);
}

void WorkspaceTabs::finishInlineRename(bool commit) {
    if (finishingRename_ || !renameEditor_ || !renameTargetPane_)
        return;
    finishingRename_ = true;
    const auto resetFlag = qScopeGuard([this] { finishingRename_ = false; });

    const QPointer<QWidget> target = renameTargetPane_;
    const QString raw = renameEditor_->text();
    renameTargetPane_.clear();
    renameEditor_->hide();

    const int idx = target ? indexOf(target) : -1;
    if (!commit || idx < 0)
        return;
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return;
    const QString cleaned = normalizeCustomWorkspaceTabTitle(trimmed, trimmed, 64);
    const bool hasUnsaved = renameHadUnsavedSuffix_ ||
                            target->property(baseTitleProperty).toString().endsWith(QLatin1String(unsavedSuffix));
    target->setProperty(customTitleProperty, cleaned);
    setTabText(idx, cleaned + (hasUnsaved ? QStringLiteral(" *") : QString()));
    emit tabRenamed(idx, cleaned);
}

void WorkspaceTabs::fitTabs() {
    if (restoring_)
        return;
    auto* bar = static_cast<WorkspaceTabBar*>(tabBar());
    int nextPinned = 0;
    for (int i = 0; i < count(); ++i) {
        if (!isPinned(i))
            continue;
        if (i != nextPinned)
            bar->moveTab(i, nextPinned);
        ++nextPinned;
    }

    const auto* rightLayout = rightTools_->layout();
    const auto margins = rightLayout->contentsMargins();
    const int spacing = qMax(0, rightLayout->spacing());
    int rightVisibleCount = 0;
    int rightControlsWidth = 0;
    auto addRightTool = [&](QWidget* w) {
        if (w && !w->isHidden()) {
            rightControlsWidth += w->sizeHint().width();
            ++rightVisibleCount;
        }
    };
    if (!settings_.newButtonOnLeft)
        addRightTool(newQuery_);
    addRightTool(tabFilterInput_);
    addRightTool(tabFilterButton_);
    if (rightVisibleCount > 1)
        rightControlsWidth += spacing * (rightVisibleCount - 1);
    const int leftControlsWidth = (leftTools_ && !leftTools_->isHidden())
        ? leftTools_->sizeHint().width() : 0;
    const int controlsWidth = leftControlsWidth + rightControlsWidth;
    int remaining = contentsRect().width() - controlsWidth - margins.left() - margins.right() - 8;
    const QString activeFilter = tabFilterText_.trimmed();
    QList<int> candidates;
    QList<int> widths;
    int candidateWidth = 0;
    const auto isUnsaved = [this](int index) { return tabText(index).endsWith(unsavedSuffix); };
    QSet<int> visible;
    for (int i = 0; i < count(); ++i) {
        const int width = bar->preferredWidth(i);
        widths.append(width);
        if (!activeFilter.isEmpty() && !matchesTabFilter(tabText(i), activeFilter))
            continue;
        if (!settings_.foldInactive || i == currentIndex() || isPinned(i)) {
            visible.insert(i);
            remaining -= width;
        } else {
            candidates.append(i);
            candidateWidth += width;
        }
    }
    if (!activeFilter.isEmpty() && visible.isEmpty() && candidates.isEmpty() &&
        count() > 0 && currentIndex() >= 0) {
        visible.insert(currentIndex());
    }
    // Check whether every tab fits before reserving room for the overflow button.
    if (!candidates.isEmpty() && candidateWidth > remaining) {
        std::stable_sort(candidates.begin(), candidates.end(), [&](int a, int b) {
            if (settings_.keepEditedVisible && isUnsaved(a) != isUnsaved(b))
                return isUnsaved(a);
            return lastUsed(a) > lastUsed(b);
        });
        const int gap = rightVisibleCount > 0 ? spacing : 0;
        int reserved = 0;
        for (;;) {
            QList<int> fitted;
            int available = remaining - reserved;
            for (int index : candidates) {
                if (widths[index] <= available) {
                    fitted.append(index);
                    available -= widths[index];
                }
            }
            overflow_->setText(QString::number(candidates.size() - fitted.size()));
            const int buttonWidth = overflow_->sizeHint().width() + gap;
            if (buttonWidth <= reserved) {
                for (int index : fitted)
                    visible.insert(index);
                break;
            }
            // The count can gain another digit after the button takes space.
            reserved = buttonWidth;
        }
    } else
        for (int index : candidates)
            visible.insert(index);
    // Restore newly eligible tabs first so Qt always has an available selection.
    for (int i = 0; i < count(); ++i)
        if (visible.contains(i) && !isTabVisible(i)) {
            if (!isPinned(i) && !bar->tabButton(i, QTabBar::RightSide))
                addCloseButton(i);
            setTabVisible(i, true);
        } else if (visible.contains(i) && !isPinned(i) && !bar->tabButton(i, QTabBar::RightSide)) {
            addCloseButton(i);
        }
    for (int i = 0; i < count(); ++i)
        if (!visible.contains(i) && isTabVisible(i))
            setTabVisible(i, false);
    bar->updateCloseButtons(bar->tabAt(bar->mapFromGlobal(QCursor::pos())));
    const auto hidden = count() - visible.size();
    overflow_->setVisible(hidden > 0);
    if (hidden > 0) {
        const auto summary = quesail::trText(QString("%1 个已收起的标签页")).arg(hidden);
        overflow_->setToolTip(summary);
        overflow_->setAccessibleName(summary);
    } else if (picker_ && !pickerAllTabs_)
        picker_->close();
}

void WorkspaceTabs::showTabPicker(bool allTabs) {
    if (count() == 0 || (!allTabs && overflow_->isHidden()))
        return;
    if (picker_) {
        picker_->close();
        return;
    }
    pickerAllTabs_ = allTabs;
    picker_ = new PopupSurface(this);
    picker_->setObjectName("workspaceTabsPopup");
    picker_->setAttribute(Qt::WA_DeleteOnClose);
    const auto &c = quesail::activeThemeSpec().colors;
    picker_->setStyleSheet(
        QStringLiteral("QTreeWidget#workspaceTabChoices { border:0; background:transparent; color:%1; outline:0; }"
                       "QTreeWidget#workspaceTabChoices::item { padding:7px 8px; min-height:22px; border-radius:0px; }"
                       "QTreeWidget#workspaceTabChoices::item:first { border-top-left-radius:2px; border-bottom-left-radius:2px; }"
                       "QTreeWidget#workspaceTabChoices::item:last { border-top-right-radius:2px; border-bottom-right-radius:2px; }"
                       "QTreeWidget#workspaceTabChoices::item:hover { background:%2; }"
                       "QTreeWidget#workspaceTabChoices::item:selected, "
                       "QTreeWidget#workspaceTabChoices::item:selected:!active { background:%3; color:%4; }")
            .arg(c.textPrimary, c.bgHover, c.bgSelected, c.textSelected));
    auto* layout = new QVBoxLayout(picker_);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->setSpacing(8);
    search_ = new TextInput(picker_);
    search_->setObjectName("workspaceTabSearch");
    const auto searchLabel = allTabs ? quesail::trText(QStringLiteral("搜索标签页"))
                                     : quesail::trText(QStringLiteral("搜索已收起的标签页"));
    search_->setPlaceholderText(searchLabel);
    search_->setAccessibleName(searchLabel);
    search_->addAction(quickActionIcon(QuickActionIcon::Search, false), QLineEdit::LeadingPosition);
    layout->addWidget(search_);
    choices_ = new QTreeWidget(picker_);
    choices_->setObjectName("workspaceTabChoices");
    choices_->setFrameShape(QFrame::NoFrame);
    choices_->setAccessibleName(quesail::trText(QStringLiteral("标签页列表")));
    choices_->setHeaderHidden(true);
    choices_->setColumnCount(2);
    choices_->setRootIsDecorated(false);
    choices_->setUniformRowHeights(true);
    choices_->setIconSize(QSize(16, 16));
    choices_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    choices_->header()->setStretchLastSection(false);
    choices_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    choices_->header()->setSectionResizeMode(1, QHeaderView::Fixed);
    choices_->header()->resizeSection(1, 32);
    layout->addWidget(choices_, 1);
    connect(search_, &QLineEdit::textChanged, picker_, [this] { rebuildPicker(); });
    bindViewSearchHighlight(choices_, search_, true);
    connect(search_, &QLineEdit::returnPressed, picker_, [this] { choosePickerRow(false); });
    connect(choices_, &QTreeWidget::itemActivated, picker_, [this](QTreeWidgetItem*, int column) {
        if (column == 0) choosePickerRow(false);
    });
    connect(choices_, &QTreeWidget::itemClicked, picker_, [this](QTreeWidgetItem*, int column) {
        choosePickerRow(column == 1);
    });
    auto* moveDown = new QShortcut(QKeySequence(Qt::Key_Down), search_);
    moveDown->setContext(Qt::WidgetShortcut);
    connect(moveDown, &QShortcut::activated, picker_, [this] { choices_->setFocus(); });
    auto* closeRow = new QShortcut(QKeySequence(Qt::Key_Delete), choices_);
    closeRow->setContext(Qt::WidgetShortcut);
    connect(closeRow, &QShortcut::activated, picker_, [this] { choosePickerRow(true); });

    rebuildPicker();
    const QWidget* anchorWidget = overflow_->isVisible() ? static_cast<QWidget*>(overflow_) : tabBar();
    const QPoint anchor = anchorWidget->mapToGlobal(anchorWidget->rect().bottomRight());
    const auto* screen = QGuiApplication::screenAt(anchor);
    const QRect area = screen ? screen->availableGeometry() : QRect(anchor - QPoint(420, 450), QSize(860, 900));
    const int width = qMin(400, area.width());
    const int height = qMin(480, qMax(148, choices_->topLevelItemCount() * 38 + 64));
    picker_->resize(width, qMin(height, area.height()));
    const int x = qBound(area.left(), anchor.x() - width + 1, area.right() - width + 1);
    const int below = anchor.y() + 2;
    const int above = anchorWidget->mapToGlobal(QPoint(0, 0)).y() - picker_->height() - 2;
    const int y = qBound(area.top(), below + picker_->height() <= area.bottom() + 1 ? below : above,
                         area.bottom() - picker_->height() + 1);
    picker_->move(x, y);
    picker_->show();
    search_->setFocus();
}

void WorkspaceTabs::rebuildPicker() {
    auto* selection = choices_->currentItem();
    QPointer<QWidget> selected = selection
        ? pickerPanes_.value(selection->data(0, Qt::UserRole).toInt()) : QPointer<QWidget>{};
    choices_->clear();
    pickerPanes_.clear();
    const auto needle = search_->text().trimmed();
    for (int i = 0; i < count(); ++i) {
        if (!pickerAllTabs_ && isTabVisible(i))
            continue;
        const auto title = tabText(i);
        if (!matchesTab(title, tabToolTip(i), needle))
            continue;
        auto* item = new QTreeWidgetItem(choices_);
        item->setSizeHint(0, QSize(0, 36));
        item->setText(0, title);
        item->setIcon(0, tabIcon(i));
        auto tooltip = tabToolTip(i).isEmpty() ? title : tabToolTip(i);
        const bool unsaved = title.endsWith(unsavedSuffix);
        if (unsaved) {
            const QString unsavedText = quesail::trText(QStringLiteral("未保存修改"));
            tooltip += QLatin1Char('\n') + unsavedText;
            item->setData(0, Qt::AccessibleDescriptionRole, unsavedText);
        }
        item->setToolTip(0, tooltip);
        item->setToolTip(1, isPinned(i) ? quesail::trText(QStringLiteral("已固定"))
                                        : quesail::trText(QStringLiteral("关闭标签页")));
        item->setIcon(1, quickActionIcon(isPinned(i) ? QuickActionIcon::Protection : QuickActionIcon::Close, false));
        item->setData(0, Qt::UserRole, int(pickerPanes_.size()));
        pickerPanes_.append(widget(i));
        auto font = item->font(0);
        font.setBold(i == currentIndex());
        font.setItalic(unsaved);
        item->setFont(0, font);
        if (widget(i) == selected || (!selected && needle.isEmpty() && i == currentIndex()))
            choices_->setCurrentItem(item);
    }
    if (!choices_->currentItem() && choices_->topLevelItemCount())
        choices_->setCurrentItem(choices_->topLevelItem(0));
    if (pickerPanes_.isEmpty()) {
        auto* empty = new QTreeWidgetItem(choices_);
        empty->setSizeHint(0, QSize(0, 36));
        empty->setText(0, quesail::trText(QStringLiteral("未找到匹配的标签页")));
        empty->setFlags(Qt::NoItemFlags);
    }
}

void WorkspaceTabs::choosePickerRow(bool close) {
    auto* item = choices_->currentItem();
    if (!item || !item->data(0, Qt::UserRole).isValid())
        return;
    const auto pane = pickerPanes_.value(item->data(0, Qt::UserRole).toInt());
    const int index = pane ? indexOf(pane) : -1;
    if (index < 0)
        return;
    if (close) {
        if (!isPinned(index))
            emit tabCloseRequested(index);
        return;
    }
    picker_->close();
    setCurrentIndex(index);
}

bool canCloseWorkspaceTabAt(int index, int totalTabs, bool allowClosingLastTab) {
    if (totalTabs <= 0 || index < 0 || index >= totalTabs)
        return false;
    if (!allowClosingLastTab && totalTabs <= 1)
        return false;
    return true;
}

QVector<TabDisconnectDecision> planTabsOnConnectionClose(
    const QVector<WorkspaceTabCloseEntry> &tabs,
    const QString &closingProfileId,
    bool preserveQueryTabs) {
    const QString targetProfile = closingProfileId.trimmed();
    QVector<TabDisconnectDecision> decisions;
    decisions.reserve(tabs.size());
    for (const WorkspaceTabCloseEntry &tab : tabs) {
        TabDisconnectDecision d;
        d.tabIndex = tab.tabIndex;
        if (targetProfile.isEmpty() || tab.profileId.trimmed() != targetProfile) {
            d.action = TabDisconnectAction::KeepUntouched;
        } else if (tab.hasUnsavedChanges || (tab.isQueryTab && preserveQueryTabs)) {
            d.action = TabDisconnectAction::DetachPreserveDraft;
        } else {
            d.action = TabDisconnectAction::CloseTransient;
        }
        decisions.append(d);
    }
    return decisions;
}

void MruTabOrder::recordActivation(int tabId) {
    order_.removeAll(tabId);
    order_.prepend(tabId);
}

void MruTabOrder::removeTab(int tabId) {
    order_.removeAll(tabId);
}

int MruTabOrder::nextTab(int currentTabId, int step) const {
    if (order_.isEmpty())
        return -1;
    const int n = order_.size();
    const int curIdx = order_.indexOf(currentTabId);
    const int startIdx = (curIdx >= 0) ? curIdx : 0;
    const int nextIdx = ((startIdx + step) % n + n) % n;
    return order_.at(nextIdx);
}

QStringList computeDisambiguatedTabTitles(const QVector<TabTitleCandidate> &tabs) {
    QStringList result;
    result.reserve(tabs.size());
    for (int i = 0; i < tabs.size(); ++i)
        result.append(QString());
    QHash<QString, QVector<int>> groupsByTitleLower;
    for (int i = 0; i < tabs.size(); ++i) {
        const QString base = tabs.at(i).baseTitle.trimmed();
        groupsByTitleLower[base.toLower()].append(i);
    }

    for (auto it = groupsByTitleLower.cbegin(); it != groupsByTitleLower.cend(); ++it) {
        const QVector<int> &idxs = it.value();
        if (idxs.size() == 1) {
            const int idx = idxs.first();
            result[idx] = tabs.at(idx).baseTitle.trimmed();
            continue;
        }
        bool dbDisambiguates = true;
        QSet<QString> seenDbs;
        for (int idx : idxs) {
            const QString db = tabs.at(idx).databaseName.trimmed().toLower();
            if (db.isEmpty() || seenDbs.contains(db)) {
                dbDisambiguates = false;
                break;
            }
            seenDbs.insert(db);
        }
        for (int idx : idxs) {
            const auto &cand = tabs.at(idx);
            const QString base = cand.baseTitle.trimmed();
            const QString db = cand.databaseName.trimmed();
            const QString conn = cand.connectionName.trimmed();
            if (dbDisambiguates) {
                result[idx] = QStringLiteral("%1 (%2)").arg(base, db);
            } else {
                QStringList qualifier;
                if (!conn.isEmpty()) qualifier << conn;
                if (!db.isEmpty()) qualifier << db;
                result[idx] = qualifier.isEmpty()
                    ? base
                    : QStringLiteral("%1 (%2)").arg(base, qualifier.join(QLatin1Char('/')));
            }
        }
    }
    return result;
}

QString makeWorkspaceObjectTabKey(const QString &profileId,
                                  const QString &database,
                                  const QString &schema,
                                  const QString &tabKind,
                                  const QString &objectName) {
    const QString prof = profileId.trimmed();
    const QString obj = objectName.trimmed();
    if (prof.isEmpty() || obj.isEmpty())
        return {};
    return QStringLiteral("%1|%2|%3|%4|%5")
        .arg(prof,
             database.trimmed().toLower(),
             schema.trimmed().toLower(),
             tabKind.trimmed().toLower(),
             obj.toLower());
}

int findExistingWorkspaceTabByKey(const QStringList &openTabKeys,
                                  const QString &candidateKey) {
    const QString target = candidateKey.trimmed();
    if (target.isEmpty())
        return -1;
    for (int i = 0; i < openTabKeys.size(); ++i) {
        if (openTabKeys.at(i).trimmed() == target)
            return i;
    }
    return -1;
}

bool updateTabConnectionContextInPlace(QVector<TabConnectionContext> &openTabs,
                                       int targetTabId,
                                       const QString &newProfileId,
                                       const QString &newDatabase,
                                       quesail::ConnectionEnvironment newEnv,
                                       bool darkTheme) {
    if (targetTabId < 0)
        return false;
    for (TabConnectionContext &tab : openTabs) {
        if (tab.tabId == targetTabId) {
            tab.profileId = newProfileId.trimmed();
            tab.databaseName = newDatabase.trimmed();
            tab.environment = newEnv;
            tab.accentColor = tabAccentColorForEnvironment(newEnv, darkTheme);
            return true;
        }
    }
    return false;
}

bool shouldConfirmBeforeClosingQueryTab(bool hasUnsavedEdits,
                                        const QString &draftSql,
                                        bool confirmEnabled) {
    return confirmEnabled && hasUnsavedEdits && !draftSql.trimmed().isEmpty();
}

QString resolveOpenedSqlFileSavePath(const QString &originalFilePath,
                                     const QString &tempWorkingCopyPath) {
    const QString orig = originalFilePath.trimmed();
    if (!orig.isEmpty())
        return QDir::cleanPath(orig);
    const QString tmp = tempWorkingCopyPath.trimmed();
    return tmp.isEmpty() ? QString() : QDir::cleanPath(tmp);
}

bool isVolatileCacheDirectoryPath(const QString &dirPath) {
    QString norm = QDir::fromNativeSeparators(QDir::cleanPath(dirPath.trimmed())).toLower();
    if (norm.isEmpty())
        return true;
    if (!norm.endsWith(QLatin1Char('/')))
        norm.append(QLatin1Char('/'));
    return norm.contains(QLatin1String("/caches/")) ||
           norm.contains(QLatin1String("/.cache/")) ||
           norm.contains(QLatin1String("/appdata/local/temp/")) ||
           norm.startsWith(QLatin1String("/tmp/")) ||
           norm.startsWith(QLatin1String("/private/tmp/")) ||
           norm.startsWith(QLatin1String("/var/tmp/"));
}

QString resolvePersistentQueryStorageDir(const QString &preferredDir,
                                         const QString &appDataDir) {
    const QString pref = preferredDir.trimmed();
    if (!pref.isEmpty() && !isVolatileCacheDirectoryPath(pref))
        return QDir::cleanPath(pref);
    const QString appRoot = appDataDir.trimmed();
    if (appRoot.isEmpty())
        return QString();
    return QDir(QDir::cleanPath(appRoot)).filePath(QStringLiteral("saved_queries"));
}

QString computeTableFilterBookmarkKey(const TableFilterBookmark &bookmark) {
    return bookmark.tableName.trimmed().toLower() + QLatin1Char('|') +
           bookmark.filterSql.trimmed() + QLatin1Char('|') +
           bookmark.sortSql.trimmed();
}

int selectTargetResultTabIndexForNewQuery(int activeTabIndex,
                                          const QVector<bool> &pinnedFlags) {
    if (activeTabIndex < 0 || activeTabIndex >= pinnedFlags.size())
        return -1;
    if (pinnedFlags.at(activeTabIndex))
        return -1;
    return activeTabIndex;
}

QVector<ClosedTabRecord> pushClosedTabHistory(const QVector<ClosedTabRecord> &history,
                                              const ClosedTabRecord &closedTab,
                                              int maxHistory) {
    const int cap = qBound(1, maxHistory, 100);
    QVector<ClosedTabRecord> out;
    out.reserve(qMin(cap, history.size() + 1));
    if (!closedTab.sqlText.trimmed().isEmpty() || !closedTab.title.trimmed().isEmpty())
        out.append(closedTab);
    for (const ClosedTabRecord &item : history) {
        if (out.size() >= cap)
            break;
        out.append(item);
    }
    return out;
}

bool shouldOpenSeparateResultTabsForMultiQuery(int statementCount,
                                               bool multiResultSeparateTabsEnabled) {
    return multiResultSeparateTabsEnabled && statementCount > 1;
}

QString resolveSavedQueryTargetPathWithoutDuplicate(const QString &existingBoundFilePath,
                                                    const QString &requestedSavePath) {
    const QString bound = existingBoundFilePath.trimmed();
    if (!bound.isEmpty())
        return QDir::cleanPath(bound);
    const QString req = requestedSavePath.trimmed();
    return req.isEmpty() ? QString() : QDir::cleanPath(req);
}

StatusBarConnectionBadge buildStatusBarConnectionBadge(const QString &connectionName,
                                                       quesail::ConnectionEnvironment env,
                                                       bool editingStoredRoutine) {
    Q_UNUSED(editingStoredRoutine);
    StatusBarConnectionBadge badge;
    badge.displayName = connectionName.trimmed();
    badge.environment = env;
    badge.showProductionWarningFrame = (env == quesail::ConnectionEnvironment::Production);
    return badge;
}

QString clearConnectionDeleteActionLabel() {
    return QStringLiteral("删除连接");
}

WorkspaceSplitLayoutState moveTabToSplitPane(WorkspaceSplitLayoutState state,
                                             const QString &tabId,
                                             int targetPaneIndex,
                                             WorkspaceSplitOrientation orientation) {
    const QString id = tabId.trimmed();
    if (id.isEmpty())
        return state;

    state.primaryTabIds.removeAll(id);
    state.secondaryTabIds.removeAll(id);

    const int pane = (targetPaneIndex == 1) ? 1 : 0;
    if (pane == 1) {
        state.secondaryTabIds.append(id);
        state.orientation = (orientation == WorkspaceSplitOrientation::Single)
                                ? WorkspaceSplitOrientation::Horizontal
                                : orientation;
    } else {
        state.primaryTabIds.append(id);
        if (state.secondaryTabIds.isEmpty())
            state.orientation = WorkspaceSplitOrientation::Single;
    }
    state.activePaneIndex = pane;
    return state;
}

DetachedWindowContext syncDetachedWindowContext(DetachedWindowContext ctx,
                                                const QString &newDatabase,
                                                const QString &newSchema) {
    const QString db = newDatabase.trimmed();
    if (!db.isEmpty())
        ctx.activeDatabase = db;
    const QString sc = newSchema.trimmed();
    if (!sc.isEmpty())
        ctx.activeSchema = sc;
    return ctx;
}

QStringList preserveOpenEditorTabsAcrossReconnect(const QStringList &openTabIds,
                                                  const QString &reconnectedConnectionId,
                                                  bool keepEditorsOnViewSwitch) {
    Q_UNUSED(reconnectedConnectionId);
    if (!keepEditorsOnViewSwitch)
        return {};
    QStringList kept;
    QSet<QString> seen;
    for (const QString &id : openTabIds) {
        const QString trimmed = id.trimmed();
        if (!trimmed.isEmpty() && !seen.contains(trimmed)) {
            seen.insert(trimmed);
            kept.append(trimmed);
        }
    }
    return kept;
}

bool shouldDisplayAiUiAffordances(bool aiFeaturesEnabled, bool hasConfiguredAiProfile) {
    Q_UNUSED(hasConfiguredAiProfile);
    return aiFeaturesEnabled;
}

bool shouldShowTabBarQuickActionButtons(int openTabCount, bool compactMode) {
    Q_UNUSED(compactMode);
    return openTabCount >= 0;
}

QString resolvePasteTargetTabId(const QString &focusedWindowActiveTabId,
                                const QString &mainWindowActiveTabId) {
    const QString focused = focusedWindowActiveTabId.trimmed();
    if (!focused.isEmpty())
        return focused;
    return mainWindowActiveTabId.trimmed();
}

QString normalizeCustomWorkspaceTabTitle(const QString &requestedTitle,
                                         const QString &fallbackTitle,
                                         int maxChars) {
    QString title = requestedTitle.trimmed();
    title.remove(QLatin1Char('\r')).remove(QLatin1Char('\n'));
    if (title.isEmpty())
        title = fallbackTitle.trimmed();
    if (title.isEmpty())
        title = QStringLiteral("Query");
    const int cap = qBound(8, maxChars, 256);
    if (title.size() > cap)
        return title.left(cap - 3) + QStringLiteral("...");
    return title;
}

QString formatStickyDatabaseHeaderLabel(const QString &connectionName,
                                        const QString &activeDatabase,
                                        const QString &activeSchema) {
    QStringList parts;
    if (!connectionName.trimmed().isEmpty())
        parts << connectionName.trimmed();
    if (!activeDatabase.trimmed().isEmpty())
        parts << activeDatabase.trimmed();
    if (!activeSchema.trimmed().isEmpty())
        parts << activeSchema.trimmed();
    return parts.join(QStringLiteral(" / "));
}

QVector<ResultTabPinEntry> reorderPinnedResultTabs(const QVector<ResultTabPinEntry> &tabs) {
    QVector<ResultTabPinEntry> pinned;
    QVector<ResultTabPinEntry> unpinned;
    for (const ResultTabPinEntry &tab : tabs) {
        if (tab.pinned)
            pinned.append(tab);
        else
            unpinned.append(tab);
    }
    pinned.reserve(pinned.size() + unpinned.size());
    for (const ResultTabPinEntry &tab : unpinned)
        pinned.append(tab);
    return pinned;
}

QStringList closableResultTabIds(const QVector<ResultTabPinEntry> &tabs, const QString &keepTabId) {
    QStringList ids;
    for (const ResultTabPinEntry &tab : tabs) {
        if (tab.pinned)
            continue;
        if (!keepTabId.isEmpty() && tab.tabId == keepTabId)
            continue;
        if (!tab.tabId.isEmpty())
            ids << tab.tabId;
    }
    return ids;
}

QString defaultDraftExtensionForTabKind(const QString &tabKind) {
    const QString k = tabKind.trimmed().toLower();
    if (k == QLatin1String("procedure") || k == QLatin1String("stored_procedure"))
        return QStringLiteral(".proc.sql");
    if (k == QLatin1String("function") || k == QLatin1String("routine"))
        return QStringLiteral(".routine.sql");
    if (k == QLatin1String("view") || k == QLatin1String("materialized_view"))
        return QStringLiteral(".view.sql");
    return QStringLiteral(".sql");
}

SchemaTabViewState restoreSchemaTabViewStateAfterChildTab(
    const QHash<QString, SchemaTabViewState> &cache,
    const QString &schemaName) {
    const QString key = schemaName.trimmed();
    if (cache.contains(key))
        return cache.value(key);
    for (auto it = cache.constBegin(); it != cache.constEnd(); ++it) {
        if (it.key().compare(key, Qt::CaseInsensitive) == 0)
            return it.value();
    }
    SchemaTabViewState fallback;
    fallback.schemaName = key;
    return fallback;
}

} // namespace quesail::ui

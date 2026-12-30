#include "toolbar_menu.hpp"

#include "chrome_buttons.hpp"
#include "popup_surface.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"
#include <QEvent>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPointer>
#include <QProxyStyle>
#include <QResizeEvent>
#include <QScopeGuard>
#include <QScreen>
#include <QShowEvent>
#include <QStyleFactory>
#include <QTimer>
#include <QToolButton>
#include <utility>

namespace quesail::ui {

ToolbarMenu::ToolbarMenu(QToolButton *anchor, Qt::AlignmentFlag alignment)
    : QMenu(anchor), anchor_(anchor), alignment_(alignment) {
    setObjectName("toolbarPopup");
    setMinimumWidth(160);
    setSeparatorsCollapsible(true);
    preparePopupWindow(*this);
}

void ToolbarMenu::setVisible(bool visible) {
    if (visible) {
        ensurePolished();
        const QRect rect = targetGeometry();
        if (rect.isValid())
            setGeometry(rect);
    }
    QMenu::setVisible(visible);
    if (visible) {
        const QRect rect = targetGeometry();
        if (rect.isValid()) {
            if (geometry() != rect)
                setGeometry(rect);
        } else {
            const QSize target = sizeHint();
            if (target.isValid() && size() != target)
                resize(target);
        }
    }
}

void ToolbarMenu::setStayOpenOnTrigger(bool stayOpen) {
    stayOpenOnTrigger_ = stayOpen;
}

void ToolbarMenu::togglePopup() {
    if (isVisible()) {
        hide();
        return;
    }
    if (hiddenByAnchorPress_ && lastHiddenTimer_.isValid() && lastHiddenTimer_.elapsed() < 250) {
        hiddenByAnchorPress_ = false;
        return;
    }
    hiddenByAnchorPress_ = false;
    if (anchor_)
        popup(anchor_->mapToGlobal(QPoint(0, anchor_->height())));
}

void ToolbarMenu::paintEvent(QPaintEvent *event) {
    paintPopupSurface(*this, activeThemeSpec().colors.menuPopupBg);
    QMenu::paintEvent(event);
}

void ToolbarMenu::mousePressEvent(QMouseEvent *event) {
    if (stayOpenOnTrigger_ && event && !rect().contains(event->pos()) && anchor_) {
        const QPoint inAnchor = anchor_->mapFromGlobal(mapToGlobal(event->pos()));
        if (anchor_->rect().contains(inAnchor))
            hiddenByAnchorPress_ = true;
    }
    QMenu::mousePressEvent(event);
}

void ToolbarMenu::mouseReleaseEvent(QMouseEvent *event) {
    if (stayOpenOnTrigger_ && event && rect().contains(event->pos())) {
        QAction *act = actionAt(event->pos());
        if (act && act->isEnabled() && !act->isSeparator() && !act->menu()) {
            act->trigger();
            update();
            event->accept();
            return;
        }
    }
    QMenu::mouseReleaseEvent(event);
}

void ToolbarMenu::keyPressEvent(QKeyEvent *event) {
    if (stayOpenOnTrigger_ && event &&
        (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Space)) {
        QAction *act = activeAction();
        if (act && act->isEnabled() && !act->isSeparator() && !act->menu()) {
            act->trigger();
            update();
            event->accept();
            return;
        }
    }
    QMenu::keyPressEvent(event);
}

void ToolbarMenu::hideEvent(QHideEvent *event) {
    lastHiddenTimer_.restart();
    QMenu::hideEvent(event);
}

QRect ToolbarMenu::targetGeometry() const {
    const QSize target = sizeHint();
    if (!target.isValid() || !anchor_ || !anchor_->isVisible())
        return {};
    const auto anchor = QRect(anchor_->mapToGlobal(QPoint{}), anchor_->size());
    const auto *display = QGuiApplication::screenAt(anchor.center());
    if (!display)
        display = anchor_->screen();
    if (!display)
        return QRect(pos(), target);
    const auto screen = display->availableGeometry().adjusted(4, 4, -4, -4);
    constexpr int gap = 4;
    const int left = alignment_ == Qt::AlignRight ? anchor.right() + 1 - target.width() : anchor.left();
    const int below = anchor.bottom() + 1 + gap;
    const int above = anchor.top() - target.height() - gap;
    const int top = below + target.height() > screen.bottom() + 1 && above >= screen.top() ? above : below;
    return QRect(
        qBound(screen.left(), left, qMax(screen.left(), screen.right() + 1 - target.width())),
        qBound(screen.top(), top, qMax(screen.top(), screen.bottom() + 1 - target.height())),
        target.width(), target.height());
}

QMenu *attachToolbarMenu(QToolButton *button, Qt::AlignmentFlag alignment) {
    button->setProperty("toolbarMenu", true);
    auto *menu = new ToolbarMenu(button, alignment);
    button->setMenu(menu);
    button->setPopupMode(QToolButton::InstantPopup);
    return menu;
}

void compactToolbarRow(QHBoxLayout *row, int top, int bottom, int sides) {
    // 整行内容距离工具栏四周的外边距，顺序为左、上、右、下。
    row->setContentsMargins(sides, top, sides, bottom);
    // 相邻控件边框之间的间隙。按钮本身的内边距由 applyTheme 中的 padding 控制。
    row->setSpacing(1);
    if (auto *toolbar = row->parentWidget()) {
        toolbar->setProperty("compactToolbar", true);
        toolbar->setSizePolicy(toolbar->sizePolicy().horizontalPolicy(), QSizePolicy::Fixed);
    }
}

void OverflowStrip::schedule() {
    if (pending_)
        return;
    pending_ = true;
    QTimer::singleShot(0, this, [this] {
        pending_ = false;
        fit();
    });
}

void OverflowStrip::setButtonExcluded(QToolButton *button, bool excluded) {
    if (!button || button->property("overflowExcluded").toBool() == excluded)
        return;
    button->setProperty("overflowExcluded", excluded);
    button->setVisible(!excluded);
    schedule();
}

void OverflowStrip::setStatusExcluded(bool excluded) {
    if (statusExcluded_ == excluded)
        return;
    statusExcluded_ = excluded;
    if (excluded && status_)
        status_->hide();
    schedule();
}

void OverflowStrip::fit() {
    if (buttons_.isEmpty() || !isVisible())
        return;
    fitting_ = true;
    const auto finishFit = qScopeGuard([this] { fitting_ = false; });
    const auto margins = row_->contentsMargins();
    const int gap = row_->spacing();
    const int available = width() - margins.left() - margins.right() + gap;
    int fixedNeeded = 0;
    for (int i = 0; i < row_->count(); ++i) {
        auto *widget = row_->itemAt(i)->widget();
        if (widget && widget != more_ && widget != status_ && !widget->isHidden() &&
            !buttons_.contains(qobject_cast<QToolButton *>(widget)))
            fixedNeeded += qMax(widget->sizeHint().width(), widget->minimumWidth()) + gap;
    }
    QList<QToolButton *> eligible;
    int buttonsNeeded = 0;
    for (auto *button : buttons_) {
        if (button->property("overflowExcluded").toBool()) {
            if (!button->isHidden())
                button->hide();
            continue;
        }
        eligible.append(button);
        buttonsNeeded += button->sizeHint().width() + gap;
    }
    const bool statusAllowed = status_ && !statusExcluded_;
    const int minStatusReserve = statusAllowed ? qMin(180, status_->sizeHint().width()) + gap : 0;
    int needed = fixedNeeded + buttonsNeeded + minStatusReserve;
    int visible = eligible.size();
    if (visible && needed > available) {
        needed += more_->sizeHint().width() + gap;
        while (visible && needed > available)
            needed -= eligible[--visible]->sizeHint().width() + gap;
    }
    for (int i = 0; i < eligible.size(); ++i) {
        const bool showBtn = i < visible;
        if (eligible[i]->isHidden() == showBtn)
            eligible[i]->setVisible(showBtn);
    }
    if (status_) {
        if (!statusAllowed) {
            if (!status_->isHidden())
                status_->hide();
        } else {
            const int usedWithoutStatus = needed - minStatusReserve;
            const int leftover = available - usedWithoutStatus - gap;
            const bool showStatus = leftover >= 120;
            if (status_->isHidden() == showStatus)
                status_->setVisible(showStatus);
            if (showStatus) {
                const int statusCap = qMin(460, leftover);
                if (status_->maximumWidth() != statusCap)
                    status_->setMaximumWidth(statusCap);
                if (auto *lbl = qobject_cast<QLabel *>(status_)) {
                    const QString full = lbl->property("_fullStatusText").toString();
                    if (!full.isEmpty()) {
                        const QString elided = lbl->fontMetrics().elidedText(full, Qt::ElideRight, statusCap);
                        if (lbl->text() != elided)
                            lbl->setText(elided);
                    }
                }
            }
        }
    }
    const bool showMore = visible < eligible.size();
    if (more_->isHidden() == showMore)
        more_->setVisible(showMore);
}

void OverflowStrip::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    schedule();
}

void OverflowStrip::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    schedule();
}

bool OverflowStrip::event(QEvent *e) {
    if (e->type() == QEvent::LayoutRequest && !fitting_)
        schedule();
    return QWidget::event(e);
}

OverflowStrip::OverflowStrip(QWidget *parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    row_ = new QHBoxLayout(this);
    row_->setSizeConstraint(QLayout::SetNoConstraint);
    compactToolbarRow(row_);
    more_ = new Button("更多", "queryToolbarMore", this);
    menu_ = attachToolbarMenu(more_, Qt::AlignRight);
    more_->hide();
    connect(menu_, &QMenu::aboutToShow, this, [this] {
        menu_->clear();
        for (auto *button : buttons_)
            if (button->isHidden() && !button->property("overflowExcluded").toBool()) {
                auto *action = button->menu() ? menu_->addMenu(button->menu()) : menu_->addAction(quesail::trText(button->text()));
                action->setText(quesail::trText(button->text()));
                action->setIcon(button->icon());
                action->setIconVisibleInMenu(true);
                action->setEnabled(button->isEnabled());
                action->setToolTip(quesail::trText(button->toolTip()));
                if (!button->menu()) {
                    action->setCheckable(button->isCheckable());
                    action->setChecked(button->isChecked());
                    if (button->isChecked())
                        setActionIcon(action, QuickActionIcon::Check);
                    QPointer<QToolButton> target(button);
                    connect(action, &QAction::triggered, this, [target] {
                        if (target)
                            target->click();
                    });
                }
            }
    });
}

void OverflowStrip::complete(QList<QToolButton *> buttons, QWidget *status) {
    buttons_ = std::move(buttons);
    status_ = status;
    if (status_)
        status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    row_->addWidget(more_);
    schedule();
}

QSize OverflowStrip::minimumSizeHint() const {
    return {100, QWidget::minimumSizeHint().height()};
}

class ContextMenu::ColumnStyle final : public QProxyStyle {
public:
    ColumnStyle() : QProxyStyle(QStyleFactory::create("Fusion")) {}
    int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                  QStyleHintReturn *result) const override {
        if (hint == SH_Menu_Scrollable)
            return 0;
        int value = 0;
        if (resolveMenuStyleHint(hint, value))
            return value;
        return QProxyStyle::styleHint(hint, option, widget, result);
    }
    void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                       const QWidget *widget = nullptr) const override {
        if (drawIndicatorPrimitive(element, option, painter, widget))
            return;
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }
};

ContextMenu::ContextMenu(QWidget *parent) : QMenu(parent) {
    setMinimumWidth(200);
    setSeparatorsCollapsible(true);
    setToolTipsVisible(false);
}

void ContextMenu::execAt(const QPoint &globalPosition, QWidget *anchor, bool fitScreen) {
    auto position = globalPosition;
    const auto *screen = QGuiApplication::screenAt(position);
    if (!screen && anchor)
        screen = anchor->screen();
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (screen) {
        const auto available = screen->availableGeometry().adjusted(4, 4, -4, -4);
        if (fitScreen) {
            const auto preferred = sizeHint();
            const bool useColumns =
                preferred.height() > available.height() || actions().size() * 22 > available.height();
            if (useColumns) {
                auto *columnStyle = new ColumnStyle;
                columnStyle->setParent(this);
                setStyle(columnStyle);
            }
        }
        const auto menuSize = sizeHint();
        position.setX(qBound(available.left(), position.x(),
                             qMax(available.left(), available.right() - menuSize.width() + 1)));
        position.setY(qBound(available.top(), position.y(),
                             qMax(available.top(), available.bottom() - menuSize.height() + 1)));
    }
    exec(position);
}

} // namespace quesail::ui

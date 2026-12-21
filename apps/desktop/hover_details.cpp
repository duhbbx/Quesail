#include "hover_details.hpp"

#include "quesail/ui_theme.hpp"
#include <QEvent>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHelpEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QScreen>
#include <QToolTip>
#include <QVBoxLayout>
#include <utility>

namespace quesail::ui {

HoverDetails::HoverDetails(QWidget& surface, Placement placement, Resolve resolve)
    : PopupSurface(&surface, Qt::ToolTip | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus),
      surface_(surface), placement_(placement), resolve_(std::move(resolve)),
      layout_(new QVBoxLayout(this)) {
    setObjectName("hoverDetailsCard");
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFocusPolicy(Qt::NoFocus);
    applyThemeStyle();
    setFont(surface.font());
    layout_->setContentsMargins(9, 9, 9, 10);
    layout_->setSpacing(8);
    expiry_.setSingleShot(true);
    connect(&expiry_, &QTimer::timeout, this, &QWidget::hide);
    surface_.setMouseTracking(true);
    surface_.installEventFilter(this);
}

bool HoverDetails::eventFilter(QObject* watched, QEvent* event) {
    if (watched == &surface_ && event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        const auto content = resolve_(help->pos());
        if (!content.title.isEmpty() && present(content, help->globalPos()))
            return true;
        hide();
    }

    if (!isVisible()) return false;
    switch (event->type()) {
    case QEvent::MouseMove:
        if (watched == &surface_) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (!anchor_.contains(mouse->pos()) || mouse->buttons() != Qt::NoButton) {
                hide();
            } else if (placement_ == Placement::FollowCursor) {
                positionCard(mouse->globalPos());
                expiry_.start();
            }
        }
        break;
    case QEvent::Leave:
        if (watched == &surface_) hide();
        break;
    case QEvent::Hide:
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::Wheel:
    case QEvent::MouseButtonPress:
    case QEvent::KeyPress:
    case QEvent::ContextMenu:
    case QEvent::WindowDeactivate:
        hide();
        break;
    default:
        break;
    }
    return false;
}

void HoverDetails::applyThemeStyle() {
    if (applyingStyle_)
        return;
    applyingStyle_ = true;
    const auto& c = quesail::activeThemeSpec().colors;
    const QString nextStyle = QStringLiteral(
                                  "QWidget#hoverDetailsHeader { background:%1; border:1px solid %2; border-radius:5px; }\n"
                                  "QLabel { background:transparent; border:none; color:%3; }\n"
                                  "QLabel#hoverDetailsTitle { font-weight:600; color:%3; }\n"
                                  "QLabel#hoverDetailsKey { color:%4; }\n")
                                  .arg(c.bgSubtle, c.borderSubtle, c.textPrimary, c.textSecondary);
    if (styleSheet() != nextStyle)
        setStyleSheet(nextStyle);
    applyingStyle_ = false;
}

void HoverDetails::changeEvent(QEvent* event) {
    PopupSurface::changeEvent(event);
    if (!event || applyingStyle_)
        return;
    switch (event->type()) {
    case QEvent::ApplicationPaletteChange:
    case QEvent::PaletteChange:
        applyThemeStyle();
        update();
        break;
    default:
        break;
    }
}

bool HoverDetails::present(const Content& content, const QPoint& cursor) {
    applyThemeStyle();
    setFont(surface_.font());
    anchor_ = content.anchor.intersected(surface_.rect());
    if (anchor_.isEmpty()) return false;
    const QRect anchor(surface_.mapToGlobal(anchor_.topLeft()), anchor_.size());
    auto* screen = QGuiApplication::screenAt(placement_ == Placement::FollowCursor ? cursor : anchor.center());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return false;
    const auto bounds = screen->availableGeometry().adjusted(8, 8, -8, -8);

    constexpr int kRowIconSize = 14;
    constexpr int kRowIconSpacing = 6;
    const QFontMetrics metrics(font());
    int keyWidth = 0;
    int valueWidth = 0;
    for (const auto& row : content.rows) {
        keyWidth = qMax(keyWidth, metrics.horizontalAdvance(row.key));
        const int extra = row.icon.isNull() ? 0 : (kRowIconSize + kRowIconSpacing);
        valueWidth = qMax(valueWidth, metrics.horizontalAdvance(row.value.simplified()) + extra);
    }
    const int idealWidth = qMax(metrics.horizontalAdvance(content.title) + 65,
                                keyWidth + valueWidth + 48);
    const int width = qMin(bounds.width(), qBound(200, idealWidth, 460));
    if (width < 100) return false;

    while (auto* item = layout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    auto* header = new QWidget(this);
    header->setObjectName("hoverDetailsHeader");
    auto* titleRow = new QHBoxLayout(header);
    titleRow->setContentsMargins(8, 6, 8, 6);
    titleRow->setSpacing(7);
    if (!content.icon.isNull()) {
        auto* glyph = new QLabel(header);
        glyph->setPixmap(content.icon.pixmap(18, 18));
        titleRow->addWidget(glyph);
    }
    auto* title = new QLabel(header);
    title->setObjectName("hoverDetailsTitle");
    title->setTextFormat(Qt::PlainText);
    title->setAccessibleDescription(content.title);
    title->setText(title->fontMetrics().elidedText(content.title.simplified(), Qt::ElideRight, width - 62));
    titleRow->addWidget(title, 1);
    layout_->addWidget(header);

    if (!content.rows.isEmpty()) {
        auto* body = new QWidget(this);
        auto* rows = new QGridLayout(body);
        rows->setContentsMargins(8, 0, 8, 0);
        rows->setHorizontalSpacing(12);
        rows->setVerticalSpacing(5);
        rows->setColumnStretch(1, 1);
        int rowIndex = 0;
        for (const auto& row : content.rows) {
            auto* key = new QLabel(row.key, body);
            key->setObjectName("hoverDetailsKey");
            key->setTextFormat(Qt::PlainText);
            key->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            const bool hasIcon = !row.icon.isNull();
            const int avail = qMax(0, width - keyWidth - 48 - (hasIcon ? (kRowIconSize + kRowIconSpacing) : 0));
            QWidget* parentForValue = hasIcon ? new QWidget(body) : body;
            auto* value = new QLabel(parentForValue);
            value->setTextFormat(Qt::PlainText);
            value->setText(value->fontMetrics().elidedText(row.value.simplified(), Qt::ElideMiddle, avail));
            value->setAccessibleDescription(row.value);
            rows->addWidget(key, rowIndex, 0);
            if (hasIcon) {
                auto* valueLayout = new QHBoxLayout(parentForValue);
                valueLayout->setContentsMargins(0, 0, 0, 0);
                valueLayout->setSpacing(kRowIconSpacing);
                auto* rowIcon = new QLabel(parentForValue);
                rowIcon->setObjectName("hoverDetailsRowIcon");
                rowIcon->setFixedSize(kRowIconSize, kRowIconSize);
                rowIcon->setAlignment(Qt::AlignCenter);
                rowIcon->setPixmap(row.icon.pixmap(kRowIconSize, kRowIconSize));
                valueLayout->addWidget(rowIcon);
                valueLayout->addWidget(value, 1);
                rows->addWidget(parentForValue, rowIndex++, 1);
            } else {
                rows->addWidget(value, rowIndex++, 1);
            }
        }
        layout_->addWidget(body);
    }

    setFixedWidth(width);
    adjustSize();
    positionCard(cursor);

    if (window_ != surface_.window()) {
        if (window_) window_->removeEventFilter(this);
        window_ = surface_.window();
        if (window_ != &surface_) window_->installEventFilter(this);
    }
    QToolTip::hideText();
    show();
    expiry_.start(12000);
    return true;
}

void HoverDetails::positionCard(const QPoint& cursor) {
    const QRect anchor(surface_.mapToGlobal(anchor_.topLeft()), anchor_.size());
    const bool follow = placement_ == Placement::FollowCursor;
    auto* screen = QGuiApplication::screenAt(follow ? cursor : anchor.center());
    if (!screen) screen = surface_.screen();
    if (!screen) return;
    const auto bounds = screen->availableGeometry().adjusted(8, 8, -8, -8);
    const int gap = follow ? 14 : 8;
    int x = follow ? cursor.x() + gap : anchor.left();
    int y = follow ? cursor.y() + gap : anchor.bottom() + gap + 1;
    if (follow && x + width() > bounds.right() + 1)
        x = cursor.x() - gap - width();
    if (y + height() > bounds.bottom() + 1)
        y = (follow ? cursor.y() : anchor.top()) - gap - height();
    move(qBound(bounds.left(), x, qMax(bounds.left(), bounds.right() - width() + 1)),
         qBound(bounds.top(), y, qMax(bounds.top(), bounds.bottom() - height() + 1)));
}

} // namespace quesail::ui

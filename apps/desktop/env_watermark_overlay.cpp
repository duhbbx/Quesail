#include "env_watermark_overlay.hpp"

#include "theme_style.hpp"
#include "quesail/ui_theme.hpp"

#include <QEvent>
#include <QFontMetrics>
#include <QPainter>
#include <QPaintEvent>
#include <algorithm>
#include <cmath>

namespace quesail::ui {

EnvWatermarkOverlay::EnvWatermarkOverlay(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("envWatermarkOverlay"));
    setProperty("i18nSkip", true);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setFocusPolicy(Qt::NoFocus);

    if (parent)
        attachToParent(parent);

    quesail::ui::bindThemeRefresh(this, [this] { refreshTheme(); });
    hide();
}

EnvWatermarkOverlay::~EnvWatermarkOverlay() = default;

void EnvWatermarkOverlay::attachToParent(QWidget *parent) {
    if (watchedParent_ && watchedParent_ != parent)
        watchedParent_->removeEventFilter(this);
    if (parentWidget() != parent)
        setParent(parent);
    watchedParent_ = parent;
    if (watchedParent_) {
        watchedParent_->installEventFilter(this);
        syncGeometryToParent();
    }
    updateVisibilityAndRaise();
}

void EnvWatermarkOverlay::configure(quesail::ConnectionEnvironment env,
                                    const QString &connectionName,
                                    const QString &user) {
    environment_ = env;
    connectionName_ = connectionName.trimmed();
    user_ = user.trimmed();
    updateVisibilityAndRaise();
    update();
}

void EnvWatermarkOverlay::setEnvironment(quesail::ConnectionEnvironment env) {
    if (environment_ == env)
        return;
    environment_ = env;
    updateVisibilityAndRaise();
    update();
}

void EnvWatermarkOverlay::setSshEnvironment(quesail::SshEnvironment sshEnv,
                                            quesail::ConnectionEnvironment fallbackEnv) {
    quesail::ConnectionEnvironment effective = fallbackEnv;
    switch (sshEnv) {
    case quesail::SshEnvironment::Production:
        effective = quesail::ConnectionEnvironment::Production;
        break;
    case quesail::SshEnvironment::Test:
        if (effective != quesail::ConnectionEnvironment::Production)
            effective = quesail::ConnectionEnvironment::Testing;
        break;
    case quesail::SshEnvironment::Development:
        if (effective != quesail::ConnectionEnvironment::Production)
            effective = quesail::ConnectionEnvironment::Development;
        break;
    case quesail::SshEnvironment::Inherit:
        break;
    }
    setEnvironment(effective);
}

void EnvWatermarkOverlay::setConnectionInfo(const QString &connectionName, const QString &user) {
    connectionName_ = connectionName.trimmed();
    user_ = user.trimmed();
    update();
}

QString EnvWatermarkOverlay::watermarkText() const {
    QStringList parts;
    parts.append(QStringLiteral("生产环境 · PRODUCTION"));
    if (!connectionName_.isEmpty())
        parts.append(connectionName_);
    if (!user_.isEmpty())
        parts.append(user_);
    return parts.join(QStringLiteral(" | "));
}

void EnvWatermarkOverlay::refreshTheme() {
    update();
}

bool EnvWatermarkOverlay::eventFilter(QObject *watched, QEvent *event) {
    if (watched == watchedParent_ && event) {
        switch (event->type()) {
        case QEvent::Resize:
        case QEvent::Move:
        case QEvent::Show:
            syncGeometryToParent();
            if (isActive())
                raise();
            break;
        case QEvent::ChildAdded:
            if (isActive())
                raise();
            break;
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void EnvWatermarkOverlay::syncGeometryToParent() {
    if (!watchedParent_)
        return;
    const QRect target = watchedParent_->rect();
    if (geometry() != target)
        setGeometry(target);
}

void EnvWatermarkOverlay::updateVisibilityAndRaise() {
    const bool active = isActive();
    setVisible(active);
    if (active) {
        syncGeometryToParent();
        raise();
    }
}

void EnvWatermarkOverlay::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    if (!isActive() || width() <= 0 || height() <= 0)
        return;

    const auto spec = quesail::activeThemeSpec();
    QColor ink(spec.colors.badgeProdFg);
    if (!ink.isValid())
        ink = QColor(spec.colors.danger);
    if (!ink.isValid())
        ink = QColor(spec.colors.textMuted);
    ink.setAlphaF(spec.isDark ? 0.09 : 0.08);

    const QString text = watermarkText();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setPen(ink);

    QFont f = font();
    f.setPointSizeF(12.0);
    f.setWeight(QFont::DemiBold);
    painter.setFont(f);

    const QFontMetrics fm(f);
    const int textW = std::max(180, fm.horizontalAdvance(text));
    const int stepX = textW + 110;
    const int stepY = std::max(110, fm.height() + 92);

    const double diag = std::hypot(double(width()), double(height()));
    const int span = static_cast<int>(std::ceil(diag)) + stepX;

    painter.translate(width() * 0.5, height() * 0.5);
    painter.rotate(-24.0);

    int rowIndex = 0;
    for (int y = -span; y <= span; y += stepY, ++rowIndex) {
        const int xOffset = (rowIndex % 2 == 0) ? 0 : (stepX / 2);
        for (int x = -span - xOffset; x <= span; x += stepX) {
            painter.drawText(x, y, text);
        }
    }
}

} // namespace quesail::ui

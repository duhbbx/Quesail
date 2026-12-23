#include "env_watermark_overlay.hpp"

#include "theme_style.hpp"
#include "quesail/ui_theme.hpp"

#include <QDateTime>
#include <QEvent>
#include <QFontMetrics>
#include <QJsonObject>
#include <QList>
#include <QPainter>
#include <QPaintEvent>
#include <algorithm>
#include <cmath>

QString normalizeProductionWatermarkTone(const QString &tone) {
    const QString lowered = tone.trimmed().toLower();
    if (lowered == QLatin1String("warning") || lowered == QLatin1String("accent") ||
        lowered == QLatin1String("neutral") || lowered == QLatin1String("danger")) {
        return lowered;
    }
    return QStringLiteral("danger");
}

ProductionWatermarkSettings normalizedProductionWatermarkSettings(const ProductionWatermarkSettings &settings) {
    ProductionWatermarkSettings out = settings;
    out.customText = out.customText.trimmed().left(128);
    out.tone = normalizeProductionWatermarkTone(out.tone);
    out.fontSize = qBound(8, out.fontSize, 32);
    out.opacityPercent = qBound(2, out.opacityPercent, 45);
    out.angle = qBound(-90, out.angle, 90);
    out.gapX = qBound(20, out.gapX, 400);
    out.gapY = qBound(20, out.gapY, 400);
    return out;
}

ProductionWatermarkSettings readProductionWatermarkSettings(const QJsonObject &obj) {
    ProductionWatermarkSettings s;
    const auto readBool = [&](const QLatin1String key, bool fallback) {
        const auto v = obj.value(key);
        return v.isBool() ? v.toBool() : fallback;
    };
    const auto readInt = [&](const QLatin1String key, int fallback) {
        const auto v = obj.value(key);
        return v.isDouble() ? v.toInt(fallback) : fallback;
    };
    s.enabled = readBool(QLatin1String("enabled"), s.enabled);
    if (obj.value(QLatin1String("customText")).isString())
        s.customText = obj.value(QLatin1String("customText")).toString();
    s.showConnectionInfo = readBool(QLatin1String("showConnectionInfo"), s.showConnectionInfo);
    s.showTimestamp = readBool(QLatin1String("showTimestamp"), s.showTimestamp);
    if (obj.value(QLatin1String("tone")).isString())
        s.tone = obj.value(QLatin1String("tone")).toString();
    s.fontSize = readInt(QLatin1String("fontSize"), s.fontSize);
    s.opacityPercent = readInt(QLatin1String("opacityPercent"), s.opacityPercent);
    s.angle = readInt(QLatin1String("angle"), s.angle);
    s.gapX = readInt(QLatin1String("gapX"), s.gapX);
    s.gapY = readInt(QLatin1String("gapY"), s.gapY);
    return normalizedProductionWatermarkSettings(s);
}

QJsonObject writeProductionWatermarkSettings(const ProductionWatermarkSettings &settings) {
    const ProductionWatermarkSettings n = normalizedProductionWatermarkSettings(settings);
    return QJsonObject{
        {QStringLiteral("enabled"), n.enabled},
        {QStringLiteral("customText"), n.customText},
        {QStringLiteral("showConnectionInfo"), n.showConnectionInfo},
        {QStringLiteral("showTimestamp"), n.showTimestamp},
        {QStringLiteral("tone"), n.tone},
        {QStringLiteral("fontSize"), n.fontSize},
        {QStringLiteral("opacityPercent"), n.opacityPercent},
        {QStringLiteral("angle"), n.angle},
        {QStringLiteral("gapX"), n.gapX},
        {QStringLiteral("gapY"), n.gapY},
    };
}

namespace quesail::ui {

namespace {
QList<EnvWatermarkOverlay *> &liveOverlays() {
    static QList<EnvWatermarkOverlay *> list;
    return list;
}

ProductionWatermarkSettings &sharedWatermarkSettings() {
    static ProductionWatermarkSettings settings;
    return settings;
}
} // namespace

EnvWatermarkOverlay::EnvWatermarkOverlay(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("envWatermarkOverlay"));
    setProperty("i18nSkip", true);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setFocusPolicy(Qt::NoFocus);
    liveOverlays().append(this);

    if (parent)
        attachToParent(parent);

    quesail::ui::bindThemeRefresh(this, [this] { refreshTheme(); });
    hide();
}

EnvWatermarkOverlay::~EnvWatermarkOverlay() {
    liveOverlays().removeOne(this);
}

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
    const ProductionWatermarkSettings cfg = effectiveSettings();
    QStringList parts;
    parts.append(cfg.customText.isEmpty() ? QStringLiteral("生产环境 · PRODUCTION") : cfg.customText);
    if (cfg.showConnectionInfo) {
        if (!connectionName_.isEmpty())
            parts.append(connectionName_);
        if (!user_.isEmpty())
            parts.append(user_);
    }
    if (cfg.showTimestamp)
        parts.append(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm")));
    return parts.join(QStringLiteral(" | "));
}

ProductionWatermarkSettings EnvWatermarkOverlay::globalSettings() {
    return sharedWatermarkSettings();
}

void EnvWatermarkOverlay::setGlobalSettings(const ProductionWatermarkSettings &settings) {
    sharedWatermarkSettings() = normalizedProductionWatermarkSettings(settings);
    const auto snapshot = liveOverlays();
    for (EnvWatermarkOverlay *overlay : snapshot) {
        if (!overlay || overlay->styleOverride_.has_value())
            continue;
        overlay->updateVisibilityAndRaise();
        overlay->update();
    }
}

void EnvWatermarkOverlay::setStyleOverride(const ProductionWatermarkSettings &settings) {
    styleOverride_ = normalizedProductionWatermarkSettings(settings);
    updateVisibilityAndRaise();
    update();
}

void EnvWatermarkOverlay::clearStyleOverride() {
    if (!styleOverride_.has_value())
        return;
    styleOverride_.reset();
    updateVisibilityAndRaise();
    update();
}

ProductionWatermarkSettings EnvWatermarkOverlay::effectiveSettings() const {
    return styleOverride_.has_value() ? *styleOverride_ : sharedWatermarkSettings();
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

    const ProductionWatermarkSettings cfg = effectiveSettings();
    const auto spec = quesail::activeThemeSpec();
    QColor ink;
    if (cfg.tone == QLatin1String("warning")) {
        ink = QColor(spec.colors.warning);
    } else if (cfg.tone == QLatin1String("accent")) {
        ink = QColor(spec.colors.accent);
    } else if (cfg.tone == QLatin1String("neutral")) {
        ink = QColor(spec.colors.textSecondary);
    } else {
        ink = QColor(spec.colors.badgeProdFg);
        if (!ink.isValid())
            ink = QColor(spec.colors.danger);
    }
    if (!ink.isValid())
        ink = QColor(spec.colors.textMuted);
    ink.setAlphaF(double(cfg.opacityPercent) / 100.0);

    const QString text = watermarkText();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setPen(ink);

    QFont f = font();
    f.setPointSizeF(double(cfg.fontSize));
    f.setWeight(QFont::DemiBold);
    painter.setFont(f);

    const QFontMetrics fm(f);
    const int textW = std::max(40, fm.horizontalAdvance(text));
    const int stepX = std::max(40, textW + cfg.gapX);
    const int stepY = std::max(28, fm.height() + cfg.gapY);

    const double diag = std::hypot(double(width()), double(height()));
    const int span = static_cast<int>(std::ceil(diag)) + stepX;

    painter.translate(width() * 0.5, height() * 0.5);
    painter.rotate(double(cfg.angle));

    int rowIndex = 0;
    for (int y = -span; y <= span; y += stepY, ++rowIndex) {
        const int xOffset = (rowIndex % 2 == 0) ? 0 : (stepX / 2);
        for (int x = -span - xOffset; x <= span; x += stepX) {
            painter.drawText(x, y, text);
        }
    }
}

} // namespace quesail::ui

void applyProductionWatermarkSettings(const ProductionWatermarkSettings &settings) {
    quesail::ui::EnvWatermarkOverlay::setGlobalSettings(settings);
}

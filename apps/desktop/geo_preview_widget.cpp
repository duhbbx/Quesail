// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "geo_preview_widget.hpp"
#include "components.hpp"
#include "theme_style.hpp"
#include "quesail/i18n.hpp"

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace quesail::ui {

GeoPreviewCanvas::GeoPreviewCanvas(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("geoPreviewCanvas"));
    setMinimumHeight(180);
    setMouseTracking(true);
    setCursor(Qt::OpenHandCursor);
    bindThemeRefresh(this, [this] { update(); });
}

void GeoPreviewCanvas::setScene(const quesail::SmartGeoScene &scene) {
    scene_ = scene;
    resetView();
}

void GeoPreviewCanvas::resetView() {
    zoomFactor_ = 1.0;
    panOffsetPx_ = QPointF(0.0, 0.0);
    update();
}

void GeoPreviewCanvas::computeFitTransform(double &scale, QPointF &centerWorld) const {
    if (!scene_.valid || width() <= 32 || height() <= 32) {
        scale = 1.0;
        centerWorld = QPointF(0.0, 0.0);
        return;
    }
    const double spanX = scene_.maxX - scene_.minX;
    const double spanY = scene_.maxY - scene_.minY;
    centerWorld = QPointF((scene_.minX + scene_.maxX) * 0.5, (scene_.minY + scene_.maxY) * 0.5);
    const double padW = qMax(24.0, double(width()) - 48.0);
    const double padH = qMax(24.0, double(height()) - 48.0);
    if (spanX < 1e-9 && spanY < 1e-9) {
        scale = 1.0;
        return;
    }
    const double sx = spanX > 1e-9 ? padW / spanX : 1e9;
    const double sy = spanY > 1e-9 ? padH / spanY : 1e9;
    scale = qMin(sx, sy) * zoomFactor_;
}

QPointF GeoPreviewCanvas::worldToScreen(const QPointF &world) const {
    double scale = 1.0;
    QPointF center;
    computeFitTransform(scale, center);
    const double sx = width() * 0.5 + (world.x() - center.x()) * scale + panOffsetPx_.x();
    const double sy = height() * 0.5 - (world.y() - center.y()) * scale + panOffsetPx_.y();
    return QPointF(sx, sy);
}

QPointF GeoPreviewCanvas::screenToWorld(const QPointF &screen) const {
    double scale = 1.0;
    QPointF center;
    computeFitTransform(scale, center);
    if (scale < 1e-12)
        return center;
    const double wx = center.x() + (screen.x() - width() * 0.5 - panOffsetPx_.x()) / scale;
    const double wy = center.y() - (screen.y() - height() * 0.5 - panOffsetPx_.y()) / scale;
    return QPointF(wx, wy);
}

void GeoPreviewCanvas::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto &c = quesail::activeThemeSpec().colors;

    p.fillRect(rect(), QColor(c.bgSurface));
    p.setPen(QPen(QColor(c.borderSubtle), 1.0));
    p.drawRect(rect().adjusted(0, 0, -1, -1));

    // Subtle background grid
    const int step = 32;
    QPen gridPen(QColor(c.borderSubtle));
    gridPen.setStyle(Qt::DotLine);
    p.setPen(gridPen);
    for (int x = step; x < width(); x += step)
        p.drawLine(x, 1, x, height() - 2);
    for (int y = step; y < height(); y += step)
        p.drawLine(1, y, width() - 2, y);

    if (!scene_.valid || scene_.shapes.isEmpty()) {
        p.setPen(QColor(c.textMuted));
        p.drawText(rect(), Qt::AlignCenter, quesail::trText(QStringLiteral("无有效地理几何数据")));
        return;
    }

    QColor accent(c.accent);
    QColor fillAccent(accent);
    fillAccent.setAlpha(56);
    QPen strokePen(accent, 1.8);
    strokePen.setJoinStyle(Qt::RoundJoin);
    strokePen.setCapStyle(Qt::RoundCap);

    // Draw polygons first, then polylines, then points so markers stay crisp on top.
    for (int pass = 0; pass < 3; ++pass) {
        const auto targetKind = pass == 0 ? quesail::SmartGeoShapeKind::Polygon
                              : pass == 1 ? quesail::SmartGeoShapeKind::Polyline
                                          : quesail::SmartGeoShapeKind::Point;
        for (int s = 0; s < scene_.shapes.size(); ++s) {
            const auto &shape = scene_.shapes.at(s);
            if (shape.kind != targetKind)
                continue;
            if (targetKind == quesail::SmartGeoShapeKind::Polygon) {
                QPainterPath path;
                path.setFillRule(Qt::OddEvenFill);
                for (int r = 0; r < shape.rings.size(); ++r) {
                    const auto &ring = shape.rings.at(r);
                    if (ring.size() < 2)
                        continue;
                    path.moveTo(worldToScreen(ring.at(0)));
                    for (int i = 1; i < ring.size(); ++i)
                        path.lineTo(worldToScreen(ring.at(i)));
                    path.closeSubpath();
                }
                p.setPen(strokePen);
                p.setBrush(fillAccent);
                p.drawPath(path);
            } else if (targetKind == quesail::SmartGeoShapeKind::Polyline) {
                for (int r = 0; r < shape.rings.size(); ++r) {
                    const auto &line = shape.rings.at(r);
                    if (line.size() < 2)
                        continue;
                    QPainterPath path;
                    path.moveTo(worldToScreen(line.at(0)));
                    for (int i = 1; i < line.size(); ++i)
                        path.lineTo(worldToScreen(line.at(i)));
                    p.setPen(strokePen);
                    p.setBrush(Qt::NoBrush);
                    p.drawPath(path);
                }
            } else if (!shape.rings.isEmpty() && !shape.rings.at(0).isEmpty()) {
                const QPointF pt = worldToScreen(shape.rings.at(0).at(0));
                p.setPen(QPen(QColor(c.bgSurface), 1.5));
                p.setBrush(accent);
                p.drawEllipse(pt, 5.0, 5.0);
                if (!shape.label.isEmpty() && scene_.shapes.size() <= 40) {
                    p.setPen(QColor(c.textPrimary));
                    p.drawText(QPointF(pt.x() + 8.0, pt.y() + 4.0), shape.label.left(24));
                }
            }
        }
    }
}

void GeoPreviewCanvas::wheelEvent(QWheelEvent *event) {
    if (!scene_.valid) {
        QWidget::wheelEvent(event);
        return;
    }
    const int delta = event->angleDelta().y();
    if (delta == 0)
        return;
    const double factor = delta > 0 ? 1.2 : (1.0 / 1.2);
    zoomFactor_ = qBound(0.1, zoomFactor_ * factor, 200.0);
    update();
    event->accept();
}

void GeoPreviewCanvas::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        dragging_ = true;
        lastDragPos_ = event->pos();
        setCursor(Qt::ClosedHandCursor);
    }
    QWidget::mousePressEvent(event);
}

void GeoPreviewCanvas::mouseMoveEvent(QMouseEvent *event) {
    if (dragging_) {
        const QPoint delta = event->pos() - lastDragPos_;
        lastDragPos_ = event->pos();
        panOffsetPx_ += QPointF(delta.x(), delta.y());
        update();
    }
    if (scene_.valid) {
        const QPointF world = screenToWorld(event->pos());
        emit cursorCoordinateChanged(true, world.x(), world.y());
    }
    QWidget::mouseMoveEvent(event);
}

void GeoPreviewCanvas::mouseReleaseEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && dragging_) {
        dragging_ = false;
        setCursor(Qt::OpenHandCursor);
    }
    QWidget::mouseReleaseEvent(event);
}

void GeoPreviewCanvas::leaveEvent(QEvent *event) {
    emit cursorCoordinateChanged(false, 0.0, 0.0);
    QWidget::leaveEvent(event);
}

void GeoPreviewCanvas::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::StyleChange ||
        event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::ApplicationPaletteChange) {
        update();
    }
}

GeoPreviewWidget::GeoPreviewWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("geoPreviewWidget"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(6);

    auto *bar = new QHBoxLayout;
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setSpacing(8);
    summaryLabel_ = new QLabel(this);
    summaryLabel_->setObjectName(QStringLiteral("geoPreviewSummary"));
    summaryLabel_->setProperty("i18nSkip", true);
    summaryLabel_->setTextFormat(Qt::PlainText);
    bar->addWidget(summaryLabel_, 1);

    resetBtn_ = new Button(quesail::trText(QStringLiteral("重置视图")),
                           QStringLiteral("geoPreviewReset"), QuickActionIcon::Refresh);
    bar->addWidget(resetBtn_);
    root->addLayout(bar);

    canvas_ = new GeoPreviewCanvas(this);
    root->addWidget(canvas_, 1);

    coordLabel_ = new QLabel(this);
    coordLabel_->setObjectName(QStringLiteral("muted"));
    coordLabel_->setProperty("i18nSkip", true);
    coordLabel_->setTextFormat(Qt::PlainText);
    root->addWidget(coordLabel_);

    connect(resetBtn_, &QToolButton::clicked, canvas_, &GeoPreviewCanvas::resetView);
    connect(canvas_, &GeoPreviewCanvas::cursorCoordinateChanged, this, [this](bool valid, double x, double y) {
        if (!valid) {
            coordLabel_->setText(quesail::trText(QStringLiteral("滚轮缩放 · 拖动平移")));
            return;
        }
        coordLabel_->setText(QStringLiteral("X: %1   Y: %2")
                                 .arg(QString::number(x, 'f', 6), QString::number(y, 'f', 6)));
    });
    coordLabel_->setText(quesail::trText(QStringLiteral("滚轮缩放 · 拖动平移")));
}

void GeoPreviewWidget::setScene(const quesail::SmartGeoScene &scene) {
    hasScene_ = scene.valid;
    canvas_->setScene(scene);
    if (!scene.valid) {
        summaryLabel_->clear();
        return;
    }
    QString info = QStringLiteral("%1 · %2").arg(scene.formatLabel, scene.geometryType);
    if (scene.srid >= 0)
        info += QStringLiteral(" · SRID %1").arg(scene.srid);
    info += quesail::trText(QStringLiteral(" · 要素 %1 · 顶点 %2%3"))
                .arg(scene.featureCount)
                .arg(scene.totalVertices)
                .arg(scene.truncated ? QStringLiteral("+") : QString{});
    info += QStringLiteral(" · [%1, %2 .. %3, %4]")
                .arg(QString::number(scene.minX, 'f', 4),
                     QString::number(scene.minY, 'f', 4),
                     QString::number(scene.maxX, 'f', 4),
                     QString::number(scene.maxY, 'f', 4));
    summaryLabel_->setText(info);
}

void GeoPreviewWidget::clear() {
    hasScene_ = false;
    summaryLabel_->clear();
    canvas_->setScene(quesail::SmartGeoScene{});
}

} // namespace quesail::ui

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cell_smart_decode.hpp"

#include <QPointF>
#include <QWidget>

class QLabel;

namespace quesail::ui {

class Button;

class GeoPreviewCanvas final : public QWidget {
    Q_OBJECT

public:
    explicit GeoPreviewCanvas(QWidget *parent = nullptr);

    void setScene(const quesail::SmartGeoScene &scene);
    void resetView();
    const quesail::SmartGeoScene &scene() const { return scene_; }

signals:
    void cursorCoordinateChanged(bool valid, double x, double y);

protected:
    void paintEvent(QPaintEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    QPointF worldToScreen(const QPointF &world) const;
    QPointF screenToWorld(const QPointF &screen) const;
    void computeFitTransform(double &scale, QPointF &centerWorld) const;

    quesail::SmartGeoScene scene_;
    double zoomFactor_ = 1.0;
    QPointF panOffsetPx_;
    bool dragging_ = false;
    QPoint lastDragPos_;
};

class GeoPreviewWidget final : public QWidget {
    Q_OBJECT

public:
    explicit GeoPreviewWidget(QWidget *parent = nullptr);

    void setScene(const quesail::SmartGeoScene &scene);
    void clear();
    bool hasValidScene() const { return hasScene_; }

private:
    bool hasScene_ = false;
    QLabel *summaryLabel_ = nullptr;
    QLabel *coordLabel_ = nullptr;
    Button *resetBtn_ = nullptr;
    GeoPreviewCanvas *canvas_ = nullptr;
};

} // namespace quesail::ui

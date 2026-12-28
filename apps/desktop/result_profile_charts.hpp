// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/result_profiler.hpp"

#include <QStyledItemDelegate>
#include <QVector>
#include <QWidget>

namespace quesail::ui {

inline constexpr int kProfileFillRole = Qt::UserRole + 20;
inline constexpr int kProfileEmptyRatioRole = Qt::UserRole + 21;
inline constexpr int kProfileNullRatioRole = Qt::UserRole + 22;
inline constexpr int kProfileSparklineRole = Qt::UserRole + 23;
inline constexpr int kProfileQualitySeverityRole = Qt::UserRole + 24;
inline constexpr int kProfileQualityBadgeTextRole = Qt::UserRole + 25;

class ResultProfileOverviewDelegate final : public QStyledItemDelegate {
    Q_OBJECT
public:
    explicit ResultProfileOverviewDelegate(QObject *parent = nullptr);

    void setSemanticColumns(int fillCol, int sparkCol, int qualityCol) {
        fillCol_ = fillCol;
        sparkCol_ = sparkCol;
        qualityCol_ = qualityCol;
    }

    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option,
                   const QModelIndex &index) const override;

private:
    int fillCol_ = 3;
    int sparkCol_ = 5;
    int qualityCol_ = 8;
};

class ResultProfileDistributionCanvas final : public QWidget {
    Q_OBJECT
public:
    enum class Mode {
        Empty,
        Histogram,
        Temporal,
        TopValues
    };

    explicit ResultProfileDistributionCanvas(QWidget *parent = nullptr);

    void setColumnProfile(const quesail::ColumnProfile &profile, Mode preferredMode);
    void clear();
    Mode activeMode() const { return mode_; }
    QSize minimumSizeHint() const override { return QSize(220, 140); }
    QSize sizeHint() const override { return QSize(360, 170); }

signals:
    void barClicked(int barIndex);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;

private:
    struct Bar {
        QString label;
        QString tooltip;
        qint64 count = 0;
        double percent = 0.0;
        bool isOutlier = false;
        bool isNull = false;
        QRectF rect;
    };

    void rebuildBars();
    int hitBar(const QPointF &pos) const;

    Mode mode_ = Mode::Empty;
    quesail::ColumnProfile profile_;
    QVector<Bar> bars_;
    int hoveredIndex_ = -1;
};

} // namespace quesail::ui

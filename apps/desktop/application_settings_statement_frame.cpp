// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings_statement_frame.hpp"

#include "editor_statement_frame.hpp"
#include "preferences_widgets.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>

namespace {
constexpr qreal kCardGap = 12.0;
} // namespace

StatementFrameStyleComparisonWidget::StatementFrameStyleComparisonWidget(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("settingsEditorStatementFrameStylePicker"));
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setCursor(Qt::PointingHandCursor);
    setMinimumHeight(168);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(quesail::trText(QStringLiteral("当前语句边框样式预览与选择")));
}

void StatementFrameStyleComparisonWidget::setSelectedStyle(StatementFrameStyle style) {
    if (style_ == style)
        return;
    style_ = style;
    update();
    emit styleChanged(style_);
}

void StatementFrameStyleComparisonWidget::setFrameEnabled(bool enabled) {
    if (frameEnabled_ == enabled)
        return;
    frameEnabled_ = enabled;
    setEnabled(enabled);
    update();
}

void StatementFrameStyleComparisonWidget::setRiskHighlightEnabled(bool enabled) {
    if (riskHighlight_ == enabled)
        return;
    riskHighlight_ = enabled;
    update();
}

QSize StatementFrameStyleComparisonWidget::sizeHint() const {
    return QSize(560, 174);
}

QSize StatementFrameStyleComparisonWidget::minimumSizeHint() const {
    return QSize(420, 168);
}

QRectF StatementFrameStyleComparisonWidget::cardRectForStyle(StatementFrameStyle style) const {
    const qreal totalW = qMax<qreal>(200.0, width());
    const qreal totalH = qMax<qreal>(140.0, height());
    const qreal cardW = (totalW - kCardGap) * 0.5;
    if (style == StatementFrameStyle::FullWidth)
        return QRectF(0.0, 0.0, cardW, totalH);
    return QRectF(cardW + kCardGap, 0.0, cardW, totalH);
}

void StatementFrameStyleComparisonWidget::paintEvent(QPaintEvent *) {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRectF fullRect = cardRectForStyle(StatementFrameStyle::FullWidth);
    const QRectF compactRect = cardRectForStyle(StatementFrameStyle::Compact);

    paintStatementFrameMockup(painter, fullRect, StatementFrameStyle::FullWidth,
                              frameEnabled_, riskHighlight_,
                              style_ == StatementFrameStyle::FullWidth, spec);
    paintStatementFrameMockup(painter, compactRect, StatementFrameStyle::Compact,
                              frameEnabled_, riskHighlight_,
                              style_ == StatementFrameStyle::Compact, spec);

    if (frameEnabled_ && hoveredCard_ >= 0) {
        const StatementFrameStyle hovered =
            hoveredCard_ == 0 ? StatementFrameStyle::FullWidth : StatementFrameStyle::Compact;
        if (hovered != style_) {
            QColor hoverBorder(spec.colors.accentBorder);
            hoverBorder.setAlpha(185);
            painter.setPen(QPen(hoverBorder, 1.3));
            painter.setBrush(Qt::NoBrush);
            painter.drawRoundedRect(cardRectForStyle(hovered).adjusted(1.0, 1.0, -1.0, -1.0),
                                    8.0, 8.0);
        }
    }

    if (hasFocus() && frameEnabled_) {
        QColor focusRing(spec.colors.borderFocus);
        focusRing.setAlpha(165);
        painter.setPen(QPen(focusRing, 1.5, Qt::DashLine));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(cardRectForStyle(style_).adjusted(2.5, 2.5, -2.5, -2.5),
                                7.0, 7.0);
    }
}

void StatementFrameStyleComparisonWidget::mousePressEvent(QMouseEvent *event) {
    if (!frameEnabled_ || event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    const QPoint p = event->pos();
    if (cardRectForStyle(StatementFrameStyle::FullWidth).contains(p))
        setSelectedStyle(StatementFrameStyle::FullWidth);
    else if (cardRectForStyle(StatementFrameStyle::Compact).contains(p))
        setSelectedStyle(StatementFrameStyle::Compact);
    setFocus(Qt::MouseFocusReason);
    event->accept();
}

void StatementFrameStyleComparisonWidget::mouseMoveEvent(QMouseEvent *event) {
    const QPoint p = event->pos();
    int next = -1;
    if (cardRectForStyle(StatementFrameStyle::FullWidth).contains(p))
        next = 0;
    else if (cardRectForStyle(StatementFrameStyle::Compact).contains(p))
        next = 1;
    if (next != hoveredCard_) {
        hoveredCard_ = next;
        update();
    }
    QWidget::mouseMoveEvent(event);
}

void StatementFrameStyleComparisonWidget::leaveEvent(QEvent *event) {
    if (hoveredCard_ != -1) {
        hoveredCard_ = -1;
        update();
    }
    QWidget::leaveEvent(event);
}

void StatementFrameStyleComparisonWidget::keyPressEvent(QKeyEvent *event) {
    if (!frameEnabled_) {
        QWidget::keyPressEvent(event);
        return;
    }
    if (event->key() == Qt::Key_Left) {
        setSelectedStyle(StatementFrameStyle::FullWidth);
        event->accept();
        return;
    }
    if (event->key() == Qt::Key_Right) {
        setSelectedStyle(StatementFrameStyle::Compact);
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void StatementFrameStyleComparisonWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange ||
        event->type() == QEvent::FontChange || event->type() == QEvent::EnabledChange) {
        update();
    }
}

bool StatementFrameSettingsHandle::enabled() const {
    return enabledSwitch ? enabledSwitch->isChecked() : true;
}

StatementFrameStyle StatementFrameSettingsHandle::style() const {
    return stylePicker ? stylePicker->selectedStyle() : StatementFrameStyle::FullWidth;
}

bool StatementFrameSettingsHandle::riskHighlight() const {
    return riskSwitch ? riskSwitch->isChecked() : true;
}

void StatementFrameSettingsHandle::applyTo(ApplicationSettings &settings) const {
    settings.highlightCurrentStatement = enabled();
    settings.statementFrameStyle = style();
    settings.statementFrameRiskHighlight = riskHighlight();
}

StatementFrameSettingsHandle addStatementFrameSettingsSection(
    quesail::ui::PreferenceForm *editorForm,
    const ApplicationSettings &settings,
    QWidget *owner) {
    StatementFrameSettingsHandle handle;
    if (!editorForm)
        return handle;

    handle.enabledSwitch = new quesail::ui::PreferenceSwitch(
        quesail::trText(QStringLiteral("高亮当前语句边框")));
    handle.enabledSwitch->setObjectName(QStringLiteral("settingsEditorStatementFrame"));
    handle.enabledSwitch->setChecked(settings.highlightCurrentStatement);
    editorForm->addRow(handle.enabledSwitch);

    handle.riskSwitch = new quesail::ui::PreferenceSwitch(
        quesail::trText(QStringLiteral("高危 SQL 边框变色提示")));
    handle.riskSwitch->setObjectName(QStringLiteral("settingsEditorStatementFrameRisk"));
    handle.riskSwitch->setChecked(settings.statementFrameRiskHighlight);
    handle.riskSwitch->setEnabled(settings.highlightCurrentStatement);
    editorForm->addRow(handle.riskSwitch);

    handle.stylePicker = new StatementFrameStyleComparisonWidget;
    handle.stylePicker->setSelectedStyle(settings.statementFrameStyle);
    handle.stylePicker->setFrameEnabled(settings.highlightCurrentStatement);
    handle.stylePicker->setRiskHighlightEnabled(settings.statementFrameRiskHighlight);
    editorForm->addRow(
        quesail::trText(QStringLiteral("语句边框样式对比")),
        handle.stylePicker,
        quesail::trText(QStringLiteral("点击卡片切换当前语句边框宽度，并实时预览高危 SQL 变色效果。")),
        true);

    QObject *ctx = owner ? static_cast<QObject *>(owner) : static_cast<QObject *>(handle.stylePicker);
    QObject::connect(handle.enabledSwitch, &QAbstractButton::toggled, ctx, [handle](bool checked) {
        if (handle.riskSwitch)
            handle.riskSwitch->setEnabled(checked);
        if (handle.stylePicker)
            handle.stylePicker->setFrameEnabled(checked);
    });
    QObject::connect(handle.riskSwitch, &QAbstractButton::toggled, ctx, [handle](bool checked) {
        if (handle.stylePicker)
            handle.stylePicker->setRiskHighlightEnabled(checked);
    });

    return handle;
}

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "application_settings.hpp"

#include <QWidget>

namespace quesail::ui {
class PreferenceForm;
class PreferenceSwitch;
}

class StatementFrameStyleComparisonWidget final : public QWidget {
    Q_OBJECT
public:
    explicit StatementFrameStyleComparisonWidget(QWidget *parent = nullptr);

    StatementFrameStyle selectedStyle() const noexcept { return style_; }
    void setSelectedStyle(StatementFrameStyle style);

    bool frameEnabled() const noexcept { return frameEnabled_; }
    void setFrameEnabled(bool enabled);

    bool riskHighlightEnabled() const noexcept { return riskHighlight_; }
    void setRiskHighlightEnabled(bool enabled);

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

    QRectF cardRectForStyle(StatementFrameStyle style) const;

signals:
    void styleChanged(StatementFrameStyle style);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    StatementFrameStyle style_ = StatementFrameStyle::FullWidth;
    bool frameEnabled_ = true;
    bool riskHighlight_ = true;
    int hoveredCard_ = -1;
};

struct StatementFrameSettingsHandle {
    quesail::ui::PreferenceSwitch *enabledSwitch = nullptr;
    quesail::ui::PreferenceSwitch *riskSwitch = nullptr;
    StatementFrameStyleComparisonWidget *stylePicker = nullptr;

    bool enabled() const;
    StatementFrameStyle style() const;
    bool riskHighlight() const;
    void applyTo(ApplicationSettings &settings) const;
};

StatementFrameSettingsHandle addStatementFrameSettingsSection(
    quesail::ui::PreferenceForm *editorForm,
    const ApplicationSettings &settings,
    QWidget *owner);

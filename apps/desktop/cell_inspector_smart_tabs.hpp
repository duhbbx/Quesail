// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariant>

class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QWidget;

namespace quesail::ui {

class Button;
class GeoPreviewWidget;

/**
 * Attaches and updates Smart Decode (Unix timestamp / JWT / Base64) and GeoJSON/WKT
 * vector preview tabs inside CellInspectorDrawer.
 */
class CellInspectorSmartTabs final : public QObject {
    Q_OBJECT

public:
    explicit CellInspectorSmartTabs(QTabWidget *tabs, QWidget *parent = nullptr);

    void updateForValue(const QVariant &value, const QString &columnTypeHint = {});
    void clear();

    bool hasSmartDecode() const { return hasSmartDecode_; }
    bool hasGeoPreview() const { return hasGeoPreview_; }
    int smartTabIndex() const { return smartTabIndex_; }
    int geoTabIndex() const { return geoTabIndex_; }
    QString smartSummaryText() const;

private:
    void applyBadgeTone(int tone); // 0 neutral, 1 ok, 2 warn, 3 danger

    QPointer<QTabWidget> tabs_;
    QWidget *smartTab_ = nullptr;
    QLabel *smartKindLabel_ = nullptr;
    QLabel *smartBadgeLabel_ = nullptr;
    QLabel *smartMetaLabel_ = nullptr;
    QLabel *smartImageLabel_ = nullptr;
    QPlainTextEdit *smartTextEdit_ = nullptr;
    Button *smartCopyBtn_ = nullptr;
    GeoPreviewWidget *geoWidget_ = nullptr;

    int smartTabIndex_ = -1;
    int geoTabIndex_ = -1;
    int lastTone_ = 0;
    bool hasSmartDecode_ = false;
    bool hasGeoPreview_ = false;
    QString copyPayload_;
};

} // namespace quesail::ui

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog_filter.hpp"
#include "quesail/types.hpp"

#include <QDialog>
#include <QString>
#include <QStringList>

class QLabel;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QCheckBox;
class QComboBox;
class QRadioButton;

class ObjectFilterDialog final : public QDialog {
    Q_OBJECT
public:
    explicit ObjectFilterDialog(quesail::DatabaseKind driver,
                                const QString &scopeTitle,
                                const QString &folderKind,
                                const quesail::CatalogObjectFilter &initialFilter,
                                const QStringList &candidateNames,
                                bool allowConnectionDefaultToggle,
                                bool initialConnectionDefault = false,
                                QWidget *parent = nullptr);

    quesail::CatalogObjectFilter filter() const;
    bool applyToConnectionDefault() const;

    // Helpers for automated UI tests.
    int previewShownCount() const noexcept { return previewShownCount_; }
    int previewHiddenCount() const noexcept { return previewHiddenCount_; }
    void applyPresetById(const QString &presetId);
    void setIncludeText(const QString &text);
    void setExcludeText(const QString &text);
    void setUseRegex(bool useRegex);
    void setCaseSensitive(bool caseSensitive);

private:
    quesail::CatalogObjectFilter currentDraft() const;
    void refreshPreview();
    void appendPreset(const quesail::CatalogFilterPreset &preset);
    void clearRules();
    void applyThemeToStatusLabels();

    quesail::DatabaseKind driver_ = quesail::DatabaseKind::Unknown;
    QString folderKind_;
    QStringList candidateNames_;
    bool allowConnectionDefaultToggle_ = false;
    int previewShownCount_ = 0;
    int previewHiddenCount_ = 0;

    QCheckBox *enabledCheck_ = nullptr;
    QCheckBox *caseSensitiveCheck_ = nullptr;
    QComboBox *modeCombo_ = nullptr;
    QRadioButton *folderScopeRadio_ = nullptr;
    QRadioButton *connectionScopeRadio_ = nullptr;
    QPlainTextEdit *includeEdit_ = nullptr;
    QPlainTextEdit *excludeEdit_ = nullptr;
    QLabel *errorLabel_ = nullptr;
    QLabel *pushdownBadge_ = nullptr;
    QLabel *previewSummary_ = nullptr;
    QListWidget *previewList_ = nullptr;
    QPushButton *applyButton_ = nullptr;
};

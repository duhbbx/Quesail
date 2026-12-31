// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/source_design.hpp"

#include <QComboBox>
#include <QStringList>

class QLabel;
class QListWidget;
class QListWidgetItem;

namespace quesail::ui {

class Button;
class PopupSurface;
class TextInput;

struct BatchCompileNamespaceCaps {
    bool hasDatabase = false;
    bool hasSchema = false;
};

BatchCompileNamespaceCaps batchCompileNamespaceCapsForDriver(DatabaseKind driver);

QString formatBatchCompileDiagnosticsBody(const CatalogNode &node,
                                          const QString &statusDisplay,
                                          const QString &sql,
                                          const QString &error,
                                          const QString &diagnostics);

struct BatchCompileRow {
    CatalogNode node;
    QString objectType;
    QString status;
    CatalogObjectHealth health = CatalogObjectHealth::Normal;
    bool checked = false;
    bool compiling = false;
    bool attempted = false;
    bool succeeded = false;
    qint64 elapsedMs = -1;
    QString sql;
    QString error;
    QString diagnostics;
};

QString batchCompileStatusDisplayText(const BatchCompileRow &row);
QString batchCompileFirstLineSummary(const BatchCompileRow &row);
int batchCompileStatusSortRank(const BatchCompileRow &row);
void sortBatchCompileVisibleIndices(const QVector<BatchCompileRow> &rows,
                                    QVector<int> &visible,
                                    int matchedCount,
                                    int sortColumn,
                                    Qt::SortOrder sortOrder);

class MultiSelectComboBox final : public QComboBox {
    Q_OBJECT

public:
    explicit MultiSelectComboBox(QWidget *parent = nullptr);
    ~MultiSelectComboBox() override;

    void setPlaceholderLabel(const QString &text);
    QString placeholderLabel() const { return placeholderLabel_; }

    void setOptions(const QStringList &items, bool preserveSelection = true);
    QStringList options() const { return options_; }

    void setSelectedValues(const QStringList &values);
    QStringList selectedValues() const { return selected_; }
    void clearSelection();

    QRect clearButtonRect() const;

    void showPopup() override;
    void hidePopup() override;

signals:
    void selectionChanged(const QStringList &selected);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void ensurePopup();
    void rebuildPopupList();
    void applyPopupFilter(const QString &filter);
    void syncSummary();
    void syncPopupCheckStates();
    void setAllFilteredChecked(bool checked);
    void toggleItemChecked(QListWidgetItem *item);
    void updateInternalComboItems();
    QString displaySummaryText() const;

    QString placeholderLabel_;
    QStringList options_;
    QStringList selected_;
    bool clearHovered_ = false;
    bool syncingList_ = false;
    bool toggledByCheckBoxInClick_ = false;

    PopupSurface *popup_ = nullptr;
    TextInput *filterInput_ = nullptr;
    Button *selectAllBtn_ = nullptr;
    Button *clearAllBtn_ = nullptr;
    QLabel *countLabel_ = nullptr;
    QListWidget *listWidget_ = nullptr;
};

} // namespace quesail::ui

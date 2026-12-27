// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/tablespaces.hpp"

#include <QString>
#include <QStyledItemDelegate>

namespace quesail::ui {

enum class TablespaceStatusKind {
    Online,
    Offline,
    ReadOnly,
    Alert,
    Unknown
};

inline constexpr int kTablespaceUsageRole = Qt::UserRole + 20;
inline constexpr int kTablespaceStatusRole = Qt::UserRole + 21;
inline constexpr int kTablespaceSortRole = Qt::UserRole + 22;
inline constexpr int kTablespaceStatusLabelRole = Qt::UserRole + 23;
inline constexpr int kTablespaceObjectNameRole = Qt::UserRole + 24;
inline constexpr int kTablespaceValueHintRole = Qt::UserRole + 25;

struct TablespaceRowMetrics {
    QString typeLabel;
    qint64 totalBytes = -1;
    qint64 usedBytes = -1;
    double usagePercent = -1.0;
    TablespaceStatusKind status = TablespaceStatusKind::Unknown;
    QString statusText;
    int autoExtendState = -1; // -1: unknown, 0: off, 1: on
    QString autoExtendText;
    int fileCount = 0;
    QString primaryPath;
    QString owner;
    QString maxSizeText;
    QString encryptionText;
    QString comment;
    bool isSystem = false;
    bool isDefault = false;

    bool isAlert() const {
        return status == TablespaceStatusKind::Offline ||
               status == TablespaceStatusKind::Alert ||
               usagePercent >= 85.0;
    }
};

QString formatStorageBytes(qint64 bytes);
QString formatPropertySizeHint(const QString &propertyLabel, const QString &rawValue);
QString formatTablespacePropertyDisplay(const QString &propertyLabel, const QString &rawValue);
QString formatTablespaceStatusLabel(TablespaceStatusKind kind, const QString &rawStatus = {});
TablespaceRowMetrics extractTablespaceRowMetrics(const quesail::CatalogNode &node,
                                                 const quesail::CatalogObjectDetails *details,
                                                 quesail::TablespaceFamily family);

class TablespaceUsageDelegate final : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit TablespaceUsageDelegate(int usageColumn = -1,
                                     int statusColumn = -1,
                                     QObject *parent = nullptr);

    void setColumns(int usageColumn, int statusColumn);

    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option,
                   const QModelIndex &index) const override;

private:
    void paintUsageCell(QPainter *painter,
                        const QStyleOptionViewItem &option,
                        double percent) const;
    void paintStatusCell(QPainter *painter,
                         const QStyleOptionViewItem &option,
                         TablespaceStatusKind kind,
                         const QString &label) const;

    int usageColumn_ = -1;
    int statusColumn_ = -1;
};

class TablespacePropertyValueDelegate final : public QStyledItemDelegate {
    Q_OBJECT

public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter,
               const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
};

} // namespace quesail::ui

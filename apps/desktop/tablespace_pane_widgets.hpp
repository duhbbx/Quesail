// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/tablespaces.hpp"

#include <QFrame>
#include <QString>
#include <QStyledItemDelegate>

class QEvent;
class QLabel;
class QMouseEvent;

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

    bool isAlert() const {
        return status == TablespaceStatusKind::Offline ||
               status == TablespaceStatusKind::Alert ||
               usagePercent >= 85.0;
    }
};

QString formatStorageBytes(qint64 bytes);
QString formatTablespaceStatusLabel(TablespaceStatusKind kind, const QString &rawStatus = {});
TablespaceRowMetrics extractTablespaceRowMetrics(const quesail::CatalogNode &node,
                                                 const quesail::CatalogObjectDetails *details,
                                                 quesail::TablespaceFamily family);

class TablespaceKpiCard final : public QFrame {
    Q_OBJECT

public:
    enum class Tone {
        Neutral,
        Accent,
        Success,
        Warning,
        Danger
    };

    explicit TablespaceKpiCard(const QString &title, QWidget *parent = nullptr);

    void setTitle(const QString &title);
    void setValue(const QString &value);
    void setSubtitle(const QString &subtitle);
    void setTone(Tone tone);
    void setClickable(bool clickable);
    void setActive(bool active);
    bool isActive() const { return active_; }

    QString value() const;
    QString subtitle() const;

signals:
    void clicked();

protected:
    void mouseReleaseEvent(QMouseEvent *event) override;
    void changeEvent(QEvent *event) override;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    void enterEvent(QEnterEvent *event) override;
#else
    void enterEvent(QEvent *event) override;
#endif
    void leaveEvent(QEvent *event) override;

private:
    void applyTheme();

    QLabel *titleLabel_ = nullptr;
    QLabel *valueLabel_ = nullptr;
    QLabel *subtitleLabel_ = nullptr;
    Tone tone_ = Tone::Neutral;
    bool clickable_ = false;
    bool active_ = false;
    bool hovered_ = false;
    bool applyingTheme_ = false;
};

class TablespaceUsageDelegate final : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit TablespaceUsageDelegate(int usageColumn, int statusColumn, QObject *parent = nullptr);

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

} // namespace quesail::ui

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/table_drag_copy.hpp"

#include <QByteArray>
#include <QIcon>
#include <QList>
#include <QPixmap>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;
class QKeyEvent;
class QMimeData;
class QTreeWidget;
class QTreeWidgetItem;
class QWidget;

namespace quesail::ui {

constexpr const char *kTableDragMimeType = "application/x-quesail-table-drag";
constexpr const char *kTableClipboardMimeType = "application/x-quesail-table";

struct TableClipboardPayload {
    QString profileId;
    QString database;
    QString schema;
    QStringList tables;

    bool isValid() const {
        return !profileId.trimmed().isEmpty() && !tables.isEmpty();
    }
};

QByteArray encodeTableDragPayload(const QByteArray &prefix,
                                  const QString &profileId,
                                  const QString &database,
                                  const QString &schema,
                                  const QStringList &tables);

bool decodeTableDragPayload(const QByteArray &raw,
                            const QByteArray &expectedPrefix,
                            TableClipboardPayload *out);

QMimeData *createTableClipboardMimeData(const QString &profileId,
                                        const QString &database,
                                        const QString &schema,
                                        const QStringList &tables);

bool readTableClipboardPayload(const QMimeData *mime, TableClipboardPayload *out);
bool hasClipboardTablePayload();

void copyTableReferenceToClipboard(const QString &profileId,
                                   const QString &database,
                                   const QString &schema,
                                   const QStringList &tables);

bool collectDraggableTables(const QList<QTreeWidgetItem *> &items,
                            const QVector<ConnectionProfile> &profiles,
                            TableClipboardPayload *out);

bool resolveTableDropTarget(const QTreeWidgetItem *item,
                            const QVector<ConnectionProfile> &profiles,
                            QString *targetProfileId,
                            QString *targetDatabase,
                            QString *targetSchema);

bool isTableHoverExpandableItem(const QTreeWidgetItem *item);

QPixmap renderTableDragBadge(const QWidget *widget,
                             const QIcon &icon,
                             const QStringList &tables);

struct TableDndCallbacks {
    const QVector<ConnectionProfile> *profiles = nullptr;
    std::function<bool()> canDragOrDrop;
    std::function<void(const TableCopySeed &)> onTablesDropped;
    std::function<void(const QString &, const CatalogNode &, const QStringList &)> onCopyTables;
    std::function<void(QTreeWidgetItem *)> onPasteTables;
    std::function<void(QTreeWidgetItem *)> onHoverExpand;
};

QMimeData *buildTableDragMimeData(const QList<QTreeWidgetItem *> &items,
                                  const QByteArray &dragPrefix,
                                  const TableDndCallbacks &cb);
bool tryStartTableDrag(QTreeWidget *tree,
                       const QByteArray &dragPrefix,
                       const TableDndCallbacks &cb);
bool isTableDragEvent(const QDropEvent *event,
                      const QByteArray &dragPrefix,
                      const TableDndCallbacks &cb,
                      TableClipboardPayload *out = nullptr);
bool handleTableKeyEvent(QTreeWidget *tree,
                         QKeyEvent *event,
                         const TableDndCallbacks &cb);

bool handleTableDragMove(QTreeWidget *tree,
                         QDragMoveEvent *event,
                         const QPoint &pos,
                         const QByteArray &dragPrefix,
                         const TableDndCallbacks &cb,
                         QTreeWidgetItem **targetOut,
                         bool *acceptedOut);

bool handleTableDrop(QTreeWidget *tree,
                     QDropEvent *event,
                     const QPoint &pos,
                     const QByteArray &dragPrefix,
                     const TableDndCallbacks &cb);

} // namespace quesail::ui

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_table_dnd.hpp"

#include "components.hpp"
#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/navigation_menu_spec.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDrag>
#include <QDropEvent>
#include <QFontMetrics>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QSet>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QWidget>
#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kProfileRole = Qt::UserRole;
constexpr int kGroupRole = Qt::UserRole + 1;
constexpr int kCatalogRole = Qt::UserRole + 2;

const ConnectionProfile *findProfileById(const QVector<ConnectionProfile> &profiles,
                                         const QString &id) {
    if (id.isEmpty())
        return nullptr;
    const auto it = std::find_if(profiles.cbegin(), profiles.cend(),
                                 [&](const ConnectionProfile &p) { return p.id == id; });
    return it == profiles.cend() ? nullptr : &(*it);
}

QJsonObject payloadToJson(const QString &profileId,
                          const QString &database,
                          const QString &schema,
                          const QStringList &tables) {
    QJsonObject obj;
    obj.insert(QStringLiteral("profile"), profileId);
    obj.insert(QStringLiteral("database"), database);
    obj.insert(QStringLiteral("schema"), schema);
    QJsonArray arr;
    for (const QString &t : tables) {
        const QString clean = t.trimmed();
        if (!clean.isEmpty())
            arr.append(clean);
    }
    if (!arr.isEmpty()) {
        obj.insert(QStringLiteral("table"), arr.first().toString());
        obj.insert(QStringLiteral("tables"), arr);
    }
    return obj;
}

bool jsonToPayload(const QJsonObject &obj, TableClipboardPayload *out) {
    if (!out)
        return false;
    TableClipboardPayload parsed;
    parsed.profileId = obj.value(QStringLiteral("profile")).toString().trimmed();
    parsed.database = obj.value(QStringLiteral("database")).toString();
    parsed.schema = obj.value(QStringLiteral("schema")).toString();
    QSet<QString> seen;
    const QJsonValue tablesVal = obj.value(QStringLiteral("tables"));
    if (tablesVal.isArray()) {
        const QJsonArray arr = tablesVal.toArray();
        for (const QJsonValue &v : arr) {
            const QString t = v.toString().trimmed();
            if (!t.isEmpty() && !seen.contains(t.toLower())) {
                seen.insert(t.toLower());
                parsed.tables.push_back(t);
            }
        }
    }
    if (parsed.tables.isEmpty()) {
        const QString single = obj.value(QStringLiteral("table")).toString().trimmed();
        if (!single.isEmpty())
            parsed.tables.push_back(single);
    }
    if (!parsed.isValid())
        return false;
    *out = parsed;
    return true;
}

} // namespace

QByteArray encodeTableDragPayload(const QByteArray &prefix,
                                  const QString &profileId,
                                  const QString &database,
                                  const QString &schema,
                                  const QStringList &tables) {
    QJsonObject obj = payloadToJson(profileId, database, schema, tables);
    if (!obj.contains(QStringLiteral("table")))
        return {};
    return prefix + ':' + QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

bool decodeTableDragPayload(const QByteArray &raw,
                            const QByteArray &expectedPrefix,
                            TableClipboardPayload *out) {
    if (expectedPrefix.isEmpty())
        return false;
    const QByteArray head = expectedPrefix + ':';
    if (!raw.startsWith(head))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(raw.mid(int(head.size())));
    if (!doc.isObject())
        return false;
    return jsonToPayload(doc.object(), out);
}

QMimeData *createTableClipboardMimeData(const QString &profileId,
                                        const QString &database,
                                        const QString &schema,
                                        const QStringList &tables) {
    QStringList clean;
    for (const QString &t : tables) {
        const QString trimmed = t.trimmed();
        if (!trimmed.isEmpty())
            clean.push_back(trimmed);
    }
    if (profileId.trimmed().isEmpty() || clean.isEmpty())
        return nullptr;
    auto *mime = new QMimeData;
    const QJsonObject obj = payloadToJson(profileId, database, schema, clean);
    mime->setData(QString::fromLatin1(kTableClipboardMimeType),
                  QJsonDocument(obj).toJson(QJsonDocument::Compact));
    mime->setText(clean.join(QLatin1Char('\n')));
    return mime;
}

bool readTableClipboardPayload(const QMimeData *mime, TableClipboardPayload *out) {
    if (!mime)
        return false;
    const QByteArray data = mime->data(QString::fromLatin1(kTableClipboardMimeType));
    if (data.isEmpty())
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isObject())
        return false;
    return jsonToPayload(doc.object(), out);
}

bool hasClipboardTablePayload() {
    auto *clipboard = QApplication::clipboard();
    if (!clipboard)
        return false;
    TableClipboardPayload payload;
    return readTableClipboardPayload(clipboard->mimeData(), &payload);
}

void copyTableReferenceToClipboard(const QString &profileId,
                                   const QString &database,
                                   const QString &schema,
                                   const QStringList &tables) {
    if (auto *mime = createTableClipboardMimeData(profileId, database, schema, tables)) {
        if (auto *clipboard = QApplication::clipboard())
            clipboard->setMimeData(mime);
        else
            delete mime;
    }
}

bool collectDraggableTables(const QList<QTreeWidgetItem *> &items,
                            const QVector<ConnectionProfile> &profiles,
                            TableClipboardPayload *out) {
    if (items.isEmpty())
        return false;
    TableClipboardPayload payload;
    QSet<QString> seen;
    for (int i = 0; i < int(items.size()); ++i) {
        const QTreeWidgetItem *item = items[i];
        if (!item)
            return false;
        if (!item->data(0, kGroupRole).toString().isEmpty())
            return false;
        const QString id = item->data(0, kProfileRole).toString().trimmed();
        if (id.isEmpty())
            return false;
        const CatalogNode node = item->data(0, kCatalogRole).value<CatalogNode>();
        if (node.kind != QLatin1String("table"))
            return false;
        const ConnectionProfile *profile = findProfileById(profiles, id);
        if (!profile || !canUseTableDragCopySource(profile->driver))
            return false;
        if (isSystemCatalogNode(profile->driver, node))
            return false;
        const QString tableName = node.object.trimmed().isEmpty() ? node.name.trimmed() : node.object.trimmed();
        if (tableName.isEmpty())
            return false;
        if (i == 0) {
            payload.profileId = id;
            payload.database = node.database;
            payload.schema = node.schema;
        } else {
            if (payload.profileId != id ||
                payload.database != node.database ||
                payload.schema != node.schema) {
                return false;
            }
        }
        if (!seen.contains(tableName.toLower())) {
            seen.insert(tableName.toLower());
            payload.tables.push_back(tableName);
        }
    }
    if (!payload.isValid())
        return false;
    if (out)
        *out = payload;
    return true;
}

bool resolveTableDropTarget(const QTreeWidgetItem *item,
                            const QVector<ConnectionProfile> &profiles,
                            QString *targetProfileId,
                            QString *targetDatabase,
                            QString *targetSchema) {
    if (!item)
        return false;
    if (!item->data(0, kGroupRole).toString().isEmpty())
        return false;
    const QString id = item->data(0, kProfileRole).toString().trimmed();
    if (id.isEmpty())
        return false;
    const ConnectionProfile *profile = findProfileById(profiles, id);
    if (!profile || profile->readOnly || !canUseTableDragCopyTarget(profile->driver))
        return false;
    const CatalogNode node = item->data(0, kCatalogRole).value<CatalogNode>();
    if (isSystemCatalogNode(profile->driver, node))
        return false;

    const QString &kind = node.kind;
    if (kind == QLatin1String("database") ||
        kind == QLatin1String("schema") ||
        kind == QLatin1String("tables") ||
        kind == QLatin1String("tableGroup") ||
        kind == QLatin1String("table")) {
        if (targetProfileId)
            *targetProfileId = id;
        if (targetDatabase)
            *targetDatabase = node.database;
        if (targetSchema)
            *targetSchema = node.schema;
        return true;
    }
    if (kind == QLatin1String("connection") && isFileDatabase(profile->driver) && !usesSchemaAtConnection(profile->driver)) {
        if (targetProfileId)
            *targetProfileId = id;
        if (targetDatabase)
            *targetDatabase = profile->database;
        if (targetSchema)
            *targetSchema = QString{};
        return true;
    }
    return false;
}

bool isTableHoverExpandableItem(const QTreeWidgetItem *item) {
    if (!item)
        return false;
    if (!item->data(0, kGroupRole).toString().isEmpty())
        return !item->isExpanded();
    const CatalogNode node = item->data(0, kCatalogRole).value<CatalogNode>();
    return !item->isExpanded() &&
           (node.kind == QLatin1String("connection") ||
            node.kind == QLatin1String("database") ||
            node.kind == QLatin1String("schema") ||
            node.kind == QLatin1String("tables"));
}

QPixmap renderTableDragBadge(const QWidget *widget,
                             const QIcon &icon,
                             const QStringList &tables) {
    const QString label = tables.isEmpty()
        ? trText("复制表")
        : (int(tables.size()) == 1
               ? tables.first()
               : trText("%1 等 %2 张表").arg(tables.first()).arg(int(tables.size())));

    const auto &colors = activeThemeSpec().colors;
    const QFont font = widget ? widget->font() : QApplication::font();
    const QFontMetrics fm(font);
    const int iconSize = 16;
    const int padX = 10;
    const int padY = 6;
    const int gap = 6;
    const int textW = fm.horizontalAdvance(label);
    const int w = qMin(260, padX * 2 + iconSize + gap + textW + 2);
    const int h = qMax(iconSize, fm.height()) + padY * 2;
    const qreal dpr = widget ? widget->devicePixelRatioF() : 1.0;

    QPixmap pix(qRound(w * dpr), qRound(h * dpr));
    pix.setDevicePixelRatio(dpr);
    pix.fill(Qt::transparent);

    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath path;
    path.addRoundedRect(QRectF(0.5, 0.5, w - 1.0, h - 1.0), 6.0, 6.0);
    p.fillPath(path, QColor(colors.bgSurface));
    p.setPen(QPen(QColor(colors.accent), 1.2));
    p.drawPath(path);

    if (!icon.isNull())
        icon.paint(&p, QRect(padX, (h - iconSize) / 2, iconSize, iconSize));

    p.setFont(font);
    p.setPen(QColor(colors.textPrimary));
    const QRect textRect(padX + iconSize + gap, 0, w - padX * 2 - iconSize - gap, h);
    p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft,
               fm.elidedText(label, Qt::ElideRight, textRect.width()));
    return pix;
}

QMimeData *buildTableDragMimeData(const QList<QTreeWidgetItem *> &items,
                                  const QByteArray &dragPrefix,
                                  const TableDndCallbacks &cb) {
    if (!cb.profiles || (cb.canDragOrDrop && !cb.canDragOrDrop()))
        return nullptr;
    TableClipboardPayload payload;
    if (!collectDraggableTables(items, *cb.profiles, &payload))
        return nullptr;
    const QByteArray raw = encodeTableDragPayload(
        dragPrefix, payload.profileId, payload.database, payload.schema, payload.tables);
    if (raw.isEmpty())
        return nullptr;
    auto *data = new QMimeData;
    data->setData(QString::fromLatin1(kTableDragMimeType), raw);
    return data;
}

bool tryStartTableDrag(QTreeWidget *tree,
                       const QByteArray &dragPrefix,
                       const TableDndCallbacks &cb) {
    if (!tree || !cb.profiles || (cb.canDragOrDrop && !cb.canDragOrDrop()))
        return false;
    const auto selected = tree->selectedItems();
    TableClipboardPayload payload;
    if (!collectDraggableTables(selected, *cb.profiles, &payload))
        return false;
    const QByteArray raw = encodeTableDragPayload(
        dragPrefix, payload.profileId, payload.database, payload.schema, payload.tables);
    if (raw.isEmpty())
        return false;
    auto *data = new QMimeData;
    data->setData(QString::fromLatin1(kTableDragMimeType), raw);
    auto *drag = new QDrag(tree);
    drag->setMimeData(data);
    const QIcon icon = selected.first() ? selected.first()->icon(0) : QIcon{};
    const QPixmap badge = renderTableDragBadge(tree, icon, payload.tables);
    drag->setPixmap(badge);
    drag->setHotSpot(QPoint(12, qRound(badge.height() / (2.0 * badge.devicePixelRatioF()))));
    drag->exec(Qt::CopyAction);
    return true;
}

bool isTableDragEvent(const QDropEvent *event,
                      const QByteArray &dragPrefix,
                      const TableDndCallbacks &cb,
                      TableClipboardPayload *out) {
    if (!event || !event->mimeData() || !cb.profiles)
        return false;
    if (cb.canDragOrDrop && !cb.canDragOrDrop())
        return false;
    const QByteArray raw = event->mimeData()->data(QString::fromLatin1(kTableDragMimeType));
    if (raw.isEmpty())
        return false;
    TableClipboardPayload parsed;
    if (!decodeTableDragPayload(raw, dragPrefix, &parsed))
        return false;
    if (out)
        *out = parsed;
    return true;
}

bool handleTableKeyEvent(QTreeWidget *tree,
                         QKeyEvent *event,
                         const TableDndCallbacks &cb) {
    if (!tree || !event || !cb.profiles)
        return false;
    if (cb.canDragOrDrop && !cb.canDragOrDrop())
        return false;
    if (event->matches(QKeySequence::Copy) && cb.onCopyTables) {
        TableClipboardPayload payload;
        if (collectDraggableTables(tree->selectedItems(), *cb.profiles, &payload)) {
            CatalogNode scope;
            scope.database = payload.database;
            scope.schema = payload.schema;
            cb.onCopyTables(payload.profileId, scope, payload.tables);
            event->accept();
            return true;
        }
    }
    if (event->matches(QKeySequence::Paste) && cb.onPasteTables && hasClipboardTablePayload()) {
        if (QTreeWidgetItem *cur = tree->currentItem()) {
            if (resolveTableDropTarget(cur, *cb.profiles, nullptr, nullptr, nullptr)) {
                cb.onPasteTables(cur);
                event->accept();
                return true;
            }
        }
    }
    return false;
}

bool handleTableDragMove(QTreeWidget *tree,
                         QDragMoveEvent *event,
                         const QPoint &pos,
                         const QByteArray &dragPrefix,
                         const TableDndCallbacks &cb,
                         QTreeWidgetItem **targetOut,
                         bool *acceptedOut) {
    if (!tree || !isTableDragEvent(event, dragPrefix, cb))
        return false;
    QTreeWidgetItem *target = tree->itemAt(pos);
    const bool ok = target && cb.profiles &&
                    resolveTableDropTarget(target, *cb.profiles, nullptr, nullptr, nullptr);
    if (targetOut)
        *targetOut = target;
    if (acceptedOut)
        *acceptedOut = ok;
    if (ok) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    } else {
        event->ignore();
    }
    return true;
}

bool handleTableDrop(QTreeWidget *tree,
                     QDropEvent *event,
                     const QPoint &pos,
                     const QByteArray &dragPrefix,
                     const TableDndCallbacks &cb) {
    TableClipboardPayload tbl;
    if (!tree || !isTableDragEvent(event, dragPrefix, cb, &tbl))
        return false;
    QTreeWidgetItem *target = tree->itemAt(pos);
    QString dstId, dstDb, dstSchema;
    if (target && cb.profiles &&
        resolveTableDropTarget(target, *cb.profiles, &dstId, &dstDb, &dstSchema) &&
        cb.onTablesDropped) {
        TableCopySeed seed;
        seed.sourceProfileId = tbl.profileId;
        seed.sourceDatabase = tbl.database;
        seed.sourceSchema = tbl.schema;
        seed.sourceTables = tbl.tables;
        seed.targetProfileId = dstId;
        seed.targetDatabase = dstDb;
        seed.targetSchema = dstSchema;
        seed.fromClipboard = false;
        cb.onTablesDropped(seed);
        event->setDropAction(Qt::CopyAction);
        event->accept();
    } else {
        event->ignore();
    }
    return true;
}

} // namespace quesail::ui
